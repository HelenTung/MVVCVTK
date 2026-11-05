// 测试用途：验证两个独立渲染窗口在同一 Qt OpenGL 上下文内交替绑定后，
// 切回已渲染窗口的首帧不会重传体纹理；仅用于 C2 会话切换门禁，不进入产品路径。
#pragma once
#include <QString>
namespace Manual {
// outputDir 写入 rebind-probe.csv 与 rebind-probe.log；rounds 为 A/B 交替轮数。
// 返回 0=门禁通过，1=门禁失败或渲染不可用，2=参数/环境错误。
int RunRenderWindowRebindProbe(const QString& outputDir, int rounds);
}
