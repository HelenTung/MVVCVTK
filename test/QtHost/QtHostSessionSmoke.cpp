// 测试用途：验证完整 Qt 宿主会话的数据、交互、渲染和停止基础流程。
#include "Host/VtkAppHostSession.h"
#include "Host/HostCoreServices.h"
#include "Host/HostCommandRouter.h"
#include "Host/HostFeature.h"
#include "Host/HostViewRuntimeRegistry.h"
#include "Host/Types/HostRequestTypes.h"
#include "Render/Contracts/SharedUploadContext.h"
#include "App/AppState.h"
#include "App/AppStateEvents.h"
#include "App/AppTypes.h"
#include "App/Services/AppPorts.h"
#include "App/Services/FeatureViewService.h"
#include "Data/DataManager.h"
#include "Interaction/AbstractViewContext.h"
#include "Interaction/TimeUpdateHandler.h"
#include "VolumeStrategy.h"

#include <QApplication>
#include <QCoreApplication>
#include <QOpenGLWidget>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QStringList>
#include <QSurfaceFormat>
#include <QTimer>
#include <QVTKOpenGLNativeWidget.h>

#include <vtkCallbackCommand.h>
#include <vtkAutoInit.h>
#include <vtkAlgorithm.h>
#include <vtkAlgorithmOutput.h>
#include <vtkCamera.h>
#include <vtkColorTransferFunction.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkGPUVolumeRayCastMapper.h>
#include <vtkImageData.h>
#include <vtkImageAnisotropicDiffusion3D.h>
#include <vtkImageSlice.h>
#include <vtkNew.h>
#include <vtkObjectFactory.h>
#include <vtkPiecewiseFunction.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkInteractorStyle.h>
#include <vtkInteractorStyleUser.h>
#include <vtkRendererCollection.h>
#include <vtkSmartPointer.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>
#include <vtkWindowToImageFilter.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <atomic>
#include <thread>
#include <utility>
#include <vector>

VTK_MODULE_INIT(vtkRenderingOpenGL2);
VTK_MODULE_INIT(vtkRenderingVolumeOpenGL2);

namespace {

ImageMetadata GetSessionSmokeMetadata()
{
    ImageMetadata metadata;
    metadata.identity.datasetId = "qt-session-smoke-dataset";
    metadata.source.kind = ImageSourceKind::Memory;
    metadata.source.uri = "memory://qt-session-smoke-dataset";
    return metadata;
}

double GetRenderRate(const bool isInteracting) noexcept
{
    return isInteracting ? 15.0 : 0.001;
}

// 默认 true 路径只验证 Host 是否调用 Render；probe 隔离真实 OpenGL context 和平台 Timer。
class RenderProbeWindow final : public vtkGenericOpenGLRenderWindow {
public:
    static RenderProbeWindow* New();
    vtkTypeMacro(RenderProbeWindow, vtkGenericOpenGLRenderWindow);

    void Render() override
    {
        ++m_renderCount;
        if (m_isRenderRejected) throw std::runtime_error("Injected render failure");
        this->InvokeEvent(vtkCommand::StartEvent);
        this->InvokeEvent(vtkCommand::EndEvent);
    }

    void SetRenderRejected(bool isRejected) { m_isRenderRejected = isRejected; }

    std::size_t GetRenderCount() const
    {
        return m_renderCount;
    }

    void* GetGenericWindowId() override
    {
        return this;
    }

protected:
    RenderProbeWindow()
    {
        this->Mapped = 1;
        this->SetReadyForRendering(true);
    }
    ~RenderProbeWindow() override = default;

private:
    std::size_t m_renderCount{0};
    bool m_isRenderRejected = false;
};

vtkStandardNewMacro(RenderProbeWindow);

class RenderProbeInteractor final : public vtkRenderWindowInteractor {
public:
    static RenderProbeInteractor* New();
    vtkTypeMacro(RenderProbeInteractor, vtkRenderWindowInteractor);

    void Initialize() override
    {
        this->Initialized = 1;
        this->Enabled = 1;
    }

    void Start() override
    {
        ++m_startCount;
    }

    std::size_t GetStartCount() const
    {
        return m_startCount;
    }

    int GetCreatedTimerId() const
    {
        return m_createdTimerId;
    }

protected:
    RenderProbeInteractor() = default;
    ~RenderProbeInteractor() override = default;

    int InternalCreateTimer(
        int timerId, int, unsigned long) override
    {
        m_createdTimerId = timerId;
        return timerId;
    }

    int InternalDestroyTimer(int) override
    {
        return 1;
    }

private:
    std::size_t m_startCount{0};
    int m_createdTimerId{0};
};

vtkStandardNewMacro(RenderProbeInteractor);

class InputCaptureProbe final : public IInteractionCapture {
public:
    using Callback =
        std::function<InteractionResult(const InteractionEvent&)>;

    InputCaptureProbe(
        InteractionCaptureKey key,
        InteractionEventKind releaseKind,
        Callback callback)
        : m_key(key)
        , m_releaseKind(releaseKind)
        , m_callback(std::move(callback))
    {
    }

    InteractionCaptureKey GetKey() const noexcept override
    {
        return m_key;
    }

    InteractionEventKind GetReleaseKind() const noexcept override
    {
        return m_releaseKind;
    }

    InteractionResult Send(const InteractionEvent& event) override
    {
        return m_callback ? m_callback(event) : InteractionResult{};
    }

private:
    InteractionCaptureKey m_key;
    InteractionEventKind m_releaseKind;
    Callback m_callback;
};

class SessionInputFeatureProbe final : public HostFeature {
public:
    explicit SessionInputFeatureProbe(
        const bool detachInputInFeature = true) noexcept
        : m_detachInputInFeature(detachInputInFeature)
    {
    }

    std::string_view GetFeatureId() const noexcept override
    {
        return "session.input.probe";
    }

    bool AttachHost(const HostFeatureContext& context) override
    {
        if (!context.host || m_host) return false;
        HostInputBinding binding;
        binding.featureId = std::string(GetFeatureId());
        binding.targetViews.viewIds = { "session-injected" };
        binding.onInput = [this](const InteractionEvent& event) {
            m_events.push_back(event);
            if (event.eventKind == InteractionEventKind::PrimaryPress) {
                return InteractionResult{ true, true };
            }
            if (event.eventKind == InteractionEventKind::PrimaryRelease) {
                return InteractionResult{ true, true };
            }
            if (event.eventKind == InteractionEventKind::Cancel) {
                ++m_cancelCount;
                return InteractionResult{
                    true,
                    true,
                    !m_isCancelFailing,
                    m_isCancelFailing
                        ? InteractionFailureReason::CleanupRejected
                        : InteractionFailureReason::None };
            }
            return InteractionResult{};
        };
        if (!context.host->AttachInput(std::move(binding))
            || !context.host->SetActiveViews({ "session-injected" })) {
            (void)context.host->DetachInput(GetFeatureId());
            return false;
        }
        m_host = context.host;
        return true;
    }

    bool DetachHost() override
    {
        ++m_detachCount;
        if (!m_host) return true;
        if (!m_detachInputInFeature) {
            m_host.reset();
            return true;
        }
        if (!m_host->DetachInput(GetFeatureId())
            || !m_host->SetActiveViews({})) {
            return false;
        }
        m_host.reset();
        return true;
    }

    bool OnHostTick() override
    {
        ++m_tickCount;
        return true;
    }

    void SetCancelFailing(const bool isFailing) noexcept
    {
        m_isCancelFailing = isFailing;
    }

    const std::vector<InteractionEvent>& GetEvents() const noexcept
    {
        return m_events;
    }

    std::shared_ptr<FeatureHostControl> GetHostControl() const { return m_host; }
    int GetCancelCount() const noexcept { return m_cancelCount; }
    int GetDetachCount() const noexcept { return m_detachCount; }
    int GetTickCount() const noexcept { return m_tickCount; }

private:
    std::shared_ptr<FeatureHostControl> m_host;
    std::vector<InteractionEvent> m_events;
    int m_cancelCount = 0;
    int m_detachCount = 0;
    int m_tickCount = 0;
    bool m_isCancelFailing = false;
    bool m_detachInputInFeature = true;
};

void CountInputEvent(
    vtkObject*, unsigned long, void* clientData, void*)
{
    auto* count = static_cast<int*>(clientData);
    if (count) ++*count;
}

bool SendTimer(
    vtkRenderWindowInteractor* interactor,
    const int idOffset = 0)
{
    if (!interactor) return false;
    int timerId = interactor->GetTimerEventId();
    if (auto* probe = RenderProbeInteractor::SafeDownCast(interactor)) {
        timerId = probe->GetCreatedTimerId();
    }
    if (timerId == 0) {
        for (int candidate = 1; candidate <= 64; ++candidate) {
            if (interactor->GetTimerDuration(candidate) != 0) {
                timerId = candidate;
                break;
            }
        }
    }
    if (timerId == 0) return false;
    timerId += idOffset;
    interactor->InvokeEvent(vtkCommand::TimerEvent, &timerId);
    return true;
}

bool SendFrame(
    HostViewRuntimeRegistry& views,
    std::uint64_t& committedEpoch)
{
    if (views.GetFrameRenderPending()) {
        if (!views.SendFrameRender(committedEpoch)) return false;
        views.SendFrameCompletions();
        return true;
    }
    if (!views.CollectFrameUpdates()) return false;
    const auto status = views.BuildFrameStage(committedEpoch + 1);
    if (status == HostFrameStageStatus::Failed) return false;
    if (status == HostFrameStageStatus::Deferred) {
        views.ClearFrameStage();
        return true;
    }
    if (status == HostFrameStageStatus::Unchanged) {
        views.SendFrameCompletions();
        return true;
    }
    ++committedEpoch;
    views.SetFrameCommit(committedEpoch);
    if (!views.SendFrameRender(committedEpoch)) return false;
    views.SendFrameCompletions();
    return true;
}

class FrameProtocolFeature final : public HostFeature {
public:
    FrameProtocolFeature(
        std::string id,
        std::string targetViewId,
        std::vector<std::string>& tickOrder,
        const bool handlesInput)
        : m_id(std::move(id))
        , m_targetViewId(std::move(targetViewId))
        , m_tickOrder(tickOrder)
        , m_handlesInput(handlesInput)
    {
    }

    std::string_view GetFeatureId() const noexcept override
    {
        return m_id;
    }

    bool AttachHost(const HostFeatureContext& context) override
    {
        if (m_host || !context.host || !context.views) return false;
        m_host = context.host;
        m_views = context.views;
        HostInputBinding binding;
        binding.featureId = m_id;
        binding.targetViews.viewIds = { m_targetViewId };
        binding.onInput = [this](const InteractionEvent& event) {
            if (!m_handlesInput
                || event.eventKind != InteractionEventKind::KeyPress) {
                return InteractionResult{};
            }
            ++m_inputCount;
            return InteractionResult{ true, true };
        };
        if (!m_host->AttachInput(std::move(binding))) {
            m_views.reset();
            m_host.reset();
            return false;
        }
        return true;
    }

    bool DetachHost() override
    {
        if (!m_host) return true;
        const bool isViewsCleared = m_host->SetActiveViews({});
        const bool isInputDetached = m_host->DetachInput(m_id);
        if (!isViewsCleared || !isInputDetached) return false;
        m_views.reset();
        m_host.reset();
        return true;
    }

    bool OnHostTick() override
    {
        m_tickOrder.push_back(m_id);
        if (m_isActivated) return true;
        const auto port = m_views
            ? m_views->GetFeaturePort(m_targetViewId) : nullptr;
        if (!port || !m_host
            || !m_host->SetActiveViews({ m_targetViewId })
            || !port->SetRenderNeeded()) {
            return false;
        }
        FeatureSceneDelta delta;
        delta.viewIds = { m_targetViewId };
        delta.requestId = 1;
        delta.priority = FeatureScenePriority::Scene;
        delta.scope = FeatureSceneScope::RequiredAllViews;
        const auto stamp = port->GetRenderInputStamp();
        if (stamp) delta.inputStamp = *stamp;
        m_isActivated = m_host->SendSceneDelta(std::move(delta));
        return m_isActivated;
    }

    bool QueueComplete(std::function<void()> complete)
    {
        return m_host
            && m_host->SendOwnerComplete(std::move(complete));
    }

    int GetInputCount() const noexcept { return m_inputCount; }

private:
    std::string m_id;
    std::string m_targetViewId;
    std::vector<std::string>& m_tickOrder;
    std::shared_ptr<FeatureHostControl> m_host;
    std::shared_ptr<FeatureViewDirectory> m_views;
    int m_inputCount = 0;
    bool m_handlesInput = false;
    bool m_isActivated = false;
};
bool BuildInjectedInputContextTest()
{
    HostCoreServices core;
    core.sharedDataMgr = std::make_shared<RawVolumeDataManager>();
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState = std::make_shared<SharedInteractionState>(
        core.sharedStateBroadcaster);

    auto nativeWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto nativeInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    nativeWindow->SetInteractor(nativeInteractor);
    nativeInteractor->SetRenderWindow(nativeWindow);
    HostRenderViewConfig nativeView;
    nativeView.id = "native-input";
    nativeView.role = HostRenderViewRole::Primary3D;
    nativeView.renderWindow = nativeWindow;

    auto injectedWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto injectedInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    injectedWindow->SetInteractor(injectedInteractor);
    injectedInteractor->SetRenderWindow(injectedWindow);
    HostRenderViewConfig injectedView;
    injectedView.id = "injected-input";
    injectedView.role = HostRenderViewRole::Composite3D;
    injectedView.renderWindow = injectedWindow;
    injectedView.inputMode = HostInputMode::HostInjected;

    HostViewRuntimeRegistry views;
    if (!views.Build(core, { nativeView, injectedView })
        || !views.SetInteractorsReady()) {
        return false;
    }
    const auto directory = views.GetViewDirectory().lock();
    if (!directory) return false;
    HostViewTargets nativeTarget;
    nativeTarget.viewIds = { "native-input" };
    HostViewTargets injectedTarget;
    injectedTarget.viewIds = { "injected-input" };
    const auto nativeRoutes = directory->GetInputRoutes(nativeTarget);
    const auto injectedRoutes = directory->GetInputRoutes(injectedTarget);
    if (nativeRoutes.size() != 1 || injectedRoutes.size() != 1) {
        return false;
    }
    const auto nativeContext = nativeRoutes.front().context.lock();
    const auto injectedContext = injectedRoutes.front().context.lock();
    if (!nativeContext || !injectedContext
        || nativeRoutes.front().inputMode != HostInputMode::NativeInteractor
        || injectedRoutes.front().inputMode != HostInputMode::HostInjected) {
        return false;
    }

    int nativeCallbackCount = 0;
    int injectedCallbackCount = 0;
    InteractionEvent observed;
    bool isInjectedSuppressed = false;
    const std::vector<InteractionEventKind> keyKinds{
        InteractionEventKind::KeyPress,
        InteractionEventKind::KeyRelease,
        InteractionEventKind::TextInput,
        InteractionEventKind::PrimaryPress,
        InteractionEventKind::PrimaryRelease
    };
    if (!nativeContext->SetInputHandler(
            [&](const InteractionEvent&) {
                ++nativeCallbackCount;
                return InteractionDispatch{
                    InteractionResult{ true, false }, nullptr };
            },
            keyKinds)
        || !injectedContext->SetInputHandler(
            [&](const InteractionEvent& event) {
                ++injectedCallbackCount;
                observed = event;
                return InteractionDispatch{
                    InteractionResult{ true, isInjectedSuppressed },
                    nullptr };
            },
            keyKinds)) {
        return false;
    }

    int nativeLowPriorityCount = 0;
    int injectedLowPriorityCount = 0;
    auto nativeObserver = vtkSmartPointer<vtkCallbackCommand>::New();
    nativeObserver->SetClientData(&nativeLowPriorityCount);
    nativeObserver->SetCallback(CountInputEvent);
    auto injectedObserver = vtkSmartPointer<vtkCallbackCommand>::New();
    injectedObserver->SetClientData(&injectedLowPriorityCount);
    injectedObserver->SetCallback(CountInputEvent);
    const auto nativeTag = nativeInteractor->AddObserver(
        vtkCommand::KeyPressEvent, nativeObserver, 0.0);
    const auto injectedTag = injectedInteractor->AddObserver(
        vtkCommand::KeyPressEvent, injectedObserver, 0.0);
    if (nativeTag == 0 || injectedTag == 0) return false;

    InteractionEvent event;
    event.eventKind = InteractionEventKind::KeyPress;
    event.x = 17;
    event.y = 29;
    event.isCtrlDown = true;
    event.isShiftDown = true;
    event.isAltDown = true;
    event.keyCode = 'K';
    event.keySym = "K";
    const auto closedInjection = injectedContext->SendInput(event);
    injectedInteractor->SetEventInformation(3, 4, 0, 0, 'R', 0, "R");
    injectedInteractor->KeyPressEvent();
    const bool isClosedInputIsolated = !closedInjection.isSucceeded
        && injectedCallbackCount == 0 && injectedLowPriorityCount == 0;
    if (!views.SetInputsEnabled(true)) return false;
    const auto injected = injectedContext->SendInput(event);
    const bool isSynchronous = injected.isSucceeded
        && injected.isHandled && !injected.isPropagationStopped
        && injectedCallbackCount == 1
        && injectedLowPriorityCount == 1
        && observed.x == event.x && observed.y == event.y
        && observed.isCtrlDown && observed.isShiftDown
        && observed.isAltDown && observed.keyCode == event.keyCode
        && observed.keySym == event.keySym;

    injectedInteractor->SetEventInformation(3, 4, 0, 0, 'R', 0, "R");
    injectedInteractor->KeyPressEvent();
    const bool isNativeDuplicateBlocked = injectedCallbackCount == 1
        && injectedLowPriorityCount == 1;

    isInjectedSuppressed = true;
    const auto suppressed = injectedContext->SendInput(event);
    const bool isSuppressionPropagated = suppressed.isSucceeded
        && suppressed.isPropagationStopped
        && injectedCallbackCount == 2
        && injectedLowPriorityCount == 1;

    const auto rejectedNativeInjection = nativeContext->SendInput(event);
    nativeInteractor->SetEventInformation(5, 6, 0, 0, 'N', 0, "N");
    nativeInteractor->KeyPressEvent();
    const bool isNativeModePreserved = !rejectedNativeInjection.isSucceeded
        && nativeCallbackCount == 1 && nativeLowPriorityCount == 1;

    InteractionResult wrongThread;
    std::thread worker([&]() {
        wrongThread = injectedContext->SendInput(event);
    });
    worker.join();
    const bool isOwnerGatePreserved = !wrongThread.isSucceeded
        && injectedCallbackCount == 2;

    bool isCancelFailing = true;
    int cancelCount = 0;
    const InteractionCaptureKey captureKey{ 71, 91 };
    if (!injectedContext->SetInputHandler(
            [&](const InteractionEvent& current) {
                InteractionDispatch routed;
                if (current.eventKind
                    != InteractionEventKind::PrimaryPress) {
                    return routed;
                }
                routed.result = { true, true };
                routed.capture = std::make_unique<InputCaptureProbe>(
                    captureKey,
                    InteractionEventKind::PrimaryRelease,
                    [&](const InteractionEvent& captured) {
                        if (captured.eventKind == InteractionEventKind::Cancel) {
                            ++cancelCount;
                        }
                        return InteractionResult{
                            true,
                            true,
                            !isCancelFailing,
                            isCancelFailing
                                ? InteractionFailureReason::CleanupRejected
                                : InteractionFailureReason::None };
                    });
                return routed;
            },
            { InteractionEventKind::PrimaryPress,
              InteractionEventKind::PrimaryRelease,
              InteractionEventKind::Cancel })) {
        return false;
    }
    InteractionEvent press;
    press.eventKind = InteractionEventKind::PrimaryPress;
    const auto capturedPress = injectedContext->SendInput(press);
    const auto oldTool = injectedContext->GetToolMode();
    const bool firstToolChange =
        injectedContext->SetToolMode(ToolMode::ModelTransform);
    const auto toolAfterFirstChange = injectedContext->GetToolMode();
    isCancelFailing = false;
    const bool retryToolChange =
        injectedContext->SetToolMode(ToolMode::ModelTransform);
    const bool isLifecycleRetryable = capturedPress.isSucceeded
        && capturedPress.isHandled && !firstToolChange
        && toolAfterFirstChange == ToolMode::Navigation
        && injectedContext->GetToolMode() == ToolMode::ModelTransform
        && oldTool == ToolMode::Navigation
        && retryToolChange && cancelCount == 2;

    nativeInteractor->RemoveObserver(nativeTag);
    injectedInteractor->RemoveObserver(injectedTag);
    const bool isStopped = views.StopLease();
    return isClosedInputIsolated && isSynchronous && isNativeDuplicateBlocked
        && isSuppressionPropagated && isNativeModePreserved
        && isOwnerGatePreserved && isLifecycleRetryable && isStopped;
}

class TickStopFeature final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override { return "tick.stop"; }
    bool AttachHost(const HostFeatureContext&) override { return true; }
    bool DetachHost() override { ++detachCount; return true; }
    bool OnHostTick() override { return onTick ? onTick() : true; }
    std::function<bool()> onTick;
    int detachCount = 0;
};

bool BuildTickStopTest()
{
    auto window = vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
    window->SetInteractor(interactor);
    interactor->SetRenderWindow(window);
    HostRenderViewConfig view;
    view.id = "tick-stop";
    view.role = HostRenderViewRole::Primary3D;
    view.renderWindow = window;
    HostSessionConfig config;
    config.renderViews = {view};
    VtkAppHostSession session(std::move(config));
    auto feature = std::make_shared<TickStopFeature>();
    bool wasStopped = false;
    feature->onTick = [&]() { wasStopped = session.Stop(); return wasStopped; };
    if (!session.BuildSession() || !session.AttachFeature(feature)) return false;
    // Start 中的第一个 tick 停止会话，不能继续启用输入或访问已释放的帧协调器。
    return !session.Start() && wasStopped && session.GetIsStopped()
        && feature->detachCount == 1 && session.Stop();
}

class SharedUploadStopProbe final : public SharedUploadContext {
public:
    bool IsAvailable() const override { return !stopped; }
    bool Start() override { return !stopped; }
    std::shared_ptr<Fence> Submit(std::vector<BufferUpload>) override
    {
        return nullptr;
    }
    void Stop() override
    {
        ++stops;
        stopped = true;
    }

    bool stopped = false;
    int stops = 0;
};

bool BuildSharedUploadProviderLifecycleTest()
{
    const char* viewId = "shared-upload-provider";
    const auto makeWindow = []() {
        auto window = vtkSmartPointer<RenderProbeWindow>::New();
        auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
        window->SetInteractor(interactor);
        interactor->SetRenderWindow(window);
        return window;
    };

    HostRenderViewConfig view;
    view.id = viewId;
    view.role = HostRenderViewRole::Primary3D;
    view.renderWindow = makeWindow();
    HostSessionConfig config;
    config.renderViews = { view };
    VtkAppHostSession session(std::move(config));

    auto first = std::make_shared<SharedUploadStopProbe>();
    const bool isFirstAttached =
        AttachSharedUploadContext(session, viewId, first);
    const bool isBuilt = isFirstAttached && session.BuildSession();
    const bool isStopped = isBuilt && session.Stop();
    const bool isProviderStopped = first->stops == 1 && !first->IsAvailable();
    // Stop 成功后策略、视图注册表与会话都不能再持有 provider 引用。
    const bool isProviderReleased = first.use_count() == 1;

    // 契约：Stop 可重复；重复 Stop 不得再次触达 provider。
    const bool isRepeatedStop =
        isStopped && session.Stop() && first->stops == 1;

    // 成功 Stop 后同一 viewId 可重新注入；新的 provider 必须参与下一轮 Stop，
    // 证明旧的 stopped 标记已清除。
    auto second = std::make_shared<SharedUploadStopProbe>();
    const bool isSecondAttached = isRepeatedStop
        && AttachSharedUploadContext(session, viewId, second);
    const bool isRebuilt = isSecondAttached && session.BuildSession();
    const bool isSecondStopped = isRebuilt && session.Stop()
        && second->stops == 1 && first->stops == 1
        && second.use_count() == 1;

    // 失败重建回滚也必须清空 provider 与停止标记：同一 viewId 允许重新注入
    // 并重试；重试失败同样只停止新 provider，会话仍可干净停止。
    HostRenderViewConfig duplicateA;
    duplicateA.id = "shared-upload-duplicate";
    duplicateA.role = HostRenderViewRole::Primary3D;
    duplicateA.renderWindow = makeWindow();
    HostRenderViewConfig duplicateB = duplicateA;
    duplicateB.renderWindow = makeWindow();
    HostSessionConfig failingConfig;
    failingConfig.renderViews = { duplicateA, duplicateB };
    VtkAppHostSession failing(std::move(failingConfig));

    auto third = std::make_shared<SharedUploadStopProbe>();
    const bool isThirdAttached =
        AttachSharedUploadContext(failing, duplicateA.id, third);
    const bool isBadBuildRejected = !failing.BuildSession();
    const bool isRollbackStopped = third->stops == 1 && third.use_count() == 1;
    auto fourth = std::make_shared<SharedUploadStopProbe>();
    const bool isRetryAttachAccepted =
        AttachSharedUploadContext(failing, duplicateA.id, fourth);
    const bool isRetryRejectedAgain = !failing.BuildSession();
    const bool isRetryStoppedOnce = fourth->stops == 1 && third->stops == 1
        && fourth.use_count() == 1;
    const bool isFailingSessionStopped =
        failing.GetIsStopped() && failing.Stop();

    return isFirstAttached && isBuilt && isStopped && isProviderStopped
        && isProviderReleased
        && isRepeatedStop && isSecondAttached && isRebuilt && isSecondStopped
        && isThirdAttached && isBadBuildRejected && isRollbackStopped
        && isRetryAttachAccepted && isRetryRejectedAgain && isRetryStoppedOnce
        && isFailingSessionStopped;
}

