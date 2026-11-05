#pragma once
#include <QWidget>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <functional>
#include <optional>
class QTreeWidget;
class QTreeWidgetItem;
class QLineEdit;
class QPushButton;
class QLabel;
namespace Manual {
// 只保存目录投影与选择，不持有体素、网格或业务状态。
// 界面按原型：单列场景树、source 根、分类折叠、可见性眼睛、ROI 分组与新建分组入口。
class ObjectBrowser final : public QWidget {
public:
    explicit ObjectBrowser(QWidget* parent = nullptr);
    void SetObjects(const QJsonObject& graph, const QJsonArray& regions,
        const QJsonArray& moduleNodes, const QString& current, const QStringList& roiActions,
        std::optional<double> currentOpacity = {},const QString& currentName = {});
    std::function<void(const QString&, const QString&, const QJsonObject&)> onAction;
    std::function<void(const QString&,const QString&)> onReport;
    // 树选中投影：只传当前选中的对象节点（分组/批次展开为成员），不写业务状态。
    std::function<void(const QJsonArray&)> onSelection;
    // 测试钩子与窗口菜单共用同一场景树对象；不复制模型。
    void SetSearchText(const QString& text);
    void CollapseSourceRoot();
    void ExpandSourceRoot();
    // 按标题前缀勾选/取消；走既有 itemChanged → Visibility/SetVolumeVisible 协议。
    void SetNodeChecked(const QString& titlePrefix, bool checked);
    void AddLocalGroup();
    // ROI 草稿节点由页面草稿状态驱动；保存/丢弃走页面动作。
    void SetRoiDraft(bool hasDraft);
    // 测试钩子：删除最近创建的本地空分组；后端分组删除见右键菜单。
    bool DeleteLocalGroup(const QString& title);
    // 测试钩子：按标题删除分组（后端分组会清成员 ROI 的 group 元信息）。
    bool DeleteGroupByTitle(const QString& title);
    // 测试钩子：按树层级导出节点标题/状态，供跨页矩阵取证。
    QString DumpTree() const;
    // 测试钩子：直接执行 drop 校验/SetMetadata 路径。合成 QDropEvent 会被
    // QApplication::notify 当无 QDrag 的拖放丢弃，无法覆盖真实 handler。
    bool SimulateRoiDrop(QTreeWidgetItem* source, QTreeWidgetItem* target);
private:
    void FilterObjects();
    bool FilterItem(QTreeWidgetItem* item, const QString& text);
    void SendObjectAction(const QString& id,const QString& action,const QJsonObject& overrides = {});
    bool FindNode(const QJsonArray& nodes,const QString& id,QJsonObject& found) const;
    void DeleteGroup(QTreeWidgetItem* item);
    void Rebuild();
    void UpdateSelectionSummary();
    QJsonArray SelectedRoiNodes() const;
    bool CheckboxHit(QTreeWidgetItem* item, const QPoint& viewportPos) const;
    QTreeWidget* m_tree = nullptr;
    QLineEdit* m_search = nullptr;
    QPushButton* m_addGroup = nullptr;
    QLabel* m_selectionFooter = nullptr;
    QLabel* m_treeStatus = nullptr;
    QJsonArray m_objects;
    int m_localGroupCount = 0;
    // 本地分组只改变当前会话的组织；刷新目录时保留，不伪造 ROI 实体。
    QStringList m_localGroups;
    bool m_roiDraft = false;
    // 最近一次目录输入；删除本地分组后按同一输入重建，不重新读取业务数据。
    QJsonObject m_lastGraph;
    QJsonArray m_lastRegions;
    QJsonArray m_lastModuleNodes;
    QString m_lastCurrent;
    QStringList m_lastRoiActions;
    std::optional<double> m_lastOpacity;
    QString m_lastCurrentName;
};
}
