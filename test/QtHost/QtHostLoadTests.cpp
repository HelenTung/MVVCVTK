// 测试用途：验证宿主数据加载、提交协调、路由、源切换和加载失败处理。
#include "../TestTimer.h"
#include "Host/Internal/HostTimerControl.h"
#include "QtHostMethodCases.h"

#include "App/AppState.h"
#include "App/Services/AppPorts.h"
#include "App/Services/FeatureViewService.h"
#include "Data/DataManager.h"
#include "Data/DataPayloads.h"
#include "Data/VtkDataBridge.h"
#include "Host/HostCommandRouter.h"
#include "Host/HostCoreServices.h"
#include "Host/HostViewRuntimeRegistry.h"
#include "Host/LoadCommitCoordinator.h"
#include "Host/VtkAppHostSession.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/Types/HostRequestTypes.h"
#include "Interaction/InteractionPorts.h"

#include <vtkCamera.h>
#include <vtkCallbackCommand.h>
#include <vtkRenderer.h>
#include <vtkCommand.h>
#include <vtkImageData.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkTIFFWriter.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

class PendingProbeDataManager final : public RawVolumeDataManager {
public:
    DataLoadStageSnapshot GetLoadStage() const override
    {
        m_pendingReadCount.fetch_add(1, std::memory_order_relaxed);
        return RawVolumeDataManager::GetLoadStage();
    }

    int GetPendingReadCount() const noexcept
    {
        return m_pendingReadCount.load(std::memory_order_relaxed);
    }

private:
    mutable std::atomic<int> m_pendingReadCount{ 0 };
};

class SceneProbeDataManager final : public RawVolumeDataManager {
public:
    DataGraphSnapshot GetDataGraph() const override
    {
        if (!isProbeEnabled) return RawVolumeDataManager::GetDataGraph();
        ++graphReadCount;
        if (isGraphFailing) throw std::runtime_error("scene graph probe");
        auto graph = graphOverride ? *graphOverride
            : RawVolumeDataManager::GetDataGraph();
        // 独立控制块仅包住原图，既不复制数据，也不受 Store 自身引用保留影响。
        auto owner = std::make_shared<DataGraphSnapshot>(graph);
        graph.view = std::shared_ptr<const DataGraphView>(owner, graph.view.get());
        lastGraph = graph.view;
        return graph;
    }

    bool isProbeEnabled = false;
    bool isGraphFailing = false;
    std::optional<DataGraphSnapshot> graphOverride;
    mutable int graphReadCount = 0;
    mutable std::weak_ptr<const DataGraphView> lastGraph;
};
ImageMetadata GetLoadMetadata(
    const ImageSourceKind kind = ImageSourceKind::Memory)
{
    ImageMetadata metadata;
    metadata.identity.datasetId = "qt-host-load-dataset";
    metadata.source.kind = kind;
    metadata.source.uri = kind == ImageSourceKind::Memory
        ? "memory://qt-host-load-dataset"
        : "file://qt-host-load-dataset";
    return metadata;
}

HostCoreServices GetLoadCore(
    std::shared_ptr<RawVolumeDataManager> dataManager = {})
{
    HostCoreServices core;
    core.sharedDataMgr = dataManager
        ? std::move(dataManager)
        : std::make_shared<RawVolumeDataManager>();
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState =
        std::make_shared<SharedInteractionState>(
            core.sharedStateBroadcaster);
    return core;
}

std::vector<HostRenderViewConfig> GetLoadViews()
{
    HostRenderViewConfig primary;
    primary.id = "load-primary";
    primary.role = HostRenderViewRole::Primary3D;
    primary.window.viewInit.viewMode = HostRenderMode::Volume;
    primary.renderWindow = vtkSmartPointer<vtkRenderWindow>::New();
    primary.renderWindow->SetOffScreenRendering(1);
    HostRenderViewConfig auxiliary;
    auxiliary.id = "load-aux";
    auxiliary.role = HostRenderViewRole::Auxiliary;
    auxiliary.window.viewInit.viewMode = HostRenderMode::IsoSurface;
    auxiliary.renderWindow = vtkSmartPointer<vtkRenderWindow>::New();
    auxiliary.renderWindow->SetOffScreenRendering(1);
    return { std::move(primary), std::move(auxiliary) };
}

HostReloadRequest GetReload()
{
    HostReloadRequest reload;
    reload.voxels = {
        0.0f, 1.0f, 2.0f, 3.0f,
        4.0f, 5.0f, 6.0f, 7.0f
    };
    reload.geometry = {
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {} };
    reload.metadata = GetLoadMetadata();
    return reload;
}

std::uint64_t GetCommittedEpoch(
    HostViewRuntimeRegistry& views)
{
    std::uint64_t epoch = 0;
    for (const auto& state : views.GetFrameScenes()) {
        epoch = (std::max)(epoch, state.sceneEpoch);
    }
    return epoch;
}

bool SendFrame(
    HostViewRuntimeRegistry& views,
    std::uint64_t& committedEpoch)
{
    if (views.GetFrameRenderPending()) {
        if (views.SendFrameRender(committedEpoch)) {
            views.SendFrameCompletions();
        }
        return true;
    }
    if (!views.CollectFrameUpdates()) return true;
    const auto status = views.BuildFrameStage(committedEpoch + 1);
    if (status == HostFrameStageStatus::Failed
        || status == HostFrameStageStatus::Deferred) {
        views.ClearFrameStage();
        return true;
    }
    if (status == HostFrameStageStatus::Unchanged) {
        views.SendFrameCompletions();
        return true;
    }
    ++committedEpoch;
    views.SetFrameCommit(committedEpoch);
    if (views.SendFrameRender(committedEpoch)) {
        views.SendFrameCompletions();
    }
    return true;
}

bool SetPrimaryBaseline(AbstractDataManager& dataManager,
    VtkImageGridSnapshot* committed = nullptr)
{
    const auto layout = VolumeLayout::Create(
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {}, std::array<double, 9>{ 1,0,0,0,1,0,0,0,1 }, GetLoadMetadata());
    auto buffer = layout
        ? VolumeBuffer::Create(
            std::vector<float>{
                -8.0f, -7.0f, -6.0f, -5.0f,
                -4.0f, -3.0f, -2.0f, -1.0f },
            *layout)
        : std::optional<VolumeBuffer>{};
    if (!buffer || !dataManager.SetFromBuffer(*buffer)) return false;

    const auto stage = dataManager.GetLoadStage();
    VtkImageGridSnapshot published;
    const bool succeeded = stage
        && dataManager.SetLoadCommit(stage, published)
        && published
        && published->binding
        && published->data;
    if (committed) *committed = std::move(published);
    return succeeded;
}

bool SetPrimaryBaseline(HostCoreServices& core)
{
    if (!core.sharedDataMgr || !core.sharedState
        || !SetPrimaryBaseline(*core.sharedDataMgr)) {
        return false;
    }
    const auto current = core.sharedDataMgr->GetPrimaryImage();
    if (!current || !current->image || !current->binding
        || !current->data) {
        return false;
    }

    double scalarRange[2] = {};
    double spacing[3] = {};
    double center[3] = {};
    current->image->GetScalarRange(scalarRange);
    current->image->GetSpacing(spacing);
    current->image->GetCenter(center);
    DataReadyState ready;
    ready.dataRevision = current->data->self;
    ready.bindingRevision = current->binding->revision;
    std::copy_n(scalarRange, 2, ready.scalarRange.begin());
    std::copy_n(spacing, 3, ready.spacing.begin());
    std::copy_n(center, 3, ready.cursorWorld.begin());
    core.sharedState->SetDataReady(ready);
    return true;
}

bool SendSceneReady(HostViewRuntimeRegistry& views,
    const DataRevisionRef& input, std::uint64_t& epoch, DataBindingRevision expectedBinding = 0)
{
    const auto previous = views.GetFrameScenes();
    const auto oldEpoch = previous.empty() ? 0 : previous.front().sceneEpoch;
    const auto oldBinding = previous.empty() || !previous.front().scene.presentation
        ? 0 : previous.front().scene.presentation->bindingRevision;
    const auto started = std::chrono::steady_clock::now();
    for (int poll = 0; poll < 1000; ++poll) {
        if (!SendFrame(views, epoch)) return false;
        const auto scenes = views.GetFrameScenes();
        if (expectedBinding != 0) {
            // 缓存索引可在worker等待额外帧；提交前保持旧一致场景，
            // 提交时两视图必须原子切到目标代次，不能出现混epoch/混binding。
            const bool isConsistent = scenes.size() == 2
                && scenes.front().scene.presentation
                && std::all_of(scenes.begin(), scenes.end(), [&](const auto& scene) {
                    return scene.scene.presentation && scene.scene.presentation->dataRevision == input
                        && scene.sceneEpoch == scenes.front().sceneEpoch
                        && scene.scene.presentation->bindingRevision == scenes.front().scene.presentation->bindingRevision;
                });
            if (!isConsistent || (scenes.front().scene.presentation->bindingRevision != expectedBinding
                && (scenes.front().sceneEpoch != oldEpoch
                    || scenes.front().scene.presentation->bindingRevision != oldBinding))
                || (scenes.front().scene.presentation->bindingRevision == expectedBinding
                    && expectedBinding != oldBinding && scenes.front().sceneEpoch <= oldEpoch)) {
                std::cerr << "Scene binding wait observed a mixed or unexpected frame; poll=" << poll << '\n';
                return false;
            }
        }
        if (!views.GetFrameRenderPending() && epoch != 0
            && scenes.size() == 2
            && std::all_of(scenes.begin(), scenes.end(), [&](const auto& scene) {
                return scene.scene.presentation && scene.scene.presentation->dataRevision == input
                    && (expectedBinding == 0 || scene.scene.presentation->bindingRevision == expectedBinding);
            })) {
            if (expectedBinding != 0)
                std::cout << "SCENE_BIND_READY polls=" << poll + 1 << " elapsed_ms="
                    << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count()
                    << " binding=" << expectedBinding << '\n';
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::cerr << "Scene fixture did not become ready; epoch=" << epoch << '\n';
    for (const auto& state : views.GetViewStates()) {
        std::cerr << state.id << " generation=" << state.dataRevision.generation
            << " binding=" << state.bindingRevision << '\n';
    }
    return false;
}

bool GetSceneGraphRetryValid()
{
    auto data = std::make_shared<SceneProbeDataManager>();
    const auto emptyGraph = data->GetDataGraph();
    auto core = GetLoadCore(data);
    if (!SetPrimaryBaseline(core)) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews()) || !views.SetInteractorsReady())
        return false;
    // 数据在 View 建立前已提交；observer 建立后再发送一次现有就绪通知。
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::DataReady);
    std::uint64_t epoch = 0;
    const auto input = data->GetPrimaryImage();
    const auto port = views.GetFeaturePort("load-primary");
    if (!input || !port || !SendSceneReady(views, input->data->self, epoch)
        || !port->SetRenderNeeded()) return false;
    const auto firstEpoch = epoch + 1;
    const auto nextEpoch = firstEpoch + 1;

    data->isProbeEnabled = true;
    const auto firstStatus = views.BuildFrameStage(firstEpoch);
    data->isProbeEnabled = false;
    const auto firstGraph = data->lastGraph;
    if (firstStatus != HostFrameStageStatus::Ready
        || firstGraph.expired() || data->graphReadCount != 1) {
        std::cerr << "Scene first stage=" << static_cast<int>(firstStatus)
            << " expired=" << firstGraph.expired()
            << " reads=" << data->graphReadCount << '\n';
        return false;
    }
    views.SetFrameCommit(firstEpoch);
    if (!views.SendFrameRender(firstEpoch)) return false;
    views.SendFrameCompletions();
    const auto initial = views.GetSceneViewStates();
    if (!port || !port->SetRenderNeeded()) return false;

    // 已应用 A，但本批图不含 A：失败不能发布 scene，也不能吞掉 dirty。
    data->graphOverride = emptyGraph;
    data->isProbeEnabled = true;
    const auto missingStatus = views.BuildFrameStage(nextEpoch);
    data->isProbeEnabled = false;
    views.ClearFrameStage();
    if (missingStatus != HostFrameStageStatus::Failed
        || !data->lastGraph.expired() || firstGraph.expired()
        || GetCommittedEpoch(views) != firstEpoch) return false;

    data->graphOverride.reset();
    data->isGraphFailing = true;
    data->isProbeEnabled = true;
    const auto throwingStatus = views.BuildFrameStage(nextEpoch);
    data->isProbeEnabled = false;
    data->isGraphFailing = false;
    views.ClearFrameStage();
    const auto afterFailure = views.GetSceneViewStates();
    if (throwingStatus != HostFrameStageStatus::Failed
        || initial.size() != 2 || afterFailure.size() != 2
        || !initial[0].presentation || !afterFailure[0].presentation
        || GetCommittedEpoch(views) != firstEpoch || firstGraph.expired()
        || initial[0].presentation->dataRevision
            != afterFailure[0].presentation->dataRevision) return false;

    data->isProbeEnabled = true;
    const auto retryStatus = views.BuildFrameStage(nextEpoch);
    data->isProbeEnabled = false;
    const auto candidateGraph = data->lastGraph;
    if (retryStatus != HostFrameStageStatus::Ready
        || candidateGraph.expired()) return false;
    views.ClearFrameStage();
    if (!candidateGraph.expired() || firstGraph.expired()) return false;

    data->isProbeEnabled = true;
    const auto finalStatus = views.BuildFrameStage(nextEpoch);
    data->isProbeEnabled = false;
    const auto finalGraph = data->lastGraph;
    if (finalStatus != HostFrameStageStatus::Ready) return false;
    views.SetFrameCommit(nextEpoch);
    if (!firstGraph.expired() || finalGraph.expired()
        || !views.SendFrameRender(nextEpoch)) return false;
    views.SendFrameCompletions();
    if (!views.SetFeatureViews("scene-probe", { "load-primary" })
        || views.StopLease() || finalGraph.expired()
        || !views.SetFeatureViews("scene-probe", {})) return false;
    return views.StopLease() && finalGraph.expired()
        && views.GetSceneViewStates().empty();
}

