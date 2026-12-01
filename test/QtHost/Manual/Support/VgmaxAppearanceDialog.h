// 测试用途：Stage-15.3 Lane C 独占：对象外观弹窗（占位）。
#pragma once
#include "VgmaxDialog.h"
namespace Manual {
class VgmaxAppearanceDialog : public VgmaxDialog {
public:
    explicit VgmaxAppearanceDialog(QWidget* parent = nullptr)
        : VgmaxDialog(QStringLiteral("外观"), parent) {}
};
}
