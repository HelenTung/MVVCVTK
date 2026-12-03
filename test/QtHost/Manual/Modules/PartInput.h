// 测试用途：解析零件稳定绑定和编辑参数，并生成目录与结果摘要。
#pragma once
#include "Host/PartSegmentationHostFeature.h"
#include "Support/JsonInput.h"
#include <QMap>
#include <QStringList>
namespace Manual {
QJsonObject GetPartRef(const PartBindingRef& part);
// 稳定键忽略目录修订；批次成员跨编辑、跨目录修订沿用同一身份。
QString GetPartStableKey(const PartBindingRef& part);
QString GetPartStableKey(const QJsonObject& binding);
PartBindingRef GetPart(const QJsonValue& value, const PartSetSnapshot& catalog);
std::vector<PartBindingRef> GetParts(const QJsonValue& value, const PartSetSnapshot& catalog);
QJsonObject GetPartResult(const PartSegmentationResult& result);
QJsonObject GetPartJson(const PartSnapshot& part);
QJsonArray GetEditingParts(const QJsonObject& context, const PartSetSnapshot& catalog);
QJsonObject GetPreviewChanges(const PartSetSnapshot& previous, const PartSetSnapshot& candidate);
QJsonObject GetCatalog(const PartSegmentationHostFeature& feature);
// 批次只在前端保存：一次多输出运行对应一个批次，成员用稳定键记录。
QJsonObject CreatePartBatch(const QString& kind, int sequence, const QString& source,
    const PartSetId& set, const QStringList& members);
void AppendPartBatch(QJsonArray& batches, QMap<QString, int>& counters, const QString& kind,
    const QString& source, const PartSetId& set, const QStringList& members);
QString GetPartBatchKindName(const QString& kind);
}
