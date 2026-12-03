// 测试用途：工作台主题 token；数值取自原型 input/handoff/theme-tokens.json。
#pragma once
#include <QColor>
#include <QString>
namespace Manual {
struct ThemeTokens {
    QColor canvas;
    QColor surface;
    QColor inputSurface;
    QColor line;
    QColor divider;
    QColor text;
    QColor muted;
    QColor primary;
    QColor selected;
    QColor controlLine;
    QColor hoverSurface;
    QColor disabledSurface;
    QColor disabledText;
    QColor disabledLine;
    QColor focus;
    QColor plot;
    QColor bars;
    QColor error;
    QColor iso;
    QColor window;
    QColor panelSoft;
    QColor warning;
    // Stage-15.4：轴色标、卡片底/边与选中强调；灰度审计时同样派生。
    QColor axisX;
    QColor axisY;
    QColor axisZ;
    QColor cardSurface;
    QColor cardBorder;
    QColor selectionAccent;
    double bodyPt = 12.0;
    double pageTitlePt = 13.5;
    double dockTitlePt = 12.0;
    int bodyWeight = 400;
    int pageTitleWeight = 600;
    int dockTitleWeight = 600;
    int groupTitleWeight = 600;
    double buttonRadius = 2.0;
    double inputRadius = 2.0;
    double containerRadius = 0.0;
    double dialogRadius = 2.0;
    QString fontFamily;
    QString monoFamily;
};

const ThemeTokens& IndustrialDarkTokens();
const ThemeTokens& LightTokens();
}