bool BuildSessionInputEndpointTest()
{
    auto nativeWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto nativeInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    nativeWindow->SetInteractor(nativeInteractor);
    nativeInteractor->SetRenderWindow(nativeWindow);
    HostRenderViewConfig nativeView;
    nativeView.id = "session-native";
    nativeView.role = HostRenderViewRole::Primary3D;
    nativeView.renderWindow = nativeWindow;

    auto injectedWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto injectedInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    injectedWindow->SetInteractor(injectedInteractor);
    injectedInteractor->SetRenderWindow(injectedWindow);
    HostRenderViewConfig injectedView;
    injectedView.id = "session-injected";
    injectedView.role = HostRenderViewRole::Composite3D;
    injectedView.renderWindow = injectedWindow;
    injectedView.inputMode = HostInputMode::HostInjected;

    HostSessionConfig config;
    config.renderViews = { nativeView, injectedView };
    VtkAppHostSession coldSession(config);
    auto* coldEndpoint = coldSession.GetInputEndpoint();
    HostInputEvent coldEvent;
    coldEvent.viewId = "session-injected";
    coldEvent.kind = HostInputKind::KeyPress;
    HostInputResult coldResult;
    std::thread coldCaller([&]() {
        if (coldEndpoint) coldResult = coldEndpoint->SendInput(coldEvent);
    });
    coldCaller.join();
    const bool isColdEndpointPassive = coldEndpoint
        && !coldResult.isSucceeded
        && coldResult.errorCode == HostErrorCode::SessionNotReady
        && coldSession.GetIsStopped() && coldSession.Stop();

    VtkAppHostSession session(std::move(config));
    auto* endpoint = session.GetInputEndpoint();
    auto feature = std::make_shared<SessionInputFeatureProbe>();
    if (!endpoint || !session.BuildSession()
        || !session.AttachFeature(feature)) {
        return false;
    }

    const auto retiredHostControl = feature->GetHostControl();
    HostInputEvent invalid;
    const auto invalidResult = endpoint->SendInput(invalid);
    invalid.viewId = "missing";
    invalid.kind = HostInputKind::KeyPress;
    const auto missingResult = endpoint->SendInput(invalid);
    invalid.viewId = "session-native";
    const auto nativeResult = endpoint->SendInput(invalid);
    const bool areInvalidInputsRejected =
        !invalidResult.isSucceeded
        && invalidResult.errorCode == HostErrorCode::RequestRejected
        && !missingResult.isSucceeded
        && missingResult.errorCode == HostErrorCode::RequestRejected
        && !nativeResult.isSucceeded
        && nativeResult.errorCode == HostErrorCode::RequestRejected;

    HostInputEvent key;
    key.viewId = "session-injected";
    key.kind = HostInputKind::KeyPress;
    key.x = 23;
    key.y = 37;
    key.isShiftDown = true;
    key.isCtrlDown = true;
    key.isAltDown = true;
    key.keyCode = 'I';
    key.keySym = "I";
    const auto beforeStart = endpoint->SendInput(key);
    const bool isStartGateClosed = !beforeStart.isSucceeded
        && feature->GetEvents().empty();
    if (!session.Start()) return false;
    const auto keyResult = endpoint->SendInput(key);
    const auto keyEventCount = feature->GetEvents().size();
    injectedInteractor->SetEventInformation(1, 2, 0, 0, 'R', 0, "R");
    injectedInteractor->KeyPressEvent();
    const bool isNativeDuplicateBlocked =
        feature->GetEvents().size() == keyEventCount;

    HostInputEvent press = key;
    press.kind = HostInputKind::PrimaryPress;
    HostInputEvent move = key;
    move.kind = HostInputKind::PointerMove;
    move.x = 31;
    move.y = 47;
    HostInputEvent release = move;
    release.kind = HostInputKind::PrimaryRelease;
    const auto pressResult = endpoint->SendInput(press);
    const auto moveResult = endpoint->SendInput(move);
    const auto releaseResult = endpoint->SendInput(release);
    const auto& events = feature->GetEvents();
    const bool isFeatureRouteValid = keyResult.isSucceeded
        && pressResult.isSucceeded && pressResult.isHandled
        && pressResult.isDefaultSuppressed
        && moveResult.isSucceeded && releaseResult.isSucceeded
        && events.size() >= 4
        && events[0].viewId == "session-injected"
        && events[0].x == key.x && events[0].y == key.y
        && events[0].isShiftDown && events[0].isCtrlDown
        && events[0].isAltDown && events[0].keyCode == key.keyCode
        && events[0].keySym == key.keySym
        && events[events.size() - 3].eventKind
            == InteractionEventKind::PrimaryPress
        && events[events.size() - 2].eventKind
            == InteractionEventKind::PointerMove
        && events.back().eventKind
            == InteractionEventKind::PrimaryRelease;

    feature->SetCancelFailing(true);
    endpoint->SendInput(press);
    HostInputEvent cancel = press;
    cancel.kind = HostInputKind::Cancel;
    const auto firstPublicCancel = endpoint->SendInput(cancel);
    feature->SetCancelFailing(false);
    const auto retryPublicCancel = endpoint->SendInput(cancel);
    const bool isPublicCancelRetryable = !firstPublicCancel.isSucceeded
        && firstPublicCancel.errorCode == HostErrorCode::OperationFailed
        && retryPublicCancel.isSucceeded
        && feature->GetCancelCount() == 2;

    HostInputResult wrongThread;
    std::thread worker([&]() {
        wrongThread = endpoint->SendInput(key);
    });
    worker.join();
    const bool isWrongThreadRejected = !wrongThread.isSucceeded
        && wrongThread.errorCode == HostErrorCode::WrongThread;

    feature->SetCancelFailing(true);
    endpoint->SendInput(press);
    const bool firstDetach = session.DetachFeature(*feature);
    feature->SetCancelFailing(false);
    const bool retryDetach = session.DetachFeature(*feature);
    const bool isDetachRetryable = !firstDetach && retryDetach
        && feature->GetCancelCount() == 4
        && feature->GetDetachCount() == 2;

    auto postconditionFeature =
        std::make_shared<SessionInputFeatureProbe>(false);
    const bool isPostconditionFeatureAttached =
        session.AttachFeature(postconditionFeature);
    postconditionFeature->SetCancelFailing(true);
    const auto postconditionPress = isPostconditionFeatureAttached
        ? endpoint->SendInput(press) : HostInputResult{};
    const bool firstPostconditionDetach =
        isPostconditionFeatureAttached && postconditionPress.isSucceeded
        ? session.DetachFeature(*postconditionFeature) : true;
    const auto detachedTickCount = postconditionFeature->GetTickCount();
    const bool isDetachedTickSkipped = SendTimer(nativeInteractor)
        && postconditionFeature->GetTickCount() == detachedTickCount;
    postconditionFeature->SetCancelFailing(false);
    const bool retryPostconditionDetach =
        session.DetachFeature(*postconditionFeature);
    const bool isPostconditionRetryable =
        !firstPostconditionDetach && retryPostconditionDetach
        && isDetachedTickSkipped
        && postconditionFeature->GetDetachCount() == 1
        && postconditionFeature->GetCancelCount() == 2;

    const bool firstStop = session.Stop();
    const auto stoppedResult = endpoint->SendInput(key);
    const bool isStoppedEndpointRejected = firstStop
        && !stoppedResult.isSucceeded
        && stoppedResult.errorCode == HostErrorCode::SessionNotReady;
    const bool isRebuilt = session.BuildSession();
    const bool isRetiredPortClosed = retiredHostControl
        && !retiredHostControl->SetActiveViews({"session-injected"})
        && !retiredHostControl->SetViewStatus({"session-injected"}, "retired")
        && !retiredHostControl->SendOwnerComplete([]() {});
    auto* rebuiltEndpoint = session.GetInputEndpoint();
    auto stopFeature = std::make_shared<SessionInputFeatureProbe>();
    const bool isStopFeatureAttached = isRebuilt && rebuiltEndpoint
        && session.AttachFeature(stopFeature) && session.Start();
    const auto stopPress = isStopFeatureAttached
        ? rebuiltEndpoint->SendInput(press) : HostInputResult{};
    const bool secondStop = isStopFeatureAttached
        && stopPress.isSucceeded && session.Stop();
    const bool isActiveCaptureStopped = secondStop
        && stopFeature->GetCancelCount() == 1
        && stopFeature->GetDetachCount() == 1;

    VtkAppHostSession moved(std::move(session));
    const bool isMoveContractVisible =
        session.GetInputEndpoint() == nullptr
        && moved.GetInputEndpoint() != nullptr;
    const bool isRepeatedStopIdempotent = moved.Stop()
        && stopFeature->GetCancelCount() == 1
        && stopFeature->GetDetachCount() == 1;

    return isColdEndpointPassive
        && isStartGateClosed
        && areInvalidInputsRejected && isNativeDuplicateBlocked
        && isFeatureRouteValid && isWrongThreadRejected
        && isPublicCancelRetryable && isDetachRetryable
        && isPostconditionRetryable
        && isStoppedEndpointRejected
        && isRetiredPortClosed
        && isActiveCaptureStopped && isMoveContractVisible
        && isRepeatedStopIdempotent;
}

class TimerProbePort final : public RenderUpdatePort {
public:
    bool SendUpdates() override
    {
        ++m_updateCount;
        return true;
    }

    bool SendPendingUpdates() override
    {
        ++m_updateCount;
        return true;
    }

    void SendCompletions() override
    {
        ++m_completionCount;
    }

    bool SetRenderNeeded() override
    {
        m_isDirty = true;
        return true;
    }

    bool ResetRenderNeeded() override
    {
        const bool wasDirty = m_isDirty;
        m_isDirty = false;
        return wasDirty;
    }

    void SetRenderComplete(
        const std::uint64_t durationUs) noexcept override
    {
        ++m_renderCompleteCount;
        m_lastRenderUs = durationUs;
    }

    std::size_t GetUpdateCount() const
    {
        return m_updateCount;
    }

    std::size_t GetCompletionCount() const
    {
        return m_completionCount;
    }

    std::size_t GetRenderCompleteCount() const
    {
        return m_renderCompleteCount;
    }

    std::uint64_t GetLastRenderUs() const
    {
        return m_lastRenderUs;
    }

    void ResetCount()
    {
        m_updateCount = 0;
        m_completionCount = 0;
        m_renderCompleteCount = 0;
        m_lastRenderUs = 0;
        m_isDirty = false;
    }

private:
    std::size_t m_updateCount{0};
    std::size_t m_completionCount{0};
    std::size_t m_renderCompleteCount{0};
    std::uint64_t m_lastRenderUs{0};
    bool m_isDirty{false};
};

struct PhaseThreadProbe final {
    std::thread::id styleThread;
    std::thread::id timerThread;
    std::size_t startCount{0};
    std::size_t moveCount{0};
    std::size_t endCount{0};
    std::size_t timerCount{0};

    static void OnEvent(
        vtkObject*, unsigned long eventId,
        void* clientData, void*)
    {
        auto* probe =
            static_cast<PhaseThreadProbe*>(clientData);
        if (!probe) {
            return;
        }
        if (eventId == vtkCommand::TimerEvent) {
            probe->timerThread = std::this_thread::get_id();
            ++probe->timerCount;
        }
        else if (eventId
            == vtkCommand::StartInteractionEvent) {
            probe->styleThread = std::this_thread::get_id();
            ++probe->startCount;
        }
        else if (eventId
            == vtkCommand::InteractionEvent) {
            ++probe->moveCount;
        }
        else if (eventId
            == vtkCommand::EndInteractionEvent) {
            ++probe->endCount;
        }
    }
};

// 逐 render StartEvent 检查：K2_raw_navigation 的每个实际帧都必须仍在
// preview/interaction，且渲染在 quality thread。
struct RawRenderProbe final {
    vtkGPUVolumeRayCastMapper* mapper{nullptr};
    double stillRay{0.0};
    int expectedJitter{1};
    std::thread::id qualityThread;
    std::atomic<bool> isInteractionHeld{false};
    std::size_t count{0};
    bool allPreview{true};
    bool allThread{true};
    bool allInteracting{true};

    void Reset() {
        count = 0;
        allPreview = true;
        allThread = true;
        allInteracting = true;
    }

    static void OnEvent(
        vtkObject*, unsigned long eventId,
        void* clientData, void*)
    {
        auto* probe = static_cast<RawRenderProbe*>(clientData);
        if (!probe || eventId != vtkCommand::StartEvent) return;
        ++probe->count;
        if (!probe->mapper
            || std::abs(
                probe->mapper->GetImageSampleDistance() - 2.0)
                >= 1e-12
            || std::abs(
                probe->mapper->GetSampleDistance()
                    - probe->stillRay * 2.0) >= 1e-12
            || probe->mapper->GetUseJittering()
                != probe->expectedJitter) {
            probe->allPreview = false;
        }
        if (std::this_thread::get_id() != probe->qualityThread) {
            probe->allThread = false;
        }
        if (!probe->isInteractionHeld.load()) {
            probe->allInteracting = false;
        }
    }
};

bool BuildTransferReturnTest()
{
    auto dataManager =
        std::make_shared<RawVolumeDataManager>();
    auto broadcaster =
        std::make_shared<SharedStateBroadcaster>();
    auto state =
        std::make_shared<SharedInteractionState>(
            broadcaster);
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 2, 2);
    image->AllocateScalars(VTK_FLOAT, 1);
    for (vtkIdType index = 0;
        index < image->GetNumberOfPoints();
        ++index) {
        static_cast<float*>(
            image->GetScalarPointer())[index] =
                static_cast<float>(index);
    }
    image->Modified();
    VtkImageGridSnapshot published;
    if (!dataManager->SetImageSnapshot(image, GetSessionSmokeMetadata())
        || !dataManager->GetLoadStage()
        || !dataManager->SetLoadCommit(
            dataManager->GetLoadStage(), published)) {
        return false;
    }

    HostCoreServices core;
    core.sharedDataMgr = dataManager;
    core.sharedStateBroadcaster = broadcaster;
    core.sharedState = state;
    auto renderWindow =
        vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    renderWindow->SetInteractor(interactor);
    interactor->SetRenderWindow(renderWindow);
    HostRenderViewConfig view;
    view.id = "preset-router";
    view.role = HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode =
        HostRenderMode::IsoSurface;
    view.renderWindow = renderWindow;
    HostViewRuntimeRegistry views;
    const std::vector<HostRenderViewConfig> configs{
        view
    };
    if (!views.Build(core, configs)) {
        return false;
    }
    HostCommandRouter router(views.GetViewDirectory());
    HostViewSetRequest request;
    request.targetView.viewId = "preset-router";
    HostVolumeTransferFunction function;
    function.colorNodes = {
        { 0.0, 0.0, 0.0, 0.0 },
        { 7.0, 1.0, 1.0, 1.0 }
    };
    function.opacityNodes = {
        { 0.0, 0.0 },
        { 7.0, 1.0 }
    };
    request.volumeTransferFunction = function;
    const bool isTransferAccepted =
        router.Dispatch(std::move(request));
    HostViewTarget target;
    target.viewId = "preset-router";
    const auto finalState = views.GetViewState(target);
    std::cout
        << "DIAG_TRANSFER: accepted=" << isTransferAccepted
        << " color_nodes="
        << (finalState
            ? finalState->volumeTransferFunction.colorNodes.size() : 0)
        << '\n';
    return isTransferAccepted && finalState
        && finalState->volumeTransferFunction.colorNodes.size() == 2
        && finalState->volumeTransferFunction.opacityNodes.size() == 2;
}

bool BuildRenderSourceTest()
{
    HostCoreServices core;
    core.sharedDataMgr =
        std::make_shared<RawVolumeDataManager>();
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState =
        std::make_shared<SharedInteractionState>(
            core.sharedStateBroadcaster);

    auto setWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto setInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    setWindow->SetInteractor(setInteractor);
    setInteractor->SetRenderWindow(setWindow);
    HostRenderViewConfig setView;
    setView.id = "view-set-source";
    setView.role = HostRenderViewRole::Primary3D;
    setView.renderWindow = setWindow;
    HostViewRuntimeRegistry viewSet;
    const std::vector<HostRenderViewConfig> configs{
        setView
    };
    if (!viewSet.Build(core, configs)
        || setWindow->GetRenderCount() != 0) {
        return false;
    }
    viewSet.SendRenderAll();
    const bool hasViewSetRender =
        setWindow->GetRenderCount() == 1;

    auto startWindow =
        vtkSmartPointer<RenderProbeWindow>::New();
    auto startInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    startWindow->SetInteractor(startInteractor);
    startInteractor->SetRenderWindow(startWindow);
    HostRenderViewConfig startView;
    startView.id = "context-start-source";
    startView.role = HostRenderViewRole::Primary3D;
    startView.isEventLoopEnabled = true;
    startView.renderWindow = startWindow;
    HostViewRuntimeRegistry startViews;
    const bool isStartBuilt = startViews.Build(
        core, std::vector<HostRenderViewConfig>{ startView });
    const bool hasStartRender = isStartBuilt
        && startViews.StartStandaloneView()
        && startWindow->GetRenderCount() == 0
        && startInteractor->GetStartCount() == 1;

    auto sessionWindow =
        vtkSmartPointer<RenderProbeWindow>::New();
    auto sessionInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    sessionWindow->SetInteractor(sessionInteractor);
    sessionInteractor->SetRenderWindow(sessionWindow);
    HostRenderViewConfig sessionView;
    sessionView.id = "session-start-source";
    sessionView.role = HostRenderViewRole::Primary3D;
    sessionView.renderWindow = sessionWindow;
    HostSessionConfig sessionConfig;
    sessionConfig.renderViews.push_back(
        std::move(sessionView));
    VtkAppHostSession session(
        std::move(sessionConfig));
    const bool hasSessionStart =
        session.Start()
        && sessionWindow->GetRenderCount() == 1
        && sessionInteractor->GetStartCount() == 0;

    std::cout
        << "DIAG_RENDER_SOURCE: send_all="
        << setWindow->GetRenderCount()
        << " std_start=" << startWindow->GetRenderCount()
        << " session_start="
        << sessionWindow->GetRenderCount()
        << " interactor_start="
        << sessionInteractor->GetStartCount()
        << '\n';
    return hasViewSetRender
        && hasStartRender
        && hasSessionStart;
}

bool BuildCompletionRetryTest()
{
    auto window = vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
    window->SetInteractor(interactor);
    interactor->SetRenderWindow(window);
    HostRenderViewConfig view;
    view.id = "completion-primary";
    view.role = HostRenderViewRole::Primary3D;
    view.renderWindow = window;
    HostSessionConfig config;
    config.renderViews = { view };
    VtkAppHostSession session(std::move(config));
    HostTimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView.viewId = view.id;
    if (!session.BuildSession() || !session.AttachTimer(timer) || !session.Start()) return false;
    std::vector<int> completes;
    const auto send = [&](int id) {
        HostViewSetRequest request;
        request.targetView.viewId = view.id;
        request.background = HostBackgroundColor{ 0.1 * id, 0.2, 0.3 };
        return (session.SendRequest(std::move(request), [&, id](HostResult hostResultIsSucceeded) { const bool isSucceeded = hostResultIsSucceeded.isSucceeded;
            completes.push_back(isSucceeded ? id : -id);
        }).status == HostAdmissionStatus::Accepted);
    };
    window->SetRenderRejected(true);
    if (!send(1) || !SendTimer(interactor) || !completes.empty()) return false;
    const auto pending = session.GetSceneViewState({ view.id });
    if (!pending || pending->renderedEpoch >= pending->sceneEpoch || !send(2)) return false;
    window->SetRenderRejected(false);
    if (!SendTimer(interactor) || completes != std::vector<int>{-1,2}) return false;
    const auto retried = session.GetSceneViewState({ view.id });
    if (!retried || retried->sceneEpoch <= pending->sceneEpoch
        || retried->renderedEpoch != retried->sceneEpoch) return false;
    // 新状态已在重试 tick 提交和绘制，旧状态完成以被替换失败收口。
    if (!SendTimer(interactor) || completes != std::vector<int>{-1,2}) return false;
    if (!send(3) || !session.Stop() || completes.size() != 3 || completes.back() != -3) return false;
    return true;
}

bool BuildCoordinatedFrameProtocolTest()
{
    auto primaryWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto primaryInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    primaryWindow->SetInteractor(primaryInteractor);
    primaryInteractor->SetRenderWindow(primaryWindow);

    auto peerWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto peerInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    peerWindow->SetInteractor(peerInteractor);
    peerInteractor->SetRenderWindow(peerWindow);

    HostRenderViewConfig primary;
    primary.id = "frame-primary";
    primary.role = HostRenderViewRole::Primary3D;
    primary.renderWindow = primaryWindow;
    HostRenderViewConfig peer;
    peer.id = "frame-peer";
    peer.role = HostRenderViewRole::Composite3D;
    peer.renderWindow = peerWindow;
    HostSessionConfig config;
    config.renderViews = { primary, peer };

    VtkAppHostSession session(std::move(config));
    std::vector<std::string> tickOrder;
    auto featureZ = std::make_shared<FrameProtocolFeature>(
        "frame.z", "frame-primary", tickOrder, false);
    auto featureA = std::make_shared<FrameProtocolFeature>(
        "frame.a", "frame-primary", tickOrder, true);
    if (!session.BuildSession()
        || !session.AttachFeature(featureZ)
        || !session.AttachFeature(featureA)
        || !session.GetInteractionController()) {
        return false;
    }
    const auto* primaryEndpoint =
        session.GetRenderViewEndpoint("frame-primary");
    const auto* peerEndpoint =
        session.GetRenderViewEndpoint("frame-peer");
    if (!primaryEndpoint || !peerEndpoint
        || !primaryEndpoint->interactor || !peerEndpoint->interactor) {
        return false;
    }

    primaryEndpoint->interactor->SetKeyEventInformation(
        0, 0, 'x', 0, "x");
    primaryEndpoint->interactor->InvokeEvent(vtkCommand::KeyPressEvent);
    const bool wasInputClosed = featureA->GetInputCount() == 0;

    HostTimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView.viewId = "frame-peer";
    if (!session.AttachTimer(timer) || !session.Start()) return false;

    const auto initialScenes = session.GetSceneViewStates();
    const bool isAttachOrderStable = tickOrder.size() >= 2
        && tickOrder[0] == "frame.a"
        && tickOrder[1] == "frame.z";
    const bool isFeatureVisibleInFirstFrame = initialScenes.size() == 2
        && initialScenes[0].activeFeatureIds
            == std::vector<std::string>{ "frame.a", "frame.z" }
        && initialScenes[0].sceneEpoch != 0
        && initialScenes[0].renderedEpoch
            == initialScenes[0].sceneEpoch
        && initialScenes[1].sceneEpoch == initialScenes[0].sceneEpoch
        && initialScenes[1].renderedEpoch
            == initialScenes[1].sceneEpoch
        && primaryWindow->GetRenderCount() == 1
        && peerWindow->GetRenderCount() == 1;

    primaryEndpoint->interactor->InvokeEvent(vtkCommand::KeyPressEvent);
    const bool isInputOpen = featureA->GetInputCount() == 1;

    int callbackCount = 0;
    bool wasCallbackAfterRender = false;
    HostSessionSetRequest request;
    request.cursor = HostCursorParams{
        { 0.25, 0.5, 0.75 }, -1 };
    const bool isRequestAccepted = (session.SendRequest(
        std::move(request),
        [&](HostResult hostResultIsSucceeded) { const bool isSucceeded = hostResultIsSucceeded.isSucceeded;
            ++callbackCount;
            const auto states = session.GetSceneViewStates();
            wasCallbackAfterRender = isSucceeded
                && states.size() == 2
                && states[0].sceneEpoch == states[1].sceneEpoch
                && states[0].renderedEpoch == states[0].sceneEpoch
                && states[1].renderedEpoch == states[1].sceneEpoch
                && primaryWindow->GetRenderCount() == 2
                && peerWindow->GetRenderCount() == 2;
        }).status == HostAdmissionStatus::Accepted);

    std::vector<vtkRenderWindowInteractor*> timers;
    for (int index = 0; index < 32; ++index) {
        timers.push_back(index % 3 == 0
            ? peerEndpoint->interactor
            : primaryEndpoint->interactor);
    }
    std::mt19937 random(0x5EEDu);
    std::shuffle(timers.begin(), timers.end(), random);
    bool isRandomInterleavingValid = true;
    const std::uint64_t initialEpoch = initialScenes.empty()
        ? 0 : initialScenes.front().sceneEpoch;
    std::uint64_t observedEpoch = initialEpoch;
    for (auto* interactor : timers) {
        (void)SendTimer(interactor);
        const auto states = session.GetSceneViewStates();
        if (states.size() != 2
            || states[0].sceneEpoch != states[1].sceneEpoch
            || states[0].renderedEpoch != states[0].sceneEpoch
            || states[1].renderedEpoch != states[1].sceneEpoch
            || states[0].sceneEpoch < observedEpoch
            || states[0].sceneEpoch > initialEpoch + 1
            || primaryWindow->GetRenderCount() > 2
            || peerWindow->GetRenderCount() > 2) {
            isRandomInterleavingValid = false;
        }
        observedEpoch = states.empty()
            ? observedEpoch : states.front().sceneEpoch;
    }

    const auto finalScenes = session.GetSceneViewStates();
    const bool isSnapshotSingleEpoch = initialScenes.size() == 2
        && finalScenes.size() == 2
        && finalScenes[0].sceneEpoch == finalScenes[1].sceneEpoch
        && finalScenes[0].renderedEpoch == finalScenes[0].sceneEpoch
        && finalScenes[1].renderedEpoch == finalScenes[1].sceneEpoch
        && finalScenes[0].sceneEpoch == initialScenes[0].sceneEpoch + 1;
    const bool isExactlyOneRenderPerEpoch =
        isRandomInterleavingValid
        && primaryWindow->GetRenderCount() == 2
        && peerWindow->GetRenderCount() == 2;

    int stopCompletionCount = 0;
    const bool isStopCompletionQueued = featureA->QueueComplete(
        [&stopCompletionCount]() { ++stopCompletionCount; });
    const bool isStopped = session.Stop();
    const bool isStopIdempotent = session.Stop();
    const bool isValid = wasInputClosed
        && isInputOpen
        && isAttachOrderStable
        && isFeatureVisibleInFirstFrame
        && isRequestAccepted
        && callbackCount == 1
        && wasCallbackAfterRender
        && isSnapshotSingleEpoch
        && isExactlyOneRenderPerEpoch
        && isStopCompletionQueued
        && isStopped
        && isStopIdempotent
        && stopCompletionCount == 1;
    if (!isValid) {
        std::cerr << "DIAG_FRAME_PROTOCOL: input_closed=" << wasInputClosed
            << " input_open=" << isInputOpen
            << " order=" << isAttachOrderStable
            << " first_frame=" << isFeatureVisibleInFirstFrame
            << " request=" << isRequestAccepted
            << " callbacks=" << callbackCount
            << " after_render=" << wasCallbackAfterRender
            << " single_epoch=" << isSnapshotSingleEpoch
            << " one_render=" << isExactlyOneRenderPerEpoch
            << " random=" << isRandomInterleavingValid
            << " stop_queued=" << isStopCompletionQueued
            << " stopped=" << isStopped
            << " idempotent=" << isStopIdempotent
            << " stop_callbacks=" << stopCompletionCount
            << " ticks=" << tickOrder.size()
            << " renders=" << primaryWindow->GetRenderCount()
            << ',' << peerWindow->GetRenderCount()
            << '\n';
    }
    return isValid;
}