bool GetSceneHistoryValid()
{
    auto data = std::make_shared<SceneProbeDataManager>();
    auto core = GetLoadCore(data);
    if (!SetPrimaryBaseline(core)) return false;
    const auto original = data->GetPrimaryImage();
    HostViewRuntimeRegistry views;
    if (!original || !views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) return false;
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::DataReady);
    std::uint64_t epoch = 0;
    if (!SendSceneReady(views, original->data->self, epoch)) return false;

    // 正式图发布 B，而已应用场景仍使用历史 A；历史存在即可，不能要求 A 是 head。
    if (!SetPrimaryBaseline(*data)) return false;
    const auto latest = data->GetPrimaryImage();
    if (!latest || latest->data->self == original->data->self) return false;
    const auto before = views.GetSceneViewStates();
    // 后台产品/默认值在 commit 后仍可能合法地再置脏；有界等待到空闲帧再断言。
    // 断言本身不放宽：最终仍必须 Unchanged、零图读取且不推进已提交 epoch。
    const auto settleDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(15);
    bool isIdle = false;
    HostFrameStageStatus idleStatus = HostFrameStageStatus::Failed;
    for (;;) {
        data->graphReadCount = 0;
        data->isProbeEnabled = true;
        idleStatus = views.BuildFrameStage(epoch + 1);
        data->isProbeEnabled = false;
        if (idleStatus == HostFrameStageStatus::Unchanged
            && data->graphReadCount == 0
            && GetCommittedEpoch(views) == epoch) {
            isIdle = true;
            break;
        }
        if (idleStatus == HostFrameStageStatus::Failed
            || std::chrono::steady_clock::now() >= settleDeadline) break;
        if (idleStatus == HostFrameStageStatus::Ready) {
            views.SetFrameCommit(++epoch);
            if (!views.SendFrameRender(epoch)) break;
            views.SendFrameCompletions();
        }
        else {
            views.ClearFrameStage();
        }
        if (!views.CollectFrameUpdates()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!isIdle) {
        std::cerr << "Scene history idle wait failed; status=" << int(idleStatus)
            << " graphReads=" << data->graphReadCount
            << " epoch=" << GetCommittedEpoch(views) << " expected=" << epoch << '\n';
        for (const auto& state : views.GetViewStates())
            std::cerr << state.id << " generation=" << state.dataRevision.generation
                << " binding=" << state.bindingRevision << '\n';
        return false;
    }

    const auto port = views.GetFeaturePort("load-primary");
    if (!port || !port->SetRenderNeeded()) return false;
    // 产品 lane 可能仍在 Preparing：Deferred 是契约中间态，按事件推进到可提交。
    const auto readyDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(15);
    bool isReady = false;
    HostFrameStageStatus status = HostFrameStageStatus::Failed;
    for (;;) {
        data->graphReadCount = 0;
        data->isProbeEnabled = true;
        status = views.BuildFrameStage(epoch + 1);
        data->isProbeEnabled = false;
        if (status == HostFrameStageStatus::Ready
            && data->graphReadCount == 1
            && GetCommittedEpoch(views) == epoch) {
            isReady = true;
            break;
        }
        if (status != HostFrameStageStatus::Deferred
            || std::chrono::steady_clock::now() >= readyDeadline) break;
        views.ClearFrameStage();
        if (!views.CollectFrameUpdates()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!isReady) {
        std::cerr << "Scene history ready wait failed; status=" << int(status)
            << " graphReads=" << data->graphReadCount
            << " epoch=" << GetCommittedEpoch(views) << " expected=" << epoch << '\n';
        for (const auto& state : views.GetViewStates())
            std::cerr << state.id << " generation=" << state.dataRevision.generation
                << " binding=" << state.bindingRevision << '\n';
        return false;
    }
    views.SetFrameCommit(++epoch);
    const auto committedGraph = data->lastGraph;
    const auto after = views.GetSceneViewStates();
    if (committedGraph.expired() || after.size() != 2 || before.size() != 2
        || !after[0].presentation || !after[1].presentation
        || after[0].presentation->dataRevision != original->data->self
        || after[1].presentation->dataRevision != original->data->self
        || after[0].presentation->bindingRevision
            != original->binding->revision) return false;

    // 逻辑提交后的 graph 变化不能替换正在等待绘制的场景依据。
    if (!SetPrimaryBaseline(*data) || committedGraph.expired()
        || !views.SendFrameRender(epoch)) return false;
    views.SendFrameCompletions();
    return views.StopLease() && committedGraph.expired();
}

bool GetStateAttachmentValid()
{
    class StateFeature final : public HostFeature, public FeatureInternal::OperationStateProvider {
    public:
        std::string_view GetFeatureId() const noexcept override { return "state-probe"; }
        bool AttachHost(const HostFeatureContext& context) override {
            host = context.host;
            attachmentId = host ? host->GetAttachmentId() : 0;
            return FeatureInternal::RegisterOperationStateProvider(this, attachmentId, this);
        }
        bool DetachHost() override {
            if (!host || !host->SetActiveViews({})) return false;
            FeatureInternal::UnregisterOperationStateProvider(this, attachmentId);
            attachmentId = 0;
            return true;
        }
        bool OnHostTick() override { ++tickCount; return true; }
        std::vector<HostInternal::FeatureOperationState> GetOperationStates() const override { return { operation }; }
        std::shared_ptr<FeatureHostControl> host;
        std::uint64_t attachmentId = 0;
        HostInternal::FeatureOperationState operation{ { {}, 0, 1 }, 1, HostInternal::FeatureRunStatus::Preparing, {}, {}, 0.0 };
        int tickCount = 0;
    };
    HostSessionConfig config;
    config.renderViews = GetLoadViews();
    VtkAppHostSession session(config);
    if (HostInternal::GetSessionSnapshot(session) || !session.BuildSession()) return false;
    auto first = std::make_shared<StateFeature>();
    if (!session.AttachFeature(first)) return false;
    const auto initial = HostInternal::GetSessionSnapshot(session);
    const auto repeated = HostInternal::GetSessionSnapshot(session);
    if (!initial || !repeated || initial->operations.size() != 1
        || first->tickCount != 0 || initial->graphCommitId != repeated->graphCommitId
        || initial->operations.front().stateRevision != repeated->operations.front().stateRevision) return false;
    const auto retiredPort = first->host;
    const auto attachment = retiredPort->GetAttachmentId();
    if (attachment == 0 || !session.DetachFeature(*first)) return false;
    auto second = std::make_shared<StateFeature>();
    if (!session.AttachFeature(second) || second->host->GetAttachmentId() == attachment
        || retiredPort->GetAttachmentId() != 0 || retiredPort->SetActiveViews({ "load-primary" })
        || retiredPort->SetViewStatus({ "load-primary" }, "retired")
        || retiredPort->SendOwnerComplete([] {})) return false;
    second->operation.operation.requestId = 0;
    if (HostInternal::GetSessionSnapshot(session)) return false;
    second->operation.operation.requestId = 1;
    second->operation.outputs.push_back({ { 123, 124 }, 1 });
    if (HostInternal::GetSessionSnapshot(session)) return false;
    second->operation.outputs.clear();
    const auto current = HostInternal::GetSessionSnapshot(session);
    return current && current->operations.size() == 1
        && current->operations.front().operation.attachmentId == second->host->GetAttachmentId()
        && session.DetachFeature(*second) && session.Stop() && !HostInternal::GetSessionSnapshot(session);
}

bool GetExplicitSceneInputsValid()
{
    auto core = GetLoadCore();
    if (!SetPrimaryBaseline(core)) return false;
    auto data = core.sharedDataMgr;
    const auto source = data->GetPrimaryImage();
    const auto* image = source && source->data
        ? dynamic_cast<const ImageGrid3DPayload*>(source->data->payload.get()) : nullptr;
    if (!image) return false;
    auto configs = GetLoadViews();
    for (auto& config : configs) config.syncPolicy = HostViewSyncPolicy::ExplicitInputs;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, configs) || !views.SetInteractorsReady()
        || !views.SetFrameGeneration(33)) return false;
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::DataReady);
    std::uint64_t epoch = 0;
    if (!SendSceneReady(views, source->data->self, epoch)
        || !views.SetFeatureViews("correlation", { "load-primary", "load-aux" })) return false;
    const auto publish = [&](std::shared_ptr<const IDataPayload> payload,
        std::vector<DataInputRef> inputs) {
        const DataRevisionRef ref{ data->CreateDataEntityId(), 1 };
        DataTransaction transaction;
        transaction.outputs.push_back({ ref.entityId, 0, payload->GetDataType(),
            std::move(inputs), std::move(payload), {} });
        return data->SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded
            ? ref : DataRevisionRef{};
    };
    auto cropGeometry = image->GetGeometry();
    cropGeometry.dimensions[0] = 1;
    cropGeometry.extent[1] = cropGeometry.extent[0];
    auto bytes = std::make_shared<const std::vector<std::uint8_t>>(4 * sizeof(float), 0);
    const auto crop = publish(std::make_shared<const ImageGrid3DPayload>(cropGeometry,
        ImageValueType::Float32, 1, bytes), { { "source-volume", source->data->self } });
    const auto labels = publish(std::make_shared<const LabelMap3DPayload>(cropGeometry,
        LabelMapValues{ std::make_shared<const std::vector<std::int32_t>>(4, 1) }),
        { { "source-volume", crop } });
    if (!GetDataRevisionRefValid(crop) || !GetDataRevisionRefValid(labels)) return false;
    const auto deltaFor = [&](const DataRevisionRef ref) {
        FeatureSceneDelta delta;
        delta.requestId = 1;
        delta.viewIds = { "load-primary", "load-aux" };
        delta.inputStamp = { source->data->self };
        delta.hasDisplayUpdate = true;
        delta.inputs = { { "source-volume", source->data->self }, { "crop", crop }, { "labels", ref } };
        const FeatureOperationId operation{ "correlation", 7, 1 };
        delta.displays = {
            { "load-primary", "correlation", "original", source->data->self, operation },
            { "load-aux", "correlation", "crop", crop, operation },
            { "load-aux", "correlation", "labels", ref, operation } };
        return delta;
    };
    const auto stage = [&](FeatureSceneDelta delta) {
        HostFrameIntent intent;
        intent.featureId = "correlation";
        intent.delta = std::move(delta);
        intent.sessionGeneration = 33;
        intent.baseSceneEpoch = epoch;
        intent.attachmentId = 7;
        if (!views.SetFrameIntents({ intent })) return HostFrameStageStatus::Unchanged;
        return views.BuildFrameStage(epoch + 1);
    };
    auto delta = deltaFor(labels);
    DataExpectation expected;
    expected.kind = DataExpectationKind::Binding;
    expected.binding = std::string(primaryVolumeBinding);
    expected.expectedBindingRevision = source->binding->revision;
    expected.isTargetChecked = true;
    expected.expectedTarget = source->data->self;
    delta.expectations = { expected };
    if (stage(delta) != HostFrameStageStatus::Ready) return false;
    views.SetFrameCommit(++epoch);
    if (!views.SendFrameRender(epoch)) return false;
    views.SendFrameCompletions();
    const auto committed = views.GetSceneViewStates();
    if (committed.size() != 2 || committed[0].displays.size() != 1
        || committed[1].displays.size() != 2
        || committed[0].graphCommitId != committed[1].graphCommitId) return false;

    // 同源 binding ABA 拒绝新激活；已提交描述仍可作为固定历史使用。
    DataTransaction rebind;
    rebind.bindings.push_back({ std::string(primaryVolumeBinding), source->binding->revision,
        true, source->data->self, source->data->self });
    if (data->SetDataCommit(std::move(rebind)).status != DataCommitStatus::Succeeded) return false;
    delta.hasDisplayUpdate = false;
    delta.displays.clear();
    if (stage(delta) != HostFrameStageStatus::Failed || GetCommittedEpoch(views) != epoch) return false;
    views.ClearFrameStage();
    if (views.BuildFrameStage(epoch + 1) != HostFrameStageStatus::Ready) return false;
    views.SetFrameCommit(++epoch);
    if (!views.SendFrameRender(epoch)) return false;
    views.SendFrameCompletions();

    // 外观 dirty 不修改数据图，也不重新激活历史 expectation。
    const auto graphBefore = data->GetDataGraph().commitId;
    const auto port = views.GetFeaturePort("load-aux");
    if (!port || !port->SetRenderNeeded()
        || views.BuildFrameStage(epoch + 1) != HostFrameStageStatus::Ready) return false;
    views.SetFrameCommit(++epoch);
    if (!views.SendFrameRender(epoch) || data->GetDataGraph().commitId != graphBefore) return false;
    views.SendFrameCompletions();

    const auto otherSource = publish(source->data->payload, {});
    const auto otherLabels = publish(std::make_shared<const LabelMap3DPayload>(image->GetGeometry(),
        LabelMapValues{ std::make_shared<const std::vector<std::int32_t>>(8, 1) }),
        { { "source-volume", otherSource } });
    if (stage(deltaFor(otherLabels)) != HostFrameStageStatus::Failed
        || views.GetSceneViewStates()[1].displays != committed[1].displays) return false;
    views.ClearFrameStage();
    cropGeometry.origin[0] += 0.5;
    const auto misaligned = publish(std::make_shared<const ImageGrid3DPayload>(cropGeometry,
        ImageValueType::Float32, 1, bytes), { { "source-volume", source->data->self } });
    auto invalid = deltaFor(labels);
    invalid.displays[1].data = misaligned;
    if (stage(invalid) != HostFrameStageStatus::Failed) return false;
    views.ClearFrameStage();
    if (stage(deltaFor(labels)) != HostFrameStageStatus::Ready) return false;
    views.SetFrameCommit(++epoch);
    if (!views.SendFrameRender(epoch)) return false;
    views.SendFrameCompletions();
    return views.SetFeatureViews("correlation", {}) && views.StopLease();
}

