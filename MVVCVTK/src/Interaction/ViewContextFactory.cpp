#include "Interaction/ViewContextFactory.h"

#include "Interaction/DefaultNavigationPolicy.h"
#include "Interaction/InputCallbackHandler.h"
#include "Interaction/InteractionRouter.h"
#include "Interaction/TimeUpdateHandler.h"
#include "Interaction/ViewNavigationExecutor.h"
#include "Interaction/InputBindingMatch.h"
#include <set>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
namespace {
#if defined(_MSC_VER)
inline bool P2ProbeOn()
{
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, "MVVCVTK_P2PROBE") != 0 || !value) return false;
    const bool enabled = std::strcmp(value, "1") == 0;
    std::free(value);
    return enabled;
}
#else
inline bool P2ProbeOn()
{
    const char* value = std::getenv("MVVCVTK_P2PROBE");
    return value && std::strcmp(value, "1") == 0;
}
#endif
}


#include <vtkAxesActor.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkInteractorStyle.h>
#include <vtkInteractorStyleUser.h>
#include <vtkOrientationMarkerWidget.h>
#include <vtkProp3D.h>
#include <vtkPropPicker.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>

#include <array>
#include <cmath>
#include <limits>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>

namespace {

class SdkInputStyle final : public vtkInteractorStyleUser {
public:
    static SdkInputStyle* New() { return new SdkInputStyle; }
    vtkTypeMacro(SdkInputStyle,vtkInteractorStyleUser);
    // User style 无 Char observer 时仍回落到父类；字符动作只由 SDK 分发。
    void OnChar() override {}
};

// 统一输入先于 VTK widget/style；被 Feature 接管的事件不会再次修改 Prop。
constexpr double kObserverPriority = 1.0;
constexpr double kHostInjectedObserverPriority = 1.0;
// 这里只提高同一次 TimerEvent 内的 callback 顺序，不保证跨事件顺序。
constexpr double kTimerPriority = 1.0;
constexpr int kTimerIntervalMs = 33;

bool GetIsRoutedInputEvent(InteractionEventKind kind) noexcept
{
    switch (kind) {
    case InteractionEventKind::WheelForward:
    case InteractionEventKind::WheelBackward:
    case InteractionEventKind::PrimaryPress:
    case InteractionEventKind::PrimaryRelease:
    case InteractionEventKind::SecondaryPress:
    case InteractionEventKind::SecondaryRelease:
    case InteractionEventKind::MiddlePress:
    case InteractionEventKind::MiddleRelease:
    case InteractionEventKind::PointerMove:
    case InteractionEventKind::KeyPress:
    case InteractionEventKind::KeyRelease:
    case InteractionEventKind::TextInput:
        return true;
    default:
        return false;
    }
}

class BooleanGuard final
{
public:
    explicit BooleanGuard(bool& value) noexcept
        : m_value(value)
    {
        m_value = true;
    }

    ~BooleanGuard()
    {
        m_value = false;
    }

private:
    bool& m_value;
};

} // namespace

class StdViewContext final : public AbstractViewContext {
public:
    StdViewContext(InteractionPorts ports, bool isHostInjected,
        bool isHostDriven, const NavigationBindings* bindings);
    ~StdViewContext() override;
    static void RemoveContext(
        AbstractViewContext* context) noexcept;

    bool SetInteractionController(std::shared_ptr<InteractionController>,const std::string&) override;
    std::shared_ptr<ViewNavigation> GetNavigation() const override { if(!GetIsOwnerThread()||!m_navigation)return {};m_navigation->SetMode(m_currentMode);return m_navigation->GetNavigation(); }
    NavigationStatus SetNavigation(std::shared_ptr<ViewNavigation>) override;
    NavigationStatus TriggerNavigation(std::string_view id,const NavigationInput& input) override {
        if(!GetIsOwnerThread())return NavigationStatus::WrongThread;
        if(!m_navigation)return NavigationStatus::Unbound;m_navigation->SetMode(m_currentMode);return m_navigation->Trigger(id,input);
    }
    InteractionResult CancelCurrentCapture() override {
        if(!GetIsOwnerThread())return {true,true,false,InteractionFailureReason::StateRejected};
        if(!m_interactionRouter.GetHasCapture())return {};
        InteractionEvent cancel;cancel.eventKind=InteractionEventKind::Cancel;cancel.isUserCancel=true;
        cancel.viewId=m_viewId;cancel.vizMode=m_currentMode;cancel.toolMode=m_toolMode;
        return m_interactionRouter.CancelCurrentCapture(cancel);
    }
    bool ResetCamera() override { const bool result=AbstractViewContext::ResetCamera(); if(result&&m_navigation)m_navigation->ResetReference();return result; }
    bool SetInteractorReady() override;
    bool SetInputEnabled(bool isEnabled) override;
    bool GetIsInputIdle() const override;
    bool Start() override;
    bool StopInput() override;
    bool SetCameraStyle(VizMode mode) override;
    bool SetRenderWindow(
        vtkSmartPointer<vtkRenderWindow> renderWindow) override;
    bool SetOrientationAxesVisible(bool isVisible) override;
    bool GetOrientationAxesVisible() const override
    {
        return GetIsOwnerThread() && m_isAxesVisible;
    }
    bool SetToolMode(ToolMode mode) override;
    ToolMode GetToolMode() const override
    {
        return GetIsOwnerThread()
            ? m_toolMode : ToolMode::Navigation;
    }
    bool SetInputHandler(
        InteractionRouteCallback handler,
        std::vector<InteractionEventKind> eventKinds) override;
    bool ClearInputHandler() override;
    InteractionResult SendInput(
        const InteractionEvent& event) override;
    InteractionResult CancelInput(
        const InteractionCaptureKey& key) override;
    bool SetTimerHandler(std::function<void()> handler) override;
    bool ClearTimerHandler() override;
    vtkRenderWindowInteractor* GetInteractor() const override
    {
        return GetIsOwnerThread()
            ? m_interactor.GetPointer() : nullptr;
    }
    bool GetIsCreated() const noexcept
    {
        return m_isCreated;
    }

protected:
    void OnVTKEvent(
        vtkObject* caller,
        unsigned long eventId,
        void* callData) override;

private:
    bool AttachInteractor(
        vtkSmartPointer<vtkRenderWindowInteractor> interactor);
    bool AttachObservers();
    bool RemoveObservers();
    bool AttachTimer();
    bool RemoveTimer();
    bool BuildInteractionRouter();
    bool RebuildInteractionRouter(
        const InteractionRouteCallback& inputHandler,
        const std::vector<InteractionEventKind>& eventKinds);
    InteractionResult SendCancel(const InteractionEvent& event);
    bool SetInputStyle();
    double GetRenderRate(bool isInteracting) const noexcept;
    InteractionEventKind GetEventKind(unsigned long eventId) const;
    void BuildInteractionEvent(
        InteractionEvent& event,
        vtkRenderWindowInteractor* interactor,
        InteractionEventKind eventKind) const;

