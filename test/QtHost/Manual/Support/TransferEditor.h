#pragma once
#include <QDialog>
#include <QJsonObject>
#include <QJsonArray>
#include <functional>
#include <vector>
class QLineEdit;
class QSlider;
class QLabel;
class QListWidget;
class QPushButton;
class QToolButton;
class QWidget;
class QTimer;
namespace Manual {
class ModulePanel;
class TransferRails;
// 体渲染传输函数编辑窗口：单实例非模态；颜色/不透明度节点共用灰度横轴。
class TransferEditor final : public QDialog {
public:
    explicit TransferEditor(ModulePanel* viewPanel, QWidget* parent = nullptr);
    struct Node {
        double scalar = 0;
        double r = 0, g = 0, b = 0;
        double alpha = 0;
    };
    // 首次打开时按当前视图与输入范围初始化；再次打开保留同一模型与选择。
    void SetContext(const QString& dataset, const QString& viewName, double scalarLow, double scalarHigh,
        const QJsonObject& appliedTransfer, double overallOpacity);
    void SetOverallOpacity(double value);
    void ShowBackendError(const QString& message);
    QString SelectedKey() const;
    QJsonObject GetModel() const;
    bool MoveNodeByKey(const QString& key, double scalar);
    void SelectNodeByKey(const QString& key);
    std::function<void()> onSelectionChanged;
    std::function<void()> onPublished;
    std::function<void(double)> onOverallOpacity;
protected:
    void closeEvent(QCloseEvent* event) override;
private:
    friend class TransferRails;
    ModulePanel* m_viewPanel = nullptr;
    std::vector<Node> m_colors, m_opacities;
    bool m_colorMode = true;
    bool m_invalid = false;
    bool m_initialized = false;
    int m_selected = 0;
    double m_domainLow = 0, m_domainHigh = 1;
    QString m_dataset, m_viewName = "主三维";
    TransferRails* m_rails = nullptr;
    QLineEdit* m_scalar = nullptr;
    QLineEdit* m_alpha = nullptr;
    QLineEdit* m_rgb[3] = {nullptr, nullptr, nullptr};
    QSlider* m_alphaSlider = nullptr;
    QLineEdit* m_overall = nullptr;
    QSlider* m_overallSlider = nullptr;
    QLabel* m_nodeTitle = nullptr;
    QLabel* m_error = nullptr;
    QLabel* m_header = nullptr;
    QListWidget* m_list = nullptr;
    QPushButton* m_remove = nullptr;
    QTimer* m_publishTimer = nullptr;
    QWidget* m_rgbRow = nullptr;
    QWidget* m_alphaRow = nullptr;
    std::vector<Node>& Nodes();
    void BuildUi();
    void SyncFields();
    void Select(bool color, int index);
    void EditCurrent();
    void AddNode(bool color);
    void RemoveCurrent();
    void Publish();
    bool Validate(const std::vector<Node>& candidate, int selected) const;
    void SortWithSelected(const std::vector<Node>& source, Node node, std::vector<Node>& candidate, int& selected) const;
    void SetInvalidInput(QWidget* widget, bool bad);
    void UpdateTitle();
    QJsonObject BuildTransfer() const;
};
}