bool GetSceneBindingValid()
{
    auto core = GetLoadCore();
    core.isHostDriven = true;
    if (!SetPrimaryBaseline(core)) return false;
    const auto original = core.sharedDataMgr->GetPrimaryImage();
    HostViewRuntimeRegistry views;
    if (!original || !views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) return false;
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::DataReady);
    std::uint64_t epoch = 0;
    if (!SendSceneReady(views, original->data->self, epoch)) return false;

    // 同一数据重新绑定产生新 binding 代次，只让一个 View 先应用，制造真实混批。
    DataTransaction transaction;
    transaction.bindings.push_back({ std::string(primaryVolumeBinding),
        original->binding->revision, true, original->data->self,
        original->data->self });
    const auto rebound = core.sharedDataMgr->SetDataCommit(std::move(transaction));
    if (rebound.status != DataCommitStatus::Succeeded
        || rebound.bindings.size() != 1) return false;
    DataReadyState ready;
    ready.dataRevision = original->data->self;
    ready.bindingRevision = rebound.bindings.front().revision;
    original->image->GetScalarRange(ready.scalarRange.data());
    original->image->GetSpacing(ready.spacing.data());
    original->image->GetCenter(ready.cursorWorld.data());
    core.sharedState->SetDataReady(ready);

    const auto directory = views.GetViewDirectory().lock();
    const auto route = directory ? directory->GetViewRoute({
        "load-primary", false, HostRenderViewRole::Primary3D })
        : std::optional<HostViewRoute>{};
    const auto update = route ? route->update.lock() : nullptr;
    const auto view = route ? route->view.lock() : nullptr;
    if (!update || !view) return false;
    for (int poll = 0; poll < 1000
        && view->GetViewState().bindingRevision != ready.bindingRevision; ++poll) {
        if (!update->SendUpdates()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto mixed = views.GetViewStates();
    const auto pendingRoute = directory->GetViewRoute({
        "load-aux", false, HostRenderViewRole::Auxiliary });
    const auto pendingView = pendingRoute ? pendingRoute->view.lock() : nullptr;
    if (!pendingView) return false;
    const auto pending = pendingView->GetViewState();
    if (mixed.size() != 2
        || mixed[0].dataRevision != mixed[1].dataRevision
        || mixed[0].bindingRevision != ready.bindingRevision
        || mixed[1].bindingRevision != original->binding->revision
        || !pending.isPresentationPending || pending.hasPresentationFailed)
        return false;
    const auto rejected = views.BuildFrameStage(epoch + 1);
    views.ClearFrameStage();
    if (rejected != HostFrameStageStatus::Deferred
        || GetCommittedEpoch(views) != epoch) return false;
    const auto deferred = views.SendFrameRender({{"load-primary", "load-aux"}, .001}, [] { return true; });
    if (deferred.status != HostInternal::RenderStatus::Deferred || deferred.views.size() != 2
        || !std::all_of(deferred.views.begin(), deferred.views.end(), [epoch](const auto& view) {
            return view.status == HostInternal::RenderStatus::Deferred && view.sceneEpoch == epoch;
        })) return false;
    for (const auto& scene : views.GetFrameScenes()) {
        if (scene.sceneEpoch != epoch || !scene.scene.presentation
            || scene.scene.presentation->bindingRevision != original->binding->revision) return false;
    }

    if (!SendSceneReady(views, original->data->self, epoch, ready.bindingRevision)
        || views.GetFrameRenderPending()) return false;
    const auto scenes = views.GetFrameScenes();
    return scenes.size() == 2 && scenes[0].scene.presentation && scenes[1].scene.presentation
        && scenes[0].scene.presentation->bindingRevision == ready.bindingRevision
        && scenes[1].scene.presentation->bindingRevision == ready.bindingRevision
        && scenes[0].sceneEpoch == scenes[1].sceneEpoch
        && views.StopLease();
}

bool SendReload(
    HostCommandRouter& router,
    HostViewRuntimeRegistry& views,
    HostReloadRequest reload)
{
    bool isComplete = false;
    bool isSucceeded = false;
    if (!router.Dispatch(
            std::move(reload),
            [&isComplete, &isSucceeded](const bool value) {
                isSucceeded = value;
                isComplete = true;
            })) {
        return false;
    }
    constexpr int pollCount = 1000;
    auto committedEpoch = GetCommittedEpoch(views);
    for (int poll = 0; !isComplete && poll < pollCount; ++poll) {
        if (!SendFrame(views, committedEpoch)) return false;
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    return isComplete && isSucceeded;
}

bool GetTransferEqual(
    const HostVolumeTransferFunction& left,
    const HostVolumeTransferFunction& right)
{
    if (left.colorNodes.size() != right.colorNodes.size()
        || left.opacityNodes.size() != right.opacityNodes.size()) {
        return false;
    }
    for (std::size_t index = 0;
        index < left.colorNodes.size(); ++index) {
        const auto& leftNode = left.colorNodes[index];
        const auto& rightNode = right.colorNodes[index];
        if (leftNode.scalar != rightNode.scalar
            || leftNode.r != rightNode.r
            || leftNode.g != rightNode.g
            || leftNode.b != rightNode.b) {
            return false;
        }
    }
    for (std::size_t index = 0;
        index < left.opacityNodes.size(); ++index) {
        const auto& leftNode = left.opacityNodes[index];
        const auto& rightNode = right.opacityNodes[index];
        if (leftNode.scalar != rightNode.scalar
            || leftNode.opacity != rightNode.opacity) {
            return false;
        }
    }
    return true;
}

bool GetTransferIncreasing(
    const HostVolumeTransferFunction& function)
{
    if (function.colorNodes.size() < 2
        || function.opacityNodes.size() < 2) {
        return false;
    }
    for (std::size_t index = 1;
        index < function.colorNodes.size(); ++index) {
        if (function.colorNodes[index].scalar
            <= function.colorNodes[index - 1].scalar) {
            return false;
        }
    }
    for (std::size_t index = 1;
        index < function.opacityNodes.size(); ++index) {
        if (function.opacityNodes[index].scalar
            <= function.opacityNodes[index - 1].scalar) {
            return false;
        }
    }
    return true;
}

bool GetStageFinalizeValid()
{
    class StageStub final : public AppDataStagePort {
    public:
        explicit StageStub(std::shared_ptr<AbstractDataManager> data)
            : m_data(std::move(data))
        {
        }

        DataStageStatus StartDataStage(
            const VtkImageGridSnapshot& snapshot,
            const std::uint64_t transactionRevision) override
        {
            if (m_isBuilt || !snapshot || transactionRevision == 0) {
                return DataStageStatus::Failed;
            }
            m_snapshot = snapshot;
            m_revision = transactionRevision;
            m_isBuilt = true;
            m_status = DataStageStatus::Preparing;
            return m_status;
        }

        DataStageStatus SetDataStageReady(
            const VtkImageGridSnapshot& snapshot,
            const std::uint64_t transactionRevision) override
        {
            if (!m_isBuilt || snapshot != m_snapshot
                || transactionRevision != m_revision) {
                return DataStageStatus::Failed;
            }
            m_status = DataStageStatus::Ready;
            return m_status;
        }

        DataStageStatus GetDataStageStatus(
            const std::uint64_t transactionRevision) const override
        {
            return transactionRevision == m_revision
                ? m_status : DataStageStatus::Idle;
        }

        bool SetViewStage(
            const VtkImageGridSnapshot& snapshot,
            const std::uint64_t transactionRevision) override
        {
            if (!m_isBuilt || m_isCommitted
                || m_status != DataStageStatus::Ready
                || snapshot != m_snapshot
                || transactionRevision != m_revision) {
                return false;
            }
            m_isCommitted = true;
            return true;
        }

        bool ResetViewStage(
            const std::uint64_t transactionRevision) override
        {
            if (transactionRevision != m_revision) return false;
            ++m_resetCount;
            m_isCommitted = false;
            return true;
        }

        bool ClearDataStage(
            const std::uint64_t transactionRevision) override
        {
            if (transactionRevision != m_revision) return false;
            ++m_clearCount;
            return false;
        }

        void SetDataStageComplete(
            const std::uint64_t transactionRevision) noexcept override
        {
            if (transactionRevision != m_revision) std::terminate();
            ++m_completeCount;
            m_hasPublished = m_data
                && m_data->GetPrimaryImage()
                && m_data->GetPrimaryImage()->data->self
                    == m_snapshot->data->self;
            m_isCommitted = false;
            m_isBuilt = false;
            m_snapshot.reset();
            m_status = DataStageStatus::Idle;
        }

        bool GetIsComplete() const noexcept
        {
            return m_completeCount == 1
                && m_clearCount == 0
                && m_resetCount == 0
                && m_hasPublished
                && !m_isBuilt
                && !m_isCommitted;
        }

    private:
        std::shared_ptr<AbstractDataManager> m_data;
        VtkImageGridSnapshot m_snapshot;
        int m_completeCount = 0;
        int m_clearCount = 0;
        int m_resetCount = 0;
        std::uint64_t m_revision = 0;
        DataStageStatus m_status = DataStageStatus::Idle;
        bool m_hasPublished = false;
        bool m_isBuilt = false;
        bool m_isCommitted = false;
    };

    auto data = std::make_shared<RawVolumeDataManager>();
    if (!SetPrimaryBaseline(*data)) return false;
    const auto initial = data->GetPrimaryImage();
    const auto layout = VolumeLayout::Create(
        { 2, 2, 2 },
        { 1.0f, 1.0f, 1.0f },
        {},
        std::array<double, 9>{
            1.0, 0.0, 0.0,
            0.0, 1.0, 0.0,
            0.0, 0.0, 1.0 },
        GetLoadMetadata());
    auto buffer = layout
        ? VolumeBuffer::Create(
            std::vector<float>{
                0.0f, 1.0f, 2.0f, 3.0f,
                4.0f, 5.0f, 6.0f, 7.0f },
            *layout)
        : std::optional<VolumeBuffer>{};
    if (!initial || !buffer || !data->SetFromBuffer(*buffer)) {
        return false;
    }

    auto first = std::make_shared<StageStub>(data);
    auto second = std::make_shared<StageStub>(data);
    LoadCommitRequest request;
    request.loadKind = LoadEventKind::Reload;
    request.transactionRevision = 1;
    request.pending = data->GetLoadStage()->image;
    request.sourceRevision = request.pending && request.pending->data
        ? request.pending->data->self : DataRevisionRef{};
    request.stages = { first, second };
    LoadCommitCoordinator coordinator(data);
    const auto preparing = coordinator.SetLoadCommit(request);
    const auto committed = coordinator.SetLoadCommit(request);
    const auto current = data->GetPrimaryImage();
    return preparing.status == LoadCommitStatus::Preparing
        && committed.status == LoadCommitStatus::Succeeded
        && current
        && current->data->self != initial->data->self
        && current->binding->revision
            == initial->binding->revision + 1
        && first->GetIsComplete()
        && second->GetIsComplete();
}

bool GetPrimaryViewShared()
{
    RawVolumeDataManager data;
    VtkImageGridSnapshot committed;
    if (!SetPrimaryBaseline(data, &committed)) return false;
    const auto first = data.GetPrimaryImage();
    const auto second = data.GetPrimaryImage();
    const auto byRef = first ? data.GetImageGrid(first->graph, first->data->self) : nullptr;
    return committed && first && second && byRef
        && committed->image == first->image
        && first->data->self == second->data->self
        && first->image == second->image && first->image == byRef->image;
}

bool GetReentrantLoadValid()
{
    RawVolumeDataManager data;
    if (!SetPrimaryBaseline(data)) return false;
    const auto original = data.GetPrimaryImage();
    const auto layout = VolumeLayout::Create(
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {}, std::array<double, 9>{ 1,0,0,0,1,0,0,0,1 }, GetLoadMetadata());
    const auto buffer = layout ? VolumeBuffer::Create(GetReload().voxels, *layout)
        : std::optional<VolumeBuffer>{};
    if (!original || !buffer || !data.SetFromBuffer(*buffer)) return false;
    const auto stage = data.GetLoadStage();
    if (!stage) return false;
    bool didReenter = false;
    const auto observer = data.AttachDataChange([&](const DataChangeSet& change) {
        if (didReenter) return;
        const auto primary = data.GetDataBinding(data.GetDataGraph(), primaryVolumeBinding);
        if (!primary || primary->target != stage->outputRef) return;
        DataTransaction transaction;
        transaction.bindings.push_back({ std::string(primaryVolumeBinding),
            primary->revision, true, primary->target, original->data->self });
        didReenter = data.SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded;
    });
    VtkImageGridSnapshot published;
    const bool isCommitted = data.SetLoadCommit(stage, published);
    (void)data.DetachDataChange(observer);
    const auto current = data.GetPrimaryImage();
    const auto atCommit = published && published->graph.view
        ? published->graph.view->GetDataBinding(primaryVolumeBinding)
        : std::optional<DataBinding>{};
    return didReenter && isCommitted && published && published->data
        && published->data->self == stage->outputRef
        && atCommit && atCommit->target == stage->outputRef
        && current && current->data->self == original->data->self
        && current->binding->revision == atCommit->revision + 1
        && !data.GetLoadStage();
}

bool GetDataSelectionValid()
{
    auto core = GetLoadCore();
    if (!SetPrimaryBaseline(core)) return false;
    const auto first = core.sharedDataMgr->GetPrimaryImage();
    if (!SetPrimaryBaseline(core)) return false;
    const auto second = core.sharedDataMgr->GetPrimaryImage();
    if (!first || !second) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews()) || !views.SetInteractorsReady()) return false;
    HostCommandRouter router(views.GetViewDirectory());
    const auto select = [&](const DataRevisionRef& ref, DataBindingRevision expected) {
        HostDataSelectRequest request;
        request.dataRevision = ref;
        request.expectedBindingRevision = expected;
        return router.Dispatch(std::move(request));
    };
    const auto current = [&] { return core.sharedDataMgr->GetPrimaryImage(); };
    auto epoch = GetCommittedEpoch(views);
    int observed = 0;
    const auto observer = core.sharedDataMgr->AttachDataChange(
        [&](const DataChangeSet&) { ++observed; });
    const auto initialCommit = core.sharedDataMgr->GetDataGraph().commitId;
    bool valid = select(second->data->self, second->binding->revision)
        && observed == 0 && core.sharedDataMgr->GetDataGraph().commitId == initialCommit
        && !select({}, second->binding->revision)
        && !select({ first->data->self.entityId, 999999 }, second->binding->revision)
        && select(first->data->self, second->binding->revision);
    const auto selectedFirst = current();
    valid = valid && selectedFirst && selectedFirst->data == first->data
        && selectedFirst->binding->revision == second->binding->revision + 1
        && core.sharedState->GetDataRevision() == first->data->self
        && !select(second->data->self, second->binding->revision);
    if (!selectedFirst) return false;
    valid = valid && select(second->data->self, selectedFirst->binding->revision);
    const auto selectedSecond = current();
    if (!selectedSecond) return false;
    valid = valid && !select(first->data->self, second->binding->revision)
        && observed == 2 && first->data->self == first->binding->target;
    core.sharedDataMgr->DetachDataChange(observer);

    // 非图像修订拒绝，且不污染当前图像、裁切或任何结果槽。
    const auto meshEntity = core.sharedDataMgr->CreateDataEntityId();
    DataTransaction mesh;
    mesh.outputs.push_back(DataRevisionDraft{
        meshEntity, 0, DataTypes::surfaceMesh, {},
        std::make_shared<const SurfaceMeshPayload>(
            std::vector<double>{ 0,0,0, 1,0,0, 0,1,0 },
            std::vector<std::uint64_t>{ 0,1,2 }), {} });
    const auto meshCommit = core.sharedDataMgr->SetDataCommit(std::move(mesh));
    valid = valid && meshCommit.status == DataCommitStatus::Succeeded
        && !select({ meshEntity, 1 }, selectedSecond->binding->revision)
        && current()->data->self == second->data->self;

    // 入队/发布窗口均由同一 load admission 保护，选择不得伪报 load 成功。
    for (const auto kind : { LoadEventKind::File, LoadEventKind::Reload }) {
        valid = core.sharedState->StartLoad(kind) && valid;
        valid = !select(first->data->self, current()->binding->revision) && valid;
        valid = core.sharedState->GetIsLoadActive()
            && (kind == LoadEventKind::File ? core.sharedState->GetFileLoadState()
                : core.sharedState->GetReloadLoadState()) == LoadState::Loading && valid;
        if (kind == LoadEventKind::File) core.sharedState->SetFileLoadFailed();
        else core.sharedState->SetReloadLoadFailed();
        valid = core.sharedState->ResetLoad(kind) && valid;
    }

    // 发布 observer 重入第二次选择，外层不得覆盖其更新的 DataReady 身份。
    bool hasReentered = false;
    bool innerSucceeded = false;
    const auto nestedObserver = core.sharedDataMgr->AttachDataChange(
        [&](const DataChangeSet&) {
            if (hasReentered) return;
            hasReentered = true;
            innerSucceeded = select(second->data->self, current()->binding->revision);
        });
    const bool outerSucceeded = select(first->data->self, current()->binding->revision);
    core.sharedDataMgr->DetachDataChange(nestedObserver);
    const auto latest = current();
    valid = valid && outerSucceeded && innerSucceeded && latest
        && latest->data->self == second->data->self
        && core.sharedState->GetDataRevision() == latest->data->self
        && core.sharedState->GetDataBindingRevision() == latest->binding->revision;

    // callback 在完成后可以继续选择；重复完成或持锁调用会被次数/最终状态暴露。
    int callbackCount = 0;
    HostDataSelectRequest request;
    request.dataRevision = first->data->self;
    request.expectedBindingRevision = current()->binding->revision;
    valid = router.Dispatch(std::move(request), [&](bool succeeded) {
        ++callbackCount;
        valid = select(second->data->self, current()->binding->revision) && succeeded && valid;
    }) && valid;
    valid = callbackCount == 1 && valid;
    const auto expected = current();
    bool rendered = false;
    for (int poll = 0; poll < 500 && !rendered; ++poll) {
        views.ApplyFrameUpdates();
        SendFrame(views, epoch);
        const auto states = views.GetViewStates();
        rendered = states.size() == 2 && std::all_of(states.begin(), states.end(),
            [&](const HostRenderViewState& state) {
                return state.dataRevision == expected->data->self
                    && state.bindingRevision == expected->binding->revision;
            });
        if (!rendered) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    valid = rendered && valid;
    bool wrongThreadAccepted = true;
    std::thread wrongThread([&] {
        wrongThreadAccepted = select(first->data->self, expected->binding->revision);
    });
    wrongThread.join();
    valid = !wrongThreadAccepted && valid;
    bool stoppedDuringPublish = false;
    const auto stopObserver = core.sharedDataMgr->AttachDataChange(
        [&](const DataChangeSet&) { stoppedDuringPublish = views.StopLease(); });
    const bool selectedDuringStop = select(first->data->self, expected->binding->revision);
    core.sharedDataMgr->DetachDataChange(stopObserver);
    return selectedDuringStop && stoppedDuringPublish
        && current()->data->self == first->data->self
        && !select(second->data->self, current()->binding->revision) && valid;
}

bool GetMultiViewLoadValid(const bool isAuxStopped)
{
    auto core = GetLoadCore();
    if (!SetPrimaryBaseline(core)) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) {
        return false;
    }
    auto committedEpoch = GetCommittedEpoch(views);

    const HostViewTarget auxiliary{
        "load-aux", false,
        HostRenderViewRole::Auxiliary };
    const auto initial = core.sharedDataMgr->GetPrimaryImage();
    if (!initial) return false;

    const auto directory = views.GetViewDirectory();
    if (isAuxStopped) {
        const auto current = directory.lock();
        const auto route = current
            ? current->GetViewRoute(auxiliary)
            : std::optional<HostViewRoute>{};
        if (!route || !route->stopView || !route->stopView()) {
            return false;
        }
    }

    HostCommandRouter router(directory);
    bool isComplete = false;
    bool isSucceeded = false;
    if (!router.Dispatch(
            GetReload(),
            [&isComplete, &isSucceeded](const bool value) {
                isSucceeded = value;
                isComplete = true;
            })) {
        return false;
    }
    constexpr int pollCount = 1000;
    for (int poll = 0; !isComplete && poll < pollCount; ++poll) {
        if (!SendFrame(views, committedEpoch)) return false;
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }

    const auto current = core.sharedDataMgr->GetPrimaryImage();
    if (isAuxStopped) {
        return isComplete
            && !isSucceeded
            && current && current->data->self == initial->data->self
            && core.sharedDataMgr->GetLoadStage()
            && core.sharedDataMgr->GetData(core.sharedDataMgr->GetDataGraph(), core.sharedDataMgr->GetLoadState().acceptedRevision);
    }

    if (!SendFrame(views, committedEpoch)) return false;
    const auto states = views.GetViewStates();
    double imageCenter[3] = {};
    current->image->GetCenter(imageCenter);
    const std::array<double, 3> expectedCursor = {
        imageCenter[0], imageCenter[1], imageCenter[2] };
    return isComplete
        && isSucceeded
        && current
        && current->data->self != initial->data->self
        && current->binding->revision
            == initial->binding->revision + 1
        && states.size() == 2
        && states[0].scalarRange
            == std::array<double, 2>{ 0.0, 7.0 }
        && states[1].scalarRange
            == std::array<double, 2>{ 0.0, 7.0 }
        && states[0].windowLevel.windowWidth == 7.0
        && states[0].windowLevel.windowCenter == 3.5
        && states[1].windowLevel.windowWidth == 7.0
        && states[1].windowLevel.windowCenter == 3.5
        && core.sharedState->GetDataRevision() == current->data->self
        && core.sharedState->GetDataBindingRevision()
            == current->binding->revision
        && core.sharedState->GetCursorWorld() == expectedCursor
        && core.sharedState->GetCursorRawWorld() == expectedCursor
        && core.sharedState->GetCursorAxis() == -1;
}