bool BuildStyleQualityTest()
{
    constexpr double volumeTargetFps = 20.0;
    HostCoreServices core;
    auto dataManager =
        std::make_shared<RawVolumeDataManager>();
    core.sharedDataMgr = dataManager;
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState =
        std::make_shared<SharedInteractionState>(
            core.sharedStateBroadcaster);
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    std::fill_n(
        static_cast<unsigned char*>(image->GetScalarPointer()),
        image->GetNumberOfPoints(),
        static_cast<unsigned char>(128));
    image->Modified();
    VtkImageGridSnapshot published;
    if (!dataManager->SetImageSnapshot(image, GetSessionSmokeMetadata())
        || !dataManager->GetLoadStage()
        || !dataManager->SetLoadCommit(
            dataManager->GetLoadStage(), published)) {
        return false;
    }

    auto renderWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
    renderWindow->SetInteractor(interactor);
    interactor->SetRenderWindow(renderWindow);

    HostRenderViewConfig view;
    view.id = "style-quality-probe";
    view.role = HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode = HostRenderMode::Volume;
    view.renderWindow = renderWindow;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, { view })) {
        return false;
    }
    const HostViewTarget target{
        "style-quality-probe", false,
        HostRenderViewRole::Primary3D
    };
    const auto endpoints = views.BuildEndpoints();
    if (endpoints.size() != 1
        || !endpoints.front().renderer
        || !endpoints.front().interactor) {
        return false;
    }
    HostCommandRouter router(views.GetViewDirectory());
    const auto setMode = [&router, &target](
        const HostRenderMode mode) {
        HostViewSetRequest request;
        request.targetView = target;
        request.mode = mode;
        return router.Dispatch(std::move(request));
    };
    const auto setTool = [&router, &target](
        const HostToolMode mode) {
        HostToolSetRequest request;
        request.targetView = target;
        request.toolMode = mode;
        return router.Dispatch(std::move(request));
    };
    const auto getVolumeReady = [&endpoints]() {
        auto* props = endpoints.front().renderer->GetViewProps();
        vtkCollectionSimpleIterator iterator;
        props->InitTraversal(iterator);
        while (auto* prop = props->GetNextProp(iterator)) {
            auto* volume = vtkVolume::SafeDownCast(prop);
            auto* mapper = volume
                ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper()) : nullptr;
            if (mapper && mapper->GetInput()) return true;
        }
        return false;
    };
    const auto waitForVolumeInput = [&]() {
        // 与相机夹具使用相同的真实产物判据；准备帧不计入后面的交互绘制次数。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!getVolumeReady() && std::chrono::steady_clock::now() < deadline) {
            if (!SendTimer(interactor)) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return getVolumeReady();
    };
    // 数据在 Host 组合根创建前已提交；用共享事件入口发布一次完整快照，
    // 再由窄 update port 构建策略，测试不注入具体 App runtime。
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::All);
    if (!views.SendViewUpdates(target)) {
        return false;
    }
    // 本用例验证非 Session 的单 View TransientLocal 路径；不安装 Session
    // frame handler，显式打开 gate 后 Timer 仍由 TimeUpdateHandler 收口。
    if (!views.SetInteractorsReady()
        || !views.SetInputsEnabled(true)
        || !setMode(HostRenderMode::Volume)) {
        return false;
    }
    // 首次 Timer 清理初始化阶段已积累的状态，后续只观察 style source
    // 产生的 RenderRate 边界。
    (void)SendTimer(interactor);
    if (!waitForVolumeInput()) return false;
    auto* oldStyle = vtkInteractorStyle::SafeDownCast(
        interactor->GetInteractorStyle());
    if (!oldStyle) {
        return false;
    }

    renderWindow->SetDesiredUpdateRate(GetRenderRate(false));
    const std::size_t renderCountBeforeStyle =
        renderWindow->GetRenderCount();
    oldStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isStyleRenderEnabled =
        interactor->GetEnableRender();
    interactor->Render();
    oldStyle->InvokeEvent(vtkCommand::InteractionEvent);
    const bool isDirectRenderEnabled =
        renderWindow->GetRenderCount()
            == renderCountBeforeStyle + 1;
    const bool isStartFast =
        renderWindow->GetDesiredUpdateRate() == GetRenderRate(true);
    const bool isStartActive =
        core.sharedState->GetIsInteracting();
    const bool isFastTimerDelivered = SendTimer(interactor);
    const auto timerRate = renderWindow->GetDesiredUpdateRate();
    const auto timerRenderCountDelta = renderWindow->GetRenderCount() - renderCountBeforeStyle;
    const bool isTimerMapperReady = getVolumeReady();
    const bool isTimerFast =
        renderWindow->GetDesiredUpdateRate() == volumeTargetFps
        && renderWindow->GetRenderCount()
            == renderCountBeforeStyle + 2;
    oldStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    const bool isStyleRenderKept =
        interactor->GetEnableRender();
    const bool isEndInactive =
        !core.sharedState->GetIsInteracting();
    (void)SendTimer(interactor);
    const bool isStyleRenderRestored =
        interactor->GetEnableRender();
    const bool isEndStill = isStyleRenderRestored
        && renderWindow->GetDesiredUpdateRate() == GetRenderRate(false);

    oldStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    oldStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isRepeatedStartStable =
        core.sharedState->GetIsInteracting()
        && interactor->GetEnableRender();
    oldStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    oldStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    const bool isRepeatedEndStable =
        isRepeatedStartStable
        && !core.sharedState->GetIsInteracting()
        && interactor->GetEnableRender();
    (void)SendTimer(interactor);
    const bool isRepeatedBoundaryStable =
        isRepeatedEndStable && interactor->GetEnableRender();

    oldStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    oldStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    oldStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isRestartPendingActive =
        core.sharedState->GetIsInteracting()
        && interactor->GetEnableRender();
    (void)SendTimer(interactor);
    const bool isRestartTimerStable =
        core.sharedState->GetIsInteracting()
        && interactor->GetEnableRender();
    oldStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    (void)SendTimer(interactor);
    const bool isRestartBoundaryStable =
        isRestartPendingActive
        && isRestartTimerStable
        && !core.sharedState->GetIsInteracting()
        && interactor->GetEnableRender();

    auto* camera = endpoints.front().renderer->GetActiveCamera();
    if (!camera) {
        return false;
    }
    camera->SetPosition(0.0, 0.0, 10.0);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    double cameraBefore[3] = { 0.0, 0.0, 0.0 };
    camera->GetPosition(cameraBefore);
    renderWindow->SetSize(640, 480);
    const std::size_t cameraRenderCount =
        renderWindow->GetRenderCount();
    interactor->SetEventPosition(300, 220);
    interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
    interactor->SetEventPosition(360, 250);
    interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
    interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    double cameraAfter[3] = { 0.0, 0.0, 0.0 };
    camera->GetPosition(cameraAfter);
    const bool isDefaultCameraActive =
        std::abs(cameraAfter[0] - cameraBefore[0]) > 1e-9
        || std::abs(cameraAfter[1] - cameraBefore[1]) > 1e-9
        || std::abs(cameraAfter[2] - cameraBefore[2]) > 1e-9;
    const std::size_t cameraDirectRenderCount =
        renderWindow->GetRenderCount();
    // SDK 导航只登记 dirty，由同一个 Timer/frame 入口绘制。
    const bool hasCameraDeferredRender =
        cameraDirectRenderCount == cameraRenderCount;
    (void)SendTimer(interactor);
    const bool hasCameraFinalRender =
        renderWindow->GetRenderCount()
            == cameraDirectRenderCount + 1;

    vtkSmartPointer<vtkInteractorStyle> replacedStyle = oldStyle;
    oldStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    (void)SendTimer(interactor);
    if (!setMode(HostRenderMode::Volume)) {
        return false;
    }
    (void)SendTimer(interactor);
    if (!waitForVolumeInput()) return false;
    const bool isReplaceStill =
        renderWindow->GetDesiredUpdateRate() == GetRenderRate(false);
    auto* newStyle = vtkInteractorStyle::SafeDownCast(
        interactor->GetInteractorStyle());
    if (!newStyle || newStyle == replacedStyle.GetPointer()) {
        return false;
    }

    replacedStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    (void)SendTimer(interactor);
    const bool isOldDetached =
        renderWindow->GetDesiredUpdateRate() == GetRenderRate(false);
    newStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    (void)SendTimer(interactor);
    const bool isNewAttached =
        renderWindow->GetDesiredUpdateRate() == volumeTargetFps;
    newStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    (void)SendTimer(interactor);
    const bool isNewEndStill =
        renderWindow->GetDesiredUpdateRate() == GetRenderRate(false);

    vtkSmartPointer<vtkInteractorStyle> cameraBeforeTool = newStyle;
    cameraBeforeTool->InvokeEvent(vtkCommand::StartInteractionEvent);
    if (!setTool(HostToolMode::ModelTransform)) {
        return false;
    }
    (void)SendTimer(interactor);
    const bool isToolReplaceStill =
        !core.sharedState->GetIsInteracting()
        && renderWindow->GetDesiredUpdateRate()
            == GetRenderRate(false);
    auto* actorStyle = vtkInteractorStyle::SafeDownCast(
        interactor->GetInteractorStyle());
    cameraBeforeTool->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isToolOldDetached =
        !core.sharedState->GetIsInteracting();
    if (!actorStyle
        || actorStyle == cameraBeforeTool.GetPointer()) {
        return false;
    }
    actorStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isToolNewAttached =
        core.sharedState->GetIsInteracting()
        && renderWindow->GetDesiredUpdateRate()
            == GetRenderRate(true);
    actorStyle->InvokeEvent(vtkCommand::EndInteractionEvent);
    (void)SendTimer(interactor);
    const bool isToolEndStill =
        !core.sharedState->GetIsInteracting()
        && renderWindow->GetDesiredUpdateRate()
            == GetRenderRate(false);
    vtkSmartPointer<vtkInteractorStyle> replacedActor = actorStyle;
    if (!setTool(HostToolMode::Navigation)) {
        return false;
    }
    replacedActor->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isActorDetached =
        !core.sharedState->GetIsInteracting();

    auto replacementWindow =
        vtkSmartPointer<RenderProbeWindow>::New();
    auto replacementInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    replacementWindow->SetInteractor(replacementInteractor);
    replacementInteractor->SetRenderWindow(replacementWindow);
    vtkSmartPointer<vtkInteractorStyle> styleBeforeInteractor =
        vtkInteractorStyle::SafeDownCast(
            interactor->GetInteractorStyle());
    styleBeforeInteractor->InvokeEvent(
        vtkCommand::StartInteractionEvent);
    const bool isWindowRebound = views.SetViewWindow(
        "style-quality-probe", replacementWindow);
    if (!setMode(HostRenderMode::Volume)) {
        return false;
    }
    if (!views.SetInteractorsReady()
        || !views.SetInputsEnabled(true)) {
        return false;
    }
    const bool isInteractorReplaceClear =
        isWindowRebound
        && !core.sharedState->GetIsInteracting();
    styleBeforeInteractor->InvokeEvent(
        vtkCommand::StartInteractionEvent);
    const bool isInteractorOldDetached =
        !core.sharedState->GetIsInteracting();
    auto* replacementStyle = vtkInteractorStyle::SafeDownCast(
        replacementInteractor->GetInteractorStyle());
    if (!replacementStyle) {
        return false;
    }
    replacementStyle->InvokeEvent(
        vtkCommand::StartInteractionEvent);
    const bool isInteractorNewAttached =
        core.sharedState->GetIsInteracting()
        && replacementWindow->GetDesiredUpdateRate()
            == GetRenderRate(true);
    replacementStyle->InvokeEvent(
        vtkCommand::EndInteractionEvent);
    (void)SendTimer(replacementInteractor);
    const bool isInteractorEndStill =
        !core.sharedState->GetIsInteracting()
        && replacementWindow->GetDesiredUpdateRate()
            == GetRenderRate(false);

    // CameraStyle 描述的是相机交互事实，不属于 Volume 策略。所有使用
    // vtkInteractorStyle 的视图都必须发布同一个 source；具体是否降低
    // mapper 质量由对应 Strategy 自己决定。
    const std::array<HostRenderMode, 7> cameraModes = {
        HostRenderMode::Volume,
        HostRenderMode::IsoSurface,
        HostRenderMode::SliceTopDown,
        HostRenderMode::SliceFrontBack,
        HostRenderMode::SliceLeftRight,
        HostRenderMode::CompositeVolume,
        HostRenderMode::CompositeIsoSurface
    };
    bool isCameraSourceUnified = true;
    for (const auto mode : cameraModes) {
        if (!setMode(mode)) {
            isCameraSourceUnified = false;
            break;
        }
        auto* modeStyle = vtkInteractorStyle::SafeDownCast(
            replacementInteractor->GetInteractorStyle());
        if (!modeStyle) {
            isCameraSourceUnified = false;
            break;
        }
        replacementWindow->SetDesiredUpdateRate(
            GetRenderRate(false));
        modeStyle->InvokeEvent(
            vtkCommand::StartInteractionEvent);
        const bool isModeStarted =
            core.sharedState->GetIsInteracting()
            && replacementWindow->GetDesiredUpdateRate()
                == GetRenderRate(true);
        modeStyle->InvokeEvent(
            vtkCommand::EndInteractionEvent);
    (void)SendTimer(replacementInteractor);
        const bool isModeStopped =
            !core.sharedState->GetIsInteracting()
            && replacementWindow->GetDesiredUpdateRate()
                == GetRenderRate(false);
        if (!isModeStarted || !isModeStopped) {
            isCameraSourceUnified = false;
            break;
        }
    }

    auto* exitStyle = vtkInteractorStyle::SafeDownCast(
        replacementInteractor->GetInteractorStyle());
    if (!exitStyle) return false;
    exitStyle->InvokeEvent(vtkCommand::StartInteractionEvent);
    const bool isExitStartEnabled =
        core.sharedState->GetIsInteracting()
        && replacementInteractor->GetEnableRender();
    replacementInteractor->InvokeEvent(vtkCommand::ExitEvent);
    const bool isExitRestored = isExitStartEnabled
        && !core.sharedState->GetIsInteracting()
        && replacementInteractor->GetEnableRender();

    const bool isValid = isStartFast
        && isStartActive
        && isStyleRenderEnabled
        && isDirectRenderEnabled
        && isTimerFast
        && isEndInactive
        && isStyleRenderKept
        && isStyleRenderRestored
        && isEndStill
        && isRepeatedBoundaryStable
        && isRestartBoundaryStable
        && isDefaultCameraActive
        && hasCameraDeferredRender
        && hasCameraFinalRender
        && isReplaceStill
        && isOldDetached
        && isNewAttached
        && isNewEndStill
        && isToolReplaceStill
        && isToolOldDetached
        && isToolNewAttached
        && isToolEndStill
        && isActorDetached
        && isInteractorReplaceClear
        && isInteractorOldDetached
        && isInteractorNewAttached
        && isInteractorEndStill
        && isCameraSourceUnified
        && isExitRestored;
    if (!isValid) {
        std::cerr
            << "DIAG_STYLE:"
            << " start_fast=" << isStartFast
            << " start_active=" << isStartActive
            << " style_render_enabled="
            << isStyleRenderEnabled
            << " direct_render_enabled="
            << isDirectRenderEnabled
            << " timer_fast=" << isTimerFast
            << " timer_delivered=" << isFastTimerDelivered
            << " timer_rate=" << timerRate
            << " timer_render_delta=" << timerRenderCountDelta
            << " timer_mapper_ready=" << isTimerMapperReady
            << " end_inactive=" << isEndInactive
            << " style_render_kept="
            << isStyleRenderKept
            << " style_render_restored="
            << isStyleRenderRestored
            << " end_still=" << isEndStill
            << " repeated_boundary="
            << isRepeatedBoundaryStable
            << " restart_boundary="
            << isRestartBoundaryStable
            << " default_camera_active="
            << isDefaultCameraActive
            << " camera_deferred_render="
            << hasCameraDeferredRender
            << " camera_final_render="
            << hasCameraFinalRender
            << " replace_still=" << isReplaceStill
            << " old_detached=" << isOldDetached
            << " new_attached=" << isNewAttached
            << " new_end_still=" << isNewEndStill
            << " tool_replace_still=" << isToolReplaceStill
            << " tool_old_detached=" << isToolOldDetached
            << " tool_new_attached=" << isToolNewAttached
            << " tool_end_still=" << isToolEndStill
            << " actor_detached=" << isActorDetached
            << " interactor_replace_clear="
            << isInteractorReplaceClear
            << " interactor_old_detached="
            << isInteractorOldDetached
            << " interactor_new_attached="
            << isInteractorNewAttached
            << " interactor_end_still="
            << isInteractorEndStill
            << " camera_source_unified="
            << isCameraSourceUnified
            << " exit_restored=" << isExitRestored
            << '\n';
    }
    return isValid;
}

