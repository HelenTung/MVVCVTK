// 测试用途：校正弹窗 Wave 1 占位；保持非模态、可截图、可关闭，Wave 2 填充参数。
#include "ArtifactCorrectionDialog.h"
#include "App/TestWindow.h"
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

namespace Manual {
ArtifactCorrectionDialog::ArtifactCorrectionDialog(QWidget* parent)
    : VgmaxDialog(QStringLiteral("校正"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 520, 360})
{
    setObjectName(QStringLiteral("vgmaxArtifactDialog"));
    resize(560, 520);
    auto* label = new QLabel(QStringLiteral("校正参数窗口将在 Wave 2 接入。"), this);
    label->setObjectName(QStringLiteral("vgmax-artifact-placeholder"));
    label->setWordWrap(true);
    Body()->addWidget(label, 0);
    Body()->addStretch(1);
    auto* close = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-artifact-close"));
    connect(close, &QPushButton::clicked, this, &QDialog::close);
}

QWidget* ShowArtifactCorrectionDialog(TestWindow& window)
{
    auto* dialog = window.findChild<ArtifactCorrectionDialog*>(QStringLiteral("vgmaxArtifactDialog"));
    if (!dialog) {
        dialog = new ArtifactCorrectionDialog(&window);
    }
    dialog->show();
    dialog->raise();
    return dialog;
}
}