    std::string m_viewId;
    std::weak_ptr<InteractionController> m_controller;
    std::shared_ptr<ViewNavigationExecutor> m_navigation;
    const InteractionEvent* m_injectedEvent=nullptr;
    std::set<std::uint32_t> m_pressedKeys;
    InteractionPorts m_ports;
    vtkSmartPointer<vtkRenderWindowInteractor> m_interactor;
    vtkSmartPointer<vtkCallbackCommand> m_eventCallback;
    vtkSmartPointer<vtkPropPicker> m_picker;
    VizMode m_currentMode = VizMode::Volume;
    ToolMode m_toolMode = ToolMode::Navigation;
    NavigationBindings m_defaultBindings;
    const NavigationBindings* m_bindings = nullptr;
    InteractionRouter m_interactionRouter;
    std::vector<unsigned long> m_observerTags;
    unsigned long m_timerObserverTag = 0;
    int m_timerId = 0;
    bool m_isInteractorReady = false;
    bool m_isInputEnabled = false;
    bool m_isNavigationStopped = false;
    InteractionRouteCallback m_inputHandler;
    std::vector<InteractionEventKind> m_inputEventKinds;
    std::function<void()> m_timerHandler;
    vtkSmartPointer<vtkOrientationMarkerWidget> m_axesWidget;
    bool m_isAxesVisible = false;
    bool m_isCreated = false;
    bool m_isStyleInteracting = false;
    bool m_isStyleStateCleared = false;
    bool m_isStyleStopped = false;
    bool m_isStyleRateRestored = false;
    bool m_isCancellingStyle = false;
    const bool m_isHostInjected = false;
    const bool m_isHostDriven = false;
    bool m_oldEnableRender = true;
    double m_oldDesiredRate = 15.0;
    double m_oldStillRate = 0.0001;
    vtkSmartPointer<vtkRenderWindow> m_observedWindow;
    unsigned long m_windowObserverTag = 0;
    std::array<int, 2> m_windowSize{};
    bool m_isWindowReady = false;
    bool m_isSendingInput = false;
    bool m_hasInjectedResult = false;
    bool m_isRoutingInput=false;
    InteractionResult m_injectedResult;
};

std::shared_ptr<AbstractViewContext> CreateViewContext(
    InteractionPorts ports,
    const bool isHostInjected, const bool isHostDriven,
    const NavigationBindings* bindings)
{
    if (!ports.update || !ports.state
        || !ports.slice || !ports.model) {
        return nullptr;
    }
    std::shared_ptr<AbstractViewContext> context(
        new StdViewContext(std::move(ports), isHostInjected,
            isHostDriven, bindings),
        &StdViewContext::RemoveContext);
    const auto* value = static_cast<StdViewContext*>(context.get());
    return value->GetIsCreated() ? std::move(context) : nullptr;
}

StdViewContext::StdViewContext(
    InteractionPorts ports,
    const bool isHostInjected, const bool isHostDriven,
    const NavigationBindings* bindings)
    : m_ports(std::move(ports))
    , m_bindings(bindings ? bindings : &m_defaultBindings)
    , m_isHostInjected(isHostInjected)
    , m_isHostDriven(isHostDriven)
{
    if (m_renderWindow) {
        // 叠加层和透明材质都依赖稳定的 alpha/depth 行为。
        m_renderWindow->SetAlphaBitPlanes(1);
        m_renderWindow->SetMultiSamples(0);
    }

    m_picker = vtkSmartPointer<vtkPropPicker>::New();
    m_eventCallback = vtkSmartPointer<vtkCallbackCommand>::New();
    m_eventCallback->SetCallback(
        AbstractViewContext::DispatchVTKEvent);
    m_eventCallback->SetClientData(this);

    m_isCreated = AttachInteractor(
        vtkSmartPointer<vtkRenderWindowInteractor>::New());
}

StdViewContext::~StdViewContext()
{
    if (m_eventCallback) {
        m_eventCallback->SetClientData(nullptr);
    }
}

void StdViewContext::RemoveContext(
    AbstractViewContext* context) noexcept
{
    auto* value = static_cast<StdViewContext*>(context);
    if (!value) return;
    if (!value->GetIsOwnerThread() || !value->StopInput()) {
        // 正常 Session 路径必须在 owner thread 先 StopInput；这里仅是
        // 误用诊断。析构会先清空 callback clientData，不再为保命永久泄漏。
        std::cerr
            << "[Interaction] View context destroyed without owner-thread StopInput.\n";
    }
    delete value;
}

