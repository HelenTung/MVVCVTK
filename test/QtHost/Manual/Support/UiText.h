// 测试用途：为功能测试界面提供中文业务名称、操作和参数说明，并格式化业务流程日志。
#pragma once
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <utility>

struct RoiSourceInfo;

namespace Manual {
bool IsPartEditAction(const QString& action);
QString GetActionDescription(const QString& module, const QString& action);
QString GetModuleText(const QString& module);
QString GetActionText(const QString& module, const QString& action);
QString GetParameterSectionText(const QString& module, const QString& action);
QString GetParameterText(const QString& key);
QString GetParameterHelp(const QString& key);
QString GetParameterGroup(const QString& module, const QString& key);
using ParameterChoices = QVector<std::pair<QString, QString>>;
ParameterChoices GetParameterChoices(const QString& module, const QString& key);
QStringList GetBoundParameters(const QString& module, const QString& action);
QString GetRoiErrorText(int error);
enum class RoiSourceKind : std::uint8_t {
    Unknown = 0,
    Manual = 1,
    Crop = 2,
    Surface = 3,
    Part = 4,
    Alignment = 5,
    Gap = 6
};

RoiSourceKind GetRoiSourceKind(const RoiSourceInfo& source);
QString GetRoiSourceKindText(int kind);
QString GetFlowText(const QJsonObject& record,bool detailed=true);
// 后端原文只进日志/诊断；界面只显示含中文的简明消息，英文/工程串回退到调用方文案。
bool IsUserFacingMessage(const QString& text);
QString GetUserFacingMessage(const QString& text, const QString& fallback = QString());
}
