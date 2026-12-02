// 测试用途：Stage-15.4 模型姿态非模态弹窗；平移/旋转与矩阵镜像右栏 canonical 字段。
#pragma once
#include "VgmaxDialog.h"
#include <QPointer>
#include <QSet>

class QButtonGroup;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QShowEvent;
class QHideEvent;
class QTimer;
class QToolButton;
class QWidget;

namespace Manual {
class PrototypePage;
class TestWindow;

class ModelPoseDialog final : public VgmaxDialog {
public:
    explicit ModelPoseDialog(QWidget* parent = nullptr);
    void SyncFromPage();
    void SetMatrixSectionExpanded(bool expanded);
    // 供 RevealField 返回弹窗内可见镜像控件。
    QWidget* MirrorForField(const QString& fieldId, const QString& value = {});

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    PrototypePage* Page() const;
    void BuildBody();
    bool IsEditing() const;
    void InvokePageAction(const QString& actionId);
    void PushText(const QString& fieldId, const QString& text);
    void PushVector(const QString& fieldId);
    void FlushPendingEdits();
    void UpdateActionButtons();
    void UpdateModeCards(const QString& mode);
    QString PageSignature() const;

    QPointer<TestWindow> m_window;
    QPointer<PrototypePage> m_page;
    QTimer* m_syncTimer = nullptr;

    QWidget* m_modeRow = nullptr;
    QButtonGroup* m_modeGroup = nullptr;
    QToolButton* m_modeTranslate = nullptr;
    QToolButton* m_modeRotate = nullptr;
    QLabel* m_stateLabel = nullptr;

    QWidget* m_translationCard = nullptr;
    QWidget* m_translationRow = nullptr;
    QWidget* m_rotationCard = nullptr;
    QButtonGroup* m_axisGroup = nullptr;
    QToolButton* m_axisX = nullptr;
    QToolButton* m_axisY = nullptr;
    QToolButton* m_axisZ = nullptr;
    QDoubleSpinBox* m_translation[3] = {nullptr, nullptr, nullptr};
    QDoubleSpinBox* m_center[3] = {nullptr, nullptr, nullptr};
    QDoubleSpinBox* m_scalar = nullptr;
    QWidget* m_centerRow = nullptr;

    QToolButton* m_matrixToggle = nullptr;
    QWidget* m_matrixBody = nullptr;
    QPlainTextEdit* m_targetMatrix = nullptr;
    QPlainTextEdit* m_deltaMatrix = nullptr;

    QPushButton* m_begin = nullptr;
    QPushButton* m_confirm = nullptr;
    QPushButton* m_cancel = nullptr;
    QPushButton* m_undo = nullptr;
    QPushButton* m_close = nullptr;

    QSet<QString> m_dirty;
    QString m_lastSignature;
    bool m_syncing = false;
};

QWidget* ShowModelPoseDialog(TestWindow& window);
// 页面规格构建前幂等注册摘要卡工厂、页面钩子与截图状态；供 PosePageSpec 调用。
void EnsurePoseDialogRegistered();
}
