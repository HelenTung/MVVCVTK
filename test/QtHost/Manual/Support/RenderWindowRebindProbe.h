// 测试用途：验证两个独立渲染窗口在同一 Qt OpenGL 上下文内交替绑定后，
// 切回已渲染窗口的首帧不会重传体纹理；仅用于 C2 会话切换门禁，不进入产品路径。
// GetContextCreationTime 是 vtkTimeStamp，只作事实记录；门禁用切换帧/静置帧/冷帧耗时，
// 并记录 Qt 上下文、共享组与 VTK 窗口指针作为身份证据。
// MVVCVTK_REBIND_DIMS=X,Y,Z 指定体素尺寸；MVVCVTK_REBIND_RAW 指向真实 RAW 时
// MVVCVTK_REBIND_TYPE 可取 UInt8/UInt16/Float32；未给 RAW 时按同尺寸合成体数据。
#pragma once
#include <QString>
namespace Manual {
// outputDir 写入 rebind-probe.csv 与 rebind-probe.log；rounds 为 A/B 交替轮数。
// 返回 0=门禁通过，1=门禁失败或渲染不可用，2=参数/环境/输入错误。
int RunRenderWindowRebindProbe(const QString& outputDir, int rounds);
}
