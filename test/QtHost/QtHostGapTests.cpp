// 测试用途：验证孔隙请求、结果叠加、视图注册和退出清理。
#include "../TestTimer.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/Internal/HostTimerControl.h"
#include "Host/Internal/SdkFeatureTestAccess.h"
#include "QtHostMethodCases.h"
#include "../TestDataPort.h"

#include "Data/DataPayloads.h"
#include "Host/GapHostFeature.h"
#include "GapHostDiagnostics.h"
#include "Host/Internal/FeatureRuntimePort.h"

#if defined(MVVCVTK_HAS_SURFACE_DETERMINATION)
#include "Host/SurfaceDeterminationHostFeature.h"
#endif
#include "Host/HostViewRuntimeRegistry.h"
#include "Host/Types/HostRequestTypes.h"
#include "Host/VtkAppHostSession.h"

#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCommand.h>
#include <vtkImageSlice.h>
#include <vtkPropCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkRenderer.h>
#include <vtkScalarBarActor.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <cstddef>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

class HostControlStub final : public FeatureHostControl {
public:
    std::uint64_t attachmentId = 1;
    bool rejectAttach = false;
    bool throwAfterAttach = false;
    std::uint64_t GetAttachmentId() const noexcept override { return attachmentId; }
    bool AttachInput(HostInputBinding binding) override
    {
        if (rejectAttach) return false;
        if (m_isAttached
            || binding.featureId.empty()
            || (!binding.onInput&&!binding.onAction)) {
            return false;
        }
        m_featureId = std::move(binding.featureId);
        m_isAttached = true;
        ++m_attachCount;
        if (throwAfterAttach) {
            throw std::runtime_error("Gap attach write then throw");
        }
        return true;
    }

    bool DetachInput(
        const std::string_view featureId) override
    {
        if (!m_isAttached
            || featureId != m_featureId) {
            return false;
        }
        m_featureId.clear();
        m_isAttached = false;
        ++m_detachCount;
        return true;
    }

    int GetAttachCount() const noexcept
    {
        return m_attachCount;
    }

    int GetDetachCount() const noexcept
    {
        return m_detachCount;
    }

    bool SetActiveViews(
        const std::vector<std::string>&) override
    {
        return true;
    }

    bool SetViewStatus(
        const std::vector<std::string>&,
        const std::string&) override
    {
        return true;
    }

    bool SendSceneDelta(FeatureSceneDelta delta) override
    {
        if (delta.requestId == 0 || delta.viewIds.empty()) return false;
        m_sceneDeltas.push_back(std::move(delta));
        return true;
    }

    bool SendOwnerComplete(
        std::function<void()> complete) override
    {
        if (!complete) return false;
        complete();
        return true;
    }

private:
    std::string m_featureId;
    std::vector<FeatureSceneDelta> m_sceneDeltas;
    int m_attachCount = 0;
    int m_detachCount = 0;
    bool m_isAttached = false;
};

class ViewDirectoryStub final : public FeatureViewDirectory {
public:
    std::vector<HostFeatureView> GetViews(
        const HostViewTargets&) const override
    {
        return {};
    }

    std::shared_ptr<FeatureViewService> GetFeaturePort(
        const std::string&) const override
    {
        return {};
    }

    std::shared_ptr<OverlayService> GetOverlayPort(
        const std::string&) const override
    {
        return {};
    }

    std::optional<HostInputView> GetInputView(
        const HostViewTarget&) const override
    {
        return std::nullopt;
    }
};

class ContextProbeFeature final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override
    {
        return "gap.context.probe";
    }

    bool AttachHost(const HostFeatureContext& context) override
    {
        if (!context.data) return false;
        m_data = context.data;
        return true;
    }

    bool DetachHost() override
    {
        m_data.reset();
        return true;
    }

    bool OnHostTick() override
    {
        return true;
    }

    std::shared_ptr<TrustedDataPort> m_data;
};

using DataPortStub = TestDataPort;

HostSessionConfig GetGapSessionConfig()
{
    HostRenderViewConfig primary;
    primary.id = "gap-primary";
    primary.role = HostRenderViewRole::Primary3D;
    primary.window.viewInit.viewMode =
        HostRenderMode::CompositeIsoSurface;
    primary.window.viewInit.hasIso = true;
    primary.window.viewInit.isoThreshold = 0.5;

    HostRenderViewConfig slice;
    slice.id = "gap-slice";
    slice.role = HostRenderViewRole::TopDownSlice;
    slice.window.viewInit.viewMode =
        HostRenderMode::SliceTopDown;

    HostSessionConfig config;
    config.renderViews.push_back(
        std::move(primary));
    config.renderViews.push_back(
        std::move(slice));
    return config;
}

GapHostConfig GetGapConfig()
{
    GapHostConfig config;
    config.defaultStart.targetViews.viewIds = {
        "gap-primary", "gap-slice" };
    config.defaultStart.surface.isoMode =
        GapIsoMode::AbsoluteValue;
    config.defaultStart.surface.absoluteIsoValue = 0.172;
    config.defaultStart.surface.backgroundMean = -1.617f;
    config.defaultStart.surface.materialMean = 0.453f;
    config.defaultStart.voidParams.isFilterEnabled = false;
    config.defaultStart.voidParams.minVolumeMM3 = 0.0;
    config.inputViews.viewIds = { "gap-primary" };
    config.keys.switchOverlay.keyCode = 'j';
    config.keys.exit.keySym = "Escape";
    return config;
}

GapHostRequest GetGapRequest(const GapHostAction action)
{
    GapHostRequest request;
    request.action = action;
    return request;
}

GapHostRequest GetStartRequest(
    const GapHostStartParams& params)
{
    auto request = GetGapRequest(GapHostAction::Start);
    request.start = params;
    return request;
}

