// 测试用途：Stage-15.4 非模态灯光弹窗；内容页由 SceneDevicePages 构建，支持动态多灯。
#pragma once
#include "Support/VgmaxDialog.h"
#include <functional>

class QShowEvent;
class QHideEvent;
class QWidget;

namespace Manual {
class TestWindow;

class SceneLightingDialog final : public VgmaxDialog {
public:
    explicit SceneLightingDialog(QWidget* content, QWidget* parent = nullptr);
    std::function<void()> onShown;
    std::function<void()> onHidden;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
};

QWidget* ShowSceneLightingDialog(TestWindow& window);
}
