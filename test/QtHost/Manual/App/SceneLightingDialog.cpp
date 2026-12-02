// 测试用途：灯光弹窗容器；内容页由 SceneDevicePages 构建，Wave 2 扩展动态多灯。
#include "SceneLightingDialog.h"
#include "TestWindow.h"
#include <QHideEvent>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

namespace Manual {
SceneLightingDialog::SceneLightingDialog(QWidget* content, QWidget* parent)
    : VgmaxDialog(QStringLiteral("灯光"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 590, 460})
{
    setObjectName(QStringLiteral("vgmaxSceneLightingDialog"));
    // D8：灯光弹窗宽度严格落在 580-600 px，高度可随内容伸缩。
    setMinimumWidth(590);
    setMaximumWidth(590);
    resize(590, 540);
    if (!content) return;
    content->setMinimumWidth(0);
    content->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    if (auto* back = content->findChild<QPushButton*>(QStringLiteral("vgmax-light-back"))) {
        back->hide();
        connect(back, &QPushButton::clicked, this, &QDialog::close);
    }
    if (auto* title = content->findChild<QLabel*>(QStringLiteral("vgmax-light-title")))
        title->hide();
    Body()->addWidget(content, 1);
}

void SceneLightingDialog::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    if (onShown) onShown();
}

void SceneLightingDialog::hideEvent(QHideEvent* event)
{
    VgmaxDialog::hideEvent(event);
    if (onHidden) onHidden();
}

QWidget* ShowSceneLightingDialog(TestWindow& window)
{
    auto* dialog = window.findChild<SceneLightingDialog*>(
        QStringLiteral("vgmaxSceneLightingDialog"));
    if (!dialog) return nullptr;
    dialog->show();
    dialog->raise();
    return dialog;
}
}