bool GetReloadReplacementValid()
{
    auto dataManager = std::make_shared<PendingProbeDataManager>();
    auto core = GetLoadCore(dataManager);
    if (!SetPrimaryBaseline(core)) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) {
        return false;
    }
    const HostViewTarget primary{
        "load-primary", false,
        HostRenderViewRole::Primary3D };
    const HostViewTarget auxiliary{
        "load-aux", false,
        HostRenderViewRole::Auxiliary };
    const auto initial = core.sharedDataMgr->GetPrimaryImage();
    HostCommandRouter router(views.GetViewDirectory());
    int firstCallbackCount = 0;
    bool isFirstSucceeded = true;
    if (!initial || !router.Dispatch(
            GetReload(),
            [&firstCallbackCount, &isFirstSucceeded](const bool value) {
                ++firstCallbackCount;
                isFirstSucceeded = value;
            })) {
        return false;
    }

    const int pendingReads = dataManager->GetPendingReadCount();
    bool hasPreparingWindow = false;
    for (int poll = 0; poll < 1000 && !hasPreparingWindow; ++poll) {
        (void)views.SendViewUpdates(primary);
        hasPreparingWindow =
            dataManager->GetPendingReadCount() >= pendingReads + 2
            && firstCallbackCount == 0;
        if (!hasPreparingWindow) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    HostReloadRequest latest = GetReload();
    latest.voxels = {
        20.0f, 21.0f, 22.0f, 23.0f,
        24.0f, 25.0f, 26.0f, 27.0f
    };
    int latestCallbackCount = 0;
    bool isLatestSucceeded = false;
    const bool isLatestAccepted = hasPreparingWindow
        && router.Dispatch(
            std::move(latest),
            [&latestCallbackCount, &isLatestSucceeded](const bool value) {
                ++latestCallbackCount;
                isLatestSucceeded = value;
            });
    std::uint64_t committedEpoch = GetCommittedEpoch(views);
    for (int poll = 0;
        isLatestAccepted
            && (firstCallbackCount == 0 || latestCallbackCount == 0)
            && poll < 1000;
        ++poll) {
        if (!SendFrame(views, committedEpoch)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const auto current = core.sharedDataMgr->GetPrimaryImage();
    double scalarRange[2]{};
    if (current && current->image) {
        current->image->GetScalarRange(scalarRange);
    }
    return isLatestAccepted
        && firstCallbackCount == 1
        && !isFirstSucceeded
        && latestCallbackCount == 1
        && isLatestSucceeded
        && current
        && current->binding->revision == initial->binding->revision + 1
        && scalarRange[0] == 20.0
        && scalarRange[1] == 27.0
        && !core.sharedDataMgr->GetLoadStage();
}

bool GetPreparingStopValid()
{
    auto dataManager = std::make_shared<PendingProbeDataManager>();
    auto core = GetLoadCore(dataManager);
    if (!SetPrimaryBaseline(core)) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) {
        return false;
    }
    const HostViewTarget primary{
        "load-primary", false,
        HostRenderViewRole::Primary3D };
    const auto initial = core.sharedDataMgr->GetPrimaryImage();
    HostCommandRouter router(views.GetViewDirectory());
    int callbackCount = 0;
    bool isSucceeded = true;
    if (!initial || !router.Dispatch(
            GetReload(),
            [&callbackCount, &isSucceeded](const bool value) {
                ++callbackCount;
                isSucceeded = value;
            })) {
        return false;
    }

    const int pendingReads = dataManager->GetPendingReadCount();
    bool hasPreparingWindow = false;
    for (int poll = 0; poll < 1000 && !hasPreparingWindow; ++poll) {
        (void)views.SendViewUpdates(primary);
        hasPreparingWindow =
            dataManager->GetPendingReadCount() >= pendingReads + 2
            && callbackCount == 0;
        if (!hasPreparingWindow) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    const bool isStopped = hasPreparingWindow && views.StopLease();
    const auto current = core.sharedDataMgr->GetPrimaryImage();
    return isStopped
        && callbackCount == 1
        && !isSucceeded
        && current && current->data->self == initial->data->self
        && current->binding->revision == initial->binding->revision
        && !core.sharedDataMgr->GetLoadStage();
}

bool GetWindowLevelIntentValid()
{
    auto core = GetLoadCore();
    auto configs = GetLoadViews();
    configs[0].window.viewInit.windowLevel = { 80.0, 20.0 };
    configs[0].window.viewInit.hasWindowLevel = true;
    configs[1].window.viewInit.viewMode =
        HostRenderMode::SliceTopDown;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, configs)
        || !views.SetInteractorsReady()) {
        return false;
    }

    const HostViewTarget primary{
        "load-primary", false,
        HostRenderViewRole::Primary3D };
    const HostViewTarget auxiliary{
        "load-aux", false,
        HostRenderViewRole::Auxiliary };
    HostCommandRouter router(views.GetViewDirectory());
    if (!SendReload(router, views, GetReload())) return false;
    auto primaryState = views.GetViewState(primary);
    auto auxiliaryState = views.GetViewState(auxiliary);
    const bool hasInitialIntent = primaryState
        && auxiliaryState
        && primaryState->windowLevel.windowWidth == 80.0
        && primaryState->windowLevel.windowCenter == 20.0
        && auxiliaryState->windowLevel.windowWidth == 7.0
        && auxiliaryState->windowLevel.windowCenter == 3.5;

    HostViewSetRequest manual;
    manual.targetView = auxiliary;
    manual.windowLevel = HostWindowLevelParams{ 12.0, 6.0 };
    if (!hasInitialIntent
        || !router.Dispatch(std::move(manual))) {
        return false;
    }

    HostReloadRequest next = GetReload();
    next.voxels = {
        -4.0f, -3.0f, -2.0f, -1.0f,
        0.0f, 1.0f, 2.0f, 3.0f
    };
    if (!SendReload(router, views, std::move(next))) return false;
    primaryState = views.GetViewState(primary);
    auxiliaryState = views.GetViewState(auxiliary);
    const bool hasManualReload = primaryState
        && auxiliaryState
        && primaryState->windowLevel.windowWidth == 80.0
        && primaryState->windowLevel.windowCenter == 20.0
        && auxiliaryState->windowLevel.windowWidth == 12.0
        && auxiliaryState->windowLevel.windowCenter == 6.0;

    HostViewResetRequest reset;
    reset.targetView = auxiliary;
    if (!hasManualReload
        || !router.Dispatch(std::move(reset))) {
        return false;
    }
    auxiliaryState = views.GetViewState(auxiliary);
    const bool hasAutoReset = auxiliaryState
        && auxiliaryState->windowLevel.windowWidth == 7.0
        && auxiliaryState->windowLevel.windowCenter == -0.5;

    HostReloadRequest constant = GetReload();
    constant.voxels.assign(8, 12.0f);
    if (!hasAutoReset
        || !SendReload(router, views, std::move(constant))) {
        return false;
    }
    primaryState = views.GetViewState(primary);
    auxiliaryState = views.GetViewState(auxiliary);
    return primaryState
        && auxiliaryState
        && primaryState->windowLevel.windowWidth == 80.0
        && primaryState->windowLevel.windowCenter == 20.0
        && std::isfinite(
            auxiliaryState->windowLevel.windowWidth)
        && auxiliaryState->windowLevel.windowWidth > 0.0
        && auxiliaryState->windowLevel.windowCenter == 12.0;
}

