// 测试用途：工业深色/浅色 token；仅集中定义一次，QSS 由 WorkbenchStyle 派生。
#include "ThemeTokens.h"
namespace Manual {
namespace {
ThemeTokens MakeIndustrialDark()
{
    ThemeTokens t;
    t.canvas = QColor("#2b2b2b");
    t.surface = QColor("#343434");
    t.inputSurface = QColor("#252525");
    t.line = QColor("#707070");
    t.divider = QColor("#505050");
    t.text = QColor("#ededed");
    t.muted = QColor("#bdbdbd");
    t.primary = QColor("#315f9d");
    t.selected = QColor("#454545");
    t.controlLine = QColor("#858585");
    t.hoverSurface = QColor("#424242");
    t.disabledSurface = QColor("#303030");
    t.disabledText = QColor("#9e9e9e");
    t.disabledLine = QColor("#565656");
    t.focus = QColor("#7d9cc0");
    t.plot = QColor("#343434");
    t.bars = QColor("#969696");
    t.error = QColor("#ff9292");
    t.iso = QColor("#ff7676");
    t.window = QColor("#8ac6d4");
    t.panelSoft = QColor("#3b352b");
    t.warning = QColor("#e2bc7a");
    t.axisX = QColor("#c47a7a");
    t.axisY = QColor("#7fae7f");
    t.axisZ = QColor("#7f9fc4");
    t.cardSurface = QColor("#343434");
    t.cardBorder = QColor("#3f3f3f");
    t.selectionAccent = QColor("#4f7fb5");
    t.fontFamily = QStringLiteral("\"Segoe UI\",\"Microsoft YaHei UI\"");
    t.monoFamily = QStringLiteral("Consolas,\"Cascadia Mono\",monospace");
    return t;
}
ThemeTokens MakeLight()
{
    ThemeTokens t;
    t.canvas = QColor("#eef2f7");
    t.surface = QColor("#ffffff");
    t.inputSurface = QColor("#ffffff");
    t.line = QColor("#a9b8c9");
    t.divider = QColor("#d4dde7");
    t.text = QColor("#18364f");
    t.muted = QColor("#4b6176");
    t.primary = QColor("#245f9f");
    t.selected = QColor("#e7f0fc");
    t.controlLine = QColor("#a9b8c9");
    t.hoverSurface = QColor("#eef2f7");
    t.disabledSurface = QColor("#eef2f7");
    t.disabledText = QColor("#4b6176");
    t.disabledLine = QColor("#a9b8c9");
    t.focus = QColor("#0055c7");
    t.plot = QColor("#fbfdff");
    t.bars = QColor("#477496");
    t.error = QColor("#a02e39");
    t.iso = QColor("#bd363e");
    t.window = QColor("#226d7f");
    t.panelSoft = QColor("#fff6e8");
    t.warning = QColor("#996010");
    t.axisX = QColor("#a34f4f");
    t.axisY = QColor("#3f7a3f");
    t.axisZ = QColor("#3f5f8a");
    t.cardSurface = QColor("#ffffff");
    t.cardBorder = QColor("#d4dde7");
    t.selectionAccent = QColor("#245f9f");
    t.fontFamily = QStringLiteral("\"Segoe UI\",\"Microsoft YaHei UI\"");
    t.monoFamily = QStringLiteral("Consolas,\"Cascadia Mono\",monospace");
    return t;
}
}
const ThemeTokens& IndustrialDarkTokens()
{
    static const ThemeTokens tokens = MakeIndustrialDark();
    return tokens;
}
const ThemeTokens& LightTokens()
{
    static const ThemeTokens tokens = MakeLight();
    return tokens;
}
}
