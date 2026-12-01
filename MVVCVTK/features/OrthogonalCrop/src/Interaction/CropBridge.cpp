#include "Interaction/CropBridge.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Interaction/CropHistoryQueue.h"

#include "Algorithms/CropAlgorithm.h"
#include "App/Services/FeatureViewService.h"
#include "Host/Internal/FeatureViewLease.h"
#include "Interaction/CropBoxWidget.h"
#include "Interaction/CropCurveWidget.h"
#include "Interaction/CropPlaneWidget.h"
#include "Interaction/CropWidgetTarget.h"
#include "Render/CropShaderController.h"
#include "Render/CropGeometryOverlay.h"
#include "Render/Contracts/OverlayService.h"
#include "Routing/CropRouter.h"

#include <vtkImageData.h>
#include <vtkMath.h>
#include <vtkMatrix4x4.h>
#include <vtkMatrix3x3.h>
#include <vtkNew.h>
#include <vtkRenderer.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkWeakPointer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <future>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <Windows.h>
#endif

namespace {
constexpr double kVectorTolerance = 1.0e-12;

bool GetBoundsValid(const CropBoundsDouble6Array& bounds)
{
    return bounds[0] < bounds[1]
        && bounds[2] < bounds[3]
        && bounds[4] < bounds[5];
}

RenderInputStamp GetInputStamp(const CropInputSnapshot& input)
{
    RenderInputStamp stamp;
    if (input.data) {
        stamp.dataRevision = input.data->self;
    }
    return stamp;
}
CropPointClassification GetRootMaskClass(const CropInputSnapshot& input,const CropVectorDouble3Array& point,const CropVectorDouble3Array& error)
{
    if(!input.data)return CropPointClassification::PrecisionNotMet;
    const auto* image=dynamic_cast<const ImageGrid3DPayload*>(input.data->payload.get());
    if(!image)return CropPointClassification::Kept;
    const auto& geometry=image->GetGeometry();double matrix[9],inverse[9];
    for(int row=0;row<3;++row)for(int col=0;col<3;++col)matrix[row*3+col]=geometry.direction[row*3+col]*geometry.spacing[col];
    const auto determinant=vtkMatrix3x3::Determinant(matrix);
    if(!std::isfinite(determinant)||determinant==0)return CropPointClassification::PrecisionNotMet;
    vtkMatrix3x3::Invert(matrix,inverse);std::array<std::int64_t,3> low{},high{};bool outside=false;
    std::size_t cells=1;
    for(int row=0;row<3;++row) {
        double index=0,uncertainty=0;
        for(int col=0;col<3;++col) {
            if(!std::isfinite(point[col])||!std::isfinite(error[col])||error[col]<0)return CropPointClassification::PrecisionNotMet;
            index+=inverse[row*3+col]*(point[col]-geometry.origin[col]);
            uncertainty+=std::abs(inverse[row*3+col])*(error[col]+32*std::numeric_limits<double>::epsilon()
                *(std::abs(point[col])+std::abs(geometry.origin[col])));
        }
        const double a=std::nextafter(index-uncertainty,-INFINITY),b=std::nextafter(index+uncertainty,INFINITY);
        if(!std::isfinite(a)||!std::isfinite(b))return CropPointClassification::PrecisionNotMet;
        const double minimum=double(geometry.extent[row*2])-0.5,maximum=double(geometry.extent[row*2+1])+0.5;
        if(b<minimum||a>maximum)return CropPointClassification::Removed;
        outside=outside||a<minimum||b>maximum;
        low[row]=static_cast<std::int64_t>(std::clamp(std::floor(a+0.5),double(geometry.extent[row*2]),double(geometry.extent[row*2+1])));
        high[row]=static_cast<std::int64_t>(std::clamp(std::floor(b+0.5),double(geometry.extent[row*2]),double(geometry.extent[row*2+1])));
        const auto count=static_cast<std::size_t>(high[row]-low[row]+1);
        if(count>4096/cells)cells=4097;else cells*=count;
    }
    const auto& mask=image->GetValidityMask();
    if(!mask)return outside?CropPointClassification::BoundaryBand:CropPointClassification::Kept;
    if(cells>4096)return CropPointClassification::PrecisionNotMet;
    bool kept=false,removed=outside;
    for(auto z=low[2];z<=high[2];++z)for(auto y=low[1];y<=high[1];++y)for(auto x=low[0];x<=high[0];++x) {
        const auto offset=(static_cast<std::size_t>(z-geometry.extent[4])*geometry.dimensions[1]
            +static_cast<std::size_t>(y-geometry.extent[2]))*geometry.dimensions[0]+static_cast<std::size_t>(x-geometry.extent[0]);
        if(offset>=mask->size())return CropPointClassification::PrecisionNotMet;
        if((*mask)[offset])kept=true;else removed=true;
        if(kept&&removed)return CropPointClassification::BoundaryBand;
    }
    return kept?CropPointClassification::Kept:CropPointClassification::Removed;
}
CropFailure GetPreviewFailure(RenderEffectFailure failure) {
    if(failure==RenderEffectFailure::PrecisionNotMet)return CropFailure::PrecisionNotMet;
    if(failure==RenderEffectFailure::ResourceLimit)return CropFailure::ResourceLimit;
    return CropFailure::PreviewNotReady;
}
// D-14: lease verification is port-driven. A target that carries a live
// internal lease is checked; a Host-owned request with an empty/expired lease
// fails closed; hosts without a lease port have no lease contract.
bool GetTargetLeaseReady(const CropOverlayTarget& target) {
    if (const auto internal=target.internalLease.lock())
        return internal->GetIsActive()&&internal->GetIsOwnerThread();
    return !target.requiresInternalLease;
}
std::shared_ptr<const void> GetTargetLeaseIdentity(const CropOverlayTarget& target) {
    if (const auto internal=target.internalLease.lock()) return internal;
    return {};
}

}



namespace {
struct SourceCommitGate final { void* owner=nullptr;bool isPending=false; };
}
class CropBridge::SourceCommit::Impl final {
public:
    std::weak_ptr<SourceCommitGate> gate;
    CropHistory::Stage stage;
    CropShaderPayload payload;
    std::vector<std::shared_ptr<CropShaderEffect>> effects;
    bool isQueued=false;
    bool isCommitted=false;
    ~Impl() {
        if(!isCommitted)for(const auto& effect:effects)effect->ClearSourcePreview(payload.revision);
        if(const auto owner=gate.lock())owner->isPending=false;
    }
};

class CropBridge::Impl final {
public:
    std::function<void()> onWorkAvailable;


    struct TargetBinding final {
        std::shared_ptr<FeatureViewService> service;
        std::shared_ptr<CropShaderEffect> effect;
    };

    struct PendingShader final {
        std::optional<CropHistory::Stage> stage;
        CropShaderPayload payload;
        std::vector<TargetBinding> targets;
        std::vector<TargetBinding> retiredTargets;
        std::shared_ptr<FeatureViewService> nextReferenceService;
        vtkWeakPointer<vtkRenderWindowInteractor> nextInteractor;
        bool isTargetRebind = false;
        vtkWeakPointer<vtkRenderer> nextRenderer;
        std::vector<bool> renderRequested;
        std::vector<CropOverlayTarget> geometryTargets;
    };

    struct BuildTask final {
        std::shared_future<CropMaterializationCandidate> result;
        std::thread worker;
        CropCandidateCallback callback;
        CropBuildParams params;
        std::shared_ptr<std::atomic<bool>> isCancelled;
        std::shared_ptr<std::atomic<std::uint64_t>> phase;
    };

    Impl();
    ~Impl();

    std::shared_ptr<RenderEffect> GetViewEffect(const FeatureViewService* service) const {
        for(const auto& target:m_targets)if(target.service.get()==service)return target.effect;return {};
    }
    bool StartView(const CropViewRequest& request);
    bool StartView(
        const CropViewRequest& request,
        CropInputSnapshot input);
    bool ClearBindings();
    bool SetCropInput(CropInputSnapshot input);
    bool GetOwnerReady() const { return m_ownerThread == std::this_thread::get_id(); }
    CropEditAdmission SendRequest(CropEditRequest request, bool discardDraft = false, bool pageDraft = false);
    std::vector<CropNodeId> GetDraftNodes(CropNodeId anchor) const;
    CropEditAdmission SendWidgetEdit(CropEditRequest request);
    void ClearFinishedDraft() noexcept;
    std::optional<CropViewPreviewInternal> GetViewStateInternal(
        const FeatureViewService* service) const {
        const auto target=std::find_if(m_targets.begin(),m_targets.end(),[service](const auto& value){return value.service.get()==service;});
        if(target==m_targets.end()||!target->effect)return std::nullopt;
        const auto history=m_tree.GetSnapshot(0,0);
        CropViewPreviewInternal result;result.requestedHead=history.requestedHead;result.appliedHead=history.appliedHead;
        result.renderedHead=target->effect->GetRenderedNode();result.effect=target->effect->GetState();
        if(result.renderedHead&&!m_tree.GetNode(result.renderedHead))result.renderedHead=0;
        result.precision=target->effect->GetCoordinatePrecision();
        result.isRenderPending=result.effect.isRenderPending||result.renderedHead!=result.appliedHead;
        return result;
    }
    CropPreviewPrecision GetPreviewPrecision(const FeatureViewService* service,const std::vector<CropVectorDouble3Array>& points) const {
        CropPreviewPrecision result;result.documentId=m_tree.GetDocumentId();result.stateRevision=m_tree.GetRevision();
        if(points.size()>256){result.failureReason=CropFailure::ResourceLimit;return result;}
        const auto target=std::find_if(m_targets.begin(),m_targets.end(),[service](const auto& value){return value.service.get()==service;});
        if(target==m_targets.end()||!target->effect)return result;
        const auto stamp=target->service->GetRenderInputStamp();
        if(!stamp||!m_input.data||stamp->dataRevision!=m_input.data->self){result.failureReason=CropFailure::SourceMismatch;return result;}
        result=target->effect->GetPreviewPrecision(points);result.documentId=m_tree.GetDocumentId();result.stateRevision=m_tree.GetRevision();
        if(!m_tree.GetNode(result.renderedHead)){result.failureReason=CropFailure::PreviewNotReady;result.renderedHead=0;result.samples.clear();return result;}
        if(result.failureReason!=CropFailure::None)return result;
        result.keptCount=result.removedCount=result.boundaryBandCount=result.precisionNotMetCount=0;
        for(std::size_t i=0;i<points.size();++i) {
            const auto root=GetRootMaskClass(m_input,points[i],result.coordinates.inputError);auto& value=result.samples[i];
            if(root==CropPointClassification::Removed)value=root;
            else if(value!=CropPointClassification::Removed) {
                if(root==CropPointClassification::PrecisionNotMet)value=root;
                else if(root==CropPointClassification::BoundaryBand&&value!=CropPointClassification::PrecisionNotMet)value=root;
            }
            switch(value) {
                case CropPointClassification::Kept:++result.keptCount;break;
                case CropPointClassification::Removed:++result.removedCount;break;
                case CropPointClassification::BoundaryBand:++result.boundaryBandCount;break;
                case CropPointClassification::PrecisionNotMet:++result.precisionNotMetCount;break;
            }
        }
        return result;
    }
    CropNodeId GetRenderedHead() const {
        CropNodeId result=0;bool first=true;
        for(const auto& target:m_targets) {
            const auto node=target.effect?target.effect->GetRenderedNode():0;
            if(first){result=node;first=false;}else if(result!=node)return 0;
        }
        return result&&m_tree.GetNode(result)?result:0;
    }
    CropHistorySnapshot GetHistory(CropNodeId after,std::size_t limit) const {
        auto history=m_tree.GetSnapshot(after,limit);history.renderedHead=GetRenderedHead();return history;
    }
    std::vector<CropNodeId> GetAppliedPathIds() const;
    void DetachPageDraft() noexcept { m_pageDraftNodes.clear(); }
    CropPruneImpact GetPruneImpact(const CropPruneRequest& request) const { return m_tree.GetPruneImpact(request); }
    std::optional<CropNodeSnapshot> GetNode(CropNodeId node) const { return m_commands.GetNode(m_tree,node); }
    std::optional<CropEditOutcome> GetOutcome(CropRequestId id) const { return m_commands.GetOutcome(id); }
    const CropInputSnapshot& GetSource() const { return m_input; }
    void ForgetOutcome(CropRequestId id) { m_commands.ForgetOutcome(id); }
    bool GetResultsValid(const std::vector<CropResultRecord>& results) const { return m_tree.GetResultsValid(results); }
    void SetResults(std::vector<CropResultRecord>&& results) noexcept;
    const CropResultRecord* FindInputSource(DataRevisionRef output) const;
    bool SetInputSource(std::optional<DataRevisionRef> output);
    std::optional<CropResultRecord> GetInputSourceResult() const;
    std::optional<DataRevisionRef> GetParentOutput(CropNodeId nodeId) const { return m_tree.GetParentOutput(nodeId); }
    CropNodeId GetInputSourceNode() const;
    void SetSourceCommitFailed(std::unique_ptr<SourceCommit::Impl> prepared,CropFailure failure);
    CropDocumentArchive GetArchive() const;
    CropFailure SetArchive(const CropDocumentArchive& archive,std::vector<CropNodeMapping>& mappings);
    bool ClearDocument();
    bool CancelPending();
    bool GetSourceTransitionNeeded() const { return !m_commands.GetIsEmpty() && !m_pendingShader && !GetTargetsReady() && !m_sourceGate->isPending; }
    CropFailure preparationFailure=CropFailure::PreviewNotReady;
    std::unique_ptr<SourceCommit::Impl> BuildSourceCommit(CropNodeId nodeId,bool isQueued);
    bool GetSourceCommitReady(const SourceCommit::Impl& prepared) const noexcept;
    void SetSourceCommit(std::unique_ptr<SourceCommit::Impl> prepared) noexcept;