bool SendReload(
    VtkAppHostSession& session,
    bool& isComplete,
    bool& isSucceeded)
{
    constexpr int side = 5;
    HostReloadRequest reload;
    reload.voxels.resize(side * side * side);
    for (int z = 0; z < side; ++z) {
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                const bool isBoundary =
                    x == 0 || x == side - 1
                    || y == 0 || y == side - 1
                    || z == 0 || z == side - 1;
                const auto index = static_cast<std::size_t>(
                    x + side * (y + side * z));
                reload.voxels[index] =
                    isBoundary ? 1.0f : 0.0f;
            }
        }
    }
    reload.geometry.dimensions = { side, side, side };
    reload.geometry.spacing = { 1.0f, 1.0f, 1.0f };
    reload.geometry.origin = { 0.0f, 0.0f, 0.0f };
    reload.metadata.identity.datasetId = "qt-host-gap-tests";
    reload.metadata.source.kind = ImageSourceKind::Memory;
    reload.metadata.source.uri = "memory://qt-host-gap-tests";

    return (session.SendRequest(
        std::move(reload),
        [&isComplete, &isSucceeded](HostResult hostResultValue) { const bool value = hostResultValue.isSucceeded;
            isSucceeded = value;
            isComplete = true;
        }).status == HostAdmissionStatus::Accepted);
}

void SendTicks(
    const HostRenderViewEndpoint& endpoint,
    const int tickCount)
{
    int timerId = GetTestTimerId(endpoint.interactor);
    if (timerId == 0) return;
    for (int tick = 0; tick < tickCount; ++tick) {
        endpoint.interactor->InvokeEvent(
            vtkCommand::TimerEvent, &timerId);
    }
}

bool GetKeyHandled(
    const HostRenderViewEndpoint& endpoint,
    const char keyCode,
    const char* keySym)
{
    endpoint.interactor->SetKeyEventInformation(
        0, 0, keyCode, 0, keySym);
    const bool isPressed =
        endpoint.interactor->InvokeEvent(
            vtkCommand::KeyPressEvent) != 0;
    const bool isReleased =
        endpoint.interactor->InvokeEvent(
            vtkCommand::KeyReleaseEvent) != 0;
    return isPressed && isReleased;
}

bool GetReloadReady(
    VtkAppHostSession& session,
    const HostRenderViewEndpoint& endpoint)
{
    bool isComplete = false;
    bool isSucceeded = false;
    const bool isSent = SendReload(
        session, isComplete, isSucceeded);
    for (int poll = 0;
        isSent && !isComplete && poll < 500;
        ++poll) {
        SendTicks(endpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    return isSent && isComplete && isSucceeded;
}

template <typename PropType>
int GetPropCount(vtkRenderer* renderer)
{
    if (!renderer) {
        return 0;
    }
    auto* props = renderer->GetViewProps();
    if (!props) {
        return 0;
    }
    int count = 0;
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        if (PropType::SafeDownCast(prop)) {
            ++count;
        }
    }
    return count;
}

bool GetFormalGapResultValid(
    const TrustedDataPort& data,
    const GapHostState& state)
{
    const auto graph = data.GetDataGraph();
    const auto labels = data.GetData(graph, state.labelMap);
    const auto voids = data.GetData(graph, state.voidTable);
    const auto mesh = data.GetData(graph, state.voidMesh);
    const auto statistics = data.GetData(graph, state.statisticsData);
    const auto result = data.GetData(graph, state.resultSet);
    const auto* voidTable = voids
        ? dynamic_cast<const RecordTablePayload*>(voids->payload.get())
        : nullptr;
    const auto* statisticsTable = statistics
        ? dynamic_cast<const RecordTablePayload*>(statistics->payload.get())
        : nullptr;
    const auto* resultSet = result
        ? dynamic_cast<const DataCollectionPayload*>(result->payload.get())
        : nullptr;
    const auto* surface=mesh?dynamic_cast<const SurfaceMeshPayload*>(mesh->payload.get()):nullptr;
    const auto regionAttribute=surface?std::find_if(surface->GetCellFields().begin(),surface->GetCellFields().end(),
        [](const auto& attribute){return attribute.name=="gap.region.id";}):std::vector<MeshField>::const_iterator{};
    if (!labels || !voidTable || !mesh || !statisticsTable || !resultSet
        || !voidTable->GetValid() || !statisticsTable->GetValid()
        || !resultSet->GetValid() || !surface || regionAttribute==surface->GetCellFields().end()
        || regionAttribute->componentCount!=1 || regionAttribute->activeRoles!=0 || regionAttribute->values.size()!=surface->GetTriangleIndices().size()/3
        || !std::all_of(regionAttribute->values.begin(),regionAttribute->values.end(),[](double id){return id>0&&id<=INT32_MAX&&std::floor(id)==id;})) {
        return false;
    }

    constexpr std::array<std::string_view, 40> voidColumns = {
        "void-id", "boundary-status", "voxel-count", "volume-mm3",
        "equivalent-diameter-mm", "radius-mm", "diameter-mm",
        "center-mm", "centroid-mm", "voxel-bbox", "seed-voxel",
        "gray-min", "gray-max", "gray-mean",
        "gray-standard-deviation", "gray-deviation", "gap-mm",
        "compactness", "surface-area-mm2", "sphericity",
        "pca-deviation", "pca-maximum-deviation-ratio",
        "pca-minimum-deviation-ratio", "projected-area-x-mm2",
        "projected-area-y-mm2", "projected-area-z-mm2",
        "projected-size-voxel", "defect-probability", "parent-voxel-count", "intersection-voxel-count",
        "parent-volume-mm3", "intersection-volume-mm3", "roi-partial", "whole-object-geometry",
        "object-row-by-id","mesh-first-point","mesh-point-count","mesh-first-triangle","mesh-triangle-count","mesh-range-valid"
    };
    const auto& columns = voidTable->GetColumns();
    const bool hasEveryVoidColumn = columns.size() == voidColumns.size()
        && std::all_of(
            voidColumns.begin(), voidColumns.end(),
            [&columns](const std::string_view name) {
                return std::any_of(
                    columns.begin(), columns.end(),
                    [name](const RecordColumn& column) {
                        return column.name == name;
                    });
            });
    const auto hasResultItem = [resultSet](
        const std::string_view role,
        const DataRevisionRef& ref) {
        return std::any_of(
            resultSet->GetItems().begin(), resultSet->GetItems().end(),
            [role, &ref](const DataCollectionEntry& item) {
                return item.role == role && item.data == ref;
            });
    };
    return hasEveryVoidColumn
        && statisticsTable->GetColumns().size() == 12
        && resultSet->GetItems().size() == 7
        && hasResultItem("labels", state.labelMap)
        && hasResultItem("void-regions", state.voidTable)
        && hasResultItem("void-surface", state.voidMesh)
        && hasResultItem("statistics", state.statisticsData);
}

} // namespace

