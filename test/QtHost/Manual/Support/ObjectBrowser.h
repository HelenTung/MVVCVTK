#pragma once
#include <QWidget>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QHash>
#include <QSet>
#include <functional>
#include <optional>
class QTreeWidget;
class QTreeWidgetItem;
class QLineEdit;
class QPushButton;
class QLabel;
class QMenu;
namespace Manual {
bool CanInvokeObjectActionOnInactiveSource(const QString& action);
// 本地选择上下文：只投影当前选中对象，不写业务状态、不扩 Host/SDK。
// 冻结的 onSelection 仍只发 ROI 叶；非 ROI 对象只进本上下文，不伪装成 ROI。
// 客户端分组模型：空组可存在、可嵌套；id/parentId 在同一工作台会话内稳定。
struct LocalGroupRecord final {
    QString id;
    QString name;
    QString sourceDatasetId;
    QString parentKey;
    QString parentId;
};
struct ObjectSelectionContext final {
    QStringList selectedIds;
    QStringList selectedRefs;
    // 与 selectedIds 对齐的来源；旧单根树为空串。用于外部镜像按源过滤。
    QStringList selectedSources;
    // 源限定键：多源模式下为 (sourceDatasetId, raw id) 的无碰撞组合；无 source 的
    // 旧单根树仍等于 raw id。外部镜像/回传优先用本字段，避免跨源同 id 串选。
    QStringList selectedKeys;
    QString primaryId;
    QString primaryRef;
    // primaryId 的源限定键；与 selectedKeys 同格式。
    QString primaryKey;
    QString type;
    QString source;
    int count = 0;
    QString batchId;
};
// 只保存目录投影与选择，不持有体素、网格或业务状态。
// 界面按原型：单列场景树、source 根、分类折叠、可见性眼睛、ROI 分组与新建分组入口。
class ObjectBrowser final : public QWidget {
public:
    explicit ObjectBrowser(QWidget* parent = nullptr);
    void SetObjects(const QJsonObject& graph, const QJsonArray& regions,
        const QJsonArray& moduleNodes, const QString& current, const QStringList& roiActions,
        std::optional<double> currentOpacity = {},const QString& currentName = {});
    std::function<void(const QString&, const QString&, const QJsonObject&)> onAction;
    std::function<void(const QString&,const QString&,bool)> onReport;
    // 树选中投影：只传当前选中的对象节点（分组/批次展开为成员），不写业务状态。
    std::function<void(const QJsonArray&)> onSelection;
    // 裁切页投影：只传权威裁切类节点（parentKey/module/producer/id 判类），
    // 与 ROI 叶分流；ROI 等异类选中不得写入裁切引用/编辑目标。
    std::function<void(const QJsonArray&)> onCropSelection;
    // 通用选择上下文：ROI 与非 ROI 对象都投影；冻结的 onSelection 仍只发 ROI 叶。
    std::function<void(const ObjectSelectionContext&)> onSelectionContextChanged;
    // 左键点击/键盘回车打开树对象时的用户意图；目录刷新、外部镜像与右键菜单
    // 不经过本回调。只投影意图，由工作台决定是否切换。
    std::function<void(const QString& id, const QString& ref)> onUserObjectActivate;
    // Stage-15.3 冻结扩展点：
    // 场景设备叶挂载：在活动数据集根 children 追加（不改根标题/顶层根数量、不挂勾选框）。
    std::function<void(QJsonArray& rootChildren, const QString& activeSourceId)>
        onAppendSceneDeviceNodes;
    // 场景设备叶激活（camera/light）：不切换左侧模块 Tab，避免触发裁切等草稿退出。
    std::function<void(const QString& kind, const QString& id)> onSceneDeviceActivate;
    // 场景设备叶勾选（light）：直接写前端灯模型，不走模块 Visibility 动作。
    std::function<void(const QString& kind, const QString& id, bool visible)> onSceneDeviceVisibility;
    // 通用右键扩展：在对象菜单 exec 前追加菜单项（按节点 kind 由各 Lane 判断）。
    std::function<void(QMenu& menu, const QJsonObject& node, const QStringList& selectedIds,
        const QString& sourceId)> onContextMenuExtend;
    // 选择切换协调：宿主据此从辅助页退回模块页（相机叶选择时不触发）。
    std::function<void(const ObjectSelectionContext&)> onSelectionRestore;
    ObjectSelectionContext GetSelectionContext() const;
    int GetUnattributedCount() const noexcept { return m_unattributedCount; }
    // 65 的组合根可把模块场景树选择镜像进来；只改树选中并更新上下文，不触发动作。
    // ids 为 raw id/ref；sourceDatasetId 非空时只在该源内匹配。多源模式下 source
    // 为空只接受源限定键（selectedKeys 的值），不再按 raw id/ref 全局匹配；无
    // graph.sources 的旧单根树仍按 raw id/ref 匹配。primaryId 语义同上。
    void ApplyExternalSelection(const QJsonArray& ids, const QString& primaryId = {},
        const QString& sourceDatasetId = {});
    // 测试钩子与窗口菜单共用同一场景树对象；不复制模型。
    void SetSearchText(const QString& text);
    QString GetSearchText() const;
    QJsonArray GetSelectedPartBindings(const QString& sourceId) const;
    std::function<void()> onSearchChanged;
    // 选择上下文错误（如跨源批选）在树底给出明确原因，不静默吞掉。
    void ShowSelectionStatus(const QString& text);
    void CollapseSourceRoot();
    void ExpandSourceRoot();
    // 按标题前缀勾选/取消；走既有 itemChanged → Visibility/SetVolumeVisible 协议。
    // sourceDatasetId 非空时只在该源内匹配，避免跨源同名标题勾错对象。
    void SetNodeChecked(const QString& titlePrefix, bool checked,
        const QString& sourceDatasetId = {});
    void AddLocalGroup();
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
    void SendObjectAction(const QString& sourceDatasetId,const QString& id,
        const QString& action,const QJsonObject& overrides = {});
    bool FindNode(const QJsonArray& nodes,const QString& sourceDatasetId,
        const QString& id,QJsonObject& found) const;
    bool FindNodeByKey(const QJsonArray& nodes,const QString& key,QJsonObject& found) const;
    void DeleteGroup(QTreeWidgetItem* item);
    void Rebuild();
    // 只有“当前项就是真实对象且被选中”才产生显式 primary；组/分类/源/批次容器
    // 一律不偷取成员首个，避免差集把组容器或偶然顺序当 base。
    QJsonObject PrimaryNodeFromCurrent() const;
    void UpdateSelectionSummary();
    QJsonArray SelectedRoiNodes() const;
    QJsonArray SelectedObjectNodes() const;
    QJsonArray SelectedCropNodes() const;
    bool CheckboxHit(QTreeWidgetItem* item, const QPoint& viewportPos) const;
    // 每源根投影：legacyRoot 复用既有叶/组构造，只做来源归属与八类父节点归位。
    QJsonArray BuildSourceRoots(const QJsonObject& legacyRoot, const QJsonArray& sources,
        const QJsonObject& graph, const QString& current);
    bool IsKnownSource(const QString& sourceDatasetId) const;
    QString CurrentSourceId() const;
    void ShowTreeStatus(const QString& text);
    QTreeWidget* m_tree = nullptr;
    QLineEdit* m_search = nullptr;
    QPushButton* m_addGroup = nullptr;
    QLabel* m_selectionFooter = nullptr;
    QLabel* m_treeStatus = nullptr;
    QJsonArray m_objects;
    int m_localGroupCount = 0;
    // 本地分组只改变当前会话的组织；刷新目录时保留，不伪造 ROI 实体。
    QList<LocalGroupRecord> m_localGroups;
    int m_localGroupSerial = 0;
    // 最近一次目录输入；删除本地分组后按同一输入重建，不重新读取业务数据。
    QJsonObject m_lastGraph;
    QJsonArray m_lastRegions;
    QJsonArray m_lastModuleNodes;
    QString m_lastCurrent;
    QStringList m_lastRoiActions;
    std::optional<double> m_lastOpacity;
    QString m_lastCurrentName;
    // 每源模式输入；为空时保持既有单根行为，兼容既有探针/测试调用。
    QJsonArray m_lastSources;
    QSet<QString> m_knownSourceIds;
    // 勾选后的动作可能失败并保持目录不变；下一次刷新必须重走一次差量协调，
    // 把复选框拉回后端真实显隐，而不是按“目录未变化”提前返回留下虚假勾选。
    QSet<QString> m_pendingVisibility;
    int m_unattributedCount = 0;
    ObjectSelectionContext m_selectionContext;
};
}
