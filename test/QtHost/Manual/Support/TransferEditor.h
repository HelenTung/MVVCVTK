#pragma once
#include "VgmaxDialog.h"
#include <QJsonObject>
#include <QJsonArray>
#include <QPointer>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>
class QLineEdit;
class QSlider;
class QLabel;
class QListWidget;
class QPushButton;
class QCheckBox;
class QToolButton;
class QWidget;
class QTimer;
class VtkAppHostSession;
namespace Manual {
class ModulePanel;
class VgmaxBandPreview;
// 体渲染传输函数编辑窗口：节点统一保存为“标量 + 颜色 + 不透明度”，
// 发布时拆回 colorNodes/opacityNodes 两组既有契约；直方图上的折线是主要编辑面，
// 本窗口保留精确数值输入、整体不透明度和节点列表。
class TransferEditor final : public VgmaxDialog {
public:
    explicit TransferEditor(QWidget* parent = nullptr);
    struct Node {
        double scalar = 0;
        double r = 0, g = 0, b = 0;
        double alpha = 0;
    };
    // 首次打开时按当前视图与输入范围初始化；再次打开保留同一模型与选择。
    bool HasCurrentContext(ModulePanel* panel) const;
    void SetContext(ModulePanel* panel, const QString& dataset, const QString& viewName, double scalarLow, double scalarHigh,
        const QJsonObject& appliedTransfer, double overallOpacity);
    void SetOverallOpacity(double value);
    void ShowBackendError(const QString& message);
    QString SelectedKey() const;
    QJsonObject GetModel() const;
    // [标量, r, g, b, 不透明度]，与直方图共用同一标量横轴。
    QJsonArray GetNodes() const;
    int GetSelectedIndex() const { return m_selected; }
    void FinishNodeDrag();
    bool MoveNodeByKey(const QString& key, double scalar);
    // 直方图回调：返回节点新索引，失败返回 -1；final=false 为拖动预览。
    int MoveNodeAt(int index, double scalar, double alpha, bool final);
    int AddNodeAt(double scalar, double alpha);
    int RemoveNodeAt(int index);
    void SetNodeColor(int index, double r, double g, double b);
    void PickColor(int index);
    void SelectNode(int index);
    void SelectNodeByKey(const QString& key);
    // 拖动预览期间降到 Low，松手恢复用户原档位；空字符串表示不改变质量。
    // 已降档时忽略新值，避免把预览期的 Low 记成恢复目标。
    void SetRestoreQuality(const QString& quality) { if (!m_degraded) m_restoreQuality = quality; }
    std::function<ModulePanel*()> getActivePanel;
    std::function<void()> onSelectionChanged;
    std::function<void()> onPublished;
    // 拖动预览的发布回执；不触发整份统计重读。
    std::function<void()> onPreviewPublished;
    std::function<void(double)> onOverallOpacity;
    // 模型或选择变化后通知直方图重画。
    std::function<void()> onModelChanged;
protected:
    void hideEvent(QHideEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
private:
    QPointer<ModulePanel> m_viewPanel;
    std::weak_ptr<VtkAppHostSession> m_session;
    QString m_sourceRevision;
    std::uint64_t m_contextGeneration = 0;
    bool CanPublish(std::uint64_t generation) const;
    std::vector<Node> m_nodes;
    bool m_invalid = false;
    bool m_initialized = false;
    int m_selected = 0;
    double m_domainLow = 0, m_domainHigh = 1;
    QString m_dataset, m_viewName = "主三维";
    QString m_restoreQuality;
    bool m_degraded = false;
    bool m_finalPending = false;
    // 同一时间只允许一个 Set 在途；编辑期间的新模型排队，收到回执后再发，避免后端拒绝并发显示更新。
    bool m_publishInFlight = false;
    bool m_pendingPublish = false;
    bool m_pendingFinal = false;
    QLineEdit* m_scalar = nullptr;
    QLineEdit* m_alpha = nullptr;
    QLineEdit* m_rgb[3] = {nullptr, nullptr, nullptr};
    QSlider* m_alphaSlider = nullptr;
    QLineEdit* m_overall = nullptr;
    QSlider* m_overallSlider = nullptr;
    // 梯度不透明度单独一组：它作用于梯度幅值，不是灰度 opacityNodes 的一部分。
    QCheckBox* m_gradientOn = nullptr;
    QListWidget* m_gradientList = nullptr;
    QLineEdit* m_gradientScalar = nullptr;
    QLineEdit* m_gradientAlpha = nullptr;
    // 梯度节点：{梯度幅值, 不透明度}，按梯度升序；空表示使用默认。
    std::vector<std::pair<double, double>> m_gradientNodes;
    void AddGradientNode();
    void RemoveGradientNode();
    void RefreshGradientList();
    QJsonArray GradientNodesJson() const;
    QLabel* m_nodeTitle = nullptr;
    QLabel* m_error = nullptr;
    QLabel* m_header = nullptr;
    // 二维颜色 + 不透明度传输预览条（与直方图同一标量横轴）。
    VgmaxBandPreview* m_preview = nullptr;
    void UpdatePreview();
    QListWidget* m_list = nullptr;
    QPushButton* m_remove = nullptr;
    QTimer* m_publishTimer = nullptr;
    std::vector<Node>& Nodes() { return m_nodes; }
    const std::vector<Node>& Nodes() const { return m_nodes; }
    void BuildUi();
    void SyncFields();
    void EditCurrent();
    void AddNode();
    void RemoveCurrent();
    void SchedulePublish(bool final);
    void Publish(bool final);
    void CompletePublish(std::uint64_t generation, bool final, const QString& status, const QJsonObject& result);
    bool Validate(const std::vector<Node>& candidate, int selected) const;
    void SortWithSelected(const std::vector<Node>& source, Node node, std::vector<Node>& candidate, int& selected) const;
    void SetInvalidInput(QWidget* widget, bool bad);
    void UpdateTitle();
    QJsonObject BuildTransfer() const;
    void NotifyModelChanged();
};
}