bool BuildSceneCameraTest()
{
    std::size_t vtkErrorCount = 0;
    auto errorCallback = vtkSmartPointer<vtkCallbackCommand>::New();
    errorCallback->SetClientData(&vtkErrorCount);
    errorCallback->SetCallback([](
        vtkObject*, unsigned long, void* clientData, void*) {
        auto* count = static_cast<std::size_t*>(clientData);
        if (count) ++*count;
    });

    HostCoreServices core;
    auto dataManager = std::make_shared<RawVolumeDataManager>();
    core.sharedDataMgr = dataManager;
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState = std::make_shared<SharedInteractionState>(
        core.sharedStateBroadcaster);

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    std::fill_n(
        static_cast<unsigned char*>(image->GetScalarPointer()),
        image->GetNumberOfPoints(),
        static_cast<unsigned char>(128));
    image->Modified();
    VtkImageGridSnapshot published;
    if (!dataManager->SetImageSnapshot(image, GetSessionSmokeMetadata())
        || !dataManager->GetLoadStage()
        || !dataManager->SetLoadCommit(
            dataManager->GetLoadStage(), published)) {
        return false;
    }

    auto renderWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
    renderWindow->SetInteractor(interactor);
    interactor->SetRenderWindow(renderWindow);
    const unsigned long sourceErrorTag = renderWindow->AddObserver(
        vtkCommand::ErrorEvent, errorCallback);

    auto peerWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto peerInteractor = vtkSmartPointer<RenderProbeInteractor>::New();
    peerWindow->SetInteractor(peerInteractor);
    peerInteractor->SetRenderWindow(peerWindow);

    HostRenderViewConfig view;
    view.id = "scene-camera";
    view.role = HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode = HostRenderMode::Volume;
    view.renderWindow = renderWindow;
    HostRenderViewConfig peerView = view;
    peerView.id = "scene-camera-peer";
    peerView.role = HostRenderViewRole::Composite3D;
    peerView.renderWindow = peerWindow;

    HostViewRuntimeRegistry views;
    if (sourceErrorTag == 0 || !views.Build(core, { view, peerView })) {
        return false;
    }
    const HostViewTarget target{
        "scene-camera", false, HostRenderViewRole::Primary3D };
    const HostViewTarget peerTarget{
        "scene-camera-peer", false, HostRenderViewRole::Composite3D };
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::All);
    std::uint64_t committedEpoch = 0;
    if (!views.SetFeatureViews(
            "scene-camera-feature", { "scene-camera" })
        || !SendFrame(views, committedEpoch)) {
        return false;
    }

    const auto endpoints = views.BuildEndpoints();
    const auto endpoint = std::find_if(
        endpoints.begin(), endpoints.end(),
        [](const HostRenderViewEndpoint& current) {
            return current.id == "scene-camera";
        });
    if (endpoint == endpoints.end() || !endpoint->renderer) {
        return false;
    }

    // 两个 View 的异步体产物就绪后才固定相机，避免首轮数据提交重置相机。
    const auto getVolumesReady = [&endpoints]() {
        return std::all_of(endpoints.begin(), endpoints.end(),
            [](const HostRenderViewEndpoint& current) {
                auto* props = current.renderer
                    ? current.renderer->GetViewProps() : nullptr;
                if (!props) return false;
                props->InitTraversal();
                while (auto* prop = props->GetNextProp()) {
                    auto* volume = vtkVolume::SafeDownCast(prop);
                    auto* mapper = volume
                        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
                        : nullptr;
                    if (mapper && mapper->GetInput()) return true;
                }
                return false;
            });
    };
    const auto productDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(5);
    while (!getVolumesReady()
        && std::chrono::steady_clock::now() < productDeadline) {
        if (!SendFrame(views, committedEpoch)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!getVolumesReady()) return false;

    const auto getArrayNear = [](const auto& left, const auto& right) {
        return std::equal(
            left.begin(), left.end(), right.begin(),
            [](const double first, const double second) {
                return std::abs(first - second) < 1e-12;
            });
    };
    const auto getCameraFrameEqual = [&getArrayNear](
        const HostCameraState& left,
        const HostCameraState& right) {
        return getArrayNear(left.position, right.position)
            && getArrayNear(left.focalPoint, right.focalPoint)
            && getArrayNear(left.viewUp, right.viewUp)
            && std::abs(left.parallelScale - right.parallelScale) < 1e-12
            && std::abs(left.viewAngle - right.viewAngle) < 1e-12
            && left.isParallel == right.isParallel;
    };
    const auto getCameraEqual = [
        &getArrayNear, &getCameraFrameEqual](
        const HostCameraState& left,
        const HostCameraState& right) {
        return getCameraFrameEqual(left, right)
            && getArrayNear(left.clippingRange, right.clippingRange);
    };

    // 体产物就绪可能落在“只偿还已领帧、不重建 stage”的 SendFrame 分支，场景
    // 快照会滞后一帧；策略安装时的相机初始化也可能在随后一帧内才完成。先强制
    // 连续两帧重建 stage，确认两个 View 的场景相机快照与各自 active camera
    // 逐字段一致，再固定测试相机。后续断言保持原样，避免把异步初始化误判为
    // 对端相机漂移。
    const auto getLiveCameraState = [](vtkCamera* value) {
        HostCameraState state;
        if (!value) return state;
        std::copy_n(value->GetPosition(),
            state.position.size(), state.position.begin());
        std::copy_n(value->GetFocalPoint(),
            state.focalPoint.size(), state.focalPoint.begin());
        std::copy_n(value->GetViewUp(),
            state.viewUp.size(), state.viewUp.begin());
        std::copy_n(value->GetClippingRange(),
            state.clippingRange.size(), state.clippingRange.begin());
        state.parallelScale = value->GetParallelScale();
        state.viewAngle = value->GetViewAngle();
        state.isParallel = value->GetParallelProjection() != 0;
        return state;
    };
    const auto getLiveEndpointCamera = [&endpoints](const std::string& id) {
        const auto found = std::find_if(
            endpoints.begin(), endpoints.end(),
            [&id](const HostRenderViewEndpoint& current) {
                return current.id == id;
            });
        return found != endpoints.end() && found->renderer
            ? found->renderer->GetActiveCamera() : nullptr;
    };
    const auto getCamerasSettled = [&]() {
        const auto mainState = views.GetSceneViewState(target);
        const auto peerState = views.GetSceneViewState(peerTarget);
        auto* mainCamera = getLiveEndpointCamera("scene-camera");
        auto* peerCamera = getLiveEndpointCamera("scene-camera-peer");
        return mainState && mainState->camera
            && peerState && peerState->camera
            && mainCamera && peerCamera
            && getCameraEqual(*mainState->camera, getLiveCameraState(mainCamera))
            && getCameraEqual(*peerState->camera, getLiveCameraState(peerCamera));
    };
    int settledFrames = 0;
    const auto settleDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(5);
    while (settledFrames < 2
        && std::chrono::steady_clock::now() < settleDeadline) {
        const auto settlePort = views.GetFeaturePort("scene-camera");
        const auto epochBefore = committedEpoch;
        if (!settlePort || !settlePort->SetRenderNeeded()
            || !SendFrame(views, committedEpoch)) return false;
        // Deferred/Unchanged 没有重建 stage，同一快照不能算作“连续稳定”。
        if (committedEpoch == epochBefore) {
            settledFrames = 0;
            continue;
        }
        settledFrames = getCamerasSettled() ? settledFrames + 1 : 0;
    }
    if (settledFrames < 2) return false;

    const auto peerBefore = views.GetSceneViewState(peerTarget);
    auto* camera = endpoint->renderer->GetActiveCamera();
    if (!peerBefore || !peerBefore->camera || !camera) return false;

    HostCameraState expectedCamera;
    expectedCamera.position = { 3.0, 4.0, 5.0 };
    expectedCamera.focalPoint = { 0.5, 1.0, 1.5 };
    expectedCamera.viewUp = { 0.0, 1.0, 0.0 };
    expectedCamera.clippingRange = { 0.25, 500.0 };
    expectedCamera.parallelScale = 2.5;
    expectedCamera.viewAngle = 35.0;
    expectedCamera.isParallel = false;
    camera->SetPosition(expectedCamera.position.data());
    camera->SetFocalPoint(expectedCamera.focalPoint.data());
    camera->SetViewUp(expectedCamera.viewUp.data());
    camera->SetClippingRange(expectedCamera.clippingRange.data());
    camera->SetParallelScale(expectedCamera.parallelScale);
    camera->SetViewAngle(expectedCamera.viewAngle);
    camera->SetParallelProjection(expectedCamera.isParallel ? 1 : 0);

    const auto cameraPort = views.GetFeaturePort("scene-camera");
    if (!cameraPort || !cameraPort->SetRenderNeeded()
        || !SendFrame(views, committedEpoch)) {
        return false;
    }

    const auto sceneBeforeRebind = views.GetSceneViewState(target);
    const auto peerAfterCamera = views.GetSceneViewState(peerTarget);
    const bool isCameraProjectionValid = sceneBeforeRebind
        && sceneBeforeRebind->camera
        && getCameraEqual(*sceneBeforeRebind->camera, expectedCamera)
        && peerAfterCamera
        && peerAfterCamera->camera
        && !getCameraEqual(*peerAfterCamera->camera, expectedCamera)
        && getCameraEqual(*peerBefore->camera, *peerAfterCamera->camera);

    auto replacementWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto replacementInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    replacementWindow->SetInteractor(replacementInteractor);
    replacementInteractor->SetRenderWindow(replacementWindow);
    const unsigned long replacementErrorTag = replacementWindow->AddObserver(
        vtkCommand::ErrorEvent, errorCallback);
    const std::size_t errorsBeforeRebind = vtkErrorCount;
    const bool isActiveRebindRejected = replacementErrorTag != 0
        && !views.SetViewWindow("scene-camera", replacementWindow);
    const auto endpointsAfterRejectedRebind = views.BuildEndpoints();
    const auto endpointAfterRejectedRebind = std::find_if(
        endpointsAfterRejectedRebind.begin(),
        endpointsAfterRejectedRebind.end(),
        [](const HostRenderViewEndpoint& current) {
            return current.id == "scene-camera";
        });
    const bool isRejectedWindowStable =
        endpointAfterRejectedRebind != endpointsAfterRejectedRebind.end()
        && endpointAfterRejectedRebind->renderWindow
            == renderWindow.GetPointer()
        && endpointAfterRejectedRebind->interactor
            == interactor.GetPointer();
    const bool isFeatureCleared = views.SetFeatureViews(
        "scene-camera-feature", {});
    const bool isWindowRebound = isFeatureCleared
        && views.SetViewWindow("scene-camera", replacementWindow);
    const bool isRebindFrameSent = isWindowRebound
        && SendFrame(views, committedEpoch);
    const auto sceneAfterRebind = views.GetSceneViewState(target);
    const auto peerAfterRebind = views.GetSceneViewState(peerTarget);
    const auto reboundEndpoints = views.BuildEndpoints();
    const auto reboundEndpoint = std::find_if(
        reboundEndpoints.begin(), reboundEndpoints.end(),
        [](const HostRenderViewEndpoint& current) {
            return current.id == "scene-camera";
        });
    auto* reboundCamera = reboundEndpoint != reboundEndpoints.end()
        && reboundEndpoint->renderer
        ? reboundEndpoint->renderer->GetActiveCamera()
        : nullptr;
    std::array<double, 2> reboundClipping{};
    if (reboundCamera && reboundCamera->GetClippingRange()) {
        std::copy_n(
            reboundCamera->GetClippingRange(),
            reboundClipping.size(),
            reboundClipping.begin());
    }
    const bool isSceneIdentityStable = isRebindFrameSent
        && sceneBeforeRebind && sceneAfterRebind
        && sceneBeforeRebind->id == sceneAfterRebind->id
        && sceneBeforeRebind->role == sceneAfterRebind->role
        && sceneBeforeRebind->isAvailable == sceneAfterRebind->isAvailable
        && sceneBeforeRebind->presentation.has_value()
            == sceneAfterRebind->presentation.has_value()
        && sceneBeforeRebind->presentationRevision
            == sceneAfterRebind->presentationRevision
        && sceneBeforeRebind->activeFeatureIds
            == std::vector<std::string>{ "scene-camera-feature" }
        && sceneAfterRebind->activeFeatureIds.empty();
    const bool isCameraRebindStable = sceneBeforeRebind
        && sceneBeforeRebind->camera
        && sceneAfterRebind
        && sceneAfterRebind->camera
        && getCameraFrameEqual(
            *sceneBeforeRebind->camera, *sceneAfterRebind->camera)
        // Rebind 后 VTK 会按新 renderer bounds 重算 clipping；快照必须反映
        // 当前 active camera，而不是保留可能裁掉新场景的旧范围。
        && std::isfinite(sceneAfterRebind->camera->clippingRange[0])
        && std::isfinite(sceneAfterRebind->camera->clippingRange[1])
        && sceneAfterRebind->camera->clippingRange[0] > 0.0
        && sceneAfterRebind->camera->clippingRange[1]
            > sceneAfterRebind->camera->clippingRange[0]
        && reboundCamera
        && getArrayNear(
            sceneAfterRebind->camera->clippingRange,
            reboundClipping);
    const bool isPeerRebindStable = peerAfterRebind
        && peerAfterRebind->camera
        && getCameraEqual(*peerBefore->camera, *peerAfterRebind->camera)
        && peerBefore->presentationRevision
            == peerAfterRebind->presentationRevision;
    const bool isEndpointRebound = reboundEndpoint != reboundEndpoints.end()
        && reboundEndpoint->renderer
        && reboundEndpoint->renderWindow == replacementWindow.GetPointer()
        && reboundEndpoint->renderWindow != renderWindow.GetPointer()
        && reboundEndpoint->interactor == replacementInteractor.GetPointer();
    const bool hasNoRebindError = vtkErrorCount == errorsBeforeRebind;
    const bool isRebindStable = isSceneIdentityStable
        && isActiveRebindRejected
        && isRejectedWindowStable
        && isCameraRebindStable
        && isPeerRebindStable
        && isEndpointRebound
        && hasNoRebindError;

    const auto directory = views.GetViewDirectory().lock();
    const bool isPeerStopped = directory
        && directory->StopView("scene-camera-peer");
    const auto stoppedPeer = views.GetSceneViewState(peerTarget);
    const auto stoppedPeerByRole = views.GetSceneViewState(
        HostViewTarget{
            "", true, HostRenderViewRole::Composite3D });
    const auto stoppedScenes = views.GetSceneViewStates();
    const auto stoppedPeerInList = std::find_if(
        stoppedScenes.begin(), stoppedScenes.end(),
        [](const HostSceneViewState& current) {
            return current.id == "scene-camera-peer";
        });
    const bool isUnavailableTopologyValid = isPeerStopped
        && stoppedPeer
        && !stoppedPeer->isAvailable
        && !stoppedPeerByRole
        && !stoppedPeer->presentation
        && !stoppedPeer->camera
        && stoppedPeer->activeFeatureIds.empty()
        && stoppedScenes.size() == 2
        && stoppedScenes[0].id == "scene-camera"
        && stoppedScenes[1].id == "scene-camera-peer"
        && stoppedPeerInList != stoppedScenes.end()
        && !stoppedPeerInList->isAvailable
        && !stoppedPeerInList->presentation
        && !stoppedPeerInList->camera;
    const bool isUnavailableGateClosed = views.SetInputsEnabled(false);
    // StopLease 是同一 owner thread 可重试的清理后置条件（见
    // HostViewRuntimeRegistry.cpp:2072-2074）；异步任务/feature 清理可能
    // 在首次调用时尚未收口。一次 false 不能当永久失败，也不能跳过该门：
    // 有界重试同一 StopLease，超过期限仍硬失败。
    bool isLeaseStopped = false;
    int leaseAttempts = 0;
    const auto leaseDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        ++leaseAttempts;
        isLeaseStopped = views.StopLease();
        if (isLeaseStopped) break;
        // owner thread 上排空已完成的 frame/feature 清理回调，再重试。
        views.SendFrameCompletions();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < leaseDeadline);

    const bool isValid = isCameraProjectionValid
        && isRebindStable
        && isFeatureCleared
        && isUnavailableTopologyValid
        && isUnavailableGateClosed
        && isLeaseStopped;
    if (!isValid) {
        std::cerr
            << "DIAG_SCENE_CAMERA: projection="
            << isCameraProjectionValid
            << " rebind=" << isRebindStable
            << " identity=" << isSceneIdentityStable
            << " camera=" << isCameraRebindStable
            << " peer=" << isPeerRebindStable
            << " endpoint=" << isEndpointRebound
            << " no_error=" << hasNoRebindError
            << " unavailable=" << isUnavailableTopologyValid
            << " gate_closed=" << isUnavailableGateClosed
            << " lease_stopped=" << isLeaseStopped
            << " lease_attempts=" << leaseAttempts
            << " errors=" << vtkErrorCount
            << " clip_before="
            << (sceneBeforeRebind && sceneBeforeRebind->camera
                ? sceneBeforeRebind->camera->clippingRange[0] : -1.0)
            << ','
            << (sceneBeforeRebind && sceneBeforeRebind->camera
                ? sceneBeforeRebind->camera->clippingRange[1] : -1.0)
            << " clip_after="
            << (sceneAfterRebind && sceneAfterRebind->camera
                ? sceneAfterRebind->camera->clippingRange[0] : -1.0)
            << ','
            << (sceneAfterRebind && sceneAfterRebind->camera
                ? sceneAfterRebind->camera->clippingRange[1] : -1.0)
            << '\n';
    }
    return isValid;
}

bool BuildSceneCameraControlledV2Test()
{
    HostCoreServices core;
    auto dataManager = std::make_shared<RawVolumeDataManager>();
    core.sharedDataMgr = dataManager;
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState = std::make_shared<SharedInteractionState>(
        core.sharedStateBroadcaster);

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    std::fill_n(
        static_cast<unsigned char*>(image->GetScalarPointer()),
        image->GetNumberOfPoints(),
        static_cast<unsigned char>(128));
    image->Modified();
    VtkImageGridSnapshot published;
    if (!dataManager->SetImageSnapshot(image, GetSessionSmokeMetadata())
        || !dataManager->GetLoadStage()
        || !dataManager->SetLoadCommit(
            dataManager->GetLoadStage(), published)) {
        return false;
    }

    auto mainWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto mainInteractor = vtkSmartPointer<RenderProbeInteractor>::New();
    mainWindow->SetInteractor(mainInteractor);
    mainInteractor->SetRenderWindow(mainWindow);
    auto peerWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto peerInteractor = vtkSmartPointer<RenderProbeInteractor>::New();
    peerWindow->SetInteractor(peerInteractor);
    peerInteractor->SetRenderWindow(peerWindow);

    HostRenderViewConfig mainView;
    mainView.id = "scene-controlled";
    mainView.role = HostRenderViewRole::Primary3D;
    mainView.window.viewInit.viewMode = HostRenderMode::Volume;
    mainView.renderWindow = mainWindow;
    HostRenderViewConfig peerView = mainView;
    peerView.id = "scene-controlled-peer";
    peerView.role = HostRenderViewRole::Composite3D;
    peerView.renderWindow = peerWindow;

    HostViewRuntimeRegistry views;
    if (!views.Build(core, { mainView, peerView })) return false;
    const HostViewTarget mainTarget{
        "scene-controlled", false, HostRenderViewRole::Primary3D };
    const HostViewTarget peerTarget{
        "scene-controlled-peer", false, HostRenderViewRole::Composite3D };
    core.sharedStateBroadcaster->SendFlags(UpdateFlags::All);
    std::uint64_t committedEpoch = 0;

    const auto fail = [](const char* stage) {
        std::cerr << "SCENE_CAMERA_CONTROLLED2_FAIL stage="
                  << stage << '\n';
        return false;
    };
    const auto findCamera = [](
        const std::vector<HostRenderViewEndpoint>& endpoints,
        const std::string& id, const bool requireCreated) -> vtkCamera* {
        const auto found = std::find_if(
            endpoints.begin(), endpoints.end(),
            [&id](const HostRenderViewEndpoint& current) {
                return current.id == id;
            });
        if (found == endpoints.end() || !found->renderer) return nullptr;
        if (requireCreated && !found->renderer->IsActiveCameraCreated())
            return nullptr;
        return found->renderer->GetActiveCamera();
    };
    const auto getLiveCameraState = [](vtkCamera* value) {
        HostCameraState state;
        if (!value) return state;
        std::copy_n(value->GetPosition(),
            state.position.size(), state.position.begin());
        std::copy_n(value->GetFocalPoint(),
            state.focalPoint.size(), state.focalPoint.begin());
        std::copy_n(value->GetViewUp(),
            state.viewUp.size(), state.viewUp.begin());
        std::copy_n(value->GetClippingRange(),
            state.clippingRange.size(), state.clippingRange.begin());
        state.parallelScale = value->GetParallelScale();
        state.viewAngle = value->GetViewAngle();
        state.isParallel = value->GetParallelProjection() != 0;
        return state;
    };
    const auto getArrayNear = [](const auto& left, const auto& right) {
        return std::equal(
            left.begin(), left.end(), right.begin(),
            [](const double first, const double second) {
                return std::abs(first - second) < 1e-12;
            });
    };
    const auto getCameraFrameEqual = [&getArrayNear](
        const HostCameraState& left,
        const HostCameraState& right) {
        return getArrayNear(left.position, right.position)
            && getArrayNear(left.focalPoint, right.focalPoint)
            && getArrayNear(left.viewUp, right.viewUp)
            && std::abs(left.parallelScale - right.parallelScale) < 1e-12
            && std::abs(left.viewAngle - right.viewAngle) < 1e-12
            && left.isParallel == right.isParallel;
    };
    const auto getCameraEqual = [
        &getArrayNear, &getCameraFrameEqual](
        const HostCameraState& left,
        const HostCameraState& right) {
        return getCameraFrameEqual(left, right)
            && getArrayNear(left.clippingRange, right.clippingRange);
    };

    struct PeerFrame final {
        bool hasState = false;
        bool available = false;
        bool hasPresentation = false;
        bool hasCamera = false;
        HostRenderMode mode = HostRenderMode::Volume;
        HostCameraState camera;
        std::uint64_t presentationRevision = 0;
        std::uint64_t sceneEpoch = 0;
        std::uint64_t renderedEpoch = 0;
    };
    const auto readPeerFrame = [](
        const std::optional<HostSceneViewState>& state,
        PeerFrame& frame) {
        frame = {};
        if (!state) return;
        frame.hasState = true;
        frame.available = state->isAvailable;
        frame.presentationRevision = state->presentationRevision;
        frame.sceneEpoch = state->sceneEpoch;
        frame.renderedEpoch = state->renderedEpoch;
        if (state->presentation) {
            frame.hasPresentation = true;
            frame.mode = state->presentation->viewMode;
        }
        if (state->camera) {
            frame.hasCamera = true;
            frame.camera = *state->camera;
        }
    };
    const auto getPeerFrameSame = [&](
        const PeerFrame& left, const PeerFrame& right) {
        return left.hasState && right.hasState
            && left.available == right.available
            && left.hasPresentation && right.hasPresentation
            && left.mode == right.mode
            && left.hasCamera && right.hasCamera
            && getCameraEqual(left.camera, right.camera)
            && left.presentationRevision == right.presentationRevision;
    };
    const auto sendCommittedFrame = [&]() {
        const auto previous = committedEpoch;
        const auto deadline = std::chrono::steady_clock::now()
            + std::chrono::seconds(5);
        while (committedEpoch == previous
            && std::chrono::steady_clock::now() < deadline) {
            if (const auto mainPort = views.GetFeaturePort(mainView.id)) {
                (void)mainPort->SetRenderNeeded();
            }
            if (const auto peerPort = views.GetFeaturePort(peerView.id)) {
                (void)peerPort->SetRenderNeeded();
            }
            if (!SendFrame(views, committedEpoch)) return false;
            if (committedEpoch != previous) return true;
            std::this_thread::yield();
        }
        return committedEpoch != previous;
    };

    const auto endpoints = views.BuildEndpoints();
    const auto findRenderer = [](
        const std::vector<HostRenderViewEndpoint>& endpoints,
        const std::string& id) -> vtkRenderer* {
        const auto found = std::find_if(
            endpoints.begin(), endpoints.end(),
            [&id](const HostRenderViewEndpoint& current) {
                return current.id == id;
            });
        return found != endpoints.end() ? found->renderer : nullptr;
    };
    const vtkRenderer* peerRendererBefore =
        findRenderer(endpoints, peerView.id);
    const auto getVolumesReady = [&endpoints]() {
        return std::all_of(
            endpoints.begin(), endpoints.end(),
            [](const HostRenderViewEndpoint& current) {
                auto* props = current.renderer
                    ? current.renderer->GetViewProps() : nullptr;
                if (!props) return false;
                props->InitTraversal();
                while (auto* prop = props->GetNextProp()) {
                    auto* volume = vtkVolume::SafeDownCast(prop);
                    auto* mapper = volume
                        ? vtkGPUVolumeRayCastMapper::SafeDownCast(
                            volume->GetMapper())
                        : nullptr;
                    if (mapper && mapper->GetInput()) return true;
                }
                return false;
            });
    };
    const auto readyDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(5);
    while (!getVolumesReady()
        && std::chrono::steady_clock::now() < readyDeadline) {
        if (!sendCommittedFrame()) return fail("volume-ready");
        std::this_thread::yield();
    }
    if (!getVolumesReady()) return fail("volume-ready");

    int stableFrames = 0;
    std::optional<PeerFrame> stableFrame;
    std::optional<HostCameraState> stableLive;
    const auto stableDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(5);
    while (stableFrames < 2
        && std::chrono::steady_clock::now() < stableDeadline) {
        if (!sendCommittedFrame()) return fail("stable-commit");
        const auto peerState = views.GetSceneViewState(peerTarget);
        PeerFrame frame;
        readPeerFrame(peerState, frame);
        auto* peerLive = findCamera(endpoints, peerView.id, true);
        const bool isAttributable = frame.hasState
            && frame.sceneEpoch == committedEpoch;
        const bool isLiveAligned = frame.hasCamera && peerLive
            && getCameraEqual(frame.camera, getLiveCameraState(peerLive));
        const bool isSameAsPrevious = stableFrame && stableLive && peerLive
            && getPeerFrameSame(*stableFrame, frame)
            && getCameraEqual(*stableLive, getLiveCameraState(peerLive));
        stableFrames = isAttributable && isLiveAligned
            ? (isSameAsPrevious ? stableFrames + 1 : 1) : 0;
        stableFrame = frame;
        stableLive = peerLive
            ? std::optional<HostCameraState>(getLiveCameraState(peerLive))
            : std::nullopt;
        std::this_thread::yield();
    }
    if (stableFrames < 2 || !stableFrame || !stableLive) {
        return fail("stable-two-frames");
    }
    const PeerFrame peerBefore = *stableFrame;
    const HostCameraState peerBeforeLive = *stableLive;
    if (!peerBefore.hasCamera || !peerBefore.hasPresentation) {
        return fail("stable-missing");
    }

    auto replacementWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto replacementInteractor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    replacementWindow->SetInteractor(replacementInteractor);
    replacementInteractor->SetRenderWindow(replacementWindow);
    if (!views.SetViewWindow(mainView.id, replacementWindow)) {
        return fail("setviewwindow");
    }
    PeerFrame preframe;
    readPeerFrame(views.GetSceneViewState(peerTarget), preframe);
    const auto preframeEndpoints = views.BuildEndpoints();
    const vtkRenderer* preframePeerRenderer =
        findRenderer(preframeEndpoints, peerView.id);
    auto* peerLivePreframe =
        findCamera(preframeEndpoints, peerView.id, true);
    const bool preframeRendererPresent =
        preframePeerRenderer != nullptr;
    const bool preframeRendererSame =
        preframeRendererPresent
        && preframePeerRenderer == peerRendererBefore;
    const bool preframeLiveEqual = peerLivePreframe
        && getCameraEqual(peerBeforeLive,
            getLiveCameraState(peerLivePreframe));
    const bool preframeSnapshotRecordedEqual = preframe.hasCamera
        && getCameraEqual(peerBefore.camera, preframe.camera);
    std::cout << "SCENE_CAMERA_CONTROLLED2 preframe"
              << " sync_live_equal=" << (preframeLiveEqual ? 1 : 0)
              << " snapshot_stale=1"
              << " snapshot_present=" << (preframe.hasCamera ? 1 : 0)
              << " snapshot_equal_recorded="
              << (preframeSnapshotRecordedEqual ? 1 : 0)
              << " renderer_present="
              << (preframeRendererPresent ? 1 : 0)
              << " renderer_same="
              << (preframeRendererSame ? 1 : 0)
              << " snapshot_scene_epoch=" << preframe.sceneEpoch
              << " committed_epoch=" << committedEpoch << '\n';
    if (!preframeLiveEqual) return fail("preframe-live");

    const auto rebindEpochBefore = committedEpoch;
    if (!sendCommittedFrame()) return fail("rebind-commit");
    if (committedEpoch == rebindEpochBefore) {
        return fail("rebind-epoch");
    }
    const auto rebindEpochAfter = committedEpoch;
    PeerFrame postcommit;
    readPeerFrame(views.GetSceneViewState(peerTarget), postcommit);
    const auto postEndpoints = views.BuildEndpoints();
    const vtkRenderer* postPeerRenderer =
        findRenderer(postEndpoints, peerView.id);
    auto* peerLivePost = findCamera(postEndpoints, peerView.id, true);
    const bool postRendererPresent = postPeerRenderer != nullptr;
    const bool postRendererSame = postRendererPresent
        && postPeerRenderer == peerRendererBefore;
    const bool postAttributable = postcommit.hasState
        && postcommit.sceneEpoch == committedEpoch;
    const bool postSnapshotPresent = postcommit.hasCamera;
    const bool postLivePresent = peerLivePost != nullptr;
    const bool postSnapshotEqual = postSnapshotPresent
        && getCameraEqual(peerBefore.camera, postcommit.camera);
    const bool postLiveEqual = postLivePresent
        && getCameraEqual(peerBeforeLive,
            getLiveCameraState(peerLivePost));
    const bool postRevisionEqual = postcommit.hasState
        && postcommit.presentationRevision
            == peerBefore.presentationRevision;
    const bool postModeEqual = postcommit.hasPresentation
        && peerBefore.hasPresentation
        && postcommit.mode == peerBefore.mode;
    const bool postAvailableEqual = postcommit.hasState
        && postcommit.available == peerBefore.available;
    std::cout << "SCENE_CAMERA_CONTROLLED2 postcommit"
              << " attributable=" << (postAttributable ? 1 : 0)
              << " snapshot_present=" << (postSnapshotPresent ? 1 : 0)
              << " snapshot_equal=" << (postSnapshotEqual ? 1 : 0)
              << " live_present=" << (postLivePresent ? 1 : 0)
              << " live_equal=" << (postLiveEqual ? 1 : 0)
              << " renderer_present=" << (postRendererPresent ? 1 : 0)
              << " renderer_same=" << (postRendererSame ? 1 : 0)
              << " revision_equal=" << (postRevisionEqual ? 1 : 0)
              << " mode_equal=" << (postModeEqual ? 1 : 0)
              << " available_equal=" << (postAvailableEqual ? 1 : 0)
              << " rebind_epoch=" << rebindEpochBefore
              << "->" << rebindEpochAfter << '\n';
    if (!postAttributable) return fail("postcommit-attribution");
    if (!postSnapshotPresent) return fail("postcommit-snapshot-missing");
    if (!postLivePresent) return fail("postcommit-live-missing");
    if (!postSnapshotEqual) return fail("postcommit-snapshot");
    if (!postLiveEqual) return fail("postcommit-live");
    if (!postRevisionEqual) return fail("postcommit-revision");
    if (!postModeEqual) return fail("postcommit-mode");
    if (!postAvailableEqual) return fail("postcommit-available");

    const auto directory = views.GetViewDirectory().lock();
    if (!directory) return fail("directory");
    const auto route = directory->GetViewRoute(peerTarget);
    const auto peerPort = route ? route->view.lock() : nullptr;
    if (!peerPort) return fail("peer-port");
    const AppViewState beforeApp = peerPort->GetViewState();
    AppViewUpdate update;
    update.mode = VizMode::IsoSurface;
    if (!peerPort->SendViewUpdate(update)) return fail("send-update");
    const AppViewState targetApp = peerPort->GetViewState();
    std::cout << "SCENE_CAMERA_CONTROLLED2 update-target"
              << " mode=" << static_cast<int>(targetApp.mode)
              << " pending=" << (targetApp.isPresentationPending ? 1 : 0)
              << " failed=" << (targetApp.hasPresentationFailed ? 1 : 0)
              << " app_revision=" << beforeApp.revision
              << "->" << targetApp.revision << '\n';

    bool isComplete = false;
    AppViewState afterApp = targetApp;
    PeerFrame afterFrame;
    const auto updateDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(5);
    while (!isComplete
        && std::chrono::steady_clock::now() < updateDeadline) {
        if (!sendCommittedFrame()) return fail("update-commit");
        afterApp = peerPort->GetViewState();
        readPeerFrame(views.GetSceneViewState(peerTarget), afterFrame);
        const bool isAttributable = afterFrame.hasState
            && afterFrame.sceneEpoch == committedEpoch;
        isComplete = isAttributable
            && afterApp.mode == VizMode::IsoSurface
            && afterFrame.hasPresentation
            && afterFrame.mode == HostRenderMode::IsoSurface
            && !afterApp.isPresentationPending
            && !afterApp.hasPresentationFailed;
        std::this_thread::yield();
    }
    if (!isComplete) return fail("update-complete");
    const auto updateEndpoints = views.BuildEndpoints();
    const vtkRenderer* updatePeerRenderer =
        findRenderer(updateEndpoints, peerView.id);
    auto* peerLiveAfter = findCamera(updateEndpoints, peerView.id, true);
    const bool isUpdateRendererPresent = updatePeerRenderer != nullptr;
    const bool isUpdateRendererSame = isUpdateRendererPresent
        && updatePeerRenderer == peerRendererBefore;
    const bool isSnapshotRevisionChanged = afterFrame.hasState
        && afterFrame.presentationRevision
            != peerBefore.presentationRevision;
    const bool isAppRevisionChanged =
        afterApp.revision != beforeApp.revision;
    const bool isSnapshotCameraPresent = afterFrame.hasCamera;
    const bool isSnapshotCameraChanged = isSnapshotCameraPresent
        && !getCameraEqual(peerBefore.camera, afterFrame.camera);
    const bool isLiveAfterPresent = peerLiveAfter != nullptr;
    const bool isLiveAfterEqualBaseline = isLiveAfterPresent
        && getCameraEqual(peerBeforeLive,
            getLiveCameraState(peerLiveAfter));
    std::cout << "SCENE_CAMERA_CONTROLLED2 update-observe"
              << " mode_snapshot=" << static_cast<int>(afterFrame.mode)
              << " mode_app=" << static_cast<int>(afterApp.mode)
              << " pending_after="
              << (afterApp.isPresentationPending ? 1 : 0)
              << " failed_after="
              << (afterApp.hasPresentationFailed ? 1 : 0)
              << " attributable=1"
              << " snapshot_revision_changed="
              << (afterFrame.hasState
                  ? (isSnapshotRevisionChanged ? "1" : "0") : "absent")
              << " app_revision=" << beforeApp.revision
              << "->" << afterApp.revision
              << " app_revision_changed="
              << (isAppRevisionChanged ? 1 : 0)
              << " camera_present="
              << (isSnapshotCameraPresent ? 1 : 0)
              << " camera_changed="
              << (isSnapshotCameraPresent
                  ? (isSnapshotCameraChanged ? "1" : "0") : "null")
              << " live_present=" << (isLiveAfterPresent ? 1 : 0)
              << " live_equal_baseline="
              << (isLiveAfterEqualBaseline ? 1 : 0)
              << " renderer_present="
              << (isUpdateRendererPresent ? 1 : 0)
              << " renderer_same="
              << (isUpdateRendererSame ? 1 : 0)
              << " committed_epoch=" << committedEpoch << '\n';

    if (!views.SetInputsEnabled(false)) return fail("stop-inputs");
    bool isLeaseStopped = false;
    const auto leaseDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(5);
    do {
        isLeaseStopped = views.StopLease();
        if (isLeaseStopped) break;
        views.SendFrameCompletions();
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < leaseDeadline);
    if (!isLeaseStopped) return fail("lease");
    std::cout << "SCENE_CAMERA_CONTROLLED2 SEQUENCE_OK"
              << " independent_positive_control=1"
              << " stable_two_committed_frames=1"
              << " preframe_sync_live_equal=1"
              << " postcommit_snapshot_equal=1"
              << " postcommit_live_equal=1"
              << " postcommit_revision_equal=1"
              << " postcommit_mode_equal=1"
              << " update_complete=1"
              << " snapshot_revision_changed="
              << (afterFrame.hasState
                  ? (isSnapshotRevisionChanged ? "1" : "0") : "absent")
              << " app_revision_changed="
              << (isAppRevisionChanged ? 1 : 0)
              << " camera_present="
              << (isSnapshotCameraPresent ? 1 : 0)
              << " camera_changed="
              << (isSnapshotCameraPresent
                  ? (isSnapshotCameraChanged ? "1" : "0") : "null")
              << " live_equal_baseline="
              << (isLiveAfterEqualBaseline ? 1 : 0)
              << '\n';
    return true;
}