    bool RefreshWidgetTransform();
    bool SwitchCrop(CropShape geometryType);
    bool SetCropMode(CropRemovalMode removalMode);
    bool PreviousCrop();
    bool NextCrop();
    bool SetCropNode(CropNodeId nodeId);
    bool ExitCrop();
    bool GetCropActive() const;
    bool GetCropBound() const;
    CropHistoryState GetCropHistory() const;
    std::optional<std::vector<CropOpItem>> GetCropOperations() const;
    bool GetShaderTickNeeded() const;
    bool SendShaderCommit();
    bool BuildCropResult(
        CropNodeId nodeId,
        CropCandidateCallback onComplete,CropBuildOptions options={},CropRequestId requestId=0,RoiReadSnapshot roi={});
    bool GetBuildTickNeeded() const;
    HostInternal::FeatureOperationState GetExecutionState() const;
    bool SendBuildResult();
    bool GetLeaseReady() const;

public:
    friend class CropBridge;
    std::vector<EffectiveBinding> inputBindings;
    bool hasInputGesture=false;
    bool needsInputCleanup=false;
    void ApplyInputBindings(){if(inputBindings.empty()||hasInputGesture||m_hasDrag)return;m_boxWidget.SetInputBindings(inputBindings);m_planeWidget.SetInputBindings(inputBindings);m_curveWidget.SetInputBindings(inputBindings);}
private:
    bool StartBuildTask(std::packaged_task<CropMaterializationCandidate()> task,
        CropBuildParams params, std::shared_ptr<std::atomic<bool>> isCancelled, CropCandidateCallback onComplete);
    bool StartViewInput(
        const CropViewRequest& request,
        std::optional<CropInputSnapshot> input);
    void OnBoxWidget(CropInteractionPhase phase);
    void OnPlaneWidget(CropInteractionPhase phase);
    void OnCurveWidget(CropInteractionPhase phase);
    bool SetCandidate(CropOpItem operation);
    bool SendNextOp();
    bool SetShader(CropHistory::Stage stage);
    CropFailure m_previewFailure=CropFailure::PreviewNotReady;
    void FailPending(CropFailure failure);
    CropEditRequest BuildEditRequest(CropEditKind kind,CropNodeId node) const;
    std::uint64_t CreateShaderRevision() noexcept;
    std::optional<CropOpItem> BuildBoxOp();
    std::optional<CropOpItem> BuildPlaneOp();
    std::optional<CropOpItem> BuildCurveOp();
    void SetGeometryViews();
    void ClearGeometryViews();
    void SetGeometryTargets(const std::vector<CropOverlayTarget>& targets) {
        const bool same=targets.size()==m_geometryTargets.size()
            && std::equal(targets.begin(),targets.end(),m_geometryTargets.begin(),[this](const auto& a,const auto& b) {
                const auto lease=GetTargetLeaseIdentity(a);
                const auto other=GetTargetLeaseIdentity(b);
                const auto first=a.view ? a.view->GetRenderInputStamp() : std::optional<RenderInputStamp>{};
                const auto second=b.view ? b.view->GetRenderInputStamp() : std::optional<RenderInputStamp>{};
                return !a.viewId.empty() && a.viewId==b.viewId && a.role==b.role
                    && lease && other && lease.get()==other.get()
                    && GetTargetLeaseReady(a) && first && second
                    && *first==GetInputStamp(m_input) && *second==*first;
            });
        if(same)return;
        ClearGeometryViews(); m_geometryTargets=targets;
    }
    bool GetOpSame(
        const CropOpItem& first,
        const CropOpItem& second) const;
    CropBoundsDouble6Array GetWorldBounds() const;
    CropBoundsDouble6Array GetWidgetWorldBounds() const;
    std::optional<CropMatrixDouble16Array> GetWorldToInput() const;
    bool SetBoxOperation(const CropOpItem& operation);
    void SetPlaneOperation(const CropOpItem& operation);
    bool SetCurveOperation(const CropOpItem& operation);
    struct SliceHandle {
        std::optional<std::array<int, 2>> boxFace;
        int cylinderCap = 0;
    };
    CropGeometryOverlay* FindSliceOverlay(std::string_view viewId) const;
    std::optional<SliceHandle> PickSliceHandle(CropGeometryOverlay& overlay, const InteractionEvent& event) const;
    InteractionResult SendSliceInput(const InteractionEvent& event);
    bool GetShaderCommitted() const;
    bool GetTargetsReady() const;
    bool SetInteraction(
        const InteractionSource& source,
        bool isInteracting);
    bool ClearDragSources();
    bool ClearInteractions();
    bool SetWidgetActive(bool isActive);
    bool SetWidgetContext(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer, bool clearCommit,
        CropInputSnapshot* initialInput = nullptr);
    std::array<const InteractionSource*, 4> InteractionSources() const noexcept;
    bool RetireReboundInteractions(bool clearCommit);
    void ClearShaderStage();
    void ClearShader();
    void ClearTargets();
    CropMaterializationCandidate BuildResultFailure(
        const CropBuildParams& params,
        CropFailure failureReason,
        const char* message) const;

    CropRouter m_buildRouter;
    vtkWeakPointer<vtkRenderWindowInteractor> m_widgetInteractor;
    vtkWeakPointer<vtkRenderer> m_widgetRenderer;
    CropCurveWidget m_curveWidget;
    CropBoxWidget m_boxWidget;
    CropPlaneWidget m_planeWidget;
    CropInputSnapshot m_input;
    std::shared_ptr<FeatureViewService> m_referenceService;
    // D-14 source-only lease; empty when the Host exposed no lease port.
    std::weak_ptr<const HostInternal::FeatureViewLease> m_internalLease;
    bool m_hasInternalLease = false;
    std::vector<TargetBinding> m_targets;
    struct GeometryBinding final {
        CropOverlayTarget target;
        std::shared_ptr<CropGeometryOverlay> overlay;
    };
    std::vector<CropOverlayTarget> m_geometryTargets;
    std::vector<GeometryBinding> m_geometryBindings;
    std::shared_ptr<SourceCommitGate> m_sourceGate=std::make_shared<SourceCommitGate>();
    CropHistory m_tree;
    CropHistoryQueue m_commands;
    // 仅为当前已应用路径的渲染缓存，不能用于查找或改写历史。
    std::vector<CropOpItem> m_activePath;
    struct SliceDrag final {
        std::string viewId;
        SliceHandle handle;
        CropVectorDouble3Array start;
        CropOpItem original;
        CropMatrixDouble16Array worldToInput;
        bool isFinishing = false;
    };
    std::optional<SliceDrag> m_sliceDrag;
    CropNodeId m_editNode = 0;
    // The first ID is the page's anchor. Keep admitted widget edits in the
    // same round even after Exit clears the widget's current edit node.
    std::vector<CropNodeId> m_pageDraftNodes;
    std::optional<DataRevisionRef> m_inputSourceOutput;
    std::shared_ptr<const DataInternal::DataResourceLease> m_sourceLease;
    const std::thread::id m_ownerThread = std::this_thread::get_id();
    CropShaderPayload m_activePayload;
    std::optional<PendingShader> m_pendingShader;
    std::optional<BuildTask> m_buildTask;
    std::optional<CropOpItem> m_dragStart;
    CropShape m_geometryType = CropShape::Box;
    CropRemovalMode m_removalMode = CropRemovalMode::None;
    InteractionSource m_boxSource{ "OrthogonalCrop", "" };
    InteractionSource m_planeSource{ "OrthogonalCrop", "" };
    InteractionSource m_curveSource{ "OrthogonalCrop", "" };
    InteractionSource m_commitSource{ "OrthogonalCrop", "" };
    std::array<bool, 4> m_liveInteractions{};
    bool m_hasDrag = false;
    std::uint64_t m_nextRevision = 1;
    bool m_isActive = false;
    bool m_isAccepting = true;
};

CropBridge::Impl::Impl()
{
    m_sourceGate->owner=this;
    const std::string bridgeId = std::to_string(
        reinterpret_cast<std::uintptr_t>(this));
    m_boxSource.channelId = bridgeId + ":Box";
    m_planeSource.channelId = bridgeId + ":Plane";
    m_curveSource.channelId = bridgeId + ":Curve";
    m_curveWidget.SetCallback([this](CropInteractionPhase phase){OnCurveWidget(phase);});
    m_curveWidget.SetRenderCallback([this] {
        if(GetLeaseReady()&&m_referenceService)(void)m_referenceService->SetRenderNeeded();
    });
    m_curveWidget.SetContextGate([this] {
        if(!GetLeaseReady()||!m_isActive||m_buildTask||m_sourceGate->isPending)return false;
        for(const auto& result:m_tree.GetResults())if(result.status==CropResultStatus::Building)return false;
        return !RefreshWidgetTransform();
    });
    m_commitSource.channelId = bridgeId + ":Commit";
    m_boxWidget.SetBoundsCallback(
        [this](const CropBoundsDouble6Array&, const CropInteractionPhase phase) {
            OnBoxWidget(phase);
        });
    m_planeWidget.SetPlaneCallback(
        [this](const CropVectorDouble3Array&, const CropVectorDouble3Array&, const CropInteractionPhase phase) {
            OnPlaneWidget(phase);
        });
}

CropBridge::Impl::~Impl()
{
    m_widgetInteractor = nullptr;
    m_widgetRenderer = nullptr;
    m_sourceGate->owner=nullptr;
    m_isAccepting = false;
    m_isActive = false;
    m_hasDrag = false;
    const bool hasBindings = m_referenceService || !m_targets.empty();
    if (hasBindings) {
        (void)ClearInteractions();
        m_boxWidget.SetEnabled(false);
        m_planeWidget.SetEnabled(false);
        m_curveWidget.SetEnabled(false);
        m_curveWidget.SetContext(nullptr,nullptr);
        (void)m_boxWidget.SetInteractor(nullptr, nullptr);
        (void)m_planeWidget.SetInteractor(nullptr, nullptr);
        ClearShader();
        ClearTargets();
    }
    if (m_buildTask) {
        m_buildTask->isCancelled->store(true, std::memory_order_release);
        if (m_buildTask->worker.joinable()) {
            m_buildTask->worker.join();
        }
        m_buildTask.reset();
    }
}

bool CropBridge::Impl::StartView(const CropViewRequest& request)
{
    return StartViewInput(request, std::nullopt);
}

bool CropBridge::Impl::StartView(
    const CropViewRequest& request,
    CropInputSnapshot input)
{
    return StartViewInput(
        request,
        std::optional<CropInputSnapshot>{ std::move(input) });
}

bool CropBridge::Impl::StartViewInput(
    const CropViewRequest& request,
    std::optional<CropInputSnapshot> input)
{
    const auto internalLease = request.internalLease.lock();
    const bool isLeaseReady = internalLease
        ? (internalLease->GetIsActive() && internalLease->GetIsOwnerThread())
        : !request.requiresInternalLease;
    if (!m_isAccepting
        || m_sourceGate->isPending
        || m_buildTask
        || !GetOwnerReady()
        || !isLeaseReady
        || !IsCropWidgetTarget(request.interactor, request.renderer)
        || !request.referenceService
        || (input && !CropAlgorithm::GetInputValid(*input))) {
        return false;
    }
    if (m_referenceService && (m_hasInternalLease || internalLease)) {
        const auto currentInternal = m_internalLease.lock();
        if (m_hasInternalLease != static_cast<bool>(internalLease)) return false;
        if (currentInternal && currentInternal.get() != internalLease.get()) return false;
    }
    const auto publishLease = [&] {
        m_internalLease = request.internalLease;
        m_hasInternalLease = request.requiresInternalLease || static_cast<bool>(internalLease);
    };
    if(request.isCandidateOnly&&!m_targets.empty())return false;
    const bool isInputChanged = input && !m_input.data;
    if (input && m_input.data && input->data->self != m_input.data->self) return false;

    std::vector<std::shared_ptr<FeatureViewService>> targetServices;
    for (const auto& service : request.targetServices) {
        if (!service) {
            continue;
        }
        const auto duplicate = std::find_if(
            targetServices.begin(),
            targetServices.end(),
            [&service](const auto& current) { return current.get() == service.get(); });
        if (duplicate == targetServices.end()) {
            targetServices.push_back(service);
        }
    }
    if (targetServices.empty() && !input) {
        targetServices.push_back(request.referenceService);
    }
    if (targetServices.empty()) {
        return false;
    }
    const bool isSameReference =
        m_referenceService.get()
        == request.referenceService.get();
    const bool isSameTargets =
        targetServices.size() == m_targets.size()
        && std::all_of(
            targetServices.begin(),
            targetServices.end(),
            [this](const auto& service) {
                return std::any_of(
                    m_targets.begin(),
                    m_targets.end(),
                    [&service](const auto& target) {
                        return target.service.get()
                            == service.get();
                    });
            });
    if (m_pendingShader) {
        // 历史前缀正在换代时，同一视图的 Start 只是恢复编辑连接；
        // 它不能因为 GPU revision 尚未提交而拒绝后续 Box/Plane 手势。
        if (!isInputChanged
            && !m_pendingShader->isTargetRebind
            && (m_isActive || GetShaderCommitted())
            && isSameReference && isSameTargets) {
            if (!SetWidgetContext(request.interactor, request.renderer, false)) return false;
            publishLease();
            m_isActive = true;
            return true;
        }
        return false;
    }

    std::vector<TargetBinding> targets;
    std::vector<TargetBinding> createdTargets;
    const auto discardCreatedTargets = [&] {
        if (!request.isCandidateOnly) {
            for (const auto& created : createdTargets) {
                (void)created.service->DetachRenderEffect(created.effect.get());
            }
        }
    };
    for (const auto& service : targetServices) {
        const auto existing = std::find_if(
            m_targets.begin(),
            m_targets.end(),
            [&service](const TargetBinding& target) {
                return target.service.get() == service.get();
            });
        if (existing != m_targets.end()) {
            targets.push_back(*existing);
            continue;
        }
        TargetBinding target;
        target.service = service;
        target.effect = std::make_shared<CropShaderEffect>();
        if (!request.isCandidateOnly&&!target.service->AttachRenderEffect(target.effect)) {
            discardCreatedTargets();
            return false;
        }
        createdTargets.push_back(target);
        targets.push_back(std::move(target));
    }

    const bool isShaderCommitted = GetShaderCommitted();
    if (!isInputChanged
        && (m_isActive || isShaderCommitted)
        && isSameReference && isSameTargets) {
        if (!SetWidgetContext(request.interactor, request.renderer, true)) return false;
        publishLease();
        SetGeometryTargets(request.geometryTargets);
        m_isActive = true;
        try { if (onWorkAvailable) onWorkAvailable(); } catch (...) {}
        return true;
    }

    // 有已提交前缀时，新增目标以同一 table handle 建立新 revision 的 staged/ready/commit；
    // 只有整体成功后才清退旧目标，避免重绑定中出现部分窗口先失去裁切。
    if (!request.isCandidateOnly && !isInputChanged && isShaderCommitted) {
        const std::uint64_t revision = CreateShaderRevision();
        if (!revision) { discardCreatedTargets(); return false; }
        CropShaderPayload payload = m_activePayload;
        payload.revision = revision;
        payload.nodeCount = m_activePath.size();
        if (!payload.predicateTable) {
            discardCreatedTargets();
            return false;
        }
        std::vector<TargetBinding> accepted;
        for (const auto& target : targets) {
            if (!target.effect
                || !target.effect->SetCropParams(payload)) {
                for (const auto& current : accepted) {
                    (void)current.effect->ClearCropStage(revision);
                }
                discardCreatedTargets();
                return false;
            }
            accepted.push_back(target);
        }
        m_pendingShader = PendingShader{
            std::nullopt,
            std::move(payload),
            std::move(accepted),
            m_targets,
            request.referenceService,
            request.interactor,
            true,
            request.renderer
        };
        m_pendingShader->geometryTargets=request.geometryTargets;
        try { if (onWorkAvailable) onWorkAvailable(); } catch (...) {}
        return true;
    }

    // 所有会失败的 target/effect 准备已经完成；从这里开始连续提交输入和 binding。
    // 输入换代必须同时退休旧 history，不能让旧 predicate table 作用到新数据。
    if (!SetWidgetContext(request.interactor, request.renderer, true, isInputChanged ? &*input : nullptr)) {
        discardCreatedTargets();
        return false;
    }
    ClearShader();

    for (const auto& current : m_targets) {
        const bool isRetained = std::any_of(
            targets.begin(),
            targets.end(),
            [&current](const auto& target) {
                return current.service.get() == target.service.get()
                    && current.effect.get() == target.effect.get();
            });
        if (!isRetained && current.service && current.effect) {
            (void)current.service->DetachRenderEffect(
                current.effect.get());
        }
    }
    publishLease();
    m_referenceService = request.referenceService;
    m_targets = std::move(targets);
    SetGeometryTargets(request.geometryTargets);

    const auto worldBounds = GetWidgetWorldBounds();
    if (GetBoundsValid(worldBounds)) {
        m_boxWidget.SetReferenceWorldBounds(worldBounds);
        m_boxWidget.SetWidgetWorldBounds(worldBounds);
        m_planeWidget.SetReferenceWorldBounds(worldBounds);
    }
    m_isActive = true;
    return true;
}