bool GetTransferIntentValid()
{
    auto core = GetLoadCore();
    auto configs = GetLoadViews();
    HostViewRuntimeRegistry views;
    if (!views.Build(core, configs)
        || !views.SetInteractorsReady()) {
        return false;
    }

    const HostViewTarget primary{
        "load-primary", false,
        HostRenderViewRole::Primary3D };
    HostCommandRouter router(views.GetViewDirectory());
    if (!SendReload(router, views, GetReload())) return false;
    const auto initialState = views.GetViewState(primary);
    if (!initialState
        || !GetTransferIncreasing(
            initialState->volumeTransferFunction)
        || initialState->volumeTransferFunction.colorNodes.size() != 4
        || initialState->volumeTransferFunction.opacityNodes.size() != 4
        || initialState->volumeTransferFunction.colorNodes.front().scalar
            != 0.0
        || initialState->volumeTransferFunction.colorNodes.back().scalar
            != 7.0) {
        return false;
    }

    HostReloadRequest autoNext = GetReload();
    autoNext.voxels = {
        20.0f, 21.0f, 22.0f, 23.0f,
        24.0f, 25.0f, 26.0f, 27.0f
    };
    if (!SendReload(router, views, std::move(autoNext))) return false;
    const auto autoState = views.GetViewState(primary);
    if (!autoState
        || autoState->bindingRevision <= initialState->bindingRevision
        || autoState->volumeTransferFunction.colorNodes.size() != 4
        || autoState->volumeTransferFunction.opacityNodes.size() != 4
        || autoState->volumeTransferFunction.colorNodes.front().scalar
            != 20.0
        || autoState->volumeTransferFunction.colorNodes.back().scalar
            != 27.0
        || GetTransferEqual(
            autoState->volumeTransferFunction,
            initialState->volumeTransferFunction)) {
        return false;
    }

    HostVolumeTransferFunction disjointFunction;
    disjointFunction.colorNodes = {
        { 1000.0, 0.1, 0.2, 0.3 },
        { 2000.0, 0.8, 0.7, 0.6 }
    };
    disjointFunction.opacityNodes = {
        { 1000.0, 0.15 },
        { 2000.0, 0.85 }
    };
    HostViewSetRequest disjointRequest;
    disjointRequest.targetView = primary;
    disjointRequest.volumeTransferFunction = disjointFunction;
    if (router.Dispatch(std::move(disjointRequest))) return false;
    const auto afterDisjoint = views.GetViewState(primary);
    if (!afterDisjoint
        || !GetTransferEqual(
            afterDisjoint->volumeTransferFunction,
            autoState->volumeTransferFunction)) {
        return false;
    }

    HostVolumeTransferFunction explicitFunction;
    explicitFunction.colorNodes = {
        { -100.0, 0.1, 0.2, 0.3 },
        { 100.0, 0.8, 0.7, 0.6 }
    };
    explicitFunction.opacityNodes = {
        { -80.0, 0.15 },
        { 120.0, 0.85 }
    };
    HostViewSetRequest setRequest;
    setRequest.targetView = primary;
    setRequest.volumeTransferFunction = explicitFunction;
    if (!router.Dispatch(std::move(setRequest))) return false;
    const auto explicitState = views.GetViewState(primary);
    if (!explicitState
        || !GetTransferEqual(
            explicitState->volumeTransferFunction,
            explicitFunction)) {
        return false;
    }

    HostReloadRequest next = GetReload();
    next.voxels = {
        40.0f, 41.0f, 42.0f, 43.0f,
        44.0f, 45.0f, 46.0f, 47.0f
    };
    if (!SendReload(router, views, std::move(next))) return false;
    const auto reloadedState = views.GetViewState(primary);
    if (!reloadedState
        || reloadedState->bindingRevision
            <= explicitState->bindingRevision
        || !GetTransferEqual(
            reloadedState->volumeTransferFunction,
            explicitFunction)) {
        return false;
    }

    HostVolumeTransferFunction currentFunction;
    currentFunction.colorNodes = {
        { 40.0, 0.1, 0.2, 0.3 },
        { 47.0, 0.8, 0.7, 0.6 }
    };
    currentFunction.opacityNodes = {
        { 40.0, 0.15 },
        { 47.0, 0.85 }
    };
    HostViewSetRequest currentRequest;
    currentRequest.targetView = primary;
    currentRequest.volumeTransferFunction = currentFunction;
    if (!router.Dispatch(std::move(currentRequest))) return false;
    const auto beforeMismatch = views.GetViewState(primary);
    HostReloadRequest mismatch = GetReload();
    mismatch.voxels = {
        100.0f, 101.0f, 102.0f, 103.0f,
        104.0f, 105.0f, 106.0f, 107.0f
    };
    if (SendReload(router, views, std::move(mismatch))) return false;
    const auto afterMismatch = views.GetViewState(primary);
    if (!(beforeMismatch
        && afterMismatch
        && afterMismatch->bindingRevision
            == beforeMismatch->bindingRevision
        && GetTransferEqual(
            afterMismatch->volumeTransferFunction,
            currentFunction))) {
        return false;
    }

    // 同一 uri、同维度但内容摘要变化：按换源处理，显式节点重置为新数据默认。
    HostReloadRequest digestReload = GetReload();
    digestReload.voxels = {
        40.0f, 41.0f, 42.0f, 43.0f,
        44.0f, 45.0f, 46.0f, 47.0f
    };
    digestReload.metadata = GetLoadMetadata();
    digestReload.metadata.source.digest = std::string("digest-b");
    if (!SendReload(router, views, std::move(digestReload))) return false;
    const auto digestState = views.GetViewState(primary);
    if (!digestState
        || digestState->volumeTransferFunction.colorNodes.size() != 4
        || digestState->volumeTransferFunction.colorNodes.front().scalar
            != 40.0
        || digestState->volumeTransferFunction.colorNodes.back().scalar
            != 47.0) {
        return false;
    }

    // 同 uri 但维度变化：按换源处理，显式节点同样回到默认。
    HostViewSetRequest digestExplicitRequest;
    digestExplicitRequest.targetView = primary;
    digestExplicitRequest.volumeTransferFunction = currentFunction;
    if (!router.Dispatch(std::move(digestExplicitRequest))) return false;
    HostReloadRequest dimsReload = GetReload();
    dimsReload.geometry = { { 2, 2, 3 }, { 1.0f, 1.0f, 1.0f }, {} };
    dimsReload.metadata = GetLoadMetadata();
    dimsReload.metadata.source.digest = std::string("digest-b");
    dimsReload.voxels = {
        40.0f, 41.0f, 42.0f, 43.0f, 44.0f, 45.0f,
        46.0f, 47.0f, 48.0f, 49.0f, 50.0f, 51.0f
    };
    if (!SendReload(router, views, std::move(dimsReload))) return false;
    const auto dimsState = views.GetViewState(primary);
    return dimsState
        && dimsState->volumeTransferFunction.colorNodes.size() == 4
        && dimsState->volumeTransferFunction.colorNodes.front().scalar
            == 40.0
        && dimsState->volumeTransferFunction.colorNodes.back().scalar
            == 51.0;
}

