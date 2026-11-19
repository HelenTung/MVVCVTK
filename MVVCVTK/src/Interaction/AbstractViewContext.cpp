#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "Interaction/AbstractViewContext.h"
#include "../Render/Internal/IsoSurfaceShareWindowHook.h"

#include <vtkCamera.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOutputWindow.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#if defined(_WIN32)
#include <vtkWin32OpenGLRenderWindow.h>
#endif

#include <algorithm>
#include <limits>
#include <utility>

namespace {

void SetTransparencyEnvironment(vtkRenderer& renderer)
{
    renderer.SetUseDepthPeeling(1);
    renderer.SetMaximumNumberOfPeels(4);
    renderer.SetOcclusionRatio(0.0);
}

} // namespace

AbstractViewContext::AbstractViewContext()
    : m_renderer(vtkSmartPointer<vtkRenderer>::New())
    , m_renderWindow(vtkSmartPointer<vtkRenderWindow>::New())
{
    SetTransparencyEnvironment(*m_renderer.GetPointer());
    m_renderWindow->AddRenderer(m_renderer);
}

AbstractViewContext::~AbstractViewContext()
{
    if (GetIsOwnerThread() && m_renderWindow && m_renderer) {
        // 视图上下文销毁即窗口级失效，但只在能证明原生上下文 current 时
        // 释放 GL，否则只退役。先摘除 renderer：其 mapper 在释放链上归还
        // 共享引用，之后再做唯一一次失效扫描，刚归零的同代条目此时才有
        // 机会按真实上下文释放；避免在归还之前就不可逆退役。
        auto* context = vtkOpenGLRenderWindow::SafeDownCast(
            m_renderWindow.GetPointer());
        m_renderWindow->RemoveRenderer(m_renderer);
        if (context) {
            mvvcvtk_share_detail::InvalidateWindowForContext(
                context,
                mvvcvtk_share_detail::IsWindowContextCurrent(context));
        }
    }
}

bool AbstractViewContext::SetRenderWindow(
    vtkSmartPointer<vtkRenderWindow> renderWindow)
{
    if (!GetIsOwnerThread() || !renderWindow) return false;
    if (renderWindow.GetPointer() == m_renderWindow.GetPointer()) {
        return true;
    }
    if (m_renderWindow && m_renderer) {
        // 单个 renderer 换绑只解除本 context 与旧窗口的绑定，不得把整窗
        // 共享索引缓存当作旧窗销毁：同一外部窗口上其他 renderer 的条目
        // 仍须可用。仍在旧窗绘制的 mapper 由各自 RenderPiece 的窗口/
        // 代际校验归还并强制重建；窗口真正销毁由缓存自己的 DeleteEvent
        // 节点回收。
        m_renderWindow->RemoveRenderer(m_renderer);
    }
    m_renderWindow = std::move(renderWindow);
    if (m_renderer) {
        SetTransparencyEnvironment(*m_renderer.GetPointer());
        m_renderWindow->AddRenderer(m_renderer);
    }
    return true;
}

bool AbstractViewContext::SendRender()
{
    if (!GetIsOwnerThread() || !m_renderWindow) return false;
    // Generic 窗口由宿主建立上下文；原生窗口首次 Render 可以自行初始化。
    auto window = m_renderWindow;
    auto* genericWindow = vtkGenericOpenGLRenderWindow::SafeDownCast(window);
    if (!m_renderer || m_renderer->GetRenderWindow() != window.GetPointer()) return false;
    if (genericWindow && !genericWindow->GetReadyForRendering()) return false;
    if (genericWindow || !window->GetNeverRendered()) {
        const auto* size = m_renderer->GetSize();
        if (size[0] <= 0 || size[1] <= 0) return false;
    }

    struct RenderWatch final {
        vtkSmartPointer<vtkRenderWindow> window;
        vtkSmartPointer<vtkCallbackCommand> callback;
        unsigned long endTag = 0;
        unsigned long errorTag = 0;
        bool hasEnded = false;
        bool hasError = false;

        ~RenderWatch()
        {
            window->RemoveObserver(endTag);
            window->RemoveObserver(errorTag);
            callback->SetClientData(nullptr);
        }
    };
    RenderWatch watch;
    watch.window = window;
    watch.callback = vtkSmartPointer<vtkCallbackCommand>::New();
    watch.callback->SetClientData(&watch);
    watch.callback->SetCallback([](vtkObject*, unsigned long eventId,
        void* clientData, void* message) {
        auto& state = *static_cast<RenderWatch*>(clientData);
        if (eventId == vtkCommand::EndEvent) state.hasEnded = true;
        if (eventId == vtkCommand::ErrorEvent) {
            state.hasError = true;
            // VTK delivers macro diagnostics only to ErrorEvent observers
            // when installed. Keep the original text visible to the host.
            if (message) vtkOutputWindow::GetInstance()->DisplayErrorText(static_cast<const char*>(message));
        }
    });
    watch.endTag = window->AddObserver(vtkCommand::EndEvent, watch.callback);
    watch.errorTag = window->AddObserver(vtkCommand::ErrorEvent, watch.callback);
    window->Render();
    // EndEvent 只证明 VTK 绘制结束，不代表 GPU fence 或屏幕呈现。
    return watch.hasEnded && !watch.hasError;
}

