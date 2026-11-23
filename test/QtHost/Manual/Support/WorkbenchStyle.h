// 测试用途：统一手动工作台与自动化窗口的 Qt 外观；颜色/尺寸全部取自主题 token。
#pragma once
#include <QColor>
#include <QFont>
#include <QString>
class QWidget;
namespace Manual {
struct WorkbenchPlotColors {
    QColor surface;
    QColor text;
    QColor grid;
    QColor series;
    QColor comparison;
    QColor marker;
};

WorkbenchPlotColors GetWorkbenchPlotColors();
// 中央视图自绘边框：非活动 1px divider，活动 2px primary；audit 灰度时一并转灰。
QColor GetWorkbenchViewBorderColor();
QColor GetWorkbenchActiveViewColor();
QFont GetWorkbenchFont();
QString GetWorkbenchStyle();
// Wave R4：Windows 深色标题栏（dwmapi.dll 动态解析，不新增链接依赖）；
// 仅对顶级窗口生效，非 Windows 与 headless 平台是安全空操作。
void ApplyDarkTitleBar(QWidget* window);
// Wave R4：为 qApp 安装一次顶级 QDialog/QMessageBox 事件过滤器，
// 让所有弹窗显示时统一套用深色标题栏。
void InstallWorkbenchWindowTheme();
// Wave R4：算法进度/文件加载浮窗的卡片式暗色样式；颜色经 audit 灰度链路派生。
QString GetWorkbenchDialogStyle();
}