bool BuildStyleDestroyTest()
{
    HostCoreServices core;
    core.sharedDataMgr =
        std::make_shared<RawVolumeDataManager>();
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState =
        std::make_shared<SharedInteractionState>(
            core.sharedStateBroadcaster);
    vtkSmartPointer<vtkInteractorStyle> destroyedStyle;
    {
        auto renderWindow =
            vtkSmartPointer<RenderProbeWindow>::New();
        auto interactor =
            vtkSmartPointer<RenderProbeInteractor>::New();
        renderWindow->SetInteractor(interactor);
        interactor->SetRenderWindow(renderWindow);
        HostRenderViewConfig view;
        view.id = "style-destroy-probe";
        view.role = HostRenderViewRole::Primary3D;
        view.window.viewInit.viewMode =
            HostRenderMode::Volume;
        view.renderWindow = renderWindow;
        HostViewRuntimeRegistry views;
        if (!views.Build(core, { view })
            || !views.SetInteractorsReady()
            || !views.SetInputsEnabled(true)
            || views.BuildEndpoints().empty()) {
            return false;
        }
        destroyedStyle = vtkInteractorStyle::SafeDownCast(
            interactor->GetInteractorStyle());
        if (!destroyedStyle) {
            return false;
        }
        destroyedStyle->InvokeEvent(
            vtkCommand::StartInteractionEvent);
        if (!core.sharedState->GetIsInteracting()) {
            return false;
        }
    }

    // context 析构必须释放 source，并从被外部保留的旧 style 上卸载 callback。
    if (core.sharedState->GetIsInteracting()) {
        return false;
    }
    destroyedStyle->InvokeEvent(
        vtkCommand::StartInteractionEvent);
    destroyedStyle->InvokeEvent(
        vtkCommand::EndInteractionEvent);
    return !core.sharedState->GetIsInteracting();
}

bool BuildLeaseRetryTest()
{
    HostCoreServices core;
    core.sharedDataMgr =
        std::make_shared<RawVolumeDataManager>();
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState =
        std::make_shared<SharedInteractionState>(
            core.sharedStateBroadcaster);

    auto renderWindow =
        vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor =
        vtkSmartPointer<RenderProbeInteractor>::New();
    renderWindow->SetInteractor(interactor);
    interactor->SetRenderWindow(renderWindow);

    HostRenderViewConfig view;
    view.id = "lease-retry-probe";
    view.role = HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode = HostRenderMode::Volume;
    view.renderWindow = renderWindow;
    HostViewRuntimeRegistry views;
    if (!views.Build(core, { view })
        || !views.SetInteractorsReady()
        || !views.SetInputsEnabled(true)) {
        return false;
    }

    const int timerId = interactor->GetCreatedTimerId();
    if (timerId == 0) {
        return false;
    }
    const bool isTimerRemoved =
        interactor->DestroyTimer(timerId) != 0;
    const bool isFirstRejected = isTimerRemoved
        && !views.StopLease();
    const bool isRuntimeRetained =
        views.BuildEndpoints().size() == 1;
    auto* style = vtkInteractorStyle::SafeDownCast(
        interactor->GetInteractorStyle());
    if (style) {
        style->InvokeEvent(vtkCommand::StartInteractionEvent);
    }
    const bool isInputClosed = style
        && !core.sharedState->GetIsInteracting();
    if (style) {
        style->InvokeEvent(vtkCommand::EndInteractionEvent);
    }
    const bool isRetryAccepted = views.StopLease();
    const bool isIdempotent = views.StopLease();
    std::cout
        << "DIAG_LEASE_RETRY: first=" << isFirstRejected
        << " retained=" << isRuntimeRetained
        << " input_closed=" << isInputClosed
        << " retry=" << isRetryAccepted
        << " empty=" << views.BuildEndpoints().empty()
        << '\n';
    return isFirstRejected
        && isRuntimeRetained
        && isInputClosed
        && isRetryAccepted
        && isIdempotent
        && views.BuildEndpoints().empty();
}

bool BuildDefaultRenderTest()
{
    auto renderWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
    renderWindow->SetInteractor(interactor);
    interactor->SetRenderWindow(renderWindow);
    const std::size_t renderCount = renderWindow->GetRenderCount();

    HostRenderViewConfig view;
    view.id = "render-probe";
    view.role = HostRenderViewRole::Primary3D;
    view.renderWindow = renderWindow;

    HostSessionConfig config;
    config.renderViews.push_back(std::move(view));
    VtkAppHostSession session(std::move(config));
    if (!session.BuildSession()
        || renderWindow->GetRenderCount() != renderCount) {
        return false;
    }
    interactor->Initialize();
    HostTimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView = {
        "render-probe", false, HostRenderViewRole::Primary3D
    };
    if (!session.AttachTimer(timer) || !session.Start()) {
        return false;
    }
    const std::size_t startedRenderCount =
        renderWindow->GetRenderCount();

    HostVolumeTransferFunction function;
    function.colorNodes = {
        { 0.0, 0.75, 0.75, 0.75 },
        { 1.0, 0.75, 0.75, 0.75 }
    };
    function.opacityNodes = {
        { 0.0, 0.0 },
        { 1.0, 1.0 }
    };
    HostViewSetRequest firstRequest;
    firstRequest.targetView.viewId = "render-probe";
    firstRequest.mode = HostRenderMode::Volume;
    firstRequest.volumeTransferFunction = function;
    if (!(session.SendRequest(std::move(firstRequest)).status == HostAdmissionStatus::Accepted)) {
        return false;
    }
    (void)SendTimer(interactor);
    if (renderWindow->GetRenderCount() != startedRenderCount + 1) {
        return false;
    }

    HostViewSetRequest sameRequest;
    sameRequest.targetView.viewId = "render-probe";
    sameRequest.volumeTransferFunction = function;
    if (!(session.SendRequest(std::move(sameRequest)).status == HostAdmissionStatus::Accepted)) {
        return false;
    }
    const std::size_t changedRenderCount =
        renderWindow->GetRenderCount();
    (void)SendTimer(interactor);
    (void)SendTimer(interactor);
    return renderWindow->GetRenderCount() == changedRenderCount;
}

bool BuildZoomRenderTest()
{
    auto renderWindow = vtkSmartPointer<RenderProbeWindow>::New();
    auto interactor = vtkSmartPointer<RenderProbeInteractor>::New();
    renderWindow->SetInteractor(interactor);
    interactor->SetRenderWindow(renderWindow);

    HostRenderViewConfig view;
    view.id = "zoom-probe";
    view.role = HostRenderViewRole::TopDownSlice;
    view.window.viewInit.viewMode = HostRenderMode::SliceTopDown;
    view.renderWindow = renderWindow;

    HostSessionConfig config;
    config.renderViews.push_back(std::move(view));
    VtkAppHostSession session(std::move(config));
    if (!session.BuildSession()) {
        return false;
    }
    interactor->Initialize();
    HostTimerConfig timer;
    timer.isTimerEnabled = true;
    timer.targetView = {
        "zoom-probe", false, HostRenderViewRole::TopDownSlice
    };
    if (!session.AttachTimer(timer) || !session.Start()) {
        return false;
    }
    const auto* endpoint =
        session.GetRenderViewEndpoint("zoom-probe");
    if (!endpoint || !endpoint->renderer || !endpoint->interactor
        || !endpoint->renderer->GetActiveCamera()) {
        return false;
    }

    // Start 已完成并领取首帧 dirty，后续只观察右键缩放的 render 来源。
    const std::size_t renderCount = renderWindow->GetRenderCount();
    auto* camera = endpoint->renderer->GetActiveCamera();
    // 此夹具尚未加载切片数据，显式设置要验证的平行投影路径。
    camera->SetParallelProjection(true);
    const double startScale = camera->GetParallelScale();
    endpoint->interactor->SetEventPosition(100, 100);
    endpoint->interactor->InvokeEvent(
        vtkCommand::RightButtonPressEvent);
    constexpr int moveCount = 100;
    for (int index = 1; index <= moveCount; ++index) {
        endpoint->interactor->SetEventPosition(100, 100 + index);
        endpoint->interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
    }
    endpoint->interactor->InvokeEvent(
        vtkCommand::RightButtonReleaseEvent);

    const double expectedScale =
        startScale * std::pow(1.01, moveCount);
    const bool isCameraUpdated =
        std::abs(camera->GetParallelScale() - expectedScale)
            < 1e-9;
    const std::size_t directRenderCount =
        renderWindow->GetRenderCount() - renderCount;
    const bool hasNoDirectRender =
        directRenderCount == 0;
    (void)SendTimer(endpoint->interactor);
    const bool hasOneTimerRender =
        renderWindow->GetRenderCount() == renderCount + 1;
    (void)SendTimer(endpoint->interactor);
    std::cout
        << "DIAG: zoom moves=" << moveCount
        << " direct_renders=" << directRenderCount
        << " camera_ok=" << isCameraUpdated
        << " timer_once=" << hasOneTimerRender
        << '\n';
    return isCameraUpdated
        && hasNoDirectRender
        && hasOneTimerRender
        && renderWindow->GetRenderCount() == renderCount + 1;
}

class SessionFixture final {
public:
    bool BuildWindow()
    {
        if (m_widget || m_renderWindow) {
            return false;
        }

        m_widget = std::make_unique<QVTKOpenGLNativeWidget>();
        m_widget->setWindowTitle(QStringLiteral("MVVCVTK Qt Host Session Smoke"));
        m_renderWindow = vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New();
        if (!AttachRenderStats()) {
            return false;
        }
        m_errorCallback = vtkSmartPointer<vtkCallbackCommand>::New();
        m_errorCallback->SetClientData(this);
        m_errorCallback->SetCallback(&SessionFixture::OnVtkError);
        m_errorTag = m_renderWindow->AddObserver(
            vtkCommand::ErrorEvent, m_errorCallback);
        if (m_errorTag == 0) {
            DetachRenderStats();
            return false;
        }
        m_widget->setRenderWindow(m_renderWindow);
        m_widget->resize(640, 480);
        m_widget->show();
        return true;
    }

    bool StartHost()
    {
        if (!m_widget || !m_renderWindow || m_session) {
            return false;
        }

        HostRenderViewConfig view;
        view.id = "primary-3d";
        view.role = HostRenderViewRole::Primary3D;
        view.window.title = "Qt Host Session Smoke";
        view.window.width = 640;
        view.window.height = 480;
        view.window.viewInit.viewMode = HostRenderMode::CompositeIsoSurface;
        view.window.viewInit.background = { 0.08, 0.12, 0.16 };
        view.window.viewInit.hasBackground = true;
        view.renderWindow = m_renderWindow;

        HostSessionConfig config;
        config.renderViews.push_back(std::move(view));

        m_session = std::make_unique<VtkAppHostSession>(std::move(config));
        const std::size_t renderStartCount = m_renderStartCount;
        const bool isBuilt = m_session->BuildSession();
        HostTimerConfig timer;
        timer.isTimerEnabled = true;
        timer.targetView = { "primary-3d", false, HostRenderViewRole::Primary3D };
        const bool isTimerAttached = m_session->AttachTimer(timer);
        const bool hasNoRenderBeforeStart =
            m_renderStartCount == renderStartCount;
        m_widget->makeCurrent();
        if (auto* context = QOpenGLContext::currentContext()) {
            auto* functions = context->functions();
            while (functions
                && functions->glGetError() != GL_NO_ERROR) {
            }
        }
        const bool isStarted = isTimerAttached && m_session->Start();
        m_widget->doneCurrent();
        const bool hasInitialRender =
            m_renderStartCount != renderStartCount;

        const auto& endpoints = m_session->GetRenderViewEndpoints();
        const auto* endpoint = m_session->GetRenderViewEndpoint("primary-3d");
        const auto* primaryEndpoint = m_session->GetPrimaryEndpoint();
        if (m_vtkErrorCount > 0) {
            std::cerr
                << "FAIL: VTK ErrorEvent during BuildSession"
                << " count=" << m_vtkErrorCount;
            if (!m_vtkErrorText.empty()) {
                std::cerr << " message=" << m_vtkErrorText;
            }
            std::cerr << '\n';
        }
        const bool hasRenderStats =
            m_renderStartCount == m_renderEndCount
            && m_renderStarts.empty()
            && !m_renderTimesMs.empty();
        std::cout
            << "DIAG: render samples=" << m_renderTimesMs.size()
            << " p50_ms=" << GetRenderTimeMs(0.50)
            << " p95_ms=" << GetRenderTimeMs(0.95)
            << " max_ms=" << GetRenderTimeMs(1.00)
            << '\n';
        return isBuilt && isTimerAttached && isStarted
            && hasNoRenderBeforeStart && hasInitialRender
            && m_vtkErrorCount == 0
            && hasRenderStats
            && endpoints.size() == 1
            && endpoint != nullptr
            && primaryEndpoint == endpoint
            && endpoint->role == HostRenderViewRole::Primary3D
            && endpoint->renderer != nullptr
            && endpoint->interactor != nullptr
            && endpoint->renderWindow == m_renderWindow.Get()
            && m_widget->renderWindow() == m_renderWindow.Get();
    }

    bool GetBlendVisualValid()
    {
        if (!m_session) {
            return false;
        }
        const auto* endpoint =
            m_session->GetRenderViewEndpoint("primary-3d");
        if (!endpoint || !endpoint->renderer
            || !endpoint->renderWindow) {
            return false;
        }

        constexpr int sideLength = 32;
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(
            sideLength, sideLength, sideLength);
        image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
        auto* scalars =
            static_cast<unsigned char*>(image->GetScalarPointer());
        if (!scalars) {
            return false;
        }
        for (int z = 0; z < sideLength; ++z) {
            for (int y = 0; y < sideLength; ++y) {
                for (int x = 0; x < sideLength; ++x) {
                    const double dx =
                        x - (sideLength - 1) * 0.5;
                    const double dy =
                        y - (sideLength - 1) * 0.5;
                    const double dz =
                        z - (sideLength - 1) * 0.5;
                    const double radius =
                        std::sqrt(dx * dx + dy * dy + dz * dz);
                    const vtkIdType index =
                        x + sideLength
                            * (y + sideLength * z);
                    scalars[index] = radius < 13.0
                        ? static_cast<unsigned char>(
                            std::max(1.0, 255.0 - radius * 16.0))
                        : 0;
                }
            }
        }
        image->Modified();

        auto mapper =
            vtkSmartPointer<vtkGPUVolumeRayCastMapper>::New();
        mapper->SetInputData(image);
        mapper->AutoAdjustSampleDistancesOff();
        mapper->SetSampleDistance(0.5);
        mapper->SetImageSampleDistance(1.0);
        mapper->UseJitteringOff();
        auto color =
            vtkSmartPointer<vtkColorTransferFunction>::New();
        color->AddRGBPoint(0.0, 0.0, 0.0, 0.0);
        color->AddRGBPoint(255.0, 0.75, 0.75, 0.75);
        auto opacity =
            vtkSmartPointer<vtkPiecewiseFunction>::New();
        opacity->AddPoint(0.0, 0.0);
        opacity->AddPoint(255.0, 0.85);
        auto property =
            vtkSmartPointer<vtkVolumeProperty>::New();
        property->SetColor(color);
        property->SetScalarOpacity(opacity);
        property->ShadeOff();
        property->SetInterpolationTypeToLinear();
        auto volume = vtkSmartPointer<vtkVolume>::New();
        volume->SetMapper(mapper);
        volume->SetProperty(property);

        vtkSmartPointer<vtkRenderer> renderer =
            endpoint->renderer;
        vtkNew<vtkCamera> cameraSnapshot;
        cameraSnapshot->DeepCopy(
            renderer->GetActiveCamera());
        const int multiSamples =
            endpoint->renderWindow->GetMultiSamples();
        renderer->AddVolume(volume);
        renderer->ResetCamera();
        endpoint->renderWindow->SetMultiSamples(0);
        constexpr int warmupCount = 3;
        for (int index = 0; index < warmupCount; ++index) {
            endpoint->renderWindow->Render();
        }

        const auto getPixels = [&]() {
            endpoint->renderWindow->Render();
            vtkNew<vtkWindowToImageFilter> capture;
            capture->SetInput(endpoint->renderWindow);
            capture->SetInputBufferTypeToRGB();
            capture->ReadFrontBufferOff();
            capture->ShouldRerenderOff();
            capture->Update();
            auto* output = capture->GetOutput();
            auto* pixels = output
                ? static_cast<unsigned char*>(
                    output->GetScalarPointer())
                : nullptr;
            const vtkIdType valueCount = output
                ? output->GetNumberOfPoints()
                    * output->GetNumberOfScalarComponents()
                : 0;
            return pixels && valueCount > 0
                ? std::vector<unsigned char>(
                    pixels, pixels + valueCount)
                : std::vector<unsigned char>{};
        };

        const int defaultBlend = mapper->GetBlendMode();
        const vtkMTimeType defaultMTime = mapper->GetMTime();
        const auto defaultPixels = getPixels();
        mapper->SetBlendModeToComposite();
        const vtkMTimeType explicitMTime = mapper->GetMTime();
        const auto explicitPixels = getPixels();
        mapper->SetBlendModeToComposite();
        const vtkMTimeType repeatMTime = mapper->GetMTime();
        const auto repeatPixels = getPixels();
        renderer->RemoveVolume(volume);
        renderer->GetActiveCamera()->DeepCopy(
            cameraSnapshot);
        endpoint->renderWindow->SetMultiSamples(
            multiSamples);

        const unsigned char maxSignal =
            defaultPixels.empty()
            ? 0
            : *std::max_element(
                defaultPixels.begin(),
                defaultPixels.end());
        const auto getMaxDiff = [](
            const std::vector<unsigned char>& left,
            const std::vector<unsigned char>& right) {
            if (left.size() != right.size()) {
                return 255;
            }
            int maxDiff = 0;
            for (std::size_t index = 0;
                index < left.size();
                ++index) {
                maxDiff = std::max(
                    maxDiff,
                    std::abs(
                        static_cast<int>(left[index])
                        - static_cast<int>(right[index])));
            }
            return maxDiff;
        };
        const int explicitDiff =
            getMaxDiff(defaultPixels, explicitPixels);
        const int repeatDiff =
            getMaxDiff(explicitPixels, repeatPixels);
        const bool hasSignal = maxSignal > 64;
        const bool isVisualEqual =
            !defaultPixels.empty()
            && explicitDiff <= 1
            && repeatDiff <= 1;
        const bool isBlendStable =
            defaultBlend == vtkVolumeMapper::COMPOSITE_BLEND
            && mapper->GetBlendMode()
                == vtkVolumeMapper::COMPOSITE_BLEND
            && defaultMTime == explicitMTime
            && explicitMTime == repeatMTime;
        std::cout
            << "DIAG_BLEND: default=" << defaultBlend
            << " pixels=" << defaultPixels.size()
            << " signal=" << hasSignal
            << " explicit_max_diff=" << explicitDiff
            << " repeat_max_diff=" << repeatDiff
            << " mtime_stable=" << isBlendStable
            << '\n';
        return hasSignal && isVisualEqual && isBlendStable;
    }

    bool StopHost()
    {
        m_session.reset();
        if (m_widget) {
            m_widget->setRenderWindow(
                static_cast<vtkGenericOpenGLRenderWindow*>(nullptr));
        }
        if (m_renderWindow && m_errorTag != 0) {
            m_renderWindow->RemoveObserver(m_errorTag);
        }
        m_errorTag = 0;
        if (m_errorCallback) {
            m_errorCallback->SetClientData(nullptr);
        }
        DetachRenderStats();
        m_renderWindow = nullptr;
        return true;
    }

