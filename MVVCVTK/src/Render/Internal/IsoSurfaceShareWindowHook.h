#pragma once

class vtkOpenGLRenderWindow;

// 内部私有接口（不安装、不进入 SDK/SPI）：IsoSurface 索引缓冲缓存与窗口生命周期。
namespace mvvcvtk_share_detail {

// 目标窗口的原生 GL context 是否“可证明为当前”：
// - 原生窗口直接使用驱动查询（如 WGL 当前上下文比较）；
// - Generic(Qt) 窗口查询前先把 CurrentStatus 置 false，只有本次
//   WindowIsCurrentEvent 的宿主回调主动写回 true 才判 current；无答复、
//   仅 AnyEvent 旁听或观察者已被移除一律 false（fail-closed）。
bool IsWindowContextCurrent(vtkOpenGLRenderWindow* window) noexcept;

// 窗口级失效：必须在 owner 线程调用。
// isContextCurrent 必须来自 IsWindowContextCurrent()；true 时当场释放该
// 窗口“当前上下文代际”的无引用条目，旧代际或 false 时只退役、不做任何
// GL 调用。任何情况下都不跨上下文析构 GL 对象。
void InvalidateWindowForContext(
    vtkOpenGLRenderWindow* window, bool isContextCurrent) noexcept;

} // namespace mvvcvtk_share_detail
