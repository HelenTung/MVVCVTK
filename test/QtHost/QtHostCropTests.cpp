#include "../TestTimer.h"
#include "Host/Internal/HostTimerControl.h"
#include "Host/Internal/SdkFeatureTestAccess.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Host/Internal/HostSessionAccess.h"
// 测试用途：验证宿主会话的正交裁剪请求、状态、结果发布和视图集成。
#include "QtHostMethodCases.h"
#include "../TestDataPort.h"

#include "AppState.h"
#include "AppStateEvents.h"
#include "App/Services/FeatureViewService.h"
#include "DataManager.h"
#include "Data/DataPayloads.h"
#include "Host/CropHostFeature.h"
#include "Interaction/CropPreviewInternal.h"
#include "Interaction/InteractionControllerAccess.h"
#include "Interaction/Internal/InteractionRoutingTypes.h"
#ifdef MVVCVTK_HAS_PART_SEGMENTATION
#include "Host/PartSegmentationHostFeature.h"
#endif
#ifdef MVVCVTK_HAS_SURFACE_DETERMINATION
#include "Host/SurfaceDeterminationHostFeature.h"
#endif
#ifdef MVVCVTK_HAS_GAP_ANALYSIS
#include "Host/GapHostFeature.h"
#include "GapHostDiagnostics.h"
#endif
#ifdef MVVCVTK_HAS_PART_SEGMENTATION
#include "Host/PartSegmentationHostFeature.h"
#endif
#include "Host/HostCoreServices.h"
#include "Host/HostFeature.h"
#include "Host/FeatureModelTransformPort.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/HostViewRuntimeRegistry.h"
#include "Host/Types/HostRequestTypes.h"
#include "Host/VtkAppHostSession.h"
#include "Render/Contracts/OverlayService.h"
#include "VolumeTypes.h"

#include <vtkActor.h>
#include <vtkActorCollection.h>
#include <vtkCommand.h>
#include <vtkCubeSource.h>
#include <vtkGPUVolumeRayCastMapper.h>
#include <vtkImageData.h>
#include <vtkMapper.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkDataArray.h>
#include <vtkPolyData.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>
#include <vtkVolume.h>
#include <vtkVolumeCollection.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <sstream>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <iostream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr std::string_view cropInputBinding =
    "feature.crop.input";

// 显式控制 Feature 完成阶段，保证异步 Reload 的 CAS 先于 Crop 提交。
class CropTickGate final : public HostFeature {
public:
    explicit CropTickGate(std::shared_ptr<CropHostFeature> feature)
        : m_feature(std::move(feature)) {}
    std::string_view GetFeatureId() const noexcept override
    { return m_feature->GetFeatureId(); }
    FeatureDataContract GetDataContract() const override
    { return HostTestSupport::GetDataContract(m_feature); }
    bool AttachHost(const HostFeatureContext& context) override
    { return HostTestSupport::Attach(m_feature, context); }
    bool DetachHost() override { return HostTestSupport::Detach(m_feature); }
    bool OnHostTick() override { return isPaused || HostTestSupport::Tick(m_feature); }
    bool isPaused = false;
private:
    std::shared_ptr<CropHostFeature> m_feature;
};
ImageMetadata GetCropTestMetadata()
{
    ImageMetadata metadata;
    metadata.identity.datasetId = "qt-host-crop-dataset";
    metadata.source.kind = ImageSourceKind::Memory;
    metadata.source.uri = "memory://qt-host-crop-dataset";
    return metadata;
}

class ContextProbeFeature final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override
    {
        return "crop.context.probe";
    }

    bool AttachHost(
        const HostFeatureContext& context) override
    {
        if (!context.views || !context.data) {
            return false;
        }
        m_views = context.views;
        m_data = context.data;
        m_transform = std::dynamic_pointer_cast<FeatureModelTransformPort>(context.host);
        return true;
    }

    bool DetachHost() override
    {
        m_views.reset();
        m_data.reset();
        m_transform.reset();
        return true;
    }

    bool OnHostTick() override
    {
        return true;
    }

    std::shared_ptr<FeatureViewService> GetViewService(
        const std::string& viewId) const
    {
        return m_views && !viewId.empty()
            ? m_views->GetFeaturePort(viewId)
            : nullptr;
    }

    std::shared_ptr<OverlayService> GetViewOverlay(
        const std::string& viewId) const
    {
        return m_views && !viewId.empty()
            ? m_views->GetOverlayPort(viewId)
            : nullptr;
    }

    std::shared_ptr<FeatureViewDirectory> m_views;
    std::shared_ptr<TrustedDataPort> m_data;
    std::shared_ptr<FeatureModelTransformPort> m_transform;
};

class OrdinaryCancelActionProbe final : public HostFeature {
public:
    static constexpr std::string_view actionId = "internal.interaction.cancel-pending";
    std::string_view GetFeatureId() const noexcept override { return "crop.test.ordinary-action"; }
    bool AttachHost(const HostFeatureContext& context) override
    {
        if (!context.host) return false;
        HostInputBinding binding;
        binding.featureId = GetFeatureId();
        binding.targetViews.viewIds = {"crop-primary"};
        InteractionActionInfo action;
        action.actionId = actionId;
        action.isTriggerable = true;
        binding.actions.push_back(std::move(action));
        binding.onInput = [this](const InteractionEvent& event) {
            if (event.eventKind == InteractionEventKind::Cancel && onCancel) onCancel(event);
            if (event.eventKind == InteractionEventKind::PrimaryPress && capturePress) return InteractionResult{true,true,true};
            if (event.eventKind != InteractionEventKind::KeyPress || event.keyCode != 'J') return InteractionResult{};
            sampledMode = event.toolMode;
            return InteractionResult{true,true,true};
        };
        binding.onTrigger = [this](std::string_view id,const ActionContext&) {
            if (id != actionId) return ActionTriggerResult{};
            ++calls;
            return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);
        };
        if (!context.host->AttachInput(std::move(binding))) return false;
        host = context.host;
        return true;
    }
    bool DetachHost() override
    {
        if (host && !host->DetachInput(GetFeatureId())) return false;
        host.reset();
        return true;
    }
    bool OnHostTick() override { return true; }
    int calls = 0;
    std::optional<ToolMode> sampledMode;
    std::function<void(const InteractionEvent&)> onCancel;
    bool capturePress = false;

private:
    std::shared_ptr<FeatureHostControl> host;
};

class HostControlProbe final : public FeatureHostControl {
public:
    int inputCalls = 0;
    int statusCalls = 0;
    int activeViewCalls = 0;
    int completeCalls = 0;
    int detachCalls = 0;
    std::string boundFeatureId;
    std::uint64_t attachmentId = 1;
    bool rejectAttach = false;
    std::uint64_t GetAttachmentId() const noexcept override { return attachmentId; }
    bool AttachInput(HostInputBinding binding) override
    {
        ++inputCalls;
        if (rejectAttach) return false;
        if (!binding.onAction) return false;
        boundFeatureId = binding.featureId;
        return true;
    }

    bool DetachInput(std::string_view featureId) override
    {
        ++inputCalls;
        ++detachCalls;
        if (std::string(featureId) == boundFeatureId) boundFeatureId.clear();
        return true;
    }

    bool SetActiveViews(
        const std::vector<std::string>&) override
    {
        ++activeViewCalls;
        return true;
    }

    bool SetViewStatus(
        const std::vector<std::string>&,
        const std::string&) override
    {
        ++statusCalls;
        return true;
    }

    bool SendSceneDelta(FeatureSceneDelta delta) override
    {
        if (delta.requestId == 0 || delta.viewIds.empty()) return false;
        m_sceneDeltas.push_back(std::move(delta));
        return true;
    }

    bool SendOwnerComplete(
        std::function<void()>) override
    {
        ++completeCalls;
        return true;
    }

private:
    std::vector<FeatureSceneDelta> m_sceneDeltas;
};

class StateProviderProbe final : public FeatureInternal::OperationStateProvider {
public:
    std::vector<HostInternal::FeatureOperationState> GetOperationStates() const override
    {
        return {};
    }
};

class DocumentControlGate final : public FeatureHostControl, public FeatureInternal::HostDataTransitionPort, public FeatureInternal::HostTriggerDispositionPort {
public:
    explicit DocumentControlGate(std::shared_ptr<FeatureHostControl> value):next(std::move(value)){}
    int activeFailures=0;bool rejectTransition=false;
    std::vector<std::weak_ptr<const IDataPayload>> rejectedPayloads;
    bool AttachInput(HostInputBinding value) override {return next->AttachInput(std::move(value));}
    bool DetachInput(std::string_view value) override {return next->DetachInput(value);}
    bool SetInputOwner(std::string_view id,bool active,const std::vector<std::string>& viewIds) override {return next->SetInputOwner(id,active,viewIds);}
    std::vector<EffectiveBinding> GetInputBindings(const std::string& viewId) const override {return next->GetInputBindings(viewId);}
    bool SetActiveViews(const std::vector<std::string>& ids) override {if(activeFailures){--activeFailures;return false;}return next->SetActiveViews(ids);}
    bool SetViewStatus(const std::vector<std::string>& ids,const std::string& value) override {return next->SetViewStatus(ids,value);}
    bool SendSceneDelta(FeatureSceneDelta value) override {return next->SendSceneDelta(std::move(value));}
    bool SendOwnerComplete(std::function<void()> value) override {return next->SendOwnerComplete(std::move(value));}
    bool SendWorkAvailable() override {return next->SendWorkAvailable();}
    std::uint64_t GetAttachmentId() const noexcept override {return next->GetAttachmentId();}
    HostInternal::FeatureDataTransitionState StartDataTransition(HostInternal::FeatureDataTransitionRequest value) override {
        if(rejectTransition){for(const auto& output:value.transaction.outputs)rejectedPayloads.push_back(output.payload);HostInternal::FeatureDataTransitionState result;result.commitFailure=DataCommitFailure::None;result.effectFailure=RenderEffectFailure::PrecisionNotMet;return result;}
        auto* port=FeatureInternal::GetHostDataTransitionPort(*next);
        return port?port->StartDataTransition(std::move(value)):HostInternal::FeatureDataTransitionState{};
    }
    HostInternal::FeatureDataTransitionState SetDataTransition(std::uint64_t id) override {
        auto* port=FeatureInternal::GetHostDataTransitionPort(*next);
        return port?port->SetDataTransition(id):HostInternal::FeatureDataTransitionState{};
    }
    HostInternal::FeatureDataTransitionState StopDataTransition(std::uint64_t id) override {
        auto* port=FeatureInternal::GetHostDataTransitionPort(*next);
        return port?port->StopDataTransition(id):HostInternal::FeatureDataTransitionState{};
    }
    InteractionInternal::TriggerDispositionDelivery SetTriggerDisposition(
        const ActionContext& context,
        const InteractionInternal::ActionTriggerDisposition disposition) override
    {
        auto* port=FeatureInternal::GetHostTriggerDispositionPort(*next);
        return port?port->SetTriggerDisposition(context,disposition)
            :InteractionInternal::TriggerDispositionDelivery::NoPort;
    }
private:
    std::shared_ptr<FeatureHostControl> next;
};
class DocumentFeatureGate final : public HostFeature {
public:
    explicit DocumentFeatureGate(std::shared_ptr<CropHostFeature> value):feature(std::move(value)){}
    std::shared_ptr<DocumentControlGate> control;
    std::string_view GetFeatureId() const noexcept override {return feature->GetFeatureId();}
    FeatureDataContract GetDataContract() const override {return HostTestSupport::GetDataContract(feature);}
    bool AttachHost(const HostFeatureContext& value) override {
        auto context=value;control=std::make_shared<DocumentControlGate>(context.host);context.host=control;return HostTestSupport::Attach(feature, context);
    }
    bool DetachHost() override {return HostTestSupport::Detach(feature);}
    bool OnHostTick() override {return HostTestSupport::Tick(feature);}
private:
    std::shared_ptr<CropHostFeature> feature;
};
// Negative fixture only: the real Host must not expose a disposition port, so
// the Crop boundary delivery reports NoPort and the registered wrapper must
// fail closed. Keeps the one documented residual direct-call boundary.
class NoPortControlGate final : public FeatureHostControl,
    public FeatureInternal::HostDataTransitionPort {
public:
    explicit NoPortControlGate(std::shared_ptr<FeatureHostControl> value)
        : next(std::move(value)) {}
    bool AttachInput(HostInputBinding value) override {
        capturedInput = value;
        return next->AttachInput(std::move(value));
    }
    bool DetachInput(std::string_view value) override {return next->DetachInput(value);}
    bool SetInputOwner(std::string_view id,bool active,const std::vector<std::string>& viewIds) override {return next->SetInputOwner(id,active,viewIds);}
    std::vector<EffectiveBinding> GetInputBindings(const std::string& viewId) const override {return next->GetInputBindings(viewId);}
    bool SetActiveViews(const std::vector<std::string>& ids) override {return next->SetActiveViews(ids);}
    bool SetViewStatus(const std::vector<std::string>& ids,const std::string& value) override {return next->SetViewStatus(ids,value);}
    bool SendSceneDelta(FeatureSceneDelta value) override {return next->SendSceneDelta(std::move(value));}
    bool SendOwnerComplete(std::function<void()> value) override {return next->SendOwnerComplete(std::move(value));}
    bool SendWorkAvailable() override {return next->SendWorkAvailable();}
    std::uint64_t GetAttachmentId() const noexcept override {return next->GetAttachmentId();}
    std::optional<HostSemanticTarget> GetDisplayTarget(const std::string& first,const std::string& second) const override {
        return next->GetDisplayTarget(first,second);
    }
    bool GetSemanticTargetValid(const HostSemanticTarget& value) const override {
        return next->GetSemanticTargetValid(value);
    }
    HostInternal::FeatureDataTransitionState StartDataTransition(
        HostInternal::FeatureDataTransitionRequest value) override {
        auto* port=FeatureInternal::GetHostDataTransitionPort(*next);
        return port?port->StartDataTransition(std::move(value)):HostInternal::FeatureDataTransitionState{};
    }
    HostInternal::FeatureDataTransitionState SetDataTransition(std::uint64_t id) override {
        auto* port=FeatureInternal::GetHostDataTransitionPort(*next);
        return port?port->SetDataTransition(id):HostInternal::FeatureDataTransitionState{};
    }
    HostInternal::FeatureDataTransitionState StopDataTransition(std::uint64_t id) override {
        auto* port=FeatureInternal::GetHostDataTransitionPort(*next);
        return port?port->StopDataTransition(id):HostInternal::FeatureDataTransitionState{};
    }
    std::optional<HostInputBinding> capturedInput;
private:
    std::shared_ptr<FeatureHostControl> next;
};
class NoPortFeatureGate final : public HostFeature {
public:
    explicit NoPortFeatureGate(std::shared_ptr<CropHostFeature> value):feature(std::move(value)){}
    std::shared_ptr<NoPortControlGate> control;
    std::string_view GetFeatureId() const noexcept override {return feature->GetFeatureId();}
    FeatureDataContract GetDataContract() const override {return HostTestSupport::GetDataContract(feature);}
    bool AttachHost(const HostFeatureContext& value) override {
        auto context=value;control=std::make_shared<NoPortControlGate>(context.host);context.host=control;return HostTestSupport::Attach(feature, context);
    }
    bool DetachHost() override {return HostTestSupport::Detach(feature);}
    bool OnHostTick() override {return HostTestSupport::Tick(feature);}
private:
    std::shared_ptr<CropHostFeature> feature;
};

class ViewPortProbe final : public FeatureViewDirectory {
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

using DataPortProbe = TestDataPort;

class UnknownCropPayload final : public IDataPayload {
public:
    DataTypeId GetDataType() const override
    {
        return Type;
    }

    std::shared_ptr<const IDataPayload> CreateSnapshot() const override
    {
        return std::make_shared<const UnknownCropPayload>();
    }

    inline static const DataTypeId Type{
        "test.crop.unsupported", 1 };
};

class ThrowingStateSink final : public IStateEventSink {
public:
    void SendFlags(UpdateFlags) override
    {
        throw 1;
    }
};

bool GetCoreWriterContract()
{
    TestDataPort data;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 2, 2);
    image->AllocateScalars(VTK_FLOAT, 1);
    const auto first = data.SetPrimaryImage(image);
    if (!first || !first->binding) return false;
    const auto staleBinding = *first->binding;
    const auto second = data.SetPrimaryImage(image);
    if (!second || !second->binding) return false;
    DataTransaction stale;
    stale.bindings.push_back(DataBindingUpdate{
        std::string(primaryVolumeBinding),
        staleBinding.revision,
        true,
        staleBinding.target,
        first->data->self });
    const auto rejected = data.SetDataCommit(std::move(stale));
    const auto current = data.GetPrimaryImage();
    return rejected.status == DataCommitStatus::Rejected
        && current && current->binding
        && current->data->self == second->data->self
        && current->binding->revision > staleBinding.revision;
}

HostSessionConfig GetCropSessionConfig()
{
    HostRenderViewConfig view;
    view.id = "crop-primary";
    view.role = HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode =
        HostRenderMode::CompositeIsoSurface;
    view.window.viewInit.hasIso = true;
    view.window.viewInit.isoThreshold = 0.5;
    HostSessionConfig config;
    config.renderViews.push_back(std::move(view));
    HostRenderViewConfig timerView;
    timerView.id = "crop-timer";
    timerView.role = HostRenderViewRole::Auxiliary;
    timerView.window.viewInit.viewMode =
        HostRenderMode::Volume;
    config.renderViews.push_back(std::move(timerView));
    return config;
}

CropHostTarget GetCropTarget()
{
    CropHostTarget target;
    target.inputBinding = std::string(primaryVolumeBinding);
    target.referenceView = { "crop-primary", false, HostRenderViewRole::Primary3D };
    target.targetViews.viewIds = { "crop-primary" };
    return target;
}

bool SetSelectedData(VtkAppHostSession& session, const DataRevisionRef& ref)
{
    const auto descriptor = session.GetImageDescriptor();
    if (!descriptor) return false;
    HostDataSelectRequest request;
    request.dataRevision = ref;
    request.expectedBindingRevision = descriptor->bindingRevision;
    return (session.SendRequest(std::move(request)).status == HostAdmissionStatus::Accepted);
}

CropEditRequest GetRootRequest(const CropHostFeature& feature)
{
    const auto history=feature.GetHistory();CropEditRequest request;
    request.documentId=history.documentId;request.requestId=CropHostFeature::CreateRequestId();
    request.expectedRevision=history.stateRevision;request.kind=CropEditKind::Select;request.nodeId=history.rootNodeId;
    return request;
}

// 公开构建入口：默认物化当前文档的 appliedHead，回调在 owner thread 完成。
CropBuildAdmission SendBuild(CropHostFeature& feature,
    std::function<void(CropBuildResult)> onComplete = {})
{
    const auto history=feature.GetHistory();
    CropBuildRequest request;
    request.documentId=history.documentId;
    request.nodeId=history.appliedHead;
    request.requestId=CropHostFeature::CreateRequestId();
    request.expectedRevision=history.stateRevision;
    return feature.SendRequest(std::move(request),std::move(onComplete));
}

// 公开文档级 SaveRoi：只提交 ROI/catalog，回执在 SendRequest 内同步投递。
CropDocumentAdmission SendSaveRoi(CropHostFeature& feature,const CropHostTarget& target,
    const std::string& name,const DataBindingRevision catalogRevision,
    std::function<void(CropDocumentOutcome)> onComplete = {})
{
    const auto history=feature.GetHistory();
    CropDocumentRequest request;
    request.action=CropDocumentAction::SaveRoi;
    request.documentId=history.documentId;
    request.requestId=CropHostFeature::CreateRequestId();
    request.target=target;
    request.roiMetadata=RoiMetadata{name};
    request.expectedCatalogRevision=catalogRevision;
    return feature.SendRequest(std::move(request),std::move(onComplete));
}

#ifdef MVVCVTK_HAS_GAP_ANALYSIS
GapHostConfig GetGapConfig()
{
    GapHostConfig config;
    config.defaultStart.targetViews.viewIds = {
        "crop-primary" };
    config.defaultStart.surface.isoMode =
        GapIsoMode::DataRangeRatio;
    config.defaultStart.surface.dataRangeRatio = 0.5;
    config.defaultStart.surface.backgroundMean = 0.0f;
    config.defaultStart.surface.materialMean = 1.0f;
    config.defaultStart.voidParams.isFilterEnabled = false;
    config.defaultStart.voidParams.minVolumeMM3 = 0.0;
    config.inputViews.viewIds = { "crop-primary" };
    config.keys.switchOverlay.keyCode = 'j';
    config.keys.exit.keySym = "Escape";
    return config;
}
#endif

bool SendReload(
    VtkAppHostSession& session,
    bool& isComplete,
    bool& isSucceeded)
{
    HostReloadRequest reload;
    reload.voxels.resize(4 * 4 * 4);
    for (std::size_t index = 0;
        index < reload.voxels.size(); ++index) {
        reload.voxels[index] =
            static_cast<float>(index % 3) * 0.5f;
    }
    reload.geometry.dimensions = { 4, 4, 4 };
    reload.geometry.spacing = { 1.0f, 1.0f, 1.0f };
    reload.geometry.origin = { 0.0f, 0.0f, 0.0f };
    reload.metadata = GetCropTestMetadata();
    return (session.SendRequest(
        std::move(reload),
        [&isComplete, &isSucceeded](HostResult hostResultValue) { const bool value = hostResultValue.isSucceeded;
            isSucceeded = value;
            isComplete = true;
        }).status == HostAdmissionStatus::Accepted);
}

bool SendTimer(vtkRenderWindowInteractor* interactor)
{
    if (!interactor) return false;
    int timerId = GetTestTimerId(interactor);
    if (timerId == 0) return false;
    interactor->InvokeEvent(vtkCommand::TimerEvent, &timerId);
    return true;
}

void SendTicks(
    const HostRenderViewEndpoint& endpoint,
    const int tickCount)
{
    for (int tick = 0; tick < tickCount; ++tick) {
        (void)SendTimer(endpoint.interactor);
    }
}

bool GetKeyHandled(
    const HostRenderViewEndpoint& endpoint,
    const char keyCode)
{
    const std::string key(1, keyCode);
    endpoint.interactor->SetKeyEventInformation(
        0, 0, keyCode, 0, key.c_str());
    const bool isPressed =
        endpoint.interactor->InvokeEvent(
            vtkCommand::KeyPressEvent) != 0;
    const bool isReleased =
        endpoint.interactor->InvokeEvent(
            vtkCommand::KeyReleaseEvent) != 0;
    return isPressed && isReleased;
}

void SendHostTick(
    const HostRenderViewEndpoint& primary,
    const HostRenderViewEndpoint& timer)
{
    (void)primary;
    (void)SendTimer(timer.interactor);
    (void)SendTimer(timer.interactor);
}

