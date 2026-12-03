#include "ObjectBrowser.h"
#include "AlignedMenuStyle.h"
#include "CatalogNodes.h"
#include "UiText.h"
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QItemSelectionModel>
#include <QAbstractItemView>
#include <QHeaderView>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QMenu>
#include <algorithm>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QSet>
#include <QRegularExpression>
#include <QAbstractItemView>
#include <QDropEvent>
#include <QMouseEvent>
#include <QModelIndex>
#include <iostream>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QIcon>
#include <QLabel>
#include <QCursor>
#include <QTimer>
#include <limits>
#include <utility>
#include <vector>
namespace Manual {
bool CanInvokeObjectActionOnInactiveSource(const QString& action)
{
    static const QSet<QString> actions{
        "Visibility","SetVolumeVisible","SetMetadata","Remove",
        "SetPartVisible","SetBatchVisible","ShowMoreParts","Highlight","ClearHighlight"};
    return actions.contains(action);
}
namespace {
// 只有 ROI 叶节点可以拖入分组；校验通过后把分组成员写入 ROI 元信息，树自身执行 InternalMove。
class ObjectTree final : public QTreeWidget {
public:
    explicit ObjectTree(QWidget* parent = nullptr) : QTreeWidget(parent) {}
    std::function<bool(QTreeWidgetItem*, QTreeWidgetItem*)> validateDrop;
    // 勾选命中判断在 press 阶段完成：命中复选框只切显隐，不改变行选中/当前项。
    bool IsCheckboxHit(QTreeWidgetItem* item, const QPoint& pos) const {
        if (!item || !(item->flags() & Qt::ItemIsUserCheckable)) return false;
        const auto index = indexAt(pos);
        if (!index.isValid() || index.column() != 0) return false;
        if (indexFromItem(item, 0) != index) return false;
        QStyleOptionViewItem option;
        option.initFrom(this);
        option.widget = this;
        option.rect = visualRect(index);
        option.features |= QStyleOptionViewItem::HasCheckIndicator;
        option.checkState = item->checkState(0);
        const QRect check = style()->subElementRect(
            QStyle::SE_ItemViewItemCheckIndicator, &option, this);
        return check.contains(pos);
    }
protected:
    void mousePressEvent(QMouseEvent* event) override {
        auto* item = itemAt(event->pos());
        if (event->button() == Qt::LeftButton && item && IsCheckboxHit(item, event->pos())) {
            // 与 itemChanged 的显隐路径共用：不调用基类，避免 Qt 先改选中。
            m_checkboxPress = true;
            item->setCheckState(0, item->checkState(0) == Qt::Checked
                ? Qt::Unchecked : Qt::Checked);
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton) m_checkboxPress = false;
        QTreeWidget::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (m_checkboxPress && event->button() == Qt::LeftButton) { m_checkboxPress = false; event->accept(); return; }
        QTreeWidget::mouseReleaseEvent(event);
    }
    void dropEvent(QDropEvent* event) override {
        auto* source = currentItem();
        auto* target = itemAt(event->pos());
        std::cout << "ROIDROP_ENTER pos=" << event->pos().x() << "," << event->pos().y()
                  << " source=" << (source ? source->text(0).toStdString() : "none")
                  << " target=" << (target ? target->text(0).toStdString() : "none") << '\n';
        if (!validateDrop || !validateDrop(source, target)) {
            // 非法目标不改树，也不让默认拖放把节点搬到无关父级。
            std::cout << "ROIDROP_REJECT\n";
            event->ignore();
            return;
        }
        QTreeWidget::dropEvent(event);
    }
private:
    bool m_checkboxPress = false;
};
QJsonObject Category(const QString& title)
{
    return {{"id","category:"+title},{"title",title},{"kind","category"},{"children",QJsonArray{}}};
}
QJsonObject GroupNode(const QString& name,const QJsonArray& leaves)
{
    bool known=!leaves.isEmpty();
    int visible=0;
    for(const auto value:leaves){
        const auto state=value.toObject()["isVisible"];
        if(!state.isBool())known=false;
        else if(state.toBool())++visible;
    }
    // 未知显隐不能显示成“未勾选”，否则会把未知状态说成隐藏。
    // 图册把分组计数放在右侧第二列，标题只留组名；分组的勾选状态由子项实时汇总。
    return {{"id","roi-group:"+name},{"title",name},{"kind","group"},{"count",leaves.size()},
        {"isVisible",known?QJsonValue(visible==leaves.size()):QJsonValue()},
        {"checkState",visible==0?int(Qt::Unchecked):visible==leaves.size()?int(Qt::Checked):int(Qt::PartiallyChecked)},
        {"children",leaves}};
}
// ROI 类型图标：盒沿用图册的菱形；其余形状用各自符号区分，名称仍取元信息。
QString ShapeGlyph(const QString& shape)
{
    if(shape=="Sphere")return QStringLiteral("○");
    if(shape=="Ellipsoid")return QStringLiteral("⬭");
    if(shape=="Cylinder"||shape=="EllipticCylinder")return QStringLiteral("▱");
    if(shape=="HalfSpace")return QStringLiteral("◐");
    if(shape=="Contour"||shape=="ProjectedContour")return QStringLiteral("⬠");
    if(shape=="Brush")return QStringLiteral("▩");
    if(shape=="MaskReference")return QStringLiteral("▧");
    if(shape=="VoxelSet")return QStringLiteral("▦");
    return QStringLiteral("◇");
}
// 每源八类算法父节点。用户最新裁决：最新 79 原型 ROI 在裁切前；
// 体数据是数据子节点，不在这八类内（TREE_STRUCTURE_SPEC §2.1/§4/验收#1）。
QStringList AlgorithmParentOrder()
{
    return {QStringLiteral("roi"), QStringLiteral("crop"), QStringLiteral("gap"), QStringLiteral("wall"),
        QStringLiteral("part"), QStringLiteral("calibration"), QStringLiteral("surface"), QStringLiteral("archive")};
}
QString AlgorithmParentTitle(const QString& key)
{
    if (key == "roi") return QStringLiteral("ROI");
    if (key == "crop") return QStringLiteral("裁切");
    if (key == "gap") return QStringLiteral("孔隙");
    if (key == "wall") return QStringLiteral("壁厚");
    if (key == "part") return QStringLiteral("零件分割");
    if (key == "calibration") return QStringLiteral("校正校准");
    if (key == "surface") return QStringLiteral("表面");
    if (key == "archive") return QStringLiteral("归档");
    return {};
}
QJsonObject SourceCategoryNode(const QString& sourceId, const QString& key)
{
    return {{"id","category:"+sourceId+":"+key},{"title",AlgorithmParentTitle(key)},
        {"kind","category"},{"parentKey",key},{"sourceDatasetId",sourceId},
        {"count",0},{"selectable",false},{"children",QJsonArray{}}};
}
QJsonObject SourceGroupNode(const QString& sourceId, const QString& parentKey,
    const QString& name, const QJsonArray& leaves)
{
    bool known = !leaves.isEmpty();
    int visible = 0;
    for (const auto value : leaves) {
        const auto leaf = value.toObject();
        if (!leaf["isVisible"].isBool()) { known = false; continue; }
        if (leaf["isVisible"].toBool()) ++visible;
    }
    QJsonObject node{{"id","group:"+sourceId+":"+parentKey+":"+name},{"title",name},
        {"kind","group"},{"parentKey",parentKey},{"sourceDatasetId",sourceId},
        {"count",leaves.size()},{"children",leaves}};
    if (known) {
        node["isVisible"] = true;
        node["checkState"] = visible == 0 ? 0 : visible == leaves.size() ? 2 : 1;
    }
    return node;
}
int CountGroupLeaves(const QJsonArray& children)
{
    int count = 0;
    for (const auto value : children) {
        const auto node = value.toObject();
        const auto kind = node["kind"].toString();
        // 批次仍以批次为计数单位；裁切父结果和各子结果都属于正式产出。
        // 「显示更多」是分页动作行，不是业务叶子，不能计入零件/分组总数。
        if (node["id"].toString() == "parts-show-more") continue;
        // 裁切原始/预览行是预览树骨架，不是已生成结果；但结果可能挂在它们下面。
        if (kind == "crop-original" || kind == "crop-preview") {
            count += CountGroupLeaves(node["children"].toArray());
            continue;
        }
        if (kind != "group" && kind != "category" && kind != "root" && kind != "roi-draft") ++count;
        if (kind == "group" || kind == "crop-result") count += CountGroupLeaves(node["children"].toArray());
    }
    return count;
}
int CountCategoryItems(const QJsonObject& category)
{
    return CountGroupLeaves(category["children"].toArray());
}
QJsonArray GroupsFirst(const QJsonArray& children)
{
    QJsonArray ordered;
    for (const auto value : children)
        if (value.toObject()["kind"].toString() == "group") ordered.append(value);
    for (const auto value : children)
        if (value.toObject()["kind"].toString() != "group") ordered.append(value);
    return ordered;
}
QString NodeSourceId(const QJsonObject& node,
    const QHash<QString,QString>& volumeToSource, const QJsonArray& sources)
{
    auto id = node["sourceDatasetId"].toString();
    if (!id.isEmpty()) return id;
    const auto source = node["source"].toString();
    if (!source.isEmpty() && volumeToSource.contains(source)) return volumeToSource.value(source);
    const auto ref = node["ref"].toString();
    if (!ref.isEmpty() && volumeToSource.contains(ref)) return volumeToSource.value(ref);
    if (sources.size() == 1) return sources.first().toObject()["datasetId"].toString();
    return {};
}
// 本地树身份：多源模式下为 (sourceDatasetId, raw id) 的无碰撞组合；无 source 的
// 旧单根树仍等于 raw id。只用于本地查找/选中，不改 Host 的 id/ref/patch。
QString NodeTreeKey(const QJsonObject& node)
{
    const auto source = node["sourceDatasetId"].toString();
    const auto id = node["id"].toString();
    return source.isEmpty() ? id : source + QChar(ushort(0x1F)) + id;
}
// 去重身份同样按来源限定：两个运行时可能恰好发布相同修订号（如 0:1），
// 裸 ref 去重会静默吞掉第二个源的正式表面叶。无来源的旧单根树仍等于裸 ref。
QString TreeRefKey(const QString& source, const QString& ref)
{
    return source.isEmpty() ? ref : source + QChar(ushort(0x1F)) + ref;
}
// 对象树勾选提交的动作：裁切节点统一走 Crop.Visibility（预览叠加 / 结果工作输入），
// 零件逐件显隐、体数据透明度与 ROI 显隐沿用各自既有动作。
QString VisibilityActionFor(const QJsonObject& node)
{
    const auto kind = node["kind"].toString();
    if (kind.startsWith(QStringLiteral("crop-"))) return QStringLiteral("Visibility");
    if (kind == QStringLiteral("part")) return QStringLiteral("SetPartVisible");
    return node["isVolume"].toBool() ? QStringLiteral("SetVolumeVisible") : QStringLiteral("Visibility");
}
}
ObjectBrowser::ObjectBrowser(QWidget* parent) : QWidget(parent)
{
    setObjectName("sharedObjectBrowser");
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0,0,0,0);layout->setSpacing(8);
    m_search = new QLineEdit(this); m_search->setObjectName("objectSearch");
    m_search->setPlaceholderText("搜索对象"); m_search->setAccessibleName("搜索对象"); m_search->setClearButtonEnabled(true); layout->addWidget(m_search);
    // 多选与批量操作是树端能力；全选/反选放在树上方，不占参数页。
    auto* selectionRow = new QWidget(this);
    auto* selectionLine = new QHBoxLayout(selectionRow);
    selectionLine->setContentsMargins(0, 0, 0, 0); selectionLine->setSpacing(6);
    auto* selectAll = new QToolButton(selectionRow);
    selectAll->setObjectName("scene-select-all"); selectAll->setText("全选");
    selectAll->setProperty("uiCompact", true); selectAll->setToolTip("选择场景树中全部可选节点。");
    auto* invert = new QToolButton(selectionRow);
    invert->setObjectName("scene-invert-selection"); invert->setText("反选");
    invert->setProperty("uiCompact", true); invert->setToolTip("反转场景树当前选择。");
    selectionLine->addWidget(selectAll); selectionLine->addWidget(invert); selectionLine->addStretch(1);
    // batch-11 原型树上方只有搜索框；全选/反选保留控件供测试，不在页面上占位。
    selectionRow->hide();
    layout->addWidget(selectionRow);
    connect(selectAll, &QToolButton::clicked, this, [this] {
        QTreeWidgetItemIterator it(m_tree);
        while (*it) { auto* item = *it; ++it;
            if (item->flags() & Qt::ItemIsSelectable) item->setSelected(true); }
    });
    connect(invert, &QToolButton::clicked, this, [this] {
        QTreeWidgetItemIterator it(m_tree);
        while (*it) { auto* item = *it; ++it;
            if (item->flags() & Qt::ItemIsSelectable) item->setSelected(!item->isSelected()); }
    });
    auto* tree = new ObjectTree(this);
    m_tree = tree;
    tree->setObjectName("workbenchObjects");
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // ROI 拖拽：只允许 ROI 叶节点在 ROI 分类与分组之间移动；落点分组写入元信息。
    tree->setDragDropMode(QAbstractItemView::InternalMove);
    tree->setDefaultDropAction(Qt::MoveAction);
    tree->setDragEnabled(true);
    tree->setAcceptDrops(true);
    tree->setDropIndicatorShown(true);
    tree->validateDrop = [this](QTreeWidgetItem* source, QTreeWidgetItem* target) {
        if (!source || !target || source == target) return false;
        const auto sourceNode = source->data(0, Qt::UserRole).toJsonObject();
        const auto targetNode = target->data(0, Qt::UserRole).toJsonObject();
        const auto sourceKind = sourceNode["kind"].toString();
        // 分组拖动：仅本地组，可拖入组/分类；拒绝自身/后代与跨源跨算法。
        if (sourceKind == "group") {
            if (!sourceNode["isLocal"].toBool()) return false;
            for (auto* ancestor = target; ancestor; ancestor = ancestor->parent())
                if (ancestor == source) return false;
            const auto sourceId = sourceNode["sourceDatasetId"].toString();
            const auto targetId = targetNode["sourceDatasetId"].toString();
            if (!sourceId.isEmpty() && !targetId.isEmpty() && sourceId != targetId) return false;
            QString parentId, parentKey;
            const auto targetKind = targetNode["kind"].toString();
            if (targetKind == "group") {
                parentId = targetNode["id"].toString();
                parentKey = targetNode["parentKey"].toString();
            }
            else if (targetKind == "category") {
                parentKey = targetNode["parentKey"].toString();
            }
            else return false;
            int recordIndex = -1;
            for (int index = 0; index < m_localGroups.size(); ++index)
                if (m_localGroups.at(index).id == sourceNode["id"].toString()) { recordIndex = index; break; }
            if (recordIndex < 0) return false;
            auto& record = m_localGroups[recordIndex];
            if (parentKey.isEmpty() || parentKey != record.parentKey) return false;
            record.parentId = parentId;
            // 让 Qt 先完成内部移动，再按客户端模型重建；避免在 validate 内删掉拖动项。
            QTimer::singleShot(0, this, [this] { Rebuild(); });
            std::cout << "GROUPDROP id=" << record.id.toStdString()
                      << " parent=" << parentId.toStdString() << '\n';
            return true;
        }
        if (sourceKind != "roi") return false;
        // 分组只允许同源移动；跨源/未知来源拒绝，不伪造归属。
        const auto sourceId = sourceNode["sourceDatasetId"].toString();
        const auto targetId = targetNode["sourceDatasetId"].toString();
        if (!sourceId.isEmpty() && !targetId.isEmpty() && sourceId != targetId) return false;
        const auto kind = targetNode["kind"].toString();
        QString group;
        if (kind == "group") group = targetNode["title"].toString().trimmed();
        else if (kind == "root" || (kind == "category" && targetNode["title"].toString() == "ROI")) group.clear();
        else return false;
        SendObjectAction(sourceNode["sourceDatasetId"].toString(), sourceNode["id"].toString(),
            "SetMetadata", {{"group", group}});
        std::cout << "ROIDROP ref=" << sourceNode["ref"].toString().toStdString()
                  << " group=" << group.toStdString() << '\n';
        return true;
    };
    // 图册为无表头两列：第一列层级名称，第二列右对齐显示分组计数。
    m_tree->setHeaderHidden(true);m_tree->setColumnCount(2);m_tree->setUniformRowHeights(true);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    m_tree->setTextElideMode(Qt::ElideRight);m_tree->setIndentation(15);
    m_tree->setAlternatingRowColors(false);m_tree->setAccessibleName("对象与结果目录");
    layout->addWidget(m_tree,1);
    m_addGroup=new QPushButton("＋ 新建分组",this);m_addGroup->setObjectName("scene-add-group");
    m_addGroup->setToolTip("新建的分组只改变当前场景树的组织；持久化分组需 ROI 元信息提交。");
    // 原型通过选中对象右键“建立分组”；底部不再常驻新建按钮。
    m_addGroup->hide();
    layout->addWidget(m_addGroup);
    connect(m_addGroup,&QPushButton::clicked,this,&ObjectBrowser::AddLocalGroup);
    // 树底：左侧“已选 N 项”，与原型 tree-footer 一致。
    auto* treeFooter = new QWidget(this);
    auto* treeFooterLine = new QHBoxLayout(treeFooter);
    treeFooterLine->setContentsMargins(0, 0, 0, 0);
    treeFooterLine->setSpacing(6);
    m_selectionFooter = new QLabel(QStringLiteral("已选 0 项"), treeFooter);
    m_selectionFooter->setObjectName("sceneSelectionCount");
    treeFooterLine->addWidget(m_selectionFooter, 1);
    layout->addWidget(treeFooter);
    m_treeStatus = new QLabel(this);
    m_treeStatus->setObjectName("sceneStatus");
    m_treeStatus->setProperty("feedbackTone", "success");
    m_treeStatus->setWordWrap(true);
    m_treeStatus->hide();
    layout->addWidget(m_treeStatus);
    // 用户打开树对象：左键点击（含已选中行再次点击，此时不发 selectionChanged）
    // 与键盘回车；组/分类/源根与勾选框只是容器或显隐，不算打开。目录刷新、
    // 外部镜像与右键菜单都不会触发本回调。
    const auto activateUserNode=[this](QTreeWidgetItem* item){
        if(!item)return;
        const auto node=item->data(0,Qt::UserRole).toJsonObject();
        const auto kind=node["kind"].toString();
        if(kind==QStringLiteral("root")||kind==QStringLiteral("category")
            ||kind==QStringLiteral("group")||kind==QStringLiteral("part-batch")
            ||kind==QStringLiteral("roi-draft")||kind==QStringLiteral("empty"))return;
        // 裁切原始/预览节点没有数据修订，但左键/回车就是“切换到此预览并从此继续”的
        // 显式意图；勾选仍只切显隐，不经过本入口。
        if(kind==QStringLiteral("crop-preview")||kind==QStringLiteral("crop-original")){
            if(node["actions"].toArray().contains(QStringLiteral("Node")))
                SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),QStringLiteral("Node"));
            return;
        }
        // Stage-15.3：场景设备叶（相机/灯光）只驱动右栏辅助页，不切换模块 Tab。
        if(kind==QStringLiteral("camera")||kind==QStringLiteral("light")){
            if(onSceneDeviceActivate)onSceneDeviceActivate(kind,node["id"].toString());
            return;
        }
        const auto ref=node["ref"].toString();
        if(ref.isEmpty())return;
        if(onUserObjectActivate)onUserObjectActivate(node["id"].toString(),ref);
    };
    // 选中驱动：分组行单击=选中组内全部成员；勾选框只切显隐，不改选中。
    connect(m_tree,&QTreeWidget::itemClicked,this,[this,activateUserNode](QTreeWidgetItem* item,int){
        if(!item)return;
        const auto node=item->data(0,Qt::UserRole).toJsonObject();
        const auto viewportPos=m_tree->viewport()->mapFromGlobal(QCursor::pos());
        const auto kind=node["kind"].toString();
        if(kind=="group" && !CheckboxHit(item,viewportPos)){
            // 组容器不计入对象/ref；单击递归选中全部真实成员并展开成员路径。
            m_tree->clearSelection();
            item->setSelected(true);
            const std::function<void(QTreeWidgetItem*)> selectRecursive = [&](QTreeWidgetItem* parent){
                if(!parent)return;
                parent->setExpanded(true);
                for(int index=0;index<parent->childCount();++index){
                    auto* child=parent->child(index);
                    child->setSelected(true);
                    selectRecursive(child);
                }
            };
            selectRecursive(item);
            m_tree->setCurrentItem(item);
        }
        // 批次行的成员由 SelectedObjectNodes/SelectedRoiNodes 展开计数；
        // 不逐行 setSelected，避免大零件批的 UI 开销。
        if(node["id"].toString()=="parts-show-more"&&node["actions"].toArray().contains("ShowMoreParts")) {
            SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),"ShowMoreParts");
            return;
        }
        // 已选中行再次左键点击不会发 selectionChanged，但仍是切换到该对象的意图；
        // 复选勾选只切显隐，不算打开。
        if(!CheckboxHit(item,viewportPos))activateUserNode(item);
    });
    connect(m_tree,&QTreeWidget::itemActivated,this,[activateUserNode](QTreeWidgetItem* item,int){
        activateUserNode(item);
    });
    connect(m_tree,&QTreeWidget::itemSelectionChanged,this,[this]{UpdateSelectionSummary();});
    connect(m_tree,&QTreeWidget::itemChanged,this,[this](QTreeWidgetItem* item,int column){
        if(column!=0)return;
        const auto node=item->data(0,Qt::UserRole).toJsonObject();
        // 灯光叶：勾选直接驱动前端灯模型，并同步父“灯光”三态；不发送模块动作。
        if(node["kind"]=="light" && node["isVisible"].isBool()){
            const bool visible=item->checkState(0)==Qt::Checked;
            if(onSceneDeviceVisibility)
                onSceneDeviceVisibility(node["kind"].toString(),node["id"].toString(),visible);
            for(auto* parent=item->parent();parent;parent=parent->parent()){
                const auto parentNode=parent->data(0,Qt::UserRole).toJsonObject();
                if(parentNode["id"].toString()!=QStringLiteral("scene:light"))continue;
                int checked=0,partial=0;
                for(int index=0;index<parent->childCount();++index){
                    const auto state=parent->child(index)->checkState(0);
                    if(state==Qt::Checked)++checked;
                    else if(state==Qt::PartiallyChecked)++partial;
                }
                const auto aggregate=checked==parent->childCount()?Qt::Checked
                    :(checked==0&&partial==0)?Qt::Unchecked:Qt::PartiallyChecked;
                const QSignalBlocker blocker(m_tree);
                parent->setCheckState(0,aggregate);
            }
            return;
        }
        if(node["kind"]=="part-batch"){
            // 批次名只在当前会话保存；改名走 Part.RenameBatch，不触碰零件实体。
            // 显示标题带“ · N 件”，写回前剥掉计数后缀，存储永远只保存纯名称。
            if(node["actions"].toArray().contains("RenameBatch") && item->text(0)!=node["title"].toString()){
                auto name=item->text(0);
                static const QRegularExpression suffix("\\s*·\\s*\\d+\\s*件\\s*$");
                name.remove(suffix);
                SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),"RenameBatch",{{"name",name.trimmed()}});
                return;
            }
            if(!node["isVisible"].isBool())return;
            const bool visible=item->checkState(0)==Qt::Checked;
            const QSignalBlocker blocker(m_tree);
            // 正式目录按全量成员提交，投影行数不影响显隐。
            if(node["actions"].toArray().contains("SetBatchVisible")){
                SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),"SetBatchVisible",{{"isVisible",visible}});
                return;
            }
            // 已处于目标状态的成员跳过，减少逐件提交与观察。
            std::vector<std::pair<QString,QString>> targets;
            for(int index=0;index<item->childCount();++index){
                const auto leaf=item->child(index)->data(0,Qt::UserRole).toJsonObject();
                if(!leaf["id"].toString().startsWith("part:"))continue;
                if(leaf["partVisible"].isBool() && leaf["partVisible"].toBool()==visible)continue;
                targets.emplace_back(leaf["sourceDatasetId"].toString(),leaf["id"].toString());
            }
            for(const auto& target:targets)SendObjectAction(target.first,target.second,"SetPartVisible",{{"isVisible",visible}});
            return;
        }
        // 具体零件行勾选：按该行绑定直接定位零件提交，不要求它正好是当前选中行；
        // 未选中的其他零件行同样可独立显隐。批次三态先按已投影成员即时汇总，
        // 后端回执刷新后再以全量目录（含未投影成员）为准。
        if(node["kind"]==QStringLiteral("part") && node["binding"].isObject()){
            const bool visible=item->checkState(0)==Qt::Checked;
            SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),
                QStringLiteral("SetPartVisible"),{{"isVisible",visible}});
            for(auto* parent=item->parent();parent;parent=parent->parent()){
                if(parent->data(0,Qt::UserRole).toJsonObject()["kind"].toString()
                    !=QStringLiteral("part-batch"))continue;
                int checked=0,partial=0;
                for(int index=0;index<parent->childCount();++index){
                    const auto state=parent->child(index)->checkState(0);
                    if(state==Qt::Checked)++checked;
                    else if(state==Qt::PartiallyChecked)++partial;
                }
                const auto aggregate=checked==parent->childCount()?Qt::Checked
                    :(checked==0&&partial==0)?Qt::Unchecked:Qt::PartiallyChecked;
                const QSignalBlocker blocker(m_tree);
                parent->setCheckState(0,aggregate);
            }
            return;
        }
        if(!node["isVisible"].isBool())return;
        const bool visible=item->checkState(0)==Qt::Checked;
        const auto kind=node["kind"].toString();
        if(kind=="crop-preview"||kind=="crop-original"||kind=="crop-result"){
            // 裁切勾选不落本地真源：预览/原始行切换当前叠加节点（隐藏即退回父节点），
            // 结果行切换该结果修订是否作为当前工作输入显示；均按后端观察状态回读。
            m_pendingVisibility.insert(node["sourceDatasetId"].toString()+"\n"+node["id"].toString());
            SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),
                "Visibility",{{"isVisible",visible}});
            return;
        }
        if(node["kind"]=="group"){
            // 分组眼睛递归到所有真实叶子；嵌套组复选框同态，但选择仍是独立集合。
            const QSignalBlocker blocker(m_tree);
            const std::function<void(QTreeWidgetItem*)> setRecursive = [&](QTreeWidgetItem* parent) {
                for (int index = 0; index < parent->childCount(); ++index) {
                    auto* child = parent->child(index);
                    if (child->flags() & Qt::ItemIsUserCheckable)
                        child->setCheckState(0, visible ? Qt::Checked : Qt::Unchecked);
                    setRecursive(child);
                }
            };
            setRecursive(item);
            // 只下发状态确实变化的叶项；组内已一致时不再产生逐对象请求风暴。
            const std::function<void(const QJsonArray&)> sendLeafChanges = [&](const QJsonArray& children) {
                for (const auto value : children) {
                    const auto leaf = value.toObject();
                    if (leaf["kind"].toString() == "group") {
                        sendLeafChanges(leaf["children"].toArray());
                        continue;
                    }
                    if (!leaf["isVisible"].isBool() || leaf["isVisible"].toBool() == visible) continue;
                    SendObjectAction(leaf["sourceDatasetId"].toString(), leaf["id"].toString(),
                        VisibilityActionFor(leaf), {{"isVisible", visible}});
                }
            };
            sendLeafChanges(node["children"].toArray());
            return;
        }
        if (node["kind"] == "surface") {
            // 保留最后一次后端回读，失败时也不会留下虚假的勾选。
            const QSignalBlocker blocker(m_tree);
            item->setCheckState(0, node["isVisible"].toBool() ? Qt::Checked : Qt::Unchecked);
        }
        // ROI 没有同步回读：登记本次勾选，下一次目录刷新至少重走一次协调，
        // 动作失败时复选框会回到后端真实显隐而不是停在用户点击值上。
        if (node["kind"] == "roi")
            m_pendingVisibility.insert(node["sourceDatasetId"].toString() + "\n" + node["id"].toString());
        SendObjectAction(node["sourceDatasetId"].toString(),node["id"].toString(),VisibilityActionFor(node),{{"isVisible",visible}});
        // 分组眼睛递归向上：嵌套组按直接子项聚合为全选/半选/全不选。
        for (auto* parent = item->parent(); parent; parent = parent->parent()) {
            const auto parentNode = parent->data(0, Qt::UserRole).toJsonObject();
            if (parentNode["kind"] != "group" || !parentNode["isVisible"].isBool()) continue;
            int checked = 0, partial = 0;
            for (int index = 0; index < parent->childCount(); ++index) {
                const auto state = parent->child(index)->checkState(0);
                if (state == Qt::Checked) ++checked;
                else if (state == Qt::PartiallyChecked) ++partial;
            }
            const auto aggregate = checked == parent->childCount() ? Qt::Checked
                : (checked == 0 && partial == 0) ? Qt::Unchecked : Qt::PartiallyChecked;
            const QSignalBlocker blocker(m_tree);
            parent->setCheckState(0, aggregate);
        }
    });
    connect(m_search,&QLineEdit::textChanged,this,[this]{
        if (onSearchChanged) onSearchChanged();
        FilterObjects();
    });
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tree,&QTreeWidget::customContextMenuRequested,this,[this](const QPoint& point) {
        QMenu menu(this);
        AlignedMenuStyle::ApplyMenuStyle(&menu);
        const auto selectAll=[this] {
            QTreeWidgetItemIterator it(m_tree);
            while(*it){auto* entry=*it;++it;if(entry->flags()&Qt::ItemIsSelectable)entry->setSelected(true);}
        };
        const auto invert=[this] {
            QTreeWidgetItemIterator it(m_tree);
            while(*it){auto* entry=*it;++it;if(entry->flags()&Qt::ItemIsSelectable)entry->setSelected(!entry->isSelected());}
        };
        auto* item=m_tree->itemAt(point);
        if(!item){
            // 空白处右键只提供选择类操作，不伪造对象动作。
            menu.addAction("全选",this,selectAll);
            menu.addAction("反选",this,invert);
            menu.exec(m_tree->viewport()->mapToGlobal(point));
            return;
        }
        if((item->flags()&Qt::ItemIsSelectable) && !item->isSelected()){
            m_tree->clearSelection();item->setSelected(true);
        }
        // 右键已选中项只更新 current，不收起 Ctrl 多选：菜单必须看到完整已选 refs。
        m_tree->setCurrentItem(item,0,QItemSelectionModel::NoUpdate);
        const auto selected=m_tree->selectedItems();
        const auto node=item->data(0,Qt::UserRole).toJsonObject(); const auto ref=node["ref"].toString();
        const auto id=node["id"].toString();
        // 本地动作必须带行实际来源；多源下不得按 raw id 回退到首个同名节点/active。
        const auto sourceId=node["sourceDatasetId"].toString();
        // Stage-15.3：右键扩展菜单（零件/表面/ROI 外观入口由各 Lane 按 kind 追加）。
        const auto extendMenu=[&] {
            if(!onContextMenuExtend)return;
            QStringList selectedIds;
            for(auto* entry:m_tree->selectedItems())
                selectedIds.append(entry->data(0,Qt::UserRole).toJsonObject()["id"].toString());
            onContextMenuExtend(menu,node,selectedIds,sourceId);
        };
        const auto activeSource=CurrentSourceId();
        const bool inactiveSource=!m_lastSources.isEmpty() && sourceId!=activeSource;
        const auto limitToActive=[&](QAction* action){
            action->setEnabled(!inactiveSource);
            if(inactiveSource)action->setToolTip(QStringLiteral("请先切换到此数据源。"));
        };
        const bool isRoi=node["kind"].toString()=="roi";
        const bool isGroup=node["kind"].toString()=="group";
        // 右键分组行时先展开选中成员，菜单动作作用于成员集合（组行不计入已选数）。
        const bool groupMenu=isGroup && selected.size()<=1;
        if(groupMenu){
            item->setSelected(true);
            for(int index=0;index<item->childCount();++index)
                item->child(index)->setSelected(true);
        }
        // 右键点击只改变当前项；若 selection 未变不会触发 itemSelectionChanged，
        // 这里显式刷新上下文，保证显式 primary 与实际当前项一致。
        UpdateSelectionSummary();
        const bool allSelectedRoi=std::all_of(selected.begin(),selected.end(),[](const auto* entry){
            return entry->data(0,Qt::UserRole).toJsonObject()["kind"]=="roi";
        });
        if((isRoi && allSelectedRoi) || groupMenu){
            // batch-11 110：菜单顺序/分组语义与图册一致；分组行展开为成员，不计入已选数。
            const auto leaves=SelectedRoiNodes();
            const auto showTreeStatus=[this](const QString& text){
                if(!m_treeStatus)return;
                m_treeStatus->setText(text);
                m_treeStatus->show();
                QTimer::singleShot(6000,m_treeStatus,[this]{if(m_treeStatus)m_treeStatus->hide();});
            };
            auto* header=menu.addAction(QStringLiteral("已选 %1 个 ROI").arg(leaves.size()));
            header->setEnabled(false);
            menu.addSeparator();
            menu.addAction(QStringLiteral("定位所选"),this,[this,item]{
                if(!item)return;
                m_tree->scrollToItem(item);
                m_tree->setCurrentItem(item);
            });
            QSet<QString> leafSources;
            QSet<QString> leafParents;
            for(const auto& value:leaves){
                const auto leaf=value.toObject();
                const auto source=leaf["sourceDatasetId"].toString();
                if(!source.isEmpty())leafSources.insert(source);
                const auto parent=leaf["parentKey"].toString();
                if(!parent.isEmpty())leafParents.insert(parent);
            }
            const bool sameSource=leafSources.size()<=1;
            const bool sameParent=leafParents.size()<=1;
            if(!leaves.isEmpty()){
                auto* input=menu.addAction(QStringLiteral("设为 ROI 输入"),this,[this,leaves,leafSources]{
                    QJsonArray refs,names;
                    for(const auto& value:leaves){
                        const auto leaf=value.toObject();
                        refs.append(leaf["ref"].toString());
                        names.append(leaf["title"].toString());
                    }
                    // 显式 primary 只在“当前项=真实 ROI 且被选中且属于本次 refs”时随快照传入；
                    // 组容器/无当前对象时传空，由参数页让差集明确失败而不是偷取首个。
                    QString primaryRef=GetSelectionContext().primaryRef;
                    if(!primaryRef.isEmpty()&&!refs.contains(QJsonValue(primaryRef)))
                        primaryRef.clear();
                    QJsonObject patch{{"refs",refs},{"names",names},{"primaryRef",primaryRef}};
                    if(leafSources.size()==1)patch["$sourceDatasetId"]=*leafSources.begin();
                    if(onAction)onAction("Roi","SetRoiInputs",patch);
                });
                if(!sameSource || (!m_lastSources.isEmpty() &&
                    (leafSources.size()!=1 || !leafSources.contains(activeSource)))){
                    input->setEnabled(false);
                    input->setToolTip(!sameSource ? QStringLiteral("跨源选择不能设为单一 ROI 输入源。")
                        : QStringLiteral("请先切换到此数据源。"));
                }
            }
            if(!isGroup && !leaves.isEmpty()){
                auto* create=menu.addAction(QStringLiteral("建立分组"),this,[this,leaves,showTreeStatus]{
                    bool ok=false;
                    const auto group=QInputDialog::getText(m_tree,QStringLiteral("建立分组"),
                        QStringLiteral("分组名称"),QLineEdit::Normal,QString(),&ok).trimmed();
                    if(!ok || group.isEmpty())return;
                    for(const auto& value:leaves)
                        SendObjectAction(value.toObject()["sourceDatasetId"].toString(),
                            value.toObject()["id"].toString(),"SetMetadata",{{"group",group}});
                    showTreeStatus(QStringLiteral("已建立分组 %1（%2 个节点）").arg(group).arg(leaves.size()));
                });
                if(!sameSource || !sameParent){
                    create->setEnabled(false);
                    create->setToolTip(QStringLiteral("分组内对象必须同类型同源。"));
                }
            }
            const bool singleRoi=isRoi && selected.size()==1 && leaves.size()==1;
            if(isGroup || singleRoi){
                menu.addAction(QStringLiteral("重命名…"),this,[this,item,isGroup,sourceId,id]{
                    if(!item)return;
                    bool ok=false;
                    QString current=item->text(0);
                    if(!isGroup){
                        const auto metadata=item->data(0,Qt::UserRole).toJsonObject()["patches"].toObject()["SetMetadata"].toObject();
                        current=metadata["name"].toString(current);
                    }
                    const auto name=QInputDialog::getText(m_tree,
                        isGroup?QStringLiteral("重命名分组"):QStringLiteral("重命名 ROI"),
                        QStringLiteral("名称"),QLineEdit::Normal,current,&ok).trimmed();
                    if(!ok || name.isEmpty())return;
                    if(isGroup){
                        for(int index=0;index<item->childCount();++index){
                            const auto leaf=item->child(index)->data(0,Qt::UserRole).toJsonObject();
                            SendObjectAction(leaf["sourceDatasetId"].toString(),leaf["id"].toString(),"SetMetadata",{{"group",name}});
                        }
                    }else{
                        SendObjectAction(sourceId,id,
                            "SetMetadata",{{"name",name}});
                    }
                });
            }
            if(isGroup){
                auto* edit=menu.addAction(QStringLiteral("编辑"));
                edit->setEnabled(false);
                edit->setToolTip(QStringLiteral("当前版本不支持编辑分组。"));
            } else if(singleRoi && node["actions"].toArray().contains("Edit"))
                limitToActive(menu.addAction(QStringLiteral("编辑"),this,[this,id,sourceId]{SendObjectAction(sourceId,id,"Edit");}));
            else if(singleRoi){
                auto* edit=menu.addAction(QStringLiteral("编辑"));
                edit->setEnabled(false);
                edit->setToolTip(QStringLiteral("当前 ROI 不支持编辑动作。"));
            }
            if (singleRoi && node["actions"].toArray().contains(QStringLiteral("Copy"))) {
                // 复制需要可读名称；节点补丁里已有元信息，副本名由当前名派生。
                auto* copy = menu.addAction(QStringLiteral("复制 ROI"), this, [this, id, sourceId, node] {
                    const auto metadata = node["patches"].toObject()[QStringLiteral("SetMetadata")].toObject();
                    auto name = metadata[QStringLiteral("name")].toString();
                    if (name.isEmpty()) name = QStringLiteral("区域");
                    SendObjectAction(sourceId, id, QStringLiteral("Copy"),
                        {{QStringLiteral("name"), name + QStringLiteral(" 副本")}});
                });
                limitToActive(copy);
            }
            if (singleRoi && node["actions"].toArray().contains(QStringLiteral("SetMetadata"))) {
                const bool archived = node["isArchived"].toBool();
                auto* archive = menu.addAction(archived ? QStringLiteral("取消归档") : QStringLiteral("归档"),
                    this, [this, id, sourceId, archived] {
                        SendObjectAction(sourceId, id, QStringLiteral("SetMetadata"),
                            {{QStringLiteral("isArchived"), !archived}});
                    });
                limitToActive(archive);
            }
            if(!leaves.isEmpty())
                menu.addAction(QStringLiteral("删除"),this,[this,item,isGroup,leaves,showTreeStatus]{
                    if(isGroup){
                        if(QMessageBox::question(m_tree,QStringLiteral("删除分组"),
                            QStringLiteral("删除分组并保留组内节点？"),
                            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
                        DeleteGroup(item);
                        showTreeStatus(QStringLiteral("已删除分组，组内节点已保留。"));
                        return;
                    }
                    if(QMessageBox::question(m_tree,QStringLiteral("删除 ROI"),
                        QStringLiteral("删除选中的 %1 个 ROI？").arg(leaves.size()),
                        QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
                    for(const auto& value:leaves)
                        SendObjectAction(value.toObject()["sourceDatasetId"].toString(),
                            value.toObject()["id"].toString(),"Remove");
                });
            if(isGroup){
                // 组节点换父/跨源移动没有已授数据迁移模型：保留入口但禁提交。
                auto* move=menu.addAction(QStringLiteral("移动分组"));
                move->setEnabled(false);
                move->setToolTip(QStringLiteral("分组不能整体移动，请移动组内 ROI。"));
            } else {
                auto* move=menu.addAction(QStringLiteral("移动分组"),this,[this,leaves,showTreeStatus]{
                    bool ok=false;
                    const auto group=QInputDialog::getText(m_tree,QStringLiteral("移动分组"),
                        QStringLiteral("目标分组名称（留空移出分组）"),QLineEdit::Normal,QString(),&ok).trimmed();
                    if(!ok)return;
                    QSet<QString> sources;
                    for(const auto& value:leaves){
                        const auto source=value.toObject()["sourceDatasetId"].toString();
                        if(!source.isEmpty())sources.insert(source);
                    }
                    if(sources.size()>1){
                        showTreeStatus(QStringLiteral("跨源选择不能移动到同一分组。"));
                        return;
                    }
                    for(const auto& value:leaves)
                        SendObjectAction(value.toObject()["sourceDatasetId"].toString(),
                            value.toObject()["id"].toString(),"SetMetadata",{{"group",group}});
                    showTreeStatus(group.isEmpty()?QStringLiteral("已移出分组"):QStringLiteral("已移动到分组 %1").arg(group));
                });
                if(!sameSource || !sameParent){
                    move->setEnabled(false);
                    move->setToolTip(!sameSource
                        ? QStringLiteral("跨源选择不能移动到同一分组。")
                        : QStringLiteral("跨分类选择不能移动到同一分组。"));
                }
            }
            if(isGroup)
                menu.addAction(QStringLiteral("删除分组"),this,[this,item,showTreeStatus]{
                    if(!item)return;
                    if(QMessageBox::question(m_tree,QStringLiteral("删除分组"),
                        QStringLiteral("删除分组并保留组内节点？"),
                        QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
                    DeleteGroup(item);
                    showTreeStatus(QStringLiteral("已删除分组，组内节点已保留。"));
                });
            if(leaves.size()>1 || isGroup){
                menu.addAction(QStringLiteral("批量显示"),this,[this,leaves]{
                    for(const auto& value:leaves){
                        const auto leaf=value.toObject();
                        if(!leaf["isVisible"].isBool())continue;
                        SendObjectAction(leaf["sourceDatasetId"].toString(),leaf["id"].toString(),VisibilityActionFor(leaf),{{"isVisible",true}});
                    }
                });
                menu.addAction(QStringLiteral("批量隐藏"),this,[this,leaves]{
                    for(const auto& value:leaves){
                        const auto leaf=value.toObject();
                        if(!leaf["isVisible"].isBool())continue;
                        SendObjectAction(leaf["sourceDatasetId"].toString(),leaf["id"].toString(),VisibilityActionFor(leaf),{{"isVisible",false}});
                    }
                });
                // 原型有批量高亮/取消高亮，但 Host 只有单 ROI ShowRoi；禁提交，不伪造显示状态。
                for(const auto& text:{QStringLiteral("批量高亮"),QStringLiteral("取消高亮")}){
                    auto* highlight=menu.addAction(text);
                    highlight->setEnabled(false);
                    highlight->setToolTip(QStringLiteral("当前版本不支持批量高亮。"));
                }
            }else if(singleRoi){
                for(const bool visible:{true,false})
                    menu.addAction(visible?QStringLiteral("显示"):QStringLiteral("隐藏"),this,[this,id,sourceId,visible]{
                        SendObjectAction(sourceId,id,"Visibility",{{"isVisible",visible}});
                    });
            }
            extendMenu();
            menu.exec(m_tree->viewport()->mapToGlobal(point));
            return;
        }
        // 多选批量操作：显隐、删除 ROI、移动到分组。
        if(selected.size()>1){
            menu.addAction("批量显示",this,[this,selected] {
                for(auto* entry:selected){const auto n=entry->data(0,Qt::UserRole).toJsonObject();
                    if(!n["isVisible"].isBool())continue;
                    SendObjectAction(n["sourceDatasetId"].toString(),n["id"].toString(),VisibilityActionFor(n),{{"isVisible",true}});}
            });
            menu.addAction("批量隐藏",this,[this,selected] {
                for(auto* entry:selected){const auto n=entry->data(0,Qt::UserRole).toJsonObject();
                    if(!n["isVisible"].isBool())continue;
                    SendObjectAction(n["sourceDatasetId"].toString(),n["id"].toString(),VisibilityActionFor(n),{{"isVisible",false}});}
            });
            const auto allRoi=std::all_of(selected.begin(),selected.end(),[](QTreeWidgetItem* entry){
                return entry->data(0,Qt::UserRole).toJsonObject()["kind"].toString()=="roi";});
            if(allRoi){
                menu.addAction("批量删除 ROI…",this,[this,selected] {
                    if(QMessageBox::question(m_tree,QStringLiteral("批量删除 ROI"),
                        QStringLiteral("删除选中的 %1 个 ROI？").arg(selected.size()),
                        QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
                    for(auto* entry:selected){const auto n=entry->data(0,Qt::UserRole).toJsonObject();
                        SendObjectAction(n["sourceDatasetId"].toString(),n["id"].toString(),"Remove");}
                });
                menu.addAction("批量移动到分组…",this,[this,selected] {
                    bool ok=false;
                    const auto group=QInputDialog::getText(m_tree,QStringLiteral("移动到分组"),
                        QStringLiteral("分组名称（留空移出分组）"),QLineEdit::Normal,QString(),&ok);
                    if(!ok)return;
                    for(auto* entry:selected){const auto n=entry->data(0,Qt::UserRole).toJsonObject();
                        SendObjectAction(n["sourceDatasetId"].toString(),n["id"].toString(),
                            "SetMetadata",{{"group",group.trimmed()}});}
                });
            }
            extendMenu();
            menu.exec(m_tree->viewport()->mapToGlobal(point));
            return;
        }
        if(node["kind"]=="part-batch"){
            if(node["actions"].toArray().contains("RenameBatch"))
                menu.addAction("重命名批次",this,[this,item]{m_tree->editItem(item,0);});
            menu.addSeparator();
        }
        if(node["kind"]=="group"){
            menu.addSeparator();
            menu.addAction("删除分组",this,[this,item]{DeleteGroup(item);});
        }
        // 裁切输出自带“查看报告”（ViewOutput）：只保留一个入口，不再追加通用项。
        if(!ref.isEmpty() && !node["actions"].toArray().contains(QStringLiteral("ViewOutput")))
            menu.addAction("查看报告",this,[this,id,sourceId] {
                QJsonObject target;
                if(FindNode(m_objects,sourceId,id,target) && onReport)
                    onReport(sourceId,target["ref"].toString(),target["isVolume"].toBool());
            });
        if(node["isVolume"].toBool() && node["actions"].toArray().contains("SetVolumeVisible"))for(const bool visible:{true,false})
            menu.addAction(visible?"显示当前三维体数据":"隐藏当前三维体数据",this,[this,id,sourceId,visible]{SendObjectAction(sourceId,id,"SetVolumeVisible",{{"isVisible",visible}});});
        for(const auto value:node["actions"].toArray()) {
            const auto action=value.toString();
            const auto module = node["dataActions"].toArray().contains(action) ? QStringLiteral("Data") : node["module"].toString();
            if(action=="SetVolumeVisible")continue;
            if(action=="SaveRoiDraft"||action=="DiscardRoiDraft")continue;
            if(action=="Visibility") {
                for(const bool visible:{true,false})menu.addAction(visible?"显示此对象":"隐藏此对象",this,[this,id,sourceId,visible] {
                    SendObjectAction(sourceId,id,"Visibility",{{"isVisible",visible}});
                });
                continue;
            }
            // 具体零件的显隐走 SetPartVisible；右键直接给出显示/隐藏两项，
            // 不再落到带默认参数的“设置显隐”一次提交。
            if(action=="SetPartVisible") {
                for(const bool visible:{true,false})menu.addAction(visible?"显示此零件":"隐藏此零件",this,[this,id,sourceId,visible] {
                    SendObjectAction(sourceId,id,"SetPartVisible",{{"isVisible",visible}});
                });
                continue;
            }
            const auto kind=node["kind"].toString();
            const auto text = action=="CreateRoiFromSurface" ? QStringLiteral("生成 ROI…")
                : action=="Node" && kind=="crop-preview" ? QStringLiteral("从此节点继续裁切")
                : action=="Node" && kind=="crop-original" ? QStringLiteral("回到原始状态预览")
                : action == "BuildResult" && kind == "crop-preview" ? QStringLiteral("生成新体数据对象")
                : action=="UnloadResult" && (id=="volume:"+sourceId || id=="source:"+sourceId)
                    && node["status"].toString()==QStringLiteral("其他体数据") ? QStringLiteral("关闭数据集")
                : action=="UnloadResult" && (kind=="root"
                    || ((id=="volume:"+sourceId || id=="source:"+sourceId)
                        && node["status"].toString()==QStringLiteral("当前输入")))
                    ? QStringLiteral("关闭当前数据")
                : action=="UnloadResult" && (kind=="labels" || kind=="result" || kind=="crop-result") ? QStringLiteral("删除结果")
                : action=="ActivateResult" && (kind=="labels" || kind=="result") ? QStringLiteral("显示此结果")
                : GetActionText(module,action);
            auto* entry=menu.addAction(text,this,[this,id,sourceId,action] {
                SendObjectAction(sourceId,id,action);
            });
            const bool datasetAction=(action=="UseData" || action=="UnloadResult")
                && (id=="source:"+sourceId || id=="volume:"+sourceId);
            if(!datasetAction && !CanInvokeObjectActionOnInactiveSource(action))limitToActive(entry);
        }
        extendMenu();
        if(!menu.isEmpty()) menu.exec(m_tree->viewport()->mapToGlobal(point));
    });
}
void ObjectBrowser::SetObjects(const QJsonObject& graph,const QJsonArray& regions,
    const QJsonArray& moduleNodes,const QString& current,const QStringList& roiActions,std::optional<double> currentOpacity,const QString& currentName)
{
    QJsonObject root;
    root["id"]="scene:root";root["kind"]="root";root["children"]=QJsonArray{};
    const auto sources = graph["sources"].toArray();
    m_lastSources = sources;
    m_knownSourceIds.clear();
    QString activeSourceId;
    for (const auto value : sources) {
        const auto source = value.toObject();
        const auto datasetId = source["datasetId"].toString();
        if (!datasetId.isEmpty()) m_knownSourceIds.insert(datasetId);
        if (source["isCurrent"].toBool() && activeSourceId.isEmpty()) activeSourceId = datasetId;
    }
    // 保存最近输入：本地新建/删除分组后按同一目录输入重建，不读取业务数据。
    m_lastGraph=graph;m_lastRegions=regions;m_lastModuleNodes=moduleNodes;m_lastCurrent=current;
    m_lastRoiActions=roiActions;m_lastOpacity=currentOpacity;m_lastCurrentName=currentName;
    const bool hasCurrent=!current.isEmpty();
    const bool anyData=hasCurrent || !graph["nodes"].toArray().isEmpty() || !regions.isEmpty() || !moduleNodes.isEmpty();
    if(!anyData){
        root["id"]="scene:empty";root["kind"]="empty";
        root["title"]="尚未载入体数据";
    }else{
        // source 根：当前工作输入；其他体数据作为根下的“数据”分类，仍可单独采用。
        root["title"]=hasCurrent?(currentName.isEmpty()?"当前输入":currentName):"尚未载入体数据";
        if(hasCurrent){
            root["ref"]=current;root["isVolume"]=true;root["module"]="Data";
            // 关闭当前数据：有另一份体数据时先切到它再卸载；只有一份时卸载回空态。
            QString otherVolume;
            for(const auto value:graph["nodes"].toArray()){
                const auto data=value.toObject();
                if(!data["isVolume"].toBool())continue;
                const auto ref=data["ref"].toString();
                if(!ref.isEmpty() && ref!=current){otherVolume=ref;break;}
            }
            QJsonArray actions{"UseData","UnloadResult"};
            if(currentOpacity)actions.append("SetVolumeVisible");
            root["actions"]=actions;
            // 关闭当前数据不是删除：补丁不得携带 isResult/releaseRetained，
            // 依赖保护照常拦截并显示占用者。
            root["patches"]=QJsonObject{{"UseData",QJsonObject{{"graphRevision",current}}},
                {"UnloadResult",QJsonObject{{"graphRevision",current},{"switchTo",otherVolume}}},
                {"SetVolumeVisible",QJsonObject{{"graphRevision",current}}}};
            if(currentOpacity)root["isVisible"]=*currentOpacity>0;
        }
        QHash<QString, QJsonArray> categoryChildren;
        QHash<QString, QJsonArray> roiGroups;
        QJsonArray roiRows;
        QSet<QString> represented;
        QHash<QString, QJsonObject> graphByCropKey;
        QHash<QString, QJsonObject> graphByRef;
        for (const auto& value : graph["nodes"].toArray()) {
            auto data = value.toObject();
            graphByRef.insert(data["ref"].toString(), data);
            data["id"] = "crop:" + data["ref"].toString();
            graphByCropKey.insert(NodeTreeKey(data), data);
        }
        for(const auto value:regions) {
            const auto roi=value.toObject(); const auto ref=roi["roi"].toString();
            // 回切工作输入后，当前数据集里属于旧修订的活动 ROI 不再投影（例如 D1 上的 ROI 1）；
            // 归档 ROI 是历史目录，其它数据源的 ROI 仍保留在各自源根下。
            if (!activeSourceId.isEmpty() && !current.isEmpty()
                && !roi["isArchived"].toBool()
                && roi["sourceDatasetId"].toString() == activeSourceId
                && roi["source"].toString() != current) continue;
            represented.insert(TreeRefKey(roi["sourceDatasetId"].toString(), ref));
            QJsonArray actions;
            for(const auto* action:{"Edit","Visibility","Copy","SetMetadata","Remove","OpenCrop","OpenGap"}) {
                if(!roiActions.contains(action))continue;
                if((QString(action)=="OpenCrop" || QString(action)=="OpenGap") && (roi["isArchived"].toBool() || roi["source"]!=current))continue;
                actions.append(QString(action));
            }
            const QString shape=roi["shape"].toString();
            const auto revision=roi["publishedRevision"].toObject();
            QString status=roi["isArchived"].toBool()?QStringLiteral("已归档"):QStringLiteral("已保存");
            status+=QStringLiteral(" · ")+GetRoiOriginText(roi,revision);
            QJsonObject leaf{{"id","roi:"+ref},{"title",ShapeGlyph(shape)+" "+(roi["name"].toString().isEmpty()?QString("未命名 ROI"):roi["name"].toString())},
                {"kind","roi"},{"status",status},
                {"ref",ref},{"module","Roi"},{"source",roi["source"]},
                {"sourceDatasetId",roi["sourceDatasetId"]},
                {"parentKey",roi["isArchived"].toBool()?QStringLiteral("archive"):QStringLiteral("roi")},
                {"isArchived",roi["isArchived"].toBool()},{"actions",actions},
                {"patches",QJsonObject{{"Edit",QJsonObject{{"roi",ref}}},{"Visibility",QJsonObject{{"roi",ref}}},{"Copy",QJsonObject{{"roi",ref}}},
                    {"SetMetadata",QJsonObject{{"roi",ref},{"name",roi["name"]},{"group",roi["group"]},{"description",roi["description"]},{"isArchived",roi["isArchived"]}}},
                    {"Remove",QJsonObject{{"roi",ref}}},
                    {"OpenCrop",QJsonObject{{"roi",ref}}},{"OpenGap",QJsonObject{{"roi",ref}}}}}};
            leaf["tooltip"]=status;
            if(actions.contains("Visibility"))leaf["isVisible"]=roi["isVisible"];
            const auto group=roi["group"].toString().trimmed();
            if (group.isEmpty()) roiRows.append(leaf);
            else {
                if (!roiGroups.contains(group)) roiRows.append(group);
                roiGroups[group].append(leaf);
            }
        }
        for (const auto value : roiRows) {
            if (value.isString()) categoryChildren["ROI"].append(GroupNode(value.toString(), roiGroups.value(value.toString())));
            else categoryChildren["ROI"].append(value);
        }
        // 用户 I-48 规则：草稿不进入场景树；页面 Save/Cancel 与后端草稿保留。
        // 本地分组：空组可存在；顶层组归其算法分类，嵌套组由 BuildSourceRoots 递归展开。
        for(const auto& local : m_localGroups) {
            if(!local.parentId.isEmpty()) continue;
            const auto categoryTitle = AlgorithmParentTitle(local.parentKey);
            if(categoryTitle.isEmpty()) continue;
            bool present=false;
            for (const auto value : categoryChildren.value(categoryTitle)) {
                const auto node = value.toObject();
                if (node["kind"] == "group" && node["id"] == local.id) { present = true; break; }
            }
            if(!present){
                auto localNode=GroupNode(local.name,QJsonArray{});
                localNode["id"]=local.id;
                localNode["isLocal"]=true;
                localNode["parentKey"]=local.parentKey;
                localNode["sourceDatasetId"]=local.sourceDatasetId;
                categoryChildren[categoryTitle].append(localNode);
            }
        }
        QSet<QString> nested;
        for(const auto value:moduleNodes) {
            const auto node=value.toObject(); const auto id=node["id"].toString();
            if(!id.startsWith("part-batch:") && id!="parts-unbatched") continue;
            const auto source=node["sourceDatasetId"].toString();
            for(const auto child:node["children"].toArray()) {
                auto nestedNode=child.toObject();
                if(nestedNode["sourceDatasetId"].toString().isEmpty())
                    nestedNode["sourceDatasetId"]=source;
                nested.insert(NodeTreeKey(nestedNode));
            }
        }
        // 正式表面结果统一收进“表面测定”父节点，按发布顺序编号；
        // 预览是模式内瞬态显示，不进入对象树。
        QHash<QString,qulonglong> surfaceOrder;
        for(const auto value:graph["nodes"].toArray()) {
            const auto data=value.toObject();
            if(data["type"].toString()!=QStringLiteral("org.mvvcvtk.surface-mesh")
                || data["isSurfaceSelectionMesh"].toBool()
                || data["isInternalAuxiliary"].toBool()) continue;
            surfaceOrder.insert(data["ref"].toString(),data["order"].toString().toULongLong());
        }
        std::vector<std::pair<qulonglong,QJsonObject>> surfaceResults;
        QJsonArray cropResults;
        QSet<QString> cropResultKeys;
        QJsonArray cropHistoryNodes;
        for(const auto value:moduleNodes) {
            auto node=value.toObject(); const auto id=node["id"].toString(); const auto module=node["module"].toString();
            if(nested.contains(NodeTreeKey(node))) continue;
            const bool reference=id.startsWith("alignment-reference:") || id.startsWith("alignment-recipe:");
            const bool surface=id.startsWith("surface:");
            const bool result=id.startsWith("wall-result:") || id.startsWith("gap-result:") || id.startsWith("alignment-result:");
            const bool part=id.startsWith("part:");
            const bool partGroup=id.startsWith("part-batch:") || id=="parts-unbatched";
            if (id == "parts-show-more" && module == "Part") {
                // 分页动作行直接挂在零件目录下，不再随“全部零件”中间层投影。
                categoryChildren["零件目录"].append(node);
                continue;
            }
            // 真实裁切结果节点只在 catalog 有已发布结果时出现；裁切历史节点
            // （原始状态/预览/分支）独立收集，由下方统一组成“裁切”预览树。
            const bool cropOutput=id.startsWith("crop-output:");
            const bool cropHistory=id.startsWith("crop-history:");
            if(!reference && !surface && !result && !part && !partGroup && !cropOutput && !cropHistory) continue;
            if (cropHistory) {
                node["kind"] = QStringLiteral("crop-history-node");
                node["parentKey"] = QStringLiteral("crop");
                // 非根预览节点补齐“生成新体数据对象/保存为 ROI”；根节点只保留
                // “从此节点继续裁切”和显隐勾选，原始状态不做无意义物化。
                auto patches = node["patches"].toObject();
                const auto nodeId = node["nodeId"].toString();
                const auto parent = node["parentNodeId"].toString();
                const auto visibilityPatch = patches.value(QStringLiteral("Visibility")).toObject();
                QStringList actions{QStringLiteral("Node")};
                QJsonObject keptPatches{{QStringLiteral("Node"),
                    patches.value(QStringLiteral("Node"))}};
                if (!parent.isEmpty() && parent != QStringLiteral("0")) {
                    actions.append(QStringLiteral("BuildResult"));
                    actions.append(QStringLiteral("SaveRoi"));
                    auto buildPatch =
                        patches.value(QStringLiteral("BuildResult")).toObject();
                    buildPatch.insert(QStringLiteral("documentId"),
                        visibilityPatch.value(QStringLiteral("documentId")));
                    keptPatches[QStringLiteral("BuildResult")] = buildPatch;
                    keptPatches[QStringLiteral("SaveRoi")] = QJsonObject{
                        {QStringLiteral("nodeId"), nodeId},
                        {QStringLiteral("parentNodeId"), parent},
                        {QStringLiteral("documentId"),
                            visibilityPatch.value(QStringLiteral("documentId"))}};
                }
                actions.append(QStringLiteral("Visibility"));
                keptPatches[QStringLiteral("Visibility")] = visibilityPatch;
                node["actions"] = QJsonArray::fromStringList(actions);
                node["patches"] = keptPatches;
                cropHistoryNodes.append(node);
                continue;
            }
            if(cropOutput){
                const auto ref=id.mid(QStringLiteral("crop-output:").size());
                if(ref.isEmpty()) continue;
                node["ref"]=ref;node["id"]="crop:"+ref;
                node["kind"]="crop-result";node["parentKey"]="crop";
                const auto key = NodeTreeKey(node);
                if (cropResultKeys.contains(key)) continue;
                cropResultKeys.insert(key);
                if (const auto data = graphByCropKey.value(key); !data.isEmpty()) {
                    node["isVolume"] = data["isVolume"];
                    // 目录已按结果账本给出父输出；图里缺该字段时不得抹掉。
                    if (data.contains("parentOutput")) node["parentOutput"] = data["parentOutput"];
                    auto actions = node["actions"].toArray();
                    auto patches = node["patches"].toObject();
                    // 裁切输出是显式结果：删除走“删除结果”确认；结果由裁切文档的
                    // 作用域持有，退役由裁切特性在同一事务释放输出与保留绑定，不再
                    // 交给 Data 的通用保留入口。UseData 仍由 Data 模块切换工作台输入。
                    QJsonArray dataActions;
                    if (data["isVolume"].toBool()) dataActions.append(QStringLiteral("UseData"));
                    QStringList cropActions{QStringLiteral("UnloadResult")};
                    if (data["isVolume"].toBool()) cropActions.append(QStringLiteral("UseData"));
                    for (const auto& action : cropActions) {
                        actions.append(action);
                        patches[action] = action == QStringLiteral("UnloadResult")
                            ? QJsonObject{{"graphRevision", ref}, {"isResult", true},
                                {"isRetained", data["isRetained"].toBool()}, {"releaseRetained", true}}
                            : QJsonObject{{"graphRevision", ref}};
                    }
                    node["actions"] = actions;
                    node["patches"] = patches;
                    node["dataActions"] = dataActions;
                }
                // 裁切输出节点补齐“保存为 ROI”；名称由模块按当前预览头自动生成。
                {
                    auto actions = node["actions"].toArray();
                    auto patches = node["patches"].toObject();
                    if (!actions.contains(QJsonValue(QStringLiteral("SaveRoi")))) {
                        actions.append(QStringLiteral("SaveRoi"));
                        patches[QStringLiteral("SaveRoi")] = QJsonObject{};
                        node["actions"] = actions;
                        node["patches"] = patches;
                    }
                }
                cropResults.append(node);
                continue;
            }
            if(partGroup){
                // 批次保持自身 id 与子项；成员已收在批次下，不再平铺重复。
                node["kind"]="part-batch";
                // 摊平列表只给顶层节点补了模块名；嵌套成员必须带上同一模块名，
                // 否则批次眼提交会因模块为空被工作台丢弃。
                QJsonArray children;
                for (const auto value : node["children"].toArray()) {
                    auto child = value.toObject();
                    if (child["module"].toString().isEmpty()) child["module"] = module;
                    children.append(child);
                }
                node["children"] = children;
                categoryChildren["零件目录"].append(node);
                continue;
            }
            const auto ref=id.section(':',1);
            represented.insert(TreeRefKey(node["sourceDatasetId"].toString(), ref));
            node["ref"]=ref;
            node["id"]="published:"+ref;
            if(node["actions"].toArray().contains("Visibility") && !node["isVisible"].isBool())
                node["isVisible"] = node["status"] != "隐藏";
            if(surface){
                const auto mesh = node["mesh"].toString();
                represented.insert(TreeRefKey(node["sourceDatasetId"].toString(), mesh));
                node["kind"] = "surface";
                const auto order = surfaceOrder.value(mesh, std::numeric_limits<qulonglong>::max());
                surfaceResults.emplace_back(order,node);
            }else if(reference)categoryChildren["表面与参考"].append(node);
            else if(part)categoryChildren["零件目录"].append(node);
            else {
                // 孔隙结果的整组删除（含保留绑定）挂到结果集节点；
                // 内部辅助标签/孔洞表面已由 isInternalAuxiliary 过滤，不再平铺。
                // 历史零件结果集已不再投影；孔隙节点也不得挂 Part 专属动作。
                if (id.startsWith(QStringLiteral("gap-result:"))) {
                    const auto data = graphByRef.value(ref);
                    if (!data.isEmpty()) {
                        auto actions = node["actions"].toArray();
                        auto patches = node["patches"].toObject();
                        const QJsonObject target{{"graphRevision", ref}};
                        // 卸载补丁与标签/零件结果集同构：宿主据 isResult 进入“删除结果”
                        // 确认并原子释放保留绑定；缺字段会被当成普通卸载跳过该路径。
                        const QJsonObject unloadPatch{{"graphRevision", ref},
                            {"isRetained", data["isRetained"].toBool()}, {"isResult", true},
                            {"releaseRetained", true}};
                        const QJsonArray dataActions{"UnloadResult"};
                        for (const auto& value : dataActions) {
                            const auto action = value.toString();
                            actions.append(action);
                            patches[action] = action == QStringLiteral("UnloadResult") ? unloadPatch : target;
                        }
                        node["actions"] = actions;
                        node["patches"] = patches;
                        node["dataActions"] = dataActions;
                        node["isRetained"] = data["isRetained"];
                        // 树端文案按 kind 分流；为空时补 result，使右键显示“删除结果”
                        // 而不是通用“删除”。其它分支不依赖空 kind。
                        if (node["kind"].toString().isEmpty()) node["kind"] = QStringLiteral("result");
                    }
                }
                categoryChildren["分析结果"].append(node);
            }
        }
        // 树节点显示“类型 + 组内业务序号”：按发布顺序在各分类内从 1 连续编号。
        // 序号只进显示名，节点身份、选中与操作仍用原 ref。
        QHash<QString,int> groupOrdinals;
        for(const auto value:graph["nodes"].toArray()) {
            const auto data=value.toObject();const auto ref=data["ref"].toString(),type=data["type"].toString();
            const bool volume=data["isVolume"].toBool();
            const bool labelResult=type.contains("label",Qt::CaseInsensitive);
            const bool partResult=type==QStringLiteral("org.mvvcvtk.part-segmentation.result-set");
            // 用户裁决（2026-11-29）：对象树只保留当前零件目录，历史零件分割结果集
            // （含显隐/选择等目录修订快照）一律不投影；当前结果由
            // “零件分割 → 零件分割结果N → 零件”承载，避免出现“历史分割结果”。
            if (partResult) continue;
            if (data["isSurfaceSelectionMesh"].toBool()
                || data["isInternalAuxiliary"].toBool()) continue;
            const bool surfaceMesh=type==QStringLiteral("org.mvvcvtk.surface-mesh");
            auto cropKey = data;
            cropKey["id"] = "crop:" + ref;
            if (cropResultKeys.contains(NodeTreeKey(cropKey))) continue;
            if(!volume && (represented.contains(TreeRefKey(data["sourceDatasetId"].toString(), ref))
                || (!surfaceMesh && !labelResult))) continue;
            if(volume && ref==current) continue;
            const auto producer=data["producer"].toString();
            QString title=volume?(producer.contains("crop",Qt::CaseInsensitive)?"裁切体":producer.contains("artifact",Qt::CaseInsensitive)?"校正体":"原始体"):
                surfaceMesh?"测量表面":"标签";
            const QString category=volume?"数据":surfaceMesh?"表面测定":"标签结果";
            const QJsonObject target{{"graphRevision",ref}}; QJsonArray actions;
            if(volume)actions.prepend("UseData");
            if(volume || labelResult) actions.append("UnloadResult");
            QJsonObject unloadPatch{{"graphRevision",ref}};
            // 标签结果、功能生成的体数据（裁切体/校正体等）都是显式结果：
            // 删除时同一事务释放保留绑定；数据集原始体数据仍按“删除”处理。
            const bool resultVolume = volume && !producer.isEmpty()
                && producer != QStringLiteral("org.mvvcvtk.host");
            if(labelResult || resultVolume){
                unloadPatch["isRetained"]=data["isRetained"].toBool();
                unloadPatch["isResult"]=true;
                unloadPatch["releaseRetained"]=true;
            }
            QJsonObject patches{{"UseData",target},{"UnloadResult",unloadPatch}};
            if(surfaceMesh){
                // 真实图边是 generation -> mesh（generation.inputs 含 mesh）；不能从 mesh.parents 找 generation。
                // 只有唯一 generation 才能把 mesh 与 generation 成对交给“生成 ROI”；多代/无代不加入口。
                QString generation;
                QStringList generations;
                for(const auto& candidate:graph["nodes"].toArray()){
                    const auto generationNode=candidate.toObject();
                    if(generationNode["type"].toString()!=QStringLiteral("org.mvvcvtk.surface-determination.generation"))
                        continue;
                    if (generationNode["surfaceMesh"].toString() == ref) {
                        const auto generationRef = generationNode["ref"].toString();
                        if (!generations.contains(generationRef)) generations.append(generationRef);
                    }
                }
                // SEC-214：历史表面整删入口只在 generation 唯一时提供；patch 必须在
                // 节点序列化前写入，surface 分支局部字段不会自动回写。
                // B：同一唯一 generation 才能与 mesh 成对提供树端“生成 ROI”入口，多代/无代不加入口。
                if(generations.size()==1){
                    generation=generations.first();
                    actions.append("CreateRoiFromSurface");
                    patches["CreateRoiFromSurface"]=QJsonObject{{"mesh",ref},{"generation",generation}};
                    actions.append("UnloadResult");
                    patches["UnloadResult"]=QJsonObject{{"graphRevision",ref},{"isResult",true},
                        {"resultKind","surface"},{"generation",generation}};
                }else{
                    patches.remove("UnloadResult");
                }
            }
            QJsonObject node{{"id","published:"+ref},{"title",title+" "+QString::number(++groupOrdinals[category])},
                {"baseTitle",title},{"order",data["order"].toString()},
                {"kind",volume?"volume":type=="org.mvvcvtk.surface-mesh"?"surface":"labels"},
                {"status",volume?"已生成":type=="org.mvvcvtk.surface-mesh"?"测量表面":"零件标签"},{"ref",ref},{"module","Data"},
                {"isVolume",volume},{"isRetained",data["isRetained"].toBool()},{"source",data["parents"]},
                {"sourceDatasetId",data["sourceDatasetId"]},{"producer",data["producer"].toString()},
                {"surfaceOrdinal",data["surfaceOrdinal"]},
                {"actions",actions},
                {"patches",patches}};
            if(surfaceMesh) surfaceResults.emplace_back(data["order"].toString().toULongLong(),node);
            else categoryChildren[category].append(node);
        }
        // “表面测定 → 表面N”：正式结果按发布顺序并列，旧结果仍保留在树中。
        std::stable_sort(surfaceResults.begin(),surfaceResults.end(),
            [](const auto& left,const auto& right){
                if(left.first!=right.first)return left.first<right.first;
                return left.second.value("ref").toString()<right.second.value("ref").toString();
            });
        for(const auto& result:surfaceResults){
            auto node=result.second;
            // I-04：只使用产品序号“表面N”；缺序号时只显示类型名，不用组内
            // 序号伪造编号（删除不重排/空号不复用）。
            const auto ordinal=node["surfaceOrdinal"].toInt();
            node["title"]=ordinal>0?QStringLiteral("表面%1").arg(ordinal)
                :QStringLiteral("表面网格");
            categoryChildren["表面测定"].append(node);
        }
        // 裁切树：以裁切历史（原始状态/预览/分支）为骨架，已发布结果挂在产生它的
        // 节点上；结果之间的父子仍由 parentOutput 决定。目录页未覆盖的历史/其它文档
        // 结果按 parentOutput 成链后并列在“裁切”分类下。结果身份按来源+修订限定：
        // 两个运行时可能恰好发布相同修订号，裸 ref 串链会把不同源结果接到一起。
        const auto resultKeyOf = [](const QJsonObject& node) {
            return TreeRefKey(node["sourceDatasetId"].toString(), node["ref"].toString());
        };
        QHash<QString,QJsonObject> resultByKey;
        QHash<QString,QStringList> resultKeysByNode;
        for (const auto& value : cropResults) {
            const auto node = value.toObject();
            const auto ref = node["ref"].toString();
            if (ref.isEmpty()) continue;
            const auto key = resultKeyOf(node);
            resultByKey.insert(key, node);
            const auto producerNode = node["node"].toString();
            if (!producerNode.isEmpty()) {
                auto keys = resultKeysByNode.take(producerNode);
                keys.append(key);
                resultKeysByNode.insert(producerNode, keys);
            }
        }
        QHash<QString,QJsonObject> historyById;
        QHash<QString,QStringList> historyChildrenByParent;
        QHash<QString,QString> historyParentById;
        QString historyRootId;
        for (const auto& value : cropHistoryNodes) {
            const auto node = value.toObject();
            const auto nodeId = node["nodeId"].toString();
            const auto parentId = node["parentNodeId"].toString();
            if (nodeId.isEmpty()) continue;
            historyById.insert(nodeId, node);
            historyParentById.insert(nodeId, parentId);
            if (parentId.isEmpty() || parentId == QLatin1String("0")) historyRootId = nodeId;
            else historyChildrenByParent[parentId].append(nodeId);
        }
        // 结果行勾选=该结果修订就是当前工作输入；后代在显示时父结果半选。
        // 显示身份同时按来源限定，别源恰好同号修订不能显示成“正在显示”。
        const std::function<bool(QJsonObject&)> markResultDisplay = [&](QJsonObject& node) {
            const auto nodeSource = node["sourceDatasetId"].toString();
            bool displayed = !current.isEmpty() && node["ref"].toString() == current
                && node["kind"].toString() == QStringLiteral("crop-result")
                && (activeSourceId.isEmpty() || nodeSource.isEmpty() || nodeSource == activeSourceId);
            bool descendantShown = false;
            auto children = node["children"].toArray();
            for (int index = 0; index < children.size(); ++index) {
                auto child = children[index].toObject();
                if (markResultDisplay(child)) descendantShown = true;
                children[index] = child;
            }
            node["children"] = children;
            if (node["kind"].toString() == QStringLiteral("crop-result")) {
                node["isVisible"] = displayed;
                node["checkState"] = displayed ? 2 : descendantShown ? 1 : 0;
            }
            return displayed || descendantShown;
        };
        // 行对象：历史原始/预览行按节点身份，结果行按来源+修订身份。结果的父子边
        // 优先按 parentOutput 成链（跨文档采纳的同一结果链），预览行按历史父子挂接；
        // 结果找不到父结果时回退到历史父节点。这样既保留既有结果分支层级，又补全
        // 原始状态与预览节点的完整树。
        QHash<QString,QJsonObject> rowByKey;
        QHash<QString,QString> resultRowKeyByResult;
        QHash<QString,QString> rowKeyByNode;
        const std::function<QString(const QString&)> makeResultRow = [&](const QString& resultKey) -> QString {
            if (resultKey.isEmpty()) return {};
            if (resultRowKeyByResult.contains(resultKey)) return resultRowKeyByResult.value(resultKey);
            const auto result = resultByKey.value(resultKey);
            if (result.isEmpty()) return {};
            auto row = result;
            row["kind"] = QStringLiteral("crop-result");
            const auto rowKey = QStringLiteral("result:") + resultKey;
            rowByKey.insert(rowKey, row);
            resultRowKeyByResult.insert(resultKey, rowKey);
            return rowKey;
        };
        const std::function<QString(const QString&)> makeHistoryRow = [&](const QString& nodeId) -> QString {
            if (nodeId.isEmpty() || !historyById.contains(nodeId)) return {};
            if (rowKeyByNode.contains(nodeId)) return rowKeyByNode.value(nodeId);
            const auto producerKeys = resultKeysByNode.value(nodeId);
            QString rowKey;
            if (!producerKeys.isEmpty()) {
                // 产生结果的节点直接用结果行呈现，避免结果与预览重复两行。
                rowKey = makeResultRow(producerKeys.first());
            } else {
                auto row = historyById.value(nodeId);
                row["kind"] = QStringLiteral("crop-preview");
                rowKey = QStringLiteral("node:") + nodeId;
                rowByKey.insert(rowKey, row);
            }
            rowKeyByNode.insert(nodeId, rowKey);
            for (const auto& childId : historyChildrenByParent.value(nodeId)) makeHistoryRow(childId);
            // 同一节点多次发布：其余结果作为独立行，稍后按同一父规则挂接。
            for (int index = 1; index < producerKeys.size(); ++index) makeResultRow(producerKeys.at(index));
            return rowKey;
        };
        QString rootRowKey;
        if (!historyRootId.isEmpty()) {
            auto rootRow = historyById.value(historyRootId);
            rootRow["kind"] = QStringLiteral("crop-original");
            rootRowKey = QStringLiteral("node:") + historyRootId;
            rowByKey.insert(rootRowKey, rootRow);
            rowKeyByNode.insert(historyRootId, rootRowKey);
            for (const auto& childId : historyChildrenByParent.value(historyRootId)) makeHistoryRow(childId);
            for (const auto& key : resultKeysByNode.value(historyRootId)) makeResultRow(key);
        }
        // 历史页未覆盖/其它文档的结果：同样建立行，父子仍按 parentOutput 链。
        for (const auto& value : cropResults) {
            const auto node = value.toObject();
            if (node["ref"].toString().isEmpty()) continue;
            makeResultRow(resultKeyOf(node));
        }
        QHash<QString,QStringList> childRows;
        QStringList topRows;
        const auto attachRow = [&](const QString& parentRow, const QString& childRow) {
            if (childRow.isEmpty() || childRow == parentRow) return;
            if (parentRow.isEmpty()) {
                if (!topRows.contains(childRow)) topRows.append(childRow);
                return;
            }
            auto list = childRows.take(parentRow);
            if (!list.contains(childRow)) list.append(childRow);
            childRows.insert(parentRow, list);
        };
        // 预览/原始行：按历史父子关系挂接；父节点不在目录页时挂到原始状态。
        for (auto it = rowKeyByNode.cbegin(); it != rowKeyByNode.cend(); ++it) {
            const auto nodeId = it.key();
            if (nodeId == historyRootId) continue;
            const auto row = rowByKey.value(it.value());
            if (row["kind"].toString() != QStringLiteral("crop-preview")) continue;
            auto parentRow = rowKeyByNode.value(historyParentById.value(nodeId));
            if (parentRow.isEmpty()) parentRow = rootRowKey;
            attachRow(parentRow, it.value());
        }
        // 结果行：优先挂到 parentOutput 指向的结果行，否则回退到历史父节点。
        for (auto it = resultRowKeyByResult.cbegin(); it != resultRowKeyByResult.cend(); ++it) {
            const auto rowKey = it.value();
            const auto row = rowByKey.value(rowKey);
            auto parentRow = resultRowKeyByResult.value(TreeRefKey(
                row["sourceDatasetId"].toString(), row["parentOutput"].toString()));
            if (parentRow == rowKey) parentRow.clear();
            if (parentRow.isEmpty()) {
                const auto producerNode = row["node"].toString();
                if (!producerNode.isEmpty() && historyById.contains(producerNode)) {
                    parentRow = rowKeyByNode.value(historyParentById.value(producerNode));
                    if (parentRow.isEmpty()) parentRow = rootRowKey;
                }
            }
            attachRow(parentRow, rowKey);
        }
        // 原始状态行只在有子项时保留，不伪造空“原始状态”。
        if (!rootRowKey.isEmpty() && childRows.value(rootRowKey).isEmpty()) rootRowKey.clear();
        QSet<QString> visitingRows;
        const std::function<QJsonObject(const QString&)> materializeRow = [&](const QString& rowKey) -> QJsonObject {
            if (rowKey.isEmpty() || visitingRows.contains(rowKey)) return {};
            visitingRows.insert(rowKey);
            auto row = rowByKey.value(rowKey);
            QJsonArray children;
            for (const auto& childRow : childRows.value(rowKey)) {
                auto child = materializeRow(childRow);
                if (!child.isEmpty()) children.append(child);
            }
            row["children"] = children;
            visitingRows.remove(rowKey);
            return row;
        };
        QStringList topOrder;
        if (!rootRowKey.isEmpty()) topOrder.append(rootRowKey);
        for (const auto& rowKey : topRows)
            if (!topOrder.contains(rowKey)) topOrder.append(rowKey);
        for (const auto& rowKey : topOrder) {
            auto item = materializeRow(rowKey);
            if (item.isEmpty()) continue;
            markResultDisplay(item);
            categoryChildren["裁切"].append(item);
        }
        // 分类顺序按原型固定，空分类不显示；数据分类只在存在其他体数据时出现。
        QJsonArray ordered;
        const QStringList order{"数据","ROI","裁切","表面测定","表面与参考","标签结果","零件目录","分析结果"};
        for (const auto& title : order) {
            auto children = categoryChildren.take(title);
            if (children.isEmpty()) continue;
            auto category = Category(title);
            category["children"] = children;
            ordered.append(category);
        }
        root["children"]=ordered;
    }
    QJsonArray groups;
    const int previousUnattributed = m_unattributedCount;
    if (!sources.isEmpty()) groups = BuildSourceRoots(root, sources, graph, current);
    else { m_unattributedCount = 0; groups.append(root); }
    // Stage-15.3：场景设备叶只挂到活动数据集根下，不改根标题、不新增顶层根。
    if (onAppendSceneDeviceNodes && !groups.isEmpty())
        onAppendSceneDeviceNodes(groups, activeSourceId);
    const auto projectionStatus = [](int count) {
        return QStringLiteral("%1 个节点缺少数据源/分类归属，未投影。").arg(count);
    };
    if (m_unattributedCount > 0) ShowTreeStatus(projectionStatus(m_unattributedCount));
    else if (previousUnattributed > 0 && m_treeStatus && m_treeStatus->text() == projectionStatus(previousUnattributed))
        m_treeStatus->hide();
    // 目录未变化但刚有显隐动作在途/失败时仍重走一次协调：动作失败的 ROI 不能
    // 因为“投影相同”而保留用户点击造成的虚假勾选。
    if(groups==m_objects && m_pendingVisibility.isEmpty()) return;
    // 保留本轮待回读行：动作失败时目录完全不变，差量块不会执行，仍需同步复选框。
    const auto pendingVisibility=m_pendingVisibility;
    m_pendingVisibility.clear();
    m_objects=groups;
    const auto rowKey=[](const QJsonObject& node) {
        if (node["kind"]!="roi") return NodeTreeKey(node);
        auto entity=node;
        const auto ref=node["ref"].toString();
        entity["id"]="roi:"+ref.left(ref.lastIndexOf(':'));
        return NodeTreeKey(entity);
    };
    const auto selectedKey=m_tree->currentItem()
        ? rowKey(m_tree->currentItem()->data(0,Qt::UserRole).toJsonObject()) : QString();
    bool hasSelectedRow=false;
    const auto scroll=m_tree->verticalScrollBar()->value(); const QSignalBlocker blocker(m_tree);
    // 差量协调保留原有行、选择和折叠；目录刷新不执行任何业务。
    const std::function<void(QTreeWidgetItem*,const QJsonArray&)> reconcile=[&](QTreeWidgetItem* parent,const QJsonArray& nodes) {
        QMap<QString,QTreeWidgetItem*> old;
        for(int i=0;i<parent->childCount();++i) old[rowKey(parent->child(i)->data(0,Qt::UserRole).toJsonObject())]=parent->child(i);
        for(int i=0;i<nodes.size();++i) {
            const auto node=nodes[i].toObject(); auto* item=old.take(rowKey(node)); const bool created=!item;
            if(created){item=new QTreeWidgetItem;parent->insertChild(i,item);
                // 批次默认收起：成员多时仍能一眼看到各批次节点与件数。
                // 每源分类按原型：ROI 展开，其余算法父节点收起；根与组展开。
                const bool defaultExpanded=!node["defaultCollapsed"].toBool();
                if(node.contains("parentKey"))
                    item->setExpanded(defaultExpanded && (node["kind"]=="root" || node["kind"]=="group"
                        || node["kind"]=="crop-original"
                        || node["parentKey"].toString()==QStringLiteral("roi")));
                else item->setExpanded(defaultExpanded && node["kind"]!="part-batch");}
            else if(parent->indexOfChild(item)!=i){parent->takeChild(parent->indexOfChild(item));parent->insertChild(i,item);}
            const auto previousNode=item->data(0,Qt::UserRole).toJsonObject();
            const int previousChildren=previousNode["children"].toArray().size();
            if(item->data(0,Qt::UserRole).toJsonObject()!=node) {
                item->setData(0,Qt::UserRole,node);item->setText(0,node["title"].toString());
                item->setText(1,node["kind"]=="group"?(node.contains("sourceDatasetId")
                        ?QString("%1 项").arg(node["count"].toInt())
                        :QString("%1 个 ROI").arg(node["count"].toInt()))
                    :node["kind"]=="part-batch"?QString("%1 件").arg(node["childCount"].toInt())
                    :node["kind"]=="category" && node.contains("count")?QString::number(node["count"].toInt())
                    :QString());
                item->setTextAlignment(1,Qt::AlignRight|Qt::AlignVCenter);
                // 用户口径：检测区域只是 folder/group 视觉，不是真实对象。
                if(node["kind"].toString()=="group")
                    item->setIcon(0,style()->standardIcon(QStyle::SP_DirIcon));
                else
                    item->setIcon(0,QIcon());
                auto flags=item->flags();
                const bool selectable = node.contains("selectable")
                    ? node["selectable"].toBool() : node["kind"]!="empty";
                if(!selectable)flags&=~Qt::ItemIsSelectable;else flags|=Qt::ItemIsSelectable;
                if(node["kind"]=="part-batch" && node["actions"].toArray().contains("RenameBatch"))flags|=Qt::ItemIsEditable;
                else flags&=~Qt::ItemIsEditable;
                item->setFlags(flags);
                if(node["isVisible"].isBool()){
                    item->setFlags(item->flags()|Qt::ItemIsUserCheckable);
                    const int state=node.contains("checkState")?node["checkState"].toInt():(node["isVisible"].toBool()?2:0);
                    item->setCheckState(0,static_cast<Qt::CheckState>(state));
                }
                else {item->setFlags(item->flags()&~Qt::ItemIsUserCheckable);item->setData(0,Qt::CheckStateRole,QVariant());}
                item->setToolTip(0,node["tooltip"].toString().isEmpty()
                    ? node["title"].toString()+
                        (node["status"].toString().isEmpty()?QString():"\n"+node["status"].toString())
                    : node["tooltip"].toString());
                item->setData(0,Qt::AccessibleTextRole,node["title"].toString());
            }
            // 目录未变（动作失败）时上面的差量块不会执行；本次勾选登记的行即使在
            // previousNode == node 时也按后端真实显隐回读复选框。
            const auto pendingKind=node["kind"].toString();
            if((pendingKind=="roi"||pendingKind.startsWith(QStringLiteral("crop-")))
                && pendingVisibility.contains(node["sourceDatasetId"].toString()+"\n"+node["id"].toString())
                && node["isVisible"].isBool()){
                const int state=node.contains("checkState")?node["checkState"].toInt():(node["isVisible"].toBool()?2:0);
                item->setCheckState(0,static_cast<Qt::CheckState>(state));
            }
            reconcile(item,node["children"].toArray());
            // 组默认展开到真实成员；用户收起后，成员数不变时保持收起。
            const int childCount=node["children"].toArray().size();
            const auto kind = node["kind"].toString();
            QSet<QString> oldCropChildren;
            if (kind == "crop-result")
                for (const auto& child : previousNode["children"].toArray()) oldCropChildren.insert(NodeTreeKey(child.toObject()));
            const auto children = node["children"].toArray();
            const bool hasNewCropChild = kind == "crop-result" && std::any_of(children.cbegin(), children.cend(),
                [&](const auto& child) { return !oldCropChildren.contains(NodeTreeKey(child.toObject())); });
            if (hasNewCropChild || (kind == "group" && childCount > 0 && (created || previousChildren != childCount))) {
                item->setExpanded(true);
                for(auto* ancestor=item->parent();ancestor;ancestor=ancestor->parent())
                    ancestor->setExpanded(true);
            }
            if(rowKey(node)==selectedKey){
                m_tree->setCurrentItem(item);
                hasSelectedRow=true;
            }
        }
        for(auto* item:old) delete item;
    };
    reconcile(m_tree->invisibleRootItem(),groups);m_tree->verticalScrollBar()->setValue(scroll);FilterObjects();
    // 结果被删除后不保留悬空选择；节点仍在时由 reconcile 原位恢复。
    if(!selectedKey.isEmpty() && !hasSelectedRow){
        m_tree->clearSelection();
        m_tree->setCurrentItem(nullptr);
    }
    // 刷新后同步通用选择上下文/页脚；冻结的 onSelection 仍只发 ROI 叶。
    UpdateSelectionSummary();
}
QJsonArray ObjectBrowser::BuildSourceRoots(const QJsonObject& legacyRoot, const QJsonArray& sources,
    const QJsonObject& graph, const QString& current)
{
    Q_UNUSED(graph);
    m_unattributedCount = 0;
    QHash<QString,QString> volumeToSource;
    QHash<QString,QString> displayNames;
    QStringList sourceOrder;
    QString currentSource;
    for (const auto value : sources) {
        const auto source = value.toObject();
        const auto id = source["datasetId"].toString();
        if (id.isEmpty()) continue;
        sourceOrder.append(id);
        auto displayName = source["displayName"].toString();
        if (displayName.isEmpty()) displayName = id;
        displayNames.insert(id, displayName);
        const auto payloadVolume = source["volume"].toObject();
        const auto volumeRef = payloadVolume["ref"].toString(source["volumeRef"].toString());
        if (!volumeRef.isEmpty()) volumeToSource.insert(volumeRef, id);
        if (source["isCurrent"].toBool()) currentSource = id;
    }
    // 同名数据集（例如同时打开两份 array-a.raw）在源根标题追加实例序号，
    // 让多源树可区分；只有一份时保持原名。
    QHash<QString,int> displayNameTotals;
    for (auto it = displayNames.cbegin(); it != displayNames.cend(); ++it)
        ++displayNameTotals[it.value()];
    QHash<QString,int> displayNameOrdinals;
    for (const auto& id : sourceOrder) {
        const auto base = displayNames.value(id);
        if (displayNameTotals.value(base) <= 1) continue;
        displayNames[id] = QStringLiteral("%1 (%2)").arg(base).arg(++displayNameOrdinals[base]);
    }
    if (currentSource.isEmpty() && !current.isEmpty())
        currentSource = volumeToSource.value(current);
    if (currentSource.isEmpty() && sourceOrder.size() == 1)
        currentSource = sourceOrder.first();
    if (currentSource.isEmpty() && !legacyRoot["title"].toString().isEmpty()) {
        // 兼容尚未提供 isCurrent/volumeRef 的聚合：用 legacy 根标题匹配数据源名。
        const auto legacyTitle = legacyRoot["title"].toString();
        for (const auto value : sources) {
            const auto source = value.toObject();
            const auto id = source["datasetId"].toString();
            if (id == legacyTitle || source["displayName"].toString() == legacyTitle) {
                currentSource = id;
                break;
            }
        }
    }
    if (!current.isEmpty() && !currentSource.isEmpty())
        volumeToSource.insert(current, currentSource);
    // 既有 legacy 数据分类里的其它体数据节点：按来源收集，供各源“体数据”行使用。
    QHash<QString,QJsonObject> volumeNodeBySource;
    for (const auto value : legacyRoot["children"].toArray()) {
        const auto category = value.toObject();
        if (category["title"].toString() != QStringLiteral("数据")) continue;
        for (const auto childValue : category["children"].toArray()) {
            const auto child = childValue.toObject();
            if (!child["isVolume"].toBool()) continue;
            const auto sourceId = NodeSourceId(child, volumeToSource, sources);
            if (!sourceId.isEmpty()) {
                volumeNodeBySource.insert(sourceId, child);
                // ROI 的 source 是体数据修订；把该源的体数据 ref 补进映射，供无 sourceDatasetId 的叶归源。
                if (!child["ref"].toString().isEmpty())
                    volumeToSource.insert(child["ref"].toString(), sourceId);
            }
        }
    }
    const auto mapParent = [](const QJsonObject& node) -> QString {
        const auto explicitKey = node["parentKey"].toString();
        if (!explicitKey.isEmpty()) return explicitKey;
        const auto module = node["module"].toString();
        if (module == "Crop") return QStringLiteral("crop");
        if (module == "Roi") return QStringLiteral("roi");
        if (module == "Gap") return QStringLiteral("gap");
        if (module == "Wall") return QStringLiteral("wall");
        if (module == "Part") return QStringLiteral("part");
        if (module == "Artifact" || module == "Alignment") return QStringLiteral("calibration");
        if (module == "Surface") return QStringLiteral("surface");
        const auto producer = node["producer"].toString().toLower();
        if (producer.contains("crop")) return QStringLiteral("crop");
        if (producer.contains("wall")) return QStringLiteral("wall");
        if (producer.contains("gap")) return QStringLiteral("gap");
        if (producer.contains("part")) return QStringLiteral("part");
        if (producer.contains("artifact") || producer.contains("alignment")) return QStringLiteral("calibration");
        if (producer.contains("surface")) return QStringLiteral("surface");
        if (producer.contains("roi")) return QStringLiteral("roi");
        const auto id = node["id"].toString();
        if (id.startsWith("crop")) return QStringLiteral("crop");
        if (id.startsWith("wall")) return QStringLiteral("wall");
        if (id.startsWith("gap")) return QStringLiteral("gap");
        if (id.startsWith("part")) return QStringLiteral("part");
        if (id.startsWith("alignment") || id.startsWith("artifact")) return QStringLiteral("calibration");
        if (id.startsWith("surface")) return QStringLiteral("surface");
        if (id.startsWith("roi:")) return QStringLiteral("roi");
        return {};
    };
    // 多源时正式表面只有一个顶层“表面”父节点；单源保持数据集根 → 表面 → 表面N。
    const bool mergeSurfaceParents = sources.size() >= 2;
    // 每源根：体数据行 + 八类父节点（用户裁决顺序：ROI 在裁切前）。
    QJsonArray roots;
    QHash<QString, QString> displayedVolumeRefs;
    for (const auto& id : sourceOrder) {
        QJsonObject root{{"id","source:"+id},{"kind","root"},{"sourceDatasetId",id},
            {"title",displayNames.value(id)},{"selectable",false},{"children",QJsonArray{}}};
        root["status"] = id == currentSource ? QStringLiteral("当前输入") : QStringLiteral("其他体数据");
        QJsonObject volumeSource;
        if (id == currentSource && !legacyRoot["ref"].toString().isEmpty()) volumeSource = legacyRoot;
        else volumeSource = volumeNodeBySource.value(id);
        if (volumeSource.isEmpty()) {
            for (const auto value : sources) {
                const auto source = value.toObject();
                if (source["datasetId"].toString() != id) continue;
                volumeSource = source["volume"].toObject();
                break;
            }
        }
        QJsonObject volume{{"id","volume:"+id},{"kind","volume"},{"title",QStringLiteral("体数据")},
            {"sourceDatasetId",id},{"isVolume",true},{"module","Data"},{"selectable",true}};
        if (!volumeSource.isEmpty() && !volumeSource["ref"].toString().isEmpty()) {
            volume["ref"] = volumeSource["ref"].toString();
            displayedVolumeRefs.insert(id, volume["ref"].toString());
            for (const auto* key : {"actions","patches","isVisible","status"}) {
                const auto name = QString::fromLatin1(key);
                if (volumeSource.contains(name) && !volumeSource[name].isNull())
                    volume[name] = volumeSource[name];
            }
            // 体数据行是“关闭数据集/关闭当前数据”，不是删除结果：不得继承
            // 结果节点的 isResult/releaseRetained，避免关闭时静默解除保留绑定。
            auto volumePatches = volume["patches"].toObject();
            auto closePatch = volumePatches["UnloadResult"].toObject();
            for (const auto* key : {"isResult", "isRetained", "releaseRetained", "resultKind", "generation"})
                closePatch.remove(QString::fromLatin1(key));
            if (!closePatch.isEmpty()) volumePatches["UnloadResult"] = closePatch;
            volume["patches"] = volumePatches;
            volume["status"] = id == currentSource ? QStringLiteral("当前输入") : QStringLiteral("其他体数据");
        } else {
            volume["status"] = QStringLiteral("未提供体数据");
            volume["selectable"] = false;
        }
        QJsonArray datasetActions;
        QJsonObject datasetPatches;
        for (const QString& action : {QStringLiteral("UseData"), QStringLiteral("UnloadResult")}) {
            if (!volume["actions"].toArray().contains(action)) continue;
            if (action == "UseData" && id == currentSource) continue;
            datasetActions.append(action);
            auto patch = volume["patches"].toObject().value(action).toObject();
            if (action == QStringLiteral("UnloadResult")) {
                // 源根的“关闭数据集”是关闭而不是删除：不得继承结果节点的
                // isResult/releaseRetained，否则会静默解除保留绑定并绕过依赖保护。
                for (const auto* key : {"isResult", "isRetained", "releaseRetained", "resultKind", "generation"})
                    patch.remove(QString::fromLatin1(key));
            }
            datasetPatches[action] = patch;
        }
        if (!datasetActions.isEmpty()) {
            root["module"] = "Data";
            root["actions"] = datasetActions;
            root["patches"] = datasetPatches;
        }
        QJsonArray children; children.append(volume);
        for (const auto& key : AlgorithmParentOrder()) {
            // 多源表面统一收进顶层 category:surface，各源根不再各建一个“表面”。
            if (mergeSurfaceParents && key == QStringLiteral("surface")) continue;
            children.append(SourceCategoryNode(id, key));
        }
        root["children"] = children;
        roots.append(root);
    }
    QHash<QString, QHash<QString, QJsonArray>> sourceChildren;
    // 结果序号按 (来源数据集, 基础标题) 各自从 1 递增；全局目录 order 只表示
    // 发布先后，直接当可见序号会出现“零件分割结果 36”这类跨类别跳号。
    QHash<QString,int> resultTitleOrdinals;
    const auto nextResultTitle = [&resultTitleOrdinals](const QString& sourceId, const QString& base) {
        const QString key = sourceId + QStringLiteral("\x1F") + base;
        return base + " " + QString::number(++resultTitleOrdinals[key]);
    };
    // 把 legacy 分类里的叶/组/批次按来源与 parentKey 归位；不伪造未知来源。
    for (const auto value : legacyRoot["children"].toArray()) {
        const auto category = value.toObject();
        const auto title = category["title"].toString();
        for (const auto childValue : category["children"].toArray()) {
            auto child = childValue.toObject();
            if (child["kind"].toString() == "group") {
                QHash<QString,QJsonArray> membersBySource;
                QStringList groupSourceOrder;
                for (const auto memberValue : child["children"].toArray()) {
                    auto member = memberValue.toObject();
                    auto sourceId = NodeSourceId(member, volumeToSource, sources);
                    if (sourceId.isEmpty()) sourceId = NodeSourceId(child, volumeToSource, sources);
                    if (sourceId.isEmpty()) { ++m_unattributedCount; continue; }
                    member["sourceDatasetId"] = sourceId;
                    if (!membersBySource.contains(sourceId)) groupSourceOrder.append(sourceId);
                    membersBySource[sourceId].append(member);
                }
                for (const auto& sourceId : groupSourceOrder) {
                    const auto members = membersBySource.value(sourceId);
                    bool allArchived = true;
                    for (const auto memberValue : members)
                        if (!memberValue.toObject()["isArchived"].toBool()) { allArchived = false; break; }
                    QString key = mapParent(child);
                    if (key.isEmpty() && title == QStringLiteral("ROI"))
                        key = allArchived ? QStringLiteral("archive") : QStringLiteral("roi");
                    if (key.isEmpty()) { ++m_unattributedCount; continue; }
                    auto group = SourceGroupNode(sourceId, key, child["title"].toString(), members);
                    if (child["isLocal"].toBool()) group["isLocal"] = true;
                    sourceChildren[sourceId][key].append(group);
                }
                continue;
            }
            auto sourceId = NodeSourceId(child, volumeToSource, sources);
            // 多源模式缺少来源的节点不投影；单源仍由 NodeSourceId 唯一归属。
            if (sourceId.isEmpty()) { ++m_unattributedCount; continue; }
            QString key = mapParent(child);
            if (key.isEmpty() && title == QStringLiteral("ROI"))
                key = child["isArchived"].toBool() ? QStringLiteral("archive") : QStringLiteral("roi");
            if (key.isEmpty() && title == QStringLiteral("表面测定")) key = QStringLiteral("surface");
            if (key.isEmpty() && title == QStringLiteral("零件目录")) key = QStringLiteral("part");
            if (key.isEmpty() && child["isVolume"].toBool()) {
                const auto base = child["baseTitle"].toString(child["title"].toString());
                if (base.contains(QStringLiteral("裁切"))) key = QStringLiteral("crop");
                else if (base.contains(QStringLiteral("校正"))) key = QStringLiteral("calibration");
            }
            const auto ref = child["ref"].toString();
            if (child["kind"] != "crop-result" && child["isVolume"].toBool() && !ref.isEmpty()) {
                if (ref == displayedVolumeRefs.value(sourceId)) continue;
                // After adopting a derived volume, keep the original available
                // under its source even though it has no algorithm category.
                if (key.isEmpty() && title == QStringLiteral("数据")) {
                    const auto index = sourceOrder.indexOf(sourceId);
                    if (index >= 0) {
                        auto root = roots[index].toObject();
                        auto children = root["children"].toArray();
                        child["sourceDatasetId"] = sourceId;
                        children.insert(1, child);
                        root["children"] = children;
                        roots[index] = root;
                        continue;
                    }
                }
            }
            if (key.isEmpty()) { ++m_unattributedCount; continue; }
            child["sourceDatasetId"] = sourceId;
            child["parentKey"] = key;
            const bool cropResult = child["kind"].toString() == "crop-result";
            if (cropResult || child["kind"] == "part-batch") {
                // 子结果沿所属源/分类路由，同一修订文本可在多个运行时出现。
                const std::function<void(QJsonObject&)> inheritSource = [&](QJsonObject& node) {
                    QJsonArray children;
                    for (const auto& value : node["children"].toArray()) {
                        auto nested = value.toObject();
                        const auto source = nested["sourceDatasetId"].toString();
                        // 裁切子结果拒绝跨源串入；其标题按本源连续编号。
                        if (cropResult && !source.isEmpty() && source != sourceId) {
                            ++m_unattributedCount;
                            continue;
                        }
                        if (source.isEmpty()) nested["sourceDatasetId"] = sourceId;
                        if (cropResult) {
                            nested["parentKey"] = key;
                            if (!nested["baseTitle"].toString().isEmpty() && !nested["order"].toString().isEmpty())
                                nested["title"] = nextResultTitle(sourceId, nested["baseTitle"].toString());
                        }
                        inheritSource(nested);
                        children.append(nested);
                    }
                    node["children"] = children;
                };
                inheritSource(child);
            }
            if (title == QStringLiteral("表面测定") && !child["order"].toString().isEmpty()) {
                const auto ordinal=child["surfaceOrdinal"].toInt();
                child["title"] = ordinal>0?QStringLiteral("表面%1").arg(ordinal)
                    :QStringLiteral("表面网格");
            }
            else if (!child["baseTitle"].toString().isEmpty() && !child["order"].toString().isEmpty())
                child["title"] = nextResultTitle(sourceId, child["baseTitle"].toString());
            sourceChildren[sourceId][key].append(child);
        }
    }
    // 本地分组：空组保留、可嵌套；按记录 source+parentKey+parentId 递归展开。
    const std::function<QJsonArray(const QString&, const QString&, const QString&)> buildLocalGroups =
        [&](const QString& sourceId, const QString& parentKey, const QString& parentId) {
            QJsonArray result;
            for (const auto& record : m_localGroups) {
                if (record.sourceDatasetId != sourceId || record.parentKey != parentKey
                    || record.parentId != parentId) continue;
                auto group = SourceGroupNode(sourceId, parentKey, record.name, QJsonArray{});
                group["id"] = record.id;
                group["isLocal"] = true;
                auto nested = buildLocalGroups(sourceId, parentKey, record.id);
                group["children"] = nested;
                group["count"] = CountGroupLeaves(nested);
                result.append(group);
            }
            return result;
        };
    for (int rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        auto root = roots[rootIndex].toObject();
        const auto sourceId = root["sourceDatasetId"].toString();
        auto children = root["children"].toArray();
        for (int index = 0; index < children.size(); ++index) {
            auto category = children[index].toObject();
            if (category["kind"].toString() != "category") continue;
            const auto key = category["parentKey"].toString();
            if (key.isEmpty()) continue;
            auto localChildren = sourceChildren[sourceId].take(key);
            for (const auto value : buildLocalGroups(sourceId, key, QString()))
                localChildren.append(value);
            category["children"] = localChildren;
            children[index] = category;
        }
        root["children"] = children;
        roots[rootIndex] = root;
    }
    // 多源：全部源的正式表面与本地表面分组合并到唯一顶层“表面”，与数据集根同级；
    // 叶节点自身 sourceDatasetId/parentKey/NodeTreeKey 不变，跨源动作仍精确回各自运行时。
    if (mergeSurfaceParents) {
        QJsonArray surfaceChildren;
        for (const auto& sourceId : sourceOrder) {
            QJsonArray children = sourceChildren[sourceId].take(QStringLiteral("surface"));
            for (const auto value : buildLocalGroups(sourceId, QStringLiteral("surface"), QString()))
                children.append(value);
            for (const auto value : children) {
                auto child = value.toObject();
                if (child["kind"].toString() == QStringLiteral("surface")) {
                    // 不同源可能出现同名“表面N”：来源数据集显示名同时写进可见标题，
                    // 不能只放 status/tooltip（树列不显示状态，UIA 读标题会吞掉来源）。
                    const auto displayName = displayNames.value(sourceId, sourceId);
                    child["title"] = child["title"].toString() + QStringLiteral(" · ") + displayName;
                    const auto status = child["status"].toString();
                    child["status"] = status.isEmpty() ? displayName
                        : status + QStringLiteral(" · ") + displayName;
                    auto tooltip = child["tooltip"].toString();
                    if (tooltip.isEmpty()) {
                        tooltip = child["title"].toString();
                        if (!child["status"].toString().isEmpty())
                            tooltip += QStringLiteral("\n") + child["status"].toString();
                    } else {
                        tooltip += QStringLiteral("\n") + displayName;
                    }
                    child["tooltip"] = tooltip;
                }
                surfaceChildren.append(child);
            }
        }
        QJsonObject surfaceCategory{{"id", QStringLiteral("category:surface")},
            {"title", AlgorithmParentTitle(QStringLiteral("surface"))},
            {"kind", QStringLiteral("category")},
            {"parentKey", QStringLiteral("surface")},
            {"selectable", false},
            {"children", GroupsFirst(surfaceChildren)}};
        surfaceCategory["count"] = CountCategoryItems(surfaceCategory);
        // 与算法目录相同的空目录回收：无正式表面且无用户显式分组时不生成。
        bool hasOutput = false;
        bool hasExplicitGroup = false;
        for (const auto value : surfaceCategory["children"].toArray()) {
            const auto child = value.toObject();
            const auto kind = child["kind"].toString();
            if (kind == QStringLiteral("group")) {
                if (child["isLocal"].toBool()) hasExplicitGroup = true;
                for (const auto member : child["children"].toArray())
                    if (member.toObject()["kind"].toString() != QStringLiteral("roi-draft")) {
                        hasOutput = true; break;
                    }
            } else if (kind != QStringLiteral("category") && kind != QStringLiteral("root")
                && kind != QStringLiteral("roi-draft")) {
                hasOutput = true;
            }
            if (hasOutput) break;
        }
        if (hasOutput || hasExplicitGroup) roots.append(surfaceCategory);
    }
    // 分类收尾：组在前、对象在后；仅保留有真实产出的算法目录（空目录回收），计数不含草稿。
    for (int rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        auto root = roots[rootIndex].toObject();
        auto children = root["children"].toArray();
        QJsonArray kept;
        for (int index = 0; index < children.size(); ++index) {
            auto category = children[index].toObject();
            if (category["kind"].toString() != "category") { kept.append(category); continue; }
            category["children"] = GroupsFirst(category["children"].toArray());
            category["count"] = CountCategoryItems(category);
            // 分类标题固定为算法名（如“壁厚”）；发布身份只留在叶节点状态/提示中，
            // 不把内部发布标识拼进分类名。
            // 算法目录仅在“有真实产出或有用户显式分组”时生成；空算法目录仍回收。
            bool hasOutput = false;
            bool hasExplicitGroup = false;
            for (const auto childValue : category["children"].toArray()) {
                const auto child = childValue.toObject();
                const auto kind = child["kind"].toString();
                if (kind == "group") {
                    if (child["isLocal"].toBool()) hasExplicitGroup = true;
                    for (const auto memberValue : child["children"].toArray())
                        if (memberValue.toObject()["kind"].toString() != QStringLiteral("roi-draft")) {
                            hasOutput = true; break;
                        }
                }
                else if (kind != "category" && kind != "root" && kind != QStringLiteral("roi-draft")) {
                    hasOutput = true;
                }
                if (hasOutput) break;
            }
            if (hasOutput || hasExplicitGroup) kept.append(category);
        }
        children = kept;
        root["children"] = children;
        roots[rootIndex] = root;
    }
    return roots;
}

void ObjectBrowser::AddLocalGroup()
{
    if(m_lastCurrent.isEmpty() && m_lastRegions.isEmpty() && m_lastModuleNodes.isEmpty()) return;
    QString sourceId=CurrentSourceId();
    // 选中分组时建子组；选中分类时挂到该算法；否则默认 ROI。空组也保留其算法路径。
    // 多源顶层“表面”分类本身没有来源：新组挂当前源；选中的组/分类带来源时优先用该源。
    QString parentKey = QStringLiteral("roi");
    QString parentId;
    if(auto* current=m_tree->currentItem()){
        const auto node=current->data(0,Qt::UserRole).toJsonObject();
        const auto nodeSource=node["sourceDatasetId"].toString();
        if(!nodeSource.isEmpty()) sourceId=nodeSource;
        const auto kind=node["kind"].toString();
        if(kind=="group" && node["isLocal"].toBool()){
            parentKey=node["parentKey"].toString(QStringLiteral("roi"));
            parentId=node["id"].toString();
        }
        else if(kind=="category"){
            const auto key=node["parentKey"].toString();
            if(!key.isEmpty()) parentKey=key;
        }
    }
    // 多源且无法唯一确定归属时不创建，避免把本地组投影到猜出来的源。
    if(!m_lastSources.isEmpty() && sourceId.isEmpty()){
        ShowTreeStatus(QStringLiteral("无法确定新分组所属数据源，未创建。"));
        return;
    }
    LocalGroupRecord record;
    ++m_localGroupSerial;
    record.id=QStringLiteral("local-group:%1:%2:%3").arg(sourceId,parentKey).arg(m_localGroupSerial);
    record.name=QStringLiteral("新分组 %1").arg(m_localGroupSerial);
    record.sourceDatasetId=sourceId;
    record.parentKey=parentKey;
    record.parentId=parentId;
    m_localGroups.append(record);
    Rebuild();
    // 重建后定位新分组并展开祖先，保持“新建即可见成员/子组”的交互。
    QTreeWidgetItemIterator it(m_tree);
    while(*it){auto* item=*it;++it;
        if(item->data(0,Qt::UserRole).toJsonObject()["id"].toString()==record.id){
            m_tree->setCurrentItem(item);m_tree->scrollToItem(item);
            for(auto* ancestor=item;ancestor;ancestor=ancestor->parent())ancestor->setExpanded(true);
            break;}}
}
bool ObjectBrowser::DeleteLocalGroup(const QString& title)
{
    int index=-1;
    for(int i=0;i<m_localGroups.size();++i)
        if(m_localGroups.at(i).name==title){index=i;break;}
    if(index<0)return false;
    // 删除组只移除组织层：子组提升到被删组的父级，对象成员保持后端归属，不删数据。
    const auto parentId=m_localGroups.at(index).parentId;
    for(auto& record:m_localGroups)
        if(record.parentId==m_localGroups.at(index).id)record.parentId=parentId;
    m_localGroups.removeAt(index);
    Rebuild();
    return true;
}
bool ObjectBrowser::DeleteGroupByTitle(const QString& title)
{
    QTreeWidgetItemIterator it(m_tree);
    while(*it){auto* item=*it;++it;
        if(item->data(0,Qt::UserRole).toJsonObject()["kind"]!="group")continue;
        if(item->text(0)==title){DeleteGroup(item);return true;}}
    return false;
}
bool ObjectBrowser::SimulateRoiDrop(QTreeWidgetItem* source, QTreeWidgetItem* target)
{
    auto* tree=static_cast<ObjectTree*>(m_tree);
    if(!tree || !tree->validateDrop) return false;
    return tree->validateDrop(source, target);
}
QJsonArray ObjectBrowser::SelectedRoiNodes() const
{
    QJsonArray selected;
    QSet<QString> seen;
    // 组/批次行不计入已选对象；递归展开到所有真实 ROI 对象（含仍有子产出的父 ROI）。
    std::function<void(const QJsonObject&)> append = [&](const QJsonObject& node) {
        const auto kind = node["kind"].toString();
        if (kind == "group" || kind == "part-batch") {
            for (const auto child : node["children"].toArray()) append(child.toObject());
            return;
        }
        if (kind != "roi") return;
        const auto id = node["id"].toString();
        const auto key = NodeTreeKey(node);
        if (!id.isEmpty() && !seen.contains(key)) {
            seen.insert(key);
            selected.append(node);
        }
        // 含 derived ROI 子节点的父 ROI 也是真实对象；继续收集其 ROI 后代，排除结果/容器。
        for (const auto child : node["children"].toArray())
            append(child.toObject());
    };
    for (auto* item : m_tree->selectedItems())
        if (item) append(item->data(0, Qt::UserRole).toJsonObject());
    return selected;
}
QJsonArray ObjectBrowser::SelectedObjectNodes() const
{
    QJsonArray selected;
    QSet<QString> seen;
    std::function<void(const QJsonObject&)> append = [&](const QJsonObject& node) {
        const auto kind = node["kind"].toString();
        if (kind == "group" || kind == "part-batch") {
            for (const auto child : node["children"].toArray()) append(child.toObject());
            return;
        }
        if (kind == "root" || kind == "category" || kind == "volume"
            || kind == "empty" || kind == "roi-draft"
            || kind == "folder" || kind == "camera" || kind == "light") return;
        const auto id = node["id"].toString();
        const auto key = NodeTreeKey(node);
        if (id.isEmpty() || seen.contains(key)) return;
        seen.insert(key);
        selected.append(node);
    };
    for (auto* item : m_tree->selectedItems())
        if (item) append(item->data(0, Qt::UserRole).toJsonObject());
    return selected;
}
QJsonArray ObjectBrowser::SelectedCropNodes() const
{
    QJsonArray selected;
    for (const auto value : SelectedObjectNodes()) {
        const auto node = value.toObject();
        // 权威分类：BuildSourceRoots 已写入 parentKey；module/producer/id 为旧单根兜底。
        const auto parentKey = node["parentKey"].toString();
        const auto module = node["module"].toString();
        const auto producer = node["producer"].toString().toLower();
        const auto id = node["id"].toString();
        const bool crop = parentKey == QStringLiteral("crop")
            || module.compare(QStringLiteral("Crop"), Qt::CaseInsensitive) == 0
            || producer.contains(QStringLiteral("crop"))
            || id.startsWith(QStringLiteral("crop"));
        if (crop) selected.append(node);
    }
    return selected;
}
QJsonObject ObjectBrowser::PrimaryNodeFromCurrent() const
{
    if (!m_tree) return {};
    auto* current = m_tree->currentItem();
    if (!current || !current->isSelected()) return {};
    const auto node = current->data(0, Qt::UserRole).toJsonObject();
    const auto kind = node["kind"].toString();
    // 容器/分类/源/批次/草稿不是运算对象；当前项在这些行上时不存在显式 primary。
    if (kind == "root" || kind == "category" || kind == "group"
        || kind == "part-batch" || kind == "volume" || kind == "empty"
        || kind == "roi-draft") return {};
    if (node["ref"].toString().isEmpty()) return {};
    return node;
}
void ObjectBrowser::UpdateSelectionSummary()
{
    const auto roiSelected = SelectedRoiNodes();
    const auto cropSelected = SelectedCropNodes();
    const auto objects = SelectedObjectNodes();
    ObjectSelectionContext context;
    for (const auto value : objects) {
        const auto node = value.toObject();
        context.selectedIds.append(node["id"].toString());
        context.selectedSources.append(node["sourceDatasetId"].toString());
        context.selectedKeys.append(NodeTreeKey(node));
        const auto ref = node["ref"].toString();
        if (!ref.isEmpty()) context.selectedRefs.append(ref);
    }
    context.count = objects.size();
    QJsonObject primary = PrimaryNodeFromCurrent();
    // 显式 primary 只来自“当前项=真实对象且被选中”；无显式 primary 时保持空，
    // 不从已选列表偷取首个，调用方（差集）必须据此拒绝而不是暗猜 base。
    if (auto* current = m_tree->currentItem()) {
        const auto node = current->data(0, Qt::UserRole).toJsonObject();
        if (node["kind"].toString() == "part-batch" && current->isSelected())
            context.batchId = node["id"].toString();
        else if (primary.isEmpty()) {
            if (auto* parent = current->parent()) {
                const auto parentNode = parent->data(0, Qt::UserRole).toJsonObject();
                if (parentNode["kind"].toString() == "part-batch")
                    context.batchId = parentNode["id"].toString();
            }
        }
    }
    if (!primary.isEmpty()) {
        context.primaryId = primary["id"].toString();
        context.primaryRef = primary["ref"].toString();
        context.primaryKey = NodeTreeKey(primary);
        context.type = primary["kind"].toString();
        context.source = primary["sourceDatasetId"].toString();
        if (context.batchId.isEmpty() && !primary["batchId"].toString().isEmpty())
            context.batchId = primary["batchId"].toString();
    }
    m_selectionContext = context;
    if (m_selectionFooter)
        m_selectionFooter->setText(QStringLiteral("已选 %1 项").arg(context.count));
    // Stage-15.3：宿主据此从辅助属性页退回模块页（相机/灯光叶选择由宿主放行）。
    if (onSelectionRestore) onSelectionRestore(context);
    // 冻结契约：onSelection 仍只发 ROI 叶；通用选择只走 onSelectionContextChanged。
    // 裁切投影走独立回调，避免把 ROI 引用写进裁切页，反之亦然。
    if (onSelection) onSelection(roiSelected);
    if (onCropSelection) onCropSelection(cropSelected);
    if (onSelectionContextChanged) onSelectionContextChanged(context);
}
ObjectSelectionContext ObjectBrowser::GetSelectionContext() const
{
    return m_selectionContext;
}
void ObjectBrowser::ApplyExternalSelection(const QJsonArray& ids, const QString& primaryId,
    const QString& sourceDatasetId)
{
    if (!m_tree) return;
    // 多源树必须由调用方给出 source，或只传源限定键；不能按 raw id/ref 全局猜源。
    const bool hasSources = !m_lastSources.isEmpty();
    const bool keyOnly = sourceDatasetId.isEmpty() && hasSources;
    // 旧单根没有来源聚合：即使个别节点带 sourceDatasetId，也保持原 raw id/ref 匹配。
    const bool legacy = sourceDatasetId.isEmpty() && !hasSources;
    if (!sourceDatasetId.isEmpty() && !IsKnownSource(sourceDatasetId)) return;
    QSet<QString> wanted;
    for (const auto value : ids) {
        const auto text = value.toString();
        if (!text.isEmpty()) wanted.insert(text);
    }
    const auto sourceMatches = [&](const QJsonObject& node) {
        return sourceDatasetId.isEmpty()
            ? node["sourceDatasetId"].toString().isEmpty()
            : node["sourceDatasetId"].toString() == sourceDatasetId;
    };
    QTreeWidgetItem* primaryItem = nullptr;
    {
        const QSignalBlocker blocker(m_tree);
        m_tree->clearSelection();
        const std::function<void(QTreeWidgetItem*, bool)> select = [&](QTreeWidgetItem* item, bool force) {
            if (!item) return;
            const auto node = item->data(0, Qt::UserRole).toJsonObject();
            bool hit = false;
            if (keyOnly) {
                hit = wanted.contains(NodeTreeKey(node));
            } else if (legacy || sourceMatches(node)) {
                const auto id = node["id"].toString();
                const auto ref = node["ref"].toString();
                hit = (!id.isEmpty() && wanted.contains(id))
                    || (!ref.isEmpty() && wanted.contains(ref));
            }
            if (force || hit) item->setSelected(true);
            if (!primaryId.isEmpty()) {
                const bool primaryHit = keyOnly
                    ? NodeTreeKey(node) == primaryId
                    : (legacy || sourceMatches(node)) && node["id"].toString() == primaryId;
                if (primaryHit) primaryItem = item;
            }
            const auto kind = node["kind"].toString();
            const bool forceChildren = force || (hit && (kind == "group" || kind == "part-batch"));
            for (int index = 0; index < item->childCount(); ++index)
                select(item->child(index), forceChildren);
        };
        for (int index = 0; index < m_tree->topLevelItemCount(); ++index)
            select(m_tree->topLevelItem(index), false);
    }
    if (primaryItem) m_tree->setCurrentItem(primaryItem);
    UpdateSelectionSummary();
}
bool ObjectBrowser::CheckboxHit(QTreeWidgetItem* item, const QPoint& viewportPos) const
{
    if (!item || !m_tree) return false;
    const QRect itemRect = m_tree->visualItemRect(item);
    if (!itemRect.contains(viewportPos)) return false;
    QStyleOptionViewItem option;
    option.initFrom(m_tree);
    option.widget = m_tree;
    option.rect = itemRect;
    option.features |= QStyleOptionViewItem::HasCheckIndicator;
    option.checkState = item->checkState(0);
    const QRect check = m_tree->style()->subElementRect(
        QStyle::SE_ItemViewItemCheckIndicator, &option, m_tree);
    return check.contains(viewportPos);
}
void ObjectBrowser::DeleteGroup(QTreeWidgetItem* item)
{
    if(!item)return;
    const auto node=item->data(0,Qt::UserRole).toJsonObject();
    if(node["isLocal"].toBool() || node["id"].toString().startsWith("local-group:")){DeleteLocalGroup(node["title"].toString());return;}
    // 后端分组：删除分组语义为清空成员 ROI 的 group 元信息，ROI 保留并回到 ROI 分类，不删除实体。
    std::cout<<"DELETEGROUP title="<<node["title"].toString().toStdString()
             <<" members="<<item->childCount()<<'\n';
    for(int index=0;index<item->childCount();++index){
        const auto leaf=item->child(index)->data(0,Qt::UserRole).toJsonObject();
        const bool can=leaf["actions"].toArray().contains("SetMetadata");
        std::cout<<"DELETEGROUP member="<<leaf["id"].toString().toStdString()
                 <<" setMetadata="<<(can?1:0)
                 <<" nodes="<<leaf["actions"].toArray().size()<<'\n';
        if(!can)continue;
        SendObjectAction(leaf["sourceDatasetId"].toString(),leaf["id"].toString(),"SetMetadata",{{"group",""}});
    }
}
void ObjectBrowser::Rebuild()
{
    SetObjects(m_lastGraph,m_lastRegions,m_lastModuleNodes,m_lastCurrent,m_lastRoiActions,m_lastOpacity,m_lastCurrentName);
}
bool ObjectBrowser::FindNode(const QJsonArray& nodes,const QString& sourceDatasetId,
    const QString& id,QJsonObject& found) const
{
    if(id.isEmpty())return false;
    for(const auto value:nodes){
        const auto node=value.toObject();
        // 源+raw id 精确匹配；多源下不允许按 raw id 首次命中猜来源。
        if(node["id"].toString()==id
            && node["sourceDatasetId"].toString()==sourceDatasetId){found=node;return true;}
        if(FindNode(node["children"].toArray(),sourceDatasetId,id,found))return true;
    }
    return false;
}
bool ObjectBrowser::FindNodeByKey(const QJsonArray& nodes,const QString& key,QJsonObject& found) const
{
    if(key.isEmpty())return false;
    for(const auto value:nodes){
        const auto node=value.toObject();
        if(NodeTreeKey(node)==key){found=node;return true;}
        if(FindNodeByKey(node["children"].toArray(),key,found))return true;
    }
    return false;
}
bool ObjectBrowser::IsKnownSource(const QString& sourceDatasetId) const
{
    // 无 graph.sources 的旧单根保持兼容；多源必须有非空且已登记的 datasetId。
    if (m_lastSources.isEmpty()) return true;
    return !sourceDatasetId.isEmpty() && m_knownSourceIds.contains(sourceDatasetId);
}
QString ObjectBrowser::CurrentSourceId() const
{
    for (const auto value : m_lastSources) {
        const auto source=value.toObject();
        if (source["isCurrent"].toBool())
            return source["datasetId"].toString();
    }
    // 只在能由当前体数据唯一确定时回退，不在多源中猜第一个。
    if (!m_lastCurrent.isEmpty()) {
        for (const auto value : m_lastSources) {
            const auto source=value.toObject();
            const auto volume=source["volume"].toObject();
            const auto ref=volume["ref"].toString(source["volumeRef"].toString());
            if (!ref.isEmpty() && ref==m_lastCurrent)
                return source["datasetId"].toString();
        }
    }
    if (m_lastSources.size()==1)
        return m_lastSources.first().toObject()["datasetId"].toString();
    return {};
}
void ObjectBrowser::ShowTreeStatus(const QString& text)
{
    if (!m_treeStatus) return;
    m_treeStatus->setText(text);
    m_treeStatus->show();
    QTimer::singleShot(6000, m_treeStatus, [this] { if (m_treeStatus) m_treeStatus->hide(); });
}
void ObjectBrowser::SendObjectAction(const QString& sourceDatasetId,const QString& id,
    const QString& action,const QJsonObject& overrides)
{
    // 多源空/未知来源严拒：绝不回退 active 或按 raw id 首次命中。
    if(!IsKnownSource(sourceDatasetId)){
        ShowTreeStatus(sourceDatasetId.isEmpty()
            ? QStringLiteral("节点缺少数据源，动作未发送。")
            : QStringLiteral("未知数据源 %1，动作未发送。").arg(sourceDatasetId));
        return;
    }
    // 菜单/眼睛可能跨越刷新：触发时按源限定身份重查正式节点，不能引用已删除的树项。
    QJsonObject node;
    if(!FindNode(m_objects,sourceDatasetId,id,node)
        || !node["actions"].toArray().contains(action))return;
    auto patch = GetNodeActionPatch(node, action);
    for(auto it=overrides.begin();it!=overrides.end();++it)patch[it.key()]=it.value();
    if(!sourceDatasetId.isEmpty())patch["$sourceDatasetId"]=sourceDatasetId;
    patch["$objectId"]=id;
    auto module = node["module"].toString();
    if (node["dataActions"].toArray().contains(action)) module = QStringLiteral("Data");
    if(onAction)onAction(action=="SetVolumeVisible"?"View":module,action,patch);
}
bool ObjectBrowser::FilterItem(QTreeWidgetItem* item,const QString& text)
{
    bool match=text.isEmpty() || item->text(0).contains(text,Qt::CaseInsensitive) || item->toolTip(0).contains(text,Qt::CaseInsensitive);
    bool childMatch=false;
    for(int index=0;index<item->childCount();++index)childMatch=FilterItem(item->child(index),text)||childMatch;
    const bool visible=match||childMatch;
    const auto node = item->data(0, Qt::UserRole).toJsonObject();
    const bool showMore = node["id"] == "parts-show-more";
    item->setHidden(text.isEmpty() ? node["deferred"].toBool() : !(visible || showMore));
    if(!text.isEmpty() && childMatch)item->setExpanded(true);
    return visible || showMore;
}
void ObjectBrowser::SetNodeChecked(const QString& titlePrefix, bool checked,
    const QString& sourceDatasetId)
{
    QTreeWidgetItemIterator it(m_tree);
    while(*it){
        auto* item=*it;++it;
        if(!item->text(0).contains(titlePrefix))continue;
        const auto node=item->data(0,Qt::UserRole).toJsonObject();
        if(!sourceDatasetId.isEmpty() && node["sourceDatasetId"].toString()!=sourceDatasetId)continue;
        if(!node["isVisible"].isBool())continue;
        item->setCheckState(0,checked?Qt::Checked:Qt::Unchecked);return;
    }
}
void ObjectBrowser::ShowSelectionStatus(const QString& text)
{
    ShowTreeStatus(text);
}
QString ObjectBrowser::GetSearchText() const
{
    return m_search->text().trimmed();
}
QJsonArray ObjectBrowser::GetSelectedPartBindings(const QString& sourceId) const
{
    QJsonArray bindings;
    for (auto* item : m_tree->selectedItems()) {
        const auto node = item->data(0, Qt::UserRole).toJsonObject();
        if (node["sourceDatasetId"] == sourceId && node["binding"].isObject())
            bindings.append(node["binding"]);
    }
    return bindings;
}
void ObjectBrowser::SetSearchText(const QString& text)
{
    if(m_search->text()!=text)m_search->setText(text);
}
void ObjectBrowser::CollapseSourceRoot()
{
    for(int index=0;index<m_tree->topLevelItemCount();++index)
        if(auto* root=m_tree->topLevelItem(index))root->setExpanded(false);
}
void ObjectBrowser::ExpandSourceRoot()
{
    for(int index=0;index<m_tree->topLevelItemCount();++index)
        if(auto* root=m_tree->topLevelItem(index))root->setExpanded(true);
}
void ObjectBrowser::FilterObjects()
{
    const auto text=m_search->text().trimmed();
    for(int index=0;index<m_tree->topLevelItemCount();++index)FilterItem(m_tree->topLevelItem(index),text);
}
QString ObjectBrowser::DumpTree() const
{
    QStringList lines;
    // 无 source 的既有调用保持旧行格式；每源模式追加来源/分类/三态/选中/当前标记。
    const bool detailed = !m_lastSources.isEmpty();
    const auto* current = m_tree->currentItem();
    std::function<void(QTreeWidgetItem*,int)> walk=[&](QTreeWidgetItem* item,int depth){
        if(!item)return;
        QString line = QString(depth*2,' ')+item->text(0)
            +(item->text(1).isEmpty()?QString():QStringLiteral(" [")+item->text(1)+QStringLiteral("]"));
        if(detailed){
            const auto node=item->data(0,Qt::UserRole).toJsonObject();
            const auto kind=node["kind"].toString();
            if(kind=="root")line+=QStringLiteral(" {source:%1}").arg(node["sourceDatasetId"].toString());
            if(kind=="category")line+=QStringLiteral(" {key:%1}").arg(node["parentKey"].toString());
            if(item->flags()&Qt::ItemIsUserCheckable)line+=QStringLiteral(" {check:%1}").arg(static_cast<int>(item->checkState(0)));
            if(item->isSelected())line+=QStringLiteral(" {selected}");
            if(item==current)line+=QStringLiteral(" {current}");
        }
        lines.append(line);
        for(int index=0;index<item->childCount();++index)walk(item->child(index),depth+1);
    };
    for(int index=0;index<m_tree->topLevelItemCount();++index)walk(m_tree->topLevelItem(index),0);
    return lines.join('\n');
}
}
