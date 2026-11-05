#include "ObjectBrowser.h"
#include "UiText.h"
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QHeaderView>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QMenu>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QSet>
#include <QRegularExpression>
#include <QAbstractItemView>
#include <QDropEvent>
#include <iostream>
#include <QStyle>
#include <algorithm>
#include <limits>
#include <utility>
#include <vector>
namespace Manual {
namespace {
// 只有 ROI 叶节点可以拖入分组；校验通过后把分组成员写入 ROI 元信息，树自身执行 InternalMove。
class ObjectTree final : public QTreeWidget {
public:
    explicit ObjectTree(QWidget* parent = nullptr) : QTreeWidget(parent) {}
    std::function<bool(QTreeWidgetItem*, QTreeWidgetItem*)> validateDrop;
protected:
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
};
QJsonObject Category(const QString& title)
{
    return {{"id","category:"+title},{"title",title},{"kind","category"},{"children",QJsonArray{}}};
}
QJsonObject GroupNode(const QString& name,const QJsonArray& leaves)
{
    bool known=!leaves.isEmpty();
    for(const auto value:leaves)if(!value.toObject()["isVisible"].isBool())known=false;
    // 未知显隐不能显示成“未勾选”，否则会把未知状态说成隐藏。
    // 图册把分组计数放在右侧第二列，标题只留组名；分组的勾选状态由子项实时汇总。
    return {{"id","roi-group:"+name},{"title",name},{"kind","group"},{"count",leaves.size()},
        {"isVisible",known?QJsonValue(true):QJsonValue()},{"children",leaves}};
}
void Append(QJsonObject& node,const QJsonObject& child)
{
    auto children=node["children"].toArray();children.append(child);node["children"]=children;
}
QJsonObject AppendToCategory(QJsonObject& root,const QString& title,const QJsonObject& child)
{
    auto children=root["children"].toArray();
    for(int index=0;index<children.size();++index){
        auto category=children[index].toObject();
        if(category["title"]!=title)continue;
        Append(category,child);children.replace(index,category);root["children"]=children;return category;
    }
    auto category=Category(title);Append(category,child);children.append(category);root["children"]=children;return category;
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
}
ObjectBrowser::ObjectBrowser(QWidget* parent) : QWidget(parent)
{
    setObjectName("sharedObjectBrowser");
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0,0,0,0);layout->setSpacing(8);
    m_search = new QLineEdit(this); m_search->setObjectName("objectSearch");
    m_search->setPlaceholderText("搜索对象"); m_search->setAccessibleName("搜索对象"); m_search->setClearButtonEnabled(true); layout->addWidget(m_search);
    auto* tree = new ObjectTree(this);
    m_tree = tree;
    tree->setObjectName("workbenchObjects");
    // ROI 拖拽：只允许 ROI 叶节点在 ROI 分类与分组之间移动；落点分组写入元信息。
    tree->setDragDropMode(QAbstractItemView::InternalMove);
    tree->setDefaultDropAction(Qt::MoveAction);
    tree->setDragEnabled(true);
    tree->setAcceptDrops(true);
    tree->setDropIndicatorShown(true);
    tree->validateDrop = [this](QTreeWidgetItem* source, QTreeWidgetItem* target) {
        if (!source || !target || source == target) return false;
        const auto sourceNode = source->data(0, Qt::UserRole).toJsonObject();
        if (sourceNode["kind"].toString() != "roi") return false;
        const auto targetNode = target->data(0, Qt::UserRole).toJsonObject();
        const auto kind = targetNode["kind"].toString();
        QString group;
        if (kind == "group") group = targetNode["title"].toString().trimmed();
        else if (kind == "root" || (kind == "category" && targetNode["title"].toString() == "ROI")) group.clear();
        else return false;
        // 空组只是本地占位；首次拖入同一名字才通过 SetMetadata 落成正式分组。
        if (!group.isEmpty()) m_localGroups.removeAll(group);
        SendObjectAction(sourceNode["id"].toString(), "SetMetadata", {{"group", group}});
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
    layout->addWidget(m_addGroup);
    connect(m_addGroup,&QPushButton::clicked,this,&ObjectBrowser::AddLocalGroup);
    connect(m_tree,&QTreeWidget::itemClicked,this,[this](QTreeWidgetItem* item,int){
        if(!item)return;
        const auto node=item->data(0,Qt::UserRole).toJsonObject();
        if(node["id"].toString()=="parts-show-more"&&node["actions"].toArray().contains("ShowMoreParts"))
            SendObjectAction(node["id"].toString(),"ShowMoreParts");
    });
    connect(m_tree,&QTreeWidget::itemChanged,this,[this](QTreeWidgetItem* item,int column){
        if(column!=0)return;
        const auto node=item->data(0,Qt::UserRole).toJsonObject();
        if(node["kind"]=="part-batch"){
            // 批次名只在当前会话保存；改名走 Part.RenameBatch，不触碰零件实体。
            // 显示标题带“ · N 件”，写回前剥掉计数后缀，存储永远只保存纯名称。
            if(node["actions"].toArray().contains("RenameBatch") && item->text(0)!=node["title"].toString()){
                auto name=item->text(0);
                static const QRegularExpression suffix("\\s*·\\s*\\d+\\s*件\\s*$");
                name.remove(suffix);
                SendObjectAction(node["id"].toString(),"RenameBatch",{{"name",name.trimmed()}});
                return;
            }
            if(!node["isVisible"].isBool())return;
            const bool visible=item->checkState(0)==Qt::Checked;
            const QSignalBlocker blocker(m_tree);
            // 有批次身份时一次提交整批，减少逐件观察/记录；未分批组仍逐件。
            if(node["actions"].toArray().contains("SetBatchVisible") && !node["batchId"].toString().isEmpty()){
                SendObjectAction(node["id"].toString(),"SetBatchVisible",{{"isVisible",visible}});
                return;
            }
            // 已处于目标状态的成员跳过，减少逐件提交与观察。
            QStringList targets;
            for(int index=0;index<item->childCount();++index){
                const auto leaf=item->child(index)->data(0,Qt::UserRole).toJsonObject();
                if(!leaf["id"].toString().startsWith("part:"))continue;
                if(leaf["partVisible"].isBool() && leaf["partVisible"].toBool()==visible)continue;
                targets.append(leaf["id"].toString());
            }
            for(const auto& id:targets)SendObjectAction(id,"SetPartVisible",{{"isVisible",visible}});
            return;
        }
        if(!node["isVisible"].isBool())return;
        const bool visible=item->checkState(0)==Qt::Checked;
        if(node["kind"]=="group"){
            // 分组眼睛是组内投影的批量显隐；改动子项时不再重复触发单对象菜单逻辑。
            const QSignalBlocker blocker(m_tree);
            for(int index=0;index<item->childCount();++index){
                auto* child=item->child(index);
                if(child->checkState(0)!=(visible?Qt::Checked:Qt::Unchecked))
                    child->setCheckState(0,visible?Qt::Checked:Qt::Unchecked);
            }
            // 只下发状态确实变化的叶项；组内已一致时不再产生逐对象请求风暴。
            for(const auto value:node["children"].toArray()){
                const auto leaf=value.toObject();
                if(!leaf["isVisible"].isBool() || leaf["isVisible"].toBool()==visible)continue;
                SendObjectAction(leaf["id"].toString(),leaf["isVolume"].toBool()?"SetVolumeVisible":"Visibility",{{"isVisible",visible}});
            }
            return;
        }
        SendObjectAction(node["id"].toString(),node["isVolume"].toBool()?"SetVolumeVisible":"Visibility",{{"isVisible",visible}});
        // 分组眼睛跟随成员：全选/半选/全不选，避免分组与成员状态自相矛盾。
        if(auto* parent=item->parent()){
            const auto node=parent->data(0,Qt::UserRole).toJsonObject();
            if(node["kind"]=="group" && node["isVisible"].isBool()){
                const QSignalBlocker blocker(m_tree);int checked=0;
                for(int index=0;index<parent->childCount();++index)if(parent->child(index)->checkState(0)==Qt::Checked)++checked;
                parent->setCheckState(0,checked==0?Qt::Unchecked:checked==parent->childCount()?Qt::Checked:Qt::PartiallyChecked);
            }
        }
    });
    connect(m_search,&QLineEdit::textChanged,this,[this]{FilterObjects();});
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tree,&QTreeWidget::customContextMenuRequested,this,[this](const QPoint& point) {
        auto* item=m_tree->itemAt(point); if(!item) return; m_tree->setCurrentItem(item);
        const auto node=item->data(0,Qt::UserRole).toJsonObject(); QMenu menu(this);
        const auto ref=node["ref"].toString();
        if(node["kind"]=="part-batch"){
            if(node["actions"].toArray().contains("RenameBatch"))
                menu.addAction("重命名批次",this,[this,item]{m_tree->editItem(item,0);});
            menu.addSeparator();
        }
        if(node["kind"]=="group"){
            menu.addSeparator();
            menu.addAction("删除分组",this,[this,item]{DeleteGroup(item);});
        }
        if(!ref.isEmpty())menu.addAction("查看报告",this,[this,id=node["id"].toString()] {
            QJsonObject target;
            if(FindNode(m_objects,id,target) && onReport)
                onReport(target["isVolume"].toBool()?target["ref"].toString():QString(),target["isVolume"].toBool()?QString():target["ref"].toString());
        });
        if(node["isVolume"].toBool() && node["actions"].toArray().contains("SetVolumeVisible"))for(const bool visible:{true,false})
            menu.addAction(visible?"显示当前三维体数据":"隐藏当前三维体数据",this,[this,id=node["id"].toString(),visible]{SendObjectAction(id,"SetVolumeVisible",{{"isVisible",visible}});});
        for(const auto value:node["actions"].toArray()) {
            const auto action=value.toString(),module=node["module"].toString();
            if(action=="SetVolumeVisible")continue;
            if(action=="Visibility") {
                for(const bool visible:{true,false})menu.addAction(visible?"显示此对象":"隐藏此对象",this,[this,id=node["id"].toString(),visible] {
                    SendObjectAction(id,"Visibility",{{"isVisible",visible}});
                });
                continue;
            }
            const auto kind=node["kind"].toString();
            const auto text = action=="CreateRoiFromPreview" ? QStringLiteral("创建 ROI（包围盒）")
                : action=="UnloadResult" && kind=="root" ? QStringLiteral("关闭当前数据")
                : action=="UnloadResult" && (kind=="labels" || kind=="result") ? QStringLiteral("删除结果")
                : action=="ActivateResult" && (kind=="labels" || kind=="result") ? QStringLiteral("显示此结果")
                : GetActionText(module,action);
            menu.addAction(text,this,[this,id=node["id"].toString(),action] {
                SendObjectAction(id,action);
            });
        }
        if(!menu.isEmpty()) menu.exec(m_tree->viewport()->mapToGlobal(point));
    });
}
void ObjectBrowser::SetObjects(const QJsonObject& graph,const QJsonArray& regions,
    const QJsonArray& moduleNodes,const QString& current,const QStringList& roiActions,std::optional<double> currentOpacity,const QString& currentName)
{
    QJsonObject root;
    root["id"]="scene:root";root["kind"]="root";root["children"]=QJsonArray{};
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
            QJsonArray actions{"UseData","GraphInfo","UnloadResult"};
            if(currentOpacity)actions.append("SetVolumeVisible");
            root["actions"]=actions;
            root["patches"]=QJsonObject{{"GraphInfo",QJsonObject{{"graphRevision",current}}},{"UseData",QJsonObject{{"graphRevision",current}}},
                {"UnloadResult",QJsonObject{{"graphRevision",current},{"switchTo",otherVolume}}},
                {"SetVolumeVisible",QJsonObject{{"graphRevision",current}}}};
            if(currentOpacity)root["isVisible"]=*currentOpacity>0;
        }
        QSet<QString> represented;
        for(const auto value:regions) {
            const auto roi=value.toObject(); const auto ref=roi["roi"].toString(); represented.insert(ref);
            QJsonArray actions;
            for(const auto* action:{"Edit","Visibility","Copy","SetMetadata","Remove","OpenCrop","OpenGap"}) {
                if(!roiActions.contains(action))continue;
                if((QString(action)=="OpenCrop" || QString(action)=="OpenGap") && (roi["isArchived"].toBool() || roi["source"]!=current))continue;
                actions.append(QString(action));
            }
            const QString shape=roi["shape"].toString();
            const auto sourceKind=GetRoiSourceKindText(roi["sourceKind"].toInt(0));
            const auto sourceRevision=roi["sourceRevision"].toString(roi["source"].toString());
            QString status=roi["isArchived"].toBool()?QStringLiteral("已归档"):QStringLiteral("正式范围");
            status+=QStringLiteral(" · 来源：")+sourceKind;
            if(!sourceRevision.isEmpty()) status+=QStringLiteral(" ")+sourceRevision;
            QJsonObject leaf{{"id","roi:"+ref},{"title",ShapeGlyph(shape)+" "+(roi["name"].toString().isEmpty()?QString("未命名 ROI"):roi["name"].toString())},
                {"kind","roi"},{"status",status},
                {"ref",ref},{"module","Roi"},{"source",roi["source"]},{"actions",actions},
                {"patches",QJsonObject{{"Edit",QJsonObject{{"roi",ref}}},{"Visibility",QJsonObject{{"roi",ref}}},{"Copy",QJsonObject{{"roi",ref}}},
                    {"SetMetadata",QJsonObject{{"roi",ref},{"name",roi["name"]},{"group",roi["group"]},{"description",roi["description"]},{"isArchived",roi["isArchived"]}}},
                    {"Remove",QJsonObject{{"roi",ref}}},
                    {"OpenCrop",QJsonObject{{"roi",ref}}},{"OpenGap",QJsonObject{{"roi",ref}}}}}};
            if(actions.contains("Visibility"))leaf["isVisible"]=true;
            const auto group=roi["group"].toString().trimmed();
            if(group.isEmpty())AppendToCategory(root,"ROI",leaf);
            else{
                // 分组行按组名聚合；同名组沿用同一身份，不重建 ROI 实体。
                auto children=root["children"].toArray();
                bool merged=false;
                for(int index=0;index<children.size() && !merged;++index){
                    auto category=children[index].toObject();if(category["title"]!="ROI")continue;
                    auto categoryChildren=category["children"].toArray();
                    for(int child=0;child<categoryChildren.size();++child){
                        auto existing=categoryChildren[child].toObject();
                        if(existing["kind"]!="group" || existing["title"].toString()!=group)continue;
                        auto leaves=existing["children"].toArray();leaves.append(leaf);
                        existing=GroupNode(group,leaves);categoryChildren.replace(child,existing);
                        category["children"]=categoryChildren;children.replace(index,category);root["children"]=children;merged=true;break;
                    }
                }
                if(!merged)AppendToCategory(root,"ROI",GroupNode(group,QJsonArray{leaf}));
            }
        }
        // 本地新建分组归 ROI 分类；无子项时计数为 0，刷新目录后仍保留。
        for(const auto& local : m_localGroups) {
            bool present=false;
            for(const auto value : root["children"].toArray()) {
                const auto category=value.toObject();
                if(category["title"]!="ROI")continue;
                for(const auto child : category["children"].toArray()) {
                    const auto node=child.toObject();
                    if(node["kind"]=="group" && node["title"].toString()==local){present=true;break;}
                }
            }
            if(!present){
                auto localNode=GroupNode(local,QJsonArray{});
                // 本地空组只存在于当前会话；首次拖入 ROI 后由后端元信息接管。
                localNode["id"]="local-group:"+local;
                localNode["isLocal"]=true;
                AppendToCategory(root,"ROI",localNode);
            }
        }
        QSet<QString> nested;
        for(const auto value:moduleNodes) {
            const auto node=value.toObject(); const auto id=node["id"].toString();
            if(!id.startsWith("part-batch:") && id!="parts-unbatched") continue;
            for(const auto child:node["children"].toArray()) nested.insert(child.toObject()["id"].toString());
        }
        // 正式表面结果统一收进“表面测定”父节点，按发布顺序编号；
        // 预览是模式内瞬态显示，不进入对象树。
        QHash<QString,qulonglong> surfaceOrder;
        for(const auto value:graph["nodes"].toArray()) {
            const auto data=value.toObject();
            if(data["type"].toString()!=QStringLiteral("org.mvvcvtk.surface-mesh"))continue;
            surfaceOrder.insert(data["ref"].toString(),data["order"].toString().toULongLong());
        }
        std::vector<std::pair<qulonglong,QJsonObject>> surfaceResults;
        for(const auto value:moduleNodes) {
            auto node=value.toObject(); const auto id=node["id"].toString(); const auto module=node["module"].toString();
            if(nested.contains(id)) continue;
            const bool reference=id.startsWith("alignment-reference:") || id.startsWith("alignment-recipe:");
            const bool surface=id.startsWith("surface:");
            const bool result=id.startsWith("wall-result:") || id.startsWith("gap-result:") || id.startsWith("alignment-result:");
            const bool candidate=id.startsWith("artifact-candidate:") || id.startsWith("edit-preview:");
            const bool part=id.startsWith("part:");
            const bool partGroup=id.startsWith("part-batch:") || id=="parts-unbatched";
            if(!reference && !surface && !result && !candidate && !part && !partGroup) continue;
            if(partGroup){
                // 批次保持自身 id 与子项；成员已收在批次下，不再平铺重复。
                node["kind"]="part-batch";
                // 摊平列表只给顶层节点补了模块名；嵌套成员必须带上同一模块名，
                // 否则批次眼提交会因模块为空被工作台丢弃。
                auto children=node["children"].toArray();
                for(int index=0;index<children.size();++index){
                    auto child=children[index].toObject();
                    if(child["module"].toString().isEmpty())child["module"]=module;
                    children[index]=child;
                }
                node["children"]=children;
                AppendToCategory(root,"零件目录",node);
                continue;
            }
            const auto ref=id.section(':',1);represented.insert(ref);node["ref"]=ref;
            node["id"]="published:"+ref;
            if(node["actions"].toArray().contains("Visibility"))node["isVisible"]=node["status"]=="显示"?true:node["status"]=="隐藏"?false:true;
            if(surface){
                // 当前正式结果也参与统一编号；预览节点已在 CatalogNodes 移除。
                const qulonglong order=surfaceOrder.value(ref,std::numeric_limits<qulonglong>::max());
                surfaceResults.emplace_back(order,node);
            }else if(reference)AppendToCategory(root,"表面与参考",node);
            else if(part)AppendToCategory(root,"零件目录",node);
            else AppendToCategory(root,"分析结果",node);
        }
        // 树节点显示“类型 + 组内业务序号”：按发布顺序在各分类内从 1 连续编号。
        // 序号只进显示名，节点身份、选中与操作仍用原 ref。
        QHash<QString,int> groupOrdinals;
        for(const auto value:graph["nodes"].toArray()) {
            const auto data=value.toObject();const auto ref=data["ref"].toString(),type=data["type"].toString();
            const bool volume=data["isVolume"].toBool();
            const bool labelResult=type.contains("label",Qt::CaseInsensitive);
            const bool partResult=type==QStringLiteral("org.mvvcvtk.part-segmentation.result-set");
            const bool surfaceMesh=type==QStringLiteral("org.mvvcvtk.surface-mesh");
            if(!volume && (represented.contains(ref) || (!surfaceMesh && !labelResult && !partResult))) continue;
            if(volume && ref==current) continue;
            const auto producer=data["producer"].toString();
            QString title=volume?(producer.contains("crop",Qt::CaseInsensitive)?"裁切体":producer.contains("artifact",Qt::CaseInsensitive)?"校正体":"原始体"):
                surfaceMesh?"正式表面":partResult?"零件分割结果":"标签";
            const QString category=volume?"数据":surfaceMesh?"表面测定":partResult?"分析结果":"标签结果";
            const QJsonObject target{{"graphRevision",ref}}; QJsonArray actions{"GraphInfo"};
            if(volume)actions.prepend("UseData");
            if(volume || labelResult || partResult){
                // 体数据沿用 Data 的长期保留/释放与卸载；标签与零件结果集同样可释放整组资源。
                actions.append(data["isRetained"].toBool()?"ReleaseResult":"KeepResult");
                actions.append("UnloadResult");
            }
            if(labelResult || partResult) actions.append("ActivateResult");
            QJsonObject unloadPatch{{"graphRevision",ref}};
            if(labelResult || partResult){
                // 结果节点删除会先释放长期保留，并把依赖占用者原样带回界面。
                unloadPatch["isRetained"]=data["isRetained"].toBool();
                unloadPatch["isResult"]=true;
            }
            QJsonObject patches{{"GraphInfo",target},{"UseData",target},{"KeepResult",target},
                {"ReleaseResult",target},{"UnloadResult",unloadPatch},
                {"ActivateResult",QJsonObject{{"resultSet",ref}}}};
            QJsonObject node{{"id","published:"+ref},{"title",title+" "+QString::number(++groupOrdinals[category])},
                {"kind",volume?"volume":type=="org.mvvcvtk.surface-mesh"?"surface":partResult?"result":"labels"},
                {"status",volume?"已发布":type=="org.mvvcvtk.surface-mesh"?"正式表面":partResult?"已发布结果":"标签目录"},{"ref",ref},{"module","Data"},
                {"isVolume",volume},{"isRetained",data["isRetained"].toBool()},{"source",data["parents"]},{"actions",actions},
                {"patches",patches}};
            if(surfaceMesh) surfaceResults.emplace_back(data["order"].toString().toULongLong(),node);
            else AppendToCategory(root,category,node);
        }
        // “表面测定 → 表面测定结果1..N”：正式结果按发布顺序并列，旧结果仍保留在树中。
        std::stable_sort(surfaceResults.begin(),surfaceResults.end(),
            [](const auto& left,const auto& right){
                if(left.first!=right.first)return left.first<right.first;
                return left.second.value("ref").toString()<right.second.value("ref").toString();
            });
        for(std::size_t index=0;index<surfaceResults.size();++index){
            auto node=surfaceResults[index].second;
            node["title"]=QStringLiteral("表面测定结果%1").arg(index+1);
            AppendToCategory(root,"表面测定",node);
        }
        // 分类顺序按原型固定，空分类不显示；数据分类只在存在其他体数据时出现。
        QJsonArray ordered;
        const QStringList order{"数据","ROI","表面测定","表面与参考","标签结果","零件目录","分析结果"};
        for(const auto& title:order){
            for(const auto value:root["children"].toArray()){
                const auto category=value.toObject();
                if(category["title"].toString()==title && !category["children"].toArray().isEmpty())ordered.append(category);
            }
        }
        root["children"]=ordered;
    }
    QJsonArray groups{root};
    if(groups==m_objects) return;
    m_objects=groups;
    const auto selected=m_tree->currentItem()?m_tree->currentItem()->data(0,Qt::UserRole).toJsonObject()["id"].toString():QString();
    const auto scroll=m_tree->verticalScrollBar()->value(); const QSignalBlocker blocker(m_tree);
    // 差量协调保留原有行、选择和折叠；目录刷新不执行任何业务。
    const std::function<void(QTreeWidgetItem*,const QJsonArray&)> reconcile=[&](QTreeWidgetItem* parent,const QJsonArray& nodes) {
        QMap<QString,QTreeWidgetItem*> old;
        for(int i=0;i<parent->childCount();++i) old[parent->child(i)->data(0,Qt::UserRole).toJsonObject()["id"].toString()]=parent->child(i);
        for(int i=0;i<nodes.size();++i) {
            const auto node=nodes[i].toObject(); auto* item=old.take(node["id"].toString()); const bool created=!item;
            if(created){item=new QTreeWidgetItem;parent->insertChild(i,item);
                // 批次默认收起：成员多时仍能一眼看到各批次节点与件数。
                item->setExpanded(node["kind"]!="part-batch");}
            else if(parent->indexOfChild(item)!=i){parent->takeChild(parent->indexOfChild(item));parent->insertChild(i,item);}
            if(item->data(0,Qt::UserRole).toJsonObject()!=node) {
                item->setData(0,Qt::UserRole,node);item->setText(0,node["title"].toString());
                item->setText(1,node["kind"]=="group"?QString("%1 个 ROI").arg(node["count"].toInt())
                    :node["kind"]=="part-batch"?QString("%1 件").arg(node["childCount"].toInt()):QString());
                item->setTextAlignment(1,Qt::AlignRight|Qt::AlignVCenter);
                auto flags=item->flags();
                if(node["kind"]=="empty")flags&=~Qt::ItemIsSelectable;else flags|=Qt::ItemIsSelectable;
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
                    ? node["title"].toString()+(node["ref"].toString().isEmpty()?QString():"\n修订："+node["ref"].toString())+
                        (node["status"].toString().isEmpty()?QString():"\n"+node["status"].toString())
                    : node["tooltip"].toString());
                item->setData(0,Qt::AccessibleTextRole,node["title"].toString());
            }
            reconcile(item,node["children"].toArray()); if(node["id"]==selected)m_tree->setCurrentItem(item);
        }
        for(auto* item:old) delete item;
    };
    reconcile(m_tree->invisibleRootItem(),groups);m_tree->verticalScrollBar()->setValue(scroll);FilterObjects();
    // 结果被删除后不保留悬空选择；节点仍在时由 reconcile 原位恢复。
    if(!selected.isEmpty()){
        QJsonObject found;
        if(!FindNode(groups,selected,found)){m_tree->clearSelection();m_tree->setCurrentItem(nullptr);}
    }
}
void ObjectBrowser::AddLocalGroup()
{
    if(m_lastCurrent.isEmpty() && m_lastRegions.isEmpty() && m_lastModuleNodes.isEmpty()) return;
    const auto name=QString("新分组 %1").arg(++m_localGroupCount);
    m_localGroups.append(name);
    Rebuild();
    // 重建后定位新分组，保持“新建即选中”的原型行为。
    QTreeWidgetItemIterator it(m_tree);
    while(*it){auto* item=*it;++it;
        if(item->text(0)==name && item->data(0,Qt::UserRole).toJsonObject()["kind"]=="group"){
            m_tree->setCurrentItem(item);m_tree->scrollToItem(item);item->parent()->setExpanded(true);break;}}
}
bool ObjectBrowser::DeleteLocalGroup(const QString& title)
{
    if(!m_localGroups.removeAll(title))return false;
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
        SendObjectAction(leaf["id"].toString(),"SetMetadata",{{"group",""}});
    }
}
void ObjectBrowser::Rebuild()
{
    SetObjects(m_lastGraph,m_lastRegions,m_lastModuleNodes,m_lastCurrent,m_lastRoiActions,m_lastOpacity,m_lastCurrentName);
}
bool ObjectBrowser::FindNode(const QJsonArray& nodes,const QString& id,QJsonObject& found) const
{
    for(const auto value:nodes){
        const auto node=value.toObject();
        if(node["id"].toString()==id){found=node;return true;}
        if(FindNode(node["children"].toArray(),id,found))return true;
    }
    return false;
}
void ObjectBrowser::SendObjectAction(const QString& id,const QString& action,const QJsonObject& overrides)
{
    // 菜单/眼睛可能跨越刷新：触发时重查正式身份，不能引用已删除的树项。
    QJsonObject node;
    if(!FindNode(m_objects,id,node) || !node["actions"].toArray().contains(action))return;
    auto patch=node["patches"].toObject()[action].toObject();
    for(auto it=overrides.begin();it!=overrides.end();++it)patch[it.key()]=it.value();
    patch["$objectId"]=id;
    if(onAction)onAction(action=="SetVolumeVisible"?"View":node["module"].toString(),action,patch);
}
bool ObjectBrowser::FilterItem(QTreeWidgetItem* item,const QString& text)
{
    bool match=text.isEmpty() || item->text(0).contains(text,Qt::CaseInsensitive) || item->toolTip(0).contains(text,Qt::CaseInsensitive);
    bool childMatch=false;
    for(int index=0;index<item->childCount();++index)childMatch=FilterItem(item->child(index),text)||childMatch;
    const bool visible=match||childMatch;
    const bool deferred=item->data(0,Qt::UserRole).toJsonObject()["deferred"].toBool();
    // 未搜索时只显示前 N 个零件；搜索覆盖全部对象，命中即可显示/定位。
    item->setHidden(text.isEmpty()?deferred:(!visible));
    if(!text.isEmpty() && childMatch)item->setExpanded(true);
    return visible;
}
void ObjectBrowser::SetNodeChecked(const QString& titlePrefix, bool checked)
{
    QTreeWidgetItemIterator it(m_tree);
    while(*it){
        auto* item=*it;++it;
        if(!item->text(0).contains(titlePrefix))continue;
        if(!item->data(0,Qt::UserRole).toJsonObject()["isVisible"].isBool())continue;
        item->setCheckState(0,checked?Qt::Checked:Qt::Unchecked);return;
    }
}
void ObjectBrowser::SetSearchText(const QString& text)
{
    if(m_search->text()!=text)m_search->setText(text);
}
void ObjectBrowser::CollapseSourceRoot()
{
    if(auto* root=m_tree->topLevelItem(0))root->setExpanded(false);
}
void ObjectBrowser::ExpandSourceRoot()
{
    if(auto* root=m_tree->topLevelItem(0))root->setExpanded(true);
}
void ObjectBrowser::FilterObjects()
{
    const auto text=m_search->text().trimmed();
    for(int index=0;index<m_tree->topLevelItemCount();++index)FilterItem(m_tree->topLevelItem(index),text);
}
QString ObjectBrowser::DumpTree() const
{
    QStringList lines;
    std::function<void(QTreeWidgetItem*,int)> walk=[&](QTreeWidgetItem* item,int depth){
        if(!item)return;
        lines.append(QString(depth*2,' ')+item->text(0)+(item->text(1).isEmpty()?QString():QStringLiteral(" [")+item->text(1)+QStringLiteral("]")));
        for(int index=0;index<item->childCount();++index)walk(item->child(index),depth+1);
    };
    for(int index=0;index<m_tree->topLevelItemCount();++index)walk(m_tree->topLevelItem(index),0);
    return lines.join('\n');
}
}