bool CropBridge::Impl::ClearBindings()
{
    const auto internalLease = m_internalLease.lock();
    // StopLease 先关闭业务入口，owner thread 随后仍必须能够完成确定性清理。
    const bool isForeignLease = internalLease
        && !internalLease->GetIsOwnerThread();
    const bool isBoundWithoutLease = m_hasInternalLease
        && !internalLease && !m_targets.empty();
    if (!GetOwnerReady() || isForeignLease || isBoundWithoutLease) return false;
    // A staged source transaction still owns the effects. Hide the tools and
    // enqueue the reference frame even when the effects must stay bound.
    (void)ExitCrop();
    if (m_sourceGate->isPending) return false;
    if (m_buildTask) {
        m_buildTask->isCancelled->store(true, std::memory_order_release);
    }
    m_curveWidget.SetContext(nullptr,nullptr);
    (void)m_boxWidget.SetInteractor(nullptr, nullptr);
    (void)m_planeWidget.SetInteractor(nullptr, nullptr);
    m_widgetInteractor = nullptr;
    m_widgetRenderer = nullptr;
    ClearShader();
    m_commands.SetCancelled(m_tree);
    m_referenceService.reset();
    m_liveInteractions.fill(false);
    ClearTargets();
    m_internalLease.reset();
    m_hasInternalLease = false;
    return true;
}

bool CropBridge::Impl::GetLeaseReady() const
{
    if (!m_hasInternalLease) return true;
    const auto internal = m_internalLease.lock();
    return internal
        && internal->GetIsActive()
        && internal->GetIsOwnerThread();
}

bool CropBridge::Impl::SetCropInput(CropInputSnapshot input)
{
    if (!m_isAccepting || !GetOwnerReady() || !CropAlgorithm::GetInputValid(input)) return false;
    if (m_input.data) return input.data->self == m_input.data->self
        && input.data->payload == m_input.data->payload && input.inputModelBounds == m_input.inputModelBounds;
    auto history = CropHistory::Create(input.data->self);
    if (!history.GetDocumentId()) return false;
    std::shared_ptr<const DataInternal::DataResourceLease> sourceLease;
    if (GetDataEntityIdValid(input.data->lifetimeScope)) {
        const auto access = DataInternal::RevisionLifetime::Get(input.data);
        sourceLease = access ? access->StartResourceUse(input.data->self,"crop-document") : nullptr;
        if (!sourceLease) return false;
    }
    if (m_tree.GetDocumentId() != history.GetDocumentId()) m_pageDraftNodes.clear();
    m_tree = std::move(history);m_input = std::move(input);m_sourceLease = std::move(sourceLease);
    const auto bounds=GetWidgetWorldBounds();
    if (GetBoundsValid(bounds)) {
        m_boxWidget.SetReferenceWorldBounds(bounds);m_boxWidget.SetWidgetWorldBounds(bounds);
        m_planeWidget.SetReferenceWorldBounds(bounds);
    }
    return true;
}

const CropResultRecord* CropBridge::Impl::FindInputSource(DataRevisionRef output) const
{
    const auto& results = m_tree.GetResults();
    const auto found = std::find_if(results.begin(), results.end(), [output](const auto& result) {
        return result.status == CropResultStatus::Published && result.outputRevision == output && !result.inputRoi;
    });
    return found == results.end() ? nullptr : &*found;
}

bool CropBridge::Impl::SetInputSource(std::optional<DataRevisionRef> output)
{
    if (!GetOwnerReady() || !GetLeaseReady() || !m_tree.GetDocumentId()
        || m_hasDrag || m_buildTask || m_sourceGate->isPending || GetShaderTickNeeded()) return false;
    if (output && !FindInputSource(*output)) return false;
    if (m_inputSourceOutput != output) {
        m_inputSourceOutput = output;
        m_editNode = 0;
    }
    return true;
}

std::optional<CropResultRecord> CropBridge::Impl::GetInputSourceResult() const
{
    const auto* result = m_inputSourceOutput ? FindInputSource(*m_inputSourceOutput) : nullptr;
    if (!result) return {};
    return *result;
}

CropNodeId CropBridge::Impl::GetInputSourceNode() const
{
    const auto* result = m_inputSourceOutput ? FindInputSource(*m_inputSourceOutput) : nullptr;
    return result ? result->nodeId : m_tree.GetRootId();
}

void CropBridge::Impl::SetResults(std::vector<CropResultRecord>&& results) noexcept
{
    if (!m_pageDraftNodes.empty()) {
        const auto belongsToPage = [&](CropNodeId node) {
            return std::find(m_pageDraftNodes.begin(), m_pageDraftNodes.end(), node) != m_pageDraftNodes.end();
        };
        const auto& previous = m_tree.GetResults();
        if (std::any_of(results.begin(), results.end(), [&](const auto& result) {
            if (result.status != CropResultStatus::Published) return false;
            if (belongsToPage(result.nodeId)) return true;
            // An ROI build publishes from Root even when the page confirmed
            // a geometric draft. Settle only this build's transition and keep its history.
            return !m_isActive && result.inputRoi && result.nodeId == m_tree.GetRootId()
                && belongsToPage(m_tree.GetAppliedHead())
                && std::any_of(previous.begin(), previous.end(), [&](const auto& item) {
                    return item.resultId == result.resultId && item.status == CropResultStatus::Building;
                });
        })) m_pageDraftNodes.clear();
    }
    m_tree.SetResults(std::move(results));
    if (m_inputSourceOutput && !FindInputSource(*m_inputSourceOutput)) {
        m_inputSourceOutput.reset();
        m_editNode = 0;
    }
}

bool CropBridge::Impl::CancelPending()
{
    if (!GetOwnerReady() || m_sourceGate->isPending) return false;
    if (m_buildTask) m_buildTask->isCancelled->store(true,std::memory_order_release);
    const bool wasRebind = m_pendingShader && m_pendingShader->isTargetRebind;
    if (wasRebind) (void)SetInteraction(m_commitSource, false);
    ClearShaderStage();m_commands.SetCancelled(m_tree);
    m_hasDrag=false;m_dragStart.reset();m_editNode=0;
    return true;
}

CropDocumentArchive CropBridge::Impl::GetArchive() const {
    auto archive=m_tree.GetArchive();if(!m_input.data)return archive;
    archive.sourceType=m_input.data->type;
    if(const auto image=std::dynamic_pointer_cast<const ImageGrid3DPayload>(m_input.data->payload)) {
        archive.imageGeometry=image->GetGeometry();archive.coordinateFrame=image->GetGeometry().coordinateFrame;
        if(image->GetValidityMask())archive.maskSourceRevision=m_input.data->self;
    } else if(const auto mesh=std::dynamic_pointer_cast<const SurfaceMeshPayload>(m_input.data->payload))archive.coordinateFrame=mesh->GetCoordinateFrame();
    return archive;
}
CropFailure CropBridge::Impl::SetArchive(const CropDocumentArchive& archive,std::vector<CropNodeMapping>& mappings) {
    mappings.clear();
    if(!GetOwnerReady()||!m_input.data||m_tree.GetNodeCount()!=1||!m_tree.GetResults().empty()||GetCropBound()
        ||m_buildTask||m_sourceGate->isPending||!m_commands.GetIsEmpty())return CropFailure::Busy;
    const auto expected=GetArchive();
    const auto canonical=m_input.graph.view?m_input.graph.view->GetData(m_input.data->self):nullptr;
    if(!canonical||canonical->payload!=m_input.data->payload||archive.sourceRevision!=expected.sourceRevision
        ||archive.sourceType!=expected.sourceType||archive.coordinateFrame!=expected.coordinateFrame
        ||archive.maskSourceRevision!=expected.maskSourceRevision||bool(archive.imageGeometry)!=bool(expected.imageGeometry)
        ||(archive.imageGeometry&&!CropHistory::GetGeometrySame(*archive.imageGeometry,*expected.imageGeometry)))return CropFailure::SourceMismatch;
    if(archive.requestedHead!=archive.appliedHead)return CropFailure::BadInput;
    CropFailure failure;auto history=CropHistory::CreateFromArchive(archive,failure,&mappings);
    if(!history)return failure;
    auto path=history->GetPath(history->GetAppliedHead());
    m_pageDraftNodes.clear();
    m_tree=std::move(*history);m_activePath=std::move(path);m_activePayload={};return CropFailure::None;
}

bool CropBridge::Impl::ClearDocument()
{
    if (!GetOwnerReady() || !m_tree.GetResults().empty() || m_buildTask || m_sourceGate->isPending) return false;
    if (GetCropBound() && !ClearBindings()) return false;
    m_pageDraftNodes.clear();
    m_commands.SetCancelled(m_tree);m_tree={};m_input={};m_inputSourceOutput.reset();m_sourceLease.reset();m_activePath.clear();m_activePayload={};
    return true;
}

std::unique_ptr<CropBridge::SourceCommit::Impl> CropBridge::Impl::BuildSourceCommit(CropNodeId nodeId,bool isQueued)
{
    preparationFailure=CropFailure::PreviewNotReady;
    const bool offline=m_targets.empty()&&!isQueued&&nodeId==m_tree.GetRootId();
    if(!GetOwnerReady() || (!offline&&!GetLeaseReady()) || m_sourceGate->isPending || m_pendingShader
        || (m_targets.empty()&&!offline) || (!isQueued && !m_commands.GetIsEmpty()))return {};
    auto stage=isQueued?m_commands.BuildNext(m_tree):m_tree.BuildSelection(nodeId);
    if (stage.failureReason!=CropFailure::None && isQueued) {
        m_commands.SetFailed(m_tree,stage.failureReason,std::move(stage.impact));
        (void)SetInteraction(m_commitSource,!m_commands.GetIsEmpty());
        return {};
    }
    if(!m_tree.GetStageReady(stage)){if(stage.failureReason!=CropFailure::None)preparationFailure=stage.failureReason;return {};}
    auto table=CropAlgorithm::BuildPredicateTable(stage.operations,stage.operations.size());
    if(!table.isSucceeded||!table.predicateTable){preparationFailure=table.failureReason;return {};}
    const auto revision=CreateShaderRevision();if(!revision){preparationFailure=CropFailure::ResourceLimit;return {};}
    auto prepared=std::make_unique<SourceCommit::Impl>();
    prepared->payload={revision,GetInputStamp(m_input),stage.operations.size(),std::move(table.predicateTable)};
    prepared->payload.nodeId=stage.head;
    prepared->stage=std::move(stage);prepared->isQueued=isQueued;
    prepared->effects.reserve(m_targets.size());
    for(const auto& target:m_targets) {
        if(!target.effect || !target.effect->SetSourcePreview(prepared->payload))return {};
        prepared->effects.push_back(target.effect);
    }
    prepared->gate=m_sourceGate;m_sourceGate->isPending=true;preparationFailure=CropFailure::None;
    return prepared;
}

bool CropBridge::Impl::GetSourceCommitReady(const SourceCommit::Impl& prepared) const noexcept
{
    const auto gate=prepared.gate.lock();
    return gate==m_sourceGate && gate->owner==this && gate->isPending && !prepared.isCommitted
        && m_tree.GetStageReady(prepared.stage);
}

void CropBridge::Impl::SetSourceCommit(std::unique_ptr<SourceCommit::Impl> prepared) noexcept
{
    if(!prepared || !GetSourceCommitReady(*prepared))std::terminate();
    for(const auto& effect:prepared->effects)effect->SetSourcePreviewComplete(prepared->payload.revision);
    m_activePath=std::move(prepared->stage.operations);
    if(prepared->isQueued)m_commands.SetComplete(m_tree,std::move(prepared->stage));
    else {m_tree.SetRequestedHead(prepared->stage.head);m_tree.SetCommit(std::move(prepared->stage));}
    m_activePayload=std::move(prepared->payload);m_editNode=0;prepared->isCommitted=true;
}

void CropBridge::Impl::SetSourceCommitFailed(std::unique_ptr<SourceCommit::Impl> prepared,CropFailure failure)
{
    const auto gate=prepared?prepared->gate.lock():nullptr;
    const bool queued=prepared && gate==m_sourceGate && gate->owner==this && !prepared->isCommitted && prepared->isQueued;
    prepared.reset();
    if (queued) m_commands.SetFailed(m_tree,failure);
    (void)SetInteraction(m_commitSource,!m_commands.GetIsEmpty());
}

void CropBridge::SetSourceCommitFailed(SourceCommit&& prepared,CropFailure failure)
{
    m_impl->SetSourceCommitFailed(std::move(prepared.m_impl),failure);
}

std::uint64_t CropBridge::Impl::CreateShaderRevision() noexcept
{
    const auto revision=m_nextRevision;
    if (revision) m_nextRevision=revision==std::numeric_limits<std::uint64_t>::max()?0:revision+1;
    return revision;
}

CropEditRequest CropBridge::Impl::BuildEditRequest(CropEditKind kind,CropNodeId node) const
{
    CropEditRequest request;
    request.documentId=m_tree.GetDocumentId();request.requestId=CropHistory::CreateNodeId();
    request.expectedRevision=m_tree.GetRevision();request.kind=kind;request.nodeId=node;
    return request;
}

