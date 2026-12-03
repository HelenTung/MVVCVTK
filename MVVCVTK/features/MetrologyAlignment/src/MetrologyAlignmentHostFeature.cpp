#include "FeatureSupport/WorkLimit.h"
#include "Host/MetrologyAlignmentHostFeature.h"
#include "../../common/FeatureResultScopes.h"
#include "../../common/FeatureInputReads.h"
#include "AlignmentData.h"
#include "AlignmentMath.h"
#include "AlignmentOverlay.h"
#include "AlignmentSolver.h"
#include "AlignmentReference.h"
#include "AlignmentDeviationData.h"
#include "AlignmentDeviationDisplay.h"
#include "AlignmentDeviationColors.h"
#include "AlignmentInspectionData.h"
#include "AlignmentReport.h"
#include "AlignmentVoxelVolumeData.h"
#include "AlignmentModelPose.h"
#include "MetrologyHostDiagnostics.h"
#include "AlignmentSceneDisplay.h"
#include "AlignmentResultSource.h"
#include "Host/Internal/SdkFeatureAdapterRegistry.h"
#include <tuple>
#include "Render/Contracts/OverlayService.h"
#include <vtkPolyData.h>
#include <atomic>
#include <limits>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#include <Windows.h>

namespace {
// Each feature constructor binds the same accessor before returning to the caller.
using SceneBytesReader = std::size_t (*)(const MetrologyAlignmentHostFeature&);
std::atomic<SceneBytesReader> sceneBytesReader{nullptr};

void NotifyOwner(const std::weak_ptr<FeatureHostControl>& weakHost) noexcept {
    try { if (const auto host = weakHost.lock()) (void)host->SendWorkAvailable(); }
    catch (...) {}
}
class CommitGuard final {
  public:
    explicit CommitGuard(bool &value) : m_value(value) {
        m_value = true;
    }
    ~CommitGuard() {
        m_value = false;
    }

  private:
    bool &m_value;
};
void SendComplete(AlignmentCallback callback, AlignmentResult result) noexcept {
    if (callback)
        try {
            callback(std::move(result));
        } catch (...) { /* 用户回调异常不能反转已发布事务。 */
        }
}
bool GetSourceRelated(const DataGraphSnapshot &graph, const DataRevisionRef &mesh,
                      const DataRevisionRef &source) {
    std::vector<DataRevisionRef> pending{mesh};
    std::set<DataRevisionRef> visited;
    while (!pending.empty()) {
        const auto ref = pending.back();
        pending.pop_back();
        if (ref == source)
            return true;
        if (!visited.insert(ref).second)continue;
        const auto data = graph.view->GetData(ref);
        if (!data)
            return false;
        for (const auto &input : data->inputs)
            pending.push_back(input.source);
    }
    return false;
}
} // namespace

