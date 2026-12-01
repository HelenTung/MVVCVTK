// 测试用途：Stage-15.3 Lane C 独占：VGMAX 颜色体系（色带预设/停点模型/扩展接线）。
#pragma once
#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QVector>

class QWidget;

namespace Manual {
class TestWindow;
class VgmaxBandPreview;

// 内置色带预设：stops 按 0..1 均匀分布，颜色含不透明度。
struct VgmaxPalettePreset final {
    QString id;
    QString name;
    QString description;
    QVector<QColor> stops;
};
const QList<VgmaxPalettePreset>& VgmaxPalettePresets();
const VgmaxPalettePreset* FindVgmaxPalettePreset(const QString& id);

// 标量色带停点：position 为归一化 0..1。
struct VgmaxBandStopModel final {
    double position = 0.0;
    QColor color = Qt::white;
};

// 连续/离散标量色带模型；离散模式按停点区间取常量色。
struct VgmaxBandModel final {
    double minimum = 0.0;
    double maximum = 1.0;
    bool discrete = false;
    QColor below = QColor(QStringLiteral("#252525"));
    QColor above = QColor(QStringLiteral("#252525"));
    QList<VgmaxBandStopModel> stops;
    void ApplyPreset(const VgmaxPalettePreset& preset);
    void Normalize();
    QColor ColorAt(double value) const;
    void ApplyToPreview(VgmaxBandPreview& preview) const;
    QJsonObject ToJson() const;
    static VgmaxBandModel FromJson(const QJsonObject& json);
};

// 颜色与 Host 参数（0..1 的 [r,g,b] / [r,g,b,a]）互转；也接受 #rrggbb 文本。
QColor ColorFromJson(const QJsonValue& value, const QColor& fallback = Qt::white);
QJsonArray ColorToJson(const QColor& color, bool withAlpha = false);
// 按 Host AnalysisColorStyle 口径生成调色板颜色（Rainbow/InverseRainbow/HueLoop/Diverging）。
QColor PaletteColor(const QString& palette, double fraction, bool reversed,
    const QColor& low, const QColor& high, const QColor& constant);
// 采样调色板得到均匀停点（供色带预览使用）。
QVector<QColor> VgmaxPaletteStops(const QString& palette, bool reversed = false);
// 从 SetDisplay / SetDeviationDisplay 参数构建实时预览（分段优先，含范围与反转）。
void ApplyDisplayParametersToPreview(VgmaxBandPreview& preview, const QJsonObject& parameters);
// 内置预设对应的参数补丁；模块/动作不适用时返回空对象。
QJsonObject PresetPatch(const QString& presetId, const QString& module, const QString& action,
    const QJsonObject& parameters);
// 颜色按钮色块样式（经 uiAuditGrayscale 派生）。
void StyleColorSwatch(QWidget* swatch, const QColor& color);

// 接线：扩展截图状态 + 对象树右键“外观与颜色…”。
void WireColorDialogs(TestWindow& window);
}
