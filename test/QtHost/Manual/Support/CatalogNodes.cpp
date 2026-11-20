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
QJsonObject PartNode(const QJsonObject& part, bool current, const QString& prefix = "part:")
{
    const auto binding = part["binding"].toObject();
    const auto id = QString::fromUtf8(QJsonDocument(binding).toJson(QJsonDocument::Compact));
    QJsonObject patches;
    QStringList actions{"Highlight", "ClearHighlight", "EditSelected", "SetState", "SetPartVisible", "Catalog", "Paint", "Erase", "Fill", "Island", "Grow", "Split", "Merge", "Undo", "Redo"};
    const QStringList targeted{"Highlight", "ClearHighlight", "EditSelected", "SetState", "SetPartVisible", "Paint", "Erase", "Fill", "Island", "Grow", "Split"};
    for (const auto& action : targeted) patches[action] = QJsonObject{{"target", binding}};
    // 只有正式零件支持从目录删除；高亮/编辑目标/候选节点不提供删除入口。
    if (prefix == "part:") {
        actions.append("Remove");
        patches["Remove"] = QJsonObject{{"target", binding}};
    }
    const auto name = part["name"].toString().isEmpty() ? "零件 " + part["labelId"].toString() : part["name"].toString();
    const auto volume=part["volumeMM3"].toDouble();
    const auto measure=volume>0.0?QString("%1 mm³").arg(volume,0,'f',2):part["voxelCount"].toString()+" 体素";
    auto node = Node(prefix + id, name,
        current ? (part["selected"].toBool() ? "视图中高亮" : measure) : "已过期", actions, patches);
    node["binding"] = binding; node["partVisible"] = part["visible"].toBool(true); return node;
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
    const auto source=roi["sourceRevision"].toString(roi["source"].toString());
    const auto kind=GetRoiSourceKindText(roi["sourceKind"].toInt());
    QString text=QStringLiteral("来源：")+kind;
    if(!source.isEmpty())text+=QStringLiteral(" ")+source;
    if(revision["producer"]=="Host.Roi"){
        QStringList inputs;
        for(const auto value:revision["parents"].toArray()){
            const auto ref=value.toString();
            if(!ref.isEmpty() && ref!=source)inputs.append(ref);
        }
        if(!inputs.isEmpty())text+=QStringLiteral(" · 派生输入：")+inputs.join(QStringLiteral("、"));
    }
    return text;
}