class MetrologyAlignmentHostFeature::Impl final : public HostFeature {
  public:
    // SDK 适配器登记：只做一次，先于任何宿主挂接。
    bool RegisterOwner(MetrologyAlignmentHostFeature& owner) {
        m_entryOwner = &owner;
        return HostInternal::RegisterSdkFeatureAdapter(&owner, this);
    }
    std::string_view GetFeatureId() const noexcept override {
        return "metrology-alignment";
    }
    FeatureDataContract GetDataContract() const override;
    explicit Impl(AlignmentConfig config) : m_config(std::move(config)) {
        if (!std::isfinite(m_config.axisLength) ||
            m_config.axisLength <= 0)
            throw std::invalid_argument("Invalid alignment resource configuration.");
        m_state.isOverlayVisible = m_config.isOverlayVisible;
    }
    ~Impl() {
        HostInternal::UnregisterSdkFeatureAdapter(m_entryOwner);
        if (m_task) {
            m_task->work.cancelled->store(true);
            if (m_task->worker.joinable())
                m_task->worker.join();
        }
        if (GetIsOwner()) {
            ClearDisplay();
            m_deviationDisplay.Reset();
            m_sceneDisplay.Clear();
            if (m_data && m_observer)
                m_data->DetachDataChange(m_observer);
        }
    }
    bool GetIsOwner() const {
        return m_owner == std::this_thread::get_id();
    }
    bool AttachHost(const HostFeatureContext &context) override {
        [[maybe_unused]] const auto keepAlive = m_entryOwner
            ? m_entryOwner->weak_from_this().lock()
            : std::shared_ptr<MetrologyAlignmentHostFeature>{};
        if (m_state.isAttached || !context.data)
            return false;
        m_owner = std::this_thread::get_id();
        try {
            if (!AlignmentData::SetTypes(*context.data) || !AlignmentDeviationDataStore::SetType(*context.data) || !AlignmentInspectionData::SetType(*context.data) || !AlignmentVoxelVolumeData::SetType(*context.data))
                return false;
            auto dirty = std::make_shared<std::atomic<bool>>(false);
            const auto observer = context.data->AttachDataChange(
                [dirty, host = std::weak_ptr<FeatureHostControl>(context.host)](const DataChangeSet &) {
                    dirty->store(true, std::memory_order_release);
                    NotifyOwner(host);
                });
            if (!observer)
                return false;
            m_dirty = std::move(dirty);
            m_observer = observer;
            m_data = context.data;
            m_views = context.views;
            m_host = context.host;
            m_modelPose.Attach(std::dynamic_pointer_cast<FeatureModelTransformPort>(context.host));
            m_state.isAttached = true;
            return true;
        } catch (...) {
            return false;
        }
    }
    bool DetachHost() override {
        [[maybe_unused]] const auto keepAlive = m_entryOwner
            ? m_entryOwner->weak_from_this().lock()
            : std::shared_ptr<MetrologyAlignmentHostFeature>{};
        if (!m_state.isAttached)
            return true;
        if (!GetIsOwner() || m_isCommitting)
            return false;
        m_isStopping = true;
        if(m_modelPose.GetPending()) {
            (void)m_modelPose.Cancel();OnHostTick();
            if(!m_state.isAttached)return true;
            if(m_modelPose.GetPending())return false;
        }
        if (m_task) {
            m_task->work.cancelled->store(true);
            if (!m_task->isDone.load(std::memory_order_acquire))
                return false;
            OnHostTick();
            if (!m_state.isAttached)
                return true;
            if (m_task)
                return false;
        }
        CommitGuard guard(m_isCommitting);
        if (m_observer && !m_data->DetachDataChange(m_observer))
            return false;
        m_observer = 0;
        ClearDisplay();
        m_deviationDisplay.Reset();
        m_sceneDisplay.Clear();
        if (!m_resultScopes.Clear(*m_data)) return false;
        m_data.reset();
        m_views.reset();
        m_host.reset();
        m_modelPose.Clear();
        m_dirty.reset();
        m_state.isAttached = false;
        m_isStopping = false;
        m_state.isCurrent = false;
        return true;
    }
    std::optional<AlignmentDeviationDisplay> GetDeviationDisplay(const DataRevisionRef& ref) const {
        if(!GetIsOwner() || !m_data || !AlignmentDeviationDataStore::GetResult(m_data->GetDataGraph(),ref))return {};
        return m_deviationDisplay.GetSaved(ref);
    }
    std::size_t GetSceneWorkingBytes() const {
        return GetIsOwner() ? m_sceneDisplay.GetWorkingBytes() : 0;
    }
    AlignmentState GetState() const {
        if (!GetIsOwner())
            return {};
        auto state = m_state;
        if(m_data)state.modelPose=m_modelPose.GetState(m_data->GetDataGraph());
        state.sceneDisplay=m_sceneDisplay.GetRequest();
        state.isSceneDisplayReady=m_data && m_sceneDisplay.GetReady(m_data->GetDataGraph());
        state.deviationDisplay = m_deviationDisplay.GetRequest();
        state.deviationDisplayRange=m_deviationDisplay.GetRange();
        state.isDeviationDisplayReady = m_data && m_deviationDisplay.GetReady(m_data->GetDataGraph());
        if (m_data && GetDataRevisionRefValid(state.activeResult)) {
            const auto graph = m_data->GetDataGraph();
            const auto result = AlignmentData::GetResult(graph, state.activeResult);
            state.isCurrent =
                result &&
                AlignmentData::GetExpectationsCurrent(graph, result->record.expectations) &&
                AlignmentData::GetBinding(graph, result->record.input.scope).target ==
                    state.activeResult;
        }
        return state;
    }
    std::optional<AlignmentArchive> GetArchive(const DataRevisionRef &ref) const {
        if (!GetIsOwner() || !m_data)
            return {};
        const auto graph = m_data->GetDataGraph();
        const auto result = AlignmentData::GetResult(graph, ref);
        if (!result)
            return {};
        const auto recipe = std::dynamic_pointer_cast<const AlignmentData::RecipePayload>(
            graph.view->GetData(result->record.recipe)->payload);
        const auto transform = std::dynamic_pointer_cast<const Transform3DPayload>(
            graph.view->GetData(result->record.transform)->payload);
        if (!recipe || !transform)
            return {};
        return AlignmentArchive{1, result->record.algorithmVersion, recipe->recipe, result->record.input,
                                transform->GetSourceToTarget()};
    }
    std::optional<AlignmentReferenceSnapshot> GetReference(const DataRevisionRef &ref) const {
        if (!GetIsOwner() || !m_data) return {};
        return AlignmentData::GetReference(m_data->GetDataGraph(), ref);
    }
    std::optional<AlignmentDeviationSnapshot> GetDeviation(const DataRevisionRef &ref) const {
        if (!GetIsOwner() || !m_data) return {};
        return AlignmentDeviationDataStore::GetResult(m_data->GetDataGraph(), ref);
    }
    std::optional<InspectionSnapshot> GetInspection(const DataRevisionRef &ref) const {
        if (!GetIsOwner() || !m_data) return {};
        return AlignmentInspectionData::GetResult(m_data->GetDataGraph(),ref);
    }
    MetrologyReportResult GetReport(const MetrologyReportRequest &request) const {
        if (!GetIsOwner() || !m_data) return {};
        const auto graph=m_data->GetDataGraph();AlignmentReport::CurrentDisplay current;
        if(request.captureCurrentDisplay) {
            current.supplied=true;current.deviation=m_deviationDisplay.GetRequest();current.scene=m_sceneDisplay.GetRequest();
            if((current.deviation && current.deviation->isVisible && !m_deviationDisplay.GetReady(graph)) || (current.scene && !m_sceneDisplay.GetReady(graph)))
                return {AlignmentStatus::Stale,{},"Current display dependencies are stale."};
        }
        return AlignmentReport::Capture(graph,request,m_config,current);
    }
    std::optional<VoxelVolumeSnapshot> GetVoxelVolume(const DataRevisionRef &ref) const {
        if(!GetIsOwner() || !m_data)return {};return AlignmentVoxelVolumeData::GetResult(m_data->GetDataGraph(),ref);
    }
    std::optional<AlignmentDeviationSelection> GetDeviationSample(const DataRevisionRef &ref, std::uint64_t vertex) const {
        if (!GetIsOwner() || !m_data) return {};
        return AlignmentDeviationDisplayController::GetSelection(m_data->GetDataGraph(),ref,vertex);
    }
    std::optional<AlignmentSceneVertex> GetSceneVertex(const std::string &part,bool reference,std::uint64_t vertex) const {
        if(!GetIsOwner() || !m_data)return {};return m_sceneDisplay.GetVertex(m_data->GetDataGraph(),part,reference,vertex);
    }
    std::optional<AlignmentSceneItem> GetSceneItem(const std::string &part,const std::string &item) const {
        if(!GetIsOwner() || !m_data)return {};return m_sceneDisplay.GetItem(m_data->GetDataGraph(),part,item);
    }
    AlignmentState GetScopeState(const std::string &scope) const {
        if (!GetIsOwner() || !m_data)
            return {};
        auto state = GetState();
        const auto graph = m_data->GetDataGraph();
        const auto binding = AlignmentData::GetBinding(graph, scope);
        state.activeResult = binding.target.value_or(DataRevisionRef{});
        if(GetDataRevisionRefValid(state.modelPose.alignmentResult)) {
            const auto pose=AlignmentData::GetResult(graph,state.modelPose.alignmentResult);
            if(!pose || pose->record.input.scope!=scope)state.modelPose={};
        }
        const auto result = AlignmentData::GetResult(graph, state.activeResult);
        state.isCurrent =
            result && AlignmentData::GetExpectationsCurrent(graph, result->record.expectations);
        state.isDisplayReady =
            state.isCurrent && m_state.isDisplayReady && state.activeResult == m_state.activeResult;
        if (state.deviationDisplay) {
            const auto deviation = AlignmentDeviationDataStore::GetResult(graph,state.deviationDisplay->result);
            const auto alignment = deviation ? AlignmentData::GetResult(graph,deviation->alignmentResult) : nullptr;
            if (!alignment || alignment->record.input.scope != scope) {
                state.deviationDisplay.reset(); state.isDeviationDisplayReady = false;
            }
        }
        return state;
    }
    std::optional<AlignmentSnapshot> GetResult(const DataRevisionRef &ref) const {
        if (!GetIsOwner() || !m_data)
            return {};
        const auto graph = m_data->GetDataGraph();
        const auto result = AlignmentData::GetResult(graph, ref);
        if (!result)
            return {};
        const auto geometry = std::dynamic_pointer_cast<const AlignmentData::GeometryPayload>(
            graph.view->GetData(result->record.geometry)->payload);
        const auto table = std::dynamic_pointer_cast<const RecordTablePayload>(
            graph.view->GetData(result->record.residuals)->payload);
        if (!geometry || !table)
            return {};
        AlignmentSnapshot value{
            ref,
            result->record.transform,
            result->record.recipe,
            result->record.input,
            geometry->geometries,
            {},
            result->record.diagnostics,
            AlignmentData::GetExpectationsCurrent(graph, result->record.expectations)};
        const auto &columns = table->GetColumns();
        if (columns.size() != 6)
            return {};
        const auto *ids = std::get_if<DataArray<std::string>>(&columns[0].values);
        const auto *residuals = std::get_if<DataArray<double>>(&columns[1].values);
        const auto *tolerances = std::get_if<DataArray<double>>(&columns[2].values);
        const auto *kinds = std::get_if<DataArray<std::uint64_t>>(&columns[3].values);
        const auto *priorities = std::get_if<DataArray<std::uint64_t>>(&columns[4].values);
        const auto *used = std::get_if<DataArray<std::uint8_t>>(&columns[5].values);
        if (!ids || !residuals || !tolerances || !kinds || !priorities || !used ||
            !table->GetValid())
            return {};
        for (std::size_t i = 0; i < ids->size(); ++i) {
            if ((*kinds)[i] > 2 || (*priorities)[i] > 63 || (*used)[i] > 1)
                return {};
            value.residuals.push_back({(*ids)[i], static_cast<AlignmentConstraintKind>((*kinds)[i]),
                                       static_cast<std::uint32_t>((*priorities)[i]),
                                       (*residuals)[i], (*tolerances)[i], (*used)[i] != 0});
        }
        return value;
    }
    AlignmentAdmission SendRequest(AlignmentRequest request, AlignmentCallback callback) {
        if (!GetIsOwner() || !m_state.isAttached || m_isStopping)
            return {AlignmentAdmissionStatus::Unavailable, 0};
        if (m_isCommitting)
            return {AlignmentAdmissionStatus::Busy, 0};
        if (static_cast<unsigned>(request.action) > static_cast<unsigned>(AlignmentAction::SetSceneDisplay))
            return {};
        if ((request.sceneDisplay && request.action!=AlignmentAction::SetSceneDisplay) ||
            (request.voxelVolume && request.action != AlignmentAction::EvaluateVoxelVolume) ||
            (request.inspection && request.action != AlignmentAction::Inspect) ||
            (request.deviationDisplay && request.action != AlignmentAction::SetDeviationDisplay) ||
            (request.deviation && request.action != AlignmentAction::EvaluateSurface) ||
            (request.reference && request.action != AlignmentAction::ImportReference) ||
            (request.targetRequestId && request.action != AlignmentAction::Cancel) ||
            (GetDataRevisionRefValid(request.recipeRef) &&
             request.action != AlignmentAction::Start &&
             request.action != AlignmentAction::SaveRecipe) ||
            (GetDataRevisionRefValid(request.resultRef) &&
             request.action != AlignmentAction::Activate && request.action != AlignmentAction::ApplyModelPose) ||
            (GetDataRevisionRefValid(request.restoredNominal) &&
             request.action != AlignmentAction::Restore) ||
            (request.archive && request.action != AlignmentAction::Restore) ||
            (request.action != AlignmentAction::Start &&
             request.initialPoses != std::vector<AlignmentMatrix>{alignmentIdentity}))
            return {};
        if ((m_task || m_modelPose.GetPending()) && request.action != AlignmentAction::Cancel)
            return {AlignmentAdmissionStatus::Busy, 0};
        if (m_nextRequest == std::numeric_limits<std::uint64_t>::max())
            return {AlignmentAdmissionStatus::Unavailable, 0};
        const auto id = m_nextRequest + 1;
        AlignmentResult result;
        result.requestId = id;
        try {
            if(request.action==AlignmentAction::ApplyModelPose) {
                if(request.input || request.recipe || request.isVisible)return {};
                CommitGuard guard(m_isCommitting);
                const auto admission=m_modelPose.Begin(m_data->GetDataGraph(),request.resultRef,id,callback,m_config);
                if(admission.status==AlignmentAdmissionStatus::Accepted) { m_nextRequest=id;m_state.requestId=id;m_state.isBusy=true;NotifyOwner(m_host); }
                return admission;
            }
            if (request.action == AlignmentAction::Start || request.action == AlignmentAction::ImportReference ||
                request.action == AlignmentAction::EvaluateSurface || request.action == AlignmentAction::Inspect || request.action==AlignmentAction::EvaluateVoxelVolume) {
                std::shared_ptr<Task> task;
                if(request.action==AlignmentAction::EvaluateVoxelVolume) {
                    if(!request.voxelVolume || request.input || request.recipe || request.archive || request.isVisible)return {};
                    auto context=AlignmentVoxelVolumeData::Prepare(m_data->GetDataGraph(),std::move(*request.voxelVolume),m_config);
                    if(!context)return {};
                    task=std::make_shared<Task>();task->id=id;task->work=std::move(context->work);task->expectations=context->expectations;
                    task->volumeContext=std::move(context);task->work.cancelled=std::make_shared<std::atomic<bool>>(false);
                    task->callback=std::move(callback);
                } else if (request.action == AlignmentAction::Inspect) {
                    if (!request.inspection || request.input || request.recipe || request.archive || request.isVisible) return {};
                    auto context=AlignmentInspectionData::Prepare(m_data->GetDataGraph(),std::move(*request.inspection),m_config);
                    if (!context) return {};
                    task=std::make_shared<Task>(); task->id=id; task->work=std::move(context->work);
                    task->expectations=context->expectations; task->inspectionContext=std::move(context);
                    task->work.cancelled=std::make_shared<std::atomic<bool>>(false);
                     task->callback=std::move(callback);
                } else if (request.action == AlignmentAction::EvaluateSurface) {
                    if (!request.deviation || request.input || request.recipe || request.archive || request.isVisible)
                        return {};
                    auto context = AlignmentDeviationDataStore::Prepare(m_data->GetDataGraph(), *request.deviation, m_config);
                    if (!context) return {};
                    task = std::make_shared<Task>(); task->id = id;
                    task->work = std::move(context->work);
                    task->expectations = context->expectations;
                    task->deviationContext = std::move(context);
                    task->work.cancelled = std::make_shared<std::atomic<bool>>(false);

                    task->callback = std::move(callback);
                } else if (request.action == AlignmentAction::ImportReference) {
                    if (!request.reference || request.input || request.recipe || request.archive ||
                        request.isVisible || !AlignmentReferenceLoader::GetRequestValid(*request.reference))
                        return {};
                    task = std::make_shared<Task>();
                    task->id = id;
                    task->referenceRequest = std::move(request.reference);
                    task->referenceRequest->filePath = std::filesystem::absolute(
                        std::filesystem::u8path(task->referenceRequest->filePath)).lexically_normal().u8string();
                    task->work.config = m_config;
                    task->work.cancelled = std::make_shared<std::atomic<bool>>(false);

                    task->callback = std::move(callback);
                } else {
                    if (!request.input || request.recipe || request.archive || request.isVisible ||
                        GetDataRevisionRefValid(request.resultRef) || !GetDataRevisionRefValid(request.recipeRef))
                        return {};
                    task = BuildTask(request, id, std::move(callback));
                }
                if (!task)
                    return {};
                const auto roiGraph=m_data->GetDataGraph();
                const auto resolveRoi=[&](const std::optional<DataRevisionRef>& ref,const DataRevisionRef& source) {
                    if (!ref) return true;
                    const auto resolved=m_data->GetRoi(roiGraph,*ref,source);
                    if (resolved.error!=RoiError::None || !resolved.roi) return false;
                    task->work.rois[*ref]=resolved.roi;return true;
                };
                for (const auto& geometry:task->work.recipe.geometries)
                    if (!resolveRoi(geometry.region.roi,task->work.input.source)) return {};
                if (task->work.recipe.surfaceFit && task->work.recipe.surfaceFit->sourceRegion
                    && !resolveRoi(task->work.recipe.surfaceFit->sourceRegion->roi,task->work.input.source)) return {};
                if (task->deviationContext && !resolveRoi(task->deviationContext->snapshot.parameters->evaluationRoi,task->work.input.source)) return {};
                if (task->inspectionContext) for (const auto& geometry:task->inspectionContext->snapshot.plan->geometries)
                    if (!resolveRoi(geometry.fit.region.roi,geometry.source==InspectionGeometrySource::ReferenceSurface ? task->inspectionContext->snapshot.referenceData:task->work.input.source)) return {};
                auto readExpectations=task->expectations;
                for(const auto& entry:task->work.rois)for(const auto& ref:entry.second->GetDependencies()){DataExpectation e;e.entityId=ref.entityId;e.expectedGeneration=ref.generation;readExpectations.push_back(e);}
                auto readers=FeatureInternal::StartInputReads(m_data->GetDataGraph(),readExpectations,"metrology-alignment-reader");
                if (!readers) return {};
                task->readers=std::move(*readers);
                m_nextRequest = id;
                // 槽位先有唯一 owner；worker 只发布结果并通知 owner，不执行业务回调或显示。
                m_task = task;
                m_state.isBusy = true;
                m_state.requestId = id;
                try {
                    task->worker = std::thread([task, host = std::weak_ptr<FeatureHostControl>(m_host)] {
                        try {
                            if(task->volumeContext) {
                                task->volumeData=AlignmentVoxelVolume::Build(task->work,task->volumeContext->source,*task->volumeContext->snapshot.parameters);
                                task->candidate.diagnostics.status=task->volumeData.status;task->candidate.diagnostics.message=task->volumeData.message;
                            } else if (task->inspectionContext) {
                                task->inspectionData=AlignmentInspection::Build(task->work,*task->inspectionContext->snapshot.plan,
                                    task->inspectionContext->snapshot.sourceToTarget);
                                task->candidate.diagnostics.status=task->inspectionData.status;
                                task->candidate.diagnostics.message=task->inspectionData.message;
                            } else if (task->deviationContext) {
                                task->deviationData = AlignmentDeviation::Build(task->work,
                                    *task->deviationContext->snapshot.parameters, task->deviationContext->snapshot.sourceToTarget);
                                task->candidate.diagnostics.status = task->deviationData.status;
                                task->candidate.diagnostics.message = task->deviationData.message;
                                if (task->deviationData.status == AlignmentStatus::FullyDetermined) {
                                    // The context owns request metadata; use the same cancellation token as evaluation.
                                    task->deviationContext->work.cancelled = task->work.cancelled;
                                    if (!AlignmentDeviationDataStore::ValidateFieldData(*task->deviationContext, task->deviationData))
                                        task->candidate.diagnostics.status = AlignmentStatus::InternalError;
                                }
                            } else if (task->referenceRequest) {
                                task->referenceData = AlignmentReferenceLoader::Load(*task->referenceRequest, task->work);
                                task->candidate.diagnostics.status = task->referenceData.status;
                                task->candidate.diagnostics.message = task->referenceData.message;
                            } else task->candidate = AlignmentSolver::BuildResult(task->work);
                        } catch (...) {
                            task->candidate.diagnostics.status = AlignmentStatus::InternalError;
                        }
                        task->isDone.store(true, std::memory_order_release);
                        NotifyOwner(host);
                    });
                } catch (...) {
                    m_task.reset();
                    m_state.isBusy = false;
                    result.status = AlignmentStatus::InternalError;
                    SendComplete(std::move(task->callback), std::move(result));
                }
                return {AlignmentAdmissionStatus::Accepted, id};
            }
            if(request.action==AlignmentAction::SetSceneDisplay) {
                if(!request.sceneDisplay || request.input || request.recipe || request.archive || request.isVisible)return {};
                const auto graph = m_data->GetDataGraph();
                if (request.sceneDisplay->isVisible && !m_sceneDisplay.CanReuse(graph, *request.sceneDisplay))
                    return StartDisplay(id, graph, std::move(request), std::move(callback));
                CommitGuard guard(m_isCommitting);
                result = m_sceneDisplay.Set(*m_data, m_views.get(), m_config, *request.sceneDisplay);
                result.requestId = id;
            } else if (request.action == AlignmentAction::SetDeviationDisplay) {
                if (!request.deviationDisplay || request.input || request.recipe || request.archive || request.isVisible) return {};
                const auto graph = m_data->GetDataGraph();
                const auto deviation = AlignmentDeviationDataStore::GetResult(graph, request.deviationDisplay->result);
                if (!deviation) return {};
                if (deviation->isCurrent && !m_deviationDisplay.CanReuse(*deviation, *request.deviationDisplay))
                    return StartDisplay(id, graph, std::move(request), std::move(callback), deviation);
                CommitGuard guard(m_isCommitting);
                result = m_deviationDisplay.Set(*m_data,m_views.get(),m_config,*request.deviationDisplay);
                result.requestId = id;
            } else if (request.action == AlignmentAction::Cancel) {
                if(request.input || request.recipe || request.archive || request.isVisible)return {};
                if(m_modelPose.GetPending()) {
                    CommitGuard guard(m_isCommitting);
                    if(!m_modelPose.Cancel(request.targetRequestId))return {};
                } else {
                    if(!m_task || (request.targetRequestId && request.targetRequestId!=m_task->id))return {};
                    m_task->work.cancelled->store(true);
                }
                result.status = AlignmentStatus::Cancelled;
            } else if (request.action == AlignmentAction::SaveRecipe ||
                       request.action == AlignmentAction::Restore) {
                if (request.action == AlignmentAction::Restore) {
                    if (!request.archive || !request.input ||
                        !AlignmentData::GetInputValid(*request.input) || request.recipe ||
                        request.archive->schemaVersion != AlignmentArchive{}.schemaVersion ||
                        request.archive->algorithmVersion != AlignmentArchive{}.algorithmVersion ||
                        !AlignmentMath::Rigid(request.archive->sourceToTarget) ||
                        !GetDataRevisionRefValid(request.restoredNominal) ||
                        request.input->unit != request.archive->recipe.unit)
                        return {};
                    request.recipe = request.archive->recipe;
                    if (request.recipe->surfaceFit &&
                        !request.recipe->surfaceFit->referenceTriangles.empty() &&
                        request.restoredNominal != request.archive->recipe.nominalData)
                        return {};
                    if (request.recipe->prealignment &&
                        !request.recipe->prealignment->referenceTriangles.empty() &&
                        request.restoredNominal != request.archive->recipe.nominalData)
                        return {};
                    request.recipe->nominalData = request.restoredNominal;
                    const auto graph = m_data->GetDataGraph();
                    if (!GetSourceRelated(graph, request.input->mesh, request.input->source))
                        return {};
                    const auto meshData = graph.view->GetData(request.input->mesh);
                    const auto mesh =
                        meshData
                            ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload)
                            : nullptr;
                    if (!mesh || mesh->GetCoordinateFrame() != request.input->coordinateFrame)
                        return {};
                    if ((request.recipe->surfaceFit || request.recipe->prealignment) &&
                        !GetReferenceMesh(graph, *request.recipe, request.input->coordinateFrame))
                        return {};
                    for (const auto &spec : request.recipe->geometries) {
                        if ((!spec.region.vertexIds.empty() || spec.region.roi) &&
                            spec.region.pinnedMesh != request.input->mesh)
                            return {};
                    }
                    if (!request.recipe->fitPairs.empty() &&
                        request.recipe->exactMesh != request.input->mesh)
                        return {};
                    if (request.recipe->prealignment && !request.recipe->prealignment->sourceTriangles.empty() &&
                        request.recipe->exactMesh != request.input->mesh)
                        return {};
                    if (request.recipe->surfaceFit && request.recipe->surfaceFit->sourceRegion) {
                        const auto &region = *request.recipe->surfaceFit->sourceRegion;
                        if ((!region.vertexIds.empty() || region.roi) && region.pinnedMesh != request.input->mesh)
                            return {};
                    }
                    // 只恢复经显式修订映射校验的配方；旧顶点编号不能映射到新网格。
                    (void)AlignmentData::BuildExpectations(graph, *request.input, {},
                                                           request.restoredNominal);
                    request.input.reset();
                }
                if (!request.recipe || request.input || request.isVisible ||
                    GetDataRevisionRefValid(request.resultRef) ||
                    !AlignmentGeometryFit::GetRecipeValid(*request.recipe, m_config))
                    return {};
                result = SetRecipe(*request.recipe, request.recipeRef, id);
            } else if (request.action == AlignmentAction::SetVisibility) {
                if (!request.isVisible || request.recipe || request.input || request.archive)
                    return {};
                m_state.isOverlayVisible = *request.isVisible;
                ClearDisplay();
                if (*request.isVisible && GetState().isCurrent)
                    SetDisplay(m_state.activeResult);
                result.status = AlignmentStatus::FullyDetermined;
                result.isDisplayReady = m_state.isDisplayReady;
            } else if (request.action == AlignmentAction::Activate) {
                if (request.recipe || request.input || request.archive || request.isVisible ||
                    !GetDataRevisionRefValid(request.resultRef))
                    return {};
                result = SetActive(request.resultRef, id);
            } else if (request.action == AlignmentAction::Deactivate) {
                if (request.recipe || request.archive || request.isVisible || !request.input ||
                    !AlignmentData::GetInputValid(*request.input))
                    return {};
                const auto graph = m_data->GetDataGraph();
                const auto binding = AlignmentData::GetBinding(graph, request.input->scope);
                DataTransaction tx;
                tx.bindings.push_back({binding.name, binding.revision, true, binding.target, {}});
                {
                    CommitGuard guard(m_isCommitting);
                    try {
                        const auto commit = m_resultScopes.Commit(*m_data,std::move(tx));
                        result.status = commit.status == DataCommitStatus::Succeeded
                                            ? AlignmentStatus::FullyDetermined
                                            : AlignmentStatus::Stale;
                    } catch (...) {
                        const auto current =
                            AlignmentData::GetBinding(m_data->GetDataGraph(), request.input->scope);
                        if (current.target || current.revision != binding.revision + 1)
                            throw;
                        result.status = AlignmentStatus::FullyDetermined;
                    }
                }
                if (result.status == AlignmentStatus::FullyDetermined &&
                    binding.target == m_state.activeResult) {
                    m_state.activeResult = {};
                    m_state.isCurrent = false;
                    ClearDisplay();
                }
            }
            m_nextRequest = id;
            m_state.lastStatus = result.status;
        } catch (const std::invalid_argument &) {
            return {};
        } catch (...) {
            result.status = AlignmentStatus::InternalError;
            m_nextRequest = id;
        }
        SendComplete(std::move(callback), std::move(result));
        return {AlignmentAdmissionStatus::Accepted, id};
    }
    bool OnHostTick() override {
        [[maybe_unused]] const auto keepAlive = m_entryOwner
            ? m_entryOwner->weak_from_this().lock()
            : std::shared_ptr<MetrologyAlignmentHostFeature>{};
        if (!GetIsOwner() || !m_state.isAttached || m_isCommitting)
            return false;
        if (m_dirty && m_dirty->exchange(false, std::memory_order_acq_rel)) {
            CommitGuard guard(m_isCommitting);
            const auto graph = m_data->GetDataGraph();
            m_deviationDisplay.Refresh(graph);
            m_sceneDisplay.Refresh(graph);
            if (m_task && !AlignmentData::GetExpectationsCurrent(graph, m_task->expectations)) {
                m_task->isStale = true;
                m_task->work.cancelled->store(true);
            }
            if (GetDataRevisionRefValid(m_state.activeResult) && !GetState().isCurrent) {
                m_state.isCurrent = false;
                ClearDisplay();
            }
        }
        if(m_modelPose.GetPending()) {
            std::optional<AlignmentModelPose::Completion> completion;
            { CommitGuard guard(m_isCommitting);completion=m_modelPose.Tick(m_data->GetDataGraph()); }
            if(completion) {
                m_state.isBusy=bool(m_task);m_state.lastStatus=completion->result.status;
                SendComplete(std::move(completion->callback),std::move(completion->result));
                return true;
            }
        }
        if (!m_task || !m_task->isDone.load(std::memory_order_acquire))
            return true;
        if (!m_task->GetWorkerExited()) {
            NotifyOwner(m_host);
            return true;
        }
        auto task = std::move(m_task);
        if (task->worker.joinable())
            task->worker.join();
        m_state.isBusy = false;
        AlignmentResult result;
        result.requestId = task->id;
        result.recipe = task->recipeRef;
        result.diagnostics = task->candidate.diagnostics;
        result.status = result.diagnostics.status;
        if (task->isStale ||
            !AlignmentData::GetExpectationsCurrent(m_data->GetDataGraph(), task->expectations))
            result.status = AlignmentStatus::Stale;
        else if (task->work.cancelled->load() || m_isStopping)
            result.status = AlignmentStatus::Cancelled;
        else if (task->sceneDisplay || task->deviationDisplay) {
            if (result.status == AlignmentStatus::FullyDetermined) {
                try {
                    CommitGuard guard(m_isCommitting);
                    if (GetDisplayTargets() != task->displayTargets) {
                        result.status = AlignmentStatus::Stale;
                    } else if (task->sceneDisplay) {
                        result = m_sceneDisplay.Set(*m_data, m_views.get(), m_config,
                            *task->sceneDisplay, std::move(task->sceneProduct));
                    } else {
                        result = m_deviationDisplay.Set(*m_data, m_views.get(), m_config,
                            *task->deviationDisplay, std::move(task->deviationProduct));
                    }
                } catch (const std::invalid_argument& error) {
                    result.status = AlignmentStatus::InvalidInput;
                    result.diagnostics.message = error.what();
                } catch (...) {
                    result.status = AlignmentStatus::InternalError;
                }
                result.requestId = task->id;
                if (result.diagnostics.message.empty()) result.diagnostics.message = result.message;
            }
        }
        else if(task->volumeContext) {
            if(result.status==AlignmentStatus::FullyDetermined)SetVoxelVolume(*task,result);
        }
        else if (task->inspectionContext) {
            if (result.status==AlignmentStatus::FullyDetermined) SetInspection(*task,result);
        }
        else if (task->deviationContext) {
            if (result.status == AlignmentStatus::FullyDetermined)
                SetDeviation(*task, result);
        }
        else if (task->referenceRequest) {
            if (result.status == AlignmentStatus::FullyDetermined)
                SetReference(task->referenceData, result);
        }
        else if (task->candidate.hasSolution && (result.status == AlignmentStatus::FullyDetermined ||
                 result.status == AlignmentStatus::Underconstrained ||
                 result.status == AlignmentStatus::Conflicting ||
                 result.status == AlignmentStatus::NotConverged)) {
            try {
                auto tx = AlignmentData::BuildTransaction(
                    *m_data, task->work, task->recipeRef, task->candidate, task->expectations,
                    task->active, task->isActivationRequested, result.result, result.transform);
                DataCommitResult commit;
                {
                    CommitGuard guard(m_isCommitting);
                    commit = m_resultScopes.Commit(*m_data,std::move(tx));
                }
                if (commit.status != DataCommitStatus::Succeeded) {
                    result.status = commit.failureReason == DataCommitFailure::ExpectationFailed
                                        ? AlignmentStatus::Stale
                                        : AlignmentStatus::InternalError;
                    result.result = {};
                    result.transform = {};
                } else {
                    const auto graph = m_data->GetDataGraph();
                    result.isActivated =
                        AlignmentData::GetBinding(graph, task->work.input.scope).target ==
                            result.result &&
                        AlignmentData::GetExpectationsCurrent(graph, task->expectations);
                    if (result.isActivated) {
                        m_state.activeResult = result.result;
                        m_state.isCurrent = true;
                        ClearDisplay();
                        if (m_state.isOverlayVisible)
                            SetDisplay(result.result);
                    }
                    result.isDisplayReady = result.isActivated && m_state.isDisplayReady;
                }
            } catch (...) {
                // 对提交后抛异常的适配端口重新读取正式节点；存在时保留已发布事实。
                const auto graph = m_data->GetDataGraph();
                const auto published = AlignmentData::GetResult(graph, result.result);
                if (!published) {
                    result.result = {};
                    result.transform = {};
                    result.status = AlignmentStatus::InternalError;
                } else {
                    result.isActivated =
                        AlignmentData::GetBinding(graph, published->record.input.scope).target ==
                            result.result &&
                        AlignmentData::GetExpectationsCurrent(graph,
                                                              published->record.expectations);
                    if (result.isActivated) {
                        m_state.activeResult = result.result;
                        m_state.isCurrent = true;
                        ClearDisplay();
                    }
                }
            }
        }
        m_state.lastStatus = result.status;
        result.message = result.diagnostics.message;
        SendComplete(std::move(task->callback), std::move(result));
        return true;
    }

  private:
    using DisplayTarget = std::tuple<std::string, HostRenderViewRole, std::shared_ptr<OverlayService>>;

    std::vector<DisplayTarget> GetDisplayTargets() const {
        std::vector<DisplayTarget> targets;
        if (m_views) {
            for (const auto& view : m_views->GetViews(m_config.targetViews))
                targets.emplace_back(view.id, view.role, m_views->GetOverlayPort(view.id));
        }
        return targets;
    }

    struct Task final {
        std::uint64_t id = 0;
        AlignmentWork work;
        DataRevisionRef recipeRef;
        std::vector<DataExpectation> expectations;
        FeatureInternal::InputReads readers;
        DataBinding active;
        AlignmentCallback callback;
        AlignmentCandidate candidate;
        std::optional<AlignmentSceneDisplay> sceneDisplay;
        std::optional<AlignmentDeviationDisplay> deviationDisplay;
        std::vector<DisplayTarget> displayTargets;
        std::shared_ptr<const AlignmentSceneProduct> sceneProduct;
        std::shared_ptr<const AlignmentDeviationRenderData> deviationProduct;
        std::optional<AlignmentReferenceRequest> referenceRequest;
        AlignmentReferenceData referenceData;
        std::optional<AlignmentDeviationDataStore::Context> deviationContext;
        AlignmentDeviationData deviationData;
        std::optional<AlignmentInspectionData::Context> inspectionContext;
        InspectionData inspectionData;
        std::optional<AlignmentVoxelVolumeData::Context> volumeContext;
        VoxelVolumeData volumeData;
        std::atomic<bool> isDone{false};
        bool isStale = false, isActivationRequested = true;
        std::thread worker;

        bool GetWorkerExited() {
            return !worker.joinable() || WaitForSingleObject(worker.native_handle(), 0) == WAIT_OBJECT_0;
        }
    };
    AlignmentAdmission StartDisplay(std::uint64_t id, const DataGraphSnapshot& graph,
        AlignmentRequest request, AlignmentCallback callback,
        std::optional<AlignmentDeviationSnapshot> deviation = {})
    {
        auto task = std::make_shared<Task>();
        task->id = id;
        task->callback = std::move(callback);
        task->work.cancelled = std::make_shared<std::atomic<bool>>(false);
        task->displayTargets = GetDisplayTargets();
        if (task->displayTargets.empty()) return {AlignmentAdmissionStatus::Unavailable, 0};
        if (deviation) {
            const auto node = graph.view->GetData(deviation->result);
            const auto payload = node ? std::dynamic_pointer_cast<const AlignmentDeviationDataStore::Payload>(node->payload) : nullptr;
            if (!payload) return {};
            task->expectations = payload->expectations;
            task->expectations.push_back({DataExpectationKind::EntityHead, DataExpectationUse::Required, deviation->result.entityId,
                deviation->result.generation});
            const auto& display = *request.deviationDisplay;
            const std::optional<std::array<double, 2>> range = std::array<double, 2>{0, 0};
            if (!AlignmentDeviationColors::GetResolvedDisplay(display, *deviation, &range)) return {};
            task->deviationDisplay = std::move(request.deviationDisplay);
        } else {
            const auto& display = *request.sceneDisplay;
            const auto anchor = AlignmentResultSource::Read(graph, display.anchorAlignment, false);
            if (!anchor || display.parts.empty()) return {};
            task->expectations = anchor->expectations;
            const auto anchorTransform = std::dynamic_pointer_cast<const Transform3DPayload>(
                graph.view->GetData(anchor->transform)->payload);
            std::set<std::string> ids;
            std::set<DataRevisionRef> alignments;
            for (const auto& part : display.parts) {
                if (part.id.empty() || !ids.insert(part.id).second || !alignments.insert(part.alignmentResult).second ||
                    (!part.showMeasured && !part.showReference && !part.inspection) ||
                    (part.selectedItem && !part.inspection)) return {};
                const auto source = AlignmentResultSource::Read(graph, part.alignmentResult, part.showReference);
                if (!source) return {};
                const auto transform = std::dynamic_pointer_cast<const Transform3DPayload>(
                    graph.view->GetData(source->transform)->payload);
                if (source->input.unit != anchor->input.unit ||
                    source->input.coordinateFrame != anchor->input.coordinateFrame ||
                    transform->GetTargetFrame() != anchorTransform->GetTargetFrame()) return {};
                task->expectations.insert(task->expectations.end(), source->expectations.begin(), source->expectations.end());
                if (part.inspection) {
                    const auto inspection = AlignmentInspectionData::GetResult(graph, *part.inspection);
                    if (!inspection || !inspection->isCurrent || inspection->alignmentResult != part.alignmentResult ||
                        (part.selectedItem && std::none_of(inspection->plan->items.begin(), inspection->plan->items.end(),
                            [&](const auto& item) { return item.id == *part.selectedItem; }))) return {};
                    const auto node = graph.view->GetData(*part.inspection);
                    const auto payload = std::dynamic_pointer_cast<const AlignmentInspectionData::Payload>(node->payload);
                    task->expectations.insert(task->expectations.end(), payload->expectations.begin(), payload->expectations.end());
                    task->expectations.push_back({DataExpectationKind::EntityHead, DataExpectationUse::Required, part.inspection->entityId,
                        part.inspection->generation});
                }
            }
            if (display.selectedPart && !ids.count(*display.selectedPart)) return {};
            task->sceneDisplay = std::move(request.sceneDisplay);
        }
        auto readers = FeatureInternal::StartInputReads(graph, task->expectations, "metrology-display-reader");
        if (!readers) return {};
        task->readers = std::move(*readers);
        const auto retained = m_sceneDisplay.GetWorkingBytes();
        try {
            task->worker = std::thread([task, graph, deviation = std::move(deviation), config = m_config,
                                       retained, host = std::weak_ptr<FeatureHostControl>(m_host)] {
                auto& diagnostics = task->candidate.diagnostics;
                const auto cancelled = [&] { return task->work.cancelled->load(std::memory_order_relaxed); };
                try {
                    if (task->sceneDisplay) {
                        task->sceneProduct = AlignmentSceneDisplayController::Prepare(graph, config,
                            *task->sceneDisplay, task->displayTargets.size(), retained, cancelled);
                    } else {
                        task->deviationProduct = AlignmentDeviationDisplayController::Prepare(graph, *deviation,
                            *task->deviationDisplay, cancelled);
                    }
                    diagnostics.status = task->sceneProduct || task->deviationProduct
                        ? AlignmentStatus::FullyDetermined : AlignmentStatus::Stale;
                } catch (const std::invalid_argument& error) {
                    diagnostics.status = AlignmentStatus::InvalidInput;
                    diagnostics.message = error.what();
                } catch (const std::length_error& error) {
                    diagnostics.status = AlignmentStatus::ResourceExhausted;
                    diagnostics.message = error.what();
                } catch (const std::bad_alloc&) {
                    diagnostics.status = AlignmentStatus::ResourceExhausted;
                } catch (...) {
                    diagnostics.status = AlignmentStatus::InternalError;
                }
                task->isDone.store(true, std::memory_order_release);
                NotifyOwner(host);
            });
        } catch (...) {
            return {AlignmentAdmissionStatus::Unavailable, 0};
        }
        m_task = std::move(task);
        m_nextRequest = id;
        m_state.requestId = id;
        m_state.isBusy = true;
        return {AlignmentAdmissionStatus::Accepted, id};
    }

    void SetVoxelVolume(Task &task,AlignmentResult &result) {
        try {
            auto tx=AlignmentVoxelVolumeData::BuildTransaction(*m_data,*task.volumeContext,task.volumeData,result.voxelVolumeResult);
            DataCommitResult commit;
            { CommitGuard guard(m_isCommitting);commit=m_resultScopes.Commit(*m_data,std::move(tx)); }
            if(commit.status!=DataCommitStatus::Succeeded) {
                result.voxelVolumeResult={};result.status=commit.failureReason==DataCommitFailure::ExpectationFailed ? AlignmentStatus::Stale : AlignmentStatus::InternalError;
            }
        } catch(...) {
            try { if(AlignmentVoxelVolumeData::GetResult(m_data->GetDataGraph(),result.voxelVolumeResult))return; } catch(...) {}
            result.voxelVolumeResult={};result.status=AlignmentStatus::InternalError;
        }
    }
    void SetInspection(Task &task,AlignmentResult &result) {
        try {
            auto tx=AlignmentInspectionData::BuildTransaction(*m_data,*task.inspectionContext,task.inspectionData,result.inspectionResult);
            DataCommitResult commit;
            { CommitGuard guard(m_isCommitting); commit=m_resultScopes.Commit(*m_data,std::move(tx)); }
            if (commit.status!=DataCommitStatus::Succeeded) {
                result.inspectionResult={}; result.status=commit.failureReason==DataCommitFailure::ExpectationFailed ? AlignmentStatus::Stale : AlignmentStatus::InternalError;
            }
        } catch (...) {
            try { if (AlignmentInspectionData::GetResult(m_data->GetDataGraph(),result.inspectionResult)) return; } catch (...) {}
            result.inspectionResult={}; result.status=AlignmentStatus::InternalError;
        }
    }
    void SetDeviation(Task &task, AlignmentResult &result) {
        try {
            auto tx = AlignmentDeviationDataStore::BuildTransaction(*m_data, *task.deviationContext,
                task.deviationData, result.deviationResult);
            DataCommitResult commit;
            { CommitGuard guard(m_isCommitting); commit = m_resultScopes.Commit(*m_data, std::move(tx)); }
            if (commit.status != DataCommitStatus::Succeeded) {
                result.deviationResult = {};
                result.status = commit.failureReason == DataCommitFailure::ExpectationFailed
                    ? AlignmentStatus::Stale : AlignmentStatus::InternalError;
            }
        } catch (...) {
            try {
                if (AlignmentDeviationDataStore::GetResult(m_data->GetDataGraph(), result.deviationResult)) return;
            } catch (...) {}
            result.deviationResult = {}; result.status = AlignmentStatus::InternalError;
        }
    }
    void SetReference(const AlignmentReferenceData &reference, AlignmentResult &result) {
        DataRevisionRef meshRef;
        try {
            if (!reference.mesh || !reference.mesh->GetValid()) throw std::invalid_argument("Invalid imported mesh.");
            meshRef = {m_data->CreateDataEntityId(), 1};
            const DataRevisionRef sourceRef{m_data->CreateDataEntityId(), 1};
            auto metadata = reference.metadata;
            metadata.mesh = meshRef;
            const DataProvenance provenance{"metrology-alignment", "import-stl", "stl-reference-1", metadata.sha256};
            DataTransaction tx;
            tx.outputs.push_back({sourceRef.entityId, 0, AlignmentData::referenceType, {},
                                  std::make_shared<const AlignmentData::ReferencePayload>(std::move(metadata)), provenance});
            tx.outputs.push_back({meshRef.entityId, 0, DataTypes::surfaceMesh,
                                  {{"reference-source", sourceRef}}, reference.mesh, provenance});
            DataCommitResult commit;
            { CommitGuard guard(m_isCommitting); commit = m_resultScopes.Commit(*m_data, std::move(tx)); }
            if (commit.status == DataCommitStatus::Succeeded) result.referenceMesh = meshRef;
            else result.status = AlignmentStatus::InternalError;
        } catch (...) {
            // 发布成功后的观察者异常不能撤销导入事实；回读确认配对元数据与网格。
            try {
                if (AlignmentData::GetReference(m_data->GetDataGraph(), meshRef)) result.referenceMesh = meshRef;
                else result.status = AlignmentStatus::InternalError;
            } catch (...) { result.status = AlignmentStatus::InternalError; }
        }
    }
    struct OverlayBinding final {
        std::shared_ptr<OverlayService> port;
        std::shared_ptr<AlignmentOverlay> overlay;
    };
    static std::shared_ptr<const SurfaceMeshPayload> GetReferenceMesh(const DataGraphSnapshot &graph,
            const AlignmentRecipe &recipe, const std::string &coordinateFrame) {
        const auto nominal = graph.view ? graph.view->GetData(recipe.nominalData) : nullptr;
        const auto mesh = nominal ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(nominal->payload) : nullptr;
        if (!mesh || mesh->GetCoordinateFrame() != coordinateFrame) return {};
        const auto reference = AlignmentData::GetReference(graph, recipe.nominalData);
        const bool hasSource = std::any_of(nominal->inputs.begin(), nominal->inputs.end(),
            [](const DataInputRef &value) { return value.role == "reference-source"; });
        if ((hasSource && !reference) || (reference &&
            (reference->unit != recipe.unit || reference->frameId != recipe.targetFrameId))) return {};
        return mesh;
    }
    std::shared_ptr<Task> BuildTask(const AlignmentRequest &request, std::uint64_t id,
                                    AlignmentCallback callback) {
        if (!AlignmentData::GetInputValid(*request.input) || request.initialPoses.empty() ||
            request.initialPoses.size() > 8 ||
            !std::all_of(request.initialPoses.begin(), request.initialPoses.end(),
                         AlignmentMath::Rigid))
            return {};
        const auto graph = m_data->GetDataGraph();
        if (!graph.view)
            return {};
        const auto recipeData = graph.view->GetData(request.recipeRef),
                   meshData = graph.view->GetData(request.input->mesh);
        if (!recipeData || !meshData)
            return {};
        const auto recipe =
            std::dynamic_pointer_cast<const AlignmentData::RecipePayload>(recipeData->payload);
        const auto mesh = std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload);
        if (!recipe || !mesh || !AlignmentGeometryFit::GetRecipeValid(recipe->recipe, m_config) ||
            recipe->recipe.unit != request.input->unit ||
            mesh->GetCoordinateFrame() != request.input->coordinateFrame ||
            !GetSourceRelated(graph, request.input->mesh, request.input->source))
            return {};
        auto task = std::make_shared<Task>();
        task->id = id;
        task->recipeRef = request.recipeRef;
        task->work.input = *request.input;
        task->work.recipe = recipe->recipe;
        task->work.config = m_config;
        task->work.mesh = mesh;
        if (recipe->recipe.prealignment && request.initialPoses != std::vector<AlignmentMatrix>{alignmentIdentity})
            return {};
        if (recipe->recipe.surfaceFit || recipe->recipe.prealignment) {
            task->work.referenceMesh = GetReferenceMesh(graph, recipe->recipe, request.input->coordinateFrame);
            if (!task->work.referenceMesh) return {};
        }
        task->work.poses = request.initialPoses;
        task->work.cancelled = std::make_shared<std::atomic<bool>>(false);

        task->expectations = AlignmentData::BuildExpectations(
            graph, *request.input, request.recipeRef, recipe->recipe.nominalData);
        task->active = AlignmentData::GetBinding(graph, request.input->scope);
        task->callback = std::move(callback);
        task->isActivationRequested = request.isActivationRequested;
        return task;
    }
    AlignmentResult SetRecipe(const AlignmentRecipe &recipe, const DataRevisionRef &previous,
                              std::uint64_t id) {
        const auto graph = m_data->GetDataGraph();
        AlignmentResult result;
        result.requestId = id;
        std::vector<DataInputRef> inputs{{"nominal", recipe.nominalData}};
        for (std::size_t i = 0; i < recipe.geometries.size(); ++i)
            if (!recipe.geometries[i].region.vertexIds.empty() || recipe.geometries[i].region.roi)
                inputs.push_back(
                    {"selection-" + std::to_string(i), recipe.geometries[i].region.pinnedMesh});
        for (std::size_t i=0;i<recipe.geometries.size();++i) if(recipe.geometries[i].region.roi)
            inputs.push_back({"fit-roi-"+std::to_string(i),*recipe.geometries[i].region.roi});
        if (!recipe.fitPairs.empty())
            inputs.push_back({"correspondence", recipe.exactMesh});
        if (recipe.prealignment && !recipe.prealignment->sourceTriangles.empty())
            inputs.push_back({"prealignment-selection", recipe.exactMesh});
        if (recipe.surfaceFit && recipe.surfaceFit->sourceRegion &&
            (!recipe.surfaceFit->sourceRegion->vertexIds.empty() || recipe.surfaceFit->sourceRegion->roi))
            inputs.push_back({"surface-selection", recipe.surfaceFit->sourceRegion->pinnedMesh});
        if (recipe.surfaceFit && recipe.surfaceFit->sourceRegion && recipe.surfaceFit->sourceRegion->roi)
            inputs.push_back({"alignment-roi",*recipe.surfaceFit->sourceRegion->roi});
        DataTransaction tx;
        for (const auto &input : inputs) {
            if (!graph.view->GetData(input.source))
                throw std::invalid_argument("Recipe input is missing.");
        }
        DataEntityId entity;
        DataGeneration generation = 0;
        if (GetDataRevisionRefValid(previous)) {
            const auto old = graph.view->GetData(previous);
            if (!old || old->type != AlignmentData::recipeType ||
                previous.generation == std::numeric_limits<DataGeneration>::max())
                throw std::invalid_argument("Invalid recipe revision.");
            entity = previous.entityId;
            generation = previous.generation;
            if (graph.view->GetData({entity, generation + 1}))
                throw std::invalid_argument("Recipe is no longer current.");
        } else
            entity = m_data->CreateDataEntityId();
        tx.outputs.push_back({entity, generation, AlignmentData::recipeType, std::move(inputs),
                              std::make_shared<const AlignmentData::RecipePayload>(recipe),
                              DataProvenance{"metrology-alignment", "save-recipe",
                                             "metrology-alignment-1", "typed-recipe-payload"}});
        DataCommitResult commit;
        {
            CommitGuard guard(m_isCommitting);
            try {
                commit = m_resultScopes.Commit(*m_data,std::move(tx));
            } catch (...) {
                const auto published =
                    m_data->GetDataGraph().view->GetData({entity, generation + 1});
                if (!published || published->type != AlignmentData::recipeType)
                    throw;
                commit.status = DataCommitStatus::Succeeded;
            }
        }
        if (commit.status == DataCommitStatus::Succeeded) {
            result.status = AlignmentStatus::FullyDetermined;
            result.recipe = {entity, generation + 1};
        } else
            result.status = AlignmentStatus::InvalidInput;
        return result;
    }
    AlignmentResult SetActive(const DataRevisionRef &ref, std::uint64_t id) {
        AlignmentResult result;
        result.requestId = id;
        const auto graph = m_data->GetDataGraph();
        const auto value = AlignmentData::GetResult(graph, ref);
        if (!value) {
            result.status = AlignmentStatus::InvalidInput;
            return result;
        }
        const auto &record = value->record;
        result.diagnostics = record.diagnostics;
        result.status = record.diagnostics.status;
        if (record.diagnostics.status != AlignmentStatus::FullyDetermined ||
            !record.diagnostics.isQualityPassed)
            return result;
        if (!AlignmentData::GetExpectationsCurrent(graph, record.expectations)) {
            result.status = AlignmentStatus::Stale;
            return result;
        }
        const auto active = AlignmentData::GetBinding(graph, record.input.scope);
        DataTransaction tx;
        tx.expectations = record.expectations;
        tx.bindings.push_back({active.name, active.revision, true, active.target, ref});
        DataCommitResult commit;
        {
            CommitGuard guard(m_isCommitting);
            try {
                commit = m_resultScopes.Commit(*m_data,std::move(tx));
            } catch (...) {
                const auto current =
                    AlignmentData::GetBinding(m_data->GetDataGraph(), record.input.scope);
                if (current.target != ref || current.revision != active.revision + 1)
                    throw;
                commit.status = DataCommitStatus::Succeeded;
            }
        }
        result.isActivated =
            commit.status == DataCommitStatus::Succeeded &&
            AlignmentData::GetBinding(m_data->GetDataGraph(), record.input.scope).target == ref &&
            AlignmentData::GetExpectationsCurrent(m_data->GetDataGraph(), record.expectations);
        if (result.isActivated) {
            m_state.activeResult = ref;
            m_state.isCurrent = true;
            ClearDisplay();
            if (m_state.isOverlayVisible)
                SetDisplay(ref);
            result.result = ref;
            result.transform = record.transform;
            result.recipe = record.recipe;
            result.isDisplayReady = m_state.isDisplayReady;
        } else
            result.status = AlignmentStatus::Stale;
        return result;
    }
    void ClearDisplay() {
        for (auto i = m_overlays.rbegin(); i != m_overlays.rend(); ++i)
            i->port->RemoveOverlay(i->overlay);
        m_overlays.clear();
        m_state.isDisplayReady = false;
    }
    void SetDisplay(const DataRevisionRef &ref) {
        if (!m_views)
            return;
        std::vector<OverlayBinding> next;
        try {
            const auto graph = m_data->GetDataGraph();
            const auto result = AlignmentData::GetResult(graph, ref);
            if (!result)
                return;
            const auto geometry = std::dynamic_pointer_cast<const AlignmentData::GeometryPayload>(
                graph.view->GetData(result->record.geometry)->payload);
            const auto recipe = std::dynamic_pointer_cast<const AlignmentData::RecipePayload>(
                graph.view->GetData(result->record.recipe)->payload);
            const auto matrix = std::dynamic_pointer_cast<const Transform3DPayload>(
                graph.view->GetData(result->record.transform)->payload);
            if (!geometry || !recipe || !matrix)
                return;
            const auto meshData = graph.view->GetData(result->record.input.mesh);
            const auto mesh = meshData ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload) : nullptr;
            const auto poly =
                AlignmentOverlay::BuildData(matrix->GetSourceToTarget(), geometry->geometries,
                                            recipe->recipe, m_config.axisLength, mesh ? &mesh->GetPointValues() : nullptr);
            if (!poly)
                return;
            const auto views = m_views->GetViews(m_config.targetViews);
            if (views.empty())
                return;
            for (const auto &view : views) {
                if (view.role != HostRenderViewRole::Primary3D &&
                    view.role != HostRenderViewRole::Composite3D)
                    throw std::invalid_argument("Alignment overlay requires an explicit 3D view.");
                const auto port = m_views->GetOverlayPort(view.id);
                if (!port)
                    throw std::runtime_error("Overlay port unavailable.");
                auto overlay = std::make_shared<AlignmentOverlay>();
                overlay->SetInputData(poly);
                next.push_back({port, overlay});
                if (!port->AttachOverlay(overlay))
                    throw std::runtime_error("Overlay attach failed.");
            }
            m_overlays = std::move(next);
            m_state.isDisplayReady = true;
        } catch (...) {
            for (auto i = next.rbegin(); i != next.rend(); ++i)
                i->port->RemoveOverlay(i->overlay);
            m_state.isDisplayReady = false;
        }
    }
    AlignmentConfig m_config;
    AlignmentState m_state;
    bool m_isStopping = false;
    std::thread::id m_owner;
    // 公开 entry 恒等指针；不随 Detach 清空，供适配器注销与保活使用。
    // 构造期不能取 weak_from_this()（shared_ptr 尚未建立），保活在每次调用内取。
    MetrologyAlignmentHostFeature* m_entryOwner = nullptr;
    std::shared_ptr<TrustedDataPort> m_data;
    FeatureInternal::ResultScopes m_resultScopes;
    std::shared_ptr<FeatureViewDirectory> m_views;
    // 持有挂载端口；worker/observer 仍只捕获弱引用，解绑后不延长其生命期。
    std::shared_ptr<FeatureHostControl> m_host;
    std::shared_ptr<std::atomic<bool>> m_dirty;
    DataObserverId m_observer = 0;
    std::uint64_t m_nextRequest = 0;
    bool m_isCommitting = false;
    std::shared_ptr<Task> m_task;
    std::vector<OverlayBinding> m_overlays;
    AlignmentDeviationDisplayController m_deviationDisplay;
    AlignmentModelPose m_modelPose;
    AlignmentSceneDisplayController m_sceneDisplay;
};

