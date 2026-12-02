// 测试用途：Stage-15.4 非模态相机弹窗；内容页由 SceneDevicePages 构建，支持多机位管理。
#pragma once
#include "Support/VgmaxDialog.h"
#include <functional>

class QShowEvent;
class QHideEvent;
class QWidget;

namespace Manual {
class TestWindow;

class SceneCameraDialog final : public VgmaxDialog {
public:
    explicit SceneCameraDialog(QWidget* content, QWidget* parent = nullptr);
    // 弹窗打开/关闭时由 SceneDevicePages 接上同步与 250 ms 轮询启停。
    std::function<void()> onShown;
    std::function<void()> onHidden;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
};

QWidget* ShowSceneCameraDialog(TestWindow& window);
}