    bool StartVolumeBench(int sampleCount)
    {
        if (!m_session || sampleCount < 1) {
            return false;
        }
        const auto* endpoint =
            m_session->GetRenderViewEndpoint("primary-3d");
        if (!endpoint || !endpoint->renderer
            || !endpoint->renderWindow) {
            return false;
        }

        auto image = vtkSmartPointer<vtkImageData>::New();
        constexpr int sideLength = 128;
        image->SetDimensions(sideLength, sideLength, sideLength);
        image->SetSpacing(1.0, 1.0, 1.0);
        image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
        auto* scalars =
            static_cast<unsigned char*>(image->GetScalarPointer());
        if (!scalars) {
            return false;
        }
        const vtkIdType voxelCount = image->GetNumberOfPoints();
        for (vtkIdType index = 0; index < voxelCount; ++index) {
            scalars[index] = static_cast<unsigned char>(index % 256);
        }
        image->Modified();

        HostReloadRequest reload;
        reload.voxels.resize(
            static_cast<std::size_t>(voxelCount));
        for (vtkIdType index = 0;
            index < voxelCount;
            ++index) {
            reload.voxels[
                static_cast<std::size_t>(index)] =
                    static_cast<float>(scalars[index]);
        }
        reload.geometry.dimensions = {
            sideLength, sideLength, sideLength
        };
        reload.geometry.spacing = {
            1.0f, 1.0f, 1.0f
        };
        reload.geometry.origin = {
            0.0f, 0.0f, 0.0f
        };
        reload.metadata = GetSessionSmokeMetadata();
        bool isReloadComplete = false;
        bool isReloadSucceeded = false;
        if (!(m_session->SendRequest(
                std::move(reload),
                [&isReloadComplete,
                    &isReloadSucceeded](HostResult hostResultIsSucceeded) { const bool isSucceeded = hostResultIsSucceeded.isSucceeded;
                    isReloadSucceeded = isSucceeded;
                    isReloadComplete = true;
                }).status == HostAdmissionStatus::Accepted)) {
            return false;
        }
        constexpr int reloadPollCount = 1000;
        for (int poll = 0;
            !isReloadComplete && poll < reloadPollCount;
            ++poll) {
            (void)SendTimer(endpoint->interactor);
            endpoint->renderWindow->Render();
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(
                std::chrono::milliseconds(1));
        }
        if (!isReloadComplete || !isReloadSucceeded) {
            return false;
        }

        VolumeStrategy strategy;
        strategy.SetInputData(image);
        RenderParams params;
        params.scalarRange[0] = 0.0;
        params.scalarRange[1] = 255.0;
        VolumeTransferFunction currentFunction;
        currentFunction.colorNodes = {
            { 0.00, 0.00, 0.00, 0.00 },
            { 89.25, 0.75, 0.75, 0.75 },
            { 153.0, 0.85, 0.85, 0.85 },
            { 255.0, 0.95, 0.95, 0.95 }
        };
        currentFunction.opacityNodes = {
            { 0.00, 0.0 },
            { 89.25, 0.0 },
            { 153.0, 0.6 },
            { 255.0, 1.0 }
        };
        VolumeTransferFunction grayFunction;
        grayFunction.colorNodes = {
            { 0.0, 0.75, 0.75, 0.75 },
            { 127.5, 0.75, 0.75, 0.75 },
            { 255.0, 0.75, 0.75, 0.75 }
        };
        grayFunction.opacityNodes = {
            { 0.0, 0.0 },
            { 127.5, 0.1 },
            { 255.0, 0.8 }
        };
        params.volumeTransferFunction = grayFunction;
        strategy.SetVisualState(params, UpdateFlags::VolumeTransfer);
        vtkSmartPointer<vtkRenderer> renderer = endpoint->renderer;
        strategy.AttachRenderer(renderer);
        renderer->ResetCamera();
        auto* volume = vtkVolume::SafeDownCast(
            strategy.GetMainProp());
        auto* mapper = volume
            ? vtkGPUVolumeRayCastMapper::SafeDownCast(
                volume->GetMapper())
            : nullptr;
        if (!mapper || !volume->GetProperty()) {
            strategy.DetachRenderer(renderer);
            return false;
        }
        TimerProbePort timerProbe;
        TimeUpdateHandler timerHandler(
            &timerProbe, endpoint->renderWindow);
        InteractionEvent timerEvent;
        timerEvent.eventKind = InteractionEventKind::Timer;

        const auto startSamples =
            [&](const char* caseName,
                bool isMaskExpected = false,
                bool isDenoiseExpected = false) {
            if (!ResetRenderStats()) {
                return false;
            }
            constexpr int warmupCount = 3;
            for (int index = 0; index < warmupCount; ++index) {
                endpoint->renderWindow->Render();
            }
            const bool isWarmupValid =
                m_renderTimesMs.size()
                    == static_cast<std::size_t>(warmupCount)
                && m_renderStartCount == m_renderEndCount
                && m_renderStarts.empty();
            const double warmupMaxMs = GetRenderTimeMs(1.00);
            if (!ResetRenderStats()) {
                return false;
            }
            for (int index = 0; index < sampleCount; ++index) {
                endpoint->renderWindow->Render();
            }

            const bool isSampleValid =
                m_renderTimesMs.size()
                    == static_cast<std::size_t>(sampleCount)
                && m_renderStartCount == m_renderEndCount
                && m_renderStarts.empty();
            auto* property = volume->GetProperty();
            auto* color = property
                ? property->GetRGBTransferFunction()
                : nullptr;
            auto* opacity = property
                ? property->GetScalarOpacity()
                : nullptr;
            const bool hasCustomGradient =
                property
                && property->HasGradientOpacity() != 0;
            auto* gradient = property
                ? property->GetGradientOpacity()
                : nullptr;
            double colorRange[2] = {};
            double opacityRange[2] = {};
            double gradientRange[2] = {};
            if (color) {
                color->GetRange(colorRange);
            }
            if (opacity) {
                opacity->GetRange(opacityRange);
            }
            if (gradient) {
                gradient->GetRange(gradientRange);
            }
            const auto& material = params.material;
            const bool hasGradient =
                !params.gradientOpacity.empty();
            bool areTfNodesValid =
                color
                && opacity
                && color->GetSize()
                    == static_cast<int>(
                        params.volumeTransferFunction.colorNodes.size())
                && opacity->GetSize()
                    == static_cast<int>(
                        params.volumeTransferFunction.opacityNodes.size());
            for (std::size_t index = 0;
                areTfNodesValid
                    && index
                        < params.volumeTransferFunction.colorNodes.size();
                ++index) {
                double colorNode[6] = {};
                double opacityNode[4] = {};
                color->GetNodeValue(
                    static_cast<int>(index), colorNode);
                opacity->GetNodeValue(
                    static_cast<int>(index), opacityNode);
                const auto& expectedColor =
                    params.volumeTransferFunction.colorNodes[index];
                const auto& expectedOpacity =
                    params.volumeTransferFunction.opacityNodes[index];
                areTfNodesValid =
                    std::abs(
                        colorNode[0] - expectedColor.scalar) < 1e-12
                    && std::abs(
                        colorNode[1] - expectedColor.r) < 1e-12
                    && std::abs(
                        colorNode[2] - expectedColor.g) < 1e-12
                    && std::abs(
                        colorNode[3] - expectedColor.b) < 1e-12
                    && std::abs(
                        opacityNode[0] - expectedOpacity.scalar) < 1e-12
                    && std::abs(
                        opacityNode[1]
                            - expectedOpacity.opacity
                                * material.opacity) < 1e-12;
            }
            bool areGradientNodesValid =
                !hasGradient
                || (gradient
                    && gradient->GetSize()
                        == static_cast<int>(
                            params.gradientOpacity.size()));
            for (const auto& node : params.gradientOpacity) {
                areGradientNodesValid =
                    areGradientNodesValid
                    && gradient
                    && std::abs(
                        gradient->GetValue(node.gradient)
                            - node.opacity) < 1e-12;
            }
            vtkImageData* maskInput =
                mapper ? mapper->GetMaskInput() : nullptr;
            double maskRange[2] = {};
            if (maskInput) {
                maskInput->GetScalarRange(maskRange);
            }
            auto* mapperInput = mapper
                ? vtkImageData::SafeDownCast(mapper->GetInput())
                : nullptr;
            // CPU product 已与 producer graph 断开；降噪验证改看独立
            // image identity，不能再沿 mapper connection 反查旧 filter。
            const bool isDenoiseApplied = params.isDenoiseOn
                && mapperInput && mapperInput != image;
            const bool isMaskApplied =
                maskInput
                && maskInput->GetScalarType()
                    == VTK_UNSIGNED_CHAR
                && maskInput->GetNumberOfScalarComponents() == 1
                && maskRange[0] <= 1.0
                && maskRange[1] >= 254.0;
            vtkNew<vtkWindowToImageFilter> visualCapture;
            visualCapture->SetInput(endpoint->renderWindow);
            visualCapture->SetInputBufferTypeToRGB();
            visualCapture->ReadFrontBufferOff();
            visualCapture->ShouldRerenderOff();
            visualCapture->Update();
            auto* visualOutput = visualCapture->GetOutput();
            auto* visualPixels = visualOutput
                ? static_cast<unsigned char*>(
                    visualOutput->GetScalarPointer())
                : nullptr;
            const vtkIdType visualValueCount = visualOutput
                ? visualOutput->GetNumberOfPoints()
                    * visualOutput->GetNumberOfScalarComponents()
                : 0;
            unsigned char visualSignal = 0;
            std::uint64_t visualHash = 1469598103934665603ULL;
            if (visualPixels && visualValueCount > 0) {
                for (vtkIdType index = 0;
                    index < visualValueCount;
                    ++index) {
                    visualSignal = std::max(
                        visualSignal, visualPixels[index]);
                    visualHash ^= visualPixels[index];
                    visualHash *= 1099511628211ULL;
                }
            }
            const bool isVisualValid =
                visualPixels && visualValueCount > 0
                && visualSignal > 0;
            const bool isAutoSampling =
                params.volumeQuality == VolumeQuality::Auto;
            double maximumImageDistance = 2.5;
            switch (params.volumeQuality) {
            case VolumeQuality::Low:
                maximumImageDistance = 3.0;
                break;
            case VolumeQuality::XHigh:
                maximumImageDistance = 2.0;
                break;
            case VolumeQuality::Ultra:
                maximumImageDistance = 1.5;
                break;
            case VolumeQuality::Auto:
            case VolumeQuality::High:
                break;
            }
            const bool isStateValid =
                property
                && color
                && opacity
                && areTfNodesValid
                && areGradientNodesValid
                && std::abs(colorRange[0]
                    - params.scalarRange[0]) < 1e-12
                && std::abs(colorRange[1]
                    - params.scalarRange[1]) < 1e-12
                && std::abs(opacityRange[0]
                    - params.scalarRange[0]) < 1e-12
                && std::abs(opacityRange[1]
                    - params.scalarRange[1]) < 1e-12
                && property->GetShade()
                    == static_cast<int>(material.isShadeOn)
                && std::abs(
                    property->GetAmbient()
                        - material.ambient) < 1e-12
                && std::abs(
                    property->GetDiffuse()
                        - material.diffuse) < 1e-12
                && std::abs(
                    property->GetSpecular()
                        - material.specular) < 1e-12
                && std::abs(
                    property->GetSpecularPower()
                        - material.specularPower) < 1e-12
                && hasCustomGradient == hasGradient
                && (!hasGradient
                    || (gradient
                        && gradient->GetSize()
                            == static_cast<int>(
                                params.gradientOpacity.size())
                        && std::abs(
                            gradientRange[0]
                                - params.gradientOpacity.front().gradient)
                            < 1e-12
                        && std::abs(
                            gradientRange[1]
                                - params.gradientOpacity.back().gradient)
                            < 1e-12))
                && mapper->GetGradientOpacityRangeType()
                    == vtkGPUVolumeRayCastMapper::SCALAR
                && std::abs(image->GetScalarRange()[0]) < 1e-12
                && std::abs(
                    image->GetScalarRange()[1] - 255.0) < 1e-12
                && std::abs(image->GetSpacing()[0] - 1.0) < 1e-12
                && std::abs(image->GetSpacing()[1] - 1.0) < 1e-12
                && std::abs(image->GetSpacing()[2] - 1.0) < 1e-12
                && std::abs(
                    mapper->GetImageSampleDistance() - 1.0) < 1e-12
                && std::abs(
                    mapper->GetMinimumImageSampleDistance() - 1.0)
                    < 1e-12
                && std::abs(
                    mapper->GetMaximumImageSampleDistance()
                        - maximumImageDistance)
                    < 1e-12
                && mapper->GetAutoAdjustSampleDistances()
                    == static_cast<int>(isAutoSampling)
                && mapper->GetUseJittering() != 0;
            const bool isAuxiliaryStateValid =
                isMaskApplied == isMaskExpected
                && isDenoiseApplied == isDenoiseExpected
                && (!isMaskExpected || mapper->GetMaskInput())
                && (!isDenoiseExpected || mapperInput != image);
            std::cout
                << "BENCH: case=" << caseName
                << " volume_dims=" << sideLength
                << "^3 samples=" << m_renderTimesMs.size()
                << " warmup_max_ms=" << warmupMaxMs
                << " p50_ms=" << GetRenderTimeMs(0.50)
                << " p95_ms=" << GetRenderTimeMs(0.95)
                << " max_ms=" << GetRenderTimeMs(1.00)
                << " auto="
                << mapper->GetAutoAdjustSampleDistances()
                << " ray_step=" << mapper->GetSampleDistance()
                << " image_step="
                << mapper->GetImageSampleDistance()
                << " image_min="
                << mapper->GetMinimumImageSampleDistance()
                << " image_max="
                << mapper->GetMaximumImageSampleDistance()
                << " jitter=" << mapper->GetUseJittering()
                << " quality="
                << static_cast<int>(params.volumeQuality)
                << " shade=" << property->GetShade()
                << " ambient=" << property->GetAmbient()
                << " diffuse=" << property->GetDiffuse()
                << " specular=" << property->GetSpecular()
                << " specular_power="
                << property->GetSpecularPower()
                << " opacity=" << material.opacity
                << " gradient="
                << hasCustomGradient
                << " gradient_type="
                << mapper->GetGradientOpacityRangeType()
                << " gradient_size="
                << (gradient ? gradient->GetSize() : 0)
                << " gradient_range="
                << gradientRange[0] << ',' << gradientRange[1]
                << " mask_applied=" << isMaskApplied
                << " mask_range="
                << maskRange[0] << ',' << maskRange[1]
                << " denoise_applied=" << isDenoiseApplied
                << " visual_pixels=" << visualValueCount
                << " visual_signal="
                << static_cast<int>(visualSignal)
                << " visual_hash=" << visualHash
                << " scalar_range="
                << image->GetScalarRange()[0] << ','
                << image->GetScalarRange()[1]
                << " spacing="
                << image->GetSpacing()[0] << ','
                << image->GetSpacing()[1] << ','
                << image->GetSpacing()[2]
                << " ctf_size=" << color->GetSize()
                << " ctf_range="
                << colorRange[0] << ',' << colorRange[1]
                << " otf_size=" << opacity->GetSize()
                << " otf_range="
                << opacityRange[0] << ',' << opacityRange[1]
                << " props="
                << renderer->GetViewProps()->GetNumberOfItems()
                << " state_ok="
                << (isStateValid
                    && isAuxiliaryStateValid
                    && isVisualValid)
                << '\n';
            return isWarmupValid
                && isSampleValid
                && isStateValid
                && isAuxiliaryStateValid
                && isVisualValid;
        };

        // 所有场景共用同一真实 Qt/OpenGL 上下文、相机和体数据，以减少平台上下文噪声；
        // 每次计时前完整恢复策略基线，使 case 只保留名称所指的单一变量。
        const auto setBaseState = [&]() {
            strategy.SetInputMask(nullptr);
            params.volumeTransferFunction = grayFunction;
            params.material = {
                0.1, 0.7, 0.2, 10.0, 1.0, false
            };
            params.gradientOpacity.clear();
            params.volumeQuality = VolumeQuality::Auto;
            params.isDenoiseOn = false;
            params.isInteracting = false;
            strategy.SetVisualState(
                params,
                UpdateFlags::VolumeTransfer
                    | UpdateFlags::Material
                    | UpdateFlags::GradientOpacity
                    | UpdateFlags::Quality
                    | UpdateFlags::Denoise
                    | UpdateFlags::RenderRate);
        };

        setBaseState();
        params.volumeTransferFunction = currentFunction;
        strategy.SetVisualState(params, UpdateFlags::VolumeTransfer);
        bool areSamplesValid =
            startSamples("A_current_tf");
        setBaseState();
        areSamplesValid =
            startSamples("B_gray_tf") && areSamplesValid;

        setBaseState();
        params.material.isShadeOn = true;
        strategy.SetVisualState(
            params, UpdateFlags::Material);
        areSamplesValid =
            startSamples("C_gray_shade") && areSamplesValid;

        setBaseState();
        params.gradientOpacity = {
            { 0.0, 0.0 }, { 32.0, 0.3 }, { 255.0, 1.0 }
        };
        strategy.SetVisualState(
            params,
            UpdateFlags::GradientOpacity);
        areSamplesValid =
            startSamples("D_gray_gradient")
                && areSamplesValid;

        setBaseState();
        params.material.isShadeOn = true;
        params.gradientOpacity = {
            { 0.0, 0.0 }, { 32.0, 0.3 }, { 255.0, 1.0 }
        };
        strategy.SetVisualState(
            params,
            UpdateFlags::Material
                | UpdateFlags::GradientOpacity);
        areSamplesValid =
            startSamples("E_gray_shade_gradient")
                && areSamplesValid;

        setBaseState();
        mapper->SetAutoAdjustSampleDistances(true);
        areSamplesValid =
            startSamples("F_gray_auto") && areSamplesValid;

        setBaseState();
        params.volumeQuality = VolumeQuality::XHigh;
        strategy.SetVisualState(
            params, UpdateFlags::Quality);
        areSamplesValid =
            startSamples("G0_gray_xhigh")
                && areSamplesValid;

        setBaseState();
        params.volumeQuality = VolumeQuality::Low;
        strategy.SetVisualState(
            params, UpdateFlags::Quality);
        areSamplesValid =
            startSamples("G1_gray_low")
                && areSamplesValid;

        setBaseState();
        params.material = {
            0.25, 0.65, 0.10, 8.0, 0.80, false
        };
        strategy.SetVisualState(
            params, UpdateFlags::Material);
        areSamplesValid =
            startSamples("M_soft") && areSamplesValid;

        setBaseState();
        params.material = {
            0.10, 0.85, 0.25, 20.0, 1.0, false
        };
        strategy.SetVisualState(
            params, UpdateFlags::Material);
        areSamplesValid =
            startSamples("M_dense") && areSamplesValid;

        setBaseState();
        params.material = {
            0.08, 0.65, 0.65, 40.0, 1.0, true
        };
        strategy.SetVisualState(
            params, UpdateFlags::Material);
        areSamplesValid =
            startSamples("M_glossy") && areSamplesValid;

        setBaseState();
        auto mask = vtkSmartPointer<vtkImageData>::New();
        mask->CopyStructure(image);
        mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
        auto* maskScalars =
            static_cast<unsigned char*>(mask->GetScalarPointer());
        if (!maskScalars) {
            strategy.DetachRenderer(renderer);
            return false;
        }
        for (vtkIdType index = 0; index < voxelCount; ++index) {
            maskScalars[index] = index % 3 == 0 ? 0 : 255;
        }
        mask->Modified();
        const auto maskStart = std::chrono::steady_clock::now();
        strategy.SetInputMask(mask);
        const double maskBuildMs =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - maskStart).count();
        std::cout
            << "BENCH_BUILD: case=mask build_ms="
            << maskBuildMs << '\n';
        areSamplesValid =
            startSamples("mask", true, false) && areSamplesValid;

