// 测试用途：对象树裁切预览节点的“保存为 ROI / 生成新体数据对象”真实 UI 编排。
#pragma once
#include <QJsonObject>
#include <QString>
#include <functional>
namespace Manual {
class ModulePanel;
class CropNodeActionFlow final {
public:
    using Completion =
        std::function<void(bool ok, const QString& message, const QJsonObject& result)>;
    // 先经既有 Node（Select）把目标节点设为 appliedHead，再发 SaveRoi(nodeId)。
    static void SaveRoiForNode(ModulePanel* panel, const QJsonObject& params,
        Completion complete);
    // Select → 确认 appliedHead → FinishEditing → BuildResult(nodeId)。
    static void BuildResultForNode(ModulePanel* panel, const QJsonObject& params,
        Completion complete);
    // 与对象树“裁切预览 N”同一序号规则；非预览节点返回空。
    static QString PreviewNodeOrdinal(const QJsonObject& state, const QString& nodeId);
};
}
