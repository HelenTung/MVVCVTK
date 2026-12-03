// 测试用途：原型页规格构建助手与拆分后的页面构建入口（Stage-15.3 机械拆分，行为不变）。
#pragma once
#include "Support/PrototypePage.h"
#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Manual {
namespace PageSpec {
ProtoField* FindField(QVector<ProtoGroup>& groups, const QString& id);
ProtoGroup& AddGroup(QVector<ProtoGroup>& groups, const QString& title,
    const QJsonObject& when = {}, bool collapsed = false);
ProtoField& AddField(ProtoGroup& group, const QString& id, const QString& label,
    const QString& type, const QString& text = {}, const QStringList& values = {});
void Options(ProtoField& field, const QList<QPair<QString, QString>>& options);
void Bind(ProtoField& field, const QString& action, const QString& path,
    const QString& kind = {});
void Bind(QVector<ProtoGroup>& groups, const QString& id, const QString& action,
    const QString& path, const QString& kind = {});
void Sync(QVector<ProtoGroup>& groups, const QString& id, const QString& source);
void IntegerValue(QVector<ProtoGroup>& groups, const QString& id);
void Disable(QVector<ProtoGroup>& groups, const QString& id, const QString& reason);
void Unsupported(QVector<ProtoGroup>& groups, const QString& id, const QString& reason);
void Range(QVector<ProtoGroup>& groups, const QString& id, double minimum, double maximum,
    double step);
ProtoFooter& AddFooter(QVector<ProtoFooter>& footer, const QString& id, const QString& label,
    bool primary, const QString& row = {});
QJsonObject WhenIs(const QString& key, const QString& value);
QJsonObject WhenAny(const QString& key, const QStringList& values);
}

// 从 PrototypePages.cpp 机械迁出的页面规格；字段 id/顺序/绑定保持不变。
ProtoPageSpec BuildImportPageSpec();
ProtoPageSpec BuildRoiPageSpec();
ProtoPageSpec BuildWallPageSpec();
ProtoPageSpec BuildGapPageSpec();
ProtoPageSpec BuildAlignmentPageSpec();
ProtoPageSpec BuildPartPageSpec();
ProtoPageSpec BuildSurfacePageSpec();
ProtoPageSpec BuildDisplayPageSpec();
ProtoPageSpec BuildPosePageSpec();
ProtoPageSpec BuildArtifactPageSpec();
ProtoPageSpec BuildCropPageSpec();
ProtoPageSpec BuildResultsPageSpec();
}