        setBaseState();
        params.isDenoiseOn = true;
        const auto denoiseStart =
            std::chrono::steady_clock::now();
        strategy.SetVisualState(
            params, UpdateFlags::Denoise);
        const double denoiseBuildMs =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now()
                    - denoiseStart).count();
        std::cout
            << "BENCH_BUILD: case=denoise build_ms="
            << denoiseBuildMs << '\n';
        areSamplesValid =
            startSamples("denoise", false, true) && areSamplesValid;

        const auto getSessionVolume = [&]() {
            auto* props = renderer->GetViewProps();
            if (!props) return static_cast<vtkVolume*>(nullptr);
            props->InitTraversal();
            while (auto* prop = props->GetNextProp()) {
                auto* candidate = vtkVolume::SafeDownCast(prop);
                if (candidate && candidate != volume) return candidate;
            }
            return static_cast<vtkVolume*>(nullptr);
        };
        const auto setVolumeMode = [&]() {
            HostViewSetRequest request;
            request.targetView.viewId = "primary-3d";
            request.mode = HostRenderMode::Volume;
            if (!(m_session->SendRequest(std::move(request)).status == HostAdmissionStatus::Accepted)) {
                return false;
            }
            const auto deadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(10);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                HostViewTarget target;
                target.viewId = "primary-3d";
                const auto state = m_session->GetRenderViewState(target);
                auto* sessionVolume = getSessionVolume();
                if (state
                    && state->viewMode == HostRenderMode::Volume
                    && sessionVolume
                    && sessionVolume->GetMapper()
                    && std::abs(
                        endpoint->renderWindow->GetDesiredUpdateRate()
                            - 0.001) < 1e-12) {
                    return true;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < deadline);
            return false;
        };
        const auto samplePhase =
            [&](const char* caseName,
                const char* phaseName,
                double expectedRate,
                bool expectedAuto,
                double expectedRay,
                double expectedImage,
                double expectedMaxImage,
                bool isPreview,
                bool isWarmupNeeded,
                int stillJitter,
                double* phaseP95) {
            params.isInteracting = isPreview;
            if (!strategy.SetVisualState(
                    params, UpdateFlags::RenderRate)) {
                return false;
            }
            endpoint->renderWindow->SetDesiredUpdateRate(
                expectedRate);
            const auto sendTimerFrame = [&]() {
                // 重复置脏必须由一次 Timer 心跳合并成一次可见 Render。
                timerProbe.SetRenderNeeded();
                timerProbe.SetRenderNeeded();
                (void)timerHandler.Send(timerEvent);
            };
            timerProbe.ResetCount();
            if (!ResetRenderStats()) {
                return false;
            }
            if (isWarmupNeeded) {
                constexpr int warmupCount = 3;
                for (int index = 0;
                    index < warmupCount;
                    ++index) {
                    sendTimerFrame();
                }
                const bool isWarmupValid =
                    m_renderTimesMs.size()
                        == static_cast<std::size_t>(
                            warmupCount)
                    && timerProbe.GetUpdateCount()
                        == static_cast<std::size_t>(
                            warmupCount)
                    && timerProbe.GetRenderCompleteCount()
                        == static_cast<std::size_t>(
                            warmupCount)
                    && m_renderStartCount == m_renderEndCount
                    && m_renderStarts.empty();
                std::cout
                    << "BENCH_PHASE_WARMUP: case="
                    << caseName
                    << " phase=" << phaseName
                    << " samples=" << m_renderTimesMs.size()
                    << " max_ms=" << GetRenderTimeMs(1.00)
                    << '\n';
                if (!isWarmupValid
                    || !ResetRenderStats()) {
                    return false;
                }
                timerProbe.ResetCount();
            }
            bool isSampleLoopValid = true;
            for (int index = 0; index < sampleCount; ++index) {
                sendTimerFrame();
                if (m_renderTimesMs.size()
                        != static_cast<std::size_t>(index + 1)
                    || mapper->GetAutoAdjustSampleDistances()
                        != static_cast<int>(expectedAuto)
                    || std::abs(
                        mapper->GetSampleDistance() - expectedRay)
                        >= 1e-12
                    || std::abs(
                        mapper->GetImageSampleDistance()
                            - expectedImage)
                        >= 1e-12
                    || mapper->GetUseJittering()
                        != stillJitter
                    || isPreview
                        != (endpoint->renderWindow
                                ->GetDesiredUpdateRate()
                            >= 15.0)) {
                    isSampleLoopValid = false;
                    break;
                }
            }
            const bool isPhaseValid =
                isSampleLoopValid
                && m_renderStartCount == m_renderEndCount
                && m_renderStarts.empty()
                && timerProbe.GetUpdateCount()
                    == static_cast<std::size_t>(sampleCount)
                && timerProbe.GetRenderCompleteCount()
                    == static_cast<std::size_t>(sampleCount)
                && timerProbe.GetLastRenderUs() > 0
                && std::abs(
                    endpoint->renderWindow
                        ->GetDesiredUpdateRate()
                        - expectedRate) < 1e-12
                && mapper->GetAutoAdjustSampleDistances()
                    == static_cast<int>(expectedAuto)
                && std::abs(
                    mapper->GetSampleDistance() - expectedRay)
                    < 1e-12
                && std::abs(
                    mapper->GetImageSampleDistance()
                        - expectedImage)
                    < 1e-12
                && std::abs(
                    mapper->GetMinimumImageSampleDistance()
                        - (isPreview ? expectedImage : 1.0))
                    < 1e-12
                && std::abs(
                    mapper->GetMaximumImageSampleDistance()
                        - (isPreview
                            ? expectedImage : expectedMaxImage))
                    < 1e-12
                && mapper->GetUseJittering()
                    == stillJitter;
            const double p95Ms = GetRenderTimeMs(0.95);
            if (phaseP95) {
                *phaseP95 = p95Ms;
            }
            std::cout
                << "BENCH_PHASE: case=" << caseName
                << " phase=" << phaseName
                << " source=TimerPhase"
                << " samples=" << m_renderTimesMs.size()
                << " p50_ms=" << GetRenderTimeMs(0.50)
                << " p95_ms=" << p95Ms
                << " max_ms=" << GetRenderTimeMs(1.00)
                << " desired_rate="
                << endpoint->renderWindow
                    ->GetDesiredUpdateRate()
                << " auto="
                << mapper->GetAutoAdjustSampleDistances()
                << " ray_step="
                << mapper->GetSampleDistance()
                << " image_step="
                << mapper->GetImageSampleDistance()
                << " image_min="
                << mapper->GetMinimumImageSampleDistance()
                << " image_max="
                << mapper->GetMaximumImageSampleDistance()
                << " jitter=" << mapper->GetUseJittering()
                << " expected_jitter=" << stillJitter
                << " phase_valid=" << isPhaseValid
                << " state_ok=" << isPhaseValid
                << '\n';
            return isPhaseValid;
        };
        const auto runInteractionPhases =
            [&](const char* caseName,
                const VolumeQuality quality,
                const double previewImage,
                const double previewRayFactor,
                const double maximumImage,
                bool isGainRequired) {
            setBaseState();
            params.volumeQuality = quality;
            strategy.SetVisualState(
                params, UpdateFlags::Quality);
            // QualityState 只在 GPURender 的 OpenGL owner thread 提交；
            // 先渲染一帧，再读取该档静止 ray 基线。
            endpoint->renderWindow->Render();
            const double stillRay = mapper->GetSampleDistance();
            // 产品 preview 保持与静止态相同的 jitter（shader 编译期开关），
            // 因此三个 phase 都必须以本轮真实静止 jitter 为期望值，不能假设
            // preview 的 jitter 为 0。
            const int stillJitter = mapper->GetUseJittering();
            const double previewRay =
                stillRay * previewRayFactor;
            constexpr std::size_t phaseRounds = 3;
            std::array<double, phaseRounds> staticP95s{};
            std::array<double, phaseRounds> previewP95s{};
            std::array<double, phaseRounds> gainRatios{};
            bool arePhasesValid = true;
            bool areBeforeValid = true;
            bool areDuringValid = true;
            bool areAfterValid = true;
            for (std::size_t round = 0;
                round < phaseRounds;
                ++round) {
                double beforeP95 = 0.0;
                double duringP95 = 0.0;
                double afterP95 = 0.0;
                const bool isBefore = samplePhase(
                    caseName, "before", 0.001,
                    false, stillRay, 1.0, maximumImage, false,
                    round == 0, stillJitter, &beforeP95);
                const bool isDuring = samplePhase(
                    caseName, "during", 15.0,
                    false, previewRay, previewImage,
                    maximumImage, true,
                    false, stillJitter, &duringP95);
                const bool isAfter = samplePhase(
                    caseName, "after", 0.001,
                    false, stillRay, 1.0, maximumImage, false,
                    false, stillJitter, &afterP95);
                const double staticP95 =
                    std::max(beforeP95, afterP95);
                staticP95s[round] = staticP95;
                previewP95s[round] = duringP95;
                gainRatios[round] = staticP95 > 0.0
                    ? (staticP95 - duringP95) / staticP95
                    : 0.0;
                areBeforeValid = isBefore && areBeforeValid;
                areDuringValid = isDuring && areDuringValid;
                areAfterValid = isAfter && areAfterValid;
                arePhasesValid =
                    isBefore && isDuring && isAfter
                    && arePhasesValid;
            }
            std::sort(
                staticP95s.begin(), staticP95s.end());
            std::sort(
                previewP95s.begin(), previewP95s.end());
            std::sort(
                gainRatios.begin(), gainRatios.end());
            const double staticP95 = staticP95s[1];
            const double duringP95 = previewP95s[1];
            const double medianGain = gainRatios[1];
            const bool isP95Improved = medianGain > 0.0;
            // 增益判定必须有 three-phase 的有效实际样本：before/during/after
            // 逐样本通过、static 与 during p95 均为真实正样本、再叠加原
            // medianGain 阈值。during 无样本时不能用 (static-0)/static
            // 得到 100% 增益，必须显式 uncovered/accepted=0。
            const bool isGainCovered =
                areBeforeValid && areDuringValid && areAfterValid
                && staticP95 > 0.0 && duringP95 > 0.0;
            const bool isGainAccepted = isGainCovered && isP95Improved;
            std::cout
                << "BENCH_GATE: case=" << caseName
                << " static_p95_ms=" << staticP95
                << " preview_p95_ms=" << duringP95
                << " gain_ratio=" << medianGain
                << " accepted=" << isGainAccepted
                << " uncovered=" << (isGainCovered ? 0 : 1)
                << " phases_valid=" << arePhasesValid
                << " required=" << isGainRequired
                << '\n';
            return isGainCovered
                && (!isGainRequired || isP95Improved);
        };
        // 640x480 下 128^3 体的 GPU 帧低于 1 ms，Timer/驱动提交噪声会
        // 淹没采样轴差异。性能决策门固定到常见工业查看器尺寸；功能测试
        // 仍使用原窗口尺寸。
        m_widget->resize(1280, 960);
        QApplication::processEvents();
        endpoint->renderWindow->SetSize(1280, 960);
        renderer->ResetCamera();
        if (!setVolumeMode()) {
            strategy.DetachRenderer(renderer);
            return false;
        }
        std::vector<std::pair<vtkSmartPointer<vtkProp>, int>>
            hiddenProps;
        auto* interactionProps = renderer->GetViewProps();
        if (interactionProps) {
            interactionProps->InitTraversal();
            while (auto* prop =
                interactionProps->GetNextProp()) {
                if (prop != volume) {
                    hiddenProps.emplace_back(
                        prop, prop->GetVisibility());
                    prop->VisibilityOff();
                }
            }
        }
        areSamplesValid =
            runInteractionPhases(
                "I_low_interaction",
                VolumeQuality::Low,
                2.0, 2.0, 3.0, false)
            && areSamplesValid;
        areSamplesValid =
            runInteractionPhases(
                "J_high_interaction",
                VolumeQuality::High,
                3.0, 3.0, 2.5, true)
            && areSamplesValid;

        const auto runStylePhase = [&]() {
            setBaseState();
            const std::thread::id qualityThread =
                std::this_thread::get_id();
            if (!setVolumeMode()) {
                return false;
            }
            HostViewSetRequest qualityRequest;
            qualityRequest.targetView.viewId = "primary-3d";
            qualityRequest.volumeQuality = HostVolumeQuality::Low;
            if (!(m_session->SendRequest(std::move(qualityRequest)).status == HostAdmissionStatus::Accepted)) {
                return false;
            }
            vtkVolume* styleVolume = nullptr;
            vtkGPUVolumeRayCastMapper* styleMapper = nullptr;
            bool isStyleQualityReady = false;
            const auto qualityDeadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(10);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                styleVolume = getSessionVolume();
                styleMapper = styleVolume
                    ? vtkGPUVolumeRayCastMapper::SafeDownCast(
                        styleVolume->GetMapper())
                    : nullptr;
                HostViewTarget target;
                target.viewId = "primary-3d";
                const auto state = m_session->GetRenderViewState(target);
                if (state && styleMapper
                    && state->volumeQuality == HostVolumeQuality::Low) {
                    isStyleQualityReady = true;
                    break;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now()
                < qualityDeadline);
            if (!isStyleQualityReady || !styleVolume || !styleMapper) {
                return false;
            }
            endpoint->renderWindow->Render();
            const double styleStillRay =
                styleMapper->GetSampleDistance();
            // 产品 preview 保持静止态 jitter（避免交互时重编 shader），
            // 边界夹具只要求 preview/restore 都保持这一真实值。
            const int styleStillJitter =
                styleMapper->GetUseJittering();

            const auto getVisualPixels = [&]() {
                endpoint->renderWindow->Render();
                endpoint->renderWindow->WaitForCompletion();
                vtkNew<vtkWindowToImageFilter> capture;
                capture->SetInput(endpoint->renderWindow);
                capture->SetInputBufferTypeToRGB();
                capture->ReadFrontBufferOff();
                capture->ShouldRerenderOff();
                capture->Update();
                auto* output = capture->GetOutput();
                auto* pixels = output
                    ? static_cast<unsigned char*>(
                        output->GetScalarPointer())
                    : nullptr;
                const vtkIdType valueCount = output
                    ? output->GetNumberOfPoints()
                        * output->GetNumberOfScalarComponents()
                    : 0;
                return pixels && valueCount > 0
                    ? std::vector<unsigned char>(
                        pixels, pixels + valueCount)
                    : std::vector<unsigned char>{};
            };
            const int volumeVisibility = volume->GetVisibility();
            const int styleVolumeVisibility =
                styleVolume->GetVisibility();
            volume->VisibilityOff();
            styleVolume->VisibilityOff();
            const auto backgroundPixels = getVisualPixels();
            styleVolume->VisibilityOn();
            const auto beforePixels = getVisualPixels();
            const auto getVolumeVisible = [&](
                const std::vector<unsigned char>& pixels) {
                if (pixels.size() != backgroundPixels.size()
                    || pixels.size() < 3
                    || pixels.size() % 3 != 0) {
                    return false;
                }
                constexpr int signalThreshold = 8;
                std::size_t signalPixelCount = 0;
                for (std::size_t index = 0;
                    index < pixels.size(); index += 3) {
                    int pixelDifference = 0;
                    for (std::size_t component = 0;
                        component < 3; ++component) {
                        pixelDifference = std::max(
                            pixelDifference,
                            std::abs(
                                static_cast<int>(
                                    pixels[index + component])
                                - static_cast<int>(
                                    backgroundPixels[
                                        index + component])));
                    }
                    if (pixelDifference > signalThreshold) {
                        ++signalPixelCount;
                    }
                }
                const std::size_t pixelCount = pixels.size() / 3;
                // 至少 0.5% 像素必须来自体数据，排除纯背景和单点噪声。
                return signalPixelCount * 200 > pixelCount;
            };
            const bool isBeforeVisible =
                getVolumeVisible(beforePixels);
            const std::size_t vtkErrorCount = m_vtkErrorCount;
            auto* style = vtkInteractorStyle::SafeDownCast(
                endpoint->interactor->GetInteractorStyle());
            // 本 case 是独立的 style 边界夹具：Host 在
            // ViewContextFactory 中观察的正是 interactor 当前的 SDK style
            // （生产 SdkInputStyle），因此直接驱动同一对象的真实
            // StartState/InteractionEvent/StopState，而不是 raw 鼠标转发。
            // 它只证明“style 边界 -> Host phase -> preview/render -> 恢复”，
            // 不再声称 raw mouse -> style 生命周期完整链；raw 鼠标链由
            // K2_raw_navigation 单独覆盖，旧 K_style raw 失败证据保留。
            if (!style || style->GetInteractor() != endpoint->interactor
                || !ResetRenderStats()) {
                return false;
            }
            auto* styleWindow = style->GetInteractor()
                ? style->GetInteractor()->GetRenderWindow() : nullptr;
            if (!styleWindow || styleWindow != endpoint->renderWindow
                || !styleWindow->GetRenderers()
                || !styleWindow->GetRenderers()->IsItemPresent(
                    endpoint->renderer)) {
                return false;
            }
            PhaseThreadProbe threadProbe;
            auto threadCallback =
                vtkSmartPointer<vtkCallbackCommand>::New();
            threadCallback->SetClientData(&threadProbe);
            threadCallback->SetCallback(
                &PhaseThreadProbe::OnEvent);
            const unsigned long startTag = style->AddObserver(
                vtkCommand::StartInteractionEvent,
                threadCallback, -1.0);
            const unsigned long moveTag = style->AddObserver(
                vtkCommand::InteractionEvent,
                threadCallback, -1.0);
            const unsigned long endTag = style->AddObserver(
                vtkCommand::EndInteractionEvent,
                threadCallback, -1.0);
            const unsigned long timerTag =
                endpoint->interactor->AddObserver(
                    vtkCommand::TimerEvent,
                    threadCallback, -1.0);
            const auto removeThreadProbe = [&]() {
                style->RemoveObserver(startTag);
                style->RemoveObserver(moveTag);
                style->RemoveObserver(endTag);
                endpoint->interactor->RemoveObserver(
                    timerTag);
                threadCallback->SetClientData(nullptr);
            };

            const auto isStylePreviewState = [&]() {
                return std::abs(
                            styleMapper->GetImageSampleDistance() - 2.0)
                            < 1e-12
                    && std::abs(
                        styleMapper->GetSampleDistance()
                            - styleStillRay * 2.0) < 1e-12
                    && styleMapper->GetUseJittering()
                        == styleStillJitter;
            };
            // 真实 style 边界：StartState 发出 StartInteractionEvent，Host
            // 据此进入交互 phase；业务 preview 由真实 owner Timer 显式消费，
            // 不能由 DesiredUpdateRate 在 mapper 内推断。
            style->StartState(VTKIS_USERINTERACTION);
            bool isHostInteracting = false;
            bool isFirstFramePreview = false;
            std::thread::id firstRenderThread = m_lastRenderThread;
            const auto stylePreviewDeadline =
                std::chrono::steady_clock::now()
                + std::chrono::seconds(5);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                firstRenderThread = m_lastRenderThread;
                HostViewTarget styleTarget;
                styleTarget.viewId = "primary-3d";
                const auto styleState =
                    m_session->GetRenderViewState(styleTarget);
                isHostInteracting =
                    styleState && styleState->isInteracting;
                if (isHostInteracting && isStylePreviewState()) {
                    isFirstFramePreview = true;
                    break;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now()
                < stylePreviewDeadline);
            const auto duringPixels = getVisualPixels();
            const bool isDuringVisible =
                getVolumeVisible(duringPixels);
            // 第二个真实 owner tick：preview 必须持续到 style 边界结束前，
            // 不是只在一个 tick 内偶然成立。
            (void)SendTimer(endpoint->interactor);
            QApplication::processEvents();
            const std::thread::id timerRenderThread =
                m_lastRenderThread;
            const bool isTimerPreview = isStylePreviewState();
            bool areStyleSamplesValid = ResetRenderStats();
            bool areStyleRenderThreadsValid = true;

            for (int index = 0;
                areStyleSamplesValid && index < sampleCount;
                ++index) {
                // style 边界内的真实 InteractionEvent + 真实 GPU Render；
                // 每个样本都必须仍在 preview，且渲染发生在 quality thread。
                style->InvokeEvent(vtkCommand::InteractionEvent);
                endpoint->renderWindow->Render();
                if (m_renderTimesMs.size()
                        != static_cast<std::size_t>(index + 1)
                    || !isStylePreviewState()) {
                    areStyleSamplesValid = false;
                }
                if (m_lastRenderThread != qualityThread) {
                    areStyleRenderThreadsValid = false;
                }
            }
            const bool isStyleSampleValid =
                areStyleSamplesValid
                && areStyleRenderThreadsValid
                && m_renderTimesMs.size()
                    == static_cast<std::size_t>(sampleCount)
                && m_renderStartCount == m_renderEndCount
                && m_renderStarts.empty()
                && isStylePreviewState();
            const double p50Ms = GetRenderTimeMs(0.50);
            const double p95Ms = GetRenderTimeMs(0.95);
            const double maxMs = GetRenderTimeMs(1.00);

            // 真实 style 边界：StopState 发出 EndInteractionEvent，Host 恢复
            // 静态；恢复由真实 owner Timer 消费，不能直接改 mapper。
            style->StopState();
            bool isStyleRestored = false;
            const auto styleRestoreDeadline =
                std::chrono::steady_clock::now()
                + std::chrono::seconds(5);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                isStyleRestored =
                    std::abs(
                        styleMapper->GetImageSampleDistance() - 1.0)
                        < 1e-12
                    && std::abs(
                        styleMapper->GetSampleDistance() - styleStillRay)
                        < 1e-12
                    && styleMapper->GetUseJittering() == styleStillJitter;
                if (isStyleRestored) break;
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now()
                < styleRestoreDeadline);
            HostViewTarget styleIdleTarget;
            styleIdleTarget.viewId = "primary-3d";
            const auto styleIdleState =
                m_session->GetRenderViewState(styleIdleTarget);
            const bool isHostIdle =
                styleIdleState && !styleIdleState->isInteracting;
            const auto afterPixels = getVisualPixels();
            const bool isAfterVisible =
                getVolumeVisible(afterPixels);
            styleVolume->SetVisibility(styleVolumeVisibility);
            volume->SetVisibility(volumeVisibility);
            const bool isVisualValid = isBeforeVisible
                && isDuringVisible
                && isAfterVisible
                && m_vtkErrorCount == vtkErrorCount;
            const bool isThreadValid =
                threadProbe.startCount == 1
                && threadProbe.moveCount
                    >= static_cast<std::size_t>(sampleCount)
                && threadProbe.endCount == 1
                && threadProbe.timerCount >= 1
                && threadProbe.styleThread == qualityThread
                && threadProbe.styleThread
                    == firstRenderThread
                && threadProbe.timerThread == qualityThread
                && threadProbe.timerThread
                    == timerRenderThread;
            const auto qualityThreadId =
                std::hash<std::thread::id>{}(qualityThread);
            const auto styleThreadId =
                std::hash<std::thread::id>{}(
                    threadProbe.styleThread);
            const auto timerThreadId =
                std::hash<std::thread::id>{}(
                    threadProbe.timerThread);
            const auto renderThreadId =
                std::hash<std::thread::id>{}(
                    timerRenderThread);
            removeThreadProbe();
            std::cout
                << "BENCH_PHASE: case=StyleBoundaryFixture"
                << " phase=during source=StyleBoundary"
                << " contract=StartState/InteractionEvent/StopState"
                << " raw_mouse=0"
                << " samples=" << sampleCount
                << " host_interacting=" << isHostInteracting
                << " host_idle=" << isHostIdle
                << " first_preview=" << isFirstFramePreview
                << " timer_preview=" << isTimerPreview
                << " still_jitter=" << styleStillJitter
                << " p50_ms=" << p50Ms
                << " p95_ms=" << p95Ms
                << " max_ms=" << maxMs
                << " restored=" << isStyleRestored
                << " visible=" << isBeforeVisible << ','
                << isDuringVisible << ',' << isAfterVisible
                << " visual_ok=" << isVisualValid
                << " style_events="
                << threadProbe.startCount << ','
                << threadProbe.moveCount << ','
                << threadProbe.endCount
                << " timer_events="
                << threadProbe.timerCount
                << " quality_thread=" << qualityThreadId
                << " style_thread=" << styleThreadId
                << " timer_thread=" << timerThreadId
                << " render_thread=" << renderThreadId
                << " thread_ok=" << isThreadValid
                << '\n';
            return isHostInteracting
                && isHostIdle
                && isFirstFramePreview
                && isTimerPreview
                && isStyleSampleValid
                && areStyleRenderThreadsValid
                && isStyleRestored
                && isVisualValid
                && isThreadValid;
        };
        const auto runRawNavigationPhase = [&]() {
            const std::thread::id qualityThread =
                std::this_thread::get_id();
            if (!setVolumeMode()) return false;
            HostViewSetRequest volumeRequest;
            volumeRequest.targetView.viewId = "primary-3d";
            volumeRequest.volumeQuality = HostVolumeQuality::Low;
            if (!(m_session->SendRequest(std::move(volumeRequest)).status
                    == HostAdmissionStatus::Accepted)) {
                return false;
            }
            vtkVolume* styleVolume = nullptr;
            vtkGPUVolumeRayCastMapper* styleMapper = nullptr;
            bool isQualityReady = false;
            const auto qualityDeadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(10);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                styleVolume = getSessionVolume();
                styleMapper = styleVolume
                    ? vtkGPUVolumeRayCastMapper::SafeDownCast(
                        styleVolume->GetMapper())
                    : nullptr;
                HostViewTarget target;
                target.viewId = "primary-3d";
                const auto state = m_session->GetRenderViewState(target);
                if (state && styleMapper
                    && state->volumeQuality == HostVolumeQuality::Low) {
                    isQualityReady = true;
                    break;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < qualityDeadline);
            if (!isQualityReady || !styleVolume || !styleMapper) {
                return false;
            }
            endpoint->renderWindow->Render();
            const double stillRay = styleMapper->GetSampleDistance();
            const int stillJitter = styleMapper->GetUseJittering();
            HostViewTarget preRawTarget;
            preRawTarget.viewId = "primary-3d";
            const auto preRawState =
                m_session->GetRenderViewState(preRawTarget);
            const bool isPreRawIdle = preRawState
                && !preRawState->isInteracting
                && std::abs(
                    styleMapper->GetImageSampleDistance() - 1.0)
                    < 1e-12
                && std::abs(
                    styleMapper->GetSampleDistance() - stillRay)
                    < 1e-12
                && styleMapper->GetUseJittering() == stillJitter;
            auto* style = vtkInteractorStyle::SafeDownCast(
                endpoint->interactor->GetInteractorStyle());
            PhaseThreadProbe styleProbe;
            auto styleCallback =
                vtkSmartPointer<vtkCallbackCommand>::New();
            styleCallback->SetClientData(&styleProbe);
            styleCallback->SetCallback(&PhaseThreadProbe::OnEvent);
            unsigned long styleStartTag = 0;
            unsigned long styleMoveTag = 0;
            unsigned long styleEndTag = 0;
            if (style) {
                styleStartTag = style->AddObserver(
                    vtkCommand::StartInteractionEvent,
                    styleCallback, -1.0);
                styleMoveTag = style->AddObserver(
                    vtkCommand::InteractionEvent,
                    styleCallback, -1.0);
                styleEndTag = style->AddObserver(
                    vtkCommand::EndInteractionEvent,
                    styleCallback, -1.0);
            }
            const auto removeStyleProbe = [&]() {
                if (!style) return;
                style->RemoveObserver(styleStartTag);
                style->RemoveObserver(styleMoveTag);
                style->RemoveObserver(styleEndTag);
                styleCallback->SetClientData(nullptr);
            };
            // owner update/SendTimer 线程探针；style 事件只作诊断。
            PhaseThreadProbe ownerProbe;
            auto ownerCallback =
                vtkSmartPointer<vtkCallbackCommand>::New();
            ownerCallback->SetClientData(&ownerProbe);
            ownerCallback->SetCallback(&PhaseThreadProbe::OnEvent);
            const unsigned long ownerTimerTag =
                endpoint->interactor->AddObserver(
                    vtkCommand::TimerEvent, ownerCallback, -1.0);
            const auto removeOwnerProbe = [&]() {
                endpoint->interactor->RemoveObserver(ownerTimerTag);
                ownerCallback->SetClientData(nullptr);
            };

            const auto getPixels = [&]() {
                endpoint->renderWindow->Render();
                endpoint->renderWindow->WaitForCompletion();
                vtkNew<vtkWindowToImageFilter> capture;
                capture->SetInput(endpoint->renderWindow);
                capture->SetInputBufferTypeToRGB();
                capture->ReadFrontBufferOff();
                capture->ShouldRerenderOff();
                capture->Update();
                auto* output = capture->GetOutput();
                auto* pixels = output
                    ? static_cast<unsigned char*>(
                        output->GetScalarPointer())
                    : nullptr;
                const vtkIdType count = output
                    ? output->GetNumberOfPoints()
                        * output->GetNumberOfScalarComponents()
                    : 0;
                return pixels && count > 0
                    ? std::vector<unsigned char>(
                        pixels, pixels + count)
                    : std::vector<unsigned char>{};
            };
            const auto isVisible = [&](
                const std::vector<unsigned char>& pixels,
                const std::vector<unsigned char>& backgroundPixels) {
                if (pixels.size() != backgroundPixels.size()
                    || pixels.size() < 3
                    || pixels.size() % 3 != 0) {
                    return false;
                }
                constexpr int threshold = 8;
                std::size_t signalCount = 0;
                for (std::size_t index = 0;
                    index < pixels.size(); index += 3) {
                    int difference = 0;
                    for (int component = 0; component < 3; ++component) {
                        difference = std::max(
                            difference,
                            std::abs(
                                static_cast<int>(
                                    pixels[index + component])
                                - static_cast<int>(
                                    backgroundPixels[index + component])));
                    }
                    if (difference > threshold) ++signalCount;
                }
                return signalCount * 200 > pixels.size() / 3;
            };
            const int styleVolumeVisibility = styleVolume->GetVisibility();
            struct VisibilityRestore final {
                vtkVolume* volume{nullptr};
                int visibility{1};
                ~VisibilityRestore() {
                    if (volume) volume->SetVisibility(visibility);
                }
            } visibilityRestore{styleVolume, styleVolumeVisibility};
            styleVolume->VisibilityOff();
            const auto backgroundPixels = getPixels();
            styleVolume->VisibilityOn();
            const auto beforePixels = getPixels();
            const bool isBeforeVisible =
                isVisible(beforePixels, backgroundPixels);
            const std::size_t vtkErrorCount = m_vtkErrorCount;
            auto* camera = renderer->GetActiveCamera();
            if (!camera) {
                removeOwnerProbe();
                removeStyleProbe();
                return false;
            }
            double beforePosition[3]{};
            double beforeFocalPoint[3]{};
            camera->GetPosition(beforePosition);
            camera->GetFocalPoint(beforeFocalPoint);
            const double beforeDistance = camera->GetDistance();
            const double beforeScale = camera->GetParallelScale();

            // 真实默认导航刺激：raw press + move；不直接触碰 style/状态/mapper。
            endpoint->interactor->SetEventPosition(320, 240);
            endpoint->interactor->InvokeEvent(
                vtkCommand::RightButtonPressEvent);
            endpoint->interactor->SetEventPosition(330, 250);
            endpoint->interactor->InvokeEvent(
                vtkCommand::MouseMoveEvent);

            bool isHostInteracting = false;
            bool isFirstPreview = false;
            std::thread::id previewRenderThread;
            const auto navigationDeadline =
                std::chrono::steady_clock::now()
                + std::chrono::seconds(5);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                HostViewTarget target;
                target.viewId = "primary-3d";
                const auto state =
                    m_session->GetRenderViewState(target);
                isHostInteracting = state && state->isInteracting;
                if (isHostInteracting) {
                    endpoint->renderWindow->Render();
                    previewRenderThread = m_lastRenderThread;
                    isFirstPreview = std::abs(
                            styleMapper->GetImageSampleDistance() - 2.0)
                            < 1e-12
                        && std::abs(
                            styleMapper->GetSampleDistance()
                                - stillRay * 2.0) < 1e-12
                        && styleMapper->GetUseJittering() == stillJitter;
                    if (isFirstPreview) break;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now()
                < navigationDeadline);

            double afterPosition[3]{};
            double afterFocalPoint[3]{};
            camera->GetPosition(afterPosition);
            camera->GetFocalPoint(afterFocalPoint);
            const double afterDistance = camera->GetDistance();
            const double afterScale = camera->GetParallelScale();
            double cameraDelta = std::max(
                std::abs(afterDistance - beforeDistance),
                std::abs(afterScale - beforeScale));
            for (int axis = 0; axis < 3; ++axis) {
                cameraDelta = std::max(
                    cameraDelta,
                    std::abs(afterPosition[axis]
                        - beforePosition[axis]));
                cameraDelta = std::max(
                    cameraDelta,
                    std::abs(afterFocalPoint[axis]
                        - beforeFocalPoint[axis]));
            }
            const bool isCameraChanged = cameraDelta > 1e-9;

            const auto duringPixels = getPixels();
            const bool isDuringVisible =
                isVisible(duringPixels, backgroundPixels);
            (void)SendTimer(endpoint->interactor);
            QApplication::processEvents();
            endpoint->renderWindow->Render();
            const std::thread::id timerRenderThread = m_lastRenderThread;
            const bool isTimerPreview = std::abs(
                    styleMapper->GetImageSampleDistance() - 2.0)
                    < 1e-12
                && std::abs(
                    styleMapper->GetSampleDistance()
                        - stillRay * 2.0) < 1e-12
                && styleMapper->GetUseJittering() == stillJitter;

            RawRenderProbe rawRenderProbe;
            rawRenderProbe.mapper = styleMapper;
            rawRenderProbe.stillRay = stillRay;
            rawRenderProbe.expectedJitter = stillJitter;
            rawRenderProbe.qualityThread = qualityThread;
            auto rawRenderCallback =
                vtkSmartPointer<vtkCallbackCommand>::New();
            rawRenderCallback->SetClientData(&rawRenderProbe);
            rawRenderCallback->SetCallback(&RawRenderProbe::OnEvent);
            const unsigned long rawRenderTag =
                endpoint->renderWindow->AddObserver(
                    vtkCommand::StartEvent,
                    rawRenderCallback, -1.0);
            rawRenderProbe.Reset();
            rawRenderProbe.isInteractionHeld.store(true);

            const auto isPreviewState = [&]() {
                return std::abs(
                        styleMapper->GetImageSampleDistance() - 2.0)
                        < 1e-12
                    && std::abs(
                        styleMapper->GetSampleDistance()
                            - stillRay * 2.0) < 1e-12
                    && styleMapper->GetUseJittering() == stillJitter;
            };
            bool areRawSamplesValid = ResetRenderStats();
            const auto checkRawEvent = [&](const std::size_t lastCount) {
                HostViewTarget target;
                target.viewId = "primary-3d";
                const auto state =
                    m_session->GetRenderViewState(target);
                if (!state || !state->isInteracting) {
                    rawRenderProbe.isInteractionHeld.store(false);
                    return false;
                }
                rawRenderProbe.isInteractionHeld.store(true);
                if (m_renderTimesMs.size() == lastCount) return true;
                // 每个事件批次产生的实际 render 都须仍在 preview/interaction，
                // 且 render 线程为 quality thread。
                return isPreviewState()
                    && m_lastRenderThread == qualityThread;
            };
            for (int index = 0;
                areRawSamplesValid && index < sampleCount; ++index) {
                std::size_t lastCount = m_renderTimesMs.size();
                endpoint->interactor->SetEventPosition(
                    322 + index % 7, 242 + index % 5);
                endpoint->interactor->InvokeEvent(
                    vtkCommand::MouseMoveEvent);
                if (!checkRawEvent(lastCount)) {
                    areRawSamplesValid = false;
                    break;
                }
                lastCount = m_renderTimesMs.size();
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                if (!checkRawEvent(lastCount)) {
                    areRawSamplesValid = false;
                    break;
                }
            }
            // Host 可能合并帧：允许 0/多 frame 每事件，但有界收集到
            // sampleCount 个实际 render，不得零/少样本通过。
            const auto sampleDeadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(10);
            while (areRawSamplesValid
                && m_renderTimesMs.size()
                    < static_cast<std::size_t>(sampleCount)
                && std::chrono::steady_clock::now() < sampleDeadline) {
                const std::size_t lastCount = m_renderTimesMs.size();
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                if (!checkRawEvent(lastCount)) {
                    areRawSamplesValid = false;
                    break;
                }
            }
            const std::size_t rawSampleCount = m_renderTimesMs.size();
            const bool isPerRenderValid =
                rawRenderProbe.count
                    >= static_cast<std::size_t>(sampleCount)
                && rawRenderProbe.allPreview
                && rawRenderProbe.allThread
                && rawRenderProbe.allInteracting;
            endpoint->renderWindow->RemoveObserver(rawRenderTag);
            rawRenderCallback->SetClientData(nullptr);
            const double rawP50Ms = GetRenderTimeMs(0.50);
            const double rawP95Ms = GetRenderTimeMs(0.95);
            const double rawMaxMs = GetRenderTimeMs(1.00);
            const bool isRawSampleValid = areRawSamplesValid
                && isPerRenderValid
                && rawSampleCount
                    >= static_cast<std::size_t>(sampleCount)
                && m_renderStartCount == m_renderEndCount
                && m_renderStarts.empty()
                && isPreviewState();

            endpoint->interactor->InvokeEvent(
                vtkCommand::RightButtonReleaseEvent);
            bool isNavigationEnded = false;
            const auto endDeadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(5);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                HostViewTarget target;
                target.viewId = "primary-3d";
                const auto state =
                    m_session->GetRenderViewState(target);
                isNavigationEnded = state && !state->isInteracting;
                if (isNavigationEnded) break;
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < endDeadline);
            bool isRestored = false;
            const auto restoreDeadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(5);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                endpoint->renderWindow->Render();
                isRestored = std::abs(
                        styleMapper->GetImageSampleDistance() - 1.0)
                        < 1e-12
                    && std::abs(
                        styleMapper->GetSampleDistance() - stillRay)
                        < 1e-12
                    && styleMapper->GetUseJittering() == stillJitter;
                if (isRestored) break;
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < restoreDeadline);
            styleVolume->SetVisibility(styleVolumeVisibility);
            const auto afterPixels = getPixels();
            const bool isAfterVisible =
                isVisible(afterPixels, backgroundPixels);
            const bool isVisualValid = isBeforeVisible
                && isDuringVisible && isAfterVisible
                && m_vtkErrorCount == vtkErrorCount;
            const bool isOwnerThreadValid =
                ownerProbe.timerThread == qualityThread
                && ownerProbe.timerCount >= 1;
            const bool isThreadValid =
                isOwnerThreadValid
                && previewRenderThread == qualityThread
                && timerRenderThread == qualityThread;
            removeOwnerProbe();
            removeStyleProbe();
            std::cout
                << "BENCH_PHASE: case=K2_raw_navigation"
                << " source=RawMouse samples=" << rawSampleCount
                << " sample_target=" << sampleCount
                << " pre_raw_idle=" << isPreRawIdle
                << " p50_ms=" << rawP50Ms
                << " p95_ms=" << rawP95Ms
                << " max_ms=" << rawMaxMs
                << " navigation_active=" << isHostInteracting
                << " navigation_ended=" << isNavigationEnded
                << " camera_changed=" << isCameraChanged
                << " first_preview=" << isFirstPreview
                << " timer_preview=" << isTimerPreview
                << " restored=" << isRestored
                << " visible=" << isBeforeVisible << ','
                << isDuringVisible << ',' << isAfterVisible
                << " visual_ok=" << isVisualValid
                << " samples_valid=" << isRawSampleValid
                << " per_render_ok=" << isPerRenderValid
                << " owner_thread_ok=" << isOwnerThreadValid
                << " thread_ok=" << isThreadValid
                << " style_events=" << styleProbe.startCount << ','
                << styleProbe.moveCount << ',' << styleProbe.endCount
                << '\n';
            return isPreRawIdle && isHostInteracting
                && isNavigationEnded && isCameraChanged
                && isFirstPreview && isTimerPreview && isRestored
                && isVisualValid && isRawSampleValid
                && isPerRenderValid && isThreadValid;
        };

        areSamplesValid =
            runStylePhase() && areSamplesValid;
        for (const auto& hiddenProp : hiddenProps) {
            if (hiddenProp.first) {
                hiddenProp.first->SetVisibility(
                    hiddenProp.second);
            }
        }
        const bool isRawNavigationValid = runRawNavigationPhase();
        std::cout << "BENCH_RAW_NAVIGATION: valid="
            << isRawNavigationValid << '\n';
        areSamplesValid = isRawNavigationValid && areSamplesValid;
        strategy.DetachRenderer(renderer);

        HostViewSetRequest sliceRequest;
        sliceRequest.targetView.viewId = "primary-3d";
        sliceRequest.mode = HostRenderMode::SliceTopDown;
        sliceRequest.windowLevel =
            HostWindowLevelParams{ 180.0, 90.0 };
        HostSessionSetRequest cursorRequest;
        cursorRequest.cursor = HostCursorParams{
            { 24.0, 25.0, 26.0 }, -1
        };
        const bool isSliceSent =
            (m_session->SendRequest(std::move(cursorRequest)).status == HostAdmissionStatus::Accepted)
            && (m_session->SendRequest(std::move(sliceRequest)).status == HostAdmissionStatus::Accepted);
            (void)SendTimer(endpoint->interactor);
        bool hasSliceProp = false;
        auto* sliceProps = renderer->GetViewProps();
        if (sliceProps) {
            sliceProps->InitTraversal();
            while (auto* prop = sliceProps->GetNextProp()) {
                hasSliceProp =
                    vtkImageSlice::SafeDownCast(prop)
                    || hasSliceProp;
            }
        }
        const bool isSliceStable =
            isSliceSent
            && hasSliceProp
            && std::abs(
                endpoint->renderWindow
                    ->GetDesiredUpdateRate()
                    - GetRenderRate(false)) < 1e-12;

        HostViewSetRequest isoRequest;
        isoRequest.targetView.viewId = "primary-3d";
        isoRequest.mode = HostRenderMode::IsoSurface;
        isoRequest.iso = 64.0;
        isoRequest.isoQuality = HostVolumeQuality::High;
        const bool isIsoSent =
            (m_session->SendRequest(
                std::move(isoRequest)).status == HostAdmissionStatus::Accepted);
        std::optional<HostRenderViewState> isoState;
        bool hasIsoActor = false;
        const auto isoDeadline = std::chrono::steady_clock::now()
            + std::chrono::seconds(10);
        do {
            (void)SendTimer(endpoint->interactor);
            QApplication::processEvents();
            HostViewTarget isoTarget;
            isoTarget.viewId = "primary-3d";
            isoState = m_session->GetRenderViewState(isoTarget);
            hasIsoActor = false;
            auto* isoProps = renderer->GetViewProps();
            if (isoProps) {
                isoProps->InitTraversal();
                while (auto* prop = isoProps->GetNextProp()) {
                    hasIsoActor = vtkActor::SafeDownCast(prop)
                        || hasIsoActor;
                }
            }
            if (isoState
                && isoState->viewMode == HostRenderMode::IsoSurface
                && isoState->isoQuality == HostVolumeQuality::High
                && hasIsoActor) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < isoDeadline);
        const bool isIsoStable =
            isIsoSent
            && isoState
            && isoState->viewMode == HostRenderMode::IsoSurface
            && isoState->isoQuality == HostVolumeQuality::High
            && hasIsoActor
            && std::abs(
                endpoint->renderWindow
                    ->GetDesiredUpdateRate()
                    - GetRenderRate(false)) < 1e-12;
        // 迁移/行为差异验证（按 A 完全分离）：Iso 模式下只发 volumeQuality 只写体渲染槽，
        // 等值面槽保持 High；旧单槽语义下会改写等值面，差异交协调者/用户裁决。
        HostViewSetRequest legacyVolume;
        legacyVolume.targetView.viewId = "primary-3d";
        legacyVolume.volumeQuality = HostVolumeQuality::Low;
        const bool isLegacySent =
            (m_session->SendRequest(std::move(legacyVolume)).status
                == HostAdmissionStatus::Accepted);
        std::optional<HostRenderViewState> legacyState;
        const auto legacyDeadline = std::chrono::steady_clock::now()
            + std::chrono::seconds(10);
        do {
            (void)SendTimer(endpoint->interactor);
            QApplication::processEvents();
            HostViewTarget legacyTarget;
            legacyTarget.viewId = "primary-3d";
            legacyState = m_session->GetRenderViewState(legacyTarget);
            if (legacyState
                && legacyState->volumeQuality == HostVolumeQuality::Low
                && legacyState->isoQuality == HostVolumeQuality::High) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < legacyDeadline);
        const bool isLegacyDefined =
            isLegacySent && legacyState
            && legacyState->volumeQuality == HostVolumeQuality::Low
            && legacyState->isoQuality == HostVolumeQuality::High;

        HostDataExportRequest exportRequest;
        exportRequest.outputPath = "volume-preview-cross";
        exportRequest.format = HostDataExportFormat::Raw;
        const bool isExportStable =
            (m_session->SendRequest(
                std::move(exportRequest)).status == HostAdmissionStatus::Accepted)
            && std::abs(
                endpoint->renderWindow
                    ->GetDesiredUpdateRate()
                    - GetRenderRate(false)) < 1e-12;
        std::cout
            << "BENCH_CROSS: slice=" << isSliceStable
            << " iso=" << isIsoStable
            << " legacy_diff=" << isLegacyDefined
            << " export=" << isExportStable
            << " stale_preview=0\n";
        areSamplesValid =
            isSliceStable && isIsoStable && isLegacyDefined
            && isExportStable && areSamplesValid;

        // A 完全分离后的 restore 契约：volumeQuality 只在 Volume 模式提交
        // applied 体渲染槽；切回 CompositeIsoSurface 只改 mode，不把
        // volumeQuality 带进 composite（Iso/composite 的 applied 质量保持
        // 事务性，见 QtHostViewTests “Iso modes accept requested quality
        // while applied state stays transactional”）。
        HostViewTarget restoreTarget;
        restoreTarget.viewId = "primary-3d";
        const auto preRestoreState =
            m_session->GetRenderViewState(restoreTarget);
        const bool isPreRestoreKnown = preRestoreState.has_value();
        const HostVolumeQuality restoreIsoExpected = preRestoreState
            ? preRestoreState->isoQuality : HostVolumeQuality::Auto;
        const auto waitRestoreState =
            [&](const HostRenderMode mode,
                const HostVolumeQuality volumeQuality,
                const std::optional<HostVolumeQuality> isoQuality,
                std::optional<HostRenderViewState>& state) {
            const auto deadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(10);
            do {
                (void)SendTimer(endpoint->interactor);
                QApplication::processEvents();
                HostViewTarget target;
                target.viewId = "primary-3d";
                state = m_session->GetRenderViewState(target);
                if (state
                    && state->viewMode == mode
                    && state->volumeQuality == volumeQuality
                    && (!isoQuality
                        || state->isoQuality == *isoQuality)) {
                    return true;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < deadline);
            return false;
        };
        const auto getRestoreMode =
            [](const std::optional<HostRenderViewState>& state) {
                return state ? static_cast<int>(state->viewMode) : -1;
            };
        const auto getRestoreVolume =
            [](const std::optional<HostRenderViewState>& state) {
                return state ? static_cast<int>(state->volumeQuality) : -1;
            };
        const auto getRestoreIso =
            [](const std::optional<HostRenderViewState>& state) {
                return state ? static_cast<int>(state->isoQuality) : -1;
            };

        // 阶段 1：Volume + Ultra，等 applied 体渲染槽真正到 Ultra。
        HostViewSetRequest volumeRestore;
        volumeRestore.targetView.viewId = "primary-3d";
        volumeRestore.mode = HostRenderMode::Volume;
        volumeRestore.volumeQuality = HostVolumeQuality::Ultra;
        const bool isVolumeRestoreSent =
            (m_session->SendRequest(std::move(volumeRestore)).status
                == HostAdmissionStatus::Accepted);
        std::optional<HostRenderViewState> volumeRestoreState;
        const bool isVolumeRestoreApplied = isVolumeRestoreSent
            && waitRestoreState(
                HostRenderMode::Volume,
                HostVolumeQuality::Ultra,
                std::nullopt,
                volumeRestoreState);
        std::cout
            << "BENCH_RESTORE: stage=volume"
            << " accepted=" << isVolumeRestoreSent
            << " applied=" << isVolumeRestoreApplied
            << " mode=" << getRestoreMode(volumeRestoreState)
            << " volume=" << getRestoreVolume(volumeRestoreState)
            << " iso=" << getRestoreIso(volumeRestoreState)
            << " rate="
            << endpoint->renderWindow->GetDesiredUpdateRate()
            << '\n';

        // 阶段 2：仅切 CompositeIsoSurface，不携带质量字段；
        // volume 槽应保持 Ultra，iso 槽应保持切换前的 applied 值。
        HostViewSetRequest compositeRestore;
        compositeRestore.targetView.viewId = "primary-3d";
        compositeRestore.mode = HostRenderMode::CompositeIsoSurface;
        const bool isCompositeRestoreSent =
            (m_session->SendRequest(std::move(compositeRestore)).status
                == HostAdmissionStatus::Accepted);
        std::optional<HostRenderViewState> compositeRestoreState;
        const bool isCompositeRestoreApplied = isCompositeRestoreSent
            && waitRestoreState(
                HostRenderMode::CompositeIsoSurface,
                HostVolumeQuality::Ultra,
                restoreIsoExpected,
                compositeRestoreState);
        const bool isRestoreRateOk = std::abs(
            endpoint->renderWindow->GetDesiredUpdateRate()
                - 0.001) < 1e-12;
        std::cout
            << "BENCH_RESTORE: stage=composite"
            << " accepted=" << isCompositeRestoreSent
            << " applied=" << isCompositeRestoreApplied
            << " mode=" << getRestoreMode(compositeRestoreState)
            << " volume=" << getRestoreVolume(compositeRestoreState)
            << " iso=" << getRestoreIso(compositeRestoreState)
            << " rate="
            << endpoint->renderWindow->GetDesiredUpdateRate()
            << " rate_ok=" << isRestoreRateOk
            << '\n';
        const bool isRestoreValid = isPreRestoreKnown
            && isVolumeRestoreApplied
            && isCompositeRestoreApplied
            && isRestoreRateOk;
        std::cout
            << "BENCH_RESTORE: result valid=" << isRestoreValid
            << " pre_iso_expected="
            << static_cast<int>(restoreIsoExpected)
            << " rate_ok=" << isRestoreRateOk
            << '\n';
        areSamplesValid = isRestoreValid && areSamplesValid;
        return areSamplesValid;
    }

    QVTKOpenGLNativeWidget* GetWidget() const
    {
        return m_widget.get();
    }