MetrologyAlignmentHostFeature::MetrologyAlignmentHostFeature(AlignmentConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config))) {
    if (!m_impl->RegisterOwner(*this)) throw std::bad_alloc();
    sceneBytesReader.store([](const MetrologyAlignmentHostFeature& feature) {
        return feature.m_impl->GetSceneWorkingBytes();
    }, std::memory_order_relaxed);
}
std::size_t MetrologyInternal::GetSceneWorkingBytes(const MetrologyAlignmentHostFeature& feature) {
    return sceneBytesReader.load(std::memory_order_relaxed)(feature);
}
MetrologyAlignmentHostFeature::~MetrologyAlignmentHostFeature() noexcept = default;
std::string_view MetrologyAlignmentHostFeature::GetFeatureId() const noexcept {
    return "metrology-alignment";
}
FeatureDataContract MetrologyAlignmentHostFeature::Impl::GetDataContract() const {
    return {{{"mesh", DataFacets::surfaceMesh, true},
             {"recipe", {"org.mvvcvtk.metrology-alignment.recipe"}, true},
             {"volume", DataFacets::scalarGrid3D, false},
             {"labels", DataFacets::labelMap3D, false}},
            {{"recipe", AlignmentData::recipeType, {{"org.mvvcvtk.metrology-alignment.recipe"}}},
             {"geometry", AlignmentData::geometryType, {{"org.mvvcvtk.metrology-alignment.geometry"}}},
             {"residuals", DataTypes::recordTable, {DataFacets::tabularRecords}},
             {"result", AlignmentData::resultType, {{"org.mvvcvtk.metrology-alignment.result"}}},
             {"transform", DataTypes::transform3D, {DataFacets::transform3D}},
             {"reference-source", AlignmentData::referenceType, {{"org.mvvcvtk.metrology-alignment.reference"}}},
             {"reference-mesh", DataTypes::surfaceMesh, {DataFacets::surfaceMesh}},
             {"deviation", AlignmentDeviationDataStore::resultType, {{"org.mvvcvtk.metrology-alignment.deviation"}}},
             {"inspection", AlignmentInspectionData::resultType, {{"org.mvvcvtk.metrology-alignment.inspection"}}},
             {"voxel-volume", AlignmentVoxelVolumeData::resultType, {{"org.mvvcvtk.metrology-alignment.voxel-volume"}}}}};
}
AlignmentAdmission MetrologyAlignmentHostFeature::SendRequest(AlignmentRequest request,
                                                              AlignmentCallback onComplete) {
    const auto keepAlive = weak_from_this().lock();
    return m_impl->SendRequest(std::move(request), std::move(onComplete));
}
AlignmentState MetrologyAlignmentHostFeature::GetState() const {
    return m_impl->GetState();
}
AlignmentState MetrologyAlignmentHostFeature::GetScopeState(const std::string &scope) const {
    return m_impl->GetScopeState(scope);
}
std::optional<AlignmentSnapshot> MetrologyAlignmentHostFeature::GetResult(
    const DataRevisionRef &ref) const {
    return m_impl->GetResult(ref);
}
std::optional<AlignmentArchive> MetrologyAlignmentHostFeature::GetArchive(
    const DataRevisionRef &ref) const {
    return m_impl->GetArchive(ref);
}
std::optional<AlignmentReferenceSnapshot> MetrologyAlignmentHostFeature::GetReference(
    const DataRevisionRef &ref) const {
    return m_impl->GetReference(ref);
}