bool GetPublishLastValid()
{
    class GateDataManager final : public RawVolumeDataManager {
    public:
        std::function<bool()> beforePublish;

        bool SetLoadCommit(
            const DataLoadStageSnapshot& expectedStage,
            VtkImageGridSnapshot& publishedSnapshot) override
        {
            if (beforePublish && !beforePublish()) {
                publishedSnapshot.reset();
                return false;
            }
            return BaseDataManager::SetLoadCommit(
                expectedStage, publishedSnapshot);
        }
    };

    auto dataManager = std::make_shared<GateDataManager>();
    auto core = GetLoadCore(dataManager);
    if (!SetPrimaryBaseline(core)) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) {
        return false;
    }
    // 基线必须已经实际显示，才能验证发布失败后旧主图恢复。
    HostCommandRouter baselineRouter(views.GetViewDirectory());
    if (!SendReload(baselineRouter, views, GetReload())) return false;
    auto committedEpoch = GetCommittedEpoch(views);

    const HostViewTarget primary{
        "load-primary", false,
        HostRenderViewRole::Primary3D };
    const HostViewTarget auxiliary{
        "load-aux", false,
        HostRenderViewRole::Auxiliary };
    const auto initial = dataManager->GetPrimaryImage();
    const auto initialViewStates = views.GetViewStates();
    if (!initial || initialViewStates.size() != 2) return false;

    const std::array<double, 3> oldCursor = { 11.0, 12.0, 13.0 };
    core.sharedState->SetCursorRawWorld(
        oldCursor[0], oldCursor[1], oldCursor[2]);
    core.sharedState->SetCursorAxis(2);
    core.sharedState->SetCursorWorld(
        oldCursor[0], oldCursor[1], oldCursor[2]);
    const DataBindingRevision oldSharedRevision =
        core.sharedState->GetDataBindingRevision();
    auto eventOwner = std::make_shared<int>(0);
    int dataEventCount = 0;
    core.sharedStateBroadcaster->SetObserver(
        eventOwner,
        [&dataEventCount](const UpdateFlags flags) {
            if ((flags & (UpdateFlags::DataReady | UpdateFlags::Cursor))
                != UpdateFlags::None) {
                ++dataEventCount;
            }
        });
    if (!SendFrame(views, committedEpoch)
        || views.GetFrameRenderPending()) {
        return false;
    }

    std::mutex gateMutex;
    std::condition_variable gateChanged;
    bool hasPublishGate = false;
    bool hasReaderSample = false;
    bool hasViewsCommitted = false;
    bool hasNoGpuWarmup = false;
    bool hasSharedUnchangedAtGate = false;
    std::atomic<bool> isWriterDone = false;
    DataBindingRevision minRevision = initial->binding->revision;
    DataBindingRevision maxRevision = initial->binding->revision;
    bool hasRevisionDrop = false;

    // 先实际绘制旧图，再安装 warmup 观察；候选发布不得提前绘制。
    const auto initialEndpoints = views.BuildEndpoints();
    for (const auto& endpoint : initialEndpoints) {
        endpoint.renderer->GetActiveCamera()->ParallelProjectionOn();
        endpoint.renderWindow->SetSize(400, 300);
        endpoint.renderWindow->Render();
    }
    int warmupCount = 0;
    auto warmupObserver = vtkSmartPointer<vtkCallbackCommand>::New();
    warmupObserver->SetClientData(&warmupCount);
    warmupObserver->SetCallback(
        [](vtkObject*, unsigned long eventId,
            void* clientData, void*) {
            if (eventId == vtkCommand::StartEvent && clientData) {
                ++(*static_cast<int*>(clientData));
            }
        });
    const auto endpoints = views.BuildEndpoints();
    std::vector<std::pair<vtkRenderWindow*, unsigned long>> warmupTags;
    for (const auto& endpoint : endpoints) {
        if (!endpoint.renderWindow) continue;
        warmupTags.push_back({
            endpoint.renderWindow,
            endpoint.renderWindow->AddObserver(
                vtkCommand::StartEvent, warmupObserver) });
    }

    dataManager->beforePublish = [&]() {
        {
            std::unique_lock<std::mutex> lock(gateMutex);
            hasPublishGate = true;
            gateChanged.notify_all();
            gateChanged.wait(lock, [&]() { return hasReaderSample; });
        }
        const auto states = views.GetViewStates();
        hasViewsCommitted = states.size() == 2
            && states[0].bindingRevision
                == initial->binding->revision + 1
            && states[1].bindingRevision
                == initial->binding->revision + 1;
        hasNoGpuWarmup = warmupCount == 0;
        hasSharedUnchangedAtGate =
            core.sharedState->GetDataBindingRevision()
                == oldSharedRevision
            && core.sharedState->GetCursorWorld() == oldCursor
            && core.sharedState->GetCursorRawWorld() == oldCursor
            && core.sharedState->GetCursorAxis() == 2
            && dataEventCount == 0;
        // 模拟最终 DataManager CAS 冲突；此时全部 View 已提交候选，
        // Host 必须回滚 View，但 current 从未向读者发布新版本。
        return false;
    };

    std::thread reader([&]() {
        {
            std::unique_lock<std::mutex> lock(gateMutex);
            gateChanged.wait(lock, [&]() {
                return hasPublishGate || isWriterDone.load();
            });
            if (!hasPublishGate) return;
        }

        DataBindingRevision lastRevision = initial->binding->revision;
        bool isFirstSample = true;
        do {
            const DataBindingRevision revision =
                dataManager->GetPrimaryBindingRevision();
            minRevision = std::min(minRevision, revision);
            maxRevision = std::max(maxRevision, revision);
            hasRevisionDrop = hasRevisionDrop || revision < lastRevision;
            lastRevision = revision;
            if (isFirstSample) {
                std::lock_guard<std::mutex> lock(gateMutex);
                hasReaderSample = true;
                isFirstSample = false;
                gateChanged.notify_all();
            }
            std::this_thread::yield();
        } while (!isWriterDone.load());
    });

    HostCommandRouter router(views.GetViewDirectory());
    bool isComplete = false;
    bool isSucceeded = false;
    const bool isDispatched = router.Dispatch(
        GetReload(),
        [&isComplete, &isSucceeded](const bool value) {
            isSucceeded = value;
            isComplete = true;
        });
    constexpr int pollCount = 1000;
    for (int poll = 0; isDispatched && !isComplete
        && poll < pollCount; ++poll) {
        if (!SendFrame(views, committedEpoch)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    isWriterDone = true;
    gateChanged.notify_all();
    reader.join();
    for (const auto& [renderWindow, tag] : warmupTags) {
        if (renderWindow && tag != 0) renderWindow->RemoveObserver(tag);
    }
    warmupObserver->SetClientData(nullptr);

    for (const auto& endpoint : initialEndpoints) endpoint.renderWindow->Render();
    const auto current = dataManager->GetPrimaryImage();
    const auto states = views.GetViewStates();
    const bool hasViewsReset = states.size() == 2
        && states[0].dataRevision
            == initialViewStates[0].dataRevision
        && states[0].bindingRevision
            == initialViewStates[0].bindingRevision
        && states[1].dataRevision
            == initialViewStates[1].dataRevision
        && states[1].bindingRevision
            == initialViewStates[1].bindingRevision;
    return isDispatched
        && isComplete
        && !isSucceeded
        && hasPublishGate
        && hasViewsCommitted
        && hasNoGpuWarmup
        && hasSharedUnchangedAtGate
        && hasViewsReset
        && current && current->data->self == initial->data->self
        && core.sharedState->GetDataBindingRevision()
            == oldSharedRevision
        && core.sharedState->GetCursorWorld() == oldCursor
        && core.sharedState->GetCursorRawWorld() == oldCursor
        && core.sharedState->GetCursorAxis() == 2
        && dataEventCount == 0
        && minRevision == initial->binding->revision
        && maxRevision == initial->binding->revision
        && !hasRevisionDrop
        && dataManager->GetLoadStage()
        && dataManager->GetData(dataManager->GetDataGraph(), dataManager->GetLoadState().acceptedRevision);
}

bool GetLoadWarmupSkipValid()
{
    auto core = GetLoadCore();
    if (!SetPrimaryBaseline(core)) return false;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, GetLoadViews())
        || !views.SetInteractorsReady()) {
        return false;
    }
    auto committedEpoch = GetCommittedEpoch(views);
    if (!SendFrame(views, committedEpoch)
        || views.GetFrameRenderPending()) {
        return false;
    }
    const auto initial = core.sharedDataMgr->GetPrimaryImage();
    const auto initialStates = views.GetViewStates();
    const auto endpoints = views.BuildEndpoints();
    if (!initial || initialStates.size() != 2
        || endpoints.size() != 2
        || !endpoints[1].renderWindow) {
        return false;
    }

    int warmupCount = 0;
    auto errorInjector = vtkSmartPointer<vtkCallbackCommand>::New();
    errorInjector->SetClientData(&warmupCount);
    errorInjector->SetCallback(
        [](vtkObject* caller, unsigned long eventId,
            void* clientData, void*) {
            if (eventId != vtkCommand::StartEvent
                || !caller || !clientData) {
                return;
            }
            ++(*static_cast<int*>(clientData));
        });
    const unsigned long injectorTag =
        endpoints[1].renderWindow->AddObserver(
            vtkCommand::StartEvent, errorInjector);

    HostCommandRouter router(views.GetViewDirectory());
    bool isComplete = false;
    bool isSucceeded = false;
    const bool isDispatched = router.Dispatch(
        GetReload(),
        [&isComplete, &isSucceeded](const bool value) {
            isSucceeded = value;
            isComplete = true;
        });
    constexpr int pollCount = 1000;
    for (int poll = 0; isDispatched && !isComplete
        && poll < pollCount; ++poll) {
        if (!SendFrame(views, committedEpoch)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    endpoints[1].renderWindow->RemoveObserver(injectorTag);
    errorInjector->SetClientData(nullptr);

    const auto current = core.sharedDataMgr->GetPrimaryImage();
    const auto states = views.GetViewStates();
    return isDispatched
        && isComplete
        && isSucceeded
        && warmupCount == 1
        && current
        && current->binding->revision
            == initial->binding->revision + 1
        && states.size() == 2
        && states[0].dataRevision == current->data->self
        && states[1].dataRevision == current->data->self
        && !core.sharedDataMgr->GetLoadStage();
}

bool GetImageReadStateValid()
{
    using ValueOwner =
        decltype(ImageReadState{}.values)::element_type;
    static_assert(std::is_const_v<ValueOwner>);

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 2, 2);
    image->SetSpacing(0.5, 0.75, 1.25);
    image->SetOrigin(2.0, 3.0, 4.0);
    image->AllocateScalars(VTK_FLOAT, 2);
    constexpr std::size_t valueCount = 16;
    std::array<float, valueCount> source{};
    for (std::size_t index = 0; index < source.size(); ++index) {
        source[index] = static_cast<float>(index);
    }
    std::memcpy(
        image->GetScalarPointer(),
        source.data(),
        sizeof(source));

    RawVolumeDataManager invalidMetadataManager;
    auto invalidSnapshotMetadata = GetLoadMetadata();
    invalidSnapshotMetadata.scalar.slope = 0.0;
    if (invalidMetadataManager.SetImageSnapshot(
            image, std::move(invalidSnapshotMetadata))
        || invalidMetadataManager.GetLoadStage()) {
        return false;
    }

    RawVolumeDataManager dataManager;
    VtkImageGridSnapshot published;
    if (!dataManager.SetImageSnapshot(image, GetLoadMetadata())
        || !dataManager.GetLoadStage()
        || !dataManager.SetLoadCommit(
            dataManager.GetLoadStage(), published)) {
        return false;
    }
    const auto first = dataManager.GetImageReadState();
    if (!first || !first->values
        || first->extent != std::array<int, 6>{ 0, 1, 0, 1, 0, 1 }
        || first->dims != std::array<int, 3>{ 2, 2, 2 }
        || first->spacing != std::array<double, 3>{ 0.5, 0.75, 1.25 }
        || first->origin != std::array<double, 3>{ 2.0, 3.0, 4.0 }
        || first->valueType != ImageValueType::Float32
        || first->byteOrder != ImageByteOrder::Native
        || first->tupleOrder
            != ImageTupleOrder::XFastestInterleaved
        || first->componentBytes != sizeof(float)
        || first->componentCount != 2
        || first->values->size() != sizeof(source)
        || std::memcmp(
            first->values->data(), source.data(), sizeof(source)) != 0
        || first->validityMask) {
        return false;
    }

    auto mask = vtkSmartPointer<vtkImageData>::New();
    mask->SetDimensions(2, 2, 2);
    mask->SetSpacing(image->GetSpacing());
    mask->SetOrigin(image->GetOrigin());
    mask->SetDirectionMatrix(image->GetDirectionMatrix());
    mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    const std::array<std::uint8_t, 8> maskValues = {
        0, 1, 2, 3, 4, 5, 6, 7
    };
    std::memcpy(
        mask->GetScalarPointer(),
        maskValues.data(),
        maskValues.size());
    const auto expectedSnapshot = dataManager.GetPrimaryImage();
    VtkDataBridge bridge;
    auto maskedPayload = bridge.CreateImagePayload(image, mask, GetLoadMetadata());
    const auto maskedEntity = dataManager.CreateDataEntityId();
    const DataRevisionRef maskedRef{ maskedEntity, 1 };
    DataTransaction maskedTransaction;
    maskedTransaction.outputs.push_back(DataRevisionDraft{
        maskedEntity, 0, DataTypes::imageGrid3D, {},
        std::move(maskedPayload), {} });
    maskedTransaction.bindings.push_back(DataBindingUpdate{
        std::string(primaryVolumeBinding),
        expectedSnapshot->binding->revision,
        true,
        expectedSnapshot->binding->target,
        maskedRef });
    if (dataManager.SetDataCommit(std::move(maskedTransaction)).status
        != DataCommitStatus::Succeeded) {
        return false;
    }
    constexpr std::size_t maskBytes = 8;
    const auto tooLarge = dataManager.GetImageReadResult(
        sizeof(source) + maskBytes - 1);
    const auto exactRead = dataManager.GetImageReadResult(
        sizeof(source) + maskBytes);
    if (tooLarge.error != ImageReadError::TooLarge
        || tooLarge.requiredBytes != sizeof(source) + maskBytes
        || tooLarge.state
        || exactRead.error != ImageReadError::None
        || exactRead.requiredBytes != sizeof(source) + maskBytes
        || !exactRead.state
        || !exactRead.state->validityMask
        || exactRead.state->validityMask->size() != maskBytes
        || std::memcmp(
            exactRead.state->validityMask->data(),
            maskValues.data(),
            maskValues.size()) != 0) {
        return false;
    }

    ImageReadRequest regionRequest;
    regionRequest.region = ImageReadRegion{
        { 1, 0, 0 }, { 1, 2, 2 }
    };
    constexpr std::size_t regionValueBytes =
        4 * 2 * sizeof(float);
    constexpr std::size_t regionMaskBytes = 4;
    regionRequest.maxBytes = regionValueBytes + regionMaskBytes;
    const auto regionRead = dataManager.GetImageReadResult(
        regionRequest, TaskStopToken{});
    const std::array<float, 8> expectedRegion = {
        2.0f, 3.0f, 6.0f, 7.0f,
        10.0f, 11.0f, 14.0f, 15.0f
    };
    const std::array<std::uint8_t, 4> expectedMask = {
        1, 3, 5, 7
    };
    if (regionRead.error != ImageReadError::None
        || regionRead.requiredBytes
            != regionValueBytes + regionMaskBytes
        || !regionRead.state
        || regionRead.state->dims
            != std::array<int, 3>{ 1, 2, 2 }
        || regionRead.state->extent
            != std::array<int, 6>{ 0, 0, 0, 1, 0, 1 }
        || regionRead.state->origin
            != std::array<double, 3>{ 2.5, 3.0, 4.0 }
        || regionRead.state->region.offset
            != std::array<std::size_t, 3>{ 1, 0, 0 }
        || regionRead.state->voxelCount != 4
        || !regionRead.state->values
        || regionRead.state->values->size() != regionValueBytes
        || std::memcmp(
            regionRead.state->values->data(),
            expectedRegion.data(),
            regionValueBytes) != 0
        || !regionRead.state->validityMask
        || std::memcmp(
            regionRead.state->validityMask->data(),
            expectedMask.data(),
            expectedMask.size()) != 0) {
        return false;
    }

    ImageReadRequest invalidRegion;
    invalidRegion.region = ImageReadRegion{
        { 0, 0, 0 }, { 0, 1, 1 }
    };
    ImageReadRequest overflowRegion;
    overflowRegion.region = ImageReadRegion{
        { std::numeric_limits<std::size_t>::max(), 0, 0 },
        { 1, 1, 1 }
    };
    if (dataManager.GetImageReadResult(
            invalidRegion, TaskStopToken{}).error
            != ImageReadError::InvalidRegion
        || dataManager.GetImageReadResult(
            overflowRegion, TaskStopToken{}).error
            != ImageReadError::InvalidRegion) {
        return false;
    }

    ImageReadRequest chunkRequest;
    constexpr std::size_t voxelBytes = 2 * sizeof(float) + 1;
    chunkRequest.maxBytes = voxelBytes * 2;
    std::vector<std::uint8_t> chunkValues;
    std::vector<std::uint8_t> chunkMask;
    std::size_t voxelOffset = 0;
    bool isChunkDone = false;
    while (!isChunkDone) {
        const auto chunk = dataManager.GetImageReadChunk(
            chunkRequest, voxelOffset, TaskStopToken{});
        if (chunk.error != ImageReadError::None
            || chunk.requiredBytes != sizeof(source) + maskBytes
            || !chunk.state
            || chunk.state->voxelOffset != voxelOffset
            || chunk.state->voxelCount != 2
            || !chunk.state->values
            || !chunk.state->validityMask) {
            return false;
        }
        chunkValues.insert(
            chunkValues.end(),
            chunk.state->values->begin(),
            chunk.state->values->end());
        chunkMask.insert(
            chunkMask.end(),
            chunk.state->validityMask->begin(),
            chunk.state->validityMask->end());
        voxelOffset = chunk.nextVoxelOffset;
        isChunkDone = chunk.isDone;
    }
    ImageReadRequest tinyChunk;
    tinyChunk.maxBytes = voxelBytes - 1;
    const auto tooSmallChunk = dataManager.GetImageReadChunk(
        tinyChunk, 0, TaskStopToken{});
    TaskStopSource stoppedSource;
    (void)stoppedSource.Stop();
    const auto cancelledRead = dataManager.GetImageReadResult(
        ImageReadRequest{}, stoppedSource.GetToken());
    if (voxelOffset != 8
        || chunkValues.size() != sizeof(source)
        || std::memcmp(
            chunkValues.data(), source.data(), sizeof(source)) != 0
        || chunkMask != std::vector<std::uint8_t>(
            maskValues.begin(), maskValues.end())
        || tooSmallChunk.error != ImageReadError::TooLarge
        || tooSmallChunk.requiredBytes != sizeof(source) + maskBytes
        || cancelledRead.error != ImageReadError::Cancelled) {
        return false;
    }

    auto replacement = vtkSmartPointer<vtkImageData>::New();
    replacement->SetDimensions(2, 2, 2);
    replacement->AllocateScalars(VTK_FLOAT, 2);
    std::array<float, valueCount> replacementValues{};
    replacementValues.fill(-1.0f);
    std::memcpy(
        replacement->GetScalarPointer(),
        replacementValues.data(),
        sizeof(replacementValues));
    if (!dataManager.SetImageSnapshot(replacement, GetLoadMetadata())
        || !dataManager.GetLoadStage()
        || !dataManager.SetLoadCommit(
            dataManager.GetLoadStage(), published)) {
        return false;
    }
    const auto second = dataManager.GetImageReadState();
    return second
        && second->values
        && second->bindingRevision > first->bindingRevision
        && second->dataRevision != first->dataRevision
        && std::memcmp(
            first->values->data(), source.data(), sizeof(source)) == 0
        && std::memcmp(
            second->values->data(),
            replacementValues.data(),
            sizeof(replacementValues)) == 0;
}