bool StdViewContext::AttachInteractor(
    vtkSmartPointer<vtkRenderWindowInteractor> interactor)
{
    if (!interactor) return false;

    // 1. 所有 tag、timer 和 handler 都属于旧绑定，先完整卸载。
    const bool wasReady = m_isInteractorReady;
    if (m_interactor) {
        InteractionEvent cancel;
        cancel.vizMode = m_currentMode;
        cancel.toolMode = m_toolMode;
        if (!SendCancel(cancel).isSucceeded) return false;
    }
    if (!RemoveTimer()) return false;
    if (!RemoveObservers()) {
        if (wasReady) (void)AttachTimer();
        return false;
    }
    if (!m_interactionRouter.ClearHandlers()) return false;
    m_isInteractorReady = false;

    // 2. 修复 window/interactor 双向关系，再恢复 style、pickable 与 axes。
    if (m_interactor && m_isHostDriven) {
        m_interactor->SetEnableRender(m_oldEnableRender);
        m_interactor->SetDesiredUpdateRate(m_oldDesiredRate);
        m_interactor->SetStillUpdateRate(m_oldStillRate);
    }
    m_interactor = std::move(interactor);
    m_oldEnableRender = m_interactor->GetEnableRender();
    m_oldDesiredRate = m_interactor->GetDesiredUpdateRate();
    m_oldStillRate = m_interactor->GetStillUpdateRate();
    if (m_isHostDriven) {
        m_interactor->EnableRenderOff();
        const double rate = m_renderWindow->GetDesiredUpdateRate();
        m_interactor->SetDesiredUpdateRate(rate);
        m_interactor->SetStillUpdateRate(rate);
    }
    if (m_renderWindow) {
        m_interactor->SetRenderWindow(m_renderWindow);
    }
    if (!SetInputStyle()) return false;

    if (m_axesWidget) {
        m_axesWidget->SetEnabled(0);
        m_axesWidget->SetInteractor(m_interactor);
        if (m_isAxesVisible) {
            m_axesWidget->SetEnabled(1);
            m_axesWidget->InteractiveOff();
        }
    }

    // 3. router 和 observer 只引用当前端口与当前 VTK 对象。
    if (wasReady) return SetInteractorReady();
    return BuildInteractionRouter() && AttachObservers();
}

bool StdViewContext::AttachObservers()
{
    if (!m_interactor || !m_eventCallback) return false;

    if (m_observerTags.empty()) {
        const std::array<unsigned long, 15> events = {
            vtkCommand::MouseWheelForwardEvent,
            vtkCommand::MouseWheelBackwardEvent,
            vtkCommand::LeftButtonPressEvent,
            vtkCommand::MouseMoveEvent,
            vtkCommand::LeftButtonReleaseEvent,
            vtkCommand::KeyPressEvent,
            vtkCommand::KeyReleaseEvent,
            vtkCommand::CharEvent,
            vtkCommand::ExitEvent,
            vtkCommand::RightButtonPressEvent,
            vtkCommand::RightButtonReleaseEvent,
        vtkCommand::MiddleButtonPressEvent,
        vtkCommand::MiddleButtonReleaseEvent,
            vtkCommand::RenderEvent,
            vtkCommand::WindowResizeEvent
        };

        m_observerTags.reserve(events.size());
        const double inputPriority = m_isHostInjected
            ? kHostInjectedObserverPriority : kObserverPriority;
        for (const auto eventId : events) {
            const auto tag = m_interactor->AddObserver(
                eventId, m_eventCallback, inputPriority);
            if (tag == 0) {
                (void)RemoveObservers();
                return false;
            }
            m_observerTags.push_back(tag);
        }
    }

    if (m_isHostDriven && m_windowObserverTag == 0) {
        m_observedWindow = m_renderWindow;
        const auto* size = m_renderWindow->GetSize();
        m_windowSize = {size[0], size[1]};
        auto* generic = vtkGenericOpenGLRenderWindow::SafeDownCast(m_renderWindow);
        m_isWindowReady = !generic || generic->GetReadyForRendering();
        m_windowObserverTag = m_observedWindow->AddObserver(
            vtkCommand::ModifiedEvent, m_eventCallback);
        if (m_windowObserverTag == 0) return false;
    }

    // Start/End 是当前 style 的事件；换 style 后必须重新挂载。
    auto* style = m_interactor->GetInteractorStyle();
    if (!style) return false;
    style->RemoveObservers(
        vtkCommand::StartInteractionEvent, m_eventCallback);
    style->RemoveObservers(
        vtkCommand::EndInteractionEvent, m_eventCallback);
    const auto startTag = style->AddObserver(
        vtkCommand::StartInteractionEvent,
        m_eventCallback,
        kObserverPriority);
    const auto endTag = style->AddObserver(
        vtkCommand::EndInteractionEvent,
        m_eventCallback,
        kObserverPriority);
    if (startTag != 0
        && endTag != 0) return true;

    (void)RemoveObservers();
    return false;
}

bool StdViewContext::RemoveObservers()
{
    // 调用方必须先通过 SendCancel 完成可重试的业务清理。
    if (m_isStyleInteracting) return false;

    if (m_interactor) {
        auto* style = m_interactor->GetInteractorStyle();
        if (style && m_eventCallback) {
            style->RemoveObservers(
                vtkCommand::StartInteractionEvent, m_eventCallback);
            style->RemoveObservers(
                vtkCommand::EndInteractionEvent, m_eventCallback);
        }
        for (const auto tag : m_observerTags) {
            if (tag != 0) m_interactor->RemoveObserver(tag);
        }
    }
    m_observerTags.clear();
    if (m_observedWindow && m_windowObserverTag != 0)
        m_observedWindow->RemoveObserver(m_windowObserverTag);
    m_windowObserverTag = 0;
    m_observedWindow = nullptr;
    if (m_renderWindow && !m_isHostDriven) {
        m_renderWindow->SetDesiredUpdateRate(
            GetRenderRate(false));
    }
    return true;
}

bool StdViewContext::AttachTimer()
{
    if (m_isHostDriven) return true;
    if (!m_interactor || !m_eventCallback) return false;

    const int oldTimerId = m_timerId;
    const unsigned long oldObserverTag = m_timerObserverTag;
    const int nextTimerId = oldTimerId != 0
        ? oldTimerId
        : m_interactor->CreateRepeatingTimer(kTimerIntervalMs);
    const unsigned long nextObserverTag = oldObserverTag != 0
        ? oldObserverTag
        : m_interactor->AddObserver(
            vtkCommand::TimerEvent,
            m_eventCallback,
            kTimerPriority);
    if (nextTimerId != 0 && nextObserverTag != 0) {
        m_timerId = nextTimerId;
        m_timerObserverTag = nextObserverTag;
        return true;
    }

    if (oldObserverTag == 0 && nextObserverTag != 0) {
        m_interactor->RemoveObserver(nextObserverTag);
    }
    if (oldTimerId == 0 && nextTimerId != 0
        && m_interactor->DestroyTimer(nextTimerId) == 0) {
        // 销毁失败时保留 timer id，StopInput 可以在同一 interactor 上重试。
        m_timerId = nextTimerId;
    }
    return false;
}

