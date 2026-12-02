// 测试用途：Stage-15.4 校正参数非模态弹窗；参数镜像右栏 canonical 字段，动作复用页面提交链。
#pragma once
#include "VgmaxDialog.h"
#include <QHash>
#include <QPointer>
#include <QSet>

class QButtonGroup;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QShowEvent;
class QHideEvent;
class QSpinBox;
class QTimer;
class QToolButton;
class QWidget;

namespace Manual {
class PrototypePage;
class TestWindow;

class ArtifactCorrectionDialog final : public VgmaxDialog {
public:
    explicit ArtifactCorrectionDialog(QWidget* parent = nullptr);
    // 从右栏页面拉取当前值；页面动作/候选状态也在这里投影。
    void SyncFromPage();
    void SetRoiSectionExpanded(bool expanded);
    // 供 RevealField 返回弹窗内可见镜像控件。
    QWidget* MirrorForField(const QString& fieldId, const QString& value = {});
    // 测试/验收：仅把文本填入可见数值控件并同步 m_pendingText，不触发 valueChanged；
    // 合法非默认值只在用户后续确认时经页面提交，不会由本入口写回页面。
    bool SetDiffusionTextForTest(const QString& fieldId, const QString& text);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    PrototypePage* Page() const;
    void BuildBody();
    void InvokePageAction(const QString& actionId);
    void PushText(const QString& fieldId, const QString& text);
    void FlushPendingEdits();
    bool ValidateInputs();
    void PickRoi(const QString& fieldId);
    void UpdateMethodCards(const QString& method);
    void UpdateActionButtons();
    QString PageSignature() const;

    QPointer<TestWindow> m_window;
    QPointer<PrototypePage> m_page;
    QTimer* m_syncTimer = nullptr;

    QWidget* m_methodRow = nullptr;
    QButtonGroup* m_methodGroup = nullptr;
    QToolButton* m_methodRing = nullptr;
    QToolButton* m_methodDiffusion = nullptr;
    QToolButton* m_methodCombined = nullptr;

    QWidget* m_ringCard = nullptr;
    QWidget* m_diffusionCard = nullptr;
    QButtonGroup* m_axisGroup = nullptr;
    QToolButton* m_axisX = nullptr;
    QToolButton* m_axisY = nullptr;
    QToolButton* m_axisZ = nullptr;
    QLineEdit* m_indexU = nullptr;
    QLineEdit* m_indexV = nullptr;
    QSpinBox* m_iterations = nullptr;
    QDoubleSpinBox* m_threshold = nullptr;
    QDoubleSpinBox* m_factor = nullptr;
    QSpinBox* m_slab = nullptr;

    QToolButton* m_roiToggle = nullptr;
    QWidget* m_roiBody = nullptr;
    QLineEdit* m_roiProcessing = nullptr;
    QLineEdit* m_roiProtection = nullptr;
    QLineEdit* m_roiQuality = nullptr;

    QLabel* m_candidateStatus = nullptr;
    QPushButton* m_generate = nullptr;
    QPushButton* m_publish = nullptr;
    QPushButton* m_discard = nullptr;
    QPushButton* m_close = nullptr;

    QSet<QString> m_dirty;
    // 数值输入框的当前编辑文本：非法/中间态文本在 spin 失焦被回退后仍要能拦截提交，
    // 否则弹窗本地校验会被 QAbstractSpinBox 的焦点回退绕过。
    QHash<QString, QString> m_pendingText;
    QString m_lastSignature;
    QString m_localStatus;
    bool m_syncing = false;
};

QWidget* ShowArtifactCorrectionDialog(TestWindow& window);
// 页面规格构建前幂等注册摘要卡工厂、页面钩子与截图状态；供 ArtifactPageSpec 调用。
void EnsureArtifactDialogRegistered();
}
