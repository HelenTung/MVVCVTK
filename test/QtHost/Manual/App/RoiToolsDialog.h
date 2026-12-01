// 测试用途：Stage-15.3 Lane D 独占：ROI 运算工具弹窗（占位）。
#pragma once
#include "Support/VgmaxDialog.h"
namespace Manual {
class TestWindow;
class RoiToolsDialog : public VgmaxDialog {
public:
    explicit RoiToolsDialog(QWidget* parent = nullptr)
        : VgmaxDialog(QStringLiteral("ROI 运算"), parent) {}
};
void WireRoiTools(TestWindow& window);
}