bool StdViewContext::RemoveTimer()
{
    // 先销毁 timer；失败时 observer/tag 均保留，原输入链仍可运行并重试。
    if (m_timerId != 0) {
        if (!m_interactor) return false;
        const int timerId = m_timerId;
        if (m_interactor->DestroyTimer(timerId) == 0) {
            // 外部已销毁 timer 时先记住物理事实、保留 observer；下一次
            // StopInput 只需完成剩余阶段。真正的销毁失败仍保留 id 重试。
            if (m_interactor->GetTimerDuration(timerId) == 0) {
                m_timerId = 0;
            }
            return false;
        }
        m_timerId = 0;
    }
    if (m_timerObserverTag != 0) {
        if (!m_interactor) return false;
        m_interactor->RemoveObserver(m_timerObserverTag);
        m_timerObserverTag = 0;
    }
    return true;
}

bool StdViewContext::SetInteractorReady()
{
    if (!GetIsOwnerThread() || !m_interactor) return false;
    const bool probeEnabled = P2ProbeOn();
    const auto probeTotal = std::chrono::steady_clock::now();
    auto probeMark = [&](const char* stage, std::chrono::steady_clock::time_point start) {
        if (!probeEnabled) return;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
        std::fprintf(stderr, "[P2PROBE] interactorStage view=%s stage=%s us=%lld\n",
            m_viewId.c_str(), stage, static_cast<long long>(us));
    };
    auto stageStart = std::chrono::steady_clock::now();
    if (m_isHostDriven) m_interactor->EnableRenderOff();
    probeMark("enableRenderOff", stageStart);
    stageStart = std::chrono::steady_clock::now();
    if (m_renderWindow) {
        m_interactor->SetRenderWindow(m_renderWindow);
    }
    probeMark("setRenderWindow", stageStart);
    stageStart = std::chrono::steady_clock::now();
    if (!m_interactor->GetInitialized()) {
        m_interactor->Initialize();
    }
    probeMark("initialize", stageStart);
    stageStart = std::chrono::steady_clock::now();
    const bool router = BuildInteractionRouter();
    probeMark("router", stageStart);
    bool observers = false;
    if (router) {
        stageStart = std::chrono::steady_clock::now();
        observers = AttachObservers();
        probeMark("observers", stageStart);
    } else if (probeEnabled) {
        std::fprintf(stderr, "[P2PROBE] interactorStage view=%s stage=observers skipped\n", m_viewId.c_str());
    }
    bool timer = false;
    if (router && observers) {
        stageStart = std::chrono::steady_clock::now();
        timer = AttachTimer();
        probeMark("timer", stageStart);
    } else if (probeEnabled) {
        std::fprintf(stderr, "[P2PROBE] interactorStage view=%s stage=timer skipped\n", m_viewId.c_str());
    }
    const bool isReady = router && observers && timer;
    if (probeEnabled) {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - probeTotal).count();
        std::fprintf(stderr, "[P2PROBE] interactorStage view=%s stage=total us=%lld\n",
            m_viewId.c_str(), static_cast<long long>(us));
    }
    m_isInteractorReady = isReady;
    if(isReady)m_isNavigationStopped=false;
    return isReady;
}

bool StdViewContext::GetIsInputIdle() const
{
    return GetIsOwnerThread() && m_interactionRouter.GetIsIdle()
        && !m_isStyleInteracting && !m_isSendingInput
        && !m_isCancellingStyle;
}

bool StdViewContext::SetInputEnabled(const bool isEnabled)
{
    if (!GetIsOwnerThread()
        || (isEnabled && !m_isInteractorReady)) {
        return false;
    }
    m_isInputEnabled = isEnabled;
    return true;
}

bool StdViewContext::BuildInteractionRouter()
{
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded) return false;
    return RebuildInteractionRouter(m_inputHandler, m_inputEventKinds);
}

bool StdViewContext::RebuildInteractionRouter(
    const InteractionRouteCallback& inputHandler,
    const std::vector<InteractionEventKind>& eventKinds)
{
    if (!m_ports.update || !m_ports.state
        || !m_ports.slice || !m_ports.model) {
        return false;
    }

    try {
        if(!m_navigation) m_navigation=std::make_shared<ViewNavigationExecutor>(m_ports,m_renderer.GetPointer(),[this]{const auto c=m_controller.lock();return GetIsOwnerThread()&&!m_isNavigationStopped&&(m_viewId.empty()||(c&&InteractionControllerAccess::GetIsValid(*c)));},[this]{return m_interactionRouter.GetHasCapture();});
        InteractionRouter candidate;
        // 顺序就是 FirstMatch 优先级；Timer 使用 Broadcast 单独处理。
        if (!m_isHostDriven && !candidate.AttachHandler(
                std::make_unique<TimeUpdateHandler>(
                    m_ports.update.get(), m_renderWindow.GetPointer()))) {
            return false;
        }

        if (inputHandler
            && !candidate.AttachHandler(
                std::make_unique<InputCallbackHandler>(
                    inputHandler, eventKinds))) {
            return false;
        }

        if (!candidate.AttachHandler(
                std::make_unique<DefaultNavigationPolicy>(
                    m_ports.state.get(),
                    m_ports.slice.get(),
                    m_ports.model.get(),
                    m_ports.update.get(),
                    m_picker.GetPointer(),
                    m_renderer.GetPointer(),
                    m_bindings))) {
            return false;
        }
        if(!candidate.AttachHandler(std::make_unique<ViewNavigationHandler>(m_navigation,*m_bindings)))return false;
        m_interactionRouter = std::move(candidate);
        return true;
    }
    catch (...) {
        return false;
    }
}

bool StdViewContext::SetInputStyle()
{
    if (!m_interactor) return false;

    if (m_ports.model) {
        auto* mainProp = m_ports.model->GetMainProp();
        if (mainProp) {
            mainProp->SetPickable(
                m_toolMode == ToolMode::ModelTransform);
        }
    }

    m_interactor->SetInteractorStyle(vtkSmartPointer<SdkInputStyle>::New());
    return true;
}

