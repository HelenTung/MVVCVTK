// 测试用途：灯光弹窗容器；内容页仍由 SceneDevicePages 构建，Wave 2 替换为动态多灯管理。
#include "SceneLightingDialog.h"
#include "TestWindow.h"
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

namespace Manual {
SceneLightingDialog::SceneLightingDialog(QWidget* content, QWidget* parent)
    : VgmaxDialog(QStringLiteral("灯光"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, false, true, 540, 460})
{
    setObjectName(QStringLiteral("vgmaxSceneLightingDialog"));
    resize(580, 660);
    if (!content) return;
    if (auto* back = content->findChild<QPushButton*>(QStringLiteral("vgmax-light-back"))) {
        back->hide();
        connect(back, &QPushButton::clicked, this, &QDialog::close);
    }
    if (auto* title = content->findChild<QLabel*>(QStringLiteral("vgmax-light-title")))
        title->hide();
    Body()->addWidget(content, 1);
}

QWidget* ShowSceneLightingDialog(TestWindow& window)
{
    auto* dialog = window.findChild<SceneLightingDialog*>(QStringLiteral("vgmaxSceneLightingDialog"));
    if (!dialog) return nullptr;
    dialog->show();
    dialog->raise();
    return dialog;
}
}