private:
    bool AttachRenderStats()
    {
        if (!m_renderWindow || m_renderTimingCallback
            || m_renderStartTag != 0 || m_renderEndTag != 0) {
            return false;
        }
        m_renderTimingCallback =
            vtkSmartPointer<vtkCallbackCommand>::New();
        m_renderTimingCallback->SetClientData(this);
        m_renderTimingCallback->SetCallback(
            &SessionFixture::OnRenderTiming);
        m_renderStartTag = m_renderWindow->AddObserver(
            vtkCommand::StartEvent, m_renderTimingCallback);
        m_renderEndTag = m_renderWindow->AddObserver(
            vtkCommand::EndEvent, m_renderTimingCallback);
        if (m_renderStartTag != 0 && m_renderEndTag != 0) {
            return true;
        }
        DetachRenderStats();
        return false;
    }

    bool DetachRenderStats()
    {
        if (m_renderWindow && m_renderStartTag != 0) {
            m_renderWindow->RemoveObserver(m_renderStartTag);
        }
        if (m_renderWindow && m_renderEndTag != 0) {
            m_renderWindow->RemoveObserver(m_renderEndTag);
        }
        m_renderStartTag = 0;
        m_renderEndTag = 0;
        if (m_renderTimingCallback) {
            m_renderTimingCallback->SetClientData(nullptr);
        }
        m_renderTimingCallback = nullptr;
        m_renderStarts.clear();
        return true;
    }

    bool ResetRenderStats()
    {
        if (!m_renderStarts.empty()) {
            return false;
        }
        m_renderStartCount = 0;
        m_renderEndCount = 0;
        m_renderTimesMs.clear();
        return true;
    }

    double GetRenderTimeMs(double percentile) const
    {
        if (m_renderTimesMs.empty()) {
            return 0.0;
        }
        auto values = m_renderTimesMs;
        std::sort(values.begin(), values.end());
        const auto rank = static_cast<std::size_t>(
            std::ceil(percentile * static_cast<double>(values.size())));
        const std::size_t index = std::min(
            values.size() - 1,
            rank > 0 ? rank - 1 : std::size_t{0});
        return values[index];
    }

    static void OnRenderTiming(
        vtkObject* caller,
        unsigned long eventId,
        void* clientData,
        void*)
    {
        auto* fixture = static_cast<SessionFixture*>(clientData);
        if (!fixture) {
            return;
        }
        if (eventId == vtkCommand::StartEvent) {
            fixture->m_lastRenderThread =
                std::this_thread::get_id();
            ++fixture->m_renderStartCount;
            fixture->m_renderStarts.push_back(
                std::chrono::steady_clock::now());
            return;
        }
        if (eventId != vtkCommand::EndEvent) {
            return;
        }

        ++fixture->m_renderEndCount;
        if (fixture->m_renderStarts.empty()) {
            return;
        }
        auto* renderWindow = vtkRenderWindow::SafeDownCast(caller);
        if (renderWindow) {
            // Render EndEvent 可能只表示 OpenGL 命令已提交。等待 GPU 完成，
            // 才能把 ray/image 采样量变化归因到本帧耗时。
            renderWindow->WaitForCompletion();
        }
        const auto startTime = fixture->m_renderStarts.back();
        fixture->m_renderStarts.pop_back();
        const auto duration = std::chrono::steady_clock::now()
            - startTime;
        fixture->m_renderTimesMs.push_back(
            std::chrono::duration<double, std::milli>(
                duration).count());
    }

    static void OnVtkError(
        vtkObject*, unsigned long, void* clientData, void* callData)
    {
        auto* fixture = static_cast<SessionFixture*>(clientData);
        if (!fixture) {
            return;
        }
        ++fixture->m_vtkErrorCount;
        if (callData) {
            fixture->m_vtkErrorText = static_cast<const char*>(callData);
        }
    }

    std::unique_ptr<QVTKOpenGLNativeWidget> m_widget;
    vtkSmartPointer<vtkGenericOpenGLRenderWindow> m_renderWindow;
    vtkSmartPointer<vtkCallbackCommand> m_renderTimingCallback;
    vtkSmartPointer<vtkCallbackCommand> m_errorCallback;
    std::unique_ptr<VtkAppHostSession> m_session;
    std::vector<std::chrono::steady_clock::time_point> m_renderStarts;
    std::vector<double> m_renderTimesMs;
    unsigned long m_renderStartTag{0};
    unsigned long m_renderEndTag{0};
    unsigned long m_errorTag{0};
    std::size_t m_renderStartCount{0};
    std::size_t m_renderEndCount{0};
    std::size_t m_vtkErrorCount{0};
    std::thread::id m_lastRenderThread;
    std::string m_vtkErrorText;
};

} // namespace

int main(int argc, char* argv[])
{
    // QVTK surface 格式必须早于 QApplication，和接入指南的构建链保持一致。
    QSurfaceFormat::setDefaultFormat(QVTKOpenGLNativeWidget::defaultFormat());
    QApplication app(argc, argv);

    if (QCoreApplication::arguments().contains(
            QStringLiteral("--scene-camera-controlled-v2"))) {
        const bool isControlledValid =
            BuildSceneCameraControlledV2Test();
        std::cout << (isControlledValid
            ? "CONTROLLED_SEQUENCE_OK: independent scene camera positive control v2\n"
            : "CONTROLLED_SEQUENCE_FAIL: independent scene camera positive control v2\n");
        return isControlledValid ? 0 : 21;
    }

    if (QCoreApplication::arguments().contains(
            QStringLiteral("--style-quality-only"))) {
        const bool isStyleQualityValid =
            BuildStyleQualityTest()
            && BuildSceneCameraTest()
            && BuildStyleDestroyTest()
            && BuildLeaseRetryTest();
        std::cout
            << (isStyleQualityValid
                ? "PASS: Style interaction quality lifecycle\n"
                : "FAIL: Style interaction quality lifecycle\n");
        return isStyleQualityValid ? 0 : 7;
    }

    if (!BuildTransferReturnTest()) {
        std::cerr
            << "FAIL: Complete transfer state was not propagated\n";
        return 3;
    }
    if (!BuildRenderSourceTest()) {
        std::cerr
            << "FAIL: Render sources were not isolated\n";
        return 4;
    }
    if (!BuildCompletionRetryTest() || !BuildCoordinatedFrameProtocolTest()) {
        std::cerr
            << "FAIL: Coordinated Session frame protocol changed\n";
        return 11;
    }
    if (!BuildInjectedInputContextTest()) {
        std::cerr
            << "FAIL: HostInjected input routing was not exclusive or synchronous\n";
        return 18;
    }
    if (!BuildTickStopTest()) {
        std::cerr << "FAIL: Reentrant tick Stop invalidated its active runtime\n";
        return 14;
    }
    if (!BuildSessionInputEndpointTest()) {
        std::cerr
            << "FAIL: Session input endpoint lifecycle or Feature routing changed\n";
        return 19;
    }
    if (!BuildSharedUploadProviderLifecycleTest()) {
        std::cerr
            << "FAIL: Shared upload provider Stop/reattach contract regressed\n";
        return 20;
    }
    if (!BuildStyleQualityTest()) {
        std::cerr
            << "FAIL: Style interaction quality lifecycle was not isolated\n";
        return 7;
    }
    if (!BuildSceneCameraTest()) {
        std::cerr << "FAIL: Scene Camera snapshot or rebind changed\n";
        return 10;
    }
    if (!BuildStyleDestroyTest()) {
        std::cerr
            << "FAIL: Destroyed style retained a live context callback\n";
        return 8;
    }
    if (!BuildLeaseRetryTest()) {
        std::cerr
            << "FAIL: Failed input stop released the Host runtime\n";
        return 9;
    }
    if (!BuildDefaultRenderTest()) {
        std::cerr << "FAIL: BuildSession unexpectedly rendered the Qt-owned window\n";
        return 5;
    }
    if (!BuildZoomRenderTest()) {
        std::cerr << "FAIL: Viewer2D zoom did not converge through one Timer render\n";
        return 6;
    }

    SessionFixture smoke;
    if (!smoke.BuildWindow()) {
        std::cerr << "FAIL: Qt Host window build\n";
        return 1;
    }

    const bool isInteractive =
        QCoreApplication::arguments().contains(QStringLiteral("--interactive"));
    const bool isVolumeBench =
        QCoreApplication::arguments().contains(
            QStringLiteral("--volume-benchmark"));
    int result{2};
    bool hasStarted{false};
    QObject::connect(smoke.GetWidget(), &QOpenGLWidget::frameSwapped, &app, [&]() {
        if (hasStarted) {
            return;
        }
        hasStarted = true;
        const bool isHostPassed = smoke.StartHost();
        const bool isBlendPassed =
            isHostPassed && smoke.GetBlendVisualValid();
        const bool isBenchPassed =
            !isVolumeBench
            || (isHostPassed && smoke.StartVolumeBench(120));
        const bool isPassed =
            isHostPassed && isBlendPassed && isBenchPassed;
        result = isPassed ? 0 : 3;
        if (!isHostPassed) {
            std::cerr << "FAIL: Qt Host endpoint setup\n";
        }
        else if (!isBlendPassed) {
            std::cerr
                << "FAIL: Composite visual baseline changed\n";
        }
        else if (!isBenchPassed) {
            std::cerr << "FAIL: Volume benchmark sample collection\n";
        }
        std::cout << (isPassed
            ? "PASS: Qt Host session endpoint binding\n"
            : "FAIL: Qt Host session endpoint binding\n");

        if (!isInteractive || !isPassed) {
            QTimer::singleShot(0, &app, [&]() {
                smoke.StopHost();
                QApplication::exit(result);
            });
        }
    });
    QTimer::singleShot(5000, &app, [&]() {
        if (!hasStarted) {
            std::cerr << "FAIL: QVTK first frame timeout\n";
            result = 4;
            smoke.StopHost();
            QApplication::exit(result);
        }
    });

    const int appResult = app.exec();
    smoke.StopHost();
    return appResult;
}