bool StdViewContext::SetRenderWindow(
    vtkSmartPointer<vtkRenderWindow> renderWindow)
{
    if (!GetIsOwnerThread() || !renderWindow) return false;
    if (renderWindow.GetPointer() == m_renderWindow.GetPointer()) {
        return true;
    }
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded) return false;
    const auto oldWindow = m_renderWindow;
    const auto oldInteractor = m_interactor;
    const bool wasReady = m_isInteractorReady;
    vtkSmartPointer<vtkRenderWindowInteractor> interactor =
        m_interactor;
    if (renderWindow->GetInteractor()) {
        interactor = renderWindow->GetInteractor();
    }

    if (!AbstractViewContext::SetRenderWindow(
            std::move(renderWindow))) {
        return false;
    }

    m_renderWindow->SetAlphaBitPlanes(1);
    m_renderWindow->SetMultiSamples(0);
    if (AttachInteractor(std::move(interactor))) return true;

    // Context 自己保证换绑失败不遗留半绑定；Host 仍负责 Render port
    // 失败时的跨端口事务回滚。
    (void)AbstractViewContext::SetRenderWindow(oldWindow);
    const bool isRolledBack = AttachInteractor(oldInteractor)
        && (!wasReady || SetInteractorReady());
    if (!isRolledBack) {
        // 回滚也失败时不再伪装成可交互 Context；Registry 会将该 View
        // 标记为 unavailable，Session StopPending 统一保留并重试。
        (void)StopInput();
        m_isInteractorReady = false;
    }
    return false;
}

bool StdViewContext::Start()
{
    if (m_isHostDriven) return false;
    if (!GetIsOwnerThread()
        || !m_renderWindow || !m_interactor) {
        return false;
    }
    if (!m_isInteractorReady && !SetInteractorReady()) return false;

    m_isInputEnabled = true;
    m_interactor->Start();
    return true;
}

bool StdViewContext::StopInput()
{
    if (!GetIsOwnerThread()) return false;
    // P0 先关闭业务 admission；底层 timer/observer 清理失败也不得继续接收输入。
    m_isInputEnabled = false;
    m_isNavigationStopped = true;
    if(m_navigation)m_navigation->SetPointerPosition(std::nullopt);
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded) return false;
    if (!RemoveTimer()) return false;
    if (!RemoveObservers()) return false;
    if (!m_interactionRouter.ClearHandlers()) return false;
    m_isInteractorReady = false;
    if (m_isHostDriven && m_interactor) {
        m_interactor->SetEnableRender(m_oldEnableRender);
        m_interactor->SetDesiredUpdateRate(m_oldDesiredRate);
        m_interactor->SetStillUpdateRate(m_oldStillRate);
    }
    return true;
}

bool StdViewContext::SetCameraStyle(const VizMode mode)
{
    if (!GetIsOwnerThread() || !m_interactor) return false;
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded) return false;
    const VizMode oldMode = m_currentMode;
    const bool isObserverRemoved = RemoveObservers();
    if (!isObserverRemoved) {
        if (!AttachObservers()) (void)StopInput();
        return false;
    }

    m_currentMode = mode;
    const bool isStyleSet = SetInputStyle() && AttachObservers();
    if (isStyleSet) {
        if(const auto c=m_controller.lock())InteractionControllerAccess::SetViewClass(*c,m_viewId,
            mode==VizMode::SliceTop_down||mode==VizMode::SliceFront_back||mode==VizMode::SliceLeft_right?InteractionViewClass::Slice:InteractionViewClass::ThreeD);
        return true;
    }

    // style/observer 是一个提交单元；失败时恢复旧 mode 与旧 style。
    (void)RemoveObservers();
    m_currentMode = oldMode;
    if (!SetInputStyle() || !AttachObservers()) {
        (void)StopInput();
    }
    return false;
}

bool StdViewContext::SetOrientationAxesVisible(
    const bool isVisible)
{
    if (!GetIsOwnerThread()
        || (isVisible && !m_interactor)) {
        return false;
    }

    m_isAxesVisible = isVisible;
    if (!isVisible) {
        if (m_axesWidget) m_axesWidget->SetEnabled(0);
        return true;
    }

    if (!m_axesWidget) {
        auto axes = vtkSmartPointer<vtkAxesActor>::New();
        m_axesWidget =
            vtkSmartPointer<vtkOrientationMarkerWidget>::New();
        m_axesWidget->SetOrientationMarker(axes);
        m_axesWidget->SetViewport(0.0, 0.0, 0.2, 0.2);
    }
    m_axesWidget->SetInteractor(m_interactor);
    m_axesWidget->SetEnabled(1);
    m_axesWidget->InteractiveOff();
    return true;
}

bool StdViewContext::SetToolMode(const ToolMode mode)
{
    if (!GetIsOwnerThread()
        || !m_interactor || !m_ports.update) {
        return false;
    }
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded) return false;

    const ToolMode oldMode = m_toolMode;
    const bool isObserverRemoved = RemoveObservers();
    if (!isObserverRemoved) {
        if (!AttachObservers()) (void)StopInput();
        return false;
    }

    m_toolMode = mode;
    if (SetInputStyle()
        && AttachObservers()
        && m_ports.update->SetRenderNeeded()) {
        return true;
    }

    // dirty 拒绝也属于失败；恢复旧 tool/style，避免返回 false 后遗留新模式。
    (void)RemoveObservers();
    m_toolMode = oldMode;
    if (!SetInputStyle() || !AttachObservers()) {
        (void)StopInput();
    }
    return false;
}

bool StdViewContext::SetInputHandler(
    InteractionRouteCallback handler,
    std::vector<InteractionEventKind> eventKinds)
{
    if (!GetIsOwnerThread() || !handler) return false;
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded
        || !RebuildInteractionRouter(handler, eventKinds)) {
        return false;
    }
    m_inputHandler = std::move(handler);
    m_inputEventKinds = std::move(eventKinds);
    return true;
}