CropEditAdmission CropBridge::Impl::SendRequest(CropEditRequest request, bool discardDraft, bool pageDraft)
{
    if (!GetLeaseReady() || !GetCropBound() || !m_isAccepting) {
        CropEditAdmission rejected;rejected.failureReason=CropFailure::PreviewNotReady;return rejected;
    }
    const bool building=m_buildTask.has_value()||std::any_of(m_tree.GetResults().begin(),m_tree.GetResults().end(),
        [](const auto& result){return result.status==CropResultStatus::Building;});
    if(building&&!m_commands.GetOutcome(request.requestId)) {
        CropEditAdmission rejected;rejected.requestId=request.requestId;rejected.stateRevision=m_tree.GetRevision();
        rejected.failureReason=CropFailure::Busy;return rejected;
    }
    if (pageDraft) {
        CropEditAdmission rejected;rejected.requestId=request.requestId;rejected.stateRevision=m_tree.GetRevision();
        if (request.kind != CropEditKind::Append) { rejected.failureReason=CropFailure::InvalidRequest; return rejected; }
        if (!m_commands.GetOutcome(request.requestId) && std::any_of(m_pageDraftNodes.begin(), m_pageDraftNodes.end(),
            [&](CropNodeId node) { return m_commands.GetNode(m_tree, node).has_value(); })) {
            rejected.failureReason=CropFailure::Busy;
            return rejected;
        }
        m_pageDraftNodes.reserve(1);
    }
    // The selected output is an exact revision even when its history node
    // owns several published results. Freeze that choice at append admission.
    std::optional<DataRevisionRef> parentOutput;
    if (request.kind == CropEditKind::Append && m_inputSourceOutput) {
        const auto* input = FindInputSource(*m_inputSourceOutput);
        if (input && input->nodeId == request.nodeId) parentOutput = input->outputRevision;
    }
    auto result=m_commands.StartRequest(m_tree,std::move(request),discardDraft,parentOutput);
    if (result.isAccepted && !result.isReplay) {
        if (pageDraft) {
            m_pageDraftNodes.assign(1, result.nodeId);
            m_editNode = result.nodeId;
        }
        (void)SetInteraction(m_commitSource,true);
        try { if(onWorkAvailable)onWorkAvailable(); } catch(...) {}
        (void)SendNextOp();
    }
    return result;
}

std::vector<CropNodeId> CropBridge::Impl::GetDraftNodes(CropNodeId anchor) const
{
    if (!GetOwnerReady() || !anchor) return {};
    if (m_pageDraftNodes.empty() || m_pageDraftNodes.front() != anchor)
        return m_tree.GetNode(anchor) ? std::vector<CropNodeId>{anchor} : std::vector<CropNodeId>{};
    std::vector<CropNodeId> nodes;
    for (const auto id : m_pageDraftNodes)
        if (m_tree.GetNode(id)) nodes.push_back(id);
    return nodes;
}

CropEditAdmission CropBridge::Impl::SendWidgetEdit(CropEditRequest request)
{
    if (m_commands.GetIsEmpty()) ClearFinishedDraft();
    if (!m_pageDraftNodes.empty() && m_pageDraftNodes.size() == m_pageDraftNodes.capacity())
        m_pageDraftNodes.reserve(m_pageDraftNodes.size() * 2);
    const auto result = SendRequest(std::move(request));
    if (result && !m_pageDraftNodes.empty()
        && std::find(m_pageDraftNodes.begin(), m_pageDraftNodes.end(), result.nodeId) == m_pageDraftNodes.end())
        m_pageDraftNodes.push_back(result.nodeId);
    return result;
}

void CropBridge::Impl::ClearFinishedDraft() noexcept
{
    if (!m_pageDraftNodes.empty() && std::none_of(m_pageDraftNodes.begin(), m_pageDraftNodes.end(),
        [&](CropNodeId node) { return m_tree.GetNode(node).has_value(); })) m_pageDraftNodes.clear();
}

bool CropBridge::Impl::SwitchCrop(const CropShape geometryType)
{
    if (!m_isActive
        || m_buildTask
        || !CropAlgorithm::GetInputValid(m_input)
        || (geometryType != CropShape::Box && geometryType != CropShape::Plane && geometryType != CropShape::Cylinder && geometryType != CropShape::Sphere)) {
        return false;
    }
    m_geometryType = geometryType;
    m_hasDrag = false;
    m_dragStart.reset();
    (void)ClearDragSources();
    // Switch 结束上一条操作的模式编辑权；下一次有效 Released 会追加历史。
    m_editNode = 0;
    const auto worldBounds = GetWidgetWorldBounds();
    if (!GetBoundsValid(worldBounds)) {
        return false;
    }

    m_boxWidget.SetReferenceWorldBounds(worldBounds);
    m_planeWidget.SetReferenceWorldBounds(worldBounds);
    bool isEnabled = false;
    (void)m_curveWidget.SetEnabled(false);
    if(geometryType==CropShape::Sphere||geometryType==CropShape::Cylinder) {
        m_boxWidget.SetEnabled(false);m_planeWidget.SetEnabled(false);
        const auto modelToWorld=m_referenceService?m_referenceService->GetModelToWorld():std::optional<CropMatrixDouble16Array>{};
        if(!modelToWorld)return false;
        CropOpItem operation;operation.geometryType=geometryType;
        CropVectorDouble3Array extent{};
        const auto* spacing = m_input.image ? m_input.image->image->GetSpacing() : nullptr;
        for (int axis = 0; axis < 3; ++axis) {
            const double lower = m_input.inputModelBounds[2 * axis];
            const double upper = m_input.inputModelBounds[2 * axis + 1];
            operation.centerInInputModel[axis] = lower * 0.5 + upper * 0.5;
            extent[axis] = std::max(upper - lower, spacing ? spacing[axis] : 0.0);
        }
        const double span = *std::min_element(extent.begin(), extent.end());
        operation.radius = span > 0.0 ? span * 0.5 : 1.0;
        operation.height = extent[2] > 0.0 ? extent[2] : 2.0;
        isEnabled=m_curveWidget.SetGeometry(operation,*modelToWorld)&&m_curveWidget.SetEnabled(true);
    }
    else if (geometryType == CropShape::Box) {
        m_planeWidget.SetEnabled(false);
        m_boxWidget.SetWidgetWorldBounds(worldBounds);
        isEnabled = m_boxWidget.SetEnabled(true);
    }
    else {
        m_boxWidget.SetEnabled(false);
        const CropVectorDouble3Array origin = {
            (worldBounds[0] + worldBounds[1]) * 0.5,
            (worldBounds[2] + worldBounds[3]) * 0.5,
            (worldBounds[4] + worldBounds[5]) * 0.5
        };
        const CropVectorDouble3Array normal = { 0.0, 0.0, 1.0 };
        const std::array<double, 2> half = {
            (worldBounds[1] - worldBounds[0]) * 0.5,
            (worldBounds[3] - worldBounds[2]) * 0.5
        };
        m_planeWidget.SetWidgetWorldPlane(origin, normal, half);
        isEnabled = m_planeWidget.SetEnabled(true);
    }
    // Widget 仅存在于 reference renderer；切换成功后通过 service 门铃请求
    // 下一帧，避免依赖 vtkBoxWidget2/vtkImplicitPlaneWidget2 的偶然 Render 副作用。
    if (isEnabled && m_referenceService) {
        SetGeometryViews();
        (void)m_referenceService->SetRenderNeeded();
    }
    return isEnabled;
}

bool CropBridge::Impl::SetCropMode(const CropRemovalMode mode)
{
    if (!m_isActive || (mode!=CropRemovalMode::None && mode!=CropRemovalMode::KeepInside
        && mode!=CropRemovalMode::RemoveInside)) return false;
    if (mode==m_removalMode) return true;
    if (mode!=CropRemovalMode::None && m_editNode) {
        const auto node=m_commands.GetNode(m_tree,m_editNode);
        if (node && node->operation) {
            auto request=BuildEditRequest(CropEditKind::Replace,m_editNode);
            request.operation=*node->operation;request.operation.removalMode=mode;
            const auto accepted=SendWidgetEdit(std::move(request));
            if (!accepted.isAccepted) return false;
            m_editNode=accepted.nodeId;
        }
    }
    m_removalMode=mode;
    return true;
}

void CropBridge::Impl::OnBoxWidget(const CropInteractionPhase phase)
{
    struct UpdateBindings { Impl& p; bool end; ~UpdateBindings(){if(end){if(!p.needsInputCleanup)p.hasInputGesture=false;p.ApplyInputBindings();}} }; UpdateBindings projection{*this,phase==CropInteractionPhase::Released};
    SetGeometryViews();
    if (!GetLeaseReady()) {
        return;
    }
    if (!m_isActive
        || m_geometryType != CropShape::Box
        || m_removalMode == CropRemovalMode::None) {
        (void)SetInteraction(m_boxSource, false);
        m_hasDrag = false;
        m_dragStart.reset();
        return;
    }
    if (phase == CropInteractionPhase::Hover) {
        (void)SetInteraction(m_boxSource, false);
        m_hasDrag = false;
        m_dragStart = BuildBoxOp();
        return;
    }
    if (phase == CropInteractionPhase::Dragging) {
        if (!SetInteraction(m_boxSource, true)) {
            m_hasDrag = false;
            m_dragStart.reset();
            return;
        }
        m_hasDrag = true;
        return;
    }
    if (phase != CropInteractionPhase::Released) {
        return;
    }

    const bool hasDrag = m_hasDrag;
    m_hasDrag = false;
    auto dragStart = std::move(m_dragStart);
    m_dragStart.reset();
    if (!hasDrag || !dragStart) {
        (void)SetInteraction(m_boxSource, false);
        return;
    }
    auto operation = BuildBoxOp();
    if (!operation || GetOpSame(*dragStart, *operation)) {
        (void)SetInteraction(m_boxSource, false);
        return;
    }
    (void)SetCandidate(std::move(*operation));
    (void)SetInteraction(m_boxSource, false);
}

void CropBridge::Impl::OnPlaneWidget(const CropInteractionPhase phase)
{
    struct UpdateBindings { Impl& p; bool end; ~UpdateBindings(){if(end){if(!p.needsInputCleanup)p.hasInputGesture=false;p.ApplyInputBindings();}} }; UpdateBindings projection{*this,phase==CropInteractionPhase::Released};
    SetGeometryViews();
    if (!GetLeaseReady()) {
        return;
    }
    if (!m_isActive
        || m_geometryType != CropShape::Plane
        || m_removalMode == CropRemovalMode::None) {
        (void)SetInteraction(m_planeSource, false);
        m_hasDrag = false;
        m_dragStart.reset();
        return;
    }
    if (phase == CropInteractionPhase::Hover) {
        (void)SetInteraction(m_planeSource, false);
        m_hasDrag = false;
        m_dragStart = BuildPlaneOp();
        return;
    }
    if (phase == CropInteractionPhase::Dragging) {
        if (!SetInteraction(m_planeSource, true)) {
            m_hasDrag = false;
            m_dragStart.reset();
            return;
        }
        m_hasDrag = true;
        return;
    }
    if (phase != CropInteractionPhase::Released) {
        return;
    }

    const bool hasDrag = m_hasDrag;
    m_hasDrag = false;
    auto dragStart = std::move(m_dragStart);
    m_dragStart.reset();
    if (!hasDrag || !dragStart) {
        (void)SetInteraction(m_planeSource, false);
        return;
    }
    auto operation = BuildPlaneOp();
    if (!operation || GetOpSame(*dragStart, *operation)) {
        (void)SetInteraction(m_planeSource, false);
        return;
    }
    (void)SetCandidate(std::move(*operation));
    (void)SetInteraction(m_planeSource, false);
}

std::optional<CropOpItem> CropBridge::Impl::BuildCurveOp()
{
    auto operation=m_curveWidget.GetGeometry();operation.removalMode=m_removalMode;
    const auto geometry=CropGeometry::Build(operation);return geometry?std::optional<CropOpItem>{geometry->GetOperation()}:std::nullopt;
}
void CropBridge::Impl::ClearGeometryViews()
{
    for (const auto& binding:m_geometryBindings) {
        binding.target.overlays->RemoveOverlay(binding.overlay);
        try { (void)binding.target.view->SetRenderNeeded(); } catch (...) {}
    }
    m_geometryBindings.clear();
}
void CropBridge::Impl::SetGeometryViews()
{
    if (!m_isActive || !GetLeaseReady()) { ClearGeometryViews(); return; }
    for (const auto& target:m_geometryTargets) {
        const auto stamp=target.view ? target.view->GetRenderInputStamp() : std::optional<RenderInputStamp>{};
        if (!GetTargetLeaseReady(target)
            || !target.overlays || !stamp || *stamp!=GetInputStamp(m_input)) {
            ClearGeometryViews(); return;
        }
    }
    const auto operation=m_geometryType==CropShape::Box ? BuildBoxOp()
        : m_geometryType==CropShape::Plane ? BuildPlaneOp()
        : std::optional<CropOpItem>{m_curveWidget.GetGeometry()};
    if (!operation) return;
    std::vector<GeometryBinding> candidate;
    const auto rollback=[&candidate] {
        for (const auto& item:candidate) {
            item.target.overlays->RemoveOverlay(item.overlay);
            try { (void)item.target.view->SetRenderNeeded(); } catch (...) {}
        }
    };
    try {
        if (m_geometryBindings.empty()) {
            for (const auto& target:m_geometryTargets) {
                const auto stamp=target.view ? target.view->GetRenderInputStamp() : std::optional<RenderInputStamp>{};
                if (!target.overlays || !stamp || *stamp!=GetInputStamp(m_input)) {
                    rollback();
                    return;
                }
                auto overlay=std::make_shared<CropGeometryOverlay>(target.role);
                overlay->SetCurveEditing(m_curveWidget.GetEnabled());
                overlay->SetOperation(*operation,m_input.inputModelBounds);
                candidate.push_back({target,overlay});
                if (!target.overlays->AttachOverlay(overlay)) {
                    rollback();
                    return;
                }
            }
            m_geometryBindings=std::move(candidate);
        }
        for (const auto& binding:m_geometryBindings) {
            binding.overlay->SetCurveEditing(m_curveWidget.GetEnabled());
            binding.overlay->SetOperation(*operation,m_input.inputModelBounds);
            (void)binding.target.view->SetRenderNeeded();
        }
    } catch (...) {
        rollback();
        ClearGeometryViews();
    }
}
void CropBridge::Impl::OnCurveWidget(CropInteractionPhase phase)
{
    struct UpdateBindings { Impl& p; bool end; ~UpdateBindings(){if(end){if(!p.needsInputCleanup)p.hasInputGesture=false;p.ApplyInputBindings();}} }; UpdateBindings projection{*this,phase==CropInteractionPhase::Released};
    SetGeometryViews();
    if(!GetLeaseReady())return;
    if(!m_isActive||(m_geometryType!=CropShape::Sphere&&m_geometryType!=CropShape::Cylinder)||m_removalMode==CropRemovalMode::None) {
        (void)SetInteraction(m_curveSource,false);m_hasDrag=false;m_dragStart.reset();return;
    }
    if(phase==CropInteractionPhase::Hover) {m_hasDrag=false;m_dragStart=BuildCurveOp();(void)SetInteraction(m_curveSource,false);return;}
    if(phase==CropInteractionPhase::Dragging) {
        if(!SetInteraction(m_curveSource,true)){m_hasDrag=false;m_dragStart.reset();return;}
        m_hasDrag=true;
        (void)m_referenceService->SetRenderNeeded();return;
    }
    if(phase!=CropInteractionPhase::Released)return;
    const bool dragged=m_hasDrag;m_hasDrag=false;auto before=std::move(m_dragStart);m_dragStart.reset();
    const auto operation=BuildCurveOp();
    if (dragged && before && operation && !GetOpSame(*before, *operation)
        && !SetCandidate(*operation) && SetCurveOperation(*before)) SetGeometryViews();
    (void)SetInteraction(m_curveSource,false);(void)m_referenceService->SetRenderNeeded();
}

