// 测试用途：CSV 转义与 JSON 扁平化，供导出参数、测试记录和报告前端共用。
#pragma once
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Manual {
namespace Csv {

struct Row final {
    QString section;
    QString field;
    QString type;
    QString value;
};

inline QString Field(const QString& value)
{
    // RFC 4180：含逗号、引号或换行的字段加引号，内部引号成对转义。
    if (value.contains(',') || value.contains('"') || value.contains('\n') || value.contains('\r')) {
        QString escaped = value;
        escaped.replace('"', "\"\"");
        return '"' + escaped + '"';
    }
    return value;
}

inline QString Line(const QStringList& values)
{
    QStringList fields;
    for (const auto& value : values) fields << Field(value);
    return fields.join(',') + "\r\n";
}

inline QString NumberText(const QJsonValue& value)
{
    return QString::number(value.toDouble(), 'g', 8);
}

inline QString ScalarText(const QJsonValue& value)
{
    if (value.isNull() || value.isUndefined()) return QStringLiteral("未提供");
    if (value.isBool()) return value.toBool() ? QStringLiteral("是") : QStringLiteral("否");
    if (value.isDouble()) return NumberText(value);
    if (value.isString()) return value.toString();
    // 复合值保留紧凑 JSON，避免丢失结构。
    return QString::fromUtf8(QJsonDocument(value.isArray() ? QJsonDocument(value.toArray())
        : QJsonDocument(value.toObject())).toJson(QJsonDocument::Compact));
}

inline void AppendRows(const QString& section, const QString& path, const QJsonValue& value,
    QVector<Row>& rows)
{
    if (value.isObject()) {
        const auto object = value.toObject();
        if (object.isEmpty() && !path.isEmpty()) { rows.append({section, path, "object", "{}"}); return; }
        for (auto it = object.begin(); it != object.end(); ++it)
            AppendRows(section, path.isEmpty() ? it.key() : path + '.' + it.key(), it.value(), rows);
        return;
    }
    if (value.isArray()) {
        const auto array = value.toArray();
        if (array.isEmpty() && !path.isEmpty()) { rows.append({section, path, "array", "[]"}); return; }
        for (int index = 0; index < array.size(); ++index)
            AppendRows(section, path + QString("[%1]").arg(index), array[index], rows);
        return;
    }
    const auto type = value.isNull() || value.isUndefined() ? "null" : value.isBool() ? "boolean"
        : value.isDouble() ? "number" : "string";
    rows.append({section, path, type, ScalarText(value)});
}

} // namespace Csv
} // namespace Manual