InteractionResult StdViewContext::SendCancel(
    const InteractionEvent& event)
{
    InteractionResult result;
    try {
        result = m_interactionRouter.SendCancel(event);
    }
    catch (...) {
        return {
            true,
            true,
            false,
            InteractionFailureReason::CleanupRejected };
    }
    if (!result.isSucceeded || !m_isStyleInteracting) {
        return result;
    }

    const InteractionSource source{ "ViewContext", "CameraStyle" };
    try {
        if (!m_isStyleStateCleared) {
            if (!m_ports.state
                || !m_ports.state->SetInteracting(source, false)) {
                result.isHandled = true;
                result.isSucceeded = false;
                result.failureReason =
                    InteractionFailureReason::CleanupRejected;
                return result;
            }
            m_isStyleStateCleared = true;
        }
        if (!m_isStyleStopped) {
            auto* style = m_interactor
                ? vtkInteractorStyle::SafeDownCast(
                    m_interactor->GetInteractorStyle())
                : nullptr;
            if (style) {
                BooleanGuard guard(m_isCancellingStyle);
                style->StopState();
            }
            m_isStyleStopped = true;
        }
        if (!m_isStyleRateRestored) {
            if (m_ports.update) (void)m_ports.update->SetInteractionPhase();
            if (m_renderWindow && !m_isHostDriven) {
                m_renderWindow->SetDesiredUpdateRate(GetRenderRate(false));
            }
            m_isStyleRateRestored = true;
        }
        if (!m_ports.update || !m_ports.update->SetRenderNeeded()) {
            result.isHandled = true;
            result.isSucceeded = false;
            result.failureReason =
                InteractionFailureReason::RenderRejected;
            return result;
        }
    }
    catch (...) {
        result.isHandled = true;
        result.isSucceeded = false;
        result.failureReason =
            InteractionFailureReason::CleanupRejected;
        return result;
    }
    m_isStyleInteracting = false;
    m_isStyleStateCleared = false;
    m_isStyleStopped = false;
    m_isStyleRateRestored = false;
    result.isHandled = true;
    return result;
}

InteractionResult StdViewContext::SendInput(
    const InteractionEvent& event)
{
    const auto getFailure = []() {
        return InteractionResult{
            true,
            true,
            false,
            InteractionFailureReason::StateRejected };
    };
    if (!GetIsOwnerThread()
        || !m_isInteractorReady || !m_interactor
        || m_isSendingInput) {
        return getFailure();
    }
    if (event.eventKind == InteractionEventKind::Cancel) {
        m_pressedKeys.clear();if(const auto c=m_controller.lock())InteractionControllerAccess::ClearKeys(*c,m_viewId);
        return SendCancel(event);
    }
    if (!m_isInputEnabled||!m_isHostInjected) return getFailure();
    if(event.area!=InputArea::View&&event.area!=InputArea::Application)return {};
    int displayX=event.x,displayY=event.y;
    if(event.displayPosition) {
        const double x=std::round((*event.displayPosition)[0]),y=std::round((*event.displayPosition)[1]);
        if(!std::isfinite(x)||!std::isfinite(y)||x<std::numeric_limits<int>::min()||x>std::numeric_limits<int>::max()
            ||y<std::numeric_limits<int>::min()||y>std::numeric_limits<int>::max())return getFailure();
        displayX=static_cast<int>(x);displayY=static_cast<int>(y);
    }
    struct InjectGuard { const InteractionEvent*& slot; InjectGuard(const InteractionEvent*& s,const InteractionEvent& e):slot(s){slot=&e;} ~InjectGuard(){slot=nullptr;} };
    InjectGuard original(m_injectedEvent,event);

    m_interactor->SetEventInformation(
        displayX,
        displayY,
        event.isCtrlDown ? 1 : 0,
        event.isShiftDown ? 1 : 0,
        event.keyCode,
        0,
        event.keySym.c_str());
    m_interactor->SetAltKey(event.isAltDown ? 1 : 0);
    m_hasInjectedResult = false;
    m_injectedResult = {};

    try {
        BooleanGuard guard(m_isSendingInput);
        switch (event.eventKind) {
        case InteractionEventKind::WheelForward:
            m_interactor->MouseWheelForwardEvent();
            break;
        case InteractionEventKind::WheelBackward:
            m_interactor->MouseWheelBackwardEvent();
            break;
        case InteractionEventKind::PrimaryPress:
            m_interactor->LeftButtonPressEvent();
            break;
        case InteractionEventKind::PrimaryRelease:
            m_interactor->LeftButtonReleaseEvent();
            break;
        case InteractionEventKind::SecondaryPress:
            m_interactor->RightButtonPressEvent();
            break;
        case InteractionEventKind::SecondaryRelease:
            m_interactor->RightButtonReleaseEvent();
            break;
        case InteractionEventKind::MiddlePress: m_interactor->MiddleButtonPressEvent();break;
        case InteractionEventKind::MiddleRelease: m_interactor->MiddleButtonReleaseEvent();break;
        case InteractionEventKind::PointerMove:
            m_interactor->MouseMoveEvent();
            break;
        case InteractionEventKind::KeyPress:
            m_interactor->KeyPressEvent();
            break;
        case InteractionEventKind::KeyRelease:
            m_interactor->KeyReleaseEvent();
            break;
        case InteractionEventKind::TextInput:
            m_interactor->CharEvent();
            break;
        default:
            return getFailure();
        }
    }
    catch (...) {
        return getFailure();
    }
    return m_hasInjectedResult ? m_injectedResult : getFailure();
}

InteractionResult StdViewContext::CancelInput(
    const InteractionCaptureKey& key)
{
    if (!GetIsOwnerThread()) {
        return {
            true,
            true,
            false,
            InteractionFailureReason::StateRejected };
    }
    InteractionEvent event;
    event.eventKind = InteractionEventKind::Cancel;
    event.vizMode = m_currentMode;
    event.toolMode = m_toolMode;
    return m_interactionRouter.CancelCapture(key, event);
}

bool StdViewContext::ClearInputHandler()
{
    if (!GetIsOwnerThread()) return false;
    InteractionEvent cancel;
    cancel.vizMode = m_currentMode;
    cancel.toolMode = m_toolMode;
    if (!SendCancel(cancel).isSucceeded) return false;
    const InteractionRouteCallback emptyHandler;
    const std::vector<InteractionEventKind> emptyKinds;
    if (!RebuildInteractionRouter(emptyHandler, emptyKinds)) {
        return false;
    }
    m_inputHandler = nullptr;
    m_inputEventKinds.clear();
    return true;
}

