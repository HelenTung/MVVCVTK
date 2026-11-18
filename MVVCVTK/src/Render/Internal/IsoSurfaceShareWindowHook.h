#pragma once

class vtkOpenGLRenderWindow;

// 内部私有接口（不安装、不进入 SDK/SPI）：IsoSurface 索引缓冲缓存与窗口生命周期。
namespace mvvcvtk_share_detail {

// BaseVisualStrategy 在普通 RemoveViewProp（策略切换/候选回滚）期间置位。
// 窗口自身释放链不经过该作用域，Mapper 据此区分“普通归还”与“窗口级失效”。
bool IsOrdinaryPropDetachInProgress() noexcept;

// 窗口级失效：必须在 owner 线程调用。
// isContextCurrent=true 时当场释放该窗口“当前上下文代际”的无引用条目；
// 旧代际或 isContextCurrent=false 时只退役、不做任何 GL 调用。
// 任何情况下都不跨上下文析构 GL 对象。
void InvalidateWindowForContext(
    vtkOpenGLRenderWindow* window, bool isContextCurrent) noexcept;

} // namespace mvvcvtk_share_detail
