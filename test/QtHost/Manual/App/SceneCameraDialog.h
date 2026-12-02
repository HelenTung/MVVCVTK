// 测试用途：Stage-15.4 非模态相机弹窗；Wave 1 承载现有相机控件，Wave 2 扩展多机位。
#pragma once
#include "Support/VgmaxDialog.h"

class QWidget;

namespace Manual {
class TestWindow;

class SceneCameraDialog final : public VgmaxDialog {
public:
    explicit SceneCameraDialog(QWidget* content, QWidget* parent = nullptr);
};

QWidget* ShowSceneCameraDialog(TestWindow& window);
}