bool StdViewContext::SetTimerHandler(std::function<void()> handler)
{
    if (!GetIsOwnerThread() || !handler) return false;
    m_timerHandler = std::move(handler);
    return true;
}

bool StdViewContext::ClearTimerHandler()
{
    if (!GetIsOwnerThread()) return false;
    m_timerHandler = nullptr;
    return true;
}

InteractionEventKind StdViewContext::GetEventKind(
    const unsigned long eventId) const
{
    switch (eventId) {
    case vtkCommand::TimerEvent:
        return InteractionEventKind::Timer;
    case vtkCommand::MouseWheelForwardEvent:
        return InteractionEventKind::WheelForward;
    case vtkCommand::MouseWheelBackwardEvent:
        return InteractionEventKind::WheelBackward;
    case vtkCommand::LeftButtonPressEvent:
        return InteractionEventKind::PrimaryPress;
    case vtkCommand::LeftButtonReleaseEvent:
        return InteractionEventKind::PrimaryRelease;
    case vtkCommand::RightButtonPressEvent:
        return InteractionEventKind::SecondaryPress;
    case vtkCommand::RightButtonReleaseEvent:
        return InteractionEventKind::SecondaryRelease;
    case vtkCommand::MiddleButtonPressEvent:return InteractionEventKind::MiddlePress;
    case vtkCommand::MiddleButtonReleaseEvent:return InteractionEventKind::MiddleRelease;
    case vtkCommand::MouseMoveEvent:
        return InteractionEventKind::PointerMove;
    case vtkCommand::KeyPressEvent:
        return InteractionEventKind::KeyPress;
    case vtkCommand::KeyReleaseEvent:
        return InteractionEventKind::KeyRelease;
    case vtkCommand::CharEvent:
        return InteractionEventKind::TextInput;
    case vtkCommand::InteractionEvent:
        return InteractionEventKind::ViewInteraction;
    case vtkCommand::ExitEvent:
        return InteractionEventKind::Exit;
    default:
        return InteractionEventKind::None;
    }
}

void StdViewContext::BuildInteractionEvent(
    InteractionEvent& event,
    vtkRenderWindowInteractor* interactor,
    const InteractionEventKind eventKind) const
{
    if(m_injectedEvent&&m_injectedEvent->eventKind==eventKind)event=*m_injectedEvent;
    event.viewId=m_viewId;
    event.eventKind = eventKind;
    const int* position = interactor->GetEventPosition();
    if (position) {
        event.x = position[0];
        event.y = position[1];
    }

    event.isShiftDown = interactor->GetShiftKey() != 0;
    event.isCtrlDown = interactor->GetControlKey() != 0;
    event.isAltDown = interactor->GetAltKey() != 0;
    event.keyCode = interactor->GetKeyCode();
    event.keySym = interactor->GetKeySym()
        ? interactor->GetKeySym()
        : "";
    if(!m_injectedEvent)event.isAutoRepeat=interactor->GetRepeatCount()!=0;
    event.vizMode = m_currentMode;
    event.toolMode = m_toolMode;
}