bool CropBridge::Impl::SetCandidate(CropOpItem operation)
{
    const auto parent = GetInputSourceNode();
    if (m_removalMode==CropRemovalMode::None || !parent) return false;
    // The displayed head can be any earlier preview or history selection.
    // A new gesture adds exactly one operation to the selected input's path.
    const auto draft = m_editNode ? m_commands.GetNode(m_tree,m_editNode) : std::nullopt;
    const bool replacesDraft = draft && draft->parentNodeId == parent;
    auto request = BuildEditRequest(replacesDraft ? CropEditKind::Replace : CropEditKind::Append,
        replacesDraft ? draft->nodeId : parent);
    request.operation=std::move(operation);
    const auto result=SendWidgetEdit(std::move(request));
    if (result.isAccepted) m_editNode=result.nodeId;
    return result.isAccepted;
}

bool CropBridge::Impl::SendNextOp()
{
    if (m_pendingShader || m_sourceGate->isPending || m_commands.GetIsEmpty() || !GetTargetsReady()) return false;
    auto stage=m_commands.BuildNext(m_tree);
    if (stage.failureReason!=CropFailure::None) {
        m_commands.SetFailed(m_tree,stage.failureReason,std::move(stage.impact));
        if (m_commands.GetIsEmpty()) (void)SetInteraction(m_commitSource,false);
        return true;
    }
    if (stage.head==m_tree.GetAppliedHead() && GetShaderCommitted()) {
        m_commands.SetComplete(m_tree,std::move(stage));
        if (m_commands.GetIsEmpty()) ClearFinishedDraft();
        if (m_commands.GetIsEmpty()) (void)SetInteraction(m_commitSource,false);
        return true;
    }
    if (!SetShader(std::move(stage))) {
        // 换源瞬间新策略的 binding 仍处于候选期（尚无 Current，或仍绑定旧输入戳）：
        // 这是瞬态，保留同一条命令等下一次工作事件重试；当作终态会让换源后的
        // 第一次裁切直接失败。
        const auto inputStamp = GetInputStamp(m_input);
        const bool isBindingTransient = m_previewFailure == CropFailure::PreviewNotReady
            && std::any_of(m_targets.begin(),m_targets.end(),
                [&inputStamp](const auto& target){
                    return target.effect
                        && !target.effect->GetHasCurrentBindingsForInput(inputStamp);
                });
        if (isBindingTransient) {
            try { if (onWorkAvailable) onWorkAvailable(); } catch (...) {}
            return false;
        }
        m_commands.SetFailed(m_tree,m_previewFailure);
        (void)SetInteraction(m_commitSource,!m_commands.GetIsEmpty());
        return false;
    }
    return true;
}

bool CropBridge::Impl::SetShader(CropHistory::Stage stage)
{
    m_previewFailure=CropFailure::PreviewNotReady;
    if (!m_tree.GetStageReady(stage)) return false;
    const auto table=CropAlgorithm::BuildPredicateTable(stage.operations,stage.operations.size());
    if (!table.isSucceeded || !table.predicateTable) {m_previewFailure=table.failureReason;return false;}
    const auto revision=CreateShaderRevision();if(!revision)return false;
    PendingShader pending;pending.payload={revision,GetInputStamp(m_input),stage.operations.size(),table.predicateTable};
    pending.payload.nodeId=stage.head;
    pending.stage=std::move(stage);pending.targets.reserve(m_targets.size());
    for (const auto& target:m_targets) {
        if (!target.effect || !target.effect->SetCropParams(pending.payload)) {
            for(const auto& accepted:pending.targets)(void)accepted.effect->ClearCropStage(revision);
            return false;
        }
        pending.targets.push_back(target);
    }
    if(pending.targets.empty())return false;
    m_pendingShader=std::move(pending);
    try { if(onWorkAvailable)onWorkAvailable(); } catch(...) {}
    return true;
}

bool CropBridge::Impl::PreviousCrop()
{
    const auto node=m_commands.GetNode(m_tree,m_tree.GetRequestedHead());
    return node && node->parentNodeId && SetCropNode(node->parentNodeId);
}

bool CropBridge::Impl::NextCrop()
{
    const auto children=m_tree.GetChildren(m_tree.GetRequestedHead());
    // 多个分支由 Node 请求明确选择，不能任意选最后创建的分支。
    return children.size()==1 && SetCropNode(children.front());
}

bool CropBridge::Impl::SetCropNode(CropNodeId nodeId)
{
    const auto result=SendRequest(BuildEditRequest(CropEditKind::Select,nodeId));
    if(result.isAccepted)m_editNode=0;
    return result.isAccepted;
}

bool CropBridge::Impl::GetShaderTickNeeded() const
{
    return m_pendingShader.has_value() || !m_commands.GetIsEmpty();
}

void CropBridge::Impl::FailPending(CropFailure failure)
{
    const bool hadCommand=m_pendingShader && m_pendingShader->stage.has_value();
    const bool wasRebind = m_pendingShader && m_pendingShader->isTargetRebind;
    ClearShaderStage();
    if(hadCommand)m_commands.SetFailed(m_tree,failure);
    if(!wasRebind&&!m_commands.GetIsEmpty())(void)SetInteraction(m_commitSource,true);
}


bool CropBridge::Impl::SendShaderCommit()
{
    if(!m_pendingShader)return SendNextOp();
    auto& pending=*m_pendingShader;
    if(pending.stage&&!m_tree.GetStageReady(*pending.stage)) {
        ClearShaderStage();
        (void)SetInteraction(m_commitSource,!m_commands.GetIsEmpty());
        return SendNextOp();
    }
    bool ready=true;
    pending.renderRequested.resize(pending.targets.size(),false);
    for(std::size_t index=0;index<pending.targets.size();++index) {
        const auto& target=pending.targets[index];
        const auto stamp=target.service->GetRenderInputStamp();
        if(!stamp || *stamp!=pending.payload.sourceStamp) {FailPending(CropFailure::SourceMismatch);return false;}
        const auto state=target.effect->GetState();
        if(state.status==RenderInternal::EffectStatus::Failed) {
            // 换源会在暂存之后替换目标 binding；这不是着色器失败，清掉本轮
            // 暂存并在新 binding 上重新暂存（命令仍排在队列里）。
            if(target.effect->GetStageReplaced() && !pending.isTargetRebind) {
                ClearShaderStage();
                (void)SetInteraction(m_commitSource,false);
                return SendNextOp();
            }
            FailPending(GetPreviewFailure(state.failureReason));return false;
        }
        if(state.stagedRevision!=pending.payload.revision || state.status!=RenderInternal::EffectStatus::Ready) {
            ready=false;
            // 每个修订、每个目标只请求一次；隐藏视图保留 pending，等待真实绘制。
            if(!pending.renderRequested[index])pending.renderRequested[index]=target.service->SetRenderNeeded();
        }
    }
    if(!ready) {
        // 等待异步帧期间不持有“交互中”：交互只表示用户手势，帧就绪/确认
        // 不能被一趟未完成的提交永久压住（否则等待帧本身会阻止帧就绪）。
        if (!pending.isTargetRebind) (void)SetInteraction(m_commitSource,false);
        return false;
    }
    if (pending.isTargetRebind && !IsCropWidgetTarget(pending.nextInteractor, pending.nextRenderer)) {
        FailPending(CropFailure::PreviewNotReady);
        return false;
    }
    std::size_t committed=0;
    for(const auto& target:pending.targets) {
        if(!target.effect->StartCropCommit(pending.payload.revision))break;
        ++committed;
    }
    const bool canCommit = committed == pending.targets.size()
        && std::all_of(pending.targets.begin(), pending.targets.end(), [&](const auto& target) {
            return target.effect->GetCropCommitReady(pending.payload.revision);
        });
    const bool widgetsBound = !canCommit || !pending.isTargetRebind
        || SetWidgetContext(pending.nextInteractor, pending.nextRenderer, true);
    if (!canCommit || !widgetsBound) {
        for(std::size_t index=committed;index>0;--index)(void)pending.targets[index-1].effect->ClearCropCommit(pending.payload.revision);
        FailPending(CropFailure::PreviewNotReady);return false;
    }
    // 全目标已预检，完成和树接管之间没有外部回调及大分配。
    for(const auto& target:pending.targets)if(!target.effect->SetCropComplete(pending.payload.revision))std::terminate();
    if(pending.stage) {
        m_activePath=std::move(pending.stage->operations);
        const auto head = pending.stage->head;
        m_commands.SetComplete(m_tree,std::move(*pending.stage));
        // A form preview creates the editable anchor. Its shader and its
        // navigation geometry must start from the same committed operation.
        if (head == m_editNode && !m_pageDraftNodes.empty() && head == m_pageDraftNodes.front()
            && !m_activePath.empty() && m_activePath.back().geometryType == m_geometryType) {
            if (m_geometryType == CropShape::Box) (void)SetBoxOperation(m_activePath.back());
            else if (m_geometryType == CropShape::Plane) SetPlaneOperation(m_activePath.back());
            else (void)SetCurveOperation(m_activePath.back());
        }
        if (m_commands.GetIsEmpty()) ClearFinishedDraft();
    }
    m_activePayload=std::move(pending.payload);
    if(pending.isTargetRebind) {
        for(const auto& retired:pending.retiredTargets) {
            const bool retained=std::any_of(pending.targets.begin(),pending.targets.end(),
                [&](const auto& target){return target.service==retired.service;});
            if(!retained&&retired.service&&retired.effect) {
                (void)retired.effect->ClearCropParams();(void)retired.service->DetachRenderEffect(retired.effect.get());
            }
        }
        m_targets=std::move(pending.targets);
        SetGeometryTargets(pending.geometryTargets);
        m_referenceService=std::move(pending.nextReferenceService);
        m_isActive = true;

    }
    m_pendingShader.reset();
    SetGeometryViews();
    for(const auto& target:m_targets)if(target.service)(void)target.service->SetRenderNeeded();
    if(m_commands.GetIsEmpty())(void)SetInteraction(m_commitSource,false);
    else (void)SendNextOp();
    return true;
}

bool CropBridge::Impl::SetBoxOperation(const CropOpItem& operation)
{
    const auto worldToInput = GetWorldToInput();
    if (!m_boxWidget.GetEnabled() || !worldToInput) return false;
    vtkNew<vtkMatrix4x4> inputToWorld;
    inputToWorld->DeepCopy(worldToInput->data());
    inputToWorld->Invert();
    vtkNew<vtkMatrix4x4> boxToInput;
    boxToInput->DeepCopy(operation.boxToInputModelMatrix.data());
    vtkNew<vtkMatrix4x4> boxToWorld;
    vtkMatrix4x4::Multiply4x4(inputToWorld, boxToInput, boxToWorld);
    CropMatrixDouble16Array matrix{};
    vtkMatrix4x4::DeepCopy(matrix.data(), boxToWorld);
    m_boxWidget.SetWidgetWorldBox(matrix);
    return true;
}

bool CropBridge::Impl::SetCurveOperation(const CropOpItem& operation)
{
    if (!m_curveWidget.GetEnabled() || !m_referenceService) return false;
    const auto modelToWorld = m_referenceService->GetModelToWorld();
    return modelToWorld && m_curveWidget.SetGeometry(operation, *modelToWorld);
}

void CropBridge::Impl::SetPlaneOperation(const CropOpItem& operation)
{
    const auto worldToInput = GetWorldToInput();
    if (!m_planeWidget.GetEnabled() || !worldToInput) return;
    const auto bounds = GetWidgetWorldBounds();
    if (!GetBoundsValid(bounds)) return;

    vtkNew<vtkMatrix4x4> inputToWorld;
    inputToWorld->DeepCopy(worldToInput->data());
    inputToWorld->Invert();
    const auto& center = operation.planeCenterInInputModel;
    const double localPoint[4]{center[0], center[1], center[2], 1.};
    double worldPoint[4]{};
    inputToWorld->MultiplyPoint(localPoint, worldPoint);

    CropVectorDouble3Array normal{};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column)
            normal[row] += (*worldToInput)[column * 4 + row] * operation.planeNormalInInputModel[column];
    }
    if (!std::all_of(worldPoint, worldPoint + 4, [](double value) { return std::isfinite(value); })
        || std::abs(worldPoint[3]) <= kVectorTolerance) return;
    m_planeWidget.SetWidgetWorldPlane({worldPoint[0] / worldPoint[3], worldPoint[1] / worldPoint[3],
        worldPoint[2] / worldPoint[3]}, normal, {(bounds[1] - bounds[0]) * .5, (bounds[3] - bounds[2]) * .5});
}

