// 测试用途：Stage-15.3 真实鼠标点击兼容垫片（隐藏规范控件 → 揭示镜像，最后才程序化回退）。
#pragma once
#include <QString>
#include <functional>

class QWidget;

namespace Manual {
using VgmaxLog = std::function<void(const QString&)>;
// 目标可见时走原真实鼠标点击；隐藏时先尝试切页/打开代理弹窗并点击可见镜像；
// 无镜像时对按钮回退 target->click()，并记录 programmatic-fallback 计数。
bool ClickControlCompat(QWidget* target, const VgmaxLog& log = {});
void EnsureWidgetVisible(QWidget* target);
int GetProgrammaticFallbackCount();
void ResetProgrammaticFallbackCount();
}