bool AbstractViewContext::ResetCamera()
{
    if (!GetIsOwnerThread() || !m_renderer) return false;
    m_renderer->ResetCamera();
    return true;
}

std::optional<ViewCameraState>
AbstractViewContext::GetCameraState() const
{
    if (!GetIsOwnerThread() || !m_renderer
        || !m_renderer->GetActiveCamera()) {
        return std::nullopt;
    }
    auto* camera = m_renderer->GetActiveCamera();
    const auto* position = camera->GetPosition();
    const auto* focalPoint = camera->GetFocalPoint();
    const auto* viewUp = camera->GetViewUp();
    const auto* clippingRange = camera->GetClippingRange();
    if (!position || !focalPoint || !viewUp || !clippingRange) {
        return std::nullopt;
    }

    ViewCameraState state;
    std::copy_n(position, state.position.size(), state.position.begin());
    std::copy_n(
        focalPoint, state.focalPoint.size(), state.focalPoint.begin());
    std::copy_n(viewUp, state.viewUp.size(), state.viewUp.begin());
    std::copy_n(
        clippingRange,
        state.clippingRange.size(),
        state.clippingRange.begin());
    state.parallelScale = camera->GetParallelScale();
    state.viewAngle = camera->GetViewAngle();
    state.isParallel = camera->GetParallelProjection() != 0;
    return state;
}

bool AbstractViewContext::SetCameraState(
    const ViewCameraState& state)
{
    if (!GetIsOwnerThread() || !m_renderer
        || !m_renderer->GetActiveCamera()) {
        return false;
    }
    auto* camera = m_renderer->GetActiveCamera();
    camera->SetPosition(state.position.data());
    camera->SetFocalPoint(state.focalPoint.data());
    camera->SetViewUp(state.viewUp.data());
    camera->SetClippingRange(state.clippingRange.data());
    camera->SetParallelScale(state.parallelScale);
    camera->SetViewAngle(state.viewAngle);
    camera->SetParallelProjection(state.isParallel ? 1 : 0);
    return true;
}

vtkRenderer* AbstractViewContext::GetRenderer() const
{
    return GetIsOwnerThread() ? m_renderer.GetPointer() : nullptr;
}

vtkRenderWindow* AbstractViewContext::GetRenderWindow() const
{
    return GetIsOwnerThread() ? m_renderWindow.GetPointer() : nullptr;
}

bool AbstractViewContext::SetRenderAntialiasing(const bool isEnabled)
{
    if (!GetIsOwnerThread() || !m_renderer) return false;
    // FXAA 是渲染器级后处理，只供 3D 视图使用；切片灰度不做模糊。
    if (isEnabled) m_renderer->UseFXAAOn();
    else m_renderer->UseFXAAOff();
    return true;
}

bool AbstractViewContext::SetWindowSize(
    const int width,
    const int height)
{
    if (!GetIsOwnerThread() || !m_renderWindow) return false;
    m_renderWindow->SetSize(width, height);
    return true;
}

bool AbstractViewContext::SetWindowPosition(
    const int x,
    const int y)
{
    if (!GetIsOwnerThread() || !m_renderWindow) return false;
    m_renderWindow->SetPosition(x, y);
    return true;
}

bool AbstractViewContext::SetWindowTitle(const std::string& title)
{
    if (!GetIsOwnerThread() || !m_renderWindow) return false;
#if defined(_WIN32)
    auto* nativeWindow = vtkWin32OpenGLRenderWindow::SafeDownCast(m_renderWindow);
    if (nativeWindow && nativeWindow->GetWindowId()) {
        if (title.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
        std::wstring wideTitle;
        if (!title.empty()) {
            const auto length = static_cast<int>(title.size());
            const auto wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                title.data(), length, nullptr, 0);
            if (wideLength == 0) return false;
            wideTitle.resize(static_cast<std::size_t>(wideLength));
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                title.data(), length, wideTitle.data(), wideLength) != wideLength) return false;
        }
        // VTK 9.4 的 WM_SETTEXT 分支把消息参数当作 UTF-8 再解码。
        // 直接交给 Unicode 默认处理器，避免 A/W 消息转换后被二次解码。
        nativeWindow->vtkWindow::SetWindowName(title.c_str());
        return DefWindowProcW(nativeWindow->GetWindowId(), WM_SETTEXT, 0,
            reinterpret_cast<LPARAM>(wideTitle.c_str())) != 0;
    }
#endif
    m_renderWindow->SetWindowName(title.c_str());
    return true;
}

bool AbstractViewContext::SetRendererBackground(
    const BackgroundColor& background)
{
    if (!GetIsOwnerThread() || !m_renderer) return false;
    m_renderer->SetBackground(
        background.r, background.g, background.b);
    return true;
}

void AbstractViewContext::DispatchVTKEvent(
    vtkObject* caller,
    const unsigned long eventId,
    void* clientData,
    void* callData)
{
    auto* context = static_cast<AbstractViewContext*>(clientData);
    if (context) context->OnVTKEvent(caller, eventId, callData);
}

void AbstractViewContext::OnVTKEvent(
    vtkObject*,
    const unsigned long,
    void*)
{
}

bool AbstractViewContext::GetIsOwnerThread() const noexcept
{
    return m_ownerThread == std::this_thread::get_id();
}