std::optional<CropOpItem> CropBridge::Impl::BuildBoxOp()
{
    CropOpItem operation;
    operation.geometryType = CropShape::Box;
    operation.removalMode = m_removalMode;

    CropVectorDouble3Array baseCenter = {};
    CropVectorDouble3Array baseSize = {};
    CropMatrixDouble16Array baseToNow = CropAlgorithm::GetIdentityMatrix();
    if (!m_boxWidget.GetCurrentWorldBox(baseCenter, baseSize, baseToNow)) {
        return std::nullopt;
    }

    vtkNew<vtkMatrix4x4> boxToInitialWorld;
    boxToInitialWorld->Identity();
    for (int axis = 0; axis < 3; ++axis) {
        boxToInitialWorld->SetElement(axis, axis, baseSize[axis] * 0.5);
        boxToInitialWorld->SetElement(axis, 3, baseCenter[axis]);
    }
    vtkNew<vtkMatrix4x4> baseToNowMatrix;
    baseToNowMatrix->DeepCopy(baseToNow.data());
    vtkNew<vtkMatrix4x4> boxToWorld;
    vtkMatrix4x4::Multiply4x4(baseToNowMatrix, boxToInitialWorld, boxToWorld);
    vtkNew<vtkMatrix4x4> worldToInput;
    const auto worldToInputValues=GetWorldToInput();
    if(!worldToInputValues)return std::nullopt;
    worldToInput->DeepCopy(worldToInputValues->data());
    vtkNew<vtkMatrix4x4> boxToInput;
    vtkMatrix4x4::Multiply4x4(worldToInput, boxToWorld, boxToInput);
    vtkMatrix4x4::DeepCopy(operation.boxToInputModelMatrix.data(), boxToInput);
    return operation;
}

std::optional<CropOpItem> CropBridge::Impl::BuildPlaneOp()
{
    CropOpItem operation;
    operation.geometryType = CropShape::Plane;
    operation.removalMode = m_removalMode;

    CropVectorDouble3Array worldOrigin = {};
    CropVectorDouble3Array worldNormal = { 0.0, 0.0, 1.0 };
    if (!m_planeWidget.GetCurrentWorldPlane(worldOrigin, worldNormal)) {
        return std::nullopt;
    }
    vtkNew<vtkMatrix4x4> worldToInput;
    const auto worldToInputValues=GetWorldToInput();
    if(!worldToInputValues)return std::nullopt;
    worldToInput->DeepCopy(worldToInputValues->data());
    const double worldPoint[4] = { worldOrigin[0], worldOrigin[1], worldOrigin[2], 1.0 };
    double inputPoint[4] = {};
    worldToInput->MultiplyPoint(worldPoint, inputPoint);
    if(!std::isfinite(inputPoint[3])||std::abs(inputPoint[3])<=kVectorTolerance)return std::nullopt;
    const double inverseW=1.0/inputPoint[3];
    operation.planeCenterInInputModel = {
        inputPoint[0] * inverseW,
        inputPoint[1] * inverseW,
        inputPoint[2] * inverseW
    };

    vtkNew<vtkMatrix4x4> inputToWorld;
    vtkMatrix4x4::Invert(worldToInput, inputToWorld);
    inputToWorld->Transpose();
    const double worldVector[4] = { worldNormal[0], worldNormal[1], worldNormal[2], 0.0 };
    double inputVector[4] = {};
    inputToWorld->MultiplyPoint(worldVector, inputVector);
    operation.planeNormalInInputModel = {
        inputVector[0], inputVector[1], inputVector[2]
    };
    if (vtkMath::Normalize(operation.planeNormalInInputModel.data()) <= kVectorTolerance) {
        return std::nullopt;
    }
    return operation;
}

bool CropBridge::Impl::GetOpSame(const CropOpItem& first,const CropOpItem& second) const
{ return CropGeometry::GetOperationsSame(first,second); }

CropBoundsDouble6Array CropBridge::Impl::GetWidgetWorldBounds() const
{
    auto bounds=GetWorldBounds();if(!m_referenceService)return {};
    double span=0;
    for(int i=0;i<3;++i) {
        if(!std::isfinite(bounds[2*i])||!std::isfinite(bounds[2*i+1])||bounds[2*i]>bounds[2*i+1])return {};
        span=std::max(span,bounds[2*i+1]-bounds[2*i]);
    }
    const double padding=span>0?span*0.1:1;
    // Widget placement may pad a flat source, while the frozen Root AABB stays exact.
    for(int i=0;i<3;++i)if(bounds[2*i]==bounds[2*i+1]) {bounds[2*i]-=padding;bounds[2*i+1]+=padding;}
    return bounds;
}

CropBoundsDouble6Array CropBridge::Impl::GetWorldBounds() const
{
    CropBoundsDouble6Array bounds = {};
    if (!m_referenceService || !CropAlgorithm::GetInputValid(m_input)) {
        return bounds;
    }
    bounds = {
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest()
    };
    for (int corner = 0; corner < 8; ++corner) {
        const std::array<double, 3> modelPoint = {
            m_input.inputModelBounds[(corner & 1) ? 1 : 0],
            m_input.inputModelBounds[(corner & 2) ? 3 : 2],
            m_input.inputModelBounds[(corner & 4) ? 5 : 4]
        };
        const auto worldPoint =
            m_referenceService->GetWorldPosition(modelPoint);
        if (!worldPoint) {
            return {};
        }
        for (int axis = 0; axis < 3; ++axis) {
            bounds[axis * 2] = std::min(
                bounds[axis * 2], (*worldPoint)[axis]);
            bounds[axis * 2 + 1] = std::max(
                bounds[axis * 2 + 1], (*worldPoint)[axis]);
        }
    }
    return bounds;
}

std::optional<CropMatrixDouble16Array> CropBridge::Impl::GetWorldToInput() const
{
    if(!m_referenceService)return std::nullopt;
    const auto modelToWorld=m_referenceService->GetModelToWorld();
    if(!modelToWorld || !std::all_of(modelToWorld->begin(),modelToWorld->end(),[](double v){return std::isfinite(v);})
        || (*modelToWorld)[12]!=0 || (*modelToWorld)[13]!=0 || (*modelToWorld)[14]!=0 || (*modelToWorld)[15]!=1)return std::nullopt;
    vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(modelToWorld->data());
    if(!std::isfinite(matrix->Determinant())||matrix->Determinant()==0)return std::nullopt;
    matrix->Invert();CropMatrixDouble16Array values{};vtkMatrix4x4::DeepCopy(values.data(),matrix);
    if(!std::all_of(values.begin(),values.end(),[](double v){return std::isfinite(v);}))return std::nullopt;
    return values;
}

CropMaterializationCandidate CropBridge::Impl::BuildResultFailure(
    const CropBuildParams& params,
    const CropFailure failureReason,
    const char* message) const
{
    CropMaterializationCandidate result;
    result.documentId=params.documentId;result.nodeId=params.nodeId;result.requestId=params.requestId;
    result.failureReason = failureReason;
    result.sourceRevision = params.sourceRevision;
    result.nodeCount = params.nodeCount;
    result.operations = params.operations;
    result.message = message;
    return result;
}

bool CropBridge::Impl::BuildCropResult(
    CropNodeId nodeId,
    CropCandidateCallback onComplete,CropBuildOptions options,CropRequestId requestId,RoiReadSnapshot roi)
{
    if (!onComplete) {
        return false;
    }

    const auto input=m_input;
    CropBuildParams params;
    params.documentId=m_tree.GetDocumentId();params.nodeId=nodeId;params.requestId=requestId;
    params.availableRamBytes=options.availableRamBytes;params.meshTolerance=options.meshTolerance;
    params.maxCells=options.maxCells;params.maxDepth=options.maxDepth;
    if(input.data)params.sourceRevision=input.data->self;
    params.operations=m_tree.GetPath(nodeId);params.nodeCount=params.operations.size();
    if(m_buildTask||m_hasDrag) {onComplete(BuildResultFailure(params,CropFailure::Busy,"A crop result build is already running."));return false;}
    if(!m_tree.GetNode(nodeId)) {onComplete(BuildResultFailure(params,CropFailure::NodeNotFound,"The requested crop node does not exist."));return false;}
    if (roi) {
        if (nodeId!=m_tree.GetRootId() || m_pendingShader) return false;
        params.operations.clear(); params.nodeCount=0;
        auto cancelled=std::make_shared<std::atomic<bool>>(false);
        auto task=m_buildRouter.BuildRoiTask(input,params,std::move(roi),[cancelled]{return cancelled->load(std::memory_order_acquire);});
        return task && StartBuildTask(std::move(*task),std::move(params),std::move(cancelled),std::move(onComplete));
    }
    if(nodeId==m_tree.GetRootId()) {onComplete(BuildResultFailure(params,CropFailure::NoCropOperations,"Root has no crop operations."));return false;}
    if(!CropAlgorithm::GetInputValid(input)||params.operations.empty()) {
        onComplete(BuildResultFailure(params,CropFailure::BadInput,"The frozen crop source is invalid."));return false;
    }

    const auto tableResult =
        CropAlgorithm::BuildPredicateTable(
            params.operations,
            params.nodeCount);
    if (!tableResult.isSucceeded
        || !tableResult.predicateTable) {
        onComplete(BuildResultFailure(
            params,
            CropFailure::BadInput,
            "Crop absolute predicate prefix is invalid."));
        return false;
    }
    CropShaderPayload payload;
    payload.revision = m_activePayload.revision;
    payload.sourceStamp = GetInputStamp(input);
    payload.nodeCount = params.nodeCount;
    payload.predicateTable =
        tableResult.predicateTable;
    auto isCancelled = std::make_shared<std::atomic<bool>>(false);
    auto task = m_buildRouter.BuildResultTask(
        input,
        params,
        std::move(payload),
        [isCancelled] { return isCancelled->load(std::memory_order_acquire); });
    if (!task) {
        onComplete(BuildResultFailure(
            params,
            CropFailure::VersionMismatch,
            "Crop build snapshot is inconsistent."));
        return false;
    }

    return StartBuildTask(std::move(*task),std::move(params),std::move(isCancelled),std::move(onComplete));
}

bool CropBridge::Impl::StartBuildTask(std::packaged_task<CropMaterializationCandidate()> task,
    CropBuildParams params, std::shared_ptr<std::atomic<bool>> isCancelled, CropCandidateCallback onComplete)
{
    BuildTask active;
    active.isCancelled = std::move(isCancelled);
    active.result = task.get_future().share();
    active.callback = std::move(onComplete);
    active.params = std::move(params);
    active.phase = std::make_shared<std::atomic<std::uint64_t>>(1);
    try {
        active.worker = std::thread(
            [task = std::move(task), phase = active.phase,
                onWork = onWorkAvailable]() mutable {
                phase->store(2, std::memory_order_release);
                task();
                task = {};
                phase->store(3, std::memory_order_release);
                try { if (onWork) onWork(); } catch (...) {}
                onWork={};
                phase->store(4, std::memory_order_release);
            });
    }
    catch (...) {
        active.callback(BuildResultFailure(
            active.params,
            CropFailure::WorkerStartFailed,
            "Crop build worker could not start."));
        return false;
    }
    if (!active.worker.joinable()) {
        active.callback(BuildResultFailure(
            active.params,
            CropFailure::WorkerStartFailed,
            "Crop build worker is not joinable."));
        return false;
    }
    // worker 独占冻结参数，后续历史分支不会改变本次目标。
    m_buildTask=std::move(active);
    return true;
}

bool CropBridge::Impl::GetBuildTickNeeded() const
{
    return m_buildTask
        && m_buildTask->phase->load(std::memory_order_acquire) >= 3;
}

HostInternal::FeatureOperationState CropBridge::Impl::GetExecutionState() const
{
    HostInternal::FeatureOperationState state;
    if (!m_buildTask || !m_buildTask->phase) return state;
    state.stateRevision = std::min<std::uint64_t>(3,m_buildTask->phase->load(std::memory_order_acquire));
    state.status = state.stateRevision == 1 ? HostInternal::FeatureRunStatus::Preparing
        : state.stateRevision == 2 ? HostInternal::FeatureRunStatus::Running : HostInternal::FeatureRunStatus::Ready;
    if (state.status == HostInternal::FeatureRunStatus::Ready) {
        try {
            if (!m_buildTask->result.get().isSucceeded) state.status = HostInternal::FeatureRunStatus::Failed;
        }
        catch (...) { state.status = HostInternal::FeatureRunStatus::Failed; }
    }
    state.progress = state.status == HostInternal::FeatureRunStatus::Ready ? 1.0 : 0.0;
    return state;
}

HostInternal::FeatureOperationState CropBridge::GetExecutionState() const
{
    return m_impl ? m_impl->GetExecutionState() : HostInternal::FeatureOperationState{};
}

bool CropBridge::Impl::SendBuildResult()
{
    if (!GetBuildTickNeeded()) {
        return false;
    }
    // The future is ready before the work notification completes.
    // Join only after the worker has released the notification and exited.
#ifdef _WIN32
    if (WaitForSingleObject(m_buildTask->worker.native_handle(),0)!=WAIT_OBJECT_0) return false;
#else
    if (m_buildTask->phase->load(std::memory_order_acquire)!=4) return false;
#endif
    auto active = std::move(*m_buildTask);
    m_buildTask.reset();
    active.worker.join();
    CropMaterializationCandidate result;
    try {
        result = active.result.get();
    }
    catch (const std::exception& error) {
        result = BuildResultFailure(
            active.params,
            CropFailure::WorkerFailed,
            error.what());
    }
    catch (...) {
        result = BuildResultFailure(
            active.params,
            CropFailure::WorkerFailed,
            "Crop build worker failed with an unknown exception.");
    }
    // 取消后即使 worker 刚好完成，也不能把该候选发布给已失效输入。
    if (active.isCancelled->load(std::memory_order_acquire)) {
        result = BuildResultFailure(active.params, CropFailure::Cancelled,
            "The crop build was cancelled before publication.");
        result.isCancelled = true;
    }
    if (active.callback) active.callback(std::move(result));
    return true;
}

bool CropBridge::Impl::GetShaderCommitted() const
{
    return m_activePayload.revision!=0 && m_activePayload.sourceStamp==GetInputStamp(m_input)
        && m_activePayload.nodeCount==m_activePath.size() && m_activePayload.predicateTable
        && m_activePayload.predicateTable->operationCount==m_activePath.size();
}

bool CropBridge::Impl::GetTargetsReady() const
{
    if (m_targets.empty()) {
        return false;
    }
    const RenderInputStamp inputStamp =
        GetInputStamp(m_input);
    return GetDataRevisionRefValid(inputStamp.dataRevision)
        && std::all_of(
            m_targets.begin(),
            m_targets.end(),
            [&inputStamp](const auto& target) {
                if (!target.service || !target.effect) {
                    return false;
                }
                const auto stamp =
                    target.service->GetRenderInputStamp();
                return stamp && *stamp == inputStamp;
            });
}



