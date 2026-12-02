// 测试用途：Stage-15.4 非模态灯光弹窗；Wave 1 承载现有灯组控件，Wave 2 扩展动态多灯。
#pragma once
#include "Support/VgmaxDialog.h"

class QWidget;

namespace Manual {
class TestWindow;

class SceneLightingDialog final : public VgmaxDialog {
public:
    explicit SceneLightingDialog(QWidget* content, QWidget* parent = nullptr);
};

QWidget* ShowSceneLightingDialog(TestWindow& window);
}
