// 测试用途：Stage-15.3 Lane C 独占：标量色标弹窗（占位）。
#pragma once
#include "VgmaxDialog.h"
namespace Manual {
class VgmaxColorScaleDialog : public VgmaxDialog {
public:
    explicit VgmaxColorScaleDialog(QWidget* parent = nullptr)
        : VgmaxDialog(QStringLiteral("色标"), parent) {}
};
}