bool CommitLoad(AbstractDataManager& data)
{
    const auto stage = data.GetLoadStage();
    VtkImageGridSnapshot published;
    return stage && data.SetLoadCommit(stage, published) && published;
}

bool GetImageDescriptorValid()
{
    RawVolumeDataManager dataManager;
    if (dataManager.GetImageDescriptor()) return false;

    ImageMetadata metadata = GetLoadMetadata();
    metadata.identity.inspectionId = "inspection-17";
    metadata.identity.objectId = "object-9";
    metadata.identity.batchId = "batch-3";
    metadata.source.digest = "sha256:0123456789abcdef";
    metadata.scalar.slope = 2.0;
    metadata.scalar.intercept = -1.0;
    metadata.scalar.noData = -1024.0;
    metadata.attributes = {
        { "isCalibrated", true },
        { "frameCount", std::uint64_t{ 1 } },
        { "temperature", 21.5 },
        { "operator", std::string{ "A" } }
    };
    const std::array<double, 9> lpsDirection = {
        0.0, -1.0, 0.0,
        1.0, 0.0, 0.0,
        0.0, 0.0, 1.0
    };
    const auto layout = VolumeLayout::Create(
        { 2, 3, 1 },
        { 2.0f, 3.0f, 4.0f },
        { 10.0f, 20.0f, 30.0f },
        lpsDirection,
        metadata);
    auto buffer = layout
        ? VolumeBuffer::Create(
            { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f },
            *layout)
        : std::optional<VolumeBuffer>{};
    if (!buffer || !dataManager.SetFromBuffer(*buffer)
        || dataManager.GetImageDescriptor()) {
        return false;
    }

    if (!CommitLoad(dataManager)) {
        return false;
    }
    const auto descriptor = dataManager.GetImageDescriptor();
    const auto read = dataManager.GetImageReadState();
    const std::array<float, 6> expectedValues = {
        5.0f, 4.0f, 3.0f, 2.0f, 1.0f, 0.0f
    };
    if (!descriptor || !read || !read->values
        || descriptor->metadata.identity.datasetId
            != "qt-host-load-dataset"
        || descriptor->metadata.identity.inspectionId
            != std::optional<std::string>{ "inspection-17" }
        || descriptor->metadata.source.kind
            != ImageSourceKind::Memory
        || descriptor->metadata.source.byteSize
            != expectedValues.size() * sizeof(float)
        || descriptor->metadata.source.digest != metadata.source.digest
        || descriptor->metadata.scalar.slope != 2.0
        || descriptor->metadata.scalar.intercept != -1.0
        || descriptor->metadata.scalar.noData
            != std::optional<double>{ -1024.0 }
        || descriptor->metadata.attributes.size() != 4
        || std::get<bool>(
            descriptor->metadata.attributes[0].value) != true
        || std::get<std::uint64_t>(
            descriptor->metadata.attributes[1].value) != 1
        || std::get<double>(
            descriptor->metadata.attributes[2].value) != 21.5
        || std::get<std::string>(
            descriptor->metadata.attributes[3].value) != "A"
        || descriptor->dims != std::array<int, 3>{ 2, 3, 1 }
        || descriptor->spacing
            != std::array<double, 3>{ 2.0, 3.0, 4.0 }
        || descriptor->origin
            != std::array<double, 3>{ -4.0, -22.0, 30.0 }
        || descriptor->direction != lpsDirection
        || descriptor->valueType != ImageValueType::Float32
        || descriptor->componentBytes != sizeof(float)
        || descriptor->componentCount != 1
        || !GetDataRevisionRefValid(descriptor->dataRevision)
        || read->dataRevision != descriptor->dataRevision
        || read->bindingRevision != descriptor->bindingRevision
        || read->origin != descriptor->origin
        || read->direction != descriptor->direction
        || read->values->size() != sizeof(expectedValues)
        || std::memcmp(
            read->values->data(),
            expectedValues.data(),
            sizeof(expectedValues)) != 0) {
        return false;
    }

    ImageMetadata generalMetadata = GetLoadMetadata();
    generalMetadata.identity.datasetId = "general-direction-dataset";
    generalMetadata.source.uri =
        "memory://general-direction-dataset";
    const std::array<double, 9> outOfPlaneLpsDirection = {
        0.0, 0.0, 1.0,
        0.0, 1.0, 0.0,
        -1.0, 0.0, 0.0
    };
    const std::array<double, 9> expectedRasDirection = {
        0.0, 0.0, -1.0,
        0.0, 1.0, 0.0,
        1.0, 0.0, 0.0
    };
    const auto generalLayout = VolumeLayout::Create(
        { 2, 2, 3 },
        { 2.0f, 3.0f, 4.0f },
        { 10.0f, 20.0f, 30.0f },
        outOfPlaneLpsDirection,
        std::move(generalMetadata));
    const std::vector<float> generalValues = {
        0.0f, 1.0f, 2.0f, 3.0f,
        4.0f, 5.0f, 6.0f, 7.0f,
        8.0f, 9.0f, 10.0f, 11.0f
    };
    const std::array<float, 12> expectedGeneralValues = {
        3.0f, 2.0f, 1.0f, 0.0f,
        7.0f, 6.0f, 5.0f, 4.0f,
        11.0f, 10.0f, 9.0f, 8.0f
    };
    const auto generalBuffer = generalLayout
        ? VolumeBuffer::Create(generalValues, *generalLayout)
        : std::optional<VolumeBuffer>{};
    RawVolumeDataManager generalManager;
    if (!generalBuffer
        || !generalManager.SetFromBuffer(*generalBuffer)
        || !CommitLoad(generalManager)) {
        return false;
    }
    const auto generalDescriptor =
        generalManager.GetImageDescriptor();
    const auto generalRead = generalManager.GetImageReadState();
    if (!generalDescriptor || !generalRead || !generalRead->values
        || generalDescriptor->origin
            != std::array<double, 3>{ -10.0, -23.0, 28.0 }
        || generalDescriptor->direction != expectedRasDirection
        || generalRead->direction != expectedRasDirection
        || generalRead->values->size()
            != sizeof(expectedGeneralValues)
        || std::memcmp(
            generalRead->values->data(),
            expectedGeneralValues.data(),
            sizeof(expectedGeneralValues)) != 0) {
        return false;
    }

    ImageMetadata wrongBytes = metadata;
    wrongBytes.source.byteSize = 1;
    const auto invalidLayout = VolumeLayout::Create(
        { 2, 3, 1 },
        { 2.0f, 3.0f, 4.0f },
        { 10.0f, 20.0f, 30.0f },
        lpsDirection,
        std::move(wrongBytes));
    const auto invalidBuffer = invalidLayout
        ? VolumeBuffer::Create(
            std::vector<float>(6, 0.0f), *invalidLayout)
        : std::optional<VolumeBuffer>{};
    return invalidBuffer
        && !dataManager.SetFromBuffer(*invalidBuffer)
        && !dataManager.GetLoadStage()
        && dataManager.GetImageDescriptor()->dataRevision
            == descriptor->dataRevision;
}

