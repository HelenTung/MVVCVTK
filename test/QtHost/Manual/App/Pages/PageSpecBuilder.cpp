#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

namespace Manual {
namespace PageSpec {

ProtoField* FindField(QVector<ProtoGroup>& groups, const QString& id)
{
    for (auto& group : groups)
        for (auto& field : group.fields)
            if (field.id == id) return &field;
    return nullptr;
}
ProtoGroup& AddGroup(QVector<ProtoGroup>& groups, const QString& title, const QJsonObject& when,
    bool collapsed)
{
    ProtoGroup group;
    group.title = title;
    group.when = when;
    group.collapsed = collapsed;
    groups.append(group);
    return groups.last();
}
ProtoField& AddField(ProtoGroup& group, const QString& id, const QString& label, const QString& type,
    const QString& text, const QStringList& values)
{
    ProtoField field;
    field.id = id;
    field.label = label;
    field.type = type;
    field.text = text;
    field.values = values;
    group.fields.append(field);
    return group.fields.last();
}
void Options(ProtoField& field, const QList<QPair<QString, QString>>& options)
{
    field.options = options;
}
void Bind(ProtoField& field, const QString& action, const QString& path, const QString& kind)
{
    field.bindAction = action;
    field.bindPath = path;
    if (!kind.isEmpty()) field.bindKind = kind;
}
void Bind(QVector<ProtoGroup>& groups, const QString& id, const QString& action, const QString& path,
    const QString& kind)
{
    if (auto* field = FindField(groups, id)) Bind(*field, action, path, kind);
}
// 统一联动：字段的已应用值来源（view:/input:/observed:）。页面只加映射，不实现同步逻辑。
void Sync(QVector<ProtoGroup>& groups, const QString& id, const QString& source)
{
    if (auto* field = FindField(groups, id)) field->syncSource = source;
}
void IntegerValue(QVector<ProtoGroup>& groups, const QString& id)
{
    if (auto* field = FindField(groups, id)) field->isIntegerValue = true;
}
void Disable(QVector<ProtoGroup>& groups, const QString& id, const QString& reason)
{
    if (auto* field = FindField(groups, id)) {
        field->disabled = true;
        field->disabledReason = reason;
    }
}
void Unsupported(QVector<ProtoGroup>& groups, const QString& id, const QString& reason)
{
    if (auto* field = FindField(groups, id)) {
        field->disabledReason = reason;
        field->bindKind = "unsupported";
    }
}
void Range(QVector<ProtoGroup>& groups, const QString& id, double minimum, double maximum, double step)
{
    if (auto* field = FindField(groups, id)) {
        field->minimum = minimum;
        field->maximum = maximum;
        field->step = step;
    }
}
ProtoFooter& AddFooter(QVector<ProtoFooter>& footer, const QString& id, const QString& label, bool primary,
    const QString& row)
{
    ProtoFooter item;
    item.id = id;
    item.label = label;
    item.type = "button";
    item.primary = primary;
    item.row = row;
    footer.append(item);
    return footer.last();
}
QJsonObject WhenIs(const QString& key, const QString& value)
{
    return QJsonObject{{key, value}};
}
QJsonObject WhenAny(const QString& key, const QStringList& values)
{
    QJsonArray array;
    for (const auto& value : values) array.append(value);
    return QJsonObject{{key, array}};
}

}
}