// Fixture for the interaction-route negatives. It keeps the real
// VtkAppHostSession/CropHostFeature chain and only varies the Feature host
// control wrapper (delivered port vs. a host without a disposition port).
struct CropTriggerHarness final {
    VtkAppHostSession session{GetCropSessionConfig()};
    std::shared_ptr<CropHostFeature> feature;
    std::shared_ptr<HostFeature> gate;
    std::shared_ptr<ContextProbeFeature> probe=std::make_shared<ContextProbeFeature>();
    const HostRenderViewEndpoint* primary=nullptr;
    const HostRenderViewEndpoint* timer=nullptr;
    bool ready=false;
    CropTriggerHarness(std::shared_ptr<CropHostFeature> value,
        std::shared_ptr<HostFeature> wrapper)
        :feature(std::move(value)),gate(std::move(wrapper)) {
        if(!session.BuildSession()||!session.AttachFeature(gate)||!session.AttachFeature(probe))return;
        primary=session.GetPrimaryEndpoint();timer=session.GetRenderViewEndpoint("crop-timer");
        if(!primary||!timer)return;
        for(const auto* endpoint:{primary,timer}){endpoint->renderWindow->SetOffScreenRendering(1);endpoint->renderWindow->SetSize(100,100);}
        HostInternal::TimerConfig config;config.isTimerEnabled=true;config.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
        if(!HostInternal::SetSessionTimer(session, config)||!HostInternal::ActivateSession(session))return;
        bool loaded=false,loadOk=false;
        if(!SendReload(session,loaded,loadOk))return;
        ready=Wait([&]{return loaded;})&&loadOk;
    }
    bool Wait(const std::function<bool()>& done) {
        for(int poll=0;poll<2500;++poll){if(done())return true;SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        return done();
    }
    std::optional<DataRevisionRef> GetSource() const {
        const auto root=probe->m_data?probe->m_data->GetPrimaryImage():nullptr;
        return root?std::optional<DataRevisionRef>{root->data->self}:std::nullopt;
    }
    CropDocumentId Open(const CropHostTarget& target) {
        const auto source=GetSource();if(!source)return 0;
        CropDocumentRequest request;request.action=CropDocumentAction::CreateDocument;
        request.requestId=CropHostFeature::CreateRequestId();request.target=target;request.sourceRevision=*source;
        const auto admission=feature->SendRequest(request);
        if(!admission)return 0;
        if(!Wait([&]{const auto out=feature->GetDocumentOutcome(admission.documentId,request.requestId);return out&&out->status!=CropEditStatus::Queued;}))return 0;
        const auto out=feature->GetDocumentOutcome(admission.documentId,request.requestId);
        return out&&out->status==CropEditStatus::Succeeded?admission.documentId:0;
    }
    bool Start(const CropHostTarget& target) {
        return CropHostTestAccess::StartWidget(*feature, target)
            &&Wait([&]{return feature->GetState().isActive;});
    }
};

bool WaitForRenderInput(
    const HostRenderViewEndpoint& endpoint,
    const std::shared_ptr<FeatureViewService>& service,
    const VtkImageGridSnapshot& snapshot)
{
    if (!service || !snapshot || !snapshot->image) {
        return false;
    }
    const RenderInputStamp expected{
        snapshot->data->self
    };
    for (int poll = 0; poll < 500; ++poll) {
        const auto current = service->GetRenderInputStamp();
        if (current && *current == expected) {
            return true;
        }
        SendTicks(endpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    return false;
}

bool WaitForCropNode(
    CropHostFeature& feature,
    const HostRenderViewEndpoint& primary,
    const HostRenderViewEndpoint& timer,
    const std::size_t nodeCount)
{
    const auto ready = [&] {
        const auto state=feature.GetState();
        return state.history.nodeCount==nodeCount && state.documentStatus==CropDocumentStatus::Ready;
    };
    for (int poll = 0; poll < 500; ++poll) {
        if (ready()) {
            return true;
        }
        SendHostTick(primary, timer);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    return ready();
}

bool SendWidgetInput(
    const HostRenderViewEndpoint& endpoint,
    const std::array<double, 3>& worldPoint)
{
    if (!endpoint.renderer
        || !endpoint.interactor) {
        return false;
    }
    endpoint.renderer->SetWorldPoint(
        worldPoint[0], worldPoint[1],
        worldPoint[2], 1.0);
    endpoint.renderer->WorldToDisplay();
    const auto* displayPoint =
        endpoint.renderer->GetDisplayPoint();
    const int x = static_cast<int>(
        displayPoint[0]);
    const int y = static_cast<int>(
        displayPoint[1]);
    endpoint.interactor->SetEventPosition(x, y);
    endpoint.interactor->InvokeEvent(
        vtkCommand::LeftButtonPressEvent);
    endpoint.interactor->SetEventPosition(x + 8, y);
    endpoint.interactor->InvokeEvent(
        vtkCommand::MouseMoveEvent);
    endpoint.interactor->InvokeEvent(
        vtkCommand::LeftButtonReleaseEvent);
    return true;
}

bool SendCropInput(
    CropHostFeature& feature,
    const HostRenderViewEndpoint& primary,
    const HostRenderViewEndpoint& timer,
    const double* imageBounds)
{
    const std::array<std::array<double, 3>, 10> points = {
        std::array<double, 3>{ 3.0, 1.5, 1.5 },
        std::array<double, 3>{ 0.0, 1.5, 1.5 },
        std::array<double, 3>{ 1.5, 3.0, 1.5 },
        std::array<double, 3>{ 1.5, 0.0, 1.5 },
        std::array<double, 3>{ 1.5, 1.5, 3.0 },
        std::array<double, 3>{ 1.5, 1.5, 0.0 },
        std::array<double, 3>{ 3.0, 3.0, 3.0 },
        std::array<double, 3>{ 0.0, 0.0, 0.0 },
        std::array<double, 3>{ 3.0, 0.0, 3.0 },
        std::array<double, 3>{ 0.0, 3.0, 0.0 }
    };
    for (const auto& point : points) {
        primary.renderer->ResetCamera(imageBounds);
        primary.renderWindow->Render();
        if (!SendWidgetInput(primary, point)) {
            return false;
        }
        SendHostTick(primary, timer);
        if (feature.GetState().history.nodeCount != 0) {
            return true;
        }
    }
    return false;
}

}

bool GetCropCloseRetryValid(bool published,int consumerKind=0,bool stopDirectly=false)
{
    VtkAppHostSession session(GetCropSessionConfig());
    auto feature=std::make_shared<CropHostFeature>();auto probe=std::make_shared<ContextProbeFeature>();
    if(!session.BuildSession()||!session.AttachFeature(feature)||!session.AttachFeature(probe))return false;
    const auto* primary=session.GetPrimaryEndpoint();const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if(!primary||!timer)return false;
    primary->renderWindow->SetOffScreenRendering(1);primary->renderWindow->SetSize(160,160);
    timer->renderWindow->SetOffScreenRendering(1);timer->renderWindow->SetSize(160,160);
    HostInternal::TimerConfig config;config.isTimerEnabled=true;config.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session, config)||!HostInternal::ActivateSession(session))return false;
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<1500;++poll) {
            if(done())return true;
            SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    bool loaded=false,loadOk=false;
    if (stopDirectly) {
        HostReloadRequest reload;
        constexpr int extent = 40;
        reload.geometry.dimensions = {extent, extent, extent};
        reload.geometry.spacing = {1, 1, 1};
        reload.metadata = GetCropTestMetadata();
        reload.voxels.resize(extent * extent * extent);
        for (int z = 0; z < extent; ++z)
            for (int y = 0; y < extent; ++y)
                for (int x = 0; x < extent; ++x) {
                    const auto dx = x - extent / 2, dy = y - extent / 2, dz = z - extent / 2;
                    reload.voxels[x + extent * (y + extent * z)] = dx*dx + dy*dy + dz*dz < 225 ? 1.f : 0.f;
                }
        if (session.SendRequest(std::move(reload), [&](const HostResult& result) {
                loaded = true;
                loadOk = result.isSucceeded;
            }).status != HostAdmissionStatus::Accepted) return false;
    } else if (!SendReload(session, loaded, loadOk)) return false;
    if (!wait([&]{return loaded;}) || !loadOk) return false;
    auto root=probe->m_data->GetPrimaryImage();const auto target=GetCropTarget();
    if(!CropHostTestAccess::StartWidget(*feature, target))return false;
    const auto history=feature->GetHistory();double bounds[6]={};root->image->GetBounds(bounds);
    CropEditRequest append;append.documentId=history.documentId;append.requestId=CropHostFeature::CreateRequestId();
    append.expectedRevision=history.stateRevision;append.kind=CropEditKind::Append;append.nodeId=history.rootNodeId;
    append.operation.geometryType=CropShape::Plane;append.operation.planeNormalInInputModel={1,0,0};
    append.operation.planeCenterInInputModel={(bounds[0]+bounds[1])*0.5,0,0};
    if(!feature->SendRequest(append)||!wait([&]{auto out=feature->GetOutcome(history.documentId,append.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    CropBuildResult result;int count=0;
    if(!SendBuild(*feature, [&](auto out){result=std::move(out);++count;}))return false;
    if(!published) {
        const bool first=session.DetachFeature(*feature);
        // Detach 已进入 stopping 但文档尚未释放；新的 SaveRoi 必须被拒绝。
        CropDocumentRequest saving;
        saving.action=CropDocumentAction::SaveRoi;saving.documentId=history.documentId;
        saving.requestId=CropHostFeature::CreateRequestId();saving.target=target;
        saving.roiMetadata=RoiMetadata{"crop-stopping"};
        const auto stoppingSave=feature->SendRequest(saving);
        const bool isStoppingSaveRejected=!stoppingSave
            &&stoppingSave.failureReason==CropFailure::Busy;
        if(first || !isStoppingSaveRejected
            || !wait([&]{return session.DetachFeature(*feature);}))return false;
        return count==1&&!result.isSucceeded&&result.failureReason==CropFailure::Cancelled
            &&!GetDataRevisionRefValid(result.outputRevision)&&session.DetachFeature(*probe)&&session.Stop();
    }
    if(!wait([&]{return count!=0;})||!result.isSucceeded)return false;
    auto output=probe->m_data->GetImageGrid(probe->m_data->GetDataGraph(),result.outputRevision);
    if(!output||!output->validityMask)return false;
    vtkSmartPointer<vtkDataArray> held=output->validityMask->GetPointData()->GetScalars();output.reset();
    if(!SetSelectedData(session,result.outputRevision)||!wait([&]{
        auto state=session.GetImageDescriptor();auto service=probe->GetViewService("crop-primary");
        auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        return state&&state->dataRevision==result.outputRevision&&stamp&&stamp->dataRevision==result.outputRevision;
    }))return false;
    if (consumerKind == 7) {
        const auto parent = result;
        if (!wait([&] { return CropHostTestAccess::SetInputSource(*feature, history.documentId, parent.outputRevision); })) {
            std::cerr << "Crop lineage could not pin the first result.\n";
            return false;
        }
        auto childEdit = append;
        childEdit.nodeId = parent.nodeId;
        childEdit.requestId = CropHostFeature::CreateRequestId();
        childEdit.expectedRevision = feature->GetHistory().stateRevision;
        childEdit.operation.planeCenterInInputModel[0] = (bounds[0] + 3 * bounds[1]) * .25;
        const auto child = feature->SendRequest(childEdit);
        if (!child || !wait([&] {
            const auto outcome = feature->GetOutcome(history.documentId, childEdit.requestId);
            return outcome && outcome->status == CropEditStatus::Succeeded;
        })) return false;
        if (!SetSelectedData(session, parent.outputRevision) || !wait([&] {
            const auto input = session.GetImageDescriptor();
            return input && input->dataRevision == parent.outputRevision;
        })) return false;

        CropBuildRequest build;
        build.documentId = history.documentId;
        build.nodeId = child.nodeId;
        build.requestId = CropHostFeature::CreateRequestId();
        build.expectedRevision = feature->GetHistory().stateRevision;
        CropBuildResult derived;
        int completed = 0;
        if (!feature->SendRequest(build, [&](auto value) { derived = std::move(value); ++completed; })
            || !wait([&] { return completed != 0; })) return false;
        const auto graph = probe->m_data->GetDataGraph();
        const auto results = feature->GetHistory().results;
        if (completed != 1 || !derived.isSucceeded || derived.outputRevision == parent.outputRevision
            || results.size() != 2 || CropHostTestAccess::GetParentOutput(*feature, history.documentId, child.nodeId) != parent.outputRevision
            || FeatureInternal::GetLifetimeState(*probe->m_data, parent.scopeId).status != DataLifetimeStatus::Published
            || !probe->m_data->GetImageGrid(graph, parent.outputRevision)
            || !probe->m_data->GetImageGrid(graph, derived.outputRevision)) {
            std::cerr << "Crop lineage child build status=" << static_cast<int>(derived.failureReason)
                << " succeeded=" << derived.isSucceeded << " published results=" << results.size() << '\n';
            return false;
        }
        if (!wait([&] {return CropHostTestAccess::SetInputSource(*feature,history.documentId,derived.outputRevision);})) {
            std::cerr << "Crop lineage could not pin the middle result.\n";
            return false;
        }
        auto grandchildEdit=childEdit;
        grandchildEdit.nodeId=child.nodeId;
        grandchildEdit.requestId=CropHostFeature::CreateRequestId();
        grandchildEdit.expectedRevision=feature->GetHistory().stateRevision;
        grandchildEdit.operation.planeNormalInInputModel={0,1,0};
        grandchildEdit.operation.planeCenterInInputModel[1]=(bounds[2]+bounds[3])*.5;
        const auto grandchild=feature->SendRequest(grandchildEdit);
        if (!grandchild || !wait([&] {
            const auto outcome=feature->GetOutcome(history.documentId,grandchildEdit.requestId);
            return outcome && outcome->status==CropEditStatus::Succeeded;
        })) {
            std::cerr << "Crop lineage grandchild preview failed.\n";
            return false;
        }
        build.nodeId=grandchild.nodeId;
        build.requestId=CropHostFeature::CreateRequestId();
        build.expectedRevision=feature->GetHistory().stateRevision;
        std::optional<CropBuildResult> grandchildResult;
        if (!feature->SendRequest(build,[&](auto value){grandchildResult=std::move(value);})
            || !wait([&]{return grandchildResult.has_value();}) || !grandchildResult->isSucceeded) {
            std::cerr << "Crop lineage grandchild build failed: "
                << (grandchildResult ? static_cast<int>(grandchildResult->failureReason) : -1) << '\n';
            return false;
        }
        const auto latest=probe->m_data->GetDataGraph();
        {
            const auto newest=probe->m_data->GetData(latest,grandchildResult->outputRevision);
            if (!newest || std::none_of(newest->inputs.begin(),newest->inputs.end(),[&](const auto& input){
                return input.role=="crop-parent-output" && input.source==derived.outputRevision;
            })) {
                std::cerr << "Crop lineage published the wrong parent revision.\n";
                return false;
            }
        }
        DataTransaction retireMiddle;
        retireMiddle.retireScopes.push_back({derived.scopeId,DataLifetimeStatus::Published,
            {derived.recipeRevision,derived.outputRevision},true});
        if (probe->m_data->SetDataCommit(retireMiddle).status==DataCommitStatus::Succeeded
            || !probe->m_data->GetData(latest,grandchildResult->outputRevision)) {
            std::cerr << "Crop lineage retirement did not preserve the grandchild.\n";
            return false;
        }
        held = nullptr;
        return wait([&] { return session.Stop(); });
    }
    if(consumerKind==5||consumerKind==6) {
        // 外部选择后，后台关闭保留选择；用户主动返回来源仍须恢复文档 Root。
        held=nullptr;loaded=false;loadOk=false;
        if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return false;
        const auto alternate=session.GetImageDescriptor();
        if(!alternate||alternate->dataRevision==root->data->self)return false;
        const auto matches=[&](const DataRevisionRef& ref) {
            const auto descriptor=session.GetImageDescriptor();
            const auto stamp=probe->GetViewService("crop-primary")->GetRenderInputStamp();
            return descriptor&&descriptor->dataRevision==ref&&stamp&&stamp->dataRevision==ref;
        };
        if(!SetSelectedData(session,root->data->self)||!wait([&]{return matches(root->data->self);})
            ||!SetSelectedData(session,alternate->dataRevision)||!wait([&]{return matches(alternate->dataRevision);}))return false;
        const auto bindingRevision=session.GetImageDescriptor()->bindingRevision;
        CropDocumentRequest closing;closing.action=consumerKind==5?CropDocumentAction::CloseDocument:CropDocumentAction::ReturnToSource;
        closing.documentId=history.documentId;closing.requestId=CropHostFeature::CreateRequestId();
        closing.expectedRevision=feature->GetHistory().stateRevision;
        if(!feature->SendRequest(closing)||!wait([&]{const auto out=feature->GetDocumentOutcome(history.documentId,closing.requestId);
            return out&&out->status==CropEditStatus::Succeeded;}))return false;
        const auto expected=consumerKind==5?alternate->dataRevision:root->data->self;
        if(!matches(expected)||session.GetImageDescriptor()->bindingRevision!=bindingRevision+(consumerKind==6?1:0)
            ||probe->m_data->GetPrimaryImage()->data->self!=expected
            ||FeatureInternal::GetLifetimeState(*probe->m_data, result.scopeId).status!=DataLifetimeStatus::Released)return false;
        return wait([&]{return session.DetachFeature(*feature);})&&session.DetachFeature(*probe)&&session.Stop();
    }
    if(consumerKind==3) {
        const auto original=result;
        const auto oldGraph=probe->m_data->GetDataGraph();
        auto issued=probe->m_data->GetData(oldGraph,original.outputRevision);
        auto reader=DataInternal::RevisionLifetime::Get(issued)->StartResourceUse(issued->self,"repeated-build-reader");
        issued.reset();
        const auto originalBinding=probe->m_data->GetDataBinding(oldGraph,primaryVolumeBinding);
        CropBuildResult repeated;int repeatCount=0;
        if(!SendBuild(*feature, [&](auto value){repeated=std::move(value);++repeatCount;})||!wait([&]{return repeatCount!=0;}))return false;
        const auto bound=probe->m_data->GetDataBinding(probe->m_data->GetDataGraph(),primaryVolumeBinding);
        const auto service=probe->GetViewService("crop-primary");
        const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        const auto preserved=feature->GetHistory();
        if(repeatCount!=1||repeated.isSucceeded||repeated.failureReason!=CropFailure::ResultInUse
            ||!originalBinding||!bound||bound->revision!=originalBinding->revision||bound->target!=originalBinding->target
            ||session.GetImageDescriptor()->dataRevision!=original.outputRevision||!stamp||stamp->dataRevision!=original.outputRevision
            ||preserved.results.size()!=1||preserved.results.front().resultId!=original.resultId
            ||FeatureInternal::GetLifetimeState(*probe->m_data, original.scopeId).status!=DataLifetimeStatus::Published)return false;
        reader.reset();repeatCount=0;
        if(!SendBuild(*feature, [&](auto value){repeated=std::move(value);++repeatCount;})||!wait([&]{return repeatCount!=0;}))return false;
        if(repeatCount!=1||!repeated.isSucceeded||repeated.nodeId!=original.nodeId
            ||repeated.sourceRevision!=root->data->self||repeated.resultId==original.resultId
            ||session.GetImageDescriptor()->dataRevision!=root->data->self
            ||FeatureInternal::GetLifetimeState(*probe->m_data, original.scopeId).status!=DataLifetimeStatus::Releasing
            ||oldGraph.view->GetData(original.outputRevision))return false;
        held=nullptr;
        if(!wait([&]{return FeatureInternal::GetLifetimeState(*probe->m_data, original.scopeId).status==DataLifetimeStatus::Released;}))return false;
        result=std::move(repeated);
        output=probe->m_data->GetImageGrid(probe->m_data->GetDataGraph(),result.outputRevision);
        if(!output||!output->validityMask)return false;
        held=output->validityMask->GetPointData()->GetScalars();output.reset();
    }
    if(consumerKind==4) {
        const auto original=result;
        const auto oldGraph=probe->m_data->GetDataGraph();
        auto issued=probe->m_data->GetData(oldGraph,original.outputRevision);
        auto reader=DataInternal::RevisionLifetime::Get(issued)->StartResourceUse(issued->self,"historical-branch-reader");
        issued.reset();
        if(!GetCaseResult(SetSelectedData(session,root->data->self)&&wait([&]{
            const auto state=session.GetImageDescriptor();
            const auto service=probe->GetViewService("crop-primary");
            const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
            return state&&state->dataRevision==root->data->self&&stamp&&stamp->dataRevision==root->data->self;
        }),"Historical branch returns to the exact Root input"))return false;
        CropDocumentRequest activate;activate.action=CropDocumentAction::ActivateDocument;
        activate.target=target;
        activate.documentId=history.documentId;activate.requestId=CropHostFeature::CreateRequestId();
        activate.expectedRevision=feature->GetHistory().stateRevision;
        if(!GetCaseResult(bool(feature->SendRequest(activate))&&wait([&]{
            const auto out=feature->GetDocumentOutcome(history.documentId,activate.requestId);
            return out&&out->status==CropEditStatus::Succeeded;
        }),"Historical branch explicitly activates its original document"))return false;
        auto sibling=append;sibling.requestId=CropHostFeature::CreateRequestId();
        sibling.expectedRevision=feature->GetState().history.stateRevision;
        sibling.operation.planeCenterInInputModel[0]=(bounds[0]+3*bounds[1])*.25;
        const auto edited=feature->SendRequest(sibling);
        if(!GetCaseResult(bool(edited)&&wait([&]{const auto out=feature->GetOutcome(history.documentId,sibling.requestId);
            return out&&out->status==CropEditStatus::Succeeded;}),"Historical branch appends its sibling node"))return false;
        CropBuildRequest build;build.documentId=history.documentId;build.nodeId=edited.nodeId;
        build.requestId=CropHostFeature::CreateRequestId();build.expectedRevision=feature->GetState().history.stateRevision;
        CropBuildResult repeated;int repeatCount=0;
        if(!GetCaseResult(bool(feature->SendRequest(build,[&](auto value){repeated=std::move(value);++repeatCount;}))
            &&wait([&]{return repeatCount!=0;}),"Historical branch build completes"))return false;
        const auto results=feature->GetHistory().results;
        if(!GetCaseResult(!(repeatCount!=1||!repeated.isSucceeded||repeated.nodeId!=edited.nodeId
            ||repeated.outputRevision==original.outputRevision||repeated.sourceRevision!=root->data->self
            ||session.GetImageDescriptor()->dataRevision!=root->data->self
            ||FeatureInternal::GetLifetimeState(*probe->m_data, original.scopeId).status!=DataLifetimeStatus::Published
            ||!oldGraph.view->GetData(original.outputRevision)||results.size()!=2
            ||std::any_of(results.begin(),results.end(),[](const auto& value){return value.status!=CropResultStatus::Published;})),
            "Historical branch publishes without retiring its live predecessor"))return false;
        reader.reset();held=nullptr;result=std::move(repeated);
        output=probe->m_data->GetImageGrid(probe->m_data->GetDataGraph(),result.outputRevision);
        if(!output||!output->validityMask)return false;
        held=output->validityMask->GetPointData()->GetScalars();output.reset();
    }
    DataGraphSnapshot consumerGraph;DataRevisionRef consumerRef;DataEntityId consumerScope;
    vtkSmartPointer<vtkDataArray> heldConsumer;
#ifdef MVVCVTK_HAS_GAP_ANALYSIS
    std::shared_ptr<GapHostFeature> consumer;
    if(consumerKind==1) {
        consumer=std::make_shared<GapHostFeature>(GetGapConfig());
        GapHostResult completed;int consumerCount=0;
        if(!session.AttachFeature(consumer)||!(consumer->SendRequest({GapHostAction::Start,GetGapConfig().defaultStart},
            [&](auto value){completed=std::move(value);++consumerCount;}).status == GapAdmissionStatus::Accepted)||!wait([&]{return consumerCount!=0;}))return false;
        consumerGraph=probe->m_data->GetDataGraph();consumerRef=completed.resultSet;
        const auto data=probe->m_data->GetData(consumerGraph,consumerRef);
        if(consumerCount!=1||!data||!GetDataEntityIdValid(data->lifetimeScope)
            ||FeatureInternal::GetLifetimeState(*probe->m_data, data->lifetimeScope).ownedRevisions.size()!=8)return false;
    }
#else
    if(consumerKind==1)return false;
#endif
#ifdef MVVCVTK_HAS_PART_SEGMENTATION
    std::shared_ptr<PartSegmentationHostFeature> partConsumer;
    if(consumerKind==2) {
        PartSegmentationConfig partConfig;
        partConfig.defaultStart.targetViews.viewIds={"crop-primary"};
        partConfig.defaultStart.threshold=0.5;partConfig.defaultStart.minPartVoxels=1;
        partConsumer=std::make_shared<PartSegmentationHostFeature>(partConfig);
        PartSegmentationRequest request;request.action=PartSegmentationAction::Start;request.start=partConfig.defaultStart;
        PartSegmentationResult completed;int consumerCount=0;
        if(!session.AttachFeature(partConsumer)||partConsumer->SendRequest(request,
            [&](auto value){completed=std::move(value);++consumerCount;}).status!=PartAdmissionStatus::Accepted
            ||!wait([&]{return consumerCount!=0;}))return false;
        consumerGraph=probe->m_data->GetDataGraph();consumerRef=partConsumer->GetState().resultSet;
        const auto data=probe->m_data->GetData(consumerGraph,consumerRef);
        if(consumerCount!=1||!data||!GetDataEntityIdValid(data->lifetimeScope))return false;
        consumerScope=data->lifetimeScope;
        if(FeatureInternal::GetLifetimeState(*probe->m_data, consumerScope).ownedRevisions.size()!=4)return false;
        auto labels=probe->m_data->GetLabelMap(consumerGraph,partConsumer->GetState().labelMap);
        if(!labels||!labels->labels)return false;
        heldConsumer=labels->labels->GetPointData()->GetScalars();
    }
#else
    if(consumerKind==2)return false;
#endif
    if (stopDirectly) {
        held = nullptr;
        // Keep the ISO mapper alive across Stop, as can happen when a parked
        // render window retains an actor after its strategy has retired.
        vtkSmartPointer<vtkMapper> parkedMapper;
        HostViewSetRequest update;
        update.targetView.viewId = "crop-primary";
        update.iso = 0.4;
        bool isUpdated = false;
        if (session.SendRequest(std::move(update), [&](HostResult value) { isUpdated = value.isSucceeded; })
                .status != HostAdmissionStatus::Accepted
            || !wait([&] {
                if (!isUpdated) return false;
                auto* actors = primary->renderer->GetActors();
                actors->InitTraversal();
                while (auto* actor = actors->GetNextActor()) {
                    auto* mapper = actor->GetMapper();
                    if (!mapper || std::string_view(mapper->GetClassName()) != "Mapper") continue;
                    auto* mesh = vtkPolyData::SafeDownCast(mapper->GetInput());
                    if (mesh && mesh->GetNumberOfPolys() > 3) {
                        parkedMapper = mapper;
                        return true;
                    }
                }
                return false;
            })) return false;
        const auto iso = session.GetRenderViewState({"crop-primary"});
        const auto volume = session.GetRenderViewState({"crop-timer"});
        const auto lifetime = FeatureInternal::GetLifetimeState(*probe->m_data, result.scopeId);
        if (!iso || iso->viewMode != HostRenderMode::CompositeIsoSurface || iso->dataRevision != result.outputRevision
            || !volume || volume->viewMode != HostRenderMode::Volume || volume->dataRevision != result.outputRevision
            || std::none_of(lifetime.blockers.begin(), lifetime.blockers.end(), [&](const auto& blocker) {
                return blocker.owner == "render-product" && blocker.revision == result.outputRevision;
            })) return false;

        bool stopped = false;
        bool hasRenderBlocker = false;
        {
            struct StopDiagnostics final {
                std::ostringstream messages;
                std::streambuf* previous = std::cerr.rdbuf(messages.rdbuf());
                ~StopDiagnostics() { std::cerr.rdbuf(previous); std::cerr << messages.str(); }
            } diagnostics;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (std::chrono::steady_clock::now() < deadline && !(stopped = session.Stop()))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            hasRenderBlocker = diagnostics.messages.str().find("[Crop] Release blocker: render-product") != std::string::npos;
        }
        std::cerr << "R3B-P0-01 engine stopped=" << stopped << " has render-product blocker=" << hasRenderBlocker << '\n';
        return stopped && !hasRenderBlocker && parkedMapper->GetInput() == nullptr
            && feature->GetHistory().documentId == 0;
    }
    if(session.Stop())return false;
    if(consumerKind==2) {
        for(int poll=0;poll<1500;++poll) {
            if(!consumerGraph.view->GetData(consumerRef))break;
            if(session.Stop())return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if(consumerGraph.view->GetData(consumerRef)||heldConsumer->GetNumberOfTuples()==0)return false;
        heldConsumer=nullptr;
    }
    bool earlyStop=false;
    for(int poll=0;poll<1500;++poll) {
        const auto state=feature->GetHistory();
        if(!state.results.empty()&&state.results.front().status==CropResultStatus::Releasing)break;
        earlyStop=session.Stop();if(earlyStop)break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto releasing=feature->GetHistory();
    if(earlyStop||releasing.results.empty()||releasing.results.front().status!=CropResultStatus::Releasing)return false;
    if(consumerGraph.view&&consumerGraph.view->GetData(consumerRef))return false;
    held=nullptr;
    for(int poll=0;poll<1500;++poll) {
        if(session.Stop())return count==1&&feature->GetHistory().documentId==0;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

bool GetEmptyBuildStopRetryValid()
{
    bool loaded = false, loadOk = false;
    VtkAppHostSession session(GetCropSessionConfig());
    auto feature = std::make_shared<CropHostFeature>();
    auto probe = std::make_shared<ContextProbeFeature>();
    if (!session.BuildSession() || !session.AttachFeature(feature) || !session.AttachFeature(probe)) return false;
    const auto* primary = session.GetPrimaryEndpoint();
    const auto* timer = session.GetRenderViewEndpoint("crop-timer");
    if (!primary || !timer) return false;
    primary->renderWindow->SetOffScreenRendering(1);
    primary->renderWindow->SetSize(160, 160);
    timer->renderWindow->SetOffScreenRendering(1);
    timer->renderWindow->SetSize(160, 160);
    HostInternal::TimerConfig timerConfig;
    timerConfig.isTimerEnabled = true;
    timerConfig.targetView = {"crop-timer", false, HostRenderViewRole::Auxiliary};
    if (!HostInternal::SetSessionTimer(session, timerConfig) || !HostInternal::ActivateSession(session)) return false;
    // 沿用 QtHostCropRealTests.cpp::Fixture::Stop 的 30 秒进程保护，不作为性能门限。
    const auto retryTimeout = std::chrono::seconds(30);
    const auto wait = [&](const std::function<bool()>& done) {
        const auto deadline = std::chrono::steady_clock::now() + retryTimeout;
        while (!done()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            SendTicks(*timer, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    };
    if (!SendReload(session, loaded, loadOk) || !wait([&] { return loaded; }) || !loadOk) return false;
    const auto root = probe->m_data->GetPrimaryImage();
    if (!root || !root->image || !CropHostTestAccess::StartWidget(*feature, GetCropTarget())) return false;
    const auto history = feature->GetHistory();
    double bounds[6] = {};
    root->image->GetBounds(bounds);
    CropEditRequest append;
    append.documentId = history.documentId;
    append.requestId = CropHostFeature::CreateRequestId();
    append.expectedRevision = history.stateRevision;
    append.kind = CropEditKind::Append;
    append.nodeId = history.rootNodeId;
    append.operation.geometryType = CropShape::Box;
    append.operation.removalMode = CropRemovalMode::KeepInside;
    append.operation.boxToInputModelMatrix = {};
    append.operation.boxToInputModelMatrix[15] = 1;
    for (int axis = 0; axis < 3; ++axis) {
        const auto span = bounds[axis * 2 + 1] - bounds[axis * 2];
        append.operation.boxToInputModelMatrix[axis * 4 + axis] = span / 4.0;
        append.operation.boxToInputModelMatrix[axis * 4 + 3] = bounds[axis * 2 + 1] + span;
    }
    const auto edited = feature->SendRequest(append);
    if (!edited || !wait([&] {
        const auto outcome = feature->GetOutcome(history.documentId, append.requestId);
        return outcome && outcome->status != CropEditStatus::Queued;
    })) return false;
    const auto outcome = feature->GetOutcome(history.documentId, append.requestId);
    if (!outcome || outcome->status != CropEditStatus::Succeeded
        || !CropHostTestAccess::ExitWidget(*feature)) return false;
    const auto preview = feature->GetState();
    const auto previewViews = CropHostTestAccess::GetViewPreviews(*feature);
    const auto previewHistory = feature->GetHistory();
    const auto input = session.GetImageDescriptor();
    const auto graph = probe->m_data->GetDataGraph();
    if (!input || input->dataRevision != root->data->self || preview.isActive
        || preview.history.appliedHead != edited.nodeId || edited.nodeId == history.rootNodeId
        || previewViews.empty() || !previewHistory.results.empty()) return false;
    struct Completion {
        CropBuildResult result;
        int count = 0;
        bool isOwnerThread = true;
    };
    const auto completed = std::make_shared<Completion>();
    const auto ownerThread = std::this_thread::get_id();
    CropBuildRequest build;
    build.documentId = history.documentId;
    build.nodeId = edited.nodeId;
    build.requestId = CropHostFeature::CreateRequestId();
    build.expectedRevision = preview.history.stateRevision;
    if (!feature->SendRequest(build, [completed, ownerThread](auto result) {
        completed->result = std::move(result);
        ++completed->count;
        completed->isOwnerThread &= std::this_thread::get_id() == ownerThread;
    }) || !wait([&] { return completed->count != 0; })) return false;
    const auto& failed = completed->result;
    const auto preserved = feature->GetState();
    const auto preservedViews = CropHostTestAccess::GetViewPreviews(*feature);
    const auto preservedHistory = feature->GetHistory();
    const auto current = session.GetImageDescriptor();
    const auto terminal = feature->GetBuildOutcome(build.documentId, build.requestId);
    bool isPreserved = completed->count == 1 && completed->isOwnerThread
        && !failed.isSucceeded && failed.failureReason == CropFailure::EmptyResult
        && failed.documentId == build.documentId && failed.requestId == build.requestId
        && failed.nodeId == build.nodeId && failed.sourceRevision == root->data->self
        && GetDataEntityIdValid(failed.scopeId) && !GetDataRevisionRefValid(failed.outputRevision)
        && !GetDataRevisionRefValid(failed.recipeRevision) && failed.commitId == 0
        && terminal && terminal->status == CropEditStatus::Failed
        && terminal->result.failureReason == CropFailure::EmptyResult
        && current && current->dataRevision == input->dataRevision && current->bindingRevision == input->bindingRevision
        && probe->m_data->GetDataGraph().commitId == graph.commitId
        && preservedHistory.documentId == history.documentId
        && preservedHistory.sourceRevision == previewHistory.sourceRevision
        && preserved.history.appliedHead == preview.history.appliedHead
        && preservedHistory.results.empty() && preservedViews.size() == previewViews.size();
    for (std::size_t index = 0; index < previewViews.size() && isPreserved; ++index) {
        isPreserved = preservedViews[index].viewId == previewViews[index].viewId
            && preservedViews[index].appliedHead == previewViews[index].appliedHead;
    }
    const bool emptyResultValid = GetCaseResult(isPreserved,
        "EmptyResult completes once on owner thread and preserves Root binding, preview and graph without publishing a scope");
    // 探针只用于读取状态；先分离，避免它的清理进展使同一次 Stop 额外推进 Crop。
    if (!session.DetachFeature(*probe)) return false;
    // 从这里开始只重试 Stop；不泵普通 tick，也不插入业务恢复来推进关闭事务。
    const auto deadline = std::chrono::steady_clock::now() + retryTimeout;
    bool stopped = false;
    do {
        stopped = session.Stop();
        if (stopped) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    const bool converged = stopped && std::chrono::steady_clock::now() <= deadline
        && session.GetIsStopped() && feature->GetDocuments().empty();
    if (!converged) {
        std::cerr << "EmptyResult Stop exceeded the absolute 30 second deadline; documents="
            << feature->GetDocuments().size() << '\n';
        // 先固定失败，再单独 Detach 收尾；收尾成功不能覆盖 Stop 活锁断言。
        const auto cleanupDeadline = std::chrono::steady_clock::now() + retryTimeout;
        while (!session.DetachFeature(*feature) && std::chrono::steady_clock::now() < cleanupDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        (void)session.Stop();
    }
    return emptyResultValid && converged && completed->count == 1 && completed->isOwnerThread
        && completed->result.failureReason == CropFailure::EmptyResult;
}

bool GetMeshRootLifecycle()
{
    VtkAppHostSession session(GetCropSessionConfig());auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();
    if(!session.BuildSession()||!session.AttachFeature(feature)||!session.AttachFeature(probe))return false;
    const auto* primary=session.GetPrimaryEndpoint();const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if(!primary||!timer)return false;
    for(const auto* endpoint:{primary,timer}){endpoint->renderWindow->SetOffScreenRendering(1);endpoint->renderWindow->SetSize(120,120);}
    HostInternal::TimerConfig config;config.isTimerEnabled=true;config.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session, config)||!HostInternal::ActivateSession(session))return false;
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<2000;++poll){if(done())return true;SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        return done();
    };
    bool loaded=false,loadOk=false;if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return false;
    auto cube=vtkSmartPointer<vtkCubeSource>::New();cube->SetXLength(4);cube->SetYLength(4);cube->SetZLength(4);cube->Update();
    if(!CropHostTestAccess::SetMeshInput(*feature, cube->GetOutput()))return false;
    auto target=GetCropTarget();target.inputBinding=std::string(cropInputBinding);target.targetViews.viewIds.push_back("crop-timer");
    if(!GetCaseResult(!CropHostTestAccess::StartWidget(*feature, target)&&!feature->GetHistory().documentId,
        "Legacy widget Start rejects a new source before creating any Root"))return false;
    const auto meshBinding=probe->m_data->GetDataBinding(probe->m_data->GetDataGraph(),cropInputBinding);
    CropDocumentRequest create;create.action=CropDocumentAction::CreateDocument;create.requestId=CropHostFeature::CreateRequestId();
    create.target=target;create.sourceRevision=meshBinding->target;const auto created=feature->SendRequest(create);
    if(!created||!wait([&]{const auto out=feature->GetDocumentOutcome(created.documentId,create.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    const auto initial=feature->GetHistory();
    auto retarget=target;retarget.targetViews.viewIds={"crop-timer"};
    if(!GetCaseResult(!CropHostTestAccess::StartWidget(*feature, retarget)
        &&feature->GetHistory().stateRevision==initial.stateRevision&&CropHostTestAccess::GetViewPreviews(*feature).size()==2,
        "Legacy widget Start rejects target replacement without changing the established views"))return false;
    if(!wait([&]{for(const auto& id:target.targetViews.viewIds){const auto input=probe->GetViewService(id)->GetRenderInputStamp();if(!input||input->dataRevision!=initial.sourceRevision)return false;}return true;}))return false;
    CropEditRequest append;append.documentId=initial.documentId;append.requestId=CropHostFeature::CreateRequestId();
    append.expectedRevision=feature->GetState().history.stateRevision;append.kind=CropEditKind::Append;append.nodeId=initial.rootNodeId;
    append.operation.geometryType=CropShape::Plane;append.operation.planeNormalInInputModel={1,0,0};
    const auto edit=feature->SendRequest(append);
    if(!edit||!wait([&]{const auto out=feature->GetOutcome(initial.documentId,append.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    if(!wait([&]{const auto views=CropHostTestAccess::GetViewPreviews(*feature);return views.size()==2&&std::all_of(views.begin(),views.end(),
        [&](const auto& view){return view.renderedHead==edit.nodeId;});}))return false;
    // 不泵送 owner tick，公共入口一次接纳超过旧 256 门槛的连续编辑。
    const auto queuedRevision=feature->GetHistory().stateRevision;
    struct Burst final {
        std::vector<CropRequestId> ids;
        std::vector<CropNodeId> nodes=std::vector<CropNodeId>(300,0);
        std::vector<int> completed=std::vector<int>(300,0);
        bool outcomesValid=true;
    };
    const auto burst=std::make_shared<Burst>();
    for(std::size_t index=0;index<burst->completed.size();++index) {
        CropEditRequest appending;appending.documentId=initial.documentId;
        appending.requestId=CropHostFeature::CreateRequestId();appending.expectedRevision=queuedRevision;
        appending.kind=CropEditKind::Append;appending.nodeId=initial.rootNodeId;
        appending.operation=append.operation;
        burst->ids.push_back(appending.requestId);
        const auto admitted=feature->SendRequest(appending,[burst,index](CropEditOutcome outcome) {
            ++burst->completed[index];
            burst->outcomesValid=burst->outcomesValid&&outcome.requestId==burst->ids[index]&&outcome.nodeId==burst->nodes[index]
                &&outcome.status==CropEditStatus::Succeeded;
        });
        if(!admitted)return GetCaseResult(false,"Crop Host accepts a burst above 256 pending edits");
        burst->nodes[index]=admitted.nodeId;
    }
    if(!wait([&]{return std::all_of(burst->completed.begin(),burst->completed.end(),[](int count){return count!=0;});}))return false;
    if(!GetCaseResult(burst->outcomesValid&&std::all_of(burst->completed.begin(),burst->completed.end(),[](int count){return count==1;})
        &&feature->GetHistory().appliedHead==burst->nodes.back()&&feature->GetHistory().totalNodeCount==302,
        "queued Host edits keep every outcome and the final requested branch"))return false;
    CropBuildResult built;
    for(int round=0;round<2;++round) {
        CropBuildRequest build;build.documentId=initial.documentId;build.nodeId=edit.nodeId;build.requestId=CropHostFeature::CreateRequestId();
        build.expectedRevision=feature->GetState().history.stateRevision;int count=0;
        if(!feature->SendRequest(build,[&](auto value){built=std::move(value);++count;})||!wait([&]{return count!=0;})
            ||count!=1||!built.isSucceeded||built.sourceRevision!=initial.sourceRevision)return false;
    }
    auto output=probe->m_data->GetSurfaceMesh(probe->m_data->GetDataGraph(),built.outputRevision);
    if(!output||!output->mesh||output->mesh->GetNumberOfCells()==0)return false;
    vtkSmartPointer<vtkDataArray> points=output->mesh->GetPoints()->GetData();output.reset();
    CropDocumentRequest returning;returning.documentId=initial.documentId;returning.requestId=CropHostFeature::CreateRequestId();
    returning.expectedRevision=feature->GetState().history.stateRevision;int returned=0;CropDocumentOutcome terminal;
    if(!feature->SendRequest(returning,[&](auto value){terminal=std::move(value);++returned;})
        ||!wait([&]{return FeatureInternal::GetLifetimeState(*probe->m_data, built.scopeId).status==DataLifetimeStatus::Releasing;}))return false;
    if(returned||feature->GetHistory().results.empty())return false;
    points=nullptr;
    if(!wait([&]{return returned!=0;})||returned!=1||terminal.status!=CropEditStatus::Succeeded
        ||feature->GetHistory().appliedHead!=initial.rootNodeId||!feature->GetHistory().results.empty())return false;
    for(const auto& view:CropHostTestAccess::GetViewPreviews(*feature))if(view.appliedHead!=initial.rootNodeId)return false;
    const bool detached=wait([&]{return session.DetachFeature(*feature);});
    return detached&&session.DetachFeature(*probe)&&session.Stop();
}

bool GetPendingCropCancelRouting()
{
    VtkAppHostSession a(GetCropSessionConfig()), b(GetCropSessionConfig());
    auto cropA = std::make_shared<CropHostFeature>();
    auto cropB = std::make_shared<CropHostFeature>();
    auto ordinary = std::make_shared<OrdinaryCancelActionProbe>();
    auto prepare = [](VtkAppHostSession& session,const std::shared_ptr<CropHostFeature>& crop) {
        if (!session.BuildSession() || !session.AttachFeature(crop)) return false;
        const auto* primary = session.GetPrimaryEndpoint();
        const auto* timer = session.GetRenderViewEndpoint("crop-timer");
        if (!primary || !timer) return false;
        for (const auto* view : {primary,timer}) {
            view->renderWindow->SetOffScreenRendering(1);
            view->renderWindow->SetSize(100,100);
        }
        HostInternal::TimerConfig config;
        config.isTimerEnabled = true;
        config.targetView = {"crop-timer",false,HostRenderViewRole::Auxiliary};
        if (!HostInternal::SetSessionTimer(session, config) || !HostInternal::ActivateSession(session)) return false;
        bool loaded=false, loadOk=false;
        if (!SendReload(session,loaded,loadOk)) return false;
        for (int poll=0; poll<1500 && !loaded; ++poll) {
            SendTicks(*timer,1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return loaded && loadOk;
    };
    if (!prepare(a,cropA) || !prepare(b,cropB) || !a.AttachFeature(ordinary)) return false;
    const auto controller = a.GetInteractionController();
    if (!controller) return false;
    const auto actions = controller->GetActions();
    ActionContext primaryAction;
    primaryAction.viewId = "crop-primary";
    const bool ordinaryWorks = std::any_of(actions.begin(),actions.end(),[&](const auto& action) {
        return action.ownerId == ordinary->GetFeatureId() && action.actionId == OrdinaryCancelActionProbe::actionId;
    }) && controller->Trigger(OrdinaryCancelActionProbe::actionId,primaryAction).GetAdmission() == ActionAdmissionStatus::Accepted
       && ordinary->calls == 1;

    const auto open = [](VtkAppHostSession& session,CropHostFeature& crop) {
        const auto source = session.GetImageDescriptor();
        if (!source) return CropDocumentAdmission{};
        CropDocumentRequest request;
        request.action = CropDocumentAction::CreateDocument;
        request.requestId = CropHostFeature::CreateRequestId();
        request.target = GetCropTarget();
        request.sourceRevision = source->dataRevision;
        return CropHostTestAccess::StartInitialDocument(crop,std::move(request),{});
    };
    const auto close = [](CropHostFeature& crop,CropDocumentId document,std::uint64_t revision) {
        CropDocumentRequest request;
        request.action = CropDocumentAction::CloseDocument;
        request.documentId = document;
        request.expectedRevision = revision;
        request.requestId = CropHostFeature::CreateRequestId();
        return crop.SendRequest(request).isAccepted;
    };
    const auto pendingA = open(a,*cropA);
    const auto pendingB = open(b,*cropB);
    if (!pendingA || !pendingB) return false;
    int cancelledA = 0;
    // Only A opts in. Both independent sessions use identical view IDs.
    CropHostTestAccess::SetPendingViewCancelHandler(*cropA,[&](CropDocumentId document,std::uint64_t revision) {
        if (document != pendingA.documentId || revision != pendingA.stateRevision) return false;
        if (!close(*cropA,document,revision)) return false;
        ++cancelledA;
        return true;
    });
    const auto remainsPending = [](const CropHostFeature& crop,const CropDocumentAdmission& pending) {
        return CropHostTestAccess::GetOpeningPhase(crop,pending.documentId) == CropOpeningPhase::Pending
            && !crop.GetState().history.documentId;
    };
    const auto* viewA = a.GetPrimaryEndpoint();
    const auto* outsideA = a.GetRenderViewEndpoint("crop-timer");
    const auto* viewB = b.GetPrimaryEndpoint();
    if (!viewA || !outsideA || !viewB) return false;
    const auto pressKey = [](const HostRenderViewEndpoint& endpoint,char code,const char* symbol) {
        const auto* size = endpoint.renderWindow->GetSize();
        auto* input = endpoint.interactor;
        input->SetEventPosition(size[0]/2,size[1]/2);
        input->SetKeyEventInformation(0,0,code,0,symbol);
        return input->InvokeEvent(vtkCommand::KeyPressEvent) != 0;
    };
    const auto sendKey = [&](const HostRenderViewEndpoint& endpoint,char code,const char* symbol) {
        const bool handled = pressKey(endpoint,code,symbol);
        endpoint.interactor->InvokeEvent(vtkCommand::KeyReleaseEvent);
        return handled;
    };
    (void)sendKey(*outsideA,27,"Escape");
    const bool nonTargetPreserved = cancelledA==0 && remainsPending(*cropA,pendingA);
    (void)sendKey(*viewB,27,"Escape");
    const bool runtimePreserved = cancelledA==0 && remainsPending(*cropA,pendingA) && remainsPending(*cropB,pendingB);

    const auto selectModelTransform = [&] {
        HostToolSetRequest transform;
        transform.targetView.viewId = "crop-primary";
        transform.toolMode = HostToolMode::ModelTransform;
        return a.SendRequest(std::move(transform)).status == HostAdmissionStatus::Accepted;
    };
    const bool modeAccepted = selectModelTransform();
    sendKey(*viewA,'J',"J");
    const bool modelSample = ordinary->sampledMode == ToolMode::ModelTransform;
    const bool firstEscape = sendKey(*viewA,27,"Escape");
    sendKey(*viewA,'J',"J");
    const bool navigationSample = ordinary->sampledMode == ToolMode::Navigation;
    const bool pendingAfterNavigation = cancelledA==0 && remainsPending(*cropA,pendingA);
    const bool navigationFirst = modeAccepted && modelSample && firstEscape && navigationSample && pendingAfterNavigation;
    const bool secondEscape = sendKey(*viewA,27,"Escape");
    const bool pendingSecond = secondEscape && cancelledA==1
        && !cropA->GetState().history.documentId && remainsPending(*cropB,pendingB);
    std::cout << "PENDING_CANCEL_ROUTING setMode=" << modeAccepted << " model=" << modelSample
        << " navigationEscape=" << firstEscape << " navigation=" << navigationSample
        << " stillPending=" << pendingAfterNavigation << " cancelEscape=" << secondEscape
        << " cancelledA=" << cancelledA << " secondRuntimePending=" << remainsPending(*cropB,pendingB) << '\n';
    const bool startedCleanupTest = selectModelTransform();
    int cleanupBroadcasts = 0;
    bool reentryRejected = false;
    ordinary->onCancel = [&](const InteractionEvent& event) {
        if (++cleanupBroadcasts != 1 || event.toolMode != ToolMode::ModelTransform) return;
        reentryRejected = controller->Trigger("interaction.cancel",primaryAction).GetAdmission()
            == ActionAdmissionStatus::Rejected;
    };
    // Hold Escape's release until after probing the next ordinary input:
    // a stale reset must not be consumed before the user selects a new tool.
    const bool cleanupEscape = pressKey(*viewA,27,"Escape");
    const bool guardedCleanup = cleanupEscape && cleanupBroadcasts == 1 && reentryRejected;

    std::optional<ToolMode> modeBeforeReselection;
    ordinary->onCancel = [&](const InteractionEvent& event) { modeBeforeReselection = event.toolMode; };
    const bool reselected = selectModelTransform();
    int unrelatedCleanup = 0;
    ordinary->onCancel = [&](const InteractionEvent&) { ++unrelatedCleanup; };
    ordinary->sampledMode.reset();
    const bool unrelatedInput = sendKey(*viewA,'J',"J");
    const bool nextInputPreserved = unrelatedInput && ordinary->sampledMode == ToolMode::ModelTransform
        && unrelatedCleanup == 0;
    ordinary->sampledMode.reset();
    const bool modelStillActive = sendKey(*viewA,'J',"J") && ordinary->sampledMode == ToolMode::ModelTransform
        && unrelatedCleanup == 0;
    ordinary->onCancel = {};
    viewA->interactor->SetKeyEventInformation(0,0,27,0,"Escape");
    viewA->interactor->InvokeEvent(vtkCommand::KeyReleaseEvent);
    const bool navigationCleanup = GetCaseResult(startedCleanupTest && guardedCleanup && reselected
        && modeBeforeReselection == ToolMode::Navigation && nextInputPreserved && modelStillActive,
        "Navigation cleanup rejects synchronous SPI Escape reentry and leaves no reset for ordinary input");
    std::cout << "NAVIGATION_CLEANUP_REENTRY broadcasts=" << cleanupBroadcasts
        << " rejected=" << reentryRejected << " navigationBeforeReselection="
        << (modeBeforeReselection == ToolMode::Navigation) << " unrelatedCleanup=" << unrelatedCleanup
        << " modelStillActive=" << modelStillActive << '\n';

    const auto* viewSize = viewA->renderWindow->GetSize();
    auto* interactor = viewA->interactor;
    interactor->SetEventInformation(viewSize[0]/2,viewSize[1]/2);
    ordinary->capturePress = true;
    const bool captured = interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent) != 0;
    ordinary->capturePress = false;
    int captureCancels = 0;
    bool captureReentryBlocked = false;
    ordinary->onCancel = [&](const InteractionEvent& event) {
        if (++captureCancels != 1 || !event.isUserCancel || event.toolMode != ToolMode::ModelTransform) return;
        const auto reentry = controller->Trigger("interaction.cancel",primaryAction);
        captureReentryBlocked = reentry.GetAdmission() == ActionAdmissionStatus::Rejected
            || reentry.GetFinalStatus() == ActionFinalStatus::Failed;
    };
    const bool captureEscape = pressKey(*viewA,27,"Escape");
    const bool captureCleanup = captureCancels == 1 && captureReentryBlocked;
    ordinary->sampledMode.reset();
    const bool afterCaptureInput = sendKey(*viewA,'J',"J") && ordinary->sampledMode == ToolMode::ModelTransform;
    ordinary->sampledMode.reset();
    const bool captureModelStillActive = sendKey(*viewA,'J',"J")
        && ordinary->sampledMode == ToolMode::ModelTransform && captureCancels == 1;
    ordinary->onCancel = {};
    interactor->SetKeyEventInformation(0,0,27,0,"Escape");
    interactor->InvokeEvent(vtkCommand::KeyReleaseEvent);
    interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    const bool noCaptureReset = GetCaseResult(captured && captureEscape && captureCleanup
        && afterCaptureInput && captureModelStillActive,
        "Capture Escape rejects synchronous SPI Escape reentry and leaves no reset for ordinary input");
    std::cout << "CAPTURE_CANCEL_REENTRY captured=" << captured << " escape=" << captureEscape
        << " reentryBlocked=" << captureReentryBlocked << " broadcasts=" << captureCancels
        << " modelStillActive=" << captureModelStillActive << '\n';

    const bool ordinaryUnaffected = ordinaryWorks && ordinary->calls==1;
    if (remainsPending(*cropA,pendingA)) (void)close(*cropA,pendingA.documentId,pendingA.stateRevision);
    const bool closedB = close(*cropB,pendingB.documentId,pendingB.stateRevision);
    for (int i=0; i<10; ++i) {
        SendTicks(*outsideA,1);
        if (const auto* timer = b.GetRenderViewEndpoint("crop-timer")) SendTicks(*timer,1);
    }
    const bool stoppedA = a.Stop();
    const bool stoppedB = b.Stop();
    const bool nonTarget = GetCaseResult(nonTargetPreserved,"Pending crop Escape ignores a non-target view");
    const bool runtime = GetCaseResult(runtimePreserved && pendingSecond,"Pending crop Escape stays inside its independent Host runtime");
    const bool navigation = GetCaseResult(navigationFirst,"Escape restores ModelTransform to Navigation before pending crop cancellation");
    const bool spi = GetCaseResult(ordinaryUnaffected,"An ordinary SPI action keeps registration, enumeration and explicit triggering");
    return nonTarget && runtime && navigation && navigationCleanup && noCaptureReset && spi && closedB && stoppedA && stoppedB;
}

bool GetMultiDocumentLifecycle(bool dependencyStop=false)
{
    VtkAppHostSession session(GetCropSessionConfig());auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();auto gate=std::make_shared<DocumentFeatureGate>(feature);
    if(!session.BuildSession()||!session.AttachFeature(gate)||!session.AttachFeature(probe))return false;
    const auto* primary=session.GetPrimaryEndpoint();const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if(!primary||!timer)return false;
    for(const auto* endpoint:{primary,timer}){endpoint->renderWindow->SetOffScreenRendering(1);endpoint->renderWindow->SetSize(100,100);}
    HostInternal::TimerConfig config;config.isTimerEnabled=true;config.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session, config)||!HostInternal::ActivateSession(session))return false;
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<2500;++poll){if(done())return true;SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        return done();
    };
    const auto check=[](bool value,const char* text){return GetCaseResult(value,text);};
    bool loaded=false,loadOk=false;if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return false;
    const auto root=probe->m_data->GetPrimaryImage();auto imageTarget=GetCropTarget();imageTarget.targetViews.viewIds.push_back("crop-timer");
    const auto open=[&](CropDocumentRequest request) {
        const auto admission=feature->SendRequest(request);
        if(!admission){std::cerr<<"multi-document admission failure="<<int(admission.failureReason)<<" action="<<int(request.action)<<'\n';return CropDocumentId{};}
        const auto replay=feature->SendRequest(request);
        if(!replay.isReplay||replay.documentId!=admission.documentId||!wait([&]{const auto out=feature->GetDocumentOutcome(admission.documentId,request.requestId);
            return out&&out->status!=CropEditStatus::Queued;})){std::cerr<<"multi-document replay/wait failure action="<<int(request.action)<<" replay="<<replay.isReplay<<'\n';return CropDocumentId{};}
        const auto outcome=feature->GetDocumentOutcome(admission.documentId,request.requestId);
        if(!outcome||outcome->status!=CropEditStatus::Succeeded) {
            std::cerr<<"multi-document open failure="<<(outcome?int(outcome->failureReason):-1)<<'\n';return CropDocumentId{};
        }
        return admission.documentId;
    };
    CropDocumentRequest createA;createA.action=CropDocumentAction::CreateDocument;createA.requestId=CropHostFeature::CreateRequestId();
    createA.target=imageTarget;createA.sourceRevision=root->data->self;
    const auto a=open(createA);if(!check(a&&feature->GetDocuments()==std::vector<CropDocumentId>{a},"Explicit CreateDocument adopts one frozen image Root"))return false;
    const auto edit=[&](CropDocumentId id,double center) {
        const auto history=feature->GetHistory(id);CropEditRequest request;request.documentId=id;request.requestId=CropHostFeature::CreateRequestId();
        request.expectedRevision=history.stateRevision;request.kind=CropEditKind::Append;request.nodeId=history.rootNodeId;
        request.operation.geometryType=CropShape::Plane;request.operation.planeNormalInInputModel={1,0,0};request.operation.planeCenterInInputModel={center,0,0};
        const auto accepted=feature->SendRequest(request);if(!accepted||!wait([&]{const auto out=feature->GetOutcome(id,request.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return CropNodeId{};
        return accepted.nodeId;
    };
    const auto build=[&](CropDocumentId id,CropNodeId node,CropBuildRequest& request,CropBuildResult& result) {
        request.documentId=id;request.nodeId=node;request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=feature->GetHistory(id).stateRevision;
        if(!feature->SendRequest(request)||!wait([&]{const auto out=feature->GetBuildOutcome(id,request.requestId);return out&&out->status!=CropEditStatus::Queued;}))return false;
        const auto out=feature->GetBuildOutcome(id,request.requestId);result=out->result;return result.isSucceeded;
    };
    double bounds[6];root->image->GetBounds(bounds);const auto nodeA=edit(a,(bounds[0]+bounds[1])*0.5);
    CropBuildRequest buildA,buildB;CropBuildResult resultA,resultB;
    if(!check(nodeA&&build(a,nodeA,buildA,resultA),"First document publishes its protected result"))return false;
    auto cube=vtkSmartPointer<vtkCubeSource>::New();cube->SetXLength(4);cube->SetYLength(4);cube->SetZLength(4);cube->Update();
    if(!CropHostTestAccess::SetMeshInput(*feature, cube->GetOutput()))return false;
    auto meshTarget=imageTarget;meshTarget.inputBinding=std::string(cropInputBinding);
    const auto meshBinding=probe->m_data->GetDataBinding(probe->m_data->GetDataGraph(),cropInputBinding);
    CropDocumentRequest createB;createB.action=CropDocumentAction::CreateDocument;createB.requestId=CropHostFeature::CreateRequestId();
    createB.target=meshTarget;createB.sourceRevision=meshBinding->target;
    auto stale=createB;++stale.sourceRevision->generation;
    const auto before=feature->GetHistory(a);
    if(!check(feature->SendRequest(stale).failureReason==CropFailure::SourceMismatch&&feature->GetHistory().documentId==a
        &&feature->GetHistory(a).stateRevision==before.stateRevision,"Rejected CreateDocument preserves the existing tree and result"))return false;
    if(!dependencyStop) {
        // The first failure rejects activity preparation; the second rejects its
        // immediate compensation. No success is allowed until rollback retries.
        gate->control->activeFailures=2;
        const auto failed=feature->SendRequest(createB);
        const auto pending=feature->GetDocumentOutcome(failed.documentId,createB.requestId);
        if(!check(failed&&pending&&pending->status==CropEditStatus::Queued&&feature->GetHistory().documentId==a,
            "Failed activity preparation retains a pending operation until compensation can run"))return false;
        if(!wait([&]{const auto out=feature->GetDocumentOutcome(failed.documentId,createB.requestId);return out&&out->status==CropEditStatus::Failed;}))return false;
        if(!check(feature->GetDocuments().size()==1&&feature->GetHistory(a).stateRevision==before.stateRevision,
            "Activity compensation preserves the old document and discards the failed candidate"))return false;
        createB.requestId=CropHostFeature::CreateRequestId();gate->control->rejectTransition=true;
        const auto denied=feature->SendRequest(createB);gate->control->rejectTransition=false;
        const auto terminal=feature->GetDocumentOutcome(denied.documentId,createB.requestId);
        if(!check(denied&&terminal&&terminal->status==CropEditStatus::Failed&&terminal->failureReason==CropFailure::PrecisionNotMet
            &&feature->GetHistory().documentId==a&&feature->GetHistory(a).results.size()==1,
            "Synchronous candidate failure restores activity and preserves the specific precision error"))return false;
        createB.requestId=CropHostFeature::CreateRequestId();
    }
    const auto b=open(createB);
    if(!check(b&&b!=a&&feature->GetDocuments().size()==2&&feature->GetHistory(a).appliedHead==nodeA
        &&feature->GetHistory(a).results.size()==1&&FeatureInternal::GetLifetimeState(*probe->m_data, resultA.scopeId).status==DataLifetimeStatus::Published,
        "Switching to a mesh document preserves the first document's protected result"))return false;
    const auto nodeB=edit(b,0);
    if(!check(nodeB&&build(b,nodeB,buildB,resultB)&&resultB.sourceRevision==*meshBinding->target,"Second document materializes from its own mesh Root"))return false;
    if(!check(feature->SendRequest(buildA).isReplay,"Inactive document replays its retained build without another publication"))return false;
    if(dependencyStop) {
        auto derivedTarget=meshTarget;derivedTarget.inputBinding="analysis.crop.active";
        CropDocumentRequest consumer;consumer.action=CropDocumentAction::CreateDocument;consumer.requestId=CropHostFeature::CreateRequestId();
        consumer.target=derivedTarget;consumer.sourceRevision=resultB.outputRevision;
        const auto c=open(consumer);
        if(!check(c&&feature->GetDocuments().size()==3&&feature->GetHistory(c).sourceRevision==resultB.outputRevision,
            "A third document holds a registered Root dependency on the second result"))return false;
        bool stopped=false;
        for(int poll=0;poll<2500&&!stopped;++poll){stopped=session.Stop();if(!stopped)std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        return check(stopped&&feature->GetDocuments().empty(),"Session Stop resolves dependent document roots and their remaining primary bindings");
    }
    auto output=probe->m_data->GetSurfaceMesh(probe->m_data->GetDataGraph(),resultB.outputRevision);
    if(!output)return false;vtkSmartPointer<vtkDataArray> held=output->mesh->GetPoints()->GetData();output.reset();
    CropDocumentRequest activate;activate.action=CropDocumentAction::ActivateDocument;activate.documentId=a;
    activate.expectedRevision=feature->GetHistory(a).stateRevision;activate.requestId=CropHostFeature::CreateRequestId();activate.target=imageTarget;
    auto wrong=activate;++wrong.expectedRevision;
    if(!check(feature->SendRequest(wrong).failureReason==CropFailure::StateVersionMismatch&&feature->GetHistory().documentId==b,
        "Stale ActivateDocument leaves the current document visible"))return false;
    if(!check(open(activate)==a&&feature->GetHistory().appliedHead==nodeA&&feature->GetHistory(b).results.size()==1,
        "ActivateDocument restores the fixed Root path while retaining both result owners"))return false;
    CropPruneRequest prune;prune.nodeIds={nodeB};
    CropDocumentRequest returning;returning.documentId=b;returning.requestId=CropHostFeature::CreateRequestId();returning.expectedRevision=feature->GetHistory(b).stateRevision;
    if(!feature->SendRequest(returning)||!wait([&]{return FeatureInternal::GetLifetimeState(*probe->m_data, resultB.scopeId).status==DataLifetimeStatus::Releasing;}))return false;
    if(!check(feature->GetHistory().documentId==a&&!feature->GetPruneImpact(b,prune).blockers.empty()
        &&probe->GetViewService("crop-primary")->GetRenderInputStamp()->dataRevision==root->data->self,
        "Inactive Return waits for its bare array without taking over the current views"))return false;
    held=nullptr;
    if(!wait([&]{const auto out=feature->GetDocumentOutcome(b,returning.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    if(!check(feature->GetHistory(b).results.empty()&&feature->GetHistory(a).results.size()==1,
        "Inactive resource release removes only its own result protection"))return false;
    for(const auto id:{b,a}) {
        CropDocumentRequest close;close.action=CropDocumentAction::CloseDocument;close.documentId=id;
        close.requestId=CropHostFeature::CreateRequestId();close.expectedRevision=feature->GetHistory(id).stateRevision;
        if(!feature->SendRequest(close)||!wait([&]{const auto out=feature->GetDocumentOutcome(id,close.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    }
    if(!check(feature->GetDocuments().empty(),"Both materialized documents closed independently"))return false;
    std::vector<CropDocumentId> documents;
    for(int index=0;index<32;++index) {
        auto request=createA;request.requestId=CropHostFeature::CreateRequestId();const auto id=open(request);
        if(!id)return false;documents.push_back(id);
    }
    auto overflow=createA;overflow.requestId=CropHostFeature::CreateRequestId();
    if(!check(feature->SendRequest(overflow).failureReason==CropFailure::ResourceLimit&&feature->GetDocuments().size()==32,
        "The 33rd live document is rejected without evicting another Root"))return false;
    for(int index=0;index<18;++index) {
        CropDocumentRequest close;close.action=CropDocumentAction::CloseDocument;close.documentId=documents[index];
        close.requestId=CropHostFeature::CreateRequestId();close.expectedRevision=feature->GetHistory(close.documentId).stateRevision;
        if(!feature->SendRequest(close)||!wait([&]{const auto out=feature->GetDocumentOutcome(close.documentId,close.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    }
    const auto oldOpen=feature->GetDocumentOutcome(a,createA.requestId);
    const auto oldBuild=feature->GetBuildOutcome(a,buildA.requestId);
    if(!check(oldOpen&&oldOpen->failureReason==CropFailure::RequestExpired&&oldBuild&&oldBuild->result.failureReason==CropFailure::RequestExpired
        &&feature->SendRequest(createA).failureReason==CropFailure::RequestExpired,
        "Evicting closed document ledgers retains request tombstones across command kinds"))return false;
    overflow.requestId=CropHostFeature::CreateRequestId();
    if(!check(open(overflow)!=0&&feature->GetDocuments().size()==15,"Closing a document frees live capacity with a fresh identity"))return false;
    return check(wait([&]{return session.DetachFeature(*gate);})&&session.DetachFeature(*probe)&&session.Stop(),
        "Closing all documents releases their trees and leaves the Feature detachable");
}

bool GetArchiveRestoreCase(bool meshCase)
{
    VtkAppHostSession session(GetCropSessionConfig());auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();auto gate=std::make_shared<DocumentFeatureGate>(feature);
    if(!session.BuildSession()||!session.AttachFeature(gate)||!session.AttachFeature(probe))return false;
    const auto* primary=session.GetPrimaryEndpoint();const auto* timer=session.GetRenderViewEndpoint("crop-timer");if(!primary||!timer)return false;
    for(const auto* endpoint:{primary,timer}){endpoint->renderWindow->SetOffScreenRendering(1);endpoint->renderWindow->SetSize(100,100);}
    HostInternal::TimerConfig config;config.isTimerEnabled=true;config.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session, config)||!HostInternal::ActivateSession(session))return false;
    const auto wait=[&](const std::function<bool()>& done){for(int poll=0;poll<2500;++poll){if(done())return true;SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));}return done();};
    const auto check=[](bool value,const char* text){return GetCaseResult(value,text);};
    bool loaded=false,loadOk=false;if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return false;
    auto target=GetCropTarget();target.targetViews.viewIds.push_back("crop-timer");
    if(meshCase){auto cube=vtkSmartPointer<vtkCubeSource>::New();cube->SetXLength(4);cube->SetYLength(4);cube->SetZLength(4);cube->Update();
        if(!CropHostTestAccess::SetMeshInput(*feature, cube->GetOutput()))return false;target.inputBinding=std::string(cropInputBinding);}
    const auto sourceBinding=probe->m_data->GetDataBinding(probe->m_data->GetDataGraph(),target.inputBinding);
    CropDocumentRequest create;create.action=CropDocumentAction::CreateDocument;create.requestId=CropHostFeature::CreateRequestId();
    create.target=target;create.sourceRevision=sourceBinding->target;const auto created=feature->SendRequest(create);
    if(!created||!wait([&]{const auto out=feature->GetDocumentOutcome(created.documentId,create.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return false;
    auto initial=feature->GetHistory();
    if(!wait([&]{return probe->GetViewService("crop-primary")->GetRenderInputStamp()->dataRevision==initial.sourceRevision;}))return false;
    CropVectorDouble3Array center{};
    if(!meshCase) {
        const auto data=probe->m_data->GetData(probe->m_data->GetDataGraph(),initial.sourceRevision);
        const auto payload=std::dynamic_pointer_cast<const ImageGrid3DPayload>(data->payload);
        const auto& geometry=payload->GetGeometry();center=geometry.origin;
        for(int row=0;row<3;++row)for(int column=0;column<3;++column)
            center[row]+=geometry.direction[row*3+column]*geometry.spacing[column]
                *(0.5*geometry.extent[2*column]+0.5*geometry.extent[2*column+1]);
    }
    const auto edit=[&](int axis) {
        CropEditRequest request;request.documentId=initial.documentId;request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=feature->GetHistory().stateRevision;
        request.kind=CropEditKind::Append;request.nodeId=initial.rootNodeId;request.operation.geometryType=CropShape::Plane;
        request.operation.planeNormalInInputModel={0,0,0};request.operation.planeNormalInInputModel[axis]=1;
        request.operation.planeCenterInInputModel=center;
        const auto accepted=feature->SendRequest(request);if(!accepted)return CropNodeId{};
        if(!check(!feature->GetArchive(initial.documentId),"Archive query excludes an uncommitted edit"))return CropNodeId{};
        if(!wait([&]{const auto out=feature->GetOutcome(initial.documentId,request.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return CropNodeId{};
        return accepted.nodeId;
    };
    const auto resultNode=edit(0),previewNode=edit(1);if(!resultNode||!previewNode)return false;
    CropBuildRequest build;build.documentId=initial.documentId;build.nodeId=resultNode;build.requestId=CropHostFeature::CreateRequestId();build.expectedRevision=feature->GetHistory().stateRevision;
    if(!check(build.options.availableRamBytes==0,"Build defaults to an automatic RAM budget"))return false;
    auto limitedBuild=build;limitedBuild.requestId=CropHostFeature::CreateRequestId();limitedBuild.options.availableRamBytes=1;
    const auto limitedBuildAdmission=feature->SendRequest(limitedBuild);
    if(!limitedBuildAdmission||!wait([&]{const auto out=feature->GetBuildOutcome(initial.documentId,limitedBuild.requestId);return out&&out->status!=CropEditStatus::Queued;}))return false;
    const auto limitedBuildOutcome=feature->GetBuildOutcome(initial.documentId,limitedBuild.requestId);
    if(!check(limitedBuildOutcome&&limitedBuildOutcome->result.failureReason==CropFailure::LowRam
        &&!GetDataRevisionRefValid(limitedBuildOutcome->result.outputRevision)&&feature->GetHistory().results.empty(),
        "Explicit low build budget rejects allocation without publishing a result"))return false;
    build.expectedRevision=feature->GetHistory().stateRevision;
    const auto buildAdmission=feature->SendRequest(build);
    if(!buildAdmission||!wait([&]{const auto out=feature->GetBuildOutcome(initial.documentId,build.requestId);return out&&out->status!=CropEditStatus::Queued;})) {
        std::cerr<<"Archive fixture build admission/finalization: "<<static_cast<int>(buildAdmission.failureReason)<<"\n";return false;
    }
    const auto buildOutcome=feature->GetBuildOutcome(initial.documentId,build.requestId);
    if(!buildOutcome||buildOutcome->status!=CropEditStatus::Succeeded){std::cerr<<"Archive fixture build failure: "
        <<(buildOutcome?static_cast<int>(buildOutcome->result.failureReason):-1)<<"\n";return false;}
    const auto saved=feature->GetArchive(initial.documentId);if(!saved||!saved->result){std::cerr<<"Archive fixture snapshot absent\n";return false;}
    if(!check(saved->result->options.availableRamBytes==0&&feature->SendRequest(build).isReplay,
        "Automatic budget policy survives archive capture and exact request replay"))return false;
    const auto makeRestore=[&] {
        CropDocumentRequest request;request.action=CropDocumentAction::RestoreDocument;request.requestId=CropHostFeature::CreateRequestId();
        request.target=target;request.sourceRevision=saved->sourceRevision;request.archive=*saved;return request;
    };
    const auto awaitOutcome=[&](CropDocumentId id,CropRequestId request) {
        return wait([&]{const auto out=feature->GetDocumentOutcome(id,request);return out&&out->status!=CropEditStatus::Queued;});
    };
    auto bad=makeRestore();bad.archive->coordinateFrame="wrong-frame";
    const auto unchanged=feature->GetHistory();
    if(!check(feature->SendRequest(bad).failureReason==CropFailure::SourceMismatch&&feature->GetHistory().stateRevision==unchanged.stateRevision,
        "Archive source mismatch leaves the old tree and result untouched"))return false;
    bad=makeRestore();bad.archive->nodes.front().parentNodeId=bad.archive->nodes.front().nodeId;
    if(!check(feature->SendRequest(bad).failureReason==CropFailure::BadInput,"Archive parent-cycle rejection is atomic"))return false;
    bad=makeRestore();bad.archive->result->meshErrorBound=std::numeric_limits<double>::quiet_NaN();
    if(!check(feature->SendRequest(bad).failureReason==CropFailure::BadInput,"Archive rejects non-finite result metadata"))return false;
    bad=makeRestore();bad.archive->result.reset();bad.restoreResult=false;
    for(auto& node:bad.archive->nodes)if(node.nodeId==bad.archive->appliedHead){node.operation->geometryType=CropShape::Sphere;node.operation->centerInInputModel={1e300,0,0};}
    if(!check(feature->SendRequest(bad).failureReason==CropFailure::PrecisionNotMet,"Archive predicate encoding failure preserves PrecisionNotMet"))return false;
    auto limited=makeRestore();limited.availableRamBytes=1;
    const auto limitedAdmission=feature->SendRequest(limited);
    if(!limitedAdmission||!awaitOutcome(limitedAdmission.documentId,limited.requestId))return false;
    const auto limitedOutcome=feature->GetDocumentOutcome(limitedAdmission.documentId,limited.requestId);
    if(!check(limitedOutcome->failureReason==CropFailure::ResourceLimit&&feature->GetHistory().documentId==initial.documentId
        &&feature->GetHistory().stateRevision==unchanged.stateRevision&&feature->GetDocuments().size()==1,
        "Restore allocation budget failure publishes neither the document nor result"))return false;
    auto cancelledRestore=makeRestore();int cancelledCallbacks=0,closedCallbacks=0;
    const auto cancelling=feature->SendRequest(cancelledRestore,[&](auto){++cancelledCallbacks;});
    if(!cancelling)return false;
    CropDocumentRequest close;close.action=CropDocumentAction::CloseDocument;close.documentId=cancelling.documentId;
    close.requestId=CropHostFeature::CreateRequestId();close.expectedRevision=cancelling.stateRevision;
    auto staleClose=close;staleClose.expectedRevision+=1;
    if(!check(feature->SendRequest(staleClose).failureReason==CropFailure::StateVersionMismatch,
        "Closing an unpublished restore still checks its admitted revision"))return false;
    if(!feature->SendRequest(close,[&](auto){++closedCallbacks;})||!feature->SendRequest(close).isReplay
        ||!awaitOutcome(cancelling.documentId,close.requestId)||!wait([&]{return cancelledCallbacks==1&&closedCallbacks==1;}))return false;
    SendTicks(*timer,8);
    if(!check(feature->GetDocumentOutcome(cancelling.documentId,cancelledRestore.requestId)->status==CropEditStatus::Cancelled
        &&feature->GetDocumentOutcome(cancelling.documentId,close.requestId)->status==CropEditStatus::Succeeded
        &&feature->GetDocumentOutcome(cancelling.documentId,close.requestId)->documentStatus==CropDocumentStatus::Closed
        &&cancelledCallbacks==1&&closedCallbacks==1&&feature->SendRequest(cancelledRestore).isReplay
        &&feature->GetDocuments().size()==1&&feature->GetHistory().documentId==initial.documentId,
        "Close cancels a pending restore and late worker completion cannot publish it"))return false;
    gate->control->rejectTransition=true;
    const auto rejectedRequest=makeRestore();const auto rejected=feature->SendRequest(rejectedRequest);
    const bool rejectedDone=rejected&&awaitOutcome(rejected.documentId,rejectedRequest.requestId);
    gate->control->rejectTransition=false;
    if(!check(rejectedDone&&feature->GetDocumentOutcome(rejected.documentId,rejectedRequest.requestId)->failureReason==CropFailure::PrecisionNotMet
        &&gate->control->rejectedPayloads.size()==2&&std::all_of(gate->control->rejectedPayloads.begin(),gate->control->rejectedPayloads.end(),[](const auto& value){return value.expired();})
        &&feature->GetHistory().documentId==initial.documentId&&feature->GetDocuments().size()==1
        &&FeatureInternal::GetLifetimeState(*probe->m_data, saved->result->scopeId).status==DataLifetimeStatus::Published,
        "View rejection after worker preparation releases every candidate payload and preserves the original result"))return false;
    auto restore=makeRestore();int callbacks=0,replays=0;CropDocumentOutcome restored;
    if(!check(restore.availableRamBytes==0,"Archive restore defaults to current available RAM"))return false;
    bool observed=false,atomic=true;CropDocumentId expectedDocument=0;
    const auto observer=probe->m_data->AttachDataChange([&](const DataChangeSet&) {
        if(!expectedDocument||feature->GetHistory().documentId!=expectedDocument)return;
        observed=true;const auto state=feature->GetState();const auto history=feature->GetHistory();
        atomic=atomic&&state.isPublishing&&history.results.size()==1&&history.results.front().status==CropResultStatus::Published;
        if(!history.results.empty()){CropPruneRequest prune;prune.nodeIds={history.results.front().nodeId};atomic=atomic&&!feature->GetPruneImpact(expectedDocument,prune).blockers.empty();}
        for(const auto& id:target.targetViews.viewIds)atomic=atomic&&probe->GetViewService(id)->GetRenderInputStamp()->dataRevision==saved->sourceRevision;
    });
    const auto accepted=feature->SendRequest(restore,[&](auto value){restored=std::move(value);++callbacks;});expectedDocument=accepted.documentId;
    const auto replay=feature->SendRequest(restore,[&](auto){++replays;});
    auto conflict=restore;conflict.archive->nodes.back().operation->height+=1;
    if(!accepted||!replay.isReplay||feature->SendRequest(conflict).failureReason!=CropFailure::InvalidRequest
        ||!check(feature->GetHistory().documentId==initial.documentId,"Restore remains a candidate before worker/view completion")
        ||!wait([&]{return callbacks!=0;}))return false;
    if(!probe->m_data->DetachDataChange(observer))return false;
    if(!check(callbacks==1&&replays==0&&restored.status==CropEditStatus::Succeeded&&restored.restoreStatus==CropRestoreStatus::ResultRestored
        &&observed&&atomic&&feature->GetDocuments().size()==2,"Archive result and Root views publish together and complete exactly once"))return false;
    const auto current=feature->GetHistory();
    const auto mapped=[&](CropNodeId id){for(const auto& item:restored.nodeMappings)if(item.archivedNodeId==id)return item.nodeId;return CropNodeId{};};
    if(!check(current.documentId!=initial.documentId&&current.totalNodeCount==3&&current.appliedHead==mapped(previewNode)
        &&current.results.size()==1&&current.results.front().nodeId==mapped(resultNode),"Archive remaps both branches and restores the independent result target"))return false;
    const auto record=current.results.front();
    if(!check(record.scopeId!=saved->result->scopeId&&record.outputRevision!=saved->result->outputRevision,
        "Restored result receives a fresh scope and formal revisions"))return false;
    {
        const auto graph=probe->m_data->GetDataGraph();const auto old=probe->m_data->GetData(graph,saved->result->outputRevision),copy=probe->m_data->GetData(graph,record.outputRevision);
        if(!old||!copy)return false;
        if(meshCase){const auto first=std::dynamic_pointer_cast<const SurfaceMeshPayload>(old->payload),second=std::dynamic_pointer_cast<const SurfaceMeshPayload>(copy->payload);
            if(!check(first&&second&&&first->GetPointValues()!=&second->GetPointValues()&&first->GetPointValues()==second->GetPointValues()
                &&first->GetTriangleIndices()==second->GetTriangleIndices(),"Restored mesh preserves geometry in independent arrays"))return false;
        } else {const auto first=std::dynamic_pointer_cast<const ImageGrid3DPayload>(old->payload),second=std::dynamic_pointer_cast<const ImageGrid3DPayload>(copy->payload);
            if(!check(first&&second&&first->GetValues()==second->GetValues()&&first->GetValidityMask()!=second->GetValidityMask()
                &&*first->GetValidityMask()==*second->GetValidityMask(),"Restored volume shares fixed scalars and owns an identical independent mask"))return false;}
    }
    CropDocumentRequest returning;returning.documentId=initial.documentId;returning.requestId=CropHostFeature::CreateRequestId();returning.expectedRevision=feature->GetHistory(initial.documentId).stateRevision;
    if(!feature->SendRequest(returning)||!awaitOutcome(initial.documentId,returning.requestId))return false;
    if(!check(feature->GetDocumentOutcome(initial.documentId,returning.requestId)->status==CropEditStatus::Succeeded
        &&FeatureInternal::GetLifetimeState(*probe->m_data, saved->result->scopeId).status==DataLifetimeStatus::Released
        &&FeatureInternal::GetLifetimeState(*probe->m_data, record.scopeId).status==DataLifetimeStatus::Published,
        "Releasing the original result leaves its restored copy valid"))return false;
    const auto afterReturn=feature->GetArchive(initial.documentId);if(!afterReturn||afterReturn->result)return false;
    auto historyOnly=makeRestore();
    const auto historyAdmission=feature->SendRequest(historyOnly);
    if(!historyAdmission||!awaitOutcome(historyAdmission.documentId,historyOnly.requestId))return false;
    const auto historyOutcome=feature->GetDocumentOutcome(historyAdmission.documentId,historyOnly.requestId);
    if(!check(historyOutcome->status==CropEditStatus::Succeeded&&historyOutcome->restoreStatus==CropRestoreStatus::HistoryOnly
        &&feature->GetHistory().results.empty()&&!probe->m_data->GetData(probe->m_data->GetDataGraph(),saved->result->outputRevision),
        "Retired archived result refs restore history only and cannot be resurrected"))return false;
    return wait([&]{return session.DetachFeature(*gate);})&&session.DetachFeature(*probe)&&session.Stop();
}
int GetCropArchiveFailCount() {
    return (GetCaseResult(GetArchiveRestoreCase(false),"Image archive restore validates source, copies authorized results and rejects retired resurrection")?0:1)
        +(GetCaseResult(GetArchiveRestoreCase(true),"Mesh archive restore preserves topology and independent resource ownership")?0:1);
}

// Stage-15.2 模块A：预览树投影/勾选/继续裁切依赖的 Host 只读事实。
// 覆盖 applied path 回读、任意预览节点选择后的路径收敛，以及选中节点后追加
// 形成干净分支（两个子节点共享同一父，不产生串链）。
int GetCropTreeUxFailCount()
{
    auto feature=std::make_shared<CropHostFeature>();
    auto gate=std::make_shared<CropTickGate>(feature);
    CropTriggerHarness harness(feature,gate);
    const auto target=GetCropTarget();
    // 与既有裁切夹具一致：StartWidget 成功即可提交编辑，不额外等待首帧 active。
    const bool started=harness.ready&&CropHostTestAccess::StartWidget(*feature,target);
    const auto initial=started?feature->GetHistory():CropHistorySnapshot{};
    const auto append=[&](CropNodeId parent,CropShape shape)->std::optional<CropEditOutcome> {
        if(!initial.documentId)return std::nullopt;
        CropEditRequest request;request.kind=CropEditKind::Append;request.documentId=initial.documentId;
        request.nodeId=parent;request.requestId=CropHostFeature::CreateRequestId();
        request.expectedRevision=feature->GetHistory().stateRevision;
        request.operation.geometryType=shape;request.operation.planeNormalInInputModel={1,0,0};
        request.operation.planeCenterInInputModel={0,0,0};
        const auto admission=feature->SendRequest(request);
        std::optional<CropEditOutcome> outcome;
        if(!admission||!harness.Wait([&]{outcome=feature->GetOutcome(initial.documentId,request.requestId);
            return outcome&&outcome->status!=CropEditStatus::Queued;}))return std::nullopt;
        return outcome->status==CropEditStatus::Succeeded?outcome:std::nullopt;
    };
    const auto first=append(initial.rootNodeId,CropShape::Plane);
    const auto second=first?append(first->nodeId,CropShape::Plane):std::nullopt;
    const auto pathAfterAppend=second&&second->nodeId==feature->GetState().history.appliedHead
        ? CropHostTestAccess::GetAppliedPath(*feature):std::vector<CropNodeId>{};
    const bool pathIsRootToHead=pathAfterAppend.size()==3
        &&pathAfterAppend.front()==initial.rootNodeId&&pathAfterAppend[1]==first->nodeId
        &&pathAfterAppend.back()==second->nodeId;
    std::optional<CropEditOutcome> selected;
    if(second) {
        CropEditRequest request;request.kind=CropEditKind::Select;request.documentId=initial.documentId;
        request.nodeId=first->nodeId;request.requestId=CropHostFeature::CreateRequestId();
        request.expectedRevision=feature->GetHistory().stateRevision;
        const auto admission=feature->SendRequest(request);
        if(admission)harness.Wait([&]{selected=feature->GetOutcome(initial.documentId,request.requestId);
            return selected&&selected->status!=CropEditStatus::Queued;});
    }
    const auto pathAfterSelect=selected?CropHostTestAccess::GetAppliedPath(*feature):std::vector<CropNodeId>{};
    const bool selectConverged=selected&&selected->status==CropEditStatus::Succeeded
        &&feature->GetState().history.appliedHead==first->nodeId&&pathAfterSelect.size()==2
        &&pathAfterSelect.front()==initial.rootNodeId&&pathAfterSelect.back()==first->nodeId;
    // 选中中间预览节点后追加：新节点挂在它下面，与既有子节点并列成干净分支。
    const auto branch=first?append(first->nodeId,CropShape::Plane):std::nullopt;
    int childrenOfFirst=0;bool branchParentOk=false;
    if(branch) {
        for(const auto& node:feature->GetHistory().nodes)
            if(node.parentNodeId==first->nodeId){++childrenOfFirst;if(node.nodeId==branch->nodeId)branchParentOk=true;}
    }
    const auto pathAfterBranch=branch?CropHostTestAccess::GetAppliedPath(*feature):std::vector<CropNodeId>{};
    return (GetCaseResult(started&&pathIsRootToHead,"Crop applied path reports Root..appliedHead for preview tree projection")?0:1)
        +(GetCaseResult(selectConverged,"Crop selecting any preview node converges applied path for checkbox readback")?0:1)
        +(GetCaseResult(branch&&branchParentOk&&childrenOfFirst==2&&pathAfterBranch.size()==3
            &&pathAfterBranch[1]==first->nodeId&&pathAfterBranch.back()==branch->nodeId,
            "Crop appending after a selected preview node forms a clean sibling branch")?0:1);
}

// Data.UseData 采纳裁切输出 D1 后，页面切走时 DiscardPreview 只收口草稿指令；
// 不能把 primary binding 切回文档 Root，更不能让 D1 随后被文档级释放。
bool GetDetachedPreviewKeepsPrimaryValid()
{
    const auto fail=[&](const char* step){std::cerr<<"Crop detached preview: "<<step<<'\n';return false;};
    VtkAppHostSession session(GetCropSessionConfig());
    auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();
    if(!session.BuildSession()||!session.AttachFeature(feature)||!session.AttachFeature(probe))return fail("fixture");
    const auto* primary=session.GetPrimaryEndpoint();
    const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if(!primary||!timer)return fail("endpoints");
    primary->renderWindow->SetOffScreenRendering(1);primary->renderWindow->SetSize(160,160);
    timer->renderWindow->SetOffScreenRendering(1);timer->renderWindow->SetSize(160,160);
    HostInternal::TimerConfig timerConfig;timerConfig.isTimerEnabled=true;
    timerConfig.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session,timerConfig)||!HostInternal::ActivateSession(session))return fail("activate");
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<1500;++poll) {
            if(done())return true;
            SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    bool loaded=false,loadOk=false;
    if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return fail("reload");
    auto root=probe->m_data->GetPrimaryImage();
    const auto target=GetCropTarget();
    if(!root||!CropHostTestAccess::StartWidget(*feature,target))return fail("start");
    const auto history=feature->GetHistory();
    double bounds[6]={};root->image->GetBounds(bounds);
    CropEditRequest append;append.documentId=history.documentId;append.requestId=CropHostFeature::CreateRequestId();
    append.expectedRevision=history.stateRevision;append.kind=CropEditKind::Append;append.nodeId=history.rootNodeId;
    append.operation.geometryType=CropShape::Plane;append.operation.planeNormalInInputModel={1,0,0};
    append.operation.planeCenterInInputModel={(bounds[0]+bounds[1])*.5,(bounds[2]+bounds[3])*.5,(bounds[4]+bounds[5])*.5};
    if(!feature->SendRequest(append)||!wait([&]{
        const auto out=feature->GetOutcome(append.documentId,append.requestId);
        return out&&out->status==CropEditStatus::Succeeded;}))return fail("append");
    CropBuildResult built;int completed=0;
    if(!SendBuild(*feature,[&](CropBuildResult value){built=std::move(value);++completed;})
        ||!wait([&]{return completed!=0;})||!built.isSucceeded)return fail("build");
    // 打开预览草稿（仍挂在 Root 上），随后由 Data.Select 采用 D1 作为 primary。
    CropEditRequest draft=append;draft.requestId=CropHostFeature::CreateRequestId();
    draft.expectedRevision=feature->GetState().history.stateRevision;
    draft.operation.planeCenterInInputModel[0]=(bounds[0]+3*bounds[1])*.25;
    const auto draftAdmission=feature->SendRequest(draft);
    if(!draftAdmission||!wait([&]{
        const auto out=feature->GetOutcome(draft.documentId,draft.requestId);
        return out&&out->status==CropEditStatus::Succeeded;}))return fail("draft");
    if(!SetSelectedData(session,built.outputRevision)||!wait([&]{
        const auto descriptor=session.GetImageDescriptor();
        const auto binding=probe->m_data->GetDataBinding(probe->m_data->GetDataGraph(),primaryVolumeBinding);
        const auto service=probe->GetViewService("crop-primary");
        const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        // 采纳必须已传到视口输入：否则 Discard 会先走着色器预演并以
        // SourceMismatch 结束，而不是本文要覆盖的“脱离 primary 的源收口”。
        return descriptor&&descriptor->dataRevision==built.outputRevision
            &&binding&&binding->target==std::optional<DataRevisionRef>{built.outputRevision}
            &&stamp&&stamp->dataRevision==built.outputRevision;
    }))return fail("select-d1");
    if(!wait([&]{
        const auto state=feature->GetState();
        return !state.history.hasPendingEdits&&!state.isPublishing;
    }))return fail("settle-before-discard");
    int discardCount=0;CropEditOutcome discarded;
    CropFailure discardRejection=CropFailure::None;
    for(int attempt=0;attempt<500&&!discardCount;++attempt) {
        const auto admission=CropHostTestAccess::DiscardPreview(*feature,draft.documentId,draftAdmission.nodeId,
            [&](CropEditOutcome value){discarded=std::move(value);++discardCount;});
        if(admission.failureReason!=CropFailure::Busy) {
            if(!admission.isAccepted){discardRejection=admission.failureReason;break;}
            if(!wait([&]{return discardCount!=0;}))return fail("discard-callback");
            break;
        }
        SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if(discardCount!=1||discarded.status!=CropEditStatus::Succeeded) {
        std::cerr<<"Crop detached preview: discard status="<<static_cast<int>(discarded.status)
            <<" failure="<<static_cast<int>(discarded.failureReason)
            <<" rejection="<<static_cast<int>(discardRejection)<<'\n';
        return false;
    }
    const bool isSettled=wait([&]{
        const auto state=feature->GetState();
        return state.history.appliedHead==history.rootNodeId&&!state.history.hasPendingEdits&&!state.isPublishing;
    });
    const auto graph=probe->m_data->GetDataGraph();
    const auto binding=probe->m_data->GetDataBinding(graph,primaryVolumeBinding);
    const auto descriptor=session.GetImageDescriptor();
    const bool keepsPrimary=isSettled&&binding&&binding->target==std::optional<DataRevisionRef>{built.outputRevision}
        &&descriptor&&descriptor->dataRevision==built.outputRevision;
    const bool keepsResult=probe->m_data->GetData(graph,built.outputRevision)!=nullptr
        &&probe->m_data->GetImageGrid(graph,built.outputRevision)!=nullptr;
    if(!keepsPrimary||!keepsResult)
        std::cerr<<"Crop detached preview: settled="<<(isSettled?1:0)
            <<" bindingGeneration="<<(binding&&binding->target?binding->target->generation:0)
            <<" descriptorGeneration="<<(descriptor?descriptor->dataRevision.generation:0)
            <<" expectedGeneration="<<built.outputRevision.generation
            <<" bindingMatches="<<(binding&&binding->target&&*binding->target==built.outputRevision?1:0)
            <<" readable="<<(keepsResult?1:0)
            <<" appliedHead="<<feature->GetState().history.appliedHead
            <<" root="<<history.rootNodeId<<'\n';
    if(!GetCaseResult(keepsPrimary&&keepsResult,
        "Discarding a preview keeps a Data.UseData adopted primary binding and its readable result"))return false;
    // 断言后再回到 Root 并正常关闭文档，证明外部采纳不留下占用的结果。
    if(!SetSelectedData(session,root->data->self)||!wait([&]{
        const auto current=session.GetImageDescriptor();
        return current&&current->dataRevision==root->data->self;
    }))return fail("restore-root");
    CropDocumentRequest closing;closing.action=CropDocumentAction::CloseDocument;
    closing.documentId=history.documentId;closing.requestId=CropHostFeature::CreateRequestId();
    closing.expectedRevision=feature->GetState().history.stateRevision;
    if(!feature->SendRequest(closing)||!wait([&]{
        const auto out=feature->GetDocumentOutcome(history.documentId,closing.requestId);
        return out&&out->status==CropEditStatus::Succeeded;
    }))return fail("close");
    return wait([&]{return session.DetachFeature(*feature);})&&session.DetachFeature(*probe)&&session.Stop();
}

// CloseDocument 在 D1 仍被读者占用、且 Data.UseData 已把 primary 切回 D0 时
// 必须按契约返回 ResultInUse 并保留 D1/历史；同时旧裁切着色器与已激活视图
// 必须立即解绑，不能让旧裁剪框继续裁剪 D0。读者释放后重试关闭必须成功。
bool GetCropDetachedCloseKeepsSourceVisible()
{
    const auto fail=[&](const char* step){std::cerr<<"Crop detached close: "<<step<<'\n';return false;};
    VtkAppHostSession session(GetCropSessionConfig());
    auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();
    if(!session.BuildSession()||!session.AttachFeature(feature)||!session.AttachFeature(probe))return fail("fixture");
    const auto* primary=session.GetPrimaryEndpoint();
    const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if(!primary||!timer)return fail("endpoints");
    primary->renderWindow->SetOffScreenRendering(1);primary->renderWindow->SetSize(160,160);
    timer->renderWindow->SetOffScreenRendering(1);timer->renderWindow->SetSize(160,160);
    HostInternal::TimerConfig timerConfig;timerConfig.isTimerEnabled=true;
    timerConfig.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session,timerConfig)||!HostInternal::ActivateSession(session))return fail("activate");
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<1500;++poll) {
            if(done())return true;
            SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    bool loaded=false,loadOk=false;
    if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return fail("reload");
    auto root=probe->m_data->GetPrimaryImage();
    const auto target=GetCropTarget();
    if(!root||!CropHostTestAccess::StartWidget(*feature,target))return fail("start");
    const auto history=feature->GetHistory();
    double bounds[6]={};root->image->GetBounds(bounds);
    CropEditRequest append;append.documentId=history.documentId;append.requestId=CropHostFeature::CreateRequestId();
    append.expectedRevision=history.stateRevision;append.kind=CropEditKind::Append;append.nodeId=history.rootNodeId;
    append.operation.geometryType=CropShape::Plane;
    append.operation.planeNormalInInputModel={1,0,0};
    append.operation.planeCenterInInputModel={(bounds[0]+bounds[1])*.5,(bounds[2]+bounds[3])*.5,(bounds[4]+bounds[5])*.5};
    if(!feature->SendRequest(append)||!wait([&]{
        const auto out=feature->GetOutcome(append.documentId,append.requestId);
        return out&&out->status==CropEditStatus::Succeeded;}))return fail("append");
    CropBuildResult built;int completed=0;
    if(!SendBuild(*feature,[&](CropBuildResult value){built=std::move(value);++completed;})
        ||!wait([&]{return completed!=0;})||!built.isSucceeded)return fail("build");
    const auto graph=probe->m_data->GetDataGraph();
    auto issued=probe->m_data->GetData(graph,built.outputRevision);
    if(!issued)return fail("issued");
    auto reader=DataInternal::RevisionLifetime::Get(issued)->StartResourceUse(issued->self,"detached-close-reader");
    issued.reset();
    if(!reader)return fail("reader");
    if(!SetSelectedData(session,built.outputRevision)||!wait([&]{
        const auto descriptor=session.GetImageDescriptor();
        const auto service=probe->GetViewService("crop-primary");
        const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        return descriptor&&descriptor->dataRevision==built.outputRevision&&stamp&&stamp->dataRevision==built.outputRevision;
    }))return fail("select-d1");
    if(!SetSelectedData(session,root->data->self)||!wait([&]{
        const auto descriptor=session.GetImageDescriptor();
        const auto service=probe->GetViewService("crop-primary");
        const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        return descriptor&&descriptor->dataRevision==root->data->self&&stamp&&stamp->dataRevision==root->data->self;
    }))return fail("select-d0");
    // 关闭前旧裁切效果仍绑定在 D0 视口上；这就是失败关闭后必须解绑的残留。
    if(!GetCaseResult(!CropHostTestAccess::GetViewPreviews(*feature).empty(),
        "Crop effect remains bound to the restored D0 view before the detached close"))return false;
    CropDocumentRequest closing;closing.action=CropDocumentAction::CloseDocument;
    closing.documentId=history.documentId;closing.requestId=CropHostFeature::CreateRequestId();
    closing.expectedRevision=feature->GetState().history.stateRevision;
    int closedCount=0;CropDocumentOutcome closed;
    if(!feature->SendRequest(closing,[&](CropDocumentOutcome value){closed=std::move(value);++closedCount;})
        ||!wait([&]{return closedCount!=0;}))return fail("close-blocked");
    const bool published=FeatureInternal::GetLifetimeState(*probe->m_data,built.scopeId).status==DataLifetimeStatus::Published;
    const bool readable=probe->m_data->GetData(graph,built.outputRevision)!=nullptr
        &&probe->m_data->GetImageGrid(graph,built.outputRevision)!=nullptr;
    if(!GetCaseResult(closed.status==CropEditStatus::Failed&&closed.failureReason==CropFailure::ResultInUse
        &&!closed.blockers.empty()&&published&&readable,
        "Detached CloseDocument returns ResultInUse and keeps the published result readable"))return false;
    // 解绑断言：bridge 不再持有目标 effect，document 也不再激活任何视口。
    const auto previews=CropHostTestAccess::GetViewPreviews(*feature);
    const bool isDetached=previews.empty()&&!feature->GetState().isActive;
    if(!GetCaseResult(isDetached,
        "Detached CloseDocument unbinds the crop effect from the restored D0 viewport")) {
        std::cerr<<"Crop detached close: previews="<<previews.size()
            <<" active="<<(feature->GetState().isActive?1:0)<<'\n';
        return false;
    }
    // 读者释放后重试同一关闭：必须走正常释放并成功关闭文档。
    reader.reset();
    closing.requestId=CropHostFeature::CreateRequestId();
    closing.expectedRevision=feature->GetState().history.stateRevision;
    int retriedCount=0;CropDocumentOutcome retried;
    if(!feature->SendRequest(closing,[&](CropDocumentOutcome value){retried=std::move(value);++retriedCount;})
        ||!wait([&]{return retriedCount!=0;}))return fail("close-retry");
    if(!GetCaseResult(retried.status==CropEditStatus::Succeeded
        &&retried.documentStatus==CropDocumentStatus::Closed&&feature->GetHistory().documentId==0,
        "Retried CloseDocument closes the detached document after the reader release"))return false;
    return wait([&]{return session.DetachFeature(*feature);})&&session.DetachFeature(*probe)&&session.Stop();
}

// 停机重试回归：文档已因 ResultInUse 关闭失败而解绑视口（20da1573）后，Stop 必须
// 走离线源提交，而不是向已停用的数据阶段发起在线转场。读者占用期间关闭只能以
// ResultInUse 保留；读者释放后 Stop 必须在绝对期限内完全停止，且全程不得出现
// PreviewNotReady（failure=23）死循环。
bool GetCropDetachedCloseExitsOnStopWhilePublished()
{
    const auto fail=[&](const char* step){std::cerr<<"Crop detached stop: "<<step<<'\n';return false;};
    VtkAppHostSession session(GetCropSessionConfig());
    auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();
    if(!session.BuildSession()||!session.AttachFeature(feature)||!session.AttachFeature(probe))return fail("fixture");
    const auto* primary=session.GetPrimaryEndpoint();
    const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if(!primary||!timer)return fail("endpoints");
    primary->renderWindow->SetOffScreenRendering(1);primary->renderWindow->SetSize(160,160);
    timer->renderWindow->SetOffScreenRendering(1);timer->renderWindow->SetSize(160,160);
    HostInternal::TimerConfig timerConfig;timerConfig.isTimerEnabled=true;
    timerConfig.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if(!HostInternal::SetSessionTimer(session,timerConfig)||!HostInternal::ActivateSession(session))return fail("activate");
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<1500;++poll) {
            if(done())return true;
            SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    bool loaded=false,loadOk=false;
    if(!SendReload(session,loaded,loadOk)||!wait([&]{return loaded;})||!loadOk)return fail("reload");
    auto root=probe->m_data->GetPrimaryImage();
    if(!root||!CropHostTestAccess::StartWidget(*feature,GetCropTarget()))return fail("start");
    const auto history=feature->GetHistory();
    double bounds[6]={};root->image->GetBounds(bounds);
    CropEditRequest append;append.documentId=history.documentId;append.requestId=CropHostFeature::CreateRequestId();
    append.expectedRevision=history.stateRevision;append.kind=CropEditKind::Append;append.nodeId=history.rootNodeId;
    append.operation.geometryType=CropShape::Plane;
    append.operation.planeNormalInInputModel={1,0,0};
    append.operation.planeCenterInInputModel={(bounds[0]+bounds[1])*.5,(bounds[2]+bounds[3])*.5,(bounds[4]+bounds[5])*.5};
    if(!feature->SendRequest(append)||!wait([&]{
        const auto out=feature->GetOutcome(append.documentId,append.requestId);
        return out&&out->status==CropEditStatus::Succeeded;}))return fail("append");
    CropBuildResult built;int completed=0;
    if(!SendBuild(*feature,[&](CropBuildResult value){built=std::move(value);++completed;})
        ||!wait([&]{return completed!=0;})||!built.isSucceeded)return fail("build");
    const auto graph=probe->m_data->GetDataGraph();
    auto issued=probe->m_data->GetData(graph,built.outputRevision);
    if(!issued)return fail("issued");
    auto reader=DataInternal::RevisionLifetime::Get(issued)->StartResourceUse(issued->self,"detached-stop-reader");
    issued.reset();
    if(!reader)return fail("reader");
    if(!SetSelectedData(session,built.outputRevision)||!wait([&]{
        const auto descriptor=session.GetImageDescriptor();
        return descriptor&&descriptor->dataRevision==built.outputRevision;
    }))return fail("select-d1");
    if(!SetSelectedData(session,root->data->self)||!wait([&]{
        const auto descriptor=session.GetImageDescriptor();
        const auto service=probe->GetViewService("crop-primary");
        const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        return descriptor&&descriptor->dataRevision==root->data->self&&stamp&&stamp->dataRevision==root->data->self;
    }))return fail("select-d0");
    // 先复现 20da1573：关闭因读者 ResultInUse 失败，且旧裁切绑定与已激活视图被解绑。
    CropDocumentRequest closing;closing.action=CropDocumentAction::CloseDocument;
    closing.documentId=history.documentId;closing.requestId=CropHostFeature::CreateRequestId();
    closing.expectedRevision=feature->GetState().history.stateRevision;
    int closedCount=0;CropDocumentOutcome closed;
    if(!feature->SendRequest(closing,[&](CropDocumentOutcome value){closed=std::move(value);++closedCount;})
        ||!wait([&]{return closedCount!=0;}))return fail("close-blocked");
    if(!GetCaseResult(closedCount==1&&closed.status==CropEditStatus::Failed
        &&closed.failureReason==CropFailure::ResultInUse,
        "Detached CloseDocument reports ResultInUse before the stop retry"))return false;
    if(!GetCaseResult(CropHostTestAccess::GetViewPreviews(*feature).empty()
        &&!feature->GetState().isActive,
        "Detached CloseDocument has already unbound the restored D0 viewport"))return false;
    // probe 只读状态，先分离避免它的清理推进 Crop；此后只重试 Stop。
    if(!session.DetachFeature(*probe))return fail("detach-probe");
    // 30 秒进程保护（非性能门限）：前若干次 Stop 读者仍在，关闭必须按 ResultInUse
    // 保留；随后释放读者，Stop 必须在期限内完全停止。
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    bool stopped=false,observedPreviewNotReady=false;
    int stopAttempts=0,heldAttempts=6;
    while(std::chrono::steady_clock::now()<deadline) {
        stopped=session.Stop();
        ++stopAttempts;
        const auto state=feature->GetState();
        if(state.failureReason==CropFailure::PreviewNotReady)observedPreviewNotReady=true;
        if(stopped)break;
        if(stopAttempts>=heldAttempts)reader.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if(!stopped)reader.reset();
    const bool converged=stopped&&session.GetIsStopped()&&feature->GetDocuments().empty();
    if(!converged||observedPreviewNotReady)std::cerr<<"Crop detached stop: attempts="<<stopAttempts
        <<" stopped="<<(stopped?1:0)<<" previewNotReady="<<(observedPreviewNotReady?1:0)
        <<" documents="<<feature->GetDocuments().size()<<'\n';
    return GetCaseResult(converged&&!observedPreviewNotReady,
        "Detached close exits the stop retry through the offline result-in-use path without PreviewNotReady");
}

int GetCropLifecycleFailCount()
{
    char* emptyStopFlag = nullptr;
    std::size_t emptyStopFlagSize = 0;
    const bool onlyEmptyStop = _dupenv_s(&emptyStopFlag, &emptyStopFlagSize, "MVVCVTK_CROP_EMPTY_STOP_ONLY") == 0
        && emptyStopFlag && emptyStopFlag[0] == '1' && emptyStopFlag[1] == '\0';
    std::free(emptyStopFlag);
    if (onlyEmptyStop)
        return GetCaseResult(GetEmptyBuildStopRetryValid(),
            "EmptyResult followed only by Session Stop retries closes every document before the absolute deadline") ? 0 : 1;
    VtkAppHostSession session(GetCropSessionConfig());
    auto feature=std::make_shared<CropHostFeature>();
    auto probe=std::make_shared<ContextProbeFeature>();
    if (!session.BuildSession() || !session.AttachFeature(feature) || !session.AttachFeature(probe))
        return GetCaseResult(false,"Crop lifecycle fixture attach")?0:1;
    const auto* primary=session.GetPrimaryEndpoint();
    const auto* timer=session.GetRenderViewEndpoint("crop-timer");
    if (!primary || !timer) return 1;
    primary->renderWindow->SetOffScreenRendering(1);primary->renderWindow->SetSize(180,180);
    timer->renderWindow->SetOffScreenRendering(1);timer->renderWindow->SetSize(180,180);
    HostInternal::TimerConfig timerConfig;timerConfig.isTimerEnabled=true;
    timerConfig.targetView={"crop-timer",false,HostRenderViewRole::Auxiliary};
    if (!HostInternal::SetSessionTimer(session, timerConfig) || !HostInternal::ActivateSession(session)) return 1;
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<1500;++poll) {
            if(done())return true;
            SendTicks(*timer,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    bool loaded=false,loadOk=false;
    if (!SendReload(session,loaded,loadOk) || !wait([&]{return loaded;}) || !loadOk) return 1;
    const auto root=probe->m_data->GetPrimaryImage();
    const auto target=GetCropTarget();
    if (!CropHostTestAccess::StartWidget(*feature, target)) return 1;
    auto history=feature->GetHistory();
    RoiRequest makeRoi;
    makeRoi.definition={root->data->self,{{RoiNodeKind::SourceDomain}}};
    makeRoi.metadata.name="roi-crop-low-ram";
    const auto roi=session.SetRoi(makeRoi);
    if (!roi.roi) return 1;
    const auto beforeLowRam=probe->m_data->GetDataGraph().commitId;
    CropBuildRequest lowRam;
    lowRam.documentId=history.documentId;
    lowRam.nodeId=history.rootNodeId;
    lowRam.requestId=CropHostFeature::CreateRequestId();
    lowRam.expectedRevision=history.stateRevision;
    lowRam.inputRoi=roi.roi->revision;
    lowRam.options.availableRamBytes=1;
    std::optional<CropBuildResult> refused;
    if (!feature->SendRequest(lowRam,[&](auto result){refused=std::move(result);})
        || !wait([&]{return refused.has_value();})
        || !GetCaseResult(refused->failureReason==CropFailure::LowRam
            && probe->m_data->GetDataGraph().commitId==beforeLowRam,
            "ROI crop with a one-byte RAM budget allocates no candidate and publishes nothing")) return 1;
    history=feature->GetHistory();

    CropEditRequest append;append.documentId=history.documentId;append.requestId=CropHostFeature::CreateRequestId();
    append.expectedRevision=history.stateRevision;append.kind=CropEditKind::Append;append.nodeId=history.rootNodeId;
    double bounds[6]={};root->image->GetBounds(bounds);
    append.operation.geometryType=CropShape::Plane;
    append.operation.planeCenterInInputModel={(bounds[0]+bounds[1])*0.5,(bounds[2]+bounds[3])*0.5,(bounds[4]+bounds[5])*0.5};
    append.operation.planeNormalInInputModel={1,0,0};
    const auto accepted=feature->SendRequest(append);
    if (!accepted || !wait([&]{auto out=feature->GetOutcome(append.documentId,append.requestId);return out&&out->status==CropEditStatus::Succeeded;}))
        return GetCaseResult(false,"Crop lifecycle explicit node preview")?0:1;
    CropEditRequest selectRoot;selectRoot.documentId=history.documentId;selectRoot.requestId=CropHostFeature::CreateRequestId();
    selectRoot.expectedRevision=feature->GetState().history.stateRevision;selectRoot.kind=CropEditKind::Select;selectRoot.nodeId=history.rootNodeId;
    if(!feature->SendRequest(selectRoot)||!wait([&]{const auto out=feature->GetOutcome(selectRoot.documentId,selectRoot.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return 1;
    CropBuildRequest request;request.documentId=history.documentId;request.nodeId=accepted.nodeId;
    request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=feature->GetState().history.stateRevision;
    auto invalid=request;invalid.nodeId=history.rootNodeId;
    int rejectedCallbacks=0;
    if(!GetCaseResult(feature->SendRequest(invalid,[&](auto){++rejectedCallbacks;}).failureReason==CropFailure::NoCropOperations,
        "Explicit Root materialization returns NoCropOperations without admission"))return 1;
    CropBuildResult built;int builds=0,replayBuilds=0;
    const auto buildAdmission=feature->SendRequest(request,[&](auto value){built=std::move(value);++builds;});
    const auto buildReplay=feature->SendRequest(request,[&](auto){++replayBuilds;});
    CropEditRequest whileBuilding;whileBuilding.documentId=request.documentId;whileBuilding.nodeId=request.nodeId;
    whileBuilding.requestId=CropHostFeature::CreateRequestId();whileBuilding.expectedRevision=feature->GetState().history.stateRevision;
    if(!GetCaseResult(feature->SendRequest(whileBuilding).failureReason==CropFailure::Busy
        &&feature->SendRequest(append).isReplay,"Building rejects new edits while preserving replay of accepted edits"))return 1;
    invalid=request;invalid.options.maxDepth-=1;
    const auto conflictingBuild=feature->SendRequest(invalid);
    if(!buildAdmission||!buildReplay||!buildReplay.isReplay||buildReplay.resultId!=buildAdmission.resultId
        ||conflictingBuild.failureReason!=CropFailure::InvalidRequest||!wait([&]{return builds!=0;}))return 1;
    const auto terminal=feature->GetBuildOutcome(request.documentId,request.requestId);
    if(!GetCaseResult(builds==1&&replayBuilds==0&&rejectedCallbacks==0&&built.isSucceeded
        &&built.requestId==request.requestId&&built.nodeId==accepted.nodeId
        &&feature->GetState().history.appliedHead==history.rootNodeId
        &&terminal&&terminal->status==CropEditStatus::Succeeded&&terminal->result.commitId==built.commitId
        &&feature->SendRequest(request).isReplay,
        "Explicit-node build freezes its target independently of preview and replays one retained terminal"))return 1;
    CropEditRequest selectBuilt;selectBuilt.documentId=request.documentId;selectBuilt.nodeId=accepted.nodeId;
    selectBuilt.kind=CropEditKind::Select;selectBuilt.requestId=CropHostFeature::CreateRequestId();
    selectBuilt.expectedRevision=feature->GetState().history.stateRevision;
    if(!feature->SendRequest(selectBuilt)||!wait([&]{const auto out=feature->GetOutcome(selectBuilt.documentId,selectBuilt.requestId);return out&&out->status==CropEditStatus::Succeeded;}))return 1;
    history=feature->GetHistory();
    if (!built.isSucceeded) std::cerr<<"Crop build failure="<<static_cast<int>(built.failureReason)<<" message="<<built.message<<'\n';

    if (!GetCaseResult(builds==1&&built.isSucceeded&&built.documentId==history.documentId&&built.nodeId==accepted.nodeId
        &&built.sourceRevision==root->data->self&&history.results.size()==1&&history.results[0].status==CropResultStatus::Published,
        "Crop publication joins one scoped result to its fixed Root and protected node")) return 1;
    int editCallbacks=0,duplicateEditCallbacks=0;CropEditRequest oldestEdit;
    for(int index=0;index<1030;++index) {
        CropEditRequest edit;edit.documentId=request.documentId;edit.nodeId=accepted.nodeId;
        edit.requestId=CropHostFeature::CreateRequestId();edit.expectedRevision=feature->GetState().history.stateRevision;
        const auto admission=feature->SendRequest(edit,[&](CropEditOutcome value){if(value.status==CropEditStatus::Succeeded)++editCallbacks;});
        if(!admission)return GetCaseResult(false,"Shared request ledger stress admission")?0:1;
        if(!index) {
            oldestEdit=edit;
            if(!feature->SendRequest(edit,[&](auto){++duplicateEditCallbacks;}).isReplay)return 1;
        }
        if(index%16==15&&!wait([&]{return editCallbacks==index+1;}))return 1;
    }
    if(!wait([&]{return editCallbacks==1030;}))return 1;
    const auto expiredBuild=feature->GetBuildOutcome(request.documentId,request.requestId);
    const auto expiredEdit=feature->GetOutcome(oldestEdit.documentId,oldestEdit.requestId);
    if(!GetCaseResult(duplicateEditCallbacks==0&&expiredBuild&&expiredBuild->result.failureReason==CropFailure::RequestExpired
        &&expiredEdit&&expiredEdit->failureReason==CropFailure::RequestExpired
        &&feature->SendRequest(request).failureReason==CropFailure::RequestExpired,
        "Editing and materialization share 1024 terminal slots and expired requests cannot execute again"))return 1;
    CropPruneRequest prune;prune.nodeIds={accepted.nodeId};
    const auto protectedImpact=feature->GetPruneImpact(history.documentId,prune);
    if (!GetCaseResult(!protectedImpact.blockers.empty(),"Published crop result protects its node path")) return 1;
    const auto graph=probe->m_data->GetDataGraph();
    auto issued=probe->m_data->GetData(graph,built.outputRevision);
    auto publishedView=probe->m_data->GetImageGrid(graph,built.outputRevision);
    if (!issued||!publishedView||!publishedView->validityMask) return 1;
    auto reader=DataInternal::RevisionLifetime::Get(issued)->StartResourceUse(issued->self,"crop-lifecycle-reader");
    if (!SetSelectedData(session,built.outputRevision) || !wait([&]{
        const auto descriptor=session.GetImageDescriptor();
        const auto service=probe->GetViewService("crop-primary");
        const auto stamp=service?service->GetRenderInputStamp():std::optional<RenderInputStamp>{};
        return descriptor&&descriptor->dataRevision==built.outputRevision&&stamp&&stamp->dataRevision==built.outputRevision;
    })) return 1;
    CropDocumentRequest returning;returning.documentId=history.documentId;returning.requestId=CropHostFeature::CreateRequestId();
    returning.expectedRevision=feature->GetState().history.stateRevision;
    int blockedCount=0;CropDocumentOutcome blocked;
    if (!feature->SendRequest(returning,[&](auto out){blocked=std::move(out);++blockedCount;})
        || !wait([&]{return blockedCount!=0;})) return GetCaseResult(false,"Blocked ReturnToSource completed")?0:1;
    if (!GetCaseResult(blockedCount==1&&blocked.failureReason==CropFailure::ResultInUse&&!blocked.blockers.empty()
        &&FeatureInternal::GetLifetimeState(*probe->m_data, built.scopeId).status==DataLifetimeStatus::Published
        &&session.GetImageDescriptor()->dataRevision==built.outputRevision
        &&feature->GetState().history.appliedHead==accepted.nodeId,
        "Reader blocks ReturnToSource atomically and preserves result and preview")) return 1;
    reader.reset();
    vtkSmartPointer<vtkDataArray> heldMask=publishedView->validityMask->GetPointData()->GetScalars();
    publishedView.reset();issued.reset();
    returning.requestId=CropHostFeature::CreateRequestId();returning.expectedRevision=feature->GetState().history.stateRevision;
    int returnedCount=0,replayCallbacks=0;CropDocumentOutcome returned;
    const auto returnAdmission=feature->SendRequest(returning,[&](auto out){returned=std::move(out);++returnedCount;});
    const auto replay=feature->SendRequest(returning,[&](auto){++replayCallbacks;});
    if (!returnAdmission || !replay.isAccepted || !replay.isReplay || !wait([&]{
        return FeatureInternal::GetLifetimeState(*probe->m_data, built.scopeId).status==DataLifetimeStatus::Releasing;
    })) return GetCaseResult(false,"ReturnToSource enters resource release")?0:1;
    if (!GetCaseResult(returnedCount==0&&replayCallbacks==0&&!graph.view->GetData(built.outputRevision)
        &&session.GetImageDescriptor()->dataRevision==root->data->self
        &&feature->GetState().history.appliedHead==history.rootNodeId
        &&!feature->GetPruneImpact(history.documentId,prune).blockers.empty(),
        "Return restores Root and revokes old graphs while bare arrays keep node protection")) return 1;
    heldMask=nullptr;
    if (!wait([&]{return returnedCount!=0;})) {
        const auto lifetime=FeatureInternal::GetLifetimeState(*probe->m_data, built.scopeId);
        for (const auto& blocker:lifetime.blockers) std::cerr<<"Crop release blocker: "<<blocker.owner<<'\n';
        return GetCaseResult(false,"ReturnToSource awaited actual release")?0:1;
    }
    if (!GetCaseResult(returnedCount==1&&replayCallbacks==0&&returned.status==CropEditStatus::Succeeded
        &&returned.documentStatus==CropDocumentStatus::Ready&&feature->GetHistory().results.empty()
        &&FeatureInternal::GetLifetimeState(*probe->m_data, built.scopeId).status==DataLifetimeStatus::Released,
        "ReturnToSource completes once only after result resources are released")) return 1;
    CropEditRequest trim;trim.documentId=history.documentId;trim.requestId=CropHostFeature::CreateRequestId();
    trim.expectedRevision=feature->GetState().history.stateRevision;trim.kind=CropEditKind::Prune;trim.prune=prune;
    if (!feature->SendRequest(trim) || !wait([&]{auto out=feature->GetOutcome(trim.documentId,trim.requestId);return out&&out->status==CropEditStatus::Succeeded;})) return 1;
    if (!GetCaseResult(feature->GetHistory().totalNodeCount==1,"Released result path can be pruned without deleting Root")) return 1;
    CropDocumentRequest closing;closing.action=CropDocumentAction::CloseDocument;closing.documentId=history.documentId;
    closing.requestId=CropHostFeature::CreateRequestId();closing.expectedRevision=feature->GetState().history.stateRevision;
    int closedCount=0;CropDocumentOutcome closed;
    if (!feature->SendRequest(closing,[&](auto out){closed=std::move(out);++closedCount;}) || !wait([&]{return closedCount!=0;})) return 1;
    const bool closedOk=closedCount==1&&closed.status==CropEditStatus::Succeeded&&closed.documentStatus==CropDocumentStatus::Closed
        &&feature->GetHistory().documentId==0&&session.DetachFeature(*feature)&&session.DetachFeature(*probe)&&session.Stop();
    if(!GetCaseResult(closedOk,"CloseDocument destroys history only after release and remains detachable"))return 1;
    int failures=0;
    failures+=GetCaseResult(GetEmptyBuildStopRetryValid(),"EmptyResult followed only by Session Stop retries closes every document before the absolute deadline")?0:1;
    failures+=GetCaseResult(GetPendingCropCancelRouting(),"Pending crop cancellation respects public input and runtime scope")?0:1;
    failures+=GetCaseResult(GetMultiDocumentLifecycle(),"Multi-document Create/Activate preserves independent roots, results, replays and release ownership")?0:1;
    failures+=GetCaseResult(GetMultiDocumentLifecycle(true),"Dependent document Roots close before their producer scopes and render inputs")?0:1;
    failures+=GetCaseResult(GetMeshRootLifecycle(),"Mesh Root uses real dual-view preview, repeated publication and allocation-aware Return/Close")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true,3),"Repeated build preserves binding on retirement failure and publishes Root plus replacement atomically")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true,4),"Publishing a sibling branch from Root preserves historical outputs with live readers")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true,7),"Publishing a child preserves the adopted parent and both readable outputs")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true,5),"Closing an editing document preserves an externally selected primary revision and binding")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true,6),"Explicit ReturnToSource still restores Root after an external primary selection")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(false),"Detach cancels Building exactly once and retries the same close before releasing ports")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true),"Session Stop keeps Crop owned while a bare result array prevents release")?0:1;
    failures+=GetCaseResult(GetDetachedPreviewKeepsPrimaryValid(),
        "Discarding a preview keeps a Data.UseData adopted primary binding and its readable result")?0:1;
    failures+=GetCaseResult(GetCropDetachedCloseKeepsSourceVisible(),
        "Detached CloseDocument keeps the blocked result while unbinding the restored D0 viewport")?0:1;
    failures+=GetCaseResult(GetCropDetachedCloseExitsOnStopWhilePublished(),
        "Detached CloseDocument exits the stop retry through the offline ResultInUse path")?0:1;
#ifdef MVVCVTK_HAS_GAP_ANALYSIS
    failures+=GetCaseResult(GetCropCloseRetryValid(true,1),"Gap retires its eight controlled outputs before the dependent Crop can finish Session Stop")?0:1;
    failures+=GetCaseResult(GetCropCloseRetryValid(true,1,true),
        "R3B-P0-01 Session Stop retires the adopted Crop with volume, iso and Gap active")?0:1;
#endif
#ifdef MVVCVTK_HAS_PART_SEGMENTATION
    failures+=GetCaseResult(GetCropCloseRetryValid(true,2),"Part retires all controlled outputs and waits for a bare label array before Crop closes")?0:1;
#endif
    return failures;
}

// V5 negative matrix: real CropHostFeature boundary results must survive the
// HostInputRegistry registration wrapper. #1/#2 assert the internal disposition,
// the public (Rejected,nullopt) projection and fallback execute=0; #3 proves the
// per-call slot is cleared; the no-port fixture proves the inner catch turns a
// non-delivered boundary into Failed while the direct onTrigger remains the
// documented residual exception boundary.
int GetCropTriggerDispositionFailCount()
{
    int failureCount = 0;
    const auto check=[&](bool value,const char* text){return GetCaseResult(value,text)?0:1;};
    {
        auto feature = std::make_shared<CropHostFeature>();
        auto gate = std::make_shared<DocumentFeatureGate>(feature);
        CropTriggerHarness harness(feature,gate);
        if(!harness.ready) {
            failureCount += check(false,"Crop disposition fixture builds and publishes");
        } else {
            const auto target=GetCropTarget();
            const auto a=harness.Open(target),b=harness.Open(target),c=harness.Open(target);
            const bool isStarted=a&&b&&c&&harness.Start(target);
            auto controller=harness.session.GetInteractionController();
            ActionContext context;context.viewId="crop-primary";
            int fallbackCount=0;
            if(controller) InteractionControllerAccess::SetFallbackAction(*controller,
                [&](std::string_view,const ActionContext&){
                    ++fallbackCount;
                    return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
                });
            const bool isForced=isStarted&&controller
                &&CropHostTestAccess::ForceAmbiguousViewForTest(*feature,"crop-primary");
            InteractionInternal::ActionTriggerOutcome ambiguous;
            ActionTriggerResult ambiguousPublic;
            if(isForced) {
                ambiguous=InteractionControllerAccess::TriggerDetailed(*controller,"interaction.confirm",context);
                ambiguousPublic=controller->Trigger("interaction.confirm",context);
            }
            failureCount += check(isForced
                &&ambiguous.disposition==InteractionInternal::ActionTriggerDisposition::Invalid
                &&ambiguousPublic.GetAdmission()==ActionAdmissionStatus::Rejected
                &&!ambiguousPublic.GetFinalStatus()&&fallbackCount==0,
                "Ambiguous real Crop invalidates through the registered trigger wrapper");
            const auto d=harness.Open(target);
            const bool isRestarted=d&&harness.Start(target);
            InteractionInternal::ActionTriggerOutcome failed;
            ActionTriggerResult failedPublic;
            if(isRestarted) {
                failed=InteractionControllerAccess::TriggerDetailed(*controller,"interaction.confirm",context);
                failedPublic=controller->Trigger("interaction.confirm",context);
            }
            failureCount += check(isRestarted
                &&failed.disposition==InteractionInternal::ActionTriggerDisposition::Failed
                &&failedPublic.GetAdmission()==ActionAdmissionStatus::Rejected
                &&!failedPublic.GetFinalStatus()&&fallbackCount==0,
                "Real Crop ok=false maps to internal Failed and public rejection");
            ApplicationAction plain;plain.info.actionId="test.plainRejected";plain.info.ownerId="test";
            plain.info.bindings.push_back({"test.plainRejected.key",
                {InputTriggerKind::KeyPress,InputMouseButton::None,0,0,'R'},true,{},
                "",{InputTriggerKind::KeyPress}});
            plain.execute=[](const ActionContext&){
                return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
            };
            const bool isRegistered=isRestarted&&controller->RegisterAction(std::move(plain));
            InteractionInternal::ActionTriggerOutcome plainOutcome;
            if(isRegistered) {
                plainOutcome=InteractionControllerAccess::TriggerDetailed(*controller,"test.plainRejected",context);
            }
            failureCount += check(isRegistered
                &&plainOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Unavailable
                &&fallbackCount==0,
                "Rejected action after disposition failures continues without slot pollution");
        }
    }
    {
        auto feature = std::make_shared<CropHostFeature>();
        auto gate = std::make_shared<NoPortFeatureGate>(feature);
        CropTriggerHarness harness(feature,gate);
        if(!harness.ready) {
            failureCount += check(false,"No-port Crop disposition fixture builds and publishes");
        } else {
            const auto target=GetCropTarget();
            const bool isReady=harness.Open(target)!=0&&harness.Start(target);
            auto controller=harness.session.GetInteractionController();
            ActionContext context;context.viewId="crop-primary";
            int fallbackCount=0;
            if(controller) InteractionControllerAccess::SetFallbackAction(*controller,
                [&](std::string_view,const ActionContext&){
                    ++fallbackCount;
                    return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
                });
            InteractionInternal::ActionTriggerOutcome noPort;
            ActionTriggerResult noPortPublic;
            if(isReady&&controller) {
                noPort=InteractionControllerAccess::TriggerDetailed(*controller,"interaction.confirm",context);
                noPortPublic=controller->Trigger("interaction.confirm",context);
            }
            failureCount += check(isReady&&controller
                &&noPort.disposition==InteractionInternal::ActionTriggerDisposition::Failed
                &&noPortPublic.GetAdmission()==ActionAdmissionStatus::Rejected
                &&!noPortPublic.GetFinalStatus()&&fallbackCount==0,
                "Missing disposition port fails closed through the registered wrapper");
            bool hasThrown=false;
            InteractionInternal::TriggerDispositionDelivery delivery=
                InteractionInternal::TriggerDispositionDelivery::NoPort;
            if(isReady&&gate->control&&gate->control->capturedInput
                &&gate->control->capturedInput->onTrigger) {
                try {
                    gate->control->capturedInput->onTrigger("interaction.confirm",context);
                } catch(const InteractionInternal::TriggerDispositionDeliveryFailure& error) {
                    hasThrown=true;delivery=error.GetDelivery();
                }
            }
            failureCount += check(isReady&&hasThrown
                &&delivery==InteractionInternal::TriggerDispositionDelivery::NoPort,
                "Direct boundary onTrigger without a port exposes the residual delivery failure");
        }
    }
    return failureCount;
}

int GetCropFailCount()
{
    int failureCount = GetCropTriggerDispositionFailCount();
    const auto target = GetCropTarget();
    int unattachedCallbackCount = 0;
    auto unattachedFeature =
        std::make_shared<CropHostFeature>();
    const bool isUnattachedRejected =
        !SendBuild(*unattachedFeature,
            [&unattachedCallbackCount](CropBuildResult) {
                ++unattachedCallbackCount;
            });

    HostFeatureContext standaloneContext;
    standaloneContext.views =
        std::make_shared<ViewPortProbe>();
    standaloneContext.data =
        std::make_shared<DataPortProbe>();
    standaloneContext.host =
        std::make_shared<HostControlProbe>();
    CropHostFeature standaloneFeature;
    const bool isStandaloneRejected =
        !HostTestSupport::Attach(standaloneFeature, standaloneContext);
    const auto narrowFeature = std::make_shared<CropHostFeature>();
    const auto controlProbe = std::dynamic_pointer_cast<HostControlProbe>(standaloneContext.host);
    if (controlProbe) controlProbe->attachmentId = 77;
    const bool isNarrowAccepted = HostTestSupport::Attach(narrowFeature, standaloneContext)
        && HostTestSupport::Attach(narrowFeature, standaloneContext)
        && controlProbe && controlProbe->inputCalls == 1;
    auto otherHost = std::make_shared<HostControlProbe>();
    otherHost->attachmentId = 78;
    HostFeatureContext otherContext = standaloneContext;
    otherContext.host = otherHost;
    const bool isActiveMountProtected =
        !HostTestSupport::Attach(narrowFeature, otherContext)
        && controlProbe && controlProbe->inputCalls == 1
        && otherHost->inputCalls == 0
        && FeatureInternal::GetOperationStateProvider(HostTestSupport::GetAdapter(narrowFeature), 77) != nullptr;
    const bool isInputIndependent = isNarrowAccepted
        && HostTestSupport::Detach(narrowFeature) && HostTestSupport::Detach(narrowFeature)
        && controlProbe && controlProbe->inputCalls == 2
        && controlProbe->statusCalls == 0
        && FeatureInternal::GetOperationStateProvider(HostTestSupport::GetAdapter(narrowFeature), 77) == nullptr;
    failureCount += GetCaseResult(
        isUnattachedRejected
            && unattachedCallbackCount == 0
            && isStandaloneRejected && isInputIndependent
            && isActiveMountProtected,
        "裁切拒绝无效所有权，成对登记统一输入且不要求应用状态端口") ? 0 : 1;

    // B5: zero attachment id and an occupied provider slot must reject before
    // any input attach or half-mount.
    HostFeatureContext zeroIdContext = standaloneContext;
    auto zeroIdControl = std::make_shared<HostControlProbe>();
    zeroIdControl->attachmentId = 0;
    zeroIdContext.host = zeroIdControl;
    auto zeroIdFeature = std::make_shared<CropHostFeature>();
    const bool isZeroIdRejected = !HostTestSupport::Attach(zeroIdFeature, zeroIdContext)
        && zeroIdControl->inputCalls == 0;
    auto conflictFeature = std::make_shared<CropHostFeature>();
    auto conflictControl = std::make_shared<HostControlProbe>();
    conflictControl->attachmentId = 88;
    HostFeatureContext conflictContext = standaloneContext;
    conflictContext.host = conflictControl;
    StateProviderProbe providerProbe;
    const bool isSlotReserved = FeatureInternal::RegisterOperationStateProvider(
        HostTestSupport::GetAdapter(conflictFeature), 88, &providerProbe);
    const bool isConflictRejected = isSlotReserved
        && !HostTestSupport::Attach(conflictFeature, conflictContext)
        && conflictControl->inputCalls == 0;
    FeatureInternal::UnregisterOperationStateProvider(HostTestSupport::GetAdapter(conflictFeature), 88);
    auto failingControl = std::make_shared<HostControlProbe>();
    failingControl->attachmentId = 89;
    failingControl->rejectAttach = true;
    failingControl->boundFeatureId = "crop.preexisting";
    HostFeatureContext failingContext = standaloneContext;
    failingContext.host = failingControl;
    auto failingFeature = std::make_shared<CropHostFeature>();
    const bool isFreshFailureClean = !HostTestSupport::Attach(failingFeature, failingContext)
        && failingControl->inputCalls == 1
        && failingControl->detachCalls == 0
        && failingControl->boundFeatureId == "crop.preexisting"
        && failingControl->activeViewCalls == 0
        && failingControl->completeCalls == 0
        && FeatureInternal::GetOperationStateProvider(HostTestSupport::GetAdapter(failingFeature), 89) == nullptr;
    auto retryControl = std::make_shared<HostControlProbe>();
    retryControl->attachmentId = 90;
    HostFeatureContext retryContext = standaloneContext;
    retryContext.host = retryControl;
    const bool isFreshRetryAccepted = HostTestSupport::Attach(failingFeature, retryContext)
        && retryControl->inputCalls == 1;
    (void)HostTestSupport::Detach(failingFeature);
    failureCount += GetCaseResult(
        isZeroIdRejected && isConflictRejected
            && isFreshFailureClean && isFreshRetryAccepted,
        "裁切附件事务拒绝零 id、已占用状态端口与 fresh 失败且不半挂接") ? 0 : 1;

    std::shared_ptr<FeatureViewService> retiredService;
    bool isLeaseFixtureReady = false;
    bool isPortsNarrow = false;
    bool isWrongThreadRejected = false;
    {
        VtkAppHostSession leaseSession(GetCropSessionConfig());
        auto leaseProbe = std::make_shared<ContextProbeFeature>();
        const bool isLeaseBuilt = leaseSession.BuildSession();
        const bool isLeaseAttached =
            leaseSession.AttachFeature(leaseProbe);
        retiredService = leaseProbe->GetViewService(
            "crop-primary");
        const auto retiredOverlay =
            leaseProbe->GetViewOverlay("crop-primary");
        isPortsNarrow = retiredService
            && retiredOverlay
            && static_cast<const void*>(retiredService.get())
                != static_cast<const void*>(retiredOverlay.get());
        const bool isPortReady = isLeaseBuilt
            && isLeaseAttached
            && retiredService
            && retiredService->SetRenderNeeded();
        std::thread wrongPortThread([&] {
            isWrongThreadRejected = retiredService
                && !retiredService->SetRenderNeeded();
        });
        wrongPortThread.join();
        const bool isLeaseDetached = isLeaseAttached
            && leaseSession.DetachFeature(*leaseProbe);
        isLeaseFixtureReady = isPortReady
            && isLeaseDetached;
    }
    const bool isRetiredPortRejected = retiredService
        && !retiredService->SetRenderNeeded();
    failureCount += GetCaseResult(
        isLeaseFixtureReady
            && isPortsNarrow
            && isWrongThreadRejected
            && isRetiredPortRejected,
        "Feature ports hide App identity and reject wrong-thread or retired leases") ? 0 : 1;

    VtkAppHostSession session(GetCropSessionConfig());
    auto feature = std::make_shared<CropHostFeature>();
    auto tickGate = std::make_shared<CropTickGate>(feature);
    const auto initialState = feature->GetState();
    auto contextProbe =
        std::make_shared<ContextProbeFeature>();
    const bool isBuilt = session.BuildSession();
    const bool isAttached =
        session.AttachFeature(tickGate);
    const bool isProbeAttached =
        session.AttachFeature(contextProbe);
    const bool isInputAttached = bool(session.GetInteractionController());
    const auto* endpoint = session.GetPrimaryEndpoint();
    const auto* timerEndpoint =
        session.GetRenderViewEndpoint("crop-timer");
    if (!isBuilt || !isAttached || !isProbeAttached
        || !isInputAttached
        || !endpoint
        || !timerEndpoint
        || !endpoint->interactor
        || !endpoint->renderWindow
        || !endpoint->renderer
        || !timerEndpoint->interactor
        || !timerEndpoint->renderWindow) {
        GetCaseResult(false,
            "Crop fixture builds the public Session/Feature chain");
        return 1;
    }
    endpoint->renderWindow->SetOffScreenRendering(1);
    endpoint->renderWindow->SetSize(200, 200);

    HostInternal::TimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView = {
        "crop-timer", false,
        HostRenderViewRole::Auxiliary };
    const bool isTimerAttached = HostInternal::SetSessionTimer(session, timer);
    const bool isSessionStarted = isTimerAttached && HostInternal::ActivateSession(session);
    bool isReloadComplete = false;
    bool isReloadSucceeded = false;
    const bool isReloadSent = SendReload(
        session, isReloadComplete, isReloadSucceeded);
    for (int poll = 0;
        isReloadSent && !isReloadComplete && poll < 500;
        ++poll) {
        SendTicks(*timerEndpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    failureCount += GetCaseResult(
        !initialState.isActive
            && !initialState.isPublishing
            && initialState.history.operationCount == 0
            && isTimerAttached
            && isSessionStarted
            && isReloadSent
            && isReloadComplete
            && isReloadSucceeded,
        "Crop fixture publishes an image through Session data API") ? 0 : 1;

    const auto waitFeature=[&](const std::function<bool()>& ready) {
        for(int poll=0;poll<2500;++poll){if(ready())return true;SendHostTick(*endpoint,*timerEndpoint);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        return ready();
    };
    const auto createDocument=[&](DataRevisionRef source,const CropHostTarget& views) {
        CropDocumentRequest request;request.action=CropDocumentAction::CreateDocument;request.requestId=CropHostFeature::CreateRequestId();
        request.sourceRevision=source;request.target=views;const auto accepted=feature->SendRequest(request);
        return accepted&&waitFeature([&]{const auto out=feature->GetDocumentOutcome(accepted.documentId,request.requestId);return out&&out->status==CropEditStatus::Succeeded;});
    };
    // Keep reader-bearing assertions inside this scope. Detach below must run
    // only after the test has released the published result snapshots/arrays.
    {
    const auto expectedSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    const DataRevisionRef nextRef{
        expectedSnapshot->data->self.entityId,
        expectedSnapshot->data->self.generation + 1 };
    const auto buildReplacement = [&]() {
        DataTransaction transaction;
        transaction.outputs.push_back(DataRevisionDraft{
            expectedSnapshot->data->self.entityId,
            expectedSnapshot->data->self.generation,
            expectedSnapshot->data->type,
            expectedSnapshot->data->inputs,
            expectedSnapshot->data->payload,
            expectedSnapshot->data->provenance });
        transaction.bindings.push_back(DataBindingUpdate{
            std::string(primaryVolumeBinding),
            expectedSnapshot->binding->revision,
            true,
            expectedSnapshot->binding->target,
            nextRef });
        return transaction;
    };
    DataCommitResult wrongThreadWrite;
    std::thread wrongDataThread([&] {
        wrongThreadWrite = contextProbe->m_data->SetDataCommit(
            buildReplacement());
    });
    wrongDataThread.join();
    const auto throwingObserver = contextProbe->m_data->AttachDataChange(
        [](const DataChangeSet&) { throw 1; });
    DataCommitId observedCommit = 0;
    const auto readingObserver = contextProbe->m_data->AttachDataChange(
        [&contextProbe, &observedCommit](const DataChangeSet& change) {
            const auto graph = contextProbe->m_data->GetDataGraph();
            if (graph.commitId == change.commitId) {
                observedCommit = change.commitId;
            }
        });
    const auto published = contextProbe->m_data->SetDataCommit(
        buildReplacement());
    const bool isPublishedInputApplied = WaitForRenderInput(
        *timerEndpoint, contextProbe->GetViewService("crop-primary"),
        contextProbe->m_data->GetPrimaryImage());
    const bool areObserversDetached =
        contextProbe->m_data->DetachDataChange(throwingObserver)
        && contextProbe->m_data->DetachDataChange(readingObserver);
    const auto stale = contextProbe->m_data->SetDataCommit(
        buildReplacement());
    const auto publishedSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    const auto publishedGraph = contextProbe->m_data->GetDataGraph();
    const auto hostDataState = session.GetRenderViewState({
        "crop-primary", false, HostRenderViewRole::Primary3D });
    failureCount += GetCaseResult(
        wrongThreadWrite.status == DataCommitStatus::Rejected
            && isPublishedInputApplied
            && published.status == DataCommitStatus::Succeeded
            && stale.status == DataCommitStatus::Rejected
            && observedCommit == published.commitId
            && areObserversDetached
            && publishedSnapshot
            && publishedSnapshot->data->self == nextRef
            && publishedSnapshot->binding->revision
                == expectedSnapshot->binding->revision + 1
            && !contextProbe->m_data->GetData(
                expectedSnapshot->graph, nextRef)
            && contextProbe->m_data->GetData(publishedGraph, nextRef)
            && hostDataState
            && hostDataState->dataRevision == nextRef
            && hostDataState->bindingRevision
                == publishedSnapshot->binding->revision,
        "Feature Data Port enforces owner thread, snapshot, observer and Binding CAS") ? 0 : 1;
    failureCount += GetCaseResult(
        GetCoreWriterContract(),
        "Core writer publishes before notification and weak closures expire safely") ? 0 : 1;

    const bool isUnknownTypeRegistered =
        contextProbe->m_data->SetDataType(DataTypeDescriptor{
            UnknownCropPayload::Type,
            { DataFacetId{ "unsupported-crop-input" } },
            [](const IDataPayload& payload, std::string&) {
                return dynamic_cast<const UnknownCropPayload*>(&payload)
                    != nullptr;
            } });
    const auto unknownEntity =
        contextProbe->m_data->CreateDataEntityId();
    const DataRevisionRef unknownRef{ unknownEntity, 1 };
    DataTransaction unknownInput;
    unknownInput.outputs.push_back(DataRevisionDraft{
        unknownEntity, 0, UnknownCropPayload::Type, {},
        std::make_shared<const UnknownCropPayload>(), std::nullopt });
    unknownInput.bindings.push_back(DataBindingUpdate{
        std::string(cropInputBinding), 0, true, {}, unknownRef });
    const auto unknownCommit = contextProbe->m_data->SetDataCommit(
        std::move(unknownInput));
    const auto beforeUnknownStart =
        contextProbe->m_data->GetDataGraph();
    auto unsupportedTarget = GetCropTarget();
    unsupportedTarget.inputBinding = std::string(cropInputBinding);
    const bool isUnknownInputRejected = !CropHostTestAccess::StartWidget(*feature, unsupportedTarget);
    const auto afterUnknownStart =
        contextProbe->m_data->GetDataGraph();
    DataTransaction clearUnknown;
    clearUnknown.bindings.push_back(DataBindingUpdate{
        std::string(cropInputBinding), 1, true, unknownRef, {} });
    const auto clearUnknownResult = contextProbe->m_data->SetDataCommit(
        std::move(clearUnknown));
    failureCount += GetCaseResult(
        isUnknownTypeRegistered
            && unknownCommit.status == DataCommitStatus::Succeeded
            && isUnknownInputRejected
            && beforeUnknownStart.commitId == afterUnknownStart.commitId
            && !feature->GetState().isActive
            && clearUnknownResult.status == DataCommitStatus::Succeeded
            && contextProbe->m_data->GetPrimaryImage()->data->self
                == nextRef,
        "Crop rejects unsupported facets without publishing partial state") ? 0 : 1;
    // 让主视图消费 probe 发布的新 snapshot；主视图不承载 Host timer，
    // 因此不会提前推进后续 Feature worker。
#ifdef MVVCVTK_HAS_GAP_ANALYSIS
    const bool isPrimaryRenderCurrent = WaitForRenderInput(
        *timerEndpoint,
        contextProbe->GetViewService("crop-primary"),
        publishedSnapshot);
    failureCount += GetCaseResult(
        isPrimaryRenderCurrent,
        "Feature publication converges the primary render input") ? 0 : 1;

    const bool isInitialNodeRejected =
        !feature->SendRequest(GetRootRequest(*feature));
    const auto beforeKeys = feature->GetState();
    for (char keyCode = 'a'; keyCode <= 'j'; ++keyCode) {
        (void)GetKeyHandled(*endpoint, keyCode);
    }
    const auto afterKeys = feature->GetState();
    failureCount += GetCaseResult(
        !afterKeys.isActive && beforeKeys.history.nodeCount == afterKeys.history.nodeCount,
        "Crop alone does not interpret application shortcut keys") ? 0 : 1;

    int rejectedBuildCount = 0;
    CropEditRequest invalidPrune;invalidPrune.kind=CropEditKind::Prune;
    invalidPrune.documentId=feature->GetState().history.documentId;
    invalidPrune.requestId=CropHostFeature::CreateRequestId();
    invalidPrune.expectedRevision=feature->GetState().history.stateRevision;
    invalidPrune.prune.nodeIds={0};
    // 公开请求面在无当前文档时同样严格：非法编辑/文档/构建/SaveRoi 请求全部拒绝。
    CropDocumentRequest returnWithTarget;
    returnWithTarget.documentId=feature->GetState().history.documentId;
    returnWithTarget.requestId=CropHostFeature::CreateRequestId();
    returnWithTarget.target=target;
    CropDocumentRequest saveRoiWithoutMetadata;
    saveRoiWithoutMetadata.action=CropDocumentAction::SaveRoi;
    saveRoiWithoutMetadata.documentId=feature->GetState().history.documentId;
    saveRoiWithoutMetadata.requestId=CropHostFeature::CreateRequestId();
    saveRoiWithoutMetadata.target=target;
    CropBuildRequest buildWithoutIdentity;
    buildWithoutIdentity.requestId=0;
    const bool isStrict = !feature->SendRequest(invalidPrune)
        && !CropHostTestAccess::StartWidget(*feature, target, std::nullopt,
            static_cast<CropRemovalMode>(999))
        && !feature->SendRequest(std::move(returnWithTarget))
        && !feature->SendRequest(std::move(saveRoiWithoutMetadata))
        && !feature->SendRequest(std::move(buildWithoutIdentity))
        && !CropHostTestAccess::SelectPreviousNode(*feature);
    const bool isSyncBuildRejected =
        !SendBuild(*feature, [&rejectedBuildCount](CropBuildResult) {
                ++rejectedBuildCount;
            });
    SendHostTick(*endpoint, *timerEndpoint);
    const bool isInactiveHistoryRejected =
        !CropHostTestAccess::SelectPreviousNode(*feature)
        && !CropHostTestAccess::SelectNextNode(*feature);
    bool isWrongThreadAccepted = true;
    int wrongThreadCallbackCount = 0;
    std::thread wrongThread([&] {
        isWrongThreadAccepted = bool(SendBuild(*feature, [&wrongThreadCallbackCount](CropBuildResult) {
                ++wrongThreadCallbackCount;
            }));
    });
    wrongThread.join();
    failureCount += GetCaseResult(
        isStrict
            && isSyncBuildRejected
            && rejectedBuildCount == 0
            && isInitialNodeRejected
            && isInactiveHistoryRejected
            && !isWrongThreadAccepted
            && wrongThreadCallbackCount == 0,
        "Crop request fields and rejected BuildResult callbacks stay strict") ? 0 : 1;

    auto splitTarget = target;
    splitTarget.referenceView = {
        "crop-timer", false,
        HostRenderViewRole::Auxiliary };
    const bool isSplitCreated=createDocument(publishedSnapshot->data->self,splitTarget);
    const bool isSplitStarted = isSplitCreated&&CropHostTestAccess::StartWidget(*feature, splitTarget);
    SendHostTick(*endpoint, *timerEndpoint);
    const auto splitService =
        contextProbe->GetViewService("crop-timer");
    auto* splitVolumes = timerEndpoint
        && timerEndpoint->renderer
        ? timerEndpoint->renderer->GetVolumes()
        : nullptr;
    if (splitVolumes) {
        splitVolumes->InitTraversal();
    }
    auto* splitVolume = splitVolumes
        ? splitVolumes->GetNextVolume()
        : nullptr;
    auto* splitMapper = splitVolume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(
            splitVolume->GetMapper())
        : nullptr;
    auto* splitQualityInput = splitMapper
        ? splitMapper->GetInputConnection(0, 0)
        : nullptr;
    auto* splitQualityMask = splitMapper
        ? splitMapper->GetMaskInput()
        : nullptr;
    const double splitSampleDistance =
        splitMapper ? splitMapper->GetSampleDistance() : 0.0;
    const double splitImageDistance =
        splitMapper ? splitMapper->GetImageSampleDistance() : 0.0;
    // Box/Plane 最终都通过 referenceService 写入同一通用交互轴；
    // 直接切换该轴可稳定验证 scope 与 producer 锁定，不依赖 VTK picking 偶然性。
    const InteractionSource splitDragSource{
        "crop.context.probe", "drag"
    };
    const bool isSplitDragSet = splitService
        && splitService->SetInteracting(
            splitDragSource, true);
    SendHostTick(*endpoint, *timerEndpoint);
    const bool isSplitLocked = splitMapper
        && splitQualityInput
        && splitMapper->GetInputConnection(0, 0)
            == splitQualityInput
        && splitMapper->GetMaskInput() == splitQualityMask
        && splitMapper->GetAutoAdjustSampleDistances() == 0
        && std::abs(splitImageDistance - 1.0) < 1e-12
        && std::abs(
            splitMapper->GetMinimumImageSampleDistance() - 4.0)
            < 1e-12
        && std::abs(
            splitMapper->GetMaximumImageSampleDistance() - 4.0)
            < 1e-12
        && std::abs(
            splitMapper->GetImageSampleDistance() - 4.0)
            < 1e-12
        && std::abs(
            splitMapper->GetSampleDistance()
                - splitSampleDistance * 4.0) < 1e-12
        && splitMapper->GetUseJittering() != 0;
    const bool isSplitDragClear = splitService
        && splitService->SetInteracting(
            splitDragSource, false);
    SendHostTick(*endpoint, *timerEndpoint);
    const bool isSplitQualityRestored = splitMapper
        && splitMapper->GetInputConnection(0, 0)
            == splitQualityInput
        && splitMapper->GetMaskInput() == splitQualityMask
        && splitMapper->GetAutoAdjustSampleDistances() != 0
        && std::abs(
            splitMapper->GetImageSampleDistance()
                - splitImageDistance) < 1e-12
        && std::abs(
            splitMapper->GetSampleDistance()
                - splitSampleDistance) < 1e-12
        && splitMapper->GetUseJittering() != 0;
    failureCount += GetCaseResult(
        isSplitStarted
            && session.GetRenderViewState({
                "crop-primary", false,
                HostRenderViewRole::Auxiliary }).value_or(
                    HostRenderViewState{}).isFeatureActive
            && session.GetRenderViewState({
                "crop-timer", false,
                HostRenderViewRole::Auxiliary }).value_or(
                    HostRenderViewState{}).isFeatureActive
            && isSplitDragSet
            && isSplitLocked
            && isSplitDragClear
            && isSplitQualityRestored,
        "Crop keeps one quality input and mapper through split reference drag") ? 0 : 1;

    const auto beforeRetarget=feature->GetHistory(0,0,1);
    const bool isRetargetRejected=!CropHostTestAccess::StartWidget(*feature, target)
        &&feature->GetHistory().documentId==beforeRetarget.documentId&&feature->GetHistory().stateRevision==beforeRetarget.stateRevision;
    const bool isTargetCreated=createDocument(publishedSnapshot->data->self,target);
    const bool isStarted = isRetargetRejected&&isTargetCreated&&CropHostTestAccess::StartWidget(*feature, target);
    const auto startedState = feature->GetState();
    auto noInputTarget = target;
    noInputTarget.inputBinding.clear();
    const bool isMissingInputRejected = !CropHostTestAccess::StartWidget(*feature, noInputTarget);
    auto emptyExplicitTarget = target;
    emptyExplicitTarget.targetViews = {};
    const bool isEmptyExplicitRejected =
        !CropHostTestAccess::StartWidget(*feature, emptyExplicitTarget);
    auto unknownExplicitTarget = target;
    unknownExplicitTarget.targetViews.viewIds = {
        "crop-primary", "missing-view" };
    const bool isUnknownExplicitRejected =
        !CropHostTestAccess::StartWidget(*feature, unknownExplicitTarget);
    const auto preservedState = feature->GetState();
    const bool isModeSet = CropHostTestAccess::StartWidget(*feature, target, std::nullopt, CropRemovalMode::RemoveInside);
    const bool isBoxSet = CropHostTestAccess::StartWidget(*feature, target, CropShape::Box);
    const double imageBounds[6] = {
        0.0, 3.0, 0.0, 3.0, 0.0, 3.0 };
    endpoint->renderer->ResetCamera(imageBounds);
    endpoint->renderWindow->Render();
    failureCount += GetCaseResult(
        isStarted
            && session.GetRenderViewState({
                "crop-primary", false,
                HostRenderViewRole::Auxiliary }).value_or(
                    HostRenderViewState{}).isFeatureActive
            && !session.GetRenderViewState({
                "crop-timer", false,
                HostRenderViewRole::Auxiliary }).value_or(
                    HostRenderViewState{}).isFeatureActive
            && startedState.isActive
            && !startedState.isPublishing
            && isMissingInputRejected
            && isEmptyExplicitRejected
            && isUnknownExplicitRejected
            && preservedState.isActive
            && preservedState.history.nodeCount
                == startedState.history.nodeCount
            && preservedState.history.operationCount
                == startedState.history.operationCount
            && isModeSet
            && isBoxSet,
        "Start, Mode and Box flow through CropHostFeature::SendRequest") ? 0 : 1;

    const bool isPreviousRejected =
        !CropHostTestAccess::SelectPreviousNode(*feature);
    const bool isNextRejected =
        !CropHostTestAccess::SelectNextNode(*feature);
    bool isNode = false;
    for (int poll = 0; !isNode && poll < 500; ++poll) {
        isNode = feature->SendRequest(GetRootRequest(*feature)).isAccepted;
        if (!isNode) {
            SendHostTick(*endpoint, *timerEndpoint);
            std::this_thread::sleep_for(
                std::chrono::milliseconds(1));
        }
    }
    const bool rootReturned=isNode && WaitForCropNode(*feature,*endpoint,*timerEndpoint,0);
    const bool isRootRestarted=rootReturned && CropHostTestAccess::StartWidget(*feature, target);
    const bool isRearmed = isRootRestarted && CropHostTestAccess::StartWidget(*feature, target, std::nullopt, CropRemovalMode::RemoveInside);
    const bool isBoxRearmed = CropHostTestAccess::StartWidget(*feature, target, CropShape::Box);
    failureCount += GetCaseResult(
        isPreviousRejected
            && isNextRejected
            && isNode
            && isRearmed
            && isBoxRearmed,
        "History actions preserve strict state while Node can be re-armed") ? 0 : 1;

    // 集成场景只驱动 Crop widget；临时移除相机 style，避免其先消费
    // 合成窗口里的鼠标拖拽事件。
    endpoint->interactor->SetInteractorStyle(nullptr);
    const bool isWidgetSent = SendCropInput(
        *feature, *endpoint, *timerEndpoint,
        imageBounds);
    const auto committedState = feature->GetState();
    failureCount += GetCaseResult(
        isWidgetSent
            && committedState.history.nodeCount == 1
            && committedState.history.operationCount == 1
            && committedState.history.hasEditableOp,
        "Box interaction creates one committed Crop operation") ? 0 : 1;

    // 已完成的交互历史可独立保存为公共 ROI；不触发物化或改写绑定。
    const auto beforeRoiSave=contextProbe->m_data->GetDataGraph();
    const auto catalogBefore=contextProbe->m_data->GetDataBinding(beforeRoiSave,roiCatalogBinding);
    const auto primaryBefore=session.GetImageDescriptor();
    const auto cropBefore=feature->GetState();
    int saveCount=0; CropDocumentOutcome savedRoi;
    const auto saveAdmission=SendSaveRoi(*feature,target,"crop-saved",
        catalogBefore ? catalogBefore->revision:0,
        [&](CropDocumentOutcome value) {
            savedRoi=std::move(value); ++saveCount;
            (void)session.GetRoiDescriptors();
        });
    const bool saveAccepted=bool(saveAdmission);
    const auto afterRoiSave=contextProbe->m_data->GetDataGraph();
    const auto primaryAfter=session.GetImageDescriptor();
    if (!saveAccepted || savedRoi.status!=CropEditStatus::Succeeded || saveCount!=1) std::cerr << "Crop SaveRoi diagnostics accepted=" << saveAccepted
        << " count=" << saveCount << " status=" << int(savedRoi.status) << " failure=" << int(savedRoi.failureReason) << " message=" << savedRoi.message << '\n';
    failureCount += GetCaseResult(saveAccepted && saveCount==1 && savedRoi.status==CropEditStatus::Succeeded
        && GetDataRevisionRefValid(savedRoi.recipeRevision) && GetDataRevisionRefValid(savedRoi.roiRevision)
        && savedRoi.recipeRevision==savedRoi.roiRevision
        && feature->GetHistory().results.empty()
        && session.GetRoiDescriptor(savedRoi.recipeRevision).has_value()
        && afterRoiSave.commitId==beforeRoiSave.commitId+1 && primaryBefore && primaryAfter
        && primaryBefore->dataRevision==primaryAfter->dataRevision && primaryBefore->bindingRevision==primaryAfter->bindingRevision
        && feature->GetState().outputRevision==cropBefore.outputRevision,
        "Crop SaveRoi commits only ROI/catalog and permits callback reentry") ? 0 : 1;

    // 目录版本锁冲突：请求被接纳但以失败回执结束，且不产生部分提交。
    int conflictSaveCount=0; CropDocumentOutcome conflictSaved;
    const auto conflictAdmission=SendSaveRoi(*feature,target,"crop-saved-conflict",
        (catalogBefore ? catalogBefore->revision:0)+2,
        [&](CropDocumentOutcome value) {
            conflictSaved=std::move(value); ++conflictSaveCount;
        });
    failureCount += GetCaseResult(bool(conflictAdmission) && conflictSaveCount==1
        && conflictSaved.status==CropEditStatus::Failed
        && conflictSaved.failureReason==CropFailure::VersionMismatch
        && !GetDataRevisionRefValid(conflictSaved.roiRevision)
        && conflictSaved.commitId==0
        && contextProbe->m_data->GetDataGraph().commitId==afterRoiSave.commitId,
        "Crop SaveRoi rejects a stale catalog revision without a partial commit") ? 0 : 1;

    // 非零文档版本是显式锁；不匹配必须在 SetRoi 前拒绝且不投递回调。
    CropDocumentRequest staleDocumentSave;
    staleDocumentSave.action=CropDocumentAction::SaveRoi;
    staleDocumentSave.documentId=feature->GetHistory().documentId;
    staleDocumentSave.requestId=CropHostFeature::CreateRequestId();
    staleDocumentSave.expectedRevision=feature->GetHistory().stateRevision+1;
    staleDocumentSave.target=target;
    staleDocumentSave.roiMetadata=RoiMetadata{"crop-saved-stale"};
    int staleDocumentCount=0;
    const auto staleDocumentAdmission=feature->SendRequest(staleDocumentSave,
        [&](CropDocumentOutcome){++staleDocumentCount;});
    failureCount += GetCaseResult(!staleDocumentAdmission
        && staleDocumentAdmission.failureReason==CropFailure::StateVersionMismatch
        && staleDocumentCount==0
        && contextProbe->m_data->GetDataGraph().commitId==afterRoiSave.commitId,
        "Crop SaveRoi rejects a nonzero stale document revision before SetRoi") ? 0 : 1;

    // 已接纳的编辑 requestId 不能被 SaveRoi 复用。
    CropEditRequest reusedEdit;
    reusedEdit.documentId=feature->GetHistory().documentId;
    reusedEdit.requestId=CropHostFeature::CreateRequestId();
    reusedEdit.expectedRevision=feature->GetHistory().stateRevision;
    reusedEdit.kind=CropEditKind::Select;
    reusedEdit.nodeId=feature->GetHistory().appliedHead;
    const bool isReusedEditDone=bool(feature->SendRequest(reusedEdit))
        &&waitFeature([&]{const auto out=feature->GetOutcome(reusedEdit.documentId,reusedEdit.requestId);
            return out&&out->status==CropEditStatus::Succeeded;});
    CropDocumentRequest reusedSave;
    reusedSave.action=CropDocumentAction::SaveRoi;
    reusedSave.documentId=feature->GetHistory().documentId;
    reusedSave.requestId=reusedEdit.requestId;
    reusedSave.target=target;
    reusedSave.roiMetadata=RoiMetadata{"crop-saved-reused"};
    const auto reusedSaveAdmission=feature->SendRequest(reusedSave);
    failureCount += GetCaseResult(isReusedEditDone&&!reusedSaveAdmission
        && reusedSaveAdmission.failureReason==CropFailure::InvalidRequest
        && contextProbe->m_data->GetDataGraph().commitId==afterRoiSave.commitId,
        "Crop SaveRoi rejects a request id already owned by an edit") ? 0 : 1;

    const bool isPrevious = CropHostTestAccess::SelectPreviousNode(*feature);
    const bool isPreviousCommitted = isPrevious
        && WaitForCropNode(
            *feature, *endpoint, *timerEndpoint, 0);
    const auto previousState = feature->GetState();
    const bool isNext = CropHostTestAccess::SelectNextNode(*feature);
    const bool isNextCommitted = isNext
        && WaitForCropNode(
            *feature, *endpoint, *timerEndpoint, 1);
    const auto nextState = feature->GetState();
    failureCount += GetCaseResult(
        isPreviousCommitted
            && previousState.history.nodeCount == 0
            && isNextCommitted
            && nextState.history.nodeCount == 1,
        "Previous and Next move the committed Crop history in both directions") ? 0 : 1;

    const bool isHistoryRearmed=CropHostTestAccess::StartWidget(*feature, target);
    const bool isHistoryExited = isHistoryRearmed&&CropHostTestAccess::ExitWidget(*feature);
    const bool isPreviousAfterExit = CropHostTestAccess::SelectPreviousNode(*feature);
    const bool isPreviousAfterExitCommitted = isPreviousAfterExit
        && WaitForCropNode(
            *feature, *endpoint, *timerEndpoint, 0);
    const auto previousAfterExit = feature->GetState();
    const bool isNextAfterExit = CropHostTestAccess::SelectNextNode(*feature);
    const bool isNextAfterExitCommitted = isNextAfterExit
        && WaitForCropNode(
            *feature, *endpoint, *timerEndpoint, 1);
    const auto nextAfterExit = feature->GetState();
    failureCount += GetCaseResult(
        isHistoryExited
            && !previousAfterExit.isActive
            && isPreviousAfterExitCommitted
            && previousAfterExit.history.nodeCount == 0
            && isNextAfterExitCommitted
            && nextAfterExit.history.nodeCount == 1,
        "Exit hides Crop widgets without locking committed history navigation") ? 0 : 1;

    const auto checkPosePreservesCrop = [&]() {
        const auto& transform = contextProbe->m_transform;
        const auto before = transform ? transform->GetTransformState() : std::nullopt;
        const auto inputBefore = contextProbe->m_data->GetPrimaryImage();
        if (!before || !inputBefore) return false;
        const auto historyBefore = feature->GetState().history;
        const auto graphBefore = contextProbe->m_data->GetDataGraph().commitId;
        const auto maskTime = inputBefore->validityMask
            ? inputBefore->validityMask->GetMTime() : 0;
        const auto setPose = [&](const std::array<double,16>& matrix) {
            const auto snapshot = transform->GetTransformState();
            const auto token = snapshot ? transform->StartTransform(*snapshot) : std::nullopt;
            if (!token || !transform->SetTransformCommit(*token,1,matrix)) return false;
            for (int poll=0; poll<500; ++poll) {
                SendHostTick(*endpoint,*timerEndpoint);
                const auto current = transform->GetTransformState();
                if (current && !current->editToken)
                    return current->modelToWorld==matrix;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        };
        const std::array<double,16> rotated{0,-1,0,0, 1,0,0,0, 0,0,1,0, 0,0,0,1};
        if (!setPose(rotated)) return false;
        const auto inputAfter = contextProbe->m_data->GetPrimaryImage();
        const auto historyAfter = feature->GetState().history;
        const bool isPreserved = inputAfter
            && inputAfter->data == inputBefore->data
            && inputAfter->image == inputBefore->image
            && inputAfter->validityMask == inputBefore->validityMask
            && (!inputAfter->validityMask || inputAfter->validityMask->GetMTime()==maskTime)
            && contextProbe->m_data->GetDataGraph().commitId==graphBefore
            && historyAfter.nodeCount==historyBefore.nodeCount
            && historyAfter.operationCount==historyBefore.operationCount;
        const bool isRestored = setPose(before->modelToWorld);
        return isPreserved && isRestored;
    };
    failureCount += GetCaseResult(
        nextAfterExit.history.nodeCount==1 && checkPosePreservesCrop(),
        "Model pose commit preserves Crop committed history and data graph") ? 0 : 1;

    const auto cropExpected =
        contextProbe->m_data->GetPrimaryImage();
    tickGate->isPaused = true;
    int staleCompleteCount = 0;
    CropBuildResult staleResult;
    const bool isStaleBuilt = bool(
        SendBuild(*feature, [&staleCompleteCount, &staleResult](
                CropBuildResult result) {
                ++staleCompleteCount;
                staleResult = std::move(result);
            }));
    CropEditRequest frozenSelect;frozenSelect.documentId=feature->GetHistory().documentId;
    frozenSelect.requestId=CropHostFeature::CreateRequestId();frozenSelect.expectedRevision=feature->GetHistory().stateRevision;
    frozenSelect.kind=CropEditKind::Select;frozenSelect.nodeId=feature->GetHistory().appliedHead;
    const bool isPublishPreviousRejected=feature->SendRequest(frozenSelect).failureReason==CropFailure::Busy;
    const bool isPublishNextRejected=!CropHostTestAccess::SelectNextNode(*feature);
    frozenSelect.requestId=CropHostFeature::CreateRequestId();frozenSelect.kind=CropEditKind::Append;
    frozenSelect.nodeId=feature->GetHistory().rootNodeId;
    const bool isPublishNodeRejected=feature->SendRequest(frozenSelect).failureReason==CropFailure::Busy;
    bool isConflictReloadComplete = false;
    bool isConflictReloadSucceeded = false;
    const bool isConflictReloadSent = SendReload(
        session,
        isConflictReloadComplete,
        isConflictReloadSucceeded);
    for (int poll = 0;
        isConflictReloadSent
            && !isConflictReloadComplete
            && poll < 500;
        ++poll) {
        // 正常推进统一 Host 帧；仅延迟 Crop 的完成阶段。
        SendTicks(*timerEndpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto reloadSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    tickGate->isPaused = false;
    for (int poll = 0;
        staleCompleteCount == 0
            && poll < 500;
        ++poll) {
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto staleState = feature->GetState();
    const auto currentAfterReject =
        contextProbe->m_data->GetPrimaryImage();
    failureCount += GetCaseResult(
        cropExpected
            && isStaleBuilt
            && isPublishPreviousRejected
            && isPublishNextRejected
            && isPublishNodeRejected
            && isConflictReloadSent
            && isConflictReloadComplete
            && isConflictReloadSucceeded
            && reloadSnapshot
            && reloadSnapshot->binding->revision
                == cropExpected->binding->revision + 1
            && reloadSnapshot->data->self
                != cropExpected->data->self
            && staleCompleteCount == 1
            && !staleResult.isSucceeded
            && staleResult.failureReason
                == CropFailure::VersionMismatch
            && currentAfterReject
            && currentAfterReject->data->self
                == reloadSnapshot->data->self
            && staleState.history.documentId == nextAfterExit.history.documentId
            && staleState.history.appliedHead == nextAfterExit.history.appliedHead
            && staleState.history.operationCount == nextAfterExit.history.operationCount,
        "Reload-first order rejects delayed Crop CAS without partial commit") ? 0 : 1;

    SendTicks(*timerEndpoint, 2);
    const bool isReloadDocumentCreated=reloadSnapshot&&createDocument(reloadSnapshot->data->self,target);
    const bool isRestarted = isReloadDocumentCreated&&CropHostTestAccess::StartWidget(*feature, target);
    const bool isRestartModeSet = CropHostTestAccess::StartWidget(*feature, target, std::nullopt, CropRemovalMode::RemoveInside);
    const bool isRestartBoxSet = CropHostTestAccess::StartWidget(*feature, target, CropShape::Box);
    endpoint->renderer->ResetCamera(imageBounds);
    endpoint->renderWindow->Render();
    const bool isNextWidgetSent = SendCropInput(
        *feature, *endpoint, *timerEndpoint,
        imageBounds);

    auto gapFeature =
        std::make_shared<GapHostFeature>(
            GetGapConfig());
    const bool isGapAttached =
        session.AttachFeature(gapFeature);
    int staleGapCount = 0;
    GapHostResult staleGapResult;
    const bool isStaleGapAccepted =
        (gapFeature->SendRequest(
            { GapHostAction::Start,
                GetGapConfig().defaultStart },
            [&staleGapCount, &staleGapResult](
                GapHostResult result) {
                ++staleGapCount;
                staleGapResult = std::move(result);
            }).status == GapAdmissionStatus::Accepted);
    const auto publishExpected =
        contextProbe->m_data->GetPrimaryImage();
    int publishCompleteCount = 0;
    CropBuildResult publishResult;
    const bool isPublishBuilt = bool(
        SendBuild(*feature, [&publishCompleteCount, &publishResult](
                CropBuildResult result) {
                ++publishCompleteCount;
                publishResult = std::move(result);
            }));
    failureCount += GetCaseResult(
        isGapAttached && isStaleGapAccepted
            && isPublishBuilt,
        "Crop/Gap conflict requests are admitted") ? 0 : 1;
    for (int poll = 0;
        publishCompleteCount == 0 && poll < 500;
        ++poll) {
        endpoint->renderWindow->Render();
        SendTicks(*endpoint, 1);
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto primaryAfterBuild =
        contextProbe->m_data->GetPrimaryImage();
    const auto resultGraph = contextProbe->m_data->GetDataGraph();
    const auto cropOperations = FeatureInternal::GetOperationStates(HostTestSupport::GetAdapter(feature));
    const auto publishedOperation=std::find_if(cropOperations.begin(),cropOperations.end(),[&](const auto& operation) {
        return operation.outputs==std::vector<DataRevisionRef>{publishResult.recipeRevision,publishResult.outputRevision};
    });
    failureCount += GetCaseResult(publishedOperation!=cropOperations.end()
        && publishedOperation->status==HostInternal::FeatureRunStatus::Succeeded&&publishedOperation->inputs.size()==1
        && publishExpected&&publishedOperation->inputs.front().source==publishExpected->data->self,
        "Crop operation preserves materialization inputs and actual published outputs") ? 0 : 1;
    const auto derivedCrop = publishResult.isSucceeded
        ? contextProbe->m_data->GetImageGrid(
            resultGraph, publishResult.outputRevision)
        : VtkImageGridSnapshot{};
    const bool isPrimarySet = SetSelectedData(session, publishResult.outputRevision);
    const auto cropSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    for (int poll = 0;
        (staleGapCount == 0
            || gapFeature->GetState().analysisState
                != GapAnalysisState::Stale
            || GapInternal::GetHostDiagnostics(*gapFeature).isExitPending)
            && poll < 3000;
        ++poll) {
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto staleGapState =
        gapFeature->GetState();
    const auto staleGapDiagnostics = GapInternal::GetHostDiagnostics(*gapFeature);
    const bool hasGapCommittedFirst =
        staleGapResult.status == GapResultStatus::Succeeded
        || staleGapResult.status
            == GapResultStatus::SucceededWithDisplayFailure;
    const bool hasCropCommittedFirst =
        staleGapResult.status == GapResultStatus::SourceChanged;
    const bool hasSerializedGapOutcome =
        (hasGapCommittedFirst
            && staleGapResult.commitId != 0
            && GetDataRevisionRefValid(staleGapResult.resultSet)
            && staleGapState.resultSet == staleGapResult.resultSet)
        || (hasCropCommittedFirst
            && staleGapResult.commitId == 0
            && !GetDataRevisionRefValid(staleGapResult.resultSet)
            && !GetDataRevisionRefValid(staleGapState.resultSet)
            && staleGapState.statistics.objectVoxelCount == 0
            && staleGapState.statistics.voidVoxelCount == 0);
    const bool isStaleGapOverlayRejected =
        !(gapFeature->SendRequest({
            GapHostAction::Overlay }).status == GapAdmissionStatus::Accepted);
    failureCount += GetCaseResult(
        isGapAttached
            && isStaleGapAccepted
            && isPublishBuilt
            && publishExpected
            && primaryAfterBuild
            && primaryAfterBuild->data->self
                == publishExpected->data->self
            && derivedCrop && derivedCrop->validityMask
            && isPrimarySet
            && cropSnapshot
            && cropSnapshot->data->self
                == publishResult.outputRevision
            && cropSnapshot->binding->revision
                == publishExpected->binding->revision + 1
            && staleGapCount == 1
            && staleGapState.analysisState
                == GapAnalysisState::Stale
            && !staleGapState.isViewActive
            && !staleGapDiagnostics.isExitPending
            && hasSerializedGapOutcome
            && GetDataRevisionRefValid(publishResult.recipeRevision)
            && GetDataRevisionRefValid(publishResult.outputRevision)
            && isStaleGapOverlayRejected,
        "Crop build is non-destructive and explicit promotion invalidates stale Gap input") ? 0 : 1;

    const bool isSourceRestored = SetSelectedData(session, publishResult.sourceRevision);
    const auto restoredSourceSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    const bool isCropRepromoted = SetSelectedData(session, publishResult.outputRevision);
    const auto activeCropSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    failureCount += GetCaseResult(
        publishExpected
            && cropSnapshot
            && derivedCrop
            && isSourceRestored
            && restoredSourceSnapshot
            && restoredSourceSnapshot->data == publishExpected->data
            && restoredSourceSnapshot->data->self
                == publishResult.sourceRevision
            && restoredSourceSnapshot->binding->revision
                == cropSnapshot->binding->revision + 1
            && isCropRepromoted
            && activeCropSnapshot
            && activeCropSnapshot->data == derivedCrop->data
            && activeCropSnapshot->data->self
                == publishResult.outputRevision
            && activeCropSnapshot->binding->revision
                == restoredSourceSnapshot->binding->revision + 1,
        "Generic Host selection restores source and chooses result with binding-only CAS") ? 0 : 1;

    for (int poll = 0;
        publishCompleteCount == 0
            && poll < 500;
        ++poll) {
        // Gap 已按新的 primary Binding 关系退休；此后才让主视图消费 Crop
        // 批次并由 Session 投递 Crop 成功 callback。
        SendTicks(*timerEndpoint, 1);
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }

    bool hasCroppedVoxel = false;
    if (activeCropSnapshot && activeCropSnapshot->validityMask) {
        const auto* maskValues = static_cast<const unsigned char*>(
            activeCropSnapshot->validityMask->GetScalarPointer());
        const auto maskCount =
            activeCropSnapshot->validityMask->GetNumberOfPoints();
        for (vtkIdType index = 0;
            maskValues && index < maskCount;
            ++index) {
            if (maskValues[index] == 0) {
                hasCroppedVoxel = true;
                break;
            }
        }
    }
    int postCropGapCompleteCount = 0;
    const bool isPostCropGapAccepted =
        publishCompleteCount == 1
        && publishResult.isSucceeded
        && activeCropSnapshot
        && activeCropSnapshot->validityMask
        && (gapFeature->SendRequest(
            { GapHostAction::Start,
                GetGapConfig().defaultStart },
            [&postCropGapCompleteCount](GapHostResult) {
                ++postCropGapCompleteCount;
            }).status == GapAdmissionStatus::Accepted);
    const auto postCropGapAcceptedState =
        gapFeature->GetState();
    for (int poll = 0;
        isPostCropGapAccepted
            && postCropGapCompleteCount == 0
            && poll < 3000;
        ++poll) {
        SendTicks(*timerEndpoint, 1);
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto postCropGapState =
        gapFeature->GetState();
    const bool isPostCropGapExited =
        (gapFeature->SendRequest({ GapHostAction::Exit }).status == GapAdmissionStatus::Accepted);
    failureCount += GetCaseResult(
        hasCroppedVoxel
            && isPostCropGapAccepted
            && postCropGapAcceptedState.analysisState
                != GapAnalysisState::Idle
            && postCropGapAcceptedState.isViewActive
            && postCropGapCompleteCount == 1
            && postCropGapState.analysisState
                == GapAnalysisState::Succeeded
            && contextProbe->m_data->GetPrimaryImage()->data->self
                == activeCropSnapshot->data->self
            && isPostCropGapExited,
        "Gap runs DefX from the materialized Crop baseline with a validity mask") ? 0 : 1;

    failureCount += GetCaseResult(
        activeCropSnapshot && activeCropSnapshot->validityMask && checkPosePreservesCrop(),
        "Model rotation reuses the materialized Crop validity mask without rebuilding data") ? 0 : 1;

    // 在同一个真实Host会话中串联已物化的非空Crop结果，不能重新从未裁切源启动下游。
#ifdef MVVCVTK_HAS_PART_SEGMENTATION
    {
        PartSegmentationConfig partConfig;
        partConfig.defaultStart.targetViews = target.targetViews;
        partConfig.defaultStart.threshold = 0.5;
        partConfig.defaultStart.minPartVoxels = 1;
        auto parts = std::make_shared<PartSegmentationHostFeature>(partConfig);
        const bool attached = session.AttachFeature(parts);
        PartSegmentationRequest request;
        request.action = PartSegmentationAction::Start;
        request.start = partConfig.defaultStart;
        std::optional<PartSegmentationResult> result;
        int completions = 0;
        const auto admission = parts->SendRequest(request, [&](PartSegmentationResult value) {
            result = std::move(value); ++completions;
        });
        for (int poll = 0; !result && poll < 2000; ++poll) {
            SendHostTick(*endpoint,*timerEndpoint);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto data = result ? contextProbe->m_data->GetData(contextProbe->m_data->GetDataGraph(),result->labelMap) : DataSnapshot{};
        const auto* labels = data ? dynamic_cast<const LabelMap3DPayload*>(data->payload.get()) : nullptr;
        bool agrees = attached && admission.status == PartAdmissionStatus::Accepted && completions == 1
            && result && result->sourceRevision == publishResult.outputRevision && labels
            && activeCropSnapshot && activeCropSnapshot->validityMask;
        if (agrees) {
            const auto* scalar = static_cast<const float*>(activeCropSnapshot->image->GetScalarPointer());
            const auto* mask = static_cast<const unsigned char*>(activeCropSnapshot->validityMask->GetScalarPointer());
            const auto count = static_cast<std::size_t>(activeCropSnapshot->image->GetNumberOfPoints());
            agrees = std::visit([&](const auto& values) {
                if (!values || values->size() != count) return false;
                for (std::size_t i = 0; i < count; ++i) {
                    const bool foreground = mask[i] != 0 && std::isfinite(scalar[i]) && scalar[i] >= 0.5f;
                    if (((*values)[i] != 0) != foreground) return false;
                }
                return true;
            }, labels->GetValues());
            agrees = agrees && contextProbe->m_data->GetPrimaryImage()->data->self == publishResult.outputRevision;
        }
        failureCount += GetCaseResult(agrees,
            "Crop to Part public workflow preserves source revision and excludes every invalid voxel") ? 0 : 1;
        data.reset();
        bool detached=false;
        for(int poll=0;!detached&&poll<2000;++poll){detached=session.DetachFeature(*parts);if(!detached){SendHostTick(*endpoint,*timerEndpoint);std::this_thread::sleep_for(std::chrono::milliseconds(1));}}
        failureCount += GetCaseResult(detached,
            "Crop to Part consumer detaches without altering Crop source") ? 0 : 1;
    }
#endif
#ifdef MVVCVTK_HAS_SURFACE_DETERMINATION
    {
        SurfaceDeterminationConfig surfaceConfig;
        surfaceConfig.defaultStart.targetViews = target.targetViews;
        surfaceConfig.defaultStart.method = SurfaceDeterminationMethod::GlobalAutomatic;
        surfaceConfig.defaultStart.initialIsoValue = 0.5;
        surfaceConfig.defaultStart.materialRange = std::array<double, 2>{0, 1};
        surfaceConfig.defaultStart.purpose = SurfaceTaskPurpose::Preview;
        auto surface = std::make_shared<SurfaceDeterminationHostFeature>(surfaceConfig);
        const bool attached = session.AttachFeature(surface);
        SurfaceDeterminationRequest request;
        request = SurfaceStartRequest{};
        std::get<SurfaceStartRequest>(request).start = surfaceConfig.defaultStart;
        std::optional<SurfaceDeterminationResult> result;
        int completions = 0;
        const auto admission = surface->SendRequest(request, [&](SurfaceDeterminationResult value) {
            result = std::move(value); ++completions;
        });
        for (int poll = 0; !result && poll < 2000; ++poll) {
            SendHostTick(*endpoint,*timerEndpoint);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto snapshot = surface->GetPreviewSnapshot();
        // 中央裁切穿过此 4^3 夹具的每个插值单元；不能把无效支持伪造成表面。
        std::size_t supportedCells = 0;
        if (activeCropSnapshot && activeCropSnapshot->validityMask) {
            auto* mask = activeCropSnapshot->validityMask.GetPointer();
            const auto* extent = mask->GetExtent();
            for (int z = extent[4]; z < extent[5]; ++z)
                for (int y = extent[2]; y < extent[3]; ++y)
                    for (int x = extent[0]; x < extent[1]; ++x) {
                        bool supported = true;
                        for (int dz = 0; dz < 2; ++dz)
                            for (int dy = 0; dy < 2; ++dy)
                                for (int dx = 0; dx < 2; ++dx)
                                    supported = supported && mask->GetScalarComponentAsDouble(
                                        x + dx, y + dy, z + dz, 0) != 0.0;
                        supportedCells += supported ? 1 : 0;
                    }
        }
        const bool matched = attached && admission.status == SurfaceAdmissionStatus::Accepted
            && activeCropSnapshot && activeCropSnapshot->validityMask && supportedCells == 0
            && completions == 1 && result && !snapshot && !surface->GetSurfaceSnapshot()
            && result->status == SurfaceResultStatus::Failed
            && result->failureReason == SurfaceFailureReason::NoSurface
            && result->purpose == SurfaceTaskPurpose::Preview && !result->isPublished
            && !GetDataRevisionRefValid(result->meshRevision)
            && result->sourceRevision == publishResult.outputRevision
            && contextProbe->m_data->GetPrimaryImage()->data->self == publishResult.outputRevision;
        failureCount += GetCaseResult(matched,
            "Crop to Surface preserves the materialized revision and rejects a mask with no supported cells") ? 0 : 1;
        failureCount += GetCaseResult(session.DetachFeature(*surface),
            "Crop to Surface consumer detaches without changing primary data") ? 0 : 1;
    }
#endif

    const auto exportId =
        std::chrono::steady_clock::now()
            .time_since_epoch().count();
    const auto exportDir =
        std::filesystem::temp_directory_path()
        / "MVVCVTK_crop_build"
        / std::to_string(exportId);
    HostDataExportRequest exportRequest;
    exportRequest.outputPath = exportDir.u8string();
    exportRequest.format = HostDataExportFormat::Raw;
    int exportCompleteCount = 0;
    bool isExportSucceeded = false;
    const bool isExportSent = (session.SendRequest(
        std::move(exportRequest),
        [&exportCompleteCount, &isExportSucceeded](HostResult hostResultIsSuccess) { const bool isSuccess = hostResultIsSuccess.isSucceeded;
            ++exportCompleteCount;
            isExportSucceeded = isSuccess;
        }).status == HostAdmissionStatus::Accepted);
    for (int poll = 0;
        isExportSent
            && exportCompleteCount == 0
            && poll < 500;
        ++poll) {
        SendTicks(*timerEndpoint, 1);
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    int exportDimensions[3] = {};
    if (activeCropSnapshot && activeCropSnapshot->image) {
        activeCropSnapshot->image->GetDimensions(
            exportDimensions);
    }
    const auto exportPath =
        exportDir
        / (std::to_string(exportDimensions[0])
            + "x"
            + std::to_string(exportDimensions[1])
            + "x"
            + std::to_string(exportDimensions[2])
            + "_transform.raw");
    const bool hasExportFile =
        std::filesystem::exists(exportPath);
    const std::size_t exportVoxelCount =
        exportDimensions[0] > 0
        && exportDimensions[1] > 0
        && exportDimensions[2] > 0
        ? static_cast<std::size_t>(exportDimensions[0])
            * static_cast<std::size_t>(exportDimensions[1])
            * static_cast<std::size_t>(exportDimensions[2])
        : 0;
    std::vector<float> exportedValues(exportVoxelCount);
    std::ifstream exportFile(exportPath, std::ios::binary);
    exportFile.read(
        reinterpret_cast<char*>(exportedValues.data()),
        static_cast<std::streamsize>(
            exportedValues.size() * sizeof(float)));
    const std::streamsize exportedBytes = exportFile.gcount();
    exportFile.close();
    std::error_code exportSizeError;
    const auto exportedSize = std::filesystem::file_size(
        exportPath, exportSizeError);

    bool hasCroppedRawContent = false;
    if (activeCropSnapshot
        && activeCropSnapshot->image
        && activeCropSnapshot->validityMask
        && !exportSizeError
        && exportedSize
            == exportedValues.size() * sizeof(float)
        && exportedBytes
            == static_cast<std::streamsize>(
                exportedValues.size() * sizeof(float))) {
        int extent[6] = {};
        double scalarRange[2] = {};
        activeCropSnapshot->image->GetExtent(extent);
        activeCropSnapshot->image->GetScalarRange(scalarRange);
        std::size_t invalidIndex = exportVoxelCount;
        std::size_t validIndex = exportVoxelCount;
        float validValue = 0.0f;
        std::size_t linearIndex = 0;
        // 此时 Host model matrix 已恢复原姿态，因此 RAW 网格与
        // crop snapshot 网格一致；另选原值非背景的无效体素，避免假阳性。
        for (int z = extent[4]; z <= extent[5]; ++z) {
            for (int y = extent[2]; y <= extent[3]; ++y) {
                for (int x = extent[0]; x <= extent[1]; ++x) {
                    const double maskValue = activeCropSnapshot
                        ->validityMask->GetScalarComponentAsDouble(
                            x, y, z, 0);
                    const double imageValue = activeCropSnapshot
                        ->image->GetScalarComponentAsDouble(
                            x, y, z, 0);
                    if (invalidIndex == exportVoxelCount
                        && maskValue == 0.0
                        && imageValue != scalarRange[0]) {
                        invalidIndex = linearIndex;
                    }
                    if (validIndex == exportVoxelCount
                        && maskValue != 0.0) {
                        validIndex = linearIndex;
                        validValue = static_cast<float>(imageValue);
                    }
                    ++linearIndex;
                }
            }
        }
        constexpr float tolerance = 1e-5f;
        hasCroppedRawContent =
            invalidIndex < exportedValues.size()
            && validIndex < exportedValues.size()
            && std::abs(
                exportedValues[invalidIndex]
                    - static_cast<float>(scalarRange[0]))
                <= tolerance
            && std::abs(
                exportedValues[validIndex] - validValue)
                <= tolerance
            && linearIndex == exportedValues.size();
    }
    failureCount += GetCaseResult(
        publishCompleteCount == 1
            && publishResult.isSucceeded
            && isExportSent
            && exportCompleteCount == 1
            && isExportSucceeded
            && hasExportFile,
        "Crop BuildResult publishes image before independent Host data export") ? 0 : 1;
    failureCount += GetCaseResult(
        hasCroppedRawContent,
        "Host RAW export materializes the published Crop validity mask") ? 0 : 1;
    std::error_code removeError;
    std::filesystem::remove_all(
        exportDir, removeError);
    const bool isGapDetached = waitFeature([&]{return session.DetachFeature(*gapFeature);});
    const auto fixedRoot=feature->GetHistory().sourceRevision;
    CropEditRequest restorePreview;restorePreview.documentId=feature->GetHistory().documentId;
    restorePreview.requestId=CropHostFeature::CreateRequestId();restorePreview.expectedRevision=feature->GetHistory().stateRevision;
    restorePreview.kind=CropEditKind::Select;restorePreview.nodeId=feature->GetHistory().appliedHead;
    const auto restoredPreview=feature->SendRequest(restorePreview);
    const bool isRootPreviewRestored=restoredPreview&&waitFeature([&]{const auto out=feature->GetOutcome(restorePreview.documentId,restorePreview.requestId);
        return out&&out->status==CropEditStatus::Succeeded;});
    const bool isSecondModeSet = isRootPreviewRestored&&
        CropHostTestAccess::StartWidget(*feature, target, std::nullopt, CropRemovalMode::RemoveInside);
    const bool isSecondBoxSet =
        CropHostTestAccess::StartWidget(*feature, target, CropShape::Box);
    endpoint->renderer->ResetCamera(imageBounds);
    endpoint->renderWindow->Render();
    const bool isSecondWidgetSent =
        SendCropInput(
            *feature,
            *endpoint,
            *timerEndpoint,
            imageBounds);
    const auto secondExpected =
        contextProbe->m_data->GetPrimaryImage();
    int secondCompleteCount = 0;
    CropBuildResult secondResult;
    const bool isSecondBuilt = bool(
        SendBuild(*feature, [&secondCompleteCount, &secondResult](
                CropBuildResult result) {
                ++secondCompleteCount;
                secondResult = std::move(result);
            }));
    for (int poll = 0;
        secondCompleteCount == 0
            && poll < 500;
        ++poll) {
        SendTicks(*timerEndpoint, 1);
        SendHostTick(*endpoint, *timerEndpoint);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto secondSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    bool isFinalReloadComplete = false;
    bool isFinalReloadSucceeded = false;
    const bool isFinalReloadSent = SendReload(
        session,
        isFinalReloadComplete,
        isFinalReloadSucceeded);
    for (int poll = 0;
        isFinalReloadSent
            && !isFinalReloadComplete
            && poll < 500;
        ++poll) {
        SendTicks(*timerEndpoint, 1);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    const auto finalSnapshot =
        contextProbe->m_data->GetPrimaryImage();
    if (secondExpected && secondSnapshot && secondSnapshot->binding->revision != secondExpected->binding->revision)
        std::cerr << "Repeated crop binding diagnostic: before=" << secondExpected->binding->revision
            << " after=" << secondSnapshot->binding->revision << " built=" << isSecondBuilt
            << " completions=" << secondCompleteCount << " succeeded=" << secondResult.isSucceeded
            << " expectedRoot=" << (secondExpected->data->self == fixedRoot)
            << " actualRoot=" << (secondSnapshot->data->self == fixedRoot)
            << " sourceRoot=" << (secondResult.sourceRevision == fixedRoot) << std::endl;
    failureCount += GetCaseResult(
        isRestarted
            && isRestartModeSet
            && isRestartBoxSet
            && isNextWidgetSent
            && isGapAttached
            && isStaleGapAccepted
            && publishExpected
            && isPublishBuilt
            && publishCompleteCount == 1
            && publishResult.isSucceeded
            && activeCropSnapshot
            && activeCropSnapshot->data->self
                == publishResult.outputRevision
            && isSecondModeSet
            && isSecondBoxSet
            && isSecondWidgetSent
            && secondExpected
            && secondExpected->data->self == fixedRoot
            && isSecondBuilt
            && secondCompleteCount == 1
            && secondResult.isSucceeded
            && secondResult.sourceRevision == fixedRoot
            && secondResult.sourceRevision == publishResult.sourceRevision
            && secondResult.nodeCount >= 1
            && GetDataRevisionRefValid(secondResult.recipeRevision)
            && GetDataRevisionRefValid(secondResult.outputRevision)
            && secondSnapshot
            && secondSnapshot->data->self == fixedRoot
            // 已在固定 Root 上发布历史结果，不应无故改版主输入绑定。
            && secondSnapshot->binding->revision == secondExpected->binding->revision
            && isFinalReloadSent
            && isFinalReloadComplete
            && isFinalReloadSucceeded
            && finalSnapshot
            && finalSnapshot->binding->revision
                == secondSnapshot->binding->revision + 1
            && finalSnapshot->data->self
                != secondSnapshot->data->self
            && isGapDetached
            && staleGapCount == 1
            && hasSerializedGapOutcome,
        "Repeated Crop builds retain the fixed Root while a later Reload remains independent") ? 0 : 1;
#endif

    const auto currentPrimary=contextProbe->m_data->GetPrimaryImage();
    const bool isFinalDocumentCreated=currentPrimary&&createDocument(currentPrimary->data->self,target);
    const bool isBox = isFinalDocumentCreated&&CropHostTestAccess::StartWidget(*feature, target, CropShape::Box);
    const bool isPlaneRestored = CropHostTestAccess::StartWidget(*feature, target, CropShape::Plane);
    failureCount += GetCaseResult(
        isBox && isPlaneRestored,
        "Box and Plane remain available after version conflict coverage") ? 0 : 1;

    const bool isExited = CropHostTestAccess::ExitWidget(*feature);
    const auto exitedState = feature->GetState();
    auto cube = vtkSmartPointer<vtkCubeSource>::New();
    cube->Update();
    auto firstPolyData = vtkSmartPointer<vtkPolyData>::New();
    firstPolyData->DeepCopy(cube->GetOutput());
    auto nextPolyData = vtkSmartPointer<vtkPolyData>::New();
    nextPolyData->DeepCopy(cube->GetOutput());
    const auto beforeMesh = session.GetImageDescriptor();
    const bool isMeshRegistered = CropHostTestAccess::SetMeshInput(*feature, firstPolyData);
    const auto afterMeshRegistration=session.GetImageDescriptor();
    auto meshTarget = target;meshTarget.inputBinding = std::string(cropInputBinding);
    const auto meshBinding=contextProbe->m_data->GetDataBinding(contextProbe->m_data->GetDataGraph(),cropInputBinding);
    const bool isMeshStarted=meshBinding&&meshBinding->target&&createDocument(*meshBinding->target,meshTarget);
    const auto meshRoot=feature->GetHistory().sourceRevision;
    const bool hasPolyDataContract = isMeshRegistered && isMeshStarted
        && beforeMesh && afterMeshRegistration && beforeMesh->dataRevision==afterMeshRegistration->dataRevision
        && beforeMesh->bindingRevision==afterMeshRegistration->bindingRevision
        && CropHostTestAccess::SetMeshInput(*feature, nextPolyData)
        && CropHostTestAccess::ClearMeshInput(*feature)
        && feature->GetHistory().sourceRevision==meshRoot
        && !contextProbe->m_data->GetDataBinding(contextProbe->m_data->GetDataGraph(),cropInputBinding)->target;
    failureCount += GetCaseResult(
        isExited
            && !exitedState.isActive
            && !exitedState.isPublishing
            && hasPolyDataContract,
        "Mesh input publishes isolated revisions and Clear removes only its Binding") ? 0 : 1;

    }
    // DetachHost -> AttachHost 重新挂载：轻量验证停机会话标记随挂载清零、可重复挂载。
    // 使用独立探针上下文，避免受本用例前面已打开的 mesh 文档关闭转场影响。
    {
        auto remountControl = std::make_shared<HostControlProbe>();
        remountControl->attachmentId = 91;
        HostFeatureContext remountContext;
        remountContext.views = std::make_shared<ViewPortProbe>();
        remountContext.data = std::make_shared<DataPortProbe>();
        remountContext.host = remountControl;
        auto remountFeature = std::make_shared<CropHostFeature>();
        const bool remountFirstAttach =
            HostTestSupport::Attach(remountFeature, remountContext);
        const bool remountFirstDetach =
            HostTestSupport::Detach(remountFeature);
        const bool remountSecondAttach =
            HostTestSupport::Attach(remountFeature, remountContext);
        const bool remountSecondDetach =
            HostTestSupport::Detach(remountFeature);
        failureCount += GetCaseResult(
            remountFirstAttach && remountFirstDetach
                && remountSecondAttach && remountSecondDetach
                && !remountFeature->GetState().isActive
                && !remountFeature->GetState().isPublishing,
            "Crop detach then attach clears the stopping state and stays attachable") ? 0 : 1;
    }
    bool hasDetachedCallback = false;
    const bool isPendingAccepted = bool(SendBuild(*feature, [&hasDetachedCallback](CropBuildResult) {
            hasDetachedCallback = true;
        }));
    const auto useCount = feature.use_count();
    const bool isDetached = waitFeature([&]{return session.DetachFeature(*tickGate);});
    tickGate.reset();
    const auto detachedState = feature->GetState();
    const bool isProbeDetached =
        session.DetachFeature(*contextProbe);
    SendHostTick(*endpoint, *timerEndpoint);
    int detachedSendCount = 0;
    const bool isDetachedRequestRejected =
        !SendBuild(*feature, [&detachedSendCount](CropBuildResult) {
                ++detachedSendCount;
            });
    failureCount += GetCaseResult(
        !isPendingAccepted
            && isDetached
            && isProbeDetached
            && isDetachedRequestRejected
            && detachedSendCount == 0
            && feature.use_count() + 1 == useCount
            && !detachedState.isActive
            && !detachedState.isPublishing
            && detachedState.history.operationCount == 0
            && !hasDetachedCallback && session.Stop(),
        "Crop detach releases all documents after readers leave scope and suppresses rejected callbacks") ? 0 : 1;
    return failureCount;
}
