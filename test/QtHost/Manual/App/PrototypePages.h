// 测试用途：原型 12 个参数页的字段描述与既有后端动作的接线表。
#pragma once
#include "Support/PrototypePage.h"
#include <QString>
#include <QStringList>
namespace Manual {
class ModulePanel;
QStringList GetPrototypePageIds();
QString GetPrototypePageTitle(const QString& pageId);
// display/pose 在原型中由 WorkbenchWindow/PoseEditor 手写，其余页面来自 layout-schema.json。
PrototypePage* BuildPrototypePage(const QString& pageId, ModulePanel* panel, QWidget* parent = nullptr);
}
