// 测试用途：相机弹窗容器；内容页由 SceneDevicePages 构建，Wave 2 扩展多机位管理。
#include "SceneCameraDialog.h"
#include "TestWindow.h"
#include <QHideEvent>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

namespace Manual {
SceneCameraDialog::SceneCameraDialog(QWidget* content, QWidget* parent)
    : VgmaxDialog(QStringLiteral("相机"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 500, 420})
{
    setObjectName(QStringLiteral("vgmaxSceneCameraDialog"));
    resize(560, 560);
    if (!content) return;
    content->setMinimumWidth(0);
    content->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    // 弹窗标题已表达“相机”；内容页的返回/标题行不再重复。
    if (auto* back = content->findChild<QPushButton*>(QStringLiteral("vgmax-camera-back"))) {
        back->hide();
        connect(back, &QPushButton::clicked, this, &QDialog::close);
    }
    if (auto* title = content->findChild<QLabel*>(QStringLiteral("vgmax-camera-title")))
        title->hide();
    Body()->addWidget(content, 1);
}

void SceneCameraDialog::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    if (onShown) onShown();
}

void SceneCameraDialog::hideEvent(QHideEvent* event)
{
    VgmaxDialog::hideEvent(event);
    if (onHidden) onHidden();
}

QWidget* ShowSceneCameraDialog(TestWindow& window)
{
    auto* dialog = window.findChild<SceneCameraDialog*>(QStringLiteral("vgmaxSceneCameraDialog"));
    if (!dialog) return nullptr;
    dialog->show();
    dialog->raise();
    return dialog;
}
}
