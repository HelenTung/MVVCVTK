// 测试用途：模型姿态弹窗 Wave 1 占位；保持非模态、可截图、可关闭，Wave 2 填充参数。
#include "ModelPoseDialog.h"
#include "App/TestWindow.h"
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

namespace Manual {
ModelPoseDialog::ModelPoseDialog(QWidget* parent)
    : VgmaxDialog(QStringLiteral("模型姿态"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 460, 340})
{
    setObjectName(QStringLiteral("vgmaxPoseDialog"));
    resize(500, 460);
    auto* label = new QLabel(QStringLiteral("模型姿态窗口将在 Wave 2 接入。"), this);
    label->setObjectName(QStringLiteral("vgmax-pose-placeholder"));
    label->setWordWrap(true);
    Body()->addWidget(label, 0);
    Body()->addStretch(1);
    auto* close = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-pose-close"));
    connect(close, &QPushButton::clicked, this, &QDialog::close);
}

QWidget* ShowModelPoseDialog(TestWindow& window)
{
    auto* dialog = window.findChild<ModelPoseDialog*>(QStringLiteral("vgmaxPoseDialog"));
    if (!dialog) {
        dialog = new ModelPoseDialog(&window);
    }
    dialog->show();
    dialog->raise();
    return dialog;
}
}
