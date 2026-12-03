// 测试用途：结果目录保留文档、零件目录、统计及真实发布来源，独立于场景对象。
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QSet>
namespace Manual {
QString GetRoiOriginText(const QJsonObject& roi, const QJsonObject& revision);
QJsonArray GetCatalogNodes(const QString& module, const QJsonObject& state, const QJsonObject& input,
    const QStringList& actions, const QJsonObject& lastResult, const QJsonObject& publishedGraph = {},
    const QString& partSearch = {}, const QSet<QString>& retainedParts = {});
QJsonObject GetNodeActionPatch(const QJsonObject& node, const QString& action);
}