bool GetTiffDescriptorValid()
{
    const auto suffix = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto directory = std::filesystem::temp_directory_path()
        / std::filesystem::u8path(
            std::string{ "MVVCVTK_TiffDescriptor_" } + suffix);
    struct Cleanup final {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{ directory };

    std::error_code error;
    if (!std::filesystem::create_directories(directory, error)
        || error) {
        return false;
    }
    const auto writeSlice = [](
        const std::filesystem::path& path,
        const unsigned short value) {
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(2, 2, 1);
        image->AllocateScalars(VTK_UNSIGNED_SHORT, 1);
        auto* values = static_cast<unsigned short*>(
            image->GetScalarPointer());
        if (!values) return false;
        for(unsigned short i=0;i<4;++i) values[i]=value+i;
        auto writer = vtkSmartPointer<vtkTIFFWriter>::New();
        const std::string pathText = path.u8string();
        writer->SetFileName(pathText.c_str());
        writer->SetInputData(image);
        writer->Write();
        return writer->GetErrorCode() == 0
            && std::filesystem::is_regular_file(path);
    };

    const auto firstPath = directory / "slice1.tif";
    const auto secondPath = directory / "slice2.TIFF";
    const auto tenthPath = directory / "slice10.tif";
    if (!writeSlice(firstPath, 1)
        || !writeSlice(secondPath, 2)
        || !writeSlice(tenthPath, 10)) {
        return false;
    }
    {
        std::ofstream ignored(directory / "ignored.txt");
        ignored << "not a TIFF";
    }
    const std::uint64_t expectedSourceBytes =
        static_cast<std::uint64_t>(
            std::filesystem::file_size(firstPath))
        + static_cast<std::uint64_t>(
            std::filesystem::file_size(secondPath))
        + static_cast<std::uint64_t>(
            std::filesystem::file_size(tenthPath));

    ImageMetadata metadata =
        GetLoadMetadata(ImageSourceKind::TiffSeries);
    metadata.identity.datasetId = "tiff-series-dataset";
    metadata.source.uri = directory.u8string();
    const std::array<double, 9> lpsDirection = {
        0.0, -1.0, 0.0,
        1.0, 0.0, 0.0,
        0.0, 0.0, 1.0
    };
    const auto layout = VolumeLayout::Create(
        { 2, 2, 3 },
        { 2.0f, 3.0f, 4.0f },
        { 10.0f, 20.0f, 30.0f },
        lpsDirection,
        metadata);
    RawVolumeDataManager seriesManager;
    if (!layout
        || !seriesManager.SetDataLoaded(directory.u8string(), *layout)
        || !CommitLoad(seriesManager)) {
        return false;
    }
    const auto descriptor = seriesManager.GetImageDescriptor();
    const auto read = seriesManager.GetImageReadState();
    const std::array<unsigned short, 12> expectedValues = {
        2, 1, 4, 3,
        3, 2, 5, 4,
        11, 10, 13, 12
    };
    if (!descriptor || !read || !read->values
        || descriptor->metadata.identity.datasetId
            != "tiff-series-dataset"
        || descriptor->metadata.source.byteSize != expectedSourceBytes
        || descriptor->dims != std::array<int, 3>{ 2, 2, 3 }
        || descriptor->origin
            != std::array<double, 3>{ -7.0, -22.0, 30.0 }
        || descriptor->direction != lpsDirection
        || descriptor->valueType != ImageValueType::UInt16
        || read->values->size() != sizeof(expectedValues)
        || std::memcmp(
            read->values->data(),
            expectedValues.data(),
            sizeof(expectedValues)) != 0) {
        if (read && read->values) {
            const auto* actual = reinterpret_cast<const unsigned short*>(read->values->data());
            std::cerr << "TIFF actual values:";
            for (std::size_t i=0;i<read->values->size()/2;++i) std::cerr << ' ' << actual[i];
            std::cerr << '\n';
        }
        return false;
    }

    ImageMetadata wrongBytes = metadata;
    wrongBytes.source.byteSize = expectedSourceBytes + 1;
    const auto wrongLayout = VolumeLayout::Create(
        { 2, 2, 3 },
        { 2.0f, 3.0f, 4.0f },
        { 10.0f, 20.0f, 30.0f },
        lpsDirection,
        std::move(wrongBytes));
    if (!wrongLayout
        || seriesManager.SetDataLoaded(
            directory.u8string(), *wrongLayout)
        || seriesManager.GetLoadStage()) {
        return false;
    }

    ImageMetadata singleMetadata = metadata;
    singleMetadata.identity.datasetId = "tiff-single-dataset";
    singleMetadata.source.uri = firstPath.u8string();
    const auto singleLayout = VolumeLayout::Create(
        { 2, 2, 1 },
        { 1.0f, 1.0f, 1.0f },
        {},
        std::array<double, 9>{
            1.0, 0.0, 0.0,
            0.0, 1.0, 0.0,
            0.0, 0.0, 1.0 },
        std::move(singleMetadata));
    RawVolumeDataManager singleManager;
    return singleLayout
        && singleManager.SetDataLoaded(firstPath.u8string(), *singleLayout)
        && CommitLoad(singleManager)
        && singleManager.GetImageDescriptor()
        && singleManager.GetImageDescriptor()->metadata.source.byteSize
            == std::filesystem::file_size(firstPath);
}

bool GetHostResultValid()
{
    VtkAppHostSession emptySession(HostSessionConfig{});
    int emptyCount = 0;
    HostResult emptyResult;
    const auto emptyAdmission = emptySession.SendRequest(
        GetReload(),
        [&emptyCount, &emptyResult](HostResult result) {
            ++emptyCount;
            emptyResult = std::move(result);
        });
    if (emptyAdmission.status != HostAdmissionStatus::Rejected || emptyCount != 0
        || emptyAdmission.errorCode != HostErrorCode::SessionNotReady
        || emptySession.GetImageDescriptor()
        || emptySession.GetImageReadState()) {
        return false;
    }
    // D-09 Phase 1: the final admission surface maps every rejection to a
    // stable reason; an empty callback is rejected before readiness.
    int emptyReadCount = 0;
    const auto emptyRead = emptySession.StartImageReadAdmission(
        ImageReadRequest{},
        [&emptyReadCount](ImageReadResult) { ++emptyReadCount; });
    const auto invalidRead = emptySession.StartImageReadAdmission(
        ImageReadRequest{}, {});
    if (emptyRead.status != ImageReadAdmissionStatus::Rejected
        || emptyRead.reason != ImageReadRejectionReason::Unavailable
        || invalidRead.status != ImageReadAdmissionStatus::Rejected
        || invalidRead.reason != ImageReadRejectionReason::InvalidRequest
        || emptyReadCount != 0) {
        return false;
    }

    HostSessionConfig config;
    auto views = GetLoadViews();
    config.renderViews.push_back(std::move(views.front()));
    VtkAppHostSession session(std::move(config));
    if (!session.BuildSession()) return false;

    const auto* endpoint = session.GetPrimaryEndpoint();
    if (!endpoint || !endpoint->interactor) return false;
    endpoint->interactor->Initialize();
    HostInternal::TimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView.viewId = "load-primary";
    if (!HostInternal::SetSessionTimer(session, timer) || !HostInternal::ActivateSession(session)) return false;
    const auto sendTimer = [&]() {
        int timerId = GetTestTimerId(endpoint->interactor);
        if (timerId == 0) return false;
        endpoint->interactor->InvokeEvent(
            vtkCommand::TimerEvent, &timerId);
        return true;
    };

    int syncSuccessCount = 0;
    HostResult syncSuccess;
    HostViewSetRequest viewRequest;
    viewRequest.targetView.viewId = "load-primary";
    viewRequest.opacity = 0.75;
    const bool isSyncSuccessSent = (session.SendRequest(
        std::move(viewRequest),
        [&syncSuccessCount, &syncSuccess](HostResult value) {
            ++syncSuccessCount;
            syncSuccess = std::move(value);
        }).status == HostAdmissionStatus::Accepted);
    if (!isSyncSuccessSent || !sendTimer()
        || syncSuccessCount != 1
        || !syncSuccess.isSucceeded
        || syncSuccess.errorCode != HostErrorCode::None) {
        return false;
    }

    int syncFailCount = 0;
    HostResult syncFail;
    HostViewSetRequest missingView;
    missingView.targetView.viewId = "missing-view";
    missingView.opacity = 0.5;
    const bool isSyncFailSent = (session.SendRequest(
        std::move(missingView),
        [&syncFailCount, &syncFail](HostResult value) {
            ++syncFailCount;
            syncFail = std::move(value);
        }).status == HostAdmissionStatus::Accepted);
    if (!isSyncFailSent || !sendTimer()
        || syncFailCount != 1
        || syncFail.isSucceeded
        || syncFail.errorCode != HostErrorCode::OperationFailed) {
        return false;
    }

    HostReloadRequest invalidReload;
    invalidReload.voxels.assign(7, 1.0f);
    invalidReload.geometry = {
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {} };
    int resultCount = 0;
    HostResult result;
    const auto rejected = session.SendRequest(
        std::move(invalidReload),
        [&resultCount, &result](HostResult value) {
            ++resultCount;
            result = std::move(value);
        });
    const bool isValid = rejected.status == HostAdmissionStatus::Rejected
        && resultCount == 0
        && rejected.errorCode == HostErrorCode::RequestRejected;
    if (!isValid) return false;

    int asyncSuccessCount = 0;
    HostResult asyncSuccess;
    const bool isAsyncSuccessSent = (session.SendRequest(
        GetReload(),
        [&asyncSuccessCount, &asyncSuccess](HostResult value) {
            ++asyncSuccessCount;
            asyncSuccess = std::move(value);
        }).status == HostAdmissionStatus::Accepted);
    constexpr int pollCount = 1000;
    for (int poll = 0; isAsyncSuccessSent
        && asyncSuccessCount == 0 && poll < pollCount; ++poll) {
        if (!sendTimer()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!isAsyncSuccessSent || asyncSuccessCount != 1
        || !asyncSuccess.isSucceeded
        || asyncSuccess.errorCode != HostErrorCode::None) {
        return false;
    }
    const auto sessionDescriptor = session.GetImageDescriptor();
    if (!sessionDescriptor
        || sessionDescriptor->metadata.identity.datasetId
            != "qt-host-load-dataset"
        || sessionDescriptor->metadata.source.kind
            != ImageSourceKind::Memory
        || sessionDescriptor->metadata.source.byteSize
            != 8 * sizeof(float)
        || sessionDescriptor->dims
            != std::array<int, 3>{ 2, 2, 2 }
        || !GetDataRevisionRefValid(sessionDescriptor->dataRevision)) {
        return false;
    }

    int imageReadCount = 0;
    int reentrantReadCount = 0;
    ImageReadAdmissionResult reentrantAdmission;
    ImageReadResult imageRead;
    const auto imageAdmission = session.StartImageReadAdmission(
        ImageReadRequest{},
        [&](ImageReadResult value) {
            ++imageReadCount;
            imageRead = std::move(value);
            reentrantAdmission = session.StartImageReadAdmission(ImageReadRequest{},
                [&](ImageReadResult next) {
                    if (next.error == ImageReadError::None) ++reentrantReadCount;
                });
        });
    int rejectedReadCount = 0;
    const auto busyAdmission = session.StartImageReadAdmission(
        ImageReadRequest{},
        [&rejectedReadCount](ImageReadResult) {
            ++rejectedReadCount;
        });
    // D-09: Busy/QueueFull/Stopping collapse to the stable Busy reason.
    const auto busyFinalAdmission = session.StartImageReadAdmission(
        ImageReadRequest{}, [](ImageReadResult) {});
    for (int poll = 0; (imageReadCount == 0 || reentrantReadCount == 0)
        && poll < pollCount; ++poll) {
        if (!sendTimer()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (int poll = 0; poll < 3; ++poll) {
        if (!sendTimer()) return false;
    }
    if (imageAdmission.status != ImageReadAdmissionStatus::Accepted
        || busyAdmission.status != ImageReadAdmissionStatus::Rejected
        || busyAdmission.reason != ImageReadRejectionReason::Busy
        || imageReadCount != 1
        || reentrantAdmission.status != ImageReadAdmissionStatus::Accepted
        || reentrantReadCount != 1
        || rejectedReadCount != 0
        || busyFinalAdmission.status != ImageReadAdmissionStatus::Rejected
        || busyFinalAdmission.reason != ImageReadRejectionReason::Busy
        || imageRead.error != ImageReadError::None
        || !imageRead.state
        || imageRead.state->dims
            != std::array<int, 3>{ 2, 2, 2 }
        || !imageRead.state->values
        || imageRead.state->values->size()
            != 8 * sizeof(float)) {
        return false;
    }

    // D-09: an idle session accepts the final admission form and still
    // delivers exactly one completion.
    int finalReadCount = 0;
    const auto finalAdmission = session.StartImageReadAdmission(
        ImageReadRequest{},
        [&finalReadCount](ImageReadResult) { ++finalReadCount; });
    for (int poll = 0; finalReadCount == 0 && poll < pollCount; ++poll) {
        if (!sendTimer()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (int poll = 0; poll < 3; ++poll) {
        if (!sendTimer()) return false;
    }
    if (finalAdmission.status != ImageReadAdmissionStatus::Accepted || finalReadCount != 1) {
        return false;
    }

    int asyncFailCount = 0;
    HostResult asyncFail;
    HostLoadRequest missingLoad;
    missingLoad.filePath = "missing-result.raw";
    missingLoad.geometry = {
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {} };
    missingLoad.metadata = GetLoadMetadata(ImageSourceKind::RawFile);
    const bool isAsyncFailSent = (session.SendRequest(
        std::move(missingLoad),
        [&asyncFailCount, &asyncFail](HostResult value) {
            ++asyncFailCount;
            asyncFail = std::move(value);
        }).status == HostAdmissionStatus::Accepted);
    for (int poll = 0; isAsyncFailSent
        && asyncFailCount == 0 && poll < pollCount; ++poll) {
        if (!sendTimer()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (int poll = 0; poll < 3; ++poll) {
        if (!sendTimer()) return false;
    }
    int stoppedReadCount = 0;
    ImageReadResult stoppedRead;
    const auto stoppedReadAdmission = session.StartImageReadAdmission(
        ImageReadRequest{},
        [&stoppedReadCount, &stoppedRead](ImageReadResult value) {
            ++stoppedReadCount;
            stoppedRead = std::move(value);
        });
    const bool isStopped = session.Stop();
    return isStopped
        && stoppedReadAdmission.status == ImageReadAdmissionStatus::Accepted
        && stoppedReadCount == 1
        && (stoppedRead.error == ImageReadError::None
            || stoppedRead.error == ImageReadError::Cancelled)
        && isAsyncFailSent
        && asyncFailCount == 1
        && !asyncFail.isSucceeded
        && asyncFail.errorCode == HostErrorCode::OperationFailed;
}

} // namespace

int GetLoadFailCount()
{
    VtkAppHostSession session(HostSessionConfig{});
    int failureCount = 0;
    failureCount += GetCaseResult(GetDataSelectionValid(),
        "Generic primary selection preserves history, CAS, load admission, reentry and scene sync") ? 0 : 1;
    failureCount += GetCaseResult(GetExplicitSceneInputsValid(),
        "Explicit scene inputs validate original/crop/labels, binding ABA and historical appearance") ? 0 : 1;
    failureCount += GetCaseResult(GetStateAttachmentValid(),
        "State queries are pure, validate outputs and reject retired same-ID attachments") ? 0 : 1;
    HostLoadRequest missingLoad;
    missingLoad.geometry = {
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {} };
    failureCount += GetCaseResult(
        !(session.SendRequest(std::move(missingLoad)).status == HostAdmissionStatus::Accepted),
        "Load missing path rejection") ? 0 : 1;
    HostLoadRequest unicodeLoad;
    unicodeLoad.geometry = {
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {} };
    unicodeLoad.filePath = u8"不存在/体数据 é.raw";
    unicodeLoad.metadata = GetLoadMetadata(ImageSourceKind::RawFile);
    failureCount += GetCaseResult(
        !(session.SendRequest(
            HostLoadRequest(unicodeLoad)).status == HostAdmissionStatus::Accepted),
        "Load UTF-8 missing path rejection") ? 0 : 1;

    HostRenderViewConfig view;
    view.id = "utf8-load";
    view.role = HostRenderViewRole::Primary3D;
    HostSessionConfig config;
    config.renderViews.push_back(std::move(view));
    VtkAppHostSession unicodeSession(std::move(config));
    failureCount += GetCaseResult(
        unicodeSession.BuildSession()
            && (unicodeSession.SendRequest(
                std::move(unicodeLoad)).status == HostAdmissionStatus::Accepted),
        "Load UTF-8 request facade acceptance") ? 0 : 1;

    HostReloadRequest reload;
    reload.voxels.assign(7, 1.0f);
    reload.geometry = {
        { 2, 2, 2 }, { 1.0f, 1.0f, 1.0f }, {} };
    failureCount += GetCaseResult(
        !(session.SendRequest(std::move(reload)).status == HostAdmissionStatus::Accepted),
        "Reload voxel-count rejection") ? 0 : 1;
    failureCount += GetCaseResult(
        GetMultiViewLoadValid(false),
        "Multi-view reload publishes one shared version after every stage is ready") ? 0 : 1;
    failureCount += GetCaseResult(
        GetSceneGraphRetryValid(),
        "Scene graph rejection preserves the committed pair and dirty retry") ? 0 : 1;
    failureCount += GetCaseResult(
        GetSceneHistoryValid(),
        "Scene uses one frozen graph and retains valid historical inputs") ? 0 : 1;
    failureCount += GetCaseResult(
        GetSceneBindingValid(),
        "Scene rejects mixed applied binding revisions for the same data") ? 0 : 1;
    failureCount += GetCaseResult(
        GetReloadReplacementValid(),
        "Reload during prepare cancels the old revision and publishes only the latest") ? 0 : 1;
    failureCount += GetCaseResult(
        GetPreparingStopValid(),
        "Stop during prepare cancels products and completes the callback exactly once") ? 0 : 1;
    failureCount += GetCaseResult(
        GetWindowLevelIntentValid(),
        "Window/level auto intent follows data while manual intent survives reload") ? 0 : 1;
    failureCount += GetCaseResult(
        GetTransferIntentValid(),
        "Auto transfer follows data while explicit transfer preserves or rejects by scalar range") ? 0 : 1;
    failureCount += GetCaseResult(
        GetMultiViewLoadValid(true),
        "Multi-view reload failure keeps the previous current snapshot") ? 0 : 1;
    failureCount += GetCaseResult(
        GetPublishLastValid(),
        "Multi-view failed publish keeps concurrent readers monotonic") ? 0 : 1;
    failureCount += GetCaseResult(
        GetStageFinalizeValid(),
        "Published load uses noexcept stage finalization instead of fallible cleanup") ? 0 : 1;
    failureCount += GetCaseResult(
        GetReentrantLoadValid(),
        "Observer reentry preserves the successful load and its commit snapshot") ? 0 : 1;
    failureCount += GetCaseResult(
        GetPrimaryViewShared(),
        "Live primary wrappers retain one revision-keyed VTK image") ? 0 : 1;
    failureCount += GetCaseResult(
        GetLoadWarmupSkipValid(),
        "No-effect load skips candidate GPU warm-up Render") ? 0 : 1;
    failureCount += GetCaseResult(
        GetImageReadStateValid(),
        "Read image contract owns immutable bytes without VTK identity") ? 0 : 1;
    failureCount += GetCaseResult(
        GetImageDescriptorValid(),
        "Image descriptor publishes metadata and general RAS geometry atomically") ? 0 : 1;
    failureCount += GetCaseResult(
        GetTiffDescriptorValid(),
        "TIFF file and natural-order series publish one descriptor transaction") ? 0 : 1;
    failureCount += GetCaseResult(
        GetHostResultValid(),
        "Typed host result reports one stable failure reason") ? 0 : 1;
    return failureCount;
}
