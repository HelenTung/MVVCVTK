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

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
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
    // 页签内参数镜像：编辑 roi 页已隐藏的规范参数（半径/结构元/分量阈值/变换矩阵等），
    // 执行时经 SetFieldText / SetFieldChecked / ClickPageMode 回写同一提交链。
    QWidget* BuildParameterBlock(QWidget* parent, const QString& family);
    void SyncParametersFromPage();
    bool WriteParametersToPage(QString* error);
    void UpdateParameterVisibility();
    void FillDomainCombo(const QVector<Choice>& choices);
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
    // 参数镜像：规范字段 id → 可见行/编辑控件；行的显隐按当前运算类型切换。
    QHash<QString, QWidget*> m_paramRows;
    QHash<QString, QLineEdit*> m_paramEdits;
    QHash<QString, QComboBox*> m_paramCombos;
    QHash<QString, QCheckBox*> m_paramChecks;
    QPlainTextEdit* m_transformMatrix = nullptr;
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
