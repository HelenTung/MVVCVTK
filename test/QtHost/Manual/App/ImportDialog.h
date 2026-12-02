// 测试用途：Stage-15.3 模块 1 独立暗色文件导入弹窗；与核心 import-* 字段双向同步。
#pragma once
#include "Support/VgmaxDialog.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <array>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;
class QWidget;

namespace Manual {
class TestWindow;
class PrototypePage;
class ImportDialog final : public VgmaxDialog {
public:
    explicit ImportDialog(TestWindow& owner, QWidget* parent = nullptr);
    // 截图/自动化状态入口（也用于 ctest 覆盖识别/校验/记忆）。
    void ResetEmptyState();
    bool SetPathForTest(const QString& path);
    void SetModeForTest(const QString& mode);
    void SetTypeForTest(const QString& type);
    void SetSpacingForTest(double sx, double sy, double sz);
    void SetMatrixExpandedForTest(bool expanded);
    bool GetSubmitEnabledForTest() const;
    QJsonObject GetStateForTest() const;
    void SubmitForTest();
    static void ResetSessionMemoryForTest();
    static QJsonArray GetSessionSpacingForTest();
protected:
    void showEvent(QShowEvent* event) override;
private:
    void BuildUi();
    void SyncFromPage();
    void PushPathToPage();
    void PushTypeToPage();
    void PushModeToPage();
    void PushGeometryToPage();
    void ApplyPath(const QString& path);
    void Evaluate();
    void MarkInvalid(QWidget* widget, bool invalid);
    int VoxelBytes() const;
    QString DimText(int axis) const;
    QString SpacingText(int axis) const;
    QString OriginText(int axis) const;
    QString DirectionText() const;
    std::array<double, 3> SpacingValues() const;
    std::array<double, 3> OriginValues() const;
    bool SetDimsFromArray(const QJsonArray& dims);
    void SetDirectionFromText(const QString& text);
    void UpdateMatrixSummary();
    void SetStatusLine(const QString& text, bool error);
    TestWindow& m_owner;
    QPointer<PrototypePage> m_page;
    QString m_mode = QStringLiteral("RawFile");
    QString m_path;
    QString m_type = QStringLiteral("Float32");
    bool m_syncing = false;
    bool m_dimsAuto = true;
    bool m_spacingDirty = false;
    bool m_matrixExpanded = false;
    bool m_valid = false;
    bool m_tiffScanned = false;
    qint64 m_expectedBytes = -1;
    qint64 m_actualBytes = -1;
    QString m_lastError;
    QPushButton* m_modeRaw = nullptr;
    QPushButton* m_modeTiff = nullptr;
    QLineEdit* m_pathEdit = nullptr;
    QPushButton* m_browse = nullptr;
    QComboBox* m_typeCombo = nullptr;
    QPushButton* m_orderLittle = nullptr;
    QPushButton* m_orderBig = nullptr;
    QLineEdit* m_dim[3]{};
    QLineEdit* m_spacing[3]{};
    QLineEdit* m_origin[3]{};
    QLineEdit* m_direction[9]{};
    QLabel* m_matrixSummary = nullptr;
    QToolButton* m_matrixToggle = nullptr;
    QWidget* m_matrixBody = nullptr;
    QLabel* m_expectedLabel = nullptr;
    QLabel* m_actualLabel = nullptr;
    QLabel* m_deltaLabel = nullptr;
    QLabel* m_sequenceLabel = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_submit = nullptr;
    QPushButton* m_cancel = nullptr;
};

// 单实例非模态入口：再次调用只前置。
ImportDialog* ShowImportDialog(TestWindow& window);
}