bool CropBridge::Impl::SetWidgetContext(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer, bool clearCommit,
    CropInputSnapshot* initialInput)
{
    vtkSmartPointer<vtkRenderWindowInteractor> targetInteractor = interactor;
    vtkSmartPointer<vtkRenderer> targetRenderer = renderer;
    if (!IsCropWidgetTarget(targetInteractor, targetRenderer)) return false;

    struct Replacement {
        CropBoxWidget box;
        CropPlaneWidget plane;
        CropCurveWidget curve;
    };
    std::optional<Replacement> replacement;
    if (m_widgetInteractor.GetPointer() != interactor || m_widgetRenderer.GetPointer() != renderer) {
        replacement.emplace();
        // Stage independent VTK widgets. The live widgets still own their props,
        // observers and gesture snapshots until all of the replacements are ready.
        if (!m_boxWidget.PrepareContext(replacement->box, interactor, renderer)
            || !m_planeWidget.PrepareContext(replacement->plane, interactor, renderer)
            || !m_curveWidget.PrepareContext(replacement->curve, interactor, renderer)
            || !IsCropWidgetTarget(targetInteractor, targetRenderer)) return false;
        if (!inputBindings.empty()) {
            replacement->box.SetInputBindings(inputBindings);
            replacement->plane.SetInputBindings(inputBindings);
            replacement->curve.SetInputBindings(inputBindings);
        }
    }

    if (!RetireReboundInteractions(clearCommit)) return false;
    // Initial input is only possible before any document or widget gesture
    // exists. Acquire it after the replacement widgets have been validated.
    if (initialInput && !SetCropInput(std::move(*initialInput))) return false;
    const bool hadGesture = hasInputGesture || m_hasDrag || needsInputCleanup;
    hasInputGesture = false;
    needsInputCleanup = false;
    m_hasDrag = false;
    m_dragStart.reset();
    if (replacement) {
        m_boxWidget.CommitContext(replacement->box);
        m_planeWidget.CommitContext(replacement->plane);
        m_curveWidget.CommitContext(replacement->curve);
        m_widgetInteractor = interactor;
        m_widgetRenderer = renderer;
    } else if (hadGesture) {
        if (m_geometryType == CropShape::Box) m_boxWidget.CancelGesture();
        else if (m_geometryType == CropShape::Plane) m_planeWidget.CancelGesture();
        else m_curveWidget.CancelGesture();
        ApplyInputBindings();
    }
    return true;
}

bool CropBridge::Impl::SetWidgetActive(const bool isActive)
{
    if (!isActive) ClearGeometryViews();
    if(!isActive)(void)ClearInteractions();
    const bool box=m_boxWidget.SetEnabled(isActive&&m_geometryType==CropShape::Box);
    const bool plane=m_planeWidget.SetEnabled(isActive&&m_geometryType==CropShape::Plane);
    const bool curve=m_curveWidget.SetEnabled(isActive&&(m_geometryType==CropShape::Sphere||m_geometryType==CropShape::Cylinder));
    if(m_referenceService)(void)m_referenceService->SetRenderNeeded();
    return box&&plane&&curve;
}

void CropBridge::Impl::ClearShaderStage()
{
    const bool wasRebind = m_pendingShader && m_pendingShader->isTargetRebind;
    if (m_pendingShader) {
        for (const auto& target : m_pendingShader->targets) {
            (void)target.effect->ClearCropStage(
                m_pendingShader->payload.revision);
        }
        if (m_pendingShader->isTargetRebind) {
            for (const auto& target : m_pendingShader->targets) {
                const bool isCurrentTarget = std::any_of(
                    m_targets.begin(),
                    m_targets.end(),
                    [&target](const auto& current) {
                        return current.service.get()
                                == target.service.get()
                            && current.effect.get()
                                == target.effect.get();
                    });
                if (isCurrentTarget || !target.service
                    || !target.effect) {
                    continue;
                }
                // 重绑定尚未提交时，新 target 只持有 staged/replay 资源；
                // 取消事务必须把临时 effect 一并拆除，旧 target 继续显示 committed。
                (void)target.effect->ClearCropParams();
                (void)target.service->DetachRenderEffect(
                    target.effect.get());
            }
        }
    }
    m_pendingShader.reset();
    // A target rebind stages only replacement effects. Dropping it must not
    // cancel the gesture or release the live view's interaction sources.
    if (!wasRebind) {
        m_hasDrag = false;
        m_dragStart.reset();
        (void)SetInteraction(m_commitSource, false);
    }
}

void CropBridge::Impl::ClearShader()
{
    ClearShaderStage();
    for (const auto& target : m_targets) {
        if (target.effect) {
            (void)target.effect->ClearCropParams();
        }
    }
}

void CropBridge::Impl::ClearTargets()
{
    ClearGeometryViews();
    m_geometryTargets.clear();
    for (const auto& target : m_targets) {
        if (target.service && target.effect) {
            (void)target.service->DetachRenderEffect(
                target.effect.get());
            // 解绑后立刻请求一帧，避免旧裁剪效果残留到视口下一次重绘。
            (void)target.service->SetRenderNeeded();
        }
    }
    m_targets.clear();
}

bool CropBridge::Impl::ExitCrop()
{
    // 先拒绝 widget 回调，再关闭 VTK 控件；Off 期间的结束事件只能清理交互态。
    m_isActive = false;
    m_hasDrag = false;
    m_dragStart.reset();
    (void)ClearInteractions();
    m_boxWidget.SetEnabled(false);
    m_planeWidget.SetEnabled(false);
    m_curveWidget.SetEnabled(false);
    // 已接纳命令继续完成；Exit 只关闭控件和模式编辑权。
    ClearGeometryViews();
    hasInputGesture = false;
    needsInputCleanup = false;
    ApplyInputBindings();
    m_editNode=0;
    if(!m_commands.GetIsEmpty())(void)SetInteraction(m_commitSource,true);
    m_removalMode = CropRemovalMode::None;
    // 当前 committed 节点保持不变；这里只发布一帧，让 reference renderer
    // 在 Timer 渲染链中刷新已经关闭的 Box/Plane 控件。
    if (m_referenceService) {
        (void)m_referenceService->SetRenderNeeded();
    }
    return true;
}

std::array<const InteractionSource*, 4> CropBridge::Impl::InteractionSources() const noexcept
{
    return {&m_boxSource, &m_planeSource, &m_curveSource, &m_commitSource};
}

bool CropBridge::Impl::RetireReboundInteractions(bool clearCommit)
{
    if (!m_referenceService) return true;
    const auto sources = InteractionSources();
    const auto count = clearCommit ? sources.size() : sources.size() - 1;
    const auto wasLive = m_liveInteractions;
    for (std::size_t i = 0; i < count; ++i) {
        if (!wasLive[i]) continue;
        if (!m_referenceService->SetInteracting(*sources[i], false)) {
            while (i > 0) {
                --i;
                if (wasLive[i] && !m_referenceService->SetInteracting(*sources[i], true)) {
                    m_liveInteractions[i] = false;
                    needsInputCleanup = true;
                }
            }
            return false;
        }
    }
    std::fill_n(m_liveInteractions.begin(), count, false);
    return true;
}

bool CropBridge::Impl::SetInteraction(
    const InteractionSource& source,
    const bool isInteracting)
{
    const bool ok=m_referenceService && m_referenceService->SetInteracting(source, isInteracting);
    if (ok) {
        const auto sources = InteractionSources();
        const auto found = std::find(sources.begin(), sources.end(), &source);
        if (found != sources.end()) m_liveInteractions[std::distance(sources.begin(), found)] = isInteracting;
    }
    if(!ok&&!isInteracting&&hasInputGesture&&!(source==m_commitSource))needsInputCleanup=true;
    return ok;
}

bool CropBridge::Impl::ClearInteractions()
{
    const bool isDragCleared = ClearDragSources();
    if (!m_referenceService) {
        return isDragCleared;
    }
    const bool isCommitCleared =
        SetInteraction(m_commitSource, false);
    return isDragCleared && isCommitCleared;
}

bool CropBridge::Impl::ClearDragSources()
{
    m_sliceDrag.reset();
    if (!m_referenceService) {
        return true;
    }
    const bool isBoxCleared =
        SetInteraction(m_boxSource, false);
    const bool isPlaneCleared =
        SetInteraction(m_planeSource, false);
    const bool isCurveCleared=SetInteraction(m_curveSource,false);
    return isBoxCleared && isPlaneCleared && isCurveCleared;
}

bool CropBridge::Impl::GetCropActive() const
{
    return m_isActive;
}

bool CropBridge::Impl::GetCropBound() const
{
    // Render input 是否仍匹配由具体 history 动作检查；Host 用结构 binding
    // 在 Exit 后继续跟踪输入换代，并及时退休旧 history。
    return m_referenceService
        && !m_targets.empty();
}

CropHistoryState CropBridge::Impl::GetCropHistory() const
{
    CropHistoryState state;
    state.nodeCount=m_activePath.size();state.operationCount=m_tree.GetNodeCount()?m_tree.GetNodeCount()-1:0;
    state.editMode=m_removalMode;state.hasEditableOp=m_editNode!=0;state.isEditing=m_isActive;state.isDragging=m_hasDrag;
    state.hasPendingEdits = m_commands.GetPendingCount() != 0;
    state.documentId=m_tree.GetDocumentId();state.stateRevision=m_tree.GetRevision();
    state.requestedHead=m_tree.GetRequestedHead();state.appliedHead=m_tree.GetAppliedHead();state.renderedHead=GetRenderedHead();
    return state;
}

std::optional<CropViewPreviewInternal> CropBridge::GetViewStateInternal(
    const FeatureViewService* service) const {
    return m_impl->GetOwnerReady()?m_impl->GetViewStateInternal(service):std::nullopt;
}

CropBridge::CropBridge()
    : m_impl(std::make_unique<Impl>())
{
}

CropBridge::~CropBridge() = default;

bool CropBridge::StartView(const CropViewRequest& request) { return m_impl->StartView(request); }
bool CropBridge::StartView(
    const CropViewRequest& request,
    CropInputSnapshot input)
{
    return m_impl->StartView(request, std::move(input));
}
bool CropBridge::ClearBindings() { return m_impl->ClearBindings(); }
bool CropBridge::SetCropInput(CropInputSnapshot input)
{
    return m_impl->GetOwnerReady()
        && m_impl->SetCropInput(std::move(input));
}
CropEditAdmission CropBridge::SendRequest(CropEditRequest request, bool discardDraft, bool pageDraft)
{ return m_impl->SendRequest(std::move(request), discardDraft, pageDraft); }
std::vector<CropNodeId> CropBridge::GetDraftNodes(CropNodeId anchor) const
{ return m_impl->GetDraftNodes(anchor); }
CropHistorySnapshot CropBridge::GetHistory(CropNodeId after,std::size_t limit) const
{ return m_impl->GetOwnerReady()?m_impl->GetHistory(after,limit):CropHistorySnapshot{}; }
CropPruneImpact CropBridge::GetPruneImpact(const CropPruneRequest& request) const
{ return m_impl->GetOwnerReady()?m_impl->GetPruneImpact(request):CropPruneImpact{}; }
std::optional<CropNodeSnapshot> CropBridge::GetNode(CropNodeId node) const
{ return m_impl->GetOwnerReady()?m_impl->GetNode(node):std::nullopt; }
std::optional<CropEditOutcome> CropBridge::GetOutcome(CropRequestId id) const
{ return m_impl->GetOwnerReady()?m_impl->GetOutcome(id):std::nullopt; }
CropInputSnapshot CropBridge::GetSource() const { return m_impl->GetOwnerReady()?m_impl->GetSource():CropInputSnapshot{}; }
std::shared_ptr<RenderEffect> CropBridge::GetViewEffect(const FeatureViewService* service) const {
    return m_impl->GetOwnerReady()?m_impl->GetViewEffect(service):nullptr;
}
bool CropBridge::SetInputSource(std::optional<DataRevisionRef> output)
{ return m_impl->SetInputSource(output); }
std::optional<CropResultRecord> CropBridge::GetInputSourceResult() const
{ return m_impl->GetOwnerReady() ? m_impl->GetInputSourceResult() : std::nullopt; }
std::optional<DataRevisionRef> CropBridge::GetParentOutput(CropNodeId nodeId) const
{ return m_impl->GetOwnerReady() ? m_impl->GetParentOutput(nodeId) : std::nullopt; }
CropNodeId CropBridge::GetInputSourceNode() const
{ return m_impl->GetOwnerReady() ? m_impl->GetInputSourceNode() : 0; }
bool CropBridge::GetResultsValid(const std::vector<CropResultRecord>& results) const { return m_impl->GetOwnerReady()&&m_impl->GetResultsValid(results); }
void CropBridge::SetResults(std::vector<CropResultRecord>&& results) noexcept { m_impl->SetResults(std::move(results)); }
CropDocumentArchive CropBridge::GetArchive() const { return m_impl->GetOwnerReady()?m_impl->GetArchive():CropDocumentArchive{}; }
CropFailure CropBridge::SetArchive(const CropDocumentArchive& archive,std::vector<CropNodeMapping>& mappings) {return m_impl->SetArchive(archive,mappings);}
bool CropBridge::CancelPending() { return m_impl->CancelPending(); }
bool CropBridge::ClearDocument() { return m_impl->ClearDocument(); }


