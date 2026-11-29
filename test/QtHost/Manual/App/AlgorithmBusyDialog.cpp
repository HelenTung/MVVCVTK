// 工作台前端：展示活动会话中已接纳的算法任务。
#include "TestWindow.h"
#include "Support/WorkbenchStyle.h"
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
#include <QVBoxLayout>
#include <cmath>
#include <utility>

namespace Manual {
class AlgorithmBusyDialog final : public QDialog {
public:
    explicit AlgorithmBusyDialog(TestWindow* owner)
        : QDialog(owner, Qt::Tool | Qt::FramelessWindowHint)
    {
        setObjectName("algoBusyDialog");
        setWindowTitle(QStringLiteral("算法进度"));
        setModal(false);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_StyledBackground);
        // Wave R4/v15：无边框紧凑工业浮窗；颜色全部经 WorkbenchStyle 的主题/audit 灰度链路派生。
        setStyleSheet(GetWorkbenchDialogStyle());

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(8);
        m_label = new QLabel(this);
        m_label->setObjectName("algoBusyLabel");
        m_label->setWordWrap(true);
        m_label->setMinimumWidth(0);
        layout->addWidget(m_label);
        auto* progressRow = new QHBoxLayout;
        progressRow->setContentsMargins(0, 0, 0, 0);
        progressRow->setSpacing(8);
        m_progress = new QProgressBar(this);
        m_progress->setObjectName("algoBusyProgress");
        m_progress->setAccessibleName(QStringLiteral("算法进度"));
        m_progress->setFixedHeight(6);
        m_progress->setTextVisible(false);
        // 未接纳活动前没有真实进度：默认即往复滑块，而不是停在 0%。
        m_progress->setRange(0, 0);
        m_progress->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        progressRow->addWidget(m_progress, 1);
        // 纤细进度条内不塞文字；确定态的百分比读数放在右侧独立标签。
        m_percent = new QLabel(this);
        m_percent->setObjectName("algoBusyPercent");
        m_percent->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_percent->setMinimumWidth(38);
        m_percent->hide();
        progressRow->addWidget(m_percent, 0);
        layout->addLayout(progressRow);
        // 取消按钮按需显示：不可取消任务整行隐藏，浮窗底部不留空白。
        m_actions = new QWidget(this);
        auto* actions = new QHBoxLayout(m_actions);
        actions->setContentsMargins(0, 0, 0, 0);
        actions->setSpacing(0);
        actions->addStretch(1);
        cancel = new QPushButton(QStringLiteral("取消"), m_actions);
        cancel->setObjectName("algoBusyCancel");
        cancel->setAutoDefault(false);
        cancel->setMinimumWidth(84);
        cancel->setMinimumHeight(28);
        actions->addWidget(cancel, 0);
        layout->addWidget(m_actions);
        m_actions->hide();
        cancel->hide();
        cancel->setEnabled(false);
        setMinimumWidth(300);
        setMaximumWidth(360);
        adjustSize();
    }

    void UpdateActivity(const AlgorithmActivity& activity)
    {
        if (m_label->text() != activity.message) m_label->setText(activity.message);
        const double progress = activity.progress01.value_or(-1);
        // 0% 仍按不定态显示：Surface 接纳瞬间 progress01==0.0，此时没有真实递增进度。
        const bool isDeterminate = std::isfinite(progress) && progress > 0.0 && progress <= 1.0;
        if (m_progress->maximum() != (isDeterminate ? 100 : 0)) {
            m_progress->setRange(0, isDeterminate ? 100 : 0);
            m_progress->setTextVisible(false);
        }
        if (isDeterminate) {
            const int percent = static_cast<int>(std::lround(progress * 100));
            m_progress->setValue(percent);
            m_percent->setText(QString::number(percent) + QLatin1Char('%'));
        }
        m_percent->setVisible(isDeterminate);
        const bool cancelable = !activity.cancelAction.isEmpty();
        const bool actionsWereShown = !m_actions->isHidden();
        m_actions->setVisible(cancelable);
        cancel->setVisible(cancelable);
        cancel->setEnabled(cancelable);
        if (actionsWereShown != cancelable) adjustSize();
    }

    QPushButton* cancel = nullptr;
    QPointer<ModulePanel> pressedPanel;
    std::optional<AlgorithmActivity> pressedActivity;

protected:
    void reject() override {} // Esc 不改变任务或进度提示。
    void showEvent(QShowEvent* event) override
    {
        QDialog::showEvent(event);
        // 基类 showEvent 之后原生顶层句柄已存在；只读 internalWinId() 套用深色标题栏。
        if (internalWinId()) ApplyDarkTitleBar(this);
    }

private:
    QLabel* m_label = nullptr;
    QLabel* m_percent = nullptr;
    QProgressBar* m_progress = nullptr;
    QWidget* m_actions = nullptr;
};

QDialog* TestWindow::CreateAlgorithmBusyDialogForTest(TestWindow* owner)
{
    // Wave R4 探针：按真实构造路径创建浮窗，只读检查标题/对象名/几何不变量。
    return new AlgorithmBusyDialog(owner);
}

bool TestWindow::ConfigureAlgorithmBusyDialogForTest(QDialog* dialog, const QString& message,
    std::optional<double> progress01, bool cancelable)
{
    // 探针钩子：直接走真实 UpdateActivity 状态机，覆盖 0%/正进度/无进度的显隐切换。
    auto* busy = dynamic_cast<AlgorithmBusyDialog*>(dialog);
    if (!busy) return false;
    AlgorithmActivity activity;
    activity.message = message;
    activity.progress01 = progress01;
    if (cancelable) activity.cancelAction = QStringLiteral("Cancel");
    busy->UpdateActivity(activity);
    return true;
}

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
    const bool cancelWasVisible = m_algorithmBusyDialog->cancel->isVisible();
    m_algorithmBusyDialog->UpdateActivity(*activity);
    // 取消按钮的显隐会改变浮窗高度；仅在该变化发生时重算位置，用户手动移动不受影响。
    if (m_algorithmBusyDialog->isVisible()
        && m_algorithmBusyDialog->cancel->isVisible() != cancelWasVisible)
        CenterAlgorithmBusyDialog();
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