void StdViewContext::OnVTKEvent(
    vtkObject* caller,
    const unsigned long eventId,
    void* callData)
{
    if (!GetIsOwnerThread()) return;
    if (m_eventCallback) m_eventCallback->AbortFlagOff();

    if (m_isHostDriven && caller == m_observedWindow
        && eventId == vtkCommand::ModifiedEvent) {
        const auto* size = m_observedWindow->GetSize();
        const std::array<int, 2> nextSize{size[0], size[1]};
        auto* generic = vtkGenericOpenGLRenderWindow::SafeDownCast(m_observedWindow);
        const bool isReady = !generic || generic->GetReadyForRendering();
        const bool hasChanged = nextSize != m_windowSize
            || (isReady && !m_isWindowReady);
        m_windowSize = nextSize;
        m_isWindowReady = isReady;
        if (hasChanged && m_ports.update)
            (void)m_ports.update->SetRenderNeeded();
        return;
    }
    if (m_isHostDriven && (eventId == vtkCommand::RenderEvent
        || eventId == vtkCommand::WindowResizeEvent)) {
        if (m_ports.update) (void)m_ports.update->SetRenderNeeded();
        return;
    }

    if (eventId == vtkCommand::TimerEvent) {
        if (!callData || m_timerId == 0
            || *static_cast<const int*>(callData) != m_timerId) {
            return;
        }
    }
    const auto eventKind = GetEventKind(eventId);
    if(GetIsRoutedInputEvent(eventKind)&&!m_isInputEnabled){if(m_eventCallback)m_eventCallback->SetAbortFlag(1);return;}
    // 注入模式在启动前也保持原生事件隔离；关闭门禁不能让重复事件下落到 VTK。
    if (m_isHostInjected && !m_isSendingInput
        && GetIsRoutedInputEvent(eventKind)) {
        if (m_eventCallback) m_eventCallback->SetAbortFlag(1);
        return;
    }
    if (!m_isInputEnabled) return;
    // Session 为每个 View 安装唯一 frame handler。存在该 handler 时，
    // Timer 不再进入单 View TimeUpdateHandler，避免同一心跳重复 apply/render。
    if (eventId == vtkCommand::TimerEvent && m_timerHandler) {
        try { m_timerHandler(); }
        catch (...) {}
        return;
    }

    auto* style = vtkInteractorStyle::SafeDownCast(caller);
    const bool isStyleBoundary = style
        && (eventId == vtkCommand::StartInteractionEvent
            || eventId == vtkCommand::EndInteractionEvent);
    if (isStyleBoundary) {
        if (m_isCancellingStyle) return;
        if (!m_ports.state || !m_ports.update || !m_interactor
            || style != m_interactor->GetInteractorStyle()) {
            return;
        }

        const InteractionSource source{
            "ViewContext", "CameraStyle"
        };
        if (eventId == vtkCommand::StartInteractionEvent) {
            // VTK style 自己负责每次相机变换后的即时 Render。这里只发布
            // 交互边界并置一次 dirty，避免把整段拖动改造成 Timer 补帧。
            if (m_isStyleInteracting) return;
            if (!m_ports.state->SetInteracting(source, true)) return;
            m_isStyleInteracting = true;
            m_isStyleStateCleared = false;
            m_isStyleStopped = false;
            m_isStyleRateRestored = false;
            (void)m_ports.update->SetInteractionPhase();
            if (m_renderWindow && !m_isHostDriven) {
                m_renderWindow->SetDesiredUpdateRate(
                    GetRenderRate(true));
            }
            (void)m_ports.update->SetRenderNeeded();
            return;
        }
        if (eventId == vtkCommand::EndInteractionEvent) {
            if (!m_isStyleInteracting) return;
            if (!m_isStyleStateCleared) {
                if (!m_ports.state->SetInteracting(source, false)) return;
                m_isStyleStateCleared = true;
            }
            if (!m_isStyleRateRestored) {
                (void)m_ports.update->SetInteractionPhase();
                if (m_renderWindow && !m_isHostDriven) {
                    m_renderWindow->SetDesiredUpdateRate(
                        GetRenderRate(false));
                }
                m_isStyleRateRestored = true;
            }
            // 最终静止质量仍由一次 heartbeat 收口；拖动过程不再按
            // MouseMove 重复置脏或等待 Timer 才显示。
            if (m_ports.update->SetRenderNeeded()) {
                m_isStyleInteracting = false;
                m_isStyleStateCleared = false;
                m_isStyleStopped = false;
                m_isStyleRateRestored = false;
            }
            return;
        }
    }

    if (eventKind == InteractionEventKind::Exit) {
        (void)StopInput();
        return;
    }
    if (eventKind == InteractionEventKind::None) return;

    auto* interactor =
        vtkRenderWindowInteractor::SafeDownCast(caller);
    if (!interactor) return;

    if(GetIsRoutedInputEvent(eventKind)&&m_isRoutingInput){if(m_eventCallback)m_eventCallback->SetAbortFlag(1);return;}
    BooleanGuard routing(m_isRoutingInput);
    InteractionEvent event;
    BuildInteractionEvent(event, interactor, eventKind);
    // 在捕获分发前保存 display 坐标；业务捕获期间也不丢失最新指针位置。
    if(m_navigation&&event.area==InputArea::View&&GetIsRoutedInputEvent(eventKind)
        &&eventKind!=InteractionEventKind::KeyPress&&eventKind!=InteractionEventKind::KeyRelease&&eventKind!=InteractionEventKind::TextInput)
        m_navigation->SetPointerPosition(event.displayPosition.value_or(std::array<double,2>{static_cast<double>(event.x),static_cast<double>(event.y)}),event.displayScale);
    bool releasedHandled=false;
    if(const auto c=m_controller.lock())releasedHandled=InteractionControllerAccess::PrepareKeyEvent(*c,event);
    else if(eventKind==InteractionEventKind::KeyPress) {
        const auto key=InputBindingMatch::GetKey(event);if(!m_pressedKeys.insert(key).second)event.isAutoRepeat=true;
    } else if(eventKind==InteractionEventKind::KeyRelease)m_pressedKeys.erase(InputBindingMatch::GetKey(event));
    if(releasedHandled){if(m_isSendingInput){m_injectedResult={true,true,true};m_hasInjectedResult=true;}if(m_eventCallback)m_eventCallback->SetAbortFlag(1);return;}
    if(const auto controller=m_controller.lock();controller&&InteractionControllerAccess::GetCancelMatched(*controller,event)&&m_interactionRouter.GetHasCapture()) {
        event.isUserCancel=true;
        InteractionControllerAccess::SetKeyHandled(*controller,event,true);
        const auto result=m_interactionRouter.CancelCurrentCapture(event);
        if(m_isSendingInput){m_injectedResult=result;m_hasInjectedResult=true;}
        if(m_eventCallback)m_eventCallback->SetAbortFlag(1);
        return;
    }
    const auto dispatchMode =
        eventKind == InteractionEventKind::Timer
        ? RouterDispatchMode::Broadcast
        : RouterDispatchMode::FirstMatch;
    InteractionResult result;
    try {
        result = m_interactionRouter.Dispatch(event, dispatchMode);
    }
    catch (...) {
        result = {
            true,
            true,
            false,
            InteractionFailureReason::StateRejected };
    }
    if(const auto c=m_controller.lock())InteractionControllerAccess::SetKeyHandled(*c,event,result.isHandled);
    if (m_isSendingInput&&m_injectedEvent&&eventKind==m_injectedEvent->eventKind) {
        m_injectedResult = result;
        m_hasInjectedResult = true;
    }

    if (result.isPropagationStopped && m_eventCallback) {
        m_eventCallback->SetAbortFlag(1);
    }
}

double StdViewContext::GetRenderRate(
    const bool isInteracting) const noexcept
{
    constexpr double staticRate = 0.001;
    constexpr double fastRate = 15.0;
    return isInteracting ? fastRate : staticRate;
}

bool StdViewContext::SetInteractionController(std::shared_ptr<InteractionController> c,const std::string& id) {
    if(!GetIsOwnerThread()||!c||id.empty())return false;
    m_controller=c;m_viewId=id;m_defaultBindings.SetController(c,id);m_bindings=&m_defaultBindings;
    InteractionControllerAccess::SetViewClass(*c,id,m_currentMode==VizMode::SliceTop_down||m_currentMode==VizMode::SliceFront_back||m_currentMode==VizMode::SliceLeft_right?InteractionViewClass::Slice:InteractionViewClass::ThreeD);
    return true;
}
NavigationStatus StdViewContext::SetNavigation(std::shared_ptr<ViewNavigation> n) {
    if(!GetIsOwnerThread())return NavigationStatus::WrongThread;
    if(!m_navigation)return NavigationStatus::Unbound;
    if(n&&n==m_navigation->GetNavigation())return NavigationStatus::Applied;
    if(m_navigation->GetIsActive()) {
        InteractionEvent event;event.eventKind=InteractionEventKind::Cancel;
        if(!m_interactionRouter.CancelCapture(m_navigation->GetCaptureKey(),event).isSucceeded)return NavigationStatus::Failed;
    }
    return m_navigation->SetNavigation(std::move(n));
}
