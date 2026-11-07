// 测试用途：场景只包含当前体数据及本功能的可视对象，不承载结果目录或发布历史。
#include "SceneNodes.h"
#include <QJsonDocument>
namespace Manual {
namespace {
QJsonObject Object(const QString& id, const QString& title, const QString& status)
{
    return {{"id", id}, {"title", title}, {"status", status}};
}
}
QJsonArray GetSceneNodes(const QString& module, const QJsonObject& s, const QJsonObject& input,
    const QStringList&)
{
    QJsonArray objects;
    if (input["available"].toBool()) objects.append(Object("input:" + input["dataRevision"].toString(),
        input["datasetId"].toString(), "体数据"));
    if (module == "Crop" && s["isActive"].toBool()) objects.append(Object("crop-tools", "裁剪工具", "编辑中"));
    if (module == "Part" && s["hasCurrentParts"].toBool()) {
        for (const auto value : s["parts"].toArray()) {
            const auto part = value.toObject();
            const auto id = QString::fromUtf8(QJsonDocument(part["binding"].toObject()).toJson(QJsonDocument::Compact));
            auto node = Object("part:" + id, part["name"].toString().isEmpty() ? "零件 " + part["labelId"].toString() : part["name"].toString(),
                !s["isOverlayVisible"].toBool() || !part["visible"].toBool(true) ? "隐藏" : part["selected"].toBool() ? "高亮" : "显示");
            node["binding"] = part["binding"]; objects.append(node);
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