std::optional<AlignmentDeviationSnapshot> MetrologyAlignmentHostFeature::GetDeviation(const DataRevisionRef &ref) const {
    return m_impl->GetDeviation(ref);
}

std::optional<AlignmentDeviationSelection> MetrologyAlignmentHostFeature::GetDeviationSample(
    const DataRevisionRef &ref, std::uint64_t vertex) const {
    return m_impl->GetDeviationSample(ref,vertex);
}

std::optional<InspectionSnapshot> MetrologyAlignmentHostFeature::GetInspection(const DataRevisionRef &ref) const {
    return m_impl->GetInspection(ref);
}
MetrologyReportResult MetrologyAlignmentHostFeature::GetReport(const MetrologyReportRequest &request) const {
    return m_impl->GetReport(request);
}
std::optional<VoxelVolumeSnapshot> MetrologyAlignmentHostFeature::GetVoxelVolume(const DataRevisionRef &ref) const {
    return m_impl->GetVoxelVolume(ref);
}

std::optional<AlignmentSceneVertex> MetrologyAlignmentHostFeature::GetSceneVertex(const std::string &part,bool reference,std::uint64_t vertex) const {
    return m_impl->GetSceneVertex(part,reference,vertex);
}

std::optional<AlignmentSceneItem> MetrologyAlignmentHostFeature::GetSceneItem(const std::string &part,const std::string &item) const {
    return m_impl->GetSceneItem(part,item);
}

std::optional<AlignmentDeviationDisplay> MetrologyAlignmentHostFeature::GetDeviationDisplay(const DataRevisionRef& ref) const {
    return m_impl->GetDeviationDisplay(ref);
}