QJsonArray GetCatalogNodes(const QString& module, const QJsonObject& s, const QJsonObject& input,
    const QStringList& availableActions, const QJsonObject& result, const QJsonObject& publishedGraph)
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
        // 结果记录归属于产生它的裁切节点：有已发布结果的节点是确认节点，
        // 当前节点尚无结果时是预览节点。两者用文本/状态区分，不新增节点类型。
        QSet<QString> publishedNodes;
        for(const auto value:s["results"].toArray())publishedNodes.insert(value.toObject()["node"].toString());
        for(const auto value:s["nodes"].toArray()) {
            const auto item=value.toObject();const auto id=item["nodeId"].toString();const auto parent=item["parentNodeId"].toString();
            const bool root=parent=="0",current=id==s["appliedHead"].toString();
            const bool confirmed=!root&&publishedNodes.contains(id);
            QStringList nodeActions{"Node","BuildResult","PruneDescendants","PruneOutsidePaths"};
            if(!root)nodeActions.append("PruneSubtree");
            QJsonObject patches;for(const auto& action:nodeActions)patches[action]=QJsonObject{{"nodeId",id}};
            const auto title=root?QString("原始状态")
                :confirmed?QString("确认节点 ")+id:current?QString("预览节点 ")+id:QString("裁剪节点 ")+id;
            const auto status=root?(current?QString("当前节点"):QString("原始状态"))
                :confirmed?QString("确认节点 · 已发布"):current?QString("预览节点 · 未确认"):QString("历史分支");
            auto node=Node(prefix+id,title,status,nodeActions,patches);
            node["parents"]=root?QJsonArray{}:QJsonArray{prefix+parent};node["current"]=current;
            node["pending"]=current&&id!=s["renderedHead"].toString();
            node["description"]="节点和父关系保持不变；从历史节点继续编辑会形成独立分支。";
            history.append(node);
        }
        if(!history.isEmpty())children.append(Node("crop-history","裁剪历史",s["nextPageAfter"].toString()!="0"?"部分历史，后续可翻页":"当前页",
            {"Previous","Next","ResetPreview","FinishEditing","BuildResult","SaveRoi","FirstHistoryPage","NextHistoryPage"},{},history));
        for (const auto value : s["catalogResults"].toArray()) {
            const auto result = value.toObject();
            const auto ref = result["output"].toString();
            const bool selected = result["isInputSource"].toBool();
            QStringList actions{"ViewOutput","SelectOutput"};
            QJsonObject patches{{"ViewOutput",QJsonObject{{"revision",ref}}},{"SelectOutput",QJsonObject{{"revision",ref}}}};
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
            children.append(node);
        }
    }
    if (module == "Part") {
        const bool current = s["hasCurrentParts"].toBool();
        QJsonArray highlighted, editing;
        if (current) {
            for (const auto value : s["parts"].toArray()) if (value.toObject()["selected"].toBool())
                highlighted.append(PartNode(value.toObject(), true, "highlight-part:"));
            for (const auto value : s["editingParts"].toArray())
                editing.append(PartNode(value.toObject(), true, "editing-part:"));
        }
        children.append(Node("part-highlights", QString("高亮零件 · %1").arg(highlighted.size()),
            highlighted.isEmpty() ? "当前没有高亮" : s["isOverlayVisible"].toBool() ? "视图中高亮" : "预览已关闭", {}, {}, highlighted));
        auto editGroup = Node("part-edit-targets", QString("编辑对象 · %1").arg(editing.size()),
            editing.isEmpty() ? "尚无当前目标" : s["editingStatus"].toString(), {}, {}, editing);
        editGroup["description"] = "这里保留已进入编辑或已接纳操作的实际对象，与临时选中、高亮状态分别显示。";
        children.append(editGroup);
        QMap<QString, QJsonObject> previous;
        QMap<QString, QJsonArray> parents;
        QMap<QString, QStringList> kinds;
        auto bindingId = [](const QJsonValue& value) { return "part:" + QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact)); };
        for (const auto value : s["relations"].toArray()) {
            const auto relation = value.toObject(); const auto from = bindingId(relation["previous"]), to = bindingId(relation["current"]);
            if (!parents[to].contains(from)) parents[to].append(from);
            if (!kinds[to].contains(relation["kind"].toString())) kinds[to].append(relation["kind"].toString());
            auto node = Node(from, "上版零件 · " + relation["previous"].toObject()["objectLow"].toString(), "来源记录");
            node["parents"] = QJsonArray{};
            node["description"] = "上一版目录的来源零件，仅展示真实拆分、合并或延续关系；历史来源不支持单独恢复或编辑。";
            previous[from] = node;
        }
        std::vector<QJsonObject> partValues;
        for(const auto& value:s["parts"].toArray())partValues.push_back(value.toObject());
        std::sort(partValues.begin(),partValues.end(),[](const QJsonObject& a,const QJsonObject& b){
            const double av=a["volumeMM3"].toDouble(),bv=b["volumeMM3"].toDouble();
            if(av!=bv)return av>bv;
            return a["voxelCount"].toString().toULongLong()>b["voxelCount"].toString().toULongLong();});
        const int limit=std::max(1,s["partListLimit"].toInt(100));
        QMap<QString, QJsonObject> partByKey;
        for (const auto& part : partValues) partByKey[GetPartStableKey(part["binding"].toObject())] = part;
        QSet<QString> used;
        int emitted = 0;
        // 每个批次只显示当前目录中仍存在的成员；全部消失的批次自动不显示。
        const auto makePartNode = [&](const QJsonObject& p, const QString& key) {
            auto node = PartNode(p, s["hasCurrentParts"].toBool()); const auto id = node["id"].toString();
            node["parents"] = parents.value(id); node["current"] = p["selected"].toBool();
            if (emitted >= limit) node["deferred"] = true;
            ++emitted; used.insert(key);
            if (!kinds.value(id).isEmpty()) node["description"] = "与上一版零件目录的关系：" + kinds.value(id).join("、") + "。当前零件可执行节点菜单中的业务操作。";
            return node;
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
        for (const auto& batch : batchValues) {
            if (batch["source"].toString() != source) continue;
            if (batch["setHigh"].toString() != s["setHigh"].toString() || batch["setLow"].toString() != s["setLow"].toString()) continue;
            QJsonArray members; double volume = 0.0; bool anyVisible = false, allVisible = true; int selected = 0;
            for (const auto value : batch["members"].toArray()) {
                const auto key = value.toString();
                const auto found = partByKey.constFind(key);
                if (found == partByKey.constEnd() || used.contains(key)) continue;
                const auto part = *found;
                members.append(makePartNode(part, key));
                volume += part["volumeMM3"].toDouble();
                const bool visible = part["visible"].toBool(true);
                anyVisible = anyVisible || visible; allVisible = allVisible && visible;
                if (part["selected"].toBool()) ++selected;
            }
            if (members.isEmpty()) continue;
            auto node = Node("part-batch:" + batch["id"].toString(),
                batch["name"].toString() + QString(" · %1 件").arg(members.size()),
                QString("%1 件").arg(members.size()), {"RenameBatch","SetBatchVisible"},
                QJsonObject{{"RenameBatch", QJsonObject{{"batchId", batch["id"]}}},
                    {"SetBatchVisible", QJsonObject{{"batchId", batch["id"]}}}}, members);
            node["kind"] = "part-batch"; node["batchId"] = batch["id"]; node["childCount"] = members.size();
            node["batchName"] = batch["name"];
            node["isVisible"] = anyVisible && allVisible;
            // 勾选三态：全显示/部分显示/全隐藏，供批次眼与子项真实一致。
            node["checkState"] = allVisible ? 2 : anyVisible ? 1 : 0;
            node["tooltip"] = QString("批次：%1\n来源：%2\n件数：%3\n总体积：%4 mm³\n可见：%5 / %6\n高亮：%7")
                .arg(batch["name"].toString(), source).arg(members.size()).arg(volume, 0, 'f', 2)
                .arg(allVisible ? "全部" : anyVisible ? "部分" : "无").arg(members.size()).arg(selected);
            batchGroups.append(node);
        }
        QJsonArray unbatched;
        for (const auto& part : partValues) {
            const auto key = GetPartStableKey(part["binding"].toObject());
            if (used.contains(key)) continue;
            unbatched.append(makePartNode(part, key));
        }
        if (!unbatched.isEmpty()) {
            auto node = Node("parts-unbatched", QString("其他零件 · %1").arg(unbatched.size()), "未分批", {}, {}, unbatched);
            node["kind"] = "part-batch"; node["childCount"] = unbatched.size();
            // 叶节点存的是 partVisible；聚合必须读同一字段，三态与子项一致。
            bool anyVisible = false, allVisible = true;
            for (const auto value : unbatched) {
                const bool visible = value.toObject()["partVisible"].toBool(true);
                anyVisible = anyVisible || visible; allVisible = allVisible && visible;
            }
            node["isVisible"] = allVisible;
            node["checkState"] = allVisible ? 2 : anyVisible ? 1 : 0;
            node["tooltip"] = QString("尚未归入任何批次的零件\n件数：%1").arg(unbatched.size());
            batchGroups.append(node);
        }
        if (partValues.size() > limit) {
            auto more=Node("parts-show-more",QString("显示更多（+100） · 其余 %1 个").arg(partValues.size()-limit),
                "按体积从大到小",{"ShowMoreParts"},{{"ShowMoreParts",QJsonObject{}}});
            more["module"]="Part";
            batchGroups.append(more);
        }
        for (const auto& node : previous) batchGroups.append(node);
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
        if (!batchGroups.isEmpty()) {
            auto all = Node("parts-all", QString("全部零件 · %1").arg(s["parts"].toArray().size()),
                current ? "当前目录与来源" : "已过期", actions, {}, batchGroups);
            all["defaultExpanded"] = false; children.append(all);
        }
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
    if (module == "Gap" && s["hasResult"].toBool()) children.append(Node("gap-result:" + Ref(s["resultSet"]), s["gapBatchName"].toString().isEmpty()?QString("孔隙分析结果"):s["gapBatchName"].toString(), s["isCurrent"].toBool() ? s["porosityAvailable"].toBool()?"孔隙率 " + QString::number(s["porosityRatio"].toDouble()*100., 'g', 5) + "%":"孔隙率 —（当前支撑不能形成分母）" : "已过期", {"Overlay", "SetDisplay", "Exit", "Start"}, {},
        {Node("gap-volume", "孔隙体积（mm³）", QString::number(s["voidVolumeMM3"].toDouble(), 'g', 7)), Node("gap-object-volume", "对象体积（mm³）", QString::number(s["objectVolumeMM3"].toDouble(), 'g', 7)), Node("gap-voxels", "孔隙体素", s["voidVoxels"].toString())}));
    if (module == "Wall" && s["hasResult"].toBool()) {
        const auto ref = s["result"].toString();
        const QJsonObject patch{{"result", ref}};
        const auto value = [&](const char* key) { return s[key].isDouble() ? QString::number(s[key].toDouble(), 'g', 7) : QString("无有效值"); };
        children.append(Node("wall-result:" + ref, "壁厚结果", s["isCurrent"].toBool() ? "当前结果" : "已过期",
            {"Result", "SetEvaluation", "SetDisplay", "SetActive", "SelectSample", "Clear"},
            {{"Result", patch}, {"SetActive", patch}},
            {Node("wall-valid", "有效采样", s["validCount"].toString() + " / " + s["sampleCount"].toString()),
             Node("wall-coverage", "覆盖率", QString::number(s["coverage"].toDouble() * 100., 'f', 1) + "%"),
             Node("wall-minimum", "最小壁厚", value("minimum")), Node("wall-maximum", "最大壁厚", value("maximum")),
             Node("wall-mean", "平均壁厚", value("mean"))}));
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
