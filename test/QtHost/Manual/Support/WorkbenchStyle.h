// 测试用途：统一手动工作台与自动化窗口的 Qt 外观；颜色/尺寸全部取自主题 token。
#pragma once
#include <QColor>
#include <QFont>
#include <QString>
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
}
