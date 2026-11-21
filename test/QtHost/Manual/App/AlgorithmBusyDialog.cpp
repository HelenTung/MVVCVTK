// 工作台前端：展示活动会话中已接纳的算法任务。
#include "TestWindow.h"
#include "Support/ThemeTokens.h"
#include <QDialog>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>
#include <utility>

namespace Manual {
class AlgorithmBusyDialog final : public QDialog {
public:
    explicit AlgorithmBusyDialog(TestWindow* owner)
        : QDialog(owner, Qt::Tool | Qt::CustomizeWindowHint | Qt::WindowTitleHint)
    {
        setObjectName("algoBusyDialog");
        setWindowTitle(QStringLiteral("算法进度"));
        setModal(false);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_StyledBackground);
        const auto& tokens = IndustrialDarkTokens();
        setStyleSheet(QStringLiteral(
            "QDialog#algoBusyDialog{background:%1;} QLabel{color:%2;}"
            "QProgressBar{border:1px solid %3;border-radius:2px;background:%4;min-height:18px;}"
            "QProgressBar::chunk{background:%5;}")
            .arg(tokens.surface.name(), tokens.text.name(), tokens.controlLine.name(),
                tokens.inputSurface.name(), tokens.primary.name()));

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(18, 16, 18, 16);
        layout->setSpacing(10);
        m_label = new QLabel(this);
        m_label->setObjectName("algoBusyLabel");
        layout->addWidget(m_label);
        m_progress = new QProgressBar(this);
        m_progress->setObjectName("algoBusyProgress");
        m_progress->setAccessibleName(QStringLiteral("算法进度"));
        m_progress->setMinimumWidth(300);
        layout->addWidget(m_progress);
        cancel = new QPushButton(QStringLiteral("取消"), this);
        cancel->setObjectName("algoBusyCancel");
        cancel->setAutoDefault(false);
        layout->addWidget(cancel, 0, Qt::AlignRight);
        adjustSize();
    }

    void UpdateActivity(const AlgorithmActivity& activity)
    {
        if (m_label->text() != activity.message) m_label->setText(activity.message);
        const double progress = activity.progress01.value_or(-1);
        const bool isDeterminate = std::isfinite(progress) && progress >= 0 && progress <= 1;
        if (m_progress->maximum() != (isDeterminate ? 100 : 0)) {
            m_progress->setRange(0, isDeterminate ? 100 : 0);
            m_progress->setTextVisible(isDeterminate);
        }
        if (isDeterminate) m_progress->setValue(static_cast<int>(std::lround(progress * 100)));
        cancel->setEnabled(!activity.cancelAction.isEmpty());
    }

    QPushButton* cancel = nullptr;
    QPointer<ModulePanel> pressedPanel;
    std::optional<AlgorithmActivity> pressedActivity;

protected:
    void reject() override {} // Esc 不改变任务或进度提示。

private:
    QLabel* m_label = nullptr;
    QProgressBar* m_progress = nullptr;
};

void TestWindow::RefreshAlgorithmBusyDialog()
{
    if (m_isClosing || !m_activeRuntime || !isVisible()) {
        HideAlgorithmBusyDialog();
        return;
    }
    const auto busyId = GetRuntime().workflow.GetBusyOperation();
    ModulePanel* selected = nullptr;
    std::optional<AlgorithmActivity> activity;
    for (auto* panel : GetRuntime().modules) {
        auto candidate = panel->GetAlgorithmActivity();
        if (!candidate) continue;
        // 优先工作流占用者，其余情况保留当前会话中第一项在途算法。
        if (!selected || (busyId && candidate->operationId == busyId)) {
            selected = panel;
            activity = std::move(candidate);
        }
        if (busyId && activity->operationId == busyId) break;
    }
    if (!activity) {
        HideAlgorithmBusyDialog();
        return;
    }

    m_algorithmBusyPanel = selected;
    if (!m_algorithmBusyDialog) {
        m_algorithmBusyDialog = new AlgorithmBusyDialog(this);
        auto* dialog = m_algorithmBusyDialog.data();
        connect(dialog->cancel, &QPushButton::pressed, this, [this, dialog] {
            dialog->pressedPanel = m_algorithmBusyPanel;
            dialog->pressedActivity = dialog->pressedPanel
                ? dialog->pressedPanel->GetAlgorithmActivity() : std::nullopt;
        });
        connect(dialog->cancel, &QPushButton::clicked, this, [this, dialog] {
            const auto panel = std::exchange(dialog->pressedPanel, QPointer<ModulePanel>{});
            const auto pressed = std::exchange(dialog->pressedActivity, std::nullopt);
            if (m_isClosing || !pressed || !panel || panel.data() != m_algorithmBusyPanel.data()) return;
            const auto current = panel->GetAlgorithmActivity();
            if (current && pressed->operationId == current->operationId
                && pressed->requestId == current->requestId && pressed->action == current->action
                && !pressed->cancelAction.isEmpty() && pressed->cancelAction == current->cancelAction) {
                panel->SendAction(pressed->cancelAction, pressed->cancelParameters);
            }
        });
    }
    m_algorithmBusyDialog->UpdateActivity(*activity);
    if (!m_algorithmBusyDialog->isVisible()) {
        m_algorithmBusyDialog->adjustSize();
        CenterAlgorithmBusyDialog();
        m_algorithmBusyDialog->show();
    }
}

void TestWindow::HideAlgorithmBusyDialog()
{
    m_algorithmBusyPanel.clear();
    if (m_algorithmBusyDialog) m_algorithmBusyDialog->hide();
}

void TestWindow::CenterAlgorithmBusyDialog()
{
    if (!m_algorithmBusyPanel || !m_algorithmBusyDialog) return;
    m_algorithmBusyDialog->move(frameGeometry().center() - m_algorithmBusyDialog->rect().center());
}
}
