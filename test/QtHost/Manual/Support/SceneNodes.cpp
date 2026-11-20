// 测试用途：场景只包含当前体数据及本功能的可视对象，不承载结果目录或发布历史。
#include "SceneNodes.h"
namespace Manual {
namespace {
QJsonObject Object(const QString& id, const QString& title, const QString& status)
{
    return {{"id", id}, {"title", title}, {"status", status}};
}
}
QJsonArray GetSceneNodes(const QString& module, const QJsonObject& s, const QJsonObject& input,
    const QStringList&, const QJsonArray& catalog)
{
    QJsonArray objects;
    if (input["available"].toBool()) objects.append(Object("input:" + input["dataRevision"].toString(),
        input["datasetId"].toString(), "体数据"));
    if (module == "Crop" && s["isActive"].toBool()) objects.append(Object("crop-tools", "裁剪工具", "编辑中"));
    if (module == "Part" && s["hasCurrentParts"].toBool()) {
        const auto root = catalog.isEmpty() ? QJsonObject{} : catalog.first().toObject();
        for (const auto value : root["children"].toArray()) {
            const auto all = value.toObject();
            if (all["id"] != "parts-all") continue;
            for (const auto groupValue : all["children"].toArray()) {
                const auto group = groupValue.toObject();
                if (group["kind"] != "part-batch") continue;
                for (const auto child : group["children"].toArray()) {
                    const auto part = child.toObject();
                    auto node = Object(part["id"].toString(), part["title"].toString(),
                        !s["isOverlayVisible"].toBool() || !part["partVisible"].toBool(true) ? "隐藏"
                        : part["current"].toBool() ? "高亮" : "显示");
                    node["binding"] = part["binding"];
                    objects.append(node);
                }
            }
        }
    }
    // 表面预览是模式内瞬态显示，不进入场景树/对象树。
    if (module == "Surface" && s["hasResult"].toBool() && s["hasMesh"].toBool() && !s["mesh"].toString().isEmpty() && !s["mesh"].toString().endsWith(":0")) {
        // I-04：对象页签表面节点也用产品序号“表面N”；无序号回退“表面网格”。
        const auto meshRef=s["mesh"].toString();
        const auto meshOrdinal=s["surfaceOrdinals"].toObject().value(meshRef).toInt();
        auto node=Object("surface:" + meshRef,
            meshOrdinal>0?QStringLiteral("表面%1").arg(meshOrdinal):QStringLiteral("表面网格"),
            s["isOverlayVisible"].toBool() ? "显示" : "隐藏");
        if(meshOrdinal>0)node["surfaceOrdinal"]=meshOrdinal;
        objects.append(node);
    }
    if (module == "Gap" && s["hasResult"].toBool() && s["isCurrent"].toBool())
        objects.append(Object("gap-result:" + s["resultSet"].toString(), "孔隙结果", "可视对象"));
    if (module == "Alignment" && s["isResultCurrent"].toBool())
        objects.append(Object("alignment-result:" + s["lastResult"].toString(), "对齐结果", s["isApplied"].toBool() ? "已应用" : "待应用"));
    if (module == "Wall" && s["isCurrent"].toBool() && s["hasResult"].toBool())
        objects.append(Object("wall-result:" + s["result"].toString(), "壁厚分布", s["isVisible"].toBool() ? "显示" : "隐藏"));
    auto scene = Object("root", "场景", objects.isEmpty() ? "等待输入" : QString("%1 个对象").arg(objects.size()));
    scene["children"] = objects;
    return {scene};
}
}