CropBridge::SourceCommit::SourceCommit(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
CropBridge::SourceCommit::~SourceCommit() = default;
CropBridge::SourceCommit::SourceCommit(SourceCommit&&) noexcept = default;
CropBridge::SourceCommit& CropBridge::SourceCommit::operator=(SourceCommit&&) noexcept = default;
bool CropBridge::GetSourceTransitionNeeded() const {return m_impl->GetLeaseReady()&&m_impl->GetSourceTransitionNeeded();}
std::optional<CropBridge::SourceCommit> CropBridge::BuildSourceCommit(CropNodeId nodeId,bool isQueued)
{
    auto prepared=m_impl->BuildSourceCommit(nodeId,isQueued);
    if(!prepared)return std::nullopt;
    return SourceCommit(std::move(prepared));
}
CropFailure CropBridge::GetPreparationFailure() const {return m_impl->GetOwnerReady()?m_impl->preparationFailure:CropFailure::PreviewNotReady;}
bool CropBridge::GetSourceCommitReady(const SourceCommit& prepared) const noexcept
{return prepared.m_impl && m_impl->GetSourceCommitReady(*prepared.m_impl);}
void CropBridge::SetSourceCommit(SourceCommit&& prepared) noexcept {m_impl->SetSourceCommit(std::move(prepared.m_impl));}

bool CropBridge::SwitchCropBox()
{
    return m_impl->GetLeaseReady()
        && m_impl->SwitchCrop(CropShape::Box);
}
bool CropBridge::SwitchCropPlane()
{
    return m_impl->GetLeaseReady()
        && m_impl->SwitchCrop(CropShape::Plane);
}
bool CropBridge::SetCropMode(const CropRemovalMode removalMode)
{
    return m_impl->GetLeaseReady()
        && m_impl->SetCropMode(removalMode);
}
bool CropBridge::PreviousCrop()
{
    return m_impl->GetLeaseReady() && m_impl->PreviousCrop();
}
bool CropBridge::NextCrop()
{
    return m_impl->GetLeaseReady() && m_impl->NextCrop();
}
bool CropBridge::SetCropNode(CropNodeId nodeId)
{
    return m_impl->GetLeaseReady()
        && m_impl->SetCropNode(nodeId);
}
bool CropBridge::ExitCrop()
{
    return m_impl->GetOwnerReady() && m_impl->ExitCrop();
}
bool CropBridge::GetCropActive() const
{
    return m_impl->GetLeaseReady() && m_impl->GetCropActive();
}
bool CropBridge::GetCropBound() const
{
    return m_impl->GetLeaseReady() && m_impl->GetCropBound();
}
CropHistoryState CropBridge::GetCropHistory() const
{
    return m_impl->GetOwnerReady()
        ? m_impl->GetCropHistory()
        : CropHistoryState{};
}
bool CropBridge::GetShaderTickNeeded() const
{
    return m_impl->GetLeaseReady()
        && m_impl->GetShaderTickNeeded();
}
bool CropBridge::SendShaderCommit()
{
    return m_impl->GetLeaseReady()
        && m_impl->SendShaderCommit();
}
bool CropBridge::BuildCropResult(
    CropInputSnapshot rootInput,
    CropCandidateCallback onComplete)
{
    return m_impl->GetLeaseReady()
        && rootInput.data && m_impl->GetSource().data
        && rootInput.data->self==m_impl->GetSource().data->self
        && m_impl->BuildCropResult(m_impl->GetCropHistory().appliedHead,std::move(onComplete));
}
bool CropBridge::BuildCropResult(CropNodeId nodeId,CropCandidateCallback onComplete)
{
    return m_impl->GetLeaseReady()&&m_impl->BuildCropResult(nodeId,std::move(onComplete));
}
bool CropBridge::GetBuildTickNeeded() const
{
    return m_impl->GetOwnerReady()
        && m_impl->GetBuildTickNeeded();
}
bool CropBridge::SendBuildResult()
{
    return m_impl->GetOwnerReady()
        && m_impl->SendBuildResult();
}

void CropBridge::SetWorkAvailable(std::function<void()> onWorkAvailable)
{
    m_impl->onWorkAvailable = std::move(onWorkAvailable);
}

bool CropBridge::BuildCropResult(CropNodeId nodeId,CropBuildOptions options,CropRequestId requestId,CropCandidateCallback onComplete,RoiReadSnapshot roi)
{ return m_impl&&m_impl->GetLeaseReady()&&m_impl->BuildCropResult(nodeId,std::move(onComplete),options,requestId,std::move(roi)); }

void CropBridge::ForgetOutcome(CropRequestId id) { if(m_impl&&m_impl->GetOwnerReady())m_impl->ForgetOutcome(id); }

bool CropBridge::SwitchCropCylinder(){return m_impl->GetLeaseReady()&&m_impl->SwitchCrop(CropShape::Cylinder);}
bool CropBridge::SwitchCropSphere(){return m_impl->GetLeaseReady()&&m_impl->SwitchCrop(CropShape::Sphere);}

bool CropBridge::Impl::RefreshWidgetTransform()
{
    for(const auto& binding:m_geometryBindings) {
        const auto stamp=binding.target.view->GetRenderInputStamp();
        if(!GetTargetLeaseReady(binding.target) || !stamp || *stamp!=GetInputStamp(m_input)) {
            ClearGeometryViews(); break;
        }
    }
    if(!GetLeaseReady()||!m_isActive||(m_geometryType!=CropShape::Sphere&&m_geometryType!=CropShape::Cylinder))return false;
    const auto matrix=m_referenceService->GetModelToWorld();
    if(matrix&&m_curveWidget.GetTransformSame(*matrix))return false;
    const auto operation=m_curveWidget.GetGeometry();const bool enabled=m_curveWidget.GetEnabled();
    m_hasDrag=false;m_dragStart.reset();(void)SetInteraction(m_curveSource,false);
    m_curveWidget.SetEnabled(false);
    if(matrix&&m_curveWidget.SetGeometry(operation,*matrix)&&enabled)m_curveWidget.SetEnabled(true);
    (void)m_referenceService->SetRenderNeeded();return true;
}
bool CropBridge::RefreshWidgetTransform(){return m_impl&&m_impl->RefreshWidgetTransform();}

CropPreviewPrecision CropBridge::GetPreviewPrecision(const FeatureViewService* service,const std::vector<CropVectorDouble3Array>& points) const {
    return m_impl->GetOwnerReady()?m_impl->GetPreviewPrecision(service,points):CropPreviewPrecision{};
}

std::optional<std::vector<CropOpItem>> CropBridge::Impl::GetCropOperations() const {
    if (!GetLeaseReady() || m_buildTask || m_pendingShader || m_hasDrag) return {};
    return m_tree.GetPath(m_tree.GetAppliedHead());
}
std::vector<CropNodeId> CropBridge::Impl::GetAppliedPathIds() const {
    if (!GetOwnerReady()) return {};
    return m_tree.GetPathNodeIds(m_tree.GetAppliedHead());
}
std::optional<std::vector<CropOpItem>> CropBridge::GetCropOperations() const {
    return m_impl ? m_impl->GetCropOperations():std::nullopt;
}
std::vector<CropNodeId> CropBridge::GetAppliedPathIds() const {
    return m_impl ? m_impl->GetAppliedPathIds():std::vector<CropNodeId>{};
}
void CropBridge::DetachPageDraft() {
    if (m_impl) m_impl->DetachPageDraft();
}

CropGeometryOverlay* CropBridge::Impl::FindSliceOverlay(std::string_view viewId) const
{
    for (const auto& binding : m_geometryBindings) {
        const auto role = binding.target.role;
        if (binding.target.viewId == viewId && GetTargetLeaseReady(binding.target)
            && (role == HostRenderViewRole::TopDownSlice || role == HostRenderViewRole::FrontBackSlice
                || role == HostRenderViewRole::LeftRightSlice))
            return binding.overlay.get();
    }
    return nullptr;
}

std::optional<CropBridge::Impl::SliceHandle> CropBridge::Impl::PickSliceHandle(
    CropGeometryOverlay& overlay, const InteractionEvent& event) const
{
    const double tolerance = 8.0 * event.displayScale;
    if (m_geometryType == CropShape::Box) {
        const auto face = overlay.GetBoxSliceFace(event.x, event.y, tolerance);
        return face ? std::optional<SliceHandle>{SliceHandle{face, 0}} : std::nullopt;
    }
    const auto cap = overlay.PickCurveSlice(event.x, event.y, tolerance);
    return cap ? std::optional<SliceHandle>{SliceHandle{std::nullopt, *cap}} : std::nullopt;
}

InteractionResult CropBridge::Impl::SendSliceInput(const InteractionEvent& event)
{
    if (!m_sliceDrag) {
        auto* overlay = FindSliceOverlay(event.viewId);
        const auto handle = overlay ? PickSliceHandle(*overlay, event) : std::nullopt;
        const auto point = handle ? overlay->GetSlicePoint(event.x, event.y) : std::nullopt;
        const auto initial = !point ? std::nullopt : handle->boxFace ? BuildBoxOp() : BuildCurveOp();
        const auto transform = initial ? GetWorldToInput() : std::nullopt;
        if (!transform) return {true, true, false};
        SliceDrag drag{event.viewId, *handle, *point, *initial, *transform};
        if (!SetInteraction(handle->boxFace ? m_boxSource : m_curveSource, true)) return {true, true, false};
        m_sliceDrag = std::move(drag);
        hasInputGesture = true;
        m_hasDrag = true;
        return {true, true, true};
    }

    auto& drag = *m_sliceDrag;
    const auto& source = drag.handle.boxFace ? m_boxSource : m_curveSource;
    const auto setOperation = [&](const CropOpItem& op) {
        if (drag.handle.boxFace ? SetBoxOperation(op) : SetCurveOperation(op)) SetGeometryViews();
    };
    const auto finish = [&](bool restore) {
        if (restore) setOperation(drag.original);
        drag.isFinishing = true;
        m_hasDrag = false;
        const bool closed = SetInteraction(source, false);
        if (closed) {
            m_sliceDrag.reset();
            hasInputGesture = false;
            needsInputCleanup = false;
        }
        ApplyInputBindings();
        return InteractionResult{true, true, closed};
    };
    if (drag.isFinishing) return finish(false);
    if (event.eventKind == InteractionEventKind::Cancel || !GetLeaseReady()
        || GetWorldToInput() != drag.worldToInput) return finish(true);
    if (event.viewId != drag.viewId) return {true, true, true};
    if (event.eventKind != InteractionEventKind::PointerMove && event.eventKind != InteractionEventKind::PrimaryRelease)
        return {true, true, true};

    auto* overlay = FindSliceOverlay(event.viewId);
    const auto point = overlay ? overlay->GetSlicePoint(event.x, event.y) : std::nullopt;
    if (point) {
        auto operation = drag.original;
        if (drag.handle.boxFace) {
            vtkNew<vtkMatrix4x4> modelToBox;
            modelToBox->DeepCopy(operation.boxToInputModelMatrix.data());
            modelToBox->Invert();
            const auto [axis, side] = *drag.handle.boxFace;
            double delta = 0.0;
            for (int column = 0; column < 3; ++column)
                delta += modelToBox->GetElement(axis, column) * ((*point)[column] - drag.start[column]);
            const double scale = 1.0 + side * delta * 0.5;
            if (std::isfinite(scale) && scale > 1e-9) {
                for (int row = 0; row < 3; ++row) {
                    auto& matrix = operation.boxToInputModelMatrix;
                    matrix[row * 4 + 3] += matrix[row * 4 + axis] * delta * 0.5;
                    matrix[row * 4 + axis] *= scale;
                }
                setOperation(operation);
            }
        } else {
            const auto& axis = operation.axisInInputModel;
            const auto& center = operation.centerInInputModel;
            const auto axial = [&](const CropVectorDouble3Array& p) {
                return (p[0] - center[0]) * axis[0] + (p[1] - center[1]) * axis[1]
                    + (p[2] - center[2]) * axis[2];
            };
            if (drag.handle.cylinderCap != 0) {
                const double delta = axial(*point) - axial(drag.start);
                operation.height += drag.handle.cylinderCap * delta;
                for (int i = 0; i < 3; ++i) operation.centerInInputModel[i] += axis[i] * delta * 0.5;
            } else {
                const auto distance = [&](const CropVectorDouble3Array& p) {
                    const double along = operation.geometryType == CropShape::Cylinder ? axial(p) : 0.0;
                    return std::hypot(p[0] - center[0] - along * axis[0], p[1] - center[1] - along * axis[1],
                        p[2] - center[2] - along * axis[2]);
                };
                // Apply a model-space delta, preserving the pick offset and the
                // full primitive radius even when the section is off-center.
                operation.radius += distance(*point) - distance(drag.start);
            }
            setOperation(operation);
        }
    }
    if (event.eventKind == InteractionEventKind::PrimaryRelease) {
        const auto operation = drag.handle.boxFace ? BuildBoxOp() : BuildCurveOp();
        if (!operation || GetOpSame(drag.original, *operation)) return finish(false);
        return finish(!SetCandidate(*operation));
    }
    return {true, true, true};
}

bool CropBridge::GetSliceInputAccepted(const InteractionEvent& event) const
{
    const auto& p = *m_impl;
    if (!p.GetOwnerReady() || !p.m_isActive || !p.GetLeaseReady() || !p.GetCropBound()
        || p.m_geometryType == CropShape::Plane || p.m_removalMode == CropRemovalMode::None
        || p.m_sliceDrag || p.m_hasDrag || p.m_pendingShader || !p.m_commands.GetIsEmpty() || p.m_buildTask
        || event.eventKind != InteractionEventKind::PrimaryPress) return false;
    auto* overlay = p.FindSliceOverlay(event.viewId);
    return overlay && p.PickSliceHandle(*overlay, event).has_value();
}

CropNodeId CropBridge::GetAppliedPageDraftAnchor() const
{
    const auto& p = *m_impl;
    if (!p.GetOwnerReady() || p.m_pageDraftNodes.empty()) return 0;
    const auto head = p.m_tree.GetAppliedHead();
    const auto& draft = p.m_pageDraftNodes;
    return std::find(draft.begin(), draft.end(), head) != draft.end() ? draft.front() : 0;
}

bool CropBridge::GetInputGestureActive() const {return m_impl->hasInputGesture||m_impl->needsInputCleanup;}
bool CropBridge::GetInputAccepted(const InteractionEvent& event) const {
    const auto& p=*m_impl;
    if(!p.GetOwnerReady()||!p.m_isActive||!p.GetLeaseReady())return false;
    return p.m_geometryType==CropShape::Box?p.m_boxWidget.GetInputAccepted(event.x,event.y):p.m_geometryType==CropShape::Plane?p.m_planeWidget.GetInputAccepted(event.x,event.y):p.m_curveWidget.GetInputAccepted(event.x,event.y);
}
InteractionResult CropBridge::SendWidgetInput(const InteractionEvent& event) {
    auto& p=*m_impl;if(!p.GetOwnerReady())return {true,true,false};
    if (p.m_sliceDrag || GetSliceInputAccepted(event)) return p.SendSliceInput(event);
    if(event.eventKind==InteractionEventKind::Cancel) {
        if(!p.hasInputGesture&&!p.needsInputCleanup&&!p.m_hasDrag)return {true,true,true};
        // 所有 source 都尝试清理；拒绝时保留捕获和恢复快照，供下一次取消重试。
        bool ok=p.SetInteraction(p.m_boxSource,false);
        ok=p.SetInteraction(p.m_planeSource,false)&&ok;
        ok=p.SetInteraction(p.m_curveSource,false)&&ok;
        if(!ok)return {true,true,false};
        p.needsInputCleanup=false;p.m_hasDrag=false;p.m_dragStart.reset();
        if(p.m_geometryType==CropShape::Box)p.m_boxWidget.CancelGesture();
        else if(p.m_geometryType==CropShape::Plane)p.m_planeWidget.CancelGesture();else p.m_curveWidget.CancelGesture();
        p.hasInputGesture=false;p.ApplyInputBindings();
        return {true,true,true};
    }
    if(event.eventKind==InteractionEventKind::PrimaryPress||event.eventKind==InteractionEventKind::SecondaryPress||event.eventKind==InteractionEventKind::MiddlePress) {
        p.hasInputGesture=true;
        if(p.m_geometryType==CropShape::Box)p.m_boxWidget.StartGesture();else if(p.m_geometryType==CropShape::Plane)p.m_planeWidget.StartGesture();else p.m_curveWidget.StartGesture();
    }
    return {true,false,true};
}
void CropBridge::SetInputBindings(const std::vector<EffectiveBinding>& values){m_impl->inputBindings=values;m_impl->ApplyInputBindings();}
