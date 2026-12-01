// 测试用途：Stage-15.3 Lane D 独占：ROI 运算工具弹窗（集合布尔/形态学/分量/反选/变换）。
// 非模态 VGMAX 弹窗；A/B 与输入选择器读取当前数据集 ROI，并回写 roi 页规范字段。
#pragma once
#include "Support/VgmaxDialog.h"
#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

class QComboBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QTimer;
class QToolButton;
class QWidget;

namespace Manual {
class PrototypePage;
class TestWindow;

class RoiToolsDialog final : public VgmaxDialog {
public:
    explicit RoiToolsDialog(TestWindow& window, QWidget* parent = nullptr);
    ~RoiToolsDialog() override;

    // 当前数据集 ROI 列表刷新；保留已选引用。
    void RefreshChoices();
    // 把 roi 页当前运算族/操作数/输出方式带回弹窗。
    void SyncFromPage();
    void SetTabForTest(const QString& family);
    void SetOperandForTest(const QString& which, const QString& ref);
    void SetOutputModeForTest(const QString& mode);
    QString GetExpressionForTest() const;
    QString GetOperandRefForTest(const QString& which) const;
    QString GetFamilyForTest() const;
    QJsonObject GetStateForTest() const;
    // 回写 roi 页规范字段并驱动 roi-confirm 执行提交。
    bool ApplyOperation(QString* error = nullptr);

protected:
    void showEvent(QShowEvent* event) override;

private:
    struct Choice final {
        QString ref;
        QString name;
    };
    void BuildUi();
    QWidget* BuildSetTab();
    QWidget* BuildInputTab(const QString& family, const QString& hint,
        const QList<QPair<QString, QString>>& operations);
    QVector<Choice> CollectChoices() const;
    PrototypePage* Page() const;
    QString CurrentFamily() const;
    QString CurrentOperation() const;
    QComboBox* CurrentInputCombo() const;
    static QString OperandRef(QComboBox* combo);
    static QString OperandName(QComboBox* combo);
    void FillCombo(QComboBox* combo, const QVector<Choice>& choices, const QString& keepRef);
    void UpdateExpression();
    void UpdateSwatch();
    void FillFromTree(bool forB);
    void SwapOperands();
    void SelectTab(const QString& family);
    bool ClickPageMode(const QString& objectName, QString* error);
    bool WriteOutputModeToPage(QString* error);
    void OpenColorPicker();

    TestWindow* m_window = nullptr;
    QTabWidget* m_tabs = nullptr;
    QComboBox* m_a = nullptr;
    QComboBox* m_b = nullptr;
    QHash<QString, QComboBox*> m_inputs;
    QHash<QString, QVector<QToolButton*>> m_opButtons;
    QHash<QString, QString> m_opValues;
    QLabel* m_expression = nullptr;
    QLabel* m_colorPreview = nullptr;
    QPushButton* m_colorButton = nullptr;
    QToolButton* m_outputNew = nullptr;
    QToolButton* m_outputUpdate = nullptr;
    QTimer* m_refreshTimer = nullptr;
    QColor m_color = QColor(49, 95, 157);
    QStringList m_choiceSignature;
    bool m_choicesInitialized = false;
};
RoiToolsDialog* ShowRoiToolsDialog(TestWindow& window);
void WireRoiTools(TestWindow& window);
}