bool GetGapCrossSessionAttachProtection()
{
    VtkAppHostSession first(GetGapSessionConfig());
    VtkAppHostSession second(GetGapSessionConfig());
    auto feature = std::make_shared<GapHostFeature>(GetGapConfig());
    if (!first.BuildSession() || !second.BuildSession()) return false;
    const bool isFirstAttached = first.AttachFeature(feature);
    const bool isSecondRejected = !second.AttachFeature(feature);
    const bool isFirstProviderKept =
        FeatureInternal::HasOtherOperationStateProviderForFeature(HostTestSupport::GetAdapter(feature), 0);
    const bool isFirstDetached = first.DetachFeature(*feature);
    const bool isProviderReleased =
        !FeatureInternal::HasOtherOperationStateProviderForFeature(HostTestSupport::GetAdapter(feature), 0);
    const bool isStopped = first.Stop() && second.Stop();
    return isFirstAttached && isSecondRejected && isFirstProviderKept
        && isFirstDetached && isProviderReleased && isStopped;
}

int GetGapFailCount()
{
    int failureCount = 0;
    const auto directHost =
        std::make_shared<HostControlStub>();
    HostFeatureContext directContext;
    directContext.views =
        std::make_shared<ViewDirectoryStub>();
    directContext.data = std::make_shared<DataPortStub>();
    directContext.host = directHost;
    GapHostFeature standaloneFeature(GetGapConfig());
    const bool isStandaloneRejected =
        !HostTestSupport::Attach(standaloneFeature, directContext);
    auto directFeature =
        std::make_shared<GapHostFeature>(
            GetGapConfig());
    auto duplicateFeature =
        std::make_shared<GapHostFeature>(
            GetGapConfig());
    const auto directInitialState =
        directFeature->GetState();
    const bool isDirectAttached =
        HostTestSupport::Attach(directFeature, directContext);
    const bool isDuplicateRejected =
        !HostTestSupport::Attach(directFeature, directContext);
    const bool isDuplicateIdRejected =
        !HostTestSupport::Attach(duplicateFeature, directContext);
    auto otherHost = std::make_shared<HostControlStub>();
    otherHost->attachmentId = 2;
    HostFeatureContext otherContext = directContext;
    otherContext.host = otherHost;
    const bool isDifferentMountRejected =
        !HostTestSupport::Attach(directFeature, otherContext)
        && directHost->GetAttachCount() == 1
        && otherHost->GetAttachCount() == 0
        && FeatureInternal::GetOperationStateProvider(HostTestSupport::GetAdapter(directFeature), 1) != nullptr;
    auto zeroHost = std::make_shared<HostControlStub>();
    zeroHost->attachmentId = 0;
    HostFeatureContext zeroContext = directContext;
    zeroContext.host = zeroHost;
    auto zeroFeature = std::make_shared<GapHostFeature>(GetGapConfig());
    const bool isZeroIdRejected =
        !HostTestSupport::Attach(zeroFeature, zeroContext)
        && zeroHost->GetAttachCount() == 0;
    auto failingHost = std::make_shared<HostControlStub>();
    failingHost->attachmentId = 3;
    failingHost->rejectAttach = true;
    HostFeatureContext failingContext = directContext;
    failingContext.host = failingHost;
    auto failingFeature = std::make_shared<GapHostFeature>(GetGapConfig());
    const bool isFreshFailureClean =
        !HostTestSupport::Attach(failingFeature, failingContext)
        && failingHost->GetAttachCount() == 0
        && FeatureInternal::GetOperationStateProvider(HostTestSupport::GetAdapter(failingFeature), 3) == nullptr;
    auto retryHost = std::make_shared<HostControlStub>();
    retryHost->attachmentId = 4;
    HostFeatureContext retryContext = directContext;
    retryContext.host = retryHost;
    const bool isFreshRetryAccepted =
        HostTestSupport::Attach(failingFeature, retryContext)
        && retryHost->GetAttachCount() == 1;
    (void)HostTestSupport::Detach(failingFeature);
    auto throwingHost = std::make_shared<HostControlStub>();
    throwingHost->attachmentId = 5;
    throwingHost->throwAfterAttach = true;
    HostFeatureContext throwingContext = directContext;
    throwingContext.host = throwingHost;
    auto throwingFeature = std::make_shared<GapHostFeature>(GetGapConfig());
    const bool isWriteThenThrowClean = !HostTestSupport::Attach(throwingFeature, throwingContext)
        && throwingHost->GetAttachCount() == 1
        && throwingHost->GetDetachCount() == 1;
    const bool isDirectDetached =
        HostTestSupport::Detach(directFeature);
    const bool isProviderReleased =
        FeatureInternal::GetOperationStateProvider(HostTestSupport::GetAdapter(directFeature), 1) == nullptr;
    const auto directDetachedState =
        directFeature->GetState();
    failureCount += GetCaseResult(
        directInitialState.analysisState
                == GapAnalysisState::Idle
            && !directInitialState.isViewActive
            && isStandaloneRejected
            && isDirectAttached
            && isDuplicateRejected
            && isDuplicateIdRejected
            && isDifferentMountRejected
            && isZeroIdRejected
            && isFreshFailureClean
            && isFreshRetryAccepted
            && isWriteThenThrowClean
            && isDirectDetached
            && isProviderReleased
            && directDetachedState.analysisState
                == GapAnalysisState::Idle
            && directDetachedState.statistics.objectVoxelCount == 0
            && directHost->GetAttachCount() == 1
            && directHost->GetDetachCount() == 1,
        "Gap attachment requires shared ownership and preserves one input binding") ? 0 : 1;

    VtkAppHostSession session(GetGapSessionConfig());
    auto feature = std::make_shared<GapHostFeature>(
        GetGapConfig());
    const auto start = GetGapConfig().defaultStart;
    int unattachedCallbackCount = 0;
    const bool isUnattachedRejected =
        !(feature->SendRequest(
            GetStartRequest(start),
            [&unattachedCallbackCount](GapHostResult) {
                ++unattachedCallbackCount;
            }).status == GapAdmissionStatus::Accepted);
    const auto beforeUseCount = feature.use_count();
    const bool isBuilt = session.BuildSession();
    auto contextProbe = std::make_shared<ContextProbeFeature>();
    const bool isProbeAttached =
        isBuilt && session.AttachFeature(contextProbe);
    const bool isAttached =
        isProbeAttached && session.AttachFeature(feature);
    const bool isInputAttached = bool(session.GetInteractionController());
    const auto* endpoint = session.GetPrimaryEndpoint();
    const auto* sliceEndpoint =
        session.GetRenderViewEndpoint("gap-slice");
    if (!isBuilt || !isAttached || !isInputAttached
        || !contextProbe->m_data
        || !endpoint
        || !endpoint->renderer
        || !endpoint->interactor
        || !endpoint->renderWindow
        || !sliceEndpoint
        || !sliceEndpoint->renderer) {
        GetCaseResult(
            false,
            "Gap fixture builds the public Session/Feature chain");
        return 1;
    }
    endpoint->renderWindow->SetOffScreenRendering(1);
    endpoint->renderWindow->SetSize(160, 160);

    HostInternal::TimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView = {
        "gap-primary", false,
        HostRenderViewRole::Primary3D };
    const bool isTimerAttached =
        HostInternal::SetSessionTimer(session, timer);
    const bool isStarted = isTimerAttached && HostInternal::ActivateSession(session);
    const bool isReloadReady =
        GetReloadReady(session, *endpoint);
    const auto primaryBasePropCount =
        endpoint->renderer->GetViewProps()->GetNumberOfItems();
    const auto sliceBasePropCount =
        sliceEndpoint->renderer->GetViewProps()->GetNumberOfItems();
    const int primaryBaseActorCount =
        GetPropCount<vtkActor>(endpoint->renderer);
    const int sliceBaseImageCount =
        GetPropCount<vtkImageSlice>(sliceEndpoint->renderer);
    failureCount += GetCaseResult(
        isTimerAttached
            && isStarted
            && isReloadReady
            && isUnattachedRejected
            && unattachedCallbackCount == 0
            && feature.use_count() == beforeUseCount + 1,
        "Session owns the attached Gap Feature and publishes input") ? 0 : 1;

    const auto exportPath = std::filesystem::temp_directory_path()
        / ("gap-host-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt");
    auto exportRequest = GetGapRequest(GapHostAction::Export);
    exportRequest.outputPath = exportPath.string();
    const auto getExportBytes = [&]() {
        std::ifstream stream(exportPath, std::ios::binary);
        return std::string{ std::istreambuf_iterator<char>(stream), {} };
    };

    GapHostStartParams missingTarget =
        GetGapConfig().defaultStart;
    missingTarget.targetViews = {};
    int invalidStartCallbackCount = 0;
    const bool isStrict =
        !(feature->SendRequest(GetGapRequest(
            GapHostAction::None)).status == GapAdmissionStatus::Accepted)
        && !(feature->SendRequest(GetGapRequest(
            GapHostAction::Start)).status == GapAdmissionStatus::Accepted)
        && !(feature->SendRequest(
            GetStartRequest(missingTarget),
            [&invalidStartCallbackCount](GapHostResult) {
                ++invalidStartCallbackCount;
            }).status == GapAdmissionStatus::Accepted)
        && !(feature->SendRequest(GetGapRequest(
            GapHostAction::Overlay)).status == GapAdmissionStatus::Accepted)
        && !(feature->SendRequest(GetGapRequest(
            GapHostAction::Exit)).status == GapAdmissionStatus::Accepted)
        && !(feature->SendRequest(
            GetGapRequest(GapHostAction::Overlay),
            [](GapHostResult) {}).status == GapAdmissionStatus::Accepted);
    bool isWrongThreadAccepted = true;
    int wrongThreadCallbackCount = 0;
    std::thread wrongThread([&] {
        isWrongThreadAccepted = (feature->SendRequest(
            GetStartRequest(start),
            [&wrongThreadCallbackCount](GapHostResult) {
                ++wrongThreadCallbackCount;
            }).status == GapAdmissionStatus::Accepted);
    });
    wrongThread.join();
    failureCount += GetCaseResult(
        isStrict
            && invalidStartCallbackCount == 0
            && !isWrongThreadAccepted
            && wrongThreadCallbackCount == 0
            && feature->GetState().analysisState
                == GapAnalysisState::Idle,
        "Gap request fields, callback actions and owner thread stay strict") ? 0 : 1;
    // 首次 Hotkey Start 前状态确为 Idle：Export 必须拒导且不得创建文件。
    failureCount += GetCaseResult(feature->SendRequest(exportRequest).status
                != GapAdmissionStatus::Accepted
            && !std::filesystem::exists(exportPath),
        "Gap Export rejects an idle feature without creating a file") ? 0 : 1;

    const bool isHotkeyStartHandled =
        GetKeyHandled(*endpoint, 'j', "j");
    for (int poll = 0;
        feature->GetState().analysisState
                != GapAnalysisState::Succeeded
            && poll < 500;
        ++poll) {
        SendTicks(*endpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    SendTicks(*endpoint, 1);
    const auto hotkeyStartState = feature->GetState();
    const bool hasFormalGapResult = GetFormalGapResultValid(
        *contextProbe->m_data, hotkeyStartState);
    const auto hotkeyPrimaryPropCount =
        endpoint->renderer->GetViewProps()->GetNumberOfItems();
    const auto hotkeySlicePropCount =
        sliceEndpoint->renderer->GetViewProps()->GetNumberOfItems();
    const int hotkeyPrimaryActorCount =
        GetPropCount<vtkActor>(endpoint->renderer);
    const int hotkeySliceImageCount =
        GetPropCount<vtkImageSlice>(sliceEndpoint->renderer);
    const auto hotkeyMaps = session.GetLabelMapDescriptors();
    const auto hotkeyMap=std::find_if(hotkeyMaps.begin(),hotkeyMaps.end(),[](const auto& map){return map.id=="GapAnalysis.labels";});
    LabelMapReadRequest hotkeyReadRequest;
    hotkeyReadRequest.id = "GapAnalysis.labels";
    const auto hotkeyRead = session.GetLabelMapReadResult(
        hotkeyReadRequest);
    {
        const auto reader=feature->GetResultReader(hotkeyStartState.resultSet);
        const auto page=reader?reader->GetObjects(0,1):GapObjectPage{};
        const auto select=[&](DataRevisionRef ref,std::optional<std::int32_t> object,bool isolated=false){
            GapHostRequest request;request.action=GapHostAction::SelectObject;request.selection=GapObjectSelection{ref,object,isolated};
            return feature->SendRequest(std::move(request)).status==GapAdmissionStatus::Accepted;
        };
        const auto mode=[&](bool enabled){GapHostRequest request;request.action=GapHostAction::SetObjectPicking;request.isObjectPickingEnabled=enabled;
            return feature->SendRequest(std::move(request)).status==GapAdmissionStatus::Accepted;};
        const auto click=[&](int x,int y,bool ctrl){
            SendTicks(*endpoint,1);endpoint->renderWindow->Render();
            endpoint->interactor->SetEventInformation(x,y,ctrl?1:0,0);
            const bool handled=endpoint->interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent)!=0;
            endpoint->interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);SendTicks(*endpoint,1);return handled;
        };
        bool valid=page.error==GapReadError::None&&!page.objects.empty();
        if(valid) {
            const auto object=page.objects.front();const auto graph=contextProbe->m_data->GetDataGraph().commitId;
            valid=select(hotkeyStartState.resultSet,object.id,true)&&feature->GetState().selectedObject==object.id
                &&feature->GetState().isSelectionIsolated&&contextProbe->m_data->GetDataGraph().commitId==graph
                &&!select(hotkeyStartState.resultSet,0)&&!select(hotkeyStartState.resultSet,INT32_MAX)
                &&select(hotkeyStartState.resultSet,{})&&mode(true);
            endpoint->renderer->ResetCamera();
            for(int poll=0;poll<500;++poll){endpoint->renderWindow->Render();SendTicks(*endpoint,1);
                if(feature->GetState().isDisplayComplete)break;std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            const auto& b=object.boundsModel;
            endpoint->renderer->SetWorldPoint((b[0]+b[1])*.5,(b[2]+b[3])*.5,(b[4]+b[5])*.5,1);endpoint->renderer->WorldToDisplay();
            double display[3];endpoint->renderer->GetDisplayPoint(display);const auto x=static_cast<int>(std::lround(display[0])),y=static_cast<int>(std::lround(display[1]));
            click(x,y,false);
            valid=valid&&!feature->GetState().selectedObject&&click(x,y,true)&&feature->GetState().selectedObject==object.id;
            valid=valid&&select(hotkeyStartState.resultSet,{})&&click(-100,-100,true)&&!feature->GetState().selectedObject;
#if defined(MVVCVTK_HAS_SURFACE_DETERMINATION)
            auto surface=std::make_shared<SurfaceDeterminationHostFeature>();
            bool completed=false;SurfaceDeterminationStartParams params;params.targetViews.viewIds={"gap-primary","gap-slice"};params.initialIsoValue=.5;
            const bool attached=session.AttachFeature(surface);
            const bool started=attached&&surface->SendRequest(SurfaceStartRequest{params},[&](auto){completed=true;}).status==SurfaceAdmissionStatus::Accepted;
            for(int poll=0;started&&!completed&&poll<2000;++poll){SendTicks(*endpoint,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            const auto snapshot=surface->GetSurfaceSnapshot();
            bool routed=completed&&snapshot&&snapshot->objects&&!snapshot->objects->empty();
            if(routed) {
                const auto clearSurface=[&]{return surface->SendRequest(SurfaceObjectSelectionRequest{snapshot->dataRevision,{},false}).status==SurfaceAdmissionStatus::Accepted;};
                routed=surface->SendRequest(SurfaceObjectPickModeRequest{true}).status==SurfaceAdmissionStatus::Accepted;
                endpoint->renderer->ResetCamera();
                for(int poll=0;poll<500;++poll){endpoint->renderWindow->Render();SendTicks(*endpoint,1);
                    if(surface->GetState().isDisplayComplete&&feature->GetState().isDisplayComplete)break;std::this_thread::sleep_for(std::chrono::milliseconds(1));}
                // 两个 Feature 同时显示且都请求拾取时，仅当前 owner 接收 Ctrl 点击。
                routed=routed&&click(80,80,true)&&surface->GetState().selectedObject.has_value()&&!feature->GetState().selectedObject;
                routed=routed&&clearSurface()&&mode(true)&&click(80,80,true)&&feature->GetState().selectedObject==object.id&&!surface->GetState().selectedObject;
                routed=routed&&mode(false)&&select(hotkeyStartState.resultSet,{})&&clearSurface();
                click(80,80,true);routed=routed&&!feature->GetState().selectedObject&&!surface->GetState().selectedObject;
            }
            valid=valid&&started&&routed;
            if(attached)valid=session.DetachFeature(*surface)&&valid;
#endif
            valid=mode(false)&&select(hotkeyStartState.resultSet,{})&&valid;
            valid=valid&&contextProbe->m_data->GetData(contextProbe->m_data->GetDataGraph(),hotkeyStartState.resultSet)
                &&reader->GetObjects(0,1).objects.front().id==object.id;
        }
        failureCount+=GetCaseResult(valid,"Native object selection keeps formal IDs and routes Ctrl clicks only to the active Feature owner")?0:1;
    }
    const bool isExitKeyHandled =
        GetKeyHandled(*endpoint, 0, "Escape");
    for (int poll = 0;
        GapInternal::GetHostDiagnostics(*feature).isExitPending
            && poll < 500;
        ++poll) {
        SendTicks(*endpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    SendTicks(*endpoint, 1);
    const auto hotkeyExitState = feature->GetState();
    const auto hotkeyExitDiagnostics = GapInternal::GetHostDiagnostics(*feature);
    const auto hotkeyExitPrimaryPropCount =
        endpoint->renderer->GetViewProps()->GetNumberOfItems();
    const auto hotkeyExitSlicePropCount =
        sliceEndpoint->renderer->GetViewProps()->GetNumberOfItems();
    const int hotkeyExitPrimaryActorCount =
        GetPropCount<vtkActor>(endpoint->renderer);
    const int hotkeyExitSliceImageCount =
        GetPropCount<vtkImageSlice>(sliceEndpoint->renderer);
    bool isHotkeyResultValid = true;
    const auto checkHotkeyResult = [&](const char* condition, const auto& actual, const auto& expected) {
        const bool isExpected = actual == expected;
        std::cout << (isExpected ? "PASS: " : "FAIL: ") << "Gap " << condition
            << " | actual=" << actual << " | expected=" << expected << '\n';
        isHotkeyResultValid = isExpected && isHotkeyResultValid;
    };
    checkHotkeyResult("Start key handled", isHotkeyStartHandled, true);
    checkHotkeyResult("Start analysis state", static_cast<int>(hotkeyStartState.analysisState),
        static_cast<int>(GapAnalysisState::Succeeded));
    checkHotkeyResult("Start view active", hotkeyStartState.isViewActive, true);
    checkHotkeyResult("formal result valid", hasFormalGapResult, true);
    // 已删除精确几何准备文字；主视图保留网格、图例，切片保留标签、图例、轮廓。
    checkHotkeyResult("Start primary props", hotkeyPrimaryPropCount, primaryBasePropCount + 2);
    checkHotkeyResult("Start slice props", hotkeySlicePropCount, sliceBasePropCount + 3);
    checkHotkeyResult("Start primary actors", hotkeyPrimaryActorCount, primaryBaseActorCount + 1);
    checkHotkeyResult("Start slice images", hotkeySliceImageCount, sliceBaseImageCount + 1);
    checkHotkeyResult("Exit primary scalar bars", GetPropCount<vtkScalarBarActor>(endpoint->renderer), 0);
    checkHotkeyResult("Start label descriptors", hotkeyMaps.size(), std::size_t{2});
    checkHotkeyResult("Start Gap label descriptor present", hotkeyMap != hotkeyMaps.end(), true);
    if (hotkeyMap != hotkeyMaps.end()) {
        checkHotkeyResult("label id", hotkeyMap->id, "GapAnalysis.labels");
        checkHotkeyResult("label producer", hotkeyMap->producerFeatureId, "GapAnalysis");
        checkHotkeyResult("label dataset", hotkeyMap->datasetId, "qt-host-gap-tests");
        checkHotkeyResult("label value type", static_cast<int>(hotkeyMap->valueType),
            static_cast<int>(ImageValueType::Int32));
        checkHotkeyResult("label voxel count", hotkeyMap->voxelCount, std::size_t{125});
    }
    checkHotkeyResult("label read error", static_cast<int>(hotkeyRead.error),
        static_cast<int>(LabelMapError::None));
    checkHotkeyResult("label read state present", bool(hotkeyRead.state), true);
    if (hotkeyRead.state) {
        checkHotkeyResult("label read values present", bool(hotkeyRead.state->values), true);
        if (hotkeyRead.state->values) {
            checkHotkeyResult("label read bytes", hotkeyRead.state->values->size(), 125 * sizeof(std::int32_t));
        }
    }
    checkHotkeyResult("Exit key handled", isExitKeyHandled, true);
    checkHotkeyResult("Exit analysis state", static_cast<int>(hotkeyExitState.analysisState),
        static_cast<int>(GapAnalysisState::Succeeded));
    checkHotkeyResult("Exit commit preserved", hotkeyExitState.commitId == hotkeyStartState.commitId, true);
    checkHotkeyResult("Exit source revision preserved", hotkeyExitState.sourceRevision == hotkeyStartState.sourceRevision, true);
    checkHotkeyResult("Exit label map preserved", hotkeyExitState.labelMap == hotkeyStartState.labelMap, true);
    checkHotkeyResult("Exit void table preserved", hotkeyExitState.voidTable == hotkeyStartState.voidTable, true);
    checkHotkeyResult("Exit void mesh preserved", hotkeyExitState.voidMesh == hotkeyStartState.voidMesh, true);
    checkHotkeyResult("Exit statistics preserved", hotkeyExitState.statisticsData == hotkeyStartState.statisticsData, true);
    checkHotkeyResult("Exit result set preserved", hotkeyExitState.resultSet == hotkeyStartState.resultSet, true);
    checkHotkeyResult("Exit view active", hotkeyExitState.isViewActive, false);
    checkHotkeyResult("Exit pending", hotkeyExitDiagnostics.isExitPending, false);
    checkHotkeyResult("Exit primary props", hotkeyExitPrimaryPropCount, primaryBasePropCount);
    checkHotkeyResult("Exit slice props", hotkeyExitSlicePropCount, sliceBasePropCount);
    checkHotkeyResult("Exit primary actors", hotkeyExitPrimaryActorCount, primaryBaseActorCount);
    checkHotkeyResult("Exit slice images", hotkeyExitSliceImageCount, sliceBaseImageCount);
    checkHotkeyResult("Exit label descriptors", session.GetLabelMapDescriptors().size(), std::size_t{0});
    failureCount += GetCaseResult(isHotkeyResultValid,
        "Gap Start reuses one result in mesh and slice views, then Exit removes both") ? 0 : 1;

    // Exit 只结束展示，不销毁正式结果；此时 Export 应成功并写出非空 CSV。
    const bool isExitExportAccepted =
        feature->SendRequest(exportRequest).status == GapAdmissionStatus::Accepted;
    const bool hasExitExportFile = isExitExportAccepted
        && std::filesystem::exists(exportPath);
    const std::string exitExportBytes =
        hasExitExportFile ? getExportBytes() : std::string{};
    failureCount += GetCaseResult(
        !hotkeyExitState.isViewActive
            && hotkeyExitState.analysisState == GapAnalysisState::Succeeded
            && isExitExportAccepted
            && !exitExportBytes.empty(),
        "Exited Gap view keeps the published result exportable") ? 0 : 1;
    std::filesystem::remove(exportPath);

    int firstCompleteCount = 0;
    bool isFirstSucceeded = false;
    const auto ownerThread = std::this_thread::get_id();
    std::thread::id callbackThread;
    const bool isFirstAccepted =
        (feature->SendRequest(
            GetStartRequest(start),
            [&firstCompleteCount, &isFirstSucceeded,
                &callbackThread](
                GapHostResult result) {
                ++firstCompleteCount;
                isFirstSucceeded = result.status
                        == GapResultStatus::Succeeded
                    || result.status
                        == GapResultStatus::SucceededWithDisplayFailure;
                callbackThread = std::this_thread::get_id();
            }).status == GapAdmissionStatus::Accepted);
    // 分析请求进行中 Export 必须返回 Busy，且不能创建目标文件。
    const bool isExportBusy =
        feature->SendRequest(exportRequest).status == GapAdmissionStatus::Busy
        && !std::filesystem::exists(exportPath);
    const auto acceptedState = feature->GetState();
    const auto acceptedDiagnostics = GapInternal::GetHostDiagnostics(*feature);
    const auto acceptedOperations = FeatureInternal::GetOperationStates(HostTestSupport::GetAdapter(feature));
    bool hasRejectedCallback = false;
    const bool isSecondRejected =
        !(feature->SendRequest(
            GetStartRequest(start),
            [&hasRejectedCallback](GapHostResult) {
                hasRejectedCallback = true;
            }).status == GapAdmissionStatus::Accepted);
    for (int poll = 0;
        isFirstAccepted
            && firstCompleteCount == 0
            && poll < 500;
        ++poll) {
        SendTicks(*endpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    failureCount += GetCaseResult(
        isFirstAccepted
            && acceptedState.analysisState
                != GapAnalysisState::Idle
            && acceptedState.isViewActive
            && !acceptedDiagnostics.isExitPending
            && isSecondRejected
            && isExportBusy,
        "Accepted Gap Start keeps its view when a second Start is rejected") ? 0 : 1;
    failureCount += GetCaseResult(
        firstCompleteCount == 1
            && isFirstSucceeded
            && callbackThread != std::thread::id{}
            && callbackThread == ownerThread
            && !hasRejectedCallback,
        "Gap Start callback runs once on the owner thread") ? 0 : 1;
    const auto gapOperations = FeatureInternal::GetOperationStates(HostTestSupport::GetAdapter(feature));
    const auto gapSnapshot = HostInternal::GetSessionSnapshot(session);
    failureCount += GetCaseResult(acceptedOperations.size() == 1 && gapOperations.size() == 1
        && gapOperations.front().operation == acceptedOperations.front().operation
        && gapOperations.front().status == HostInternal::FeatureRunStatus::Succeeded
        && gapOperations.front().stateRevision > acceptedOperations.front().stateRevision
        && gapOperations.front().inputs.size() == 1 && gapOperations.front().outputs.size() == 8
        && gapSnapshot && std::any_of(gapSnapshot->scenes.begin(), gapSnapshot->scenes.end(),
            [&](const auto& scene) { return std::any_of(scene.scene.displays.begin(), scene.scene.displays.end(),
                [&](const auto& display) { return display.operation == gapOperations.front().operation
                    && display.data == feature->GetState().resultSet; }); }),
        "Gap snapshot joins worker outcome, published result set and actual displays") ? 0 : 1;
    failureCount += GetCaseResult(
        feature->GetState().statistics.voidVoxelCount > 0
            && feature->GetState().statistics.objectVoxelCount
                + feature->GetState().statistics.voidVoxelCount == 125
            && feature->GetState().analysisState
                == GapAnalysisState::Succeeded
            && session.GetLabelMapDescriptors().size() == 2,
        "Rejected Gap Start preserves the accepted analysis result") ? 0 : 1;

    bool exportCallback = false;
    auto invalidExport = exportRequest;
    invalidExport.start = start;
    bool wrongThreadExport = true;
    std::thread exportThread([&] {
        wrongThreadExport = feature->SendRequest(exportRequest).status
            == GapAdmissionStatus::Accepted;
    });
    exportThread.join();
    const bool isFirstExportAccepted =
        feature->SendRequest(exportRequest).status == GapAdmissionStatus::Accepted;
    const bool hasFirstExport = isFirstExportAccepted
        && std::filesystem::exists(exportPath);
    const std::string firstExportBytes =
        hasFirstExport ? getExportBytes() : std::string{};
    const bool isRepeatedExportAccepted = hasFirstExport
        && feature->SendRequest(exportRequest).status == GapAdmissionStatus::Accepted;
    const bool isRepeatedExportSame = isRepeatedExportAccepted
        && getExportBytes() == firstExportBytes;
    failureCount += GetCaseResult(
        !wrongThreadExport
            && feature->SendRequest(invalidExport).status
                != GapAdmissionStatus::Accepted
            && feature->SendRequest(exportRequest, [&](GapHostResult) {
                exportCallback = true;
            }).status != GapAdmissionStatus::Accepted
            && !exportCallback
            && isFirstExportAccepted
            && !firstExportBytes.empty()
            && isRepeatedExportAccepted
            && isRepeatedExportSame
            && feature->GetState().analysisState == GapAnalysisState::Succeeded,
        "Gap Export reaches the DefX writer and rejects mixed fields, callbacks and wrong threads") ? 0 : 1;

    endpoint->interactor->SetKeyEventInformation(
        0, 0, 'j', 0, "j");
    const bool isOverlayKeyHandled =
        endpoint->interactor->InvokeEvent(
            vtkCommand::KeyPressEvent) != 0;
    const bool isOverlayReleaseHandled =
        endpoint->interactor->InvokeEvent(
            vtkCommand::KeyReleaseEvent) != 0;
    const bool isOverlaySwitched =
        (feature->SendRequest(GetGapRequest(
            GapHostAction::Overlay)).status == GapAdmissionStatus::Accepted);
    failureCount += GetCaseResult(
        isOverlayKeyHandled
            && isOverlayReleaseHandled
            && isOverlaySwitched
            && session.GetLabelMapDescriptors().size() == 2,
        "Gap 热键与显式请求必须进入同一 Feature 动作链") ? 0 : 1;

    const auto gapBinding = contextProbe->m_data->GetDataBinding(
        contextProbe->m_data->GetDataGraph(), "analysis.gaps.active");
    const auto setGapBinding = [&](std::optional<DataRevisionRef> target) {
        const auto current = contextProbe->m_data->GetDataBinding(
            contextProbe->m_data->GetDataGraph(), "analysis.gaps.active");
        if (!current) return false;
        DataTransaction transaction;
        transaction.bindings.push_back({ current->name, current->revision, true, current->target, target });
        return contextProbe->m_data->SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded;
    };
    GapHostRequest enablePicking;enablePicking.action=GapHostAction::SetObjectPicking;enablePicking.isObjectPickingEnabled=true;
    const bool wasPicking=feature->SendRequest(enablePicking).status==GapAdmissionStatus::Accepted;
    const bool hasExternalAba = gapBinding && setGapBinding({}) && setGapBinding(gapBinding->target);
    const auto externalCommit = contextProbe->m_data->GetDataGraph().commitId;
    SendTicks(*endpoint, 3);
    const auto reboundState = feature->GetState();
    failureCount += GetCaseResult(hasExternalAba&&wasPicking&&!reboundState.isObjectPickingEnabled
            && reboundState.analysisState == GapAnalysisState::Stale && !reboundState.isViewActive
            && contextProbe->m_data->GetDataGraph().commitId == externalCommit
            && contextProbe->m_data->GetData(contextProbe->m_data->GetDataGraph(), reboundState.resultSet)
            && feature->SendRequest(exportRequest).status != GapAdmissionStatus::Accepted,
        "Gap result binding ABA retires display without clearing external binding/history") ? 0 : 1;
    failureCount += GetCaseResult(setGapBinding({}), "External owner can clear the retired Gap role") ? 0 : 1;

    const bool isNextReloadReady =
        GetReloadReady(session, *endpoint);
    failureCount += GetCaseResult(feature->SendRequest(exportRequest).status
            != GapAdmissionStatus::Accepted,
        "Gap Export rejects a replaced input before display tick cleanup") ? 0 : 1;
    SendTicks(*endpoint, 2);
    const auto staleState = feature->GetState();
    failureCount += GetCaseResult(feature->SendRequest(exportRequest).status
            != GapAdmissionStatus::Accepted,
        "Reloaded input invalidates Gap export") ? 0 : 1;
    std::filesystem::remove(exportPath);
    const auto staleDiagnostics = GapInternal::GetHostDiagnostics(*feature);
    const bool isStaleOverlayRejected =
        !(feature->SendRequest(GetGapRequest(
            GapHostAction::Overlay)).status == GapAdmissionStatus::Accepted);
    failureCount += GetCaseResult(
        isNextReloadReady
            && isStaleOverlayRejected
            && staleState.analysisState == GapAnalysisState::Stale
            && staleState.statistics.objectVoxelCount > 0
            && !staleState.isViewActive
            && !staleDiagnostics.isExitPending
            && session.GetLabelMapDescriptors().empty(),
        "Primary Binding change exits the stale Gap view without deleting history") ? 0 : 1;

    const auto detachGap = [&](const GapHostFeature& gap) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        do {
            if (session.DetachFeature(gap)) return true;
            SendTicks(*endpoint, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const bool isFirstDetached = detachGap(*feature);
    auto pendingFeature =
        std::make_shared<GapHostFeature>(
            GetGapConfig());
    const auto pendingUseCount =
        pendingFeature.use_count();
    const bool isPendingAttached =
        session.AttachFeature(pendingFeature);
    int detachedCallbackCount = 0;
    bool isDetachedCallbackSucceeded = true;
    const bool isPendingAccepted =
        (pendingFeature->SendRequest(
            GetStartRequest(start),
            [&detachedCallbackCount,
                &isDetachedCallbackSucceeded](const GapHostResult& result) {
                ++detachedCallbackCount;
                isDetachedCallbackSucceeded = result.status == GapResultStatus::Succeeded;
            }).status == GapAdmissionStatus::Accepted);
    const bool isDetached = detachGap(*pendingFeature);
    const auto detachedState = pendingFeature->GetState();
    const auto detachedDiagnostics = GapInternal::GetHostDiagnostics(*pendingFeature);
    SendTicks(*endpoint, 2);
    int detachedSendCount = 0;
    const bool isDetachedRequestRejected =
        !(pendingFeature->SendRequest(
            GetStartRequest(start),
            [&detachedSendCount](GapHostResult) {
                ++detachedSendCount;
            }).status == GapAdmissionStatus::Accepted);
    failureCount += GetCaseResult(
        isFirstDetached
            && isPendingAttached
            && isPendingAccepted,
        "Gap accepts a pending request before detach") ? 0 : 1;
    failureCount += GetCaseResult(
        isDetached
            && isDetachedRequestRejected
            && detachedSendCount == 0
            && detachedState.analysisState
                == GapAnalysisState::Idle
            && detachedState.statistics.objectVoxelCount == 0
            && !detachedState.isViewActive
            && !detachedDiagnostics.isExitPending,
        "Gap detach succeeds on the Session owner thread") ? 0 : 1;
    failureCount += GetCaseResult(
        pendingFeature.use_count() == pendingUseCount,
        "Gap detach keeps the upper owner alive") ? 0 : 1;
    failureCount += GetCaseResult(
        detachedCallbackCount == 1
            && !isDetachedCallbackSucceeded,
        "Gap detach cancels an accepted callback exactly once") ? 0 : 1;
    auto abaFeature = std::make_shared<GapHostFeature>(GetGapConfig());
    int abaCount = 0;
    std::optional<GapHostResult> abaResult;
    const bool isAbaStarted = session.AttachFeature(abaFeature)
        && (abaFeature->SendRequest(GetStartRequest(start), [&](GapHostResult result) {
            abaResult = std::move(result); ++abaCount;
        }).status == GapAdmissionStatus::Accepted);
    // 可退役输入的旧 Feature 结果在 detach 后已退役；用仍存活的修订制造真实 binding ABA。
    const auto liveSource = contextProbe->m_data->GetPrimaryImage();
    const bool hasRequestAba = isAbaStarted && liveSource && liveSource->data
        && setGapBinding(liveSource->data->self) && setGapBinding({});
    const auto abaCommit = contextProbe->m_data->GetDataGraph().commitId;
    for (int poll = 0; abaCount == 0 && poll < 500; ++poll) {
        SendTicks(*endpoint, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    SendTicks(*endpoint, 2);
    failureCount += GetCaseResult(hasRequestAba && abaCount == 1 && abaResult
            && abaResult->status == GapResultStatus::Failed
            && contextProbe->m_data->GetDataGraph().commitId == abaCommit,
        "Gap in-flight result binding ABA rejects publication and completes once") ? 0 : 1;
    failureCount += GetCaseResult(detachGap(*abaFeature), "Gap ABA fixture detaches") ? 0 : 1;
    failureCount += GetCaseResult(GetGapCrossSessionAttachProtection(),
        "A/B session conflict keeps the first mount and rejects the second") ? 0 : 1;
    return failureCount;
}
