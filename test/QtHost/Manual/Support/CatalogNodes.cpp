// 测试用途：显示输入、视图、裁剪历史、零件、候选、网格及对齐对象，供按钮选择准确目标。
#include "CatalogNodes.h"
#include "Modules/PartInput.h"
#include "UiText.h"
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <queue>
#include <algorithm>
namespace Manual {
namespace {
QJsonObject Node(QString id, QString title, QString status, QStringList actions = {}, QJsonObject patches = {}, QJsonArray children = {})
{
    return {{"id", id}, {"title", title}, {"status", status}, {"actions", QJsonArray::fromStringList(actions)}, {"patches", patches}, {"children", children}};
}
QString Ref(const QJsonValue& value) { return value.toString().endsWith(":0") ? QString() : value.toString(); }
QString Values(const QJsonValue& value)
{
    QStringList texts; for (const auto number : value.toArray()) texts.append(QString::number(number.toDouble(), 'g', 7));
    return texts.join(" × ");
}
QJsonArray Quality(const QJsonObject& quality)
{
    return {Node("quality-change", "变化体素", quality["changedCount"].toString()), Node("quality-mean", "平均灰度变化", QString::number(quality["meanDelta"].toDouble(), 'g', 6)),
        Node("quality-rms", "灰度变化 RMS", QString::number(quality["rmsDelta"].toDouble(), 'g', 6)), Node("quality-fidelity", "校正保真", quality["fidelityVerified"].toBool() ? "已核验" : "待核验")};
}
QString PartTitle(const QJsonObject& part)
{
    const auto name = part["name"].toString();
    return name.isEmpty() ? "零件 " + part["labelId"].toString() : name;
}
QString PartStatus(const QJsonObject& part, bool current)
{
    if (!current) return "已过期";
    if (part["selected"].toBool()) return "视图中高亮";
    const auto volume = part["volumeMM3"].toDouble();
    return volume > 0.0 ? QString("%1 mm³").arg(volume, 0, 'f', 2)
        : part["voxelCount"].toString() + " 体素";
}
QJsonObject PartNode(const QJsonObject& part, bool current, const QString& prefix = "part:")
{
    const auto binding = part["binding"].toObject();
    const auto id = QString::fromUtf8(QJsonDocument(binding).toJson(QJsonDocument::Compact));
    QStringList actions{"Highlight", "ClearHighlight", "EditSelected", "SetState", "SetPartVisible", "Catalog", "Paint", "Erase", "Fill", "Island", "Grow", "Split", "Merge", "Undo", "Redo"};
    // 只有正式零件支持从目录删除。
    if (prefix == "part:") actions.append("Remove");
    auto node = Node(prefix + id, PartTitle(part), PartStatus(part, current), actions);
    node["binding"] = binding; node["partVisible"] = part["visible"].toBool(true);
    // 正式零件叶节点直接承载逐件显隐：对象树勾选与批次三态都以此状态为准。
    // 候选/编辑快照不是当前目录成员，不提供显隐开关；目录过期时后端会拒绝提交，
    // 同样不给出可勾选控件，避免把过期状态伪装成可操作。
    if (prefix == "part:" && current) {
        const bool visible = part["visible"].toBool(true);
        node["kind"] = "part";
        node["isVisible"] = visible;
        node["checkState"] = visible ? 2 : 0;
    }
    return node;
}
QJsonObject PublishedNodes(const QString& module, const QJsonObject& graph, const QString& current, const QJsonObject& ordinals)
{
    static const QMap<QString, QString> producers{{"Crop", "OrthogonalCrop"}, {"Gap", "GapAnalysis"}, {"Part", "part-segmentation"},
        {"Artifact", "artifact-reduction"}, {"Surface", "surface-determination"}, {"Alignment", "metrology-alignment"}, {"Wall", "wall-thickness"}};
    if (module != "Data" && !producers.contains(module)) return {};
    QMap<QString, QJsonObject> all; std::vector<std::pair<qulonglong, QString>> seeds;
    for (const auto value : graph["nodes"].toArray()) {
        const auto node = value.toObject(); const auto ref = node["ref"].toString(); all[ref] = node;
        if (module == "Data" || node["producer"] == producers.value(module)) seeds.emplace_back(node["order"].toString().toULongLong(), ref);
    }
    std::sort(seeds.rbegin(), seeds.rend());
    // 窗口内保留完整父关系；超过上限的来源明确标注为未展开，不制造伪分支。
    QSet<QString> included; QStringList pending; if (all.contains(current)) pending.append(current);
    for (const auto& seed : seeds) pending.append(seed.second);
    for (int i = 0; i < pending.size() && included.size() < 256; ++i) {
        const auto ref = pending[i]; if (included.contains(ref) || !all.contains(ref)) continue;
        included.insert(ref); for (const auto parent : all[ref]["parents"].toArray()) pending.append(parent.toString());
    }
    if (included.isEmpty()) return {};
    QMap<QString, int> children;
    for (const auto& ref : included) children[ref] = 0;
    for (const auto& ref : included) for (const auto parent : all[ref]["parents"].toArray()) if (included.contains(parent.toString())) ++children[parent.toString()];
    std::priority_queue<std::pair<qulonglong, QString>> ready;
    for (auto it = children.cbegin(); it != children.cend(); ++it) if (!it.value()) ready.emplace(all[it.key()]["order"].toString().toULongLong(), it.key());
    QJsonArray rows;
    while (!ready.empty()) {
        const auto ref = ready.top().second; ready.pop(); const auto data = all[ref];
        QString feature = "数据";
        for (auto it = producers.cbegin(); it != producers.cend(); ++it) if (data["producer"] == it.value()) feature = GetModuleText(it.key());
        const auto type = data["type"].toString();
        const QString kind = data["isVolume"].toBool() ? "体数据" : type == "org.mvvcvtk.surface-mesh" ? "表面网格" : type.contains("label", Qt::CaseInsensitive) ? "标签" : type.contains("mask", Qt::CaseInsensitive) ? "掩码" : type.contains("transform", Qt::CaseInsensitive) ? "变换" : "结果记录";
        QJsonArray parents; int omitted = 0;
        for (const auto parent : data["parents"].toArray()) {
            const auto parentRef = parent.toString(); if (!included.contains(parentRef)) { ++omitted; continue; }
            parents.append("published:" + parentRef);
            if (--children[parentRef] == 0) ready.emplace(all[parentRef]["order"].toString().toULongLong(), parentRef);
        }
        QStringList actions{"GraphInfo"}; if (data["isVolume"].toBool()) actions.prepend("UseData");
        actions.append(data["isRetained"].toBool()?"ReleaseResult":"KeepResult");
        actions.append("UnloadResult");
        const QJsonObject target{{"graphRevision", ref}};
        QString generation;
        QStringList generationRefs;
        if (type == QStringLiteral("org.mvvcvtk.surface-mesh")) {
            // 真实图边是 generation -> mesh（generation.inputs 含 mesh）；mesh.parents 不含 generation。
            // 只有唯一 generation 才能把 mesh 与 generation 成对交给“生成 ROI”；多代/无代不加入口。
            for (auto it = all.cbegin(); it != all.cend(); ++it) {
                const auto candidate = it.value();
                if (candidate.value("type").toString()
                    != QStringLiteral("org.mvvcvtk.surface-determination.generation"))
                    continue;
                for (const auto parent : candidate.value("parents").toArray())
                    if (parent.toString() == ref) {
                        if (!generationRefs.contains(it.key())) generationRefs.append(it.key());
                        break;
                    }
            }
        }
        // I-04：产品序号优先显示“表面N”（首次发布顺序，删除不重排/不复用）。
        const auto ordinal=ordinals.value(ref).toInt();
        const auto title=module=="Surface"&&ordinal>0
            &&(type==QStringLiteral("org.mvvcvtk.surface-mesh")
                ||type==QStringLiteral("org.mvvcvtk.surface-determination.generation"))
            ? QStringLiteral("表面%1").arg(ordinal)
            : QString("%1 · %2 #%3").arg(feature, kind, data["order"].toString());
        QJsonObject patches{{"UseData", target}, {"GraphInfo", target}, {"KeepResult",target}, {"ReleaseResult",target}, {"UnloadResult",target}};
        if (type == QStringLiteral("org.mvvcvtk.surface-mesh")) {
            // SEC-214：只有唯一 generation 的历史表面才提供整删入口/patch；
            // 空或歧义时移除通用 Data 卸载，避免落到错误 scope。
            // B：同一唯一 generation 才能与 mesh 成对提供树端“生成 ROI”入口，多代/无代不加入口。
            if (generationRefs.size() == 1) {
                generation = generationRefs.first();
                actions.append("CreateRoiFromSurface");
                patches["CreateRoiFromSurface"] = QJsonObject{{"mesh", ref}, {"generation", generation}};
                patches["UnloadResult"] = QJsonObject{{"graphRevision", ref}, {"isResult", true},
                    {"resultKind", "surface"}, {"generation", generation}};
            } else {
                actions.removeAll("UnloadResult");
                patches.remove("UnloadResult");
            }
        }
        auto row = Node("published:" + ref, title,
            (ref == current ? "当前输入" : data["isVolume"].toBool() ? "可继续处理" : "已发布")
                + (data["isRetained"].toBool()?QString(" · 长期保留"):QString()) + (omitted ? QString(" · %1 个来源未展开").arg(omitted) : QString()),
            actions, patches);
        row["parents"] = parents; row["current"] = ref == current;
        row["description"] = QString("修订 %1；来源 %2；业务 %3 / %4。%5").arg(ref, QString::fromUtf8(QJsonDocument(data["parents"].toArray()).toJson(QJsonDocument::Compact)), data["producer"].toString(), data["operation"].toString(),
            data["isVolume"].toBool() ? "从此数据继续会切换当前输入；长期需要的结果请先保留。" : "连线表示输入依赖；长期需要的结果请先保留。");
        rows.append(row);
    }
    auto group = Node("published-graph", "已发布数据关系", QString("%1 个节点").arg(rows.size()) + (included.size() == 256 ? " · 部分历史未展开" : ""), {}, {}, rows);
    group["defaultExpanded"] = false; return group;
}
}
QString GetRoiOriginText(const QJsonObject& roi,const QJsonObject& revision)
{
    // 只保留可读中文来源说明与派生标记；原始修订/父修订串不进入界面。
    QString text=QStringLiteral("来源：")+GetRoiSourceKindText(roi["sourceKind"].toInt());
    const auto source=roi["sourceRevision"].toString(roi["source"].toString());
    bool hasDerivedInput=false;
    for(const auto value:revision["parents"].toArray()){
        const auto ref=value.toString();
        if(!ref.isEmpty() && ref!=source){hasDerivedInput=true;break;}
    }
    if(revision["producer"]=="Host.Roi" && hasDerivedInput)text+=QStringLiteral(" · 派生");
    return text;
}

QJsonObject GetNodeActionPatch(const QJsonObject& node, const QString& action)
{
    auto patch = node["patches"].toObject().value(action).toObject();
    static const QSet<QString> partTargetActions{"Highlight", "ClearHighlight", "EditSelected",
        "SetState", "SetPartVisible", "Paint", "Erase", "Fill", "Island", "Grow", "Split", "Remove"};
    if (node.contains("binding") && !patch.contains("target") && partTargetActions.contains(action))
        patch["target"] = node["binding"];
    return patch;
}

QJsonArray GetCatalogNodes(const QString& module, const QJsonObject& s, const QJsonObject& input,
    const QStringList& availableActions, const QJsonObject& result, const QJsonObject& publishedGraph,
    const QString& partSearch, const QSet<QString>& retainedParts)
{
    auto actions = availableActions;
    actions.removeAll("UseData"); actions.removeAll("GraphInfo");
    if (module == "Crop") { actions.removeAll("Node"); actions.removeAll("PruneSubtree"); actions.removeAll("PruneDescendants"); actions.removeAll("PruneOutsidePaths"); }
    QJsonArray children;
    QHash<QString,QJsonObject> roiRevisions;
    if(module=="Roi")for(const auto value:publishedGraph["nodes"].toArray()){
        const auto revision=value.toObject();
        roiRevisions.insert(revision["ref"].toString(),revision);
    }
    if(module=="Roi") for(const auto value:s["regions"].toArray()) {
        const auto roi=value.toObject();const auto ref=roi["roi"].toString();
        QJsonObject metadata=roi;metadata.remove("source");
        QStringList regionActions{"Edit","SetMetadata","Copy"};
        QJsonObject patches{{"Edit",QJsonObject{{"roi",ref}}},{"Copy",QJsonObject{{"roi",ref}}},{"SetMetadata",metadata}};
        if(!roi["isArchived"].toBool() && roi["source"]==input["dataRevision"] && availableActions.contains("OpenCrop")) {
            regionActions.append("OpenCrop");patches["OpenCrop"]=QJsonObject{{"roi",ref}};
        }
        const auto revision=roiRevisions.value(ref);
        QString status=roi["isArchived"].toBool()?QStringLiteral("已归档"):QStringLiteral("已保存，可用于分析");
        status+=QStringLiteral(" · ")+GetRoiOriginText(roi,revision);
        auto node=Node("roi:"+ref,roi["name"].toString(),status,regionActions,patches);
        node["tooltip"]=revision["isRetained"].toBool()?status+QStringLiteral("\n长期保留"):status;
        children.append(node);
    }
    if (input["available"].toBool()) children.append(Node("input:" + input["dataRevision"].toString(), input["datasetId"].toString("当前体数据"), "当前输入",
        module == "Data" ? QStringList{"Descriptor", "ExportData", "ExportSlices", "CreateMask", "Select"} : actions,
        module == "Data" ? QJsonObject{{"Select", QJsonObject{{"revision", input["dataRevision"]}, {"expectedBindingRevision", "current"}}}} : QJsonObject{},
        module == "Data" ? QJsonArray{Node("input-dims", "体素尺寸", Values(input["dims"])), Node("input-spacing", "体素间距（RAS）", Values(input["spacingRAS"])),
            Node("input-origin", "原点（RAS）", Values(input["originRAS"])), Node("input-range", "灰度范围", Values(input["scalarRange"])), Node("input-file", "输入文件", input["uri"].toString())} : QJsonArray{}));
    if (module == "View") for (const auto v : s["views"].toArray()) {
        const auto view = v.toObject(); const auto id = view["viewId"].toString();
        children.append(Node("view:" + id, view["name"].toString(id), view["isCurrent"].toBool() ? "已显示" : "等待绘制",
            {"Set", "Visibility", "Reset", "Cursor", "State"}, {{"Set", QJsonObject{{"viewId", id}}}, {"Visibility", QJsonObject{{"viewScope", id}}}, {"Reset", QJsonObject{{"viewId", id}}}}));
    }
    if (module == "Crop") {
        children.append(Node("crop-tools", "裁剪工具", s["isActive"].toBool() ? "编辑中" : "未启用",
            {"Box", "Plane", "Sphere", "Cylinder", "KeepInside", "RemoveInside", "PositionOnly", "Mode", "Exit"}));
        QJsonArray documents;
        for(const auto value:s["documents"].toArray()) {
            const auto id=value.toString();
            documents.append(Node("crop-document:"+id,"裁剪文档 "+id,id==s["documentId"].toString()?"当前文档":"可切换",
                {"ActivateDocument"},{{"ActivateDocument",QJsonObject{{"documentId",id}}}}));
        }
        children.append(Node("crop-documents","裁剪文档",QString::number(documents.size()),{"CreateDocument","CloseDocument"},{},documents));
        QJsonArray history;const auto prefix="crop-history:"+s["documentId"].toString()+":";
        // 结果记录归属于产生它的裁切节点：有已发布结果的节点是已裁切节点，
        // 其余是预览节点。节点显示名只用业务序号，不暴露内部节点/修订号。
        QSet<QString> publishedNodes;
        for(const auto value:s["results"].toArray())publishedNodes.insert(value.toObject()["node"].toString());
        for(const auto value:s["catalogResults"].toArray())publishedNodes.insert(value.toObject()["node"].toString());
        QSet<QString> appliedPath;
        for(const auto value:s["appliedPath"].toArray())appliedPath.insert(value.toString());
        const auto appliedHead=s["appliedHead"].toString();
        QString rootId;
        QHash<QString,QString> parentById;
        QHash<QString,int> previewOrdinals;
        int previewOrdinal=0;
        for(const auto value:s["nodes"].toArray()) {
            const auto item=value.toObject();const auto id=item["nodeId"].toString();
            const auto parent=item["parentNodeId"].toString();
            parentById.insert(id,parent);
            if(parent=="0"){rootId=id;continue;}
            if(!publishedNodes.contains(id))previewOrdinals.insert(id,++previewOrdinal);
        }
        // 后端未提供 appliedPath 时在目录页内回溯当前节点的祖先链作近似。
        QSet<QString> pathFallback;
        for(QString walk=appliedHead;!walk.isEmpty()&&walk!="0";){
            if(pathFallback.contains(walk))break;
            pathFallback.insert(walk);
            walk=parentById.value(walk);
        }
        for(const auto value:s["nodes"].toArray()) {
            const auto item=value.toObject();const auto id=item["nodeId"].toString();const auto parent=item["parentNodeId"].toString();
            const bool root=parent=="0",current=id==appliedHead;
            const bool onPath=appliedPath.isEmpty()?pathFallback.contains(id):appliedPath.contains(id);
            const bool visible=root?!appliedHead.isEmpty()&&appliedHead!="0"&&appliedHead!=rootId:onPath;
            QStringList nodeActions{"Node","BuildResult","PruneDescendants","PruneOutsidePaths","Visibility"};
            if(!root)nodeActions.append("PruneSubtree");
            QJsonObject patches;
            for(const auto& action:nodeActions)patches[action]=QJsonObject{{"nodeId",id}};
            patches["Visibility"]=QJsonObject{{"nodeId",id},{"parentNodeId",parent},{"documentId",s["documentId"]}};
            const auto displayName=root?QStringLiteral("原始体数据")
                :previewOrdinals.contains(id)?QStringLiteral("裁切预览 %1").arg(previewOrdinals.value(id))
                :QStringLiteral("已裁切节点");
            const auto status=root?(visible?QStringLiteral("已叠加裁切预览"):QStringLiteral("尚未裁切"))
                :current?QStringLiteral("当前预览")
                :visible?QStringLiteral("已叠加在当前预览中")
                :QStringLiteral("未叠加的分支预览");
            auto node=Node(prefix+id,displayName,status,nodeActions,patches);
            node["parents"]=root?QJsonArray{}:QJsonArray{prefix+parent};node["current"]=current;
            node["pending"]=current&&id!=s["renderedHead"].toString();
            node["nodeId"]=id;node["parentNodeId"]=parent;node["displayName"]=displayName;
            node["isVisible"]=visible;node["checkState"]=visible?2:0;
            node["description"]="节点和父关系保持不变；从该节点继续裁切会形成独立分支。";
            history.append(node);
        }
        if(!history.isEmpty())children.append(Node("crop-history","裁剪历史",s["nextPageAfter"].toString()!="0"?"部分历史，后续可翻页":"当前页",
            {"Previous","Next","ResetPreview","FinishEditing","BuildResult","SaveRoi","FirstHistoryPage","NextHistoryPage"},{},history));
        for (const auto value : s["catalogResults"].toArray()) {
            const auto result = value.toObject();
            const auto ref = result["output"].toString();
            const bool selected = result["isInputSource"].toBool();
            QStringList actions{"ViewOutput","SelectOutput","Visibility"};
            QJsonObject patches{{"ViewOutput",QJsonObject{{"revision",ref}}},{"SelectOutput",QJsonObject{{"revision",ref}}},
                {"Visibility",QJsonObject{{"revision",ref},{"fallbackRevision",result["source"]},
                    {"node",result["node"]},{"documentId",result["documentId"]}}}};
            if (result["canSetInputSource"].toBool()) {
                const bool pinned = result["isPinnedInput"].toBool();
                const auto action = pinned ? QStringLiteral("ResetInputSource") : QStringLiteral("SetInputSource");
                actions.append(action);
                QJsonObject patch{{"documentId",result["documentId"]}};
                if (!pinned) patch["revision"] = ref;
                patches[action] = patch;
            }
            if (result["documentId"] == s["documentId"]) actions.append("RestoreSource");
            auto title = result["title"].toString();
            if (selected) title += QStringLiteral(" · 裁切输入源");
            auto node = Node("crop-output:"+ref,title,selected?"裁切输入源":s["viewedOutput"]==ref?"正在读取此记录与统计":"历史已发布",actions,patches);
            node["parentOutput"] = result["parentOutput"];
            node["node"] = result["node"];
            node["sourceRevision"] = result["source"];
            children.append(node);
        }
    }
    if (module == "Part") {
        const bool current = s["hasCurrentParts"].toBool();
        QMap<QString, QJsonArray> parents;
        QMap<QString, QStringList> kinds;
        auto bindingId = [](const QJsonValue& value) { return "part:" + QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact)); };
        for (const auto value : s["relations"].toArray()) {
            const auto relation = value.toObject(); const auto from = bindingId(relation["previous"]), to = bindingId(relation["current"]);
            if (!parents[to].contains(from)) parents[to].append(from);
            if (!kinds[to].contains(relation["kind"].toString())) kinds[to].append(relation["kind"].toString());
        }
        struct CatalogPart {
            QJsonObject value;
            QString key;
            double volume;
            qulonglong voxels;
            bool emitNode = false;
            bool batched = false;
        };
        const auto parts = s["parts"].toArray();
        std::vector<CatalogPart> partValues;
        partValues.reserve(parts.size());
        for (const auto value : parts) {
            const auto part = value.toObject();
            partValues.push_back({part, GetPartStableKey(part["binding"].toObject()),
                part["volumeMM3"].toDouble(), part["voxelCount"].toString().toULongLong()});
        }
        // 目录严格按体素数从大到小；体素相等时再用体积兜底，保证 >100 件时
        // 截取的是体素数最大的前 100 个，而不是体积最大的。
        std::stable_sort(partValues.begin(), partValues.end(), [](const CatalogPart& a, const CatalogPart& b) {
            return a.voxels != b.voxels ? a.voxels > b.voxels : a.volume > b.volume;
        });
        const auto listLimit = s["partListLimit"];
        bool stringLimitOk = false;
        const int stringLimit = listLimit.toString().toInt(&stringLimitOk);
        const int limit = std::max(1, stringLimitOk ? stringLimit : listLimit.toInt(100));
        auto retained = retainedParts;
        QSet<QString> editingKeys;
        for (const auto value : s["editingParts"].toArray()) {
            const auto key = GetPartStableKey(value.toObject()["binding"].toObject());
            editingKeys.insert(key);
            retained.insert(key);
        }
        QHash<QString, int> partByKey;
        partByKey.reserve(parts.size());
        int admitted = 0;
        int omitted = 0;
        for (int index = 0; index < parts.size(); ++index) {
            auto& part = partValues[index];
            partByKey.insert(part.key, index);
            const bool matches = partSearch.isEmpty()
                || PartTitle(part.value).contains(partSearch, Qt::CaseInsensitive)
                || PartStatus(part.value, current).contains(partSearch, Qt::CaseInsensitive);
            const bool withinLimit = matches && admitted < limit;
            if (withinLimit) ++admitted;
            part.emitNode = parts.size() <= limit || withinLimit
                || retained.contains(part.key) || part.value["selected"].toBool();
            if (matches && !part.emitNode) ++omitted;
        }
        const auto makePartNode = [&](const QJsonObject& part) {
            auto node = PartNode(part, current);
            const auto id = node["id"].toString();
            node["parents"] = parents.value(id);
            node["current"] = part["selected"].toBool();
            if (!kinds.value(id).isEmpty()) node["description"] = "与上一版零件目录的关系：" + kinds.value(id).join("、") + "。当前零件可执行节点菜单中的业务操作。";
            // 唯一真实零件节点直接承载高亮与编辑对象状态，不再复制投影目录。
            node["isHighlighted"] = current && part["selected"].toBool();
            const auto key = GetPartStableKey(part["binding"].toObject());
            node["isEditingTarget"] = editingKeys.contains(key);
            if (node["isEditingTarget"].toBool()) {
                const auto status = node["status"].toString();
                if (!status.contains(QStringLiteral("编辑对象")))
                    node["status"] = status.isEmpty() ? QStringLiteral("编辑对象")
                        : status + QStringLiteral(" · 编辑对象");
            }
            return node;
        };
        struct BatchStats {
            int count = 0;
            int visible = 0;
            int selected = 0;
            double volume = 0;
            QMap<QString, int> lineage;
            void Add(const CatalogPart& part)
            {
                ++count;
                visible += part.value["visible"].toBool(true);
                selected += part.value["selected"].toBool();
                volume += part.volume;
            }
            void Apply(QJsonObject& node, const QString& title, const QString& source) const
            {
                node["kind"] = "part-batch";
                node["childCount"] = count;
                node["isVisible"] = visible == count;
                node["checkState"] = visible == 0 ? 0 : visible == count ? 2 : 1;
                // 来源只显示可读数据集名；为空时整行省略，不拼接原始修订号。
                auto tooltip = QString("批次：%1").arg(title);
                if (!source.isEmpty()) tooltip += QString("\n来源：%1").arg(source);
                tooltip += QString("\n件数：%1\n总体积：%2 mm³\n可见：%3 / %4\n高亮：%5")
                    .arg(count).arg(volume, 0, 'f', 2).arg(visible).arg(count).arg(selected);
                if (!lineage.isEmpty()) {
                    QStringList relationText;
                    for (auto it = lineage.cbegin(); it != lineage.cend(); ++it)
                        relationText.append(QString("%1 %2").arg(it.key()).arg(it.value()));
                    tooltip += QString("\n上版来源：%1").arg(relationText.join("、"));
                }
                node["tooltip"] = tooltip;
            }
        };
        QJsonArray batchGroups;
        std::vector<QJsonObject> batchValues;
        for (const auto value : s["batches"].toArray()) batchValues.push_back(value.toObject());
        // 序号按数值排序；同序号不同模式用 kind、id 兜底，刷新之间顺序稳定。
        std::sort(batchValues.begin(), batchValues.end(), [](const QJsonObject& a, const QJsonObject& b) {
            const int as = a["sequence"].toInt(), bs = b["sequence"].toInt();
            if (as != bs) return as < bs;
            if (a["kind"].toString() != b["kind"].toString()) return a["kind"].toString() < b["kind"].toString();
            return a["id"].toString() < b["id"].toString(); });
        const auto source = s["source"].toString();
        // 批次 tooltip 只显示可读数据集名，不拼接原始修订号。
        const auto sourceLabel = input["datasetId"].toString();
        for (const auto& batch : batchValues) {
            if (batch["source"].toString() != source) continue;
            if (batch["setHigh"].toString() != s["setHigh"].toString() || batch["setLow"].toString() != s["setLow"].toString()) continue;
            QJsonArray members;
            BatchStats stats;
            for (const auto value : batch["members"].toArray()) {
                const auto found = partByKey.constFind(value.toString());
                if (found == partByKey.constEnd()) continue;
                auto& part = partValues[*found];
                if (part.batched) continue;
                part.batched = true;
                stats.Add(part);
                // 上版来源/血缘摘要留在批次 tooltip，不再平铺来源副本节点。
                if (const auto relationKinds = kinds.constFind(bindingId(part.value["binding"]));
                    relationKinds != kinds.constEnd()) {
                    for (const auto& kind : *relationKinds) ++stats.lineage[kind];
                }
                if (part.emitNode) members.append(makePartNode(part.value));
            }
            if (!stats.count) continue;
            const auto countText = QString("%1 件").arg(stats.count);
            // 左列只用可读批次名，件数只出现在右侧 status 列，避免同一行展示两次。
            auto node = Node("part-batch:" + batch["id"].toString(),
                batch["name"].toString(), countText, {"RenameBatch", "SetBatchVisible"},
                {{"RenameBatch", QJsonObject{{"batchId", batch["id"]}}},
                    {"SetBatchVisible", QJsonObject{{"batchId", batch["id"]}}}}, members);
            stats.Apply(node, batch["name"].toString(), sourceLabel);
            node["batchId"] = batch["id"];
            node["batchName"] = batch["name"];
            batchGroups.append(node);
        }
        QJsonArray unbatched;
        BatchStats unbatchedStats;
        for (const auto& part : partValues) {
            if (part.batched) continue;
            unbatchedStats.Add(part);
            if (const auto relationKinds = kinds.constFind(bindingId(part.value["binding"]));
                relationKinds != kinds.constEnd()) {
                for (const auto& kind : *relationKinds) ++unbatchedStats.lineage[kind];
            }
            if (part.emitNode) unbatched.append(makePartNode(part.value));
        }
        if (unbatchedStats.count) {
            auto node = Node("parts-unbatched", QString("其他零件 · %1 件").arg(unbatchedStats.count),
                QString("%1 件 · 未分批").arg(unbatchedStats.count), {"SetBatchVisible"},
                {{"SetBatchVisible", QJsonObject{{"batchId", "parts-unbatched"}}}}, unbatched);
            unbatchedStats.Apply(node, "其他零件", sourceLabel);
            batchGroups.append(node);
        }
        if (omitted > 0) {
            auto more = Node("parts-show-more", QString("显示更多（+100） · 其余 %1 个").arg(omitted),
                "按体素数从大到小", {"ShowMoreParts"});
            more["module"]="Part";
            batchGroups.append(more);
        }
        if (s["hasPreview"].toBool()) {
            QJsonArray candidates;
            const QJsonObject patches{{"Commit", QJsonObject{{"previewId", s["previewId"]}}}, {"Discard", QJsonObject{{"previewId", s["previewId"]}}}};
            const auto append = [&](const QJsonArray& values, bool removed) {
                for (const auto value : values) {
                    const auto part = value.toObject();
                    auto node = PartNode(part, true, "candidate-part:" + s["previewId"].toString() + ":");
                    node.remove("binding"); node["candidateBinding"] = part["binding"];
                    node["actions"] = QJsonArray{"Commit", "Discard"}; node["patches"] = patches;
                    node["status"] = removed ? QString("将移除") : QString("候选 · %1 体素").arg(part["voxelCount"].toString());
                    node["pending"] = true;
                    node["description"] = "候选尚未替换正式结果；确认或丢弃作用于这一次完整编辑。";
                    candidates.append(node);
                }
            };
            append(s["previewChanges"].toObject()["changed"].toArray(), false);
            append(s["previewChanges"].toObject()["removed"].toArray(), true);
            children.append(Node("edit-preview:" + s["previewId"].toString(),
                QString("编辑候选 · 影响 %1 件 / 结果共 %2 件").arg(candidates.size()).arg(s["candidatePartCount"].toString()),
                "待确认", {"Commit", "Discard"}, patches, candidates));
        }
        // 批次、其他零件和“显示更多”直接挂在“零件分割”一级节点下，
        // 不再经过“全部零件 · N”中间层。逐件来源/血缘保留在各批次 tooltip。
        for (const auto& group : batchGroups) children.append(group);
    }
    if (module == "Artifact") {
        if (s["hasCandidate"].toBool()) children.append(Node("artifact-candidate:" + s["requestId"].toString(), "校正候选", s["isCandidateCurrent"].toBool() ? "待发布" : "源输入已变化", {"Commit", "Discard"}, {{"Commit", QJsonObject{{"requestId", s["requestId"]}}}}, Quality(s["quality"].toObject())));
        if (!Ref(s["output"]).isEmpty()) children.append(Node("artifact-output:" + Ref(s["output"]), "校正体数据", s["isOutputCurrent"].toBool() ? "当前输入" : s["canSelectOutput"].toBool() ? "已发布" : "源输入已变化", {"SelectOutput", "RestoreSource"}));
    }
    if (module == "Surface") {
        // 每个正式代走同一个节点模板；数据图中的辅助 mesh 不参与 surfaceResults。
        for (const auto& value : s["surfaceResults"].toArray()) {
            const auto result = value.toObject();
            const auto mesh = result["mesh"].toString();
            const auto generation = result["generation"].toString();
            const auto treeRef = result["treeRef"].toString();
            if (mesh.isEmpty() || generation.isEmpty() || treeRef.isEmpty()) continue;
            const auto ordinal = result["ordinal"].toInt();
            const auto title = ordinal > 0 ? QStringLiteral("表面%1").arg(ordinal)
                : QStringLiteral("正式表面网格");
            const QStringList surfaceActions{"Visibility", "SurfaceProperties", "SamplePoints",
                "OpenAlignment", "CopyIsoToDisplay", "CopyIsoToGap", "CopyIsoToPart",
                "CreateRoiFromSurface", "UnloadResult"};
            const QJsonObject target{{"generation", generation}};
            QJsonObject patches;
            for (const auto& action : surfaceActions) patches[action] = target;
            patches["CreateRoiFromSurface"] = QJsonObject{{"mesh", mesh}, {"generation", generation}};
            patches["UnloadResult"] = QJsonObject{{"graphRevision", mesh}, {"isResult", true},
                {"resultKind", "surface"}, {"generation", generation}};
            auto node = Node("surface:" + treeRef, title,
                result["isStale"].toBool() ? "旧来源的正式网格"
                : result["hasMeasurement"].toBool() ? "测量表面" : "测量资格不足",
                surfaceActions, patches);
            node["surfaceOrdinal"] = ordinal;
            node["mesh"] = mesh;
            node["isVisible"] = result["isVisible"];
            children.append(node);
        }
    }
    if (module == "Surface" && s["hasIso"].toBool()) children.append(Node("surface-iso", "材料阈值 · " + QString::number(s["isoEstimate"].toObject()["iso"].toDouble()), "当前结果", {"GlobalAutomatic", "CopyIsoToDisplay", "CopyIsoToGap", "CopyIsoToPart"},
        {{"GlobalAutomatic", QJsonObject{{"initialIsoValue", s["isoEstimate"].toObject()["iso"]},
             {"materialRange", QJsonArray{s["isoEstimate"].toObject()["background"], s["isoEstimate"].toObject()["material"]}}}}}));
    if (module == "Alignment") {
        QJsonArray details;
        if (result["result"] == s["lastResult"]) for (const auto value : result["residuals"].toArray()) { const auto residual = value.toObject();
            if (details.size() >= 128) break;
            details.append(Node("residual:" + Ref(s["lastResult"]) + ":" + residual["id"].toString(), "约束 " + residual["id"].toString(), QString("残差 %1 / 容差 %2").arg(residual["value"].toDouble(), 0, 'g', 6).arg(residual["tolerance"].toDouble(), 0, 'g', 6)));
        }
        if (s["hasReference"].toBool()) children.append(Node("alignment-reference:" + Ref(s["nominal"]), "名义参考", s["isReferenceCurrent"].toBool() ? "当前输入" : "已过期", {"ImportReference", "SaveRecipe", "Restore"}));
        if (s["hasRecipe"].toBool()) children.append(Node("alignment-recipe:" + Ref(s["savedRecipe"]), "对齐方案", s["isReferenceCurrent"].toBool() ? "已保存" : "源输入已变化", {"Start", "SaveRecipe", "Restore", "Cancel"}));
        if (s["hasResult"].toBool()) children.append(Node("alignment-result:" + Ref(s["lastResult"]), "对齐结果", !s["isResultCurrent"].toBool() ? "已过期" : s["isApplied"].toBool() ? "已应用" : "待应用",
            {"Result", "InspectSection", "InspectGeometry", "EvaluateSurface", "ApplyModelPose", "SetSceneDisplay", "SetDeviationDisplay", "ExportReport", "Activate", "Deactivate", "ExportArchive", "Visibility"},
            {{"Result", QJsonObject{{"result", s["lastResult"]}}}, {"Activate", QJsonObject{{"result", s["lastResult"]}}}, {"ExportArchive", QJsonObject{{"result", s["lastResult"]}}},
             {"InspectSection", QJsonObject{{"result", s["lastResult"]}}}, {"InspectGeometry", QJsonObject{{"result", s["lastResult"]}}},
             {"EvaluateSurface", QJsonObject{{"result", s["lastResult"]}}}, {"ApplyModelPose", QJsonObject{{"result", s["lastResult"]}}}}, details));
    }
    if (module == "Gap" && s["hasResult"].toBool()) {
        const auto gapResultRef = Ref(s["resultSet"]);
        const bool isCurrentGap = s["isCurrent"].toBool();
        // 只有当前结果才提供整组显隐动作与勾选框；历史结果若带 Visibility 会误控当前叠加层。
        QStringList gapActions{"Overlay", "SetDisplay", "Exit", "Start", "Clear"};
        if (isCurrentGap) gapActions.prepend("Visibility");
        auto gapNode = Node("gap-result:" + gapResultRef, s["gapBatchName"].toString().isEmpty()?QString("孔隙分析结果"):s["gapBatchName"].toString(), isCurrentGap ? s["porosityAvailable"].toBool()?"孔隙率 " + QString::number(s["porosityRatio"].toDouble()*100., 'g', 5) + "%":"孔隙率 —（当前支撑不能形成分母）" : "已过期", gapActions,
            {{"Clear", QJsonObject{{"result", gapResultRef}}}},
            {Node("gap-volume", "孔隙体积（mm³）", QString::number(s["voidVolumeMM3"].toDouble(), 'g', 7)), Node("gap-object-volume", "对象体积（mm³）", QString::number(s["objectVolumeMM3"].toDouble(), 'g', 7)), Node("gap-voxels", "孔隙体素", s["voidVoxels"].toString())});
        // 勾选与右键显隐读取叠加层实际可见状态；隐藏不会偷偷在切页时重开。
        if (isCurrentGap) gapNode["isVisible"] = s["isOverlayVisible"].toBool();
        gapNode["isViewActive"] = s["isViewActive"].toBool();
        children.append(gapNode);
    }
    if (module == "Wall" && !s["activeResult"].toString().isEmpty()) {
        const auto ref = s["activeResult"].toString();
        const QJsonObject patch{{"result", ref}};
        const auto order = s["activeResultOrder"].toString();
        const auto label = order.isEmpty() ? QString() : QStringLiteral("#") + order;
        const auto spacing = s["activeSampleSpacing"];
        const auto identity = spacing.isDouble() && !label.isEmpty()
            ? QStringLiteral("%1 · %2 %3").arg(label, QString::number(spacing.toDouble(), 'g', 12),
                s["activeSampleUnit"].toString()) : label;
        QJsonArray details;
        if (s["viewedResult"] == ref) {
            const auto value = [&](const char* key) {
                return s[key].isDouble() ? QString::number(s[key].toDouble(), 'g', 7) : QStringLiteral("无有效值");
            };
            details = {Node("wall-valid", "有效采样", s["validCount"].toString() + " / " + s["sampleCount"].toString()),
                Node("wall-coverage", "覆盖率", QString::number(s["coverage"].toDouble() * 100., 'f', 1) + "%"),
                Node("wall-minimum", "最小壁厚", value("minimum")), Node("wall-maximum", "最大壁厚", value("maximum")),
                Node("wall-mean", "平均壁厚", value("mean"))};
        }
        auto node = Node("wall-result:" + ref, identity.isEmpty() ? QStringLiteral("壁厚结果")
                : QStringLiteral("壁厚结果 ") + identity,
            s["activeResultIsCurrent"].toBool() ? "当前结果" : "已过期",
            {"Result", "SetEvaluation", "SetDisplay", "SetActive", "SelectSample", "Clear"},
            {{"Result", patch}, {"SetActive", patch}}, details);
        node["wallPublication"] = identity;
        children.append(node);
    }
    if (module == "Rotation") children.append(Node("rotation", "模型变换", "可撤销 " + s["undoCount"].toString("0") + " 次", {"Rotate", "Undo", "SetEnabled", "Cancel"}));
    if (s["isBusy"].toBool()) children.append(Node("running", "正在处理", s.contains("progress") ? QString::number(s["progress"].toDouble()*100., 'f', 0) + "%" : "等待结果", {"Stop", "Cancel", "Exit"}));
    if (module == "Data") {
        for (const auto value : s["labels"].toArray()) { const auto label = value.toObject(); children.append(Node("label:" + Ref(label["revision"]), "标签 · " + label["id"].toString(), label["source"] == input["dataRevision"] ? "当前标签" : "旧输入标签", {"ReadLabelRegion", "LabelDescriptors"}, {{"ReadLabelRegion", QJsonObject{{"id", label["id"]}, {"revision", label["revision"]}}}})); }
        if (!Ref(result["mask"]).isEmpty() && result["source"] == input["dataRevision"]) children.append(Node("mask:" + Ref(result["mask"]), "测试掩码", "已发布", {"CreateMask"}));
    }
    const auto published = actions.isEmpty() ? QJsonObject() : PublishedNodes(module, publishedGraph, input["dataRevision"].toString(), s["surfaceOrdinals"].toObject());
    if (!published.isEmpty()) children.append(published);
    return {Node("root", GetModuleText(module), actions.isEmpty() ? "当前构建未启用" : input["available"].toBool() ? "结果目录" : "等待输入", actions, {}, children)};
}
}
