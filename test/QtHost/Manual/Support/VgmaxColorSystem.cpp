// 测试用途：Stage-15.3 Lane C 颜色体系实现；预设/停点模型与扩展状态、对象树右键接线。
#include "VgmaxColorSystem.h"
#include "ColorLegendEditor.h"
#include "VgmaxAppearanceDialog.h"
#include "VgmaxBandPreview.h"
#include "VgmaxColorScaleDialog.h"
#include "VgmaxDialog.h"
#include "App/TestWindow.h"
#include "App/VgmaxWorkbenchExtensions.h"
#include "Support/ObjectBrowser.h"
#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <utility>

namespace Manual {
namespace {
QColor Blend(const QColor& from, const QColor& to, double fraction)
{
    const double t = std::clamp(fraction, 0.0, 1.0);
    return QColor::fromRgbF(from.redF() + (to.redF() - from.redF()) * t,
        from.greenF() + (to.greenF() - from.greenF()) * t,
        from.blueF() + (to.blueF() - from.blueF()) * t,
        from.alphaF() + (to.alphaF() - from.alphaF()) * t);
}
double Clamped(double value, double minimum, double maximum)
{
    return std::isfinite(value) ? std::min(maximum, std::max(minimum, value)) : minimum;
}
QString Compact(const QJsonObject& value)
{
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
}
QJsonObject PreviewNode(const QString& kind)
{
    const auto title = kind == QLatin1String("part") ? QStringLiteral("示例零件")
        : kind == QLatin1String("surface") ? QStringLiteral("示例表面")
        : QStringLiteral("示例区域");
    return {{"id", QStringLiteral("preview:") + kind}, {"kind", kind}, {"title", title},
        {"preview", true}};
}
bool MatchesKind(const QJsonObject& node, const QString& kind)
{
    if (node["kind"].toString() == kind) return true;
    const auto id = node["id"].toString();
    if (kind == QLatin1String("surface") && id.startsWith(QStringLiteral("surface:"))) return true;
    return false;
}
QJsonObject FindNodeByKind(const QJsonValue& value, const QString& kind)
{
    if (value.isObject()) {
        const auto object = value.toObject();
        if (MatchesKind(object, kind)) return object;
        for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
            const auto found = FindNodeByKind(it.value(), kind);
            if (!found.isEmpty()) return found;
        }
    } else if (value.isArray()) {
        for (const auto& entry : value.toArray()) {
            const auto found = FindNodeByKind(entry, kind);
            if (!found.isEmpty()) return found;
        }
    }
    return {};
}
bool HandleColorExtensionState(TestWindow& window, const QString& state)
{
    if (state == QLatin1String("vgmax-color-scale")) {
        if (auto* dialog = VgmaxColorScaleDialog::ShowFor(&window)) dialog->ApplyPreset(
            QStringLiteral("diverging"));
        return true;
    }
    if (state == QLatin1String("vgmax-color-scale-tolerance")) {
        if (auto* dialog = VgmaxColorScaleDialog::ShowFor(&window))
            dialog->ApplyPreset(QStringLiteral("coolwarm"));
        return true;
    }
    if (state == QLatin1String("vgmax-color-scale-segments")) {
        if (auto* dialog = VgmaxColorScaleDialog::ShowFor(&window)) {
            dialog->ApplyPreset(QStringLiteral("rainbow"));
            // 勾选离散开关即走既有 toggled → RefreshPreview 链路切换为分段预览。
            if (auto* discrete = dialog->findChild<QCheckBox*>(
                    QStringLiteral("vgmax-color-scale-discrete")))
                discrete->setChecked(true);
        }
        return true;
    }
    if (state == QLatin1String("vgmax-color-scale-alignment")) {
        if (auto* dialog = VgmaxColorScaleDialog::ShowFor(&window)) {
            // 偏差色带以 0 为中心：先写入范围并模拟失焦提交，再选蓝白红预设。
            if (auto* minimum = dialog->findChild<QLineEdit*>(
                    QStringLiteral("vgmax-color-scale-min"))) {
                minimum->setText(QStringLiteral("-0.5"));
                QMetaObject::invokeMethod(minimum, "editingFinished");
            }
            if (auto* maximum = dialog->findChild<QLineEdit*>(
                    QStringLiteral("vgmax-color-scale-max"))) {
                maximum->setText(QStringLiteral("0.5"));
                QMetaObject::invokeMethod(maximum, "editingFinished");
            }
            dialog->ApplyPreset(QStringLiteral("diverging"));
        }
        return true;
    }
    if (state == QLatin1String("vgmax-transfer")) {
        // 传输函数窗口入口是顶栏动作；触发既有动作，不复制 TestWindow 私有逻辑。
        if (auto* action = window.findChild<QAction*>(QStringLiteral("openTransferEditor")))
            action->trigger();
        return true;
    }
    if (state == QLatin1String("vgmax-appearance-part")
        || state == QLatin1String("vgmax-appearance-surface")
        || state == QLatin1String("vgmax-appearance-roi")) {
        const auto kind = state.endsWith(QLatin1String("surface")) ? QStringLiteral("surface")
            : state.endsWith(QLatin1String("roi")) ? QStringLiteral("roi") : QStringLiteral("part");
        auto node = FindNodeByKind(window.GetObjects(), kind);
        if (node.isEmpty()) node = PreviewNode(kind);
        VgmaxAppearanceDialog::ShowForNode(window, node, node["sourceDatasetId"].toString());
        return true;
    }
    if (state == QLatin1String("vgmax-color-legend-wall")) {
        // 复用与非模态契约相同的构造方式，供深色标题栏拼图验收；静态指针避免重复创建。
        static QPointer<ColorLegendEditor> legend;
        if (!legend) {
            legend = new ColorLegendEditor(QStringLiteral("Wall"), QStringLiteral("SetDisplay"),
                QJsonObject{{QStringLiteral("palette"), QStringLiteral("Rainbow")},
                    {QStringLiteral("range"), QJsonArray{0.0, 2.0}},
                    {QStringLiteral("segments"), QJsonArray{}},
                    {QStringLiteral("isReversed"), false}},
                [](QJsonObject) {}, &window);
        }
        legend->show();
        legend->raise();
        return true;
    }
    if (state == QLatin1String("vgmax-wall-evaluate")) {
        window.ShowPage(QStringLiteral("wall"));
        if (auto* wallPage = window.GetPageWidget(QStringLiteral("wall"))) {
            if (auto* button = wallPage->findChild<QAbstractButton*>(
                    QStringLiteral("wall-tabs-evaluate")))
                button->click();
        }
        return true;
    }
    for (const auto& page : {QStringLiteral("surface"), QStringLiteral("part"),
             QStringLiteral("wall"), QStringLiteral("gap"), QStringLiteral("alignment")}) {
        if (state == QStringLiteral("vgmax-") + page) {
            window.ShowPage(page);
            return true;
        }
    }
    return false;
}
void InstallObjectMenu(TestWindow& window)
{
    auto* browser = window.GetObjectBrowser();
    if (!browser || browser->property("vgmaxColorMenuInstalled").toBool()) return;
    auto previous = browser->onContextMenuExtend;
    TestWindow* owner = &window;
    browser->onContextMenuExtend = [previous, owner](QMenu& menu, const QJsonObject& node,
        const QStringList& selectedIds, const QString& sourceId) {
        if (previous) previous(menu, node, selectedIds, sourceId);
        const auto kind = node["kind"].toString();
        if (kind != QLatin1String("part") && kind != QLatin1String("surface")
            && kind != QLatin1String("roi")) return;
        menu.addSeparator();
        menu.addAction(QStringLiteral("外观与颜色…"), owner,
            [owner, node, sourceId] { VgmaxAppearanceDialog::ShowForNode(*owner, node, sourceId); });
    };
    browser->setProperty("vgmaxColorMenuInstalled", true);
}
}
const QList<VgmaxPalettePreset>& VgmaxPalettePresets()
{
    static const QList<VgmaxPalettePreset> presets{
        {QStringLiteral("grayscale"), QStringLiteral("灰阶"),
            QStringLiteral("黑到白的通用标量对比"),
            {QColor(QStringLiteral("#101010")), QColor(QStringLiteral("#4a4a4a")),
                QColor(QStringLiteral("#8c8c8c")), QColor(QStringLiteral("#c8c8c8")),
                QColor(QStringLiteral("#f5f5f5"))}},
        {QStringLiteral("diverging"), QStringLiteral("蓝白红"),
            QStringLiteral("以中值为白的对称偏差色带"),
            {QColor(QStringLiteral("#4b4bd6")), QColor(QStringLiteral("#9a9ae0")),
                QColor(QStringLiteral("#e8e8e8")), QColor(QStringLiteral("#e08f8f")),
                QColor(QStringLiteral("#d64b4b"))}},
        {QStringLiteral("iron"), QStringLiteral("铁红"),
            QStringLiteral("深棕到亮橙的经典热色带"),
            {QColor(QStringLiteral("#1a0500")), QColor(QStringLiteral("#5c1500")),
                QColor(QStringLiteral("#b33a00")), QColor(QStringLiteral("#f08a1e")),
                QColor(QStringLiteral("#ffe08a"))}},
        {QStringLiteral("coolwarm"), QStringLiteral("冷暖壁厚"),
            QStringLiteral("冷蓝低值到暖红高值"),
            {QColor(QStringLiteral("#2e5cd9")), QColor(QStringLiteral("#57a0e8")),
                QColor(QStringLiteral("#e8e8e8")), QColor(QStringLiteral("#f0a04b")),
                QColor(QStringLiteral("#d94b3a"))}},
        {QStringLiteral("rainbow"), QStringLiteral("彩虹对比"),
            QStringLiteral("高饱和彩虹色带，适合孔隙与对比结果"),
            {QColor(QStringLiteral("#4b4bd6")), QColor(QStringLiteral("#4bd6d6")),
                QColor(QStringLiteral("#4bd64b")), QColor(QStringLiteral("#d6d64b")),
                QColor(QStringLiteral("#d64b4b"))}},
    };
    return presets;
}

const VgmaxPalettePreset* FindVgmaxPalettePreset(const QString& id)
{
    for (const auto& preset : VgmaxPalettePresets())
        if (preset.id == id) return &preset;
    return nullptr;
}

QColor ColorFromJson(const QJsonValue& value, const QColor& fallback)
{
    if (value.isArray()) {
        const auto values = value.toArray();
        if (values.size() >= 3) {
            const double red = Clamped(values.at(0).toDouble(), 0.0, 1.0);
            const double green = Clamped(values.at(1).toDouble(), 0.0, 1.0);
            const double blue = Clamped(values.at(2).toDouble(), 0.0, 1.0);
            const double alpha = values.size() >= 4
                ? Clamped(values.at(3).toDouble(), 0.0, 1.0) : 1.0;
            return QColor::fromRgbF(red, green, blue, alpha);
        }
        return fallback;
    }
    if (value.isString()) {
        const QColor color(value.toString());
        if (color.isValid()) return color;
    }
    return fallback;
}

QJsonArray ColorToJson(const QColor& color, bool withAlpha)
{
    if (!color.isValid()) return {};
    QJsonArray values{color.redF(), color.greenF(), color.blueF()};
    if (withAlpha) values.append(color.alphaF());
    return values;
}

QColor PaletteColor(const QString& palette, double fraction, bool reversed,
    const QColor& low, const QColor& high, const QColor& constant)
{
    double position = Clamped(fraction, 0.0, 1.0);
    if (reversed) position = 1.0 - position;
    if (palette == QLatin1String("Constant")) return constant;
    if (palette == QLatin1String("Gradient")) return Blend(low, high, position);
    if (palette == QLatin1String("Diverging")) {
        const QColor blue(QStringLiteral("#4b4bd6"));
        const QColor middle(QStringLiteral("#e0e0e0"));
        const QColor red(QStringLiteral("#d64b4b"));
        return position < 0.5 ? Blend(blue, middle, position * 2.0)
            : Blend(middle, red, (position - 0.5) * 2.0);
    }
    double hue = palette == QLatin1String("Rainbow") ? (1.0 - position) * 2.0 / 3.0
        : palette == QLatin1String("InverseRainbow") ? position * 2.0 / 3.0
        : position;
    hue = std::clamp(hue, 0.0, 0.999999);
    return QColor::fromHsvF(hue, 0.65, 0.84);
}

QVector<QColor> VgmaxPaletteStops(const QString& palette, bool reversed)
{
    QVector<QColor> colors;
    const int samples = 9;
    for (int index = 0; index < samples; ++index) {
        const double fraction = double(index) / (samples - 1);
        colors.append(PaletteColor(palette, fraction, reversed, Qt::blue, Qt::red,
            QColor(QStringLiteral("#b3b3b3"))));
    }
    return colors;
}

void ApplyDisplayParametersToPreview(VgmaxBandPreview& preview, const QJsonObject& parameters)
{
    double low = 0.0;
    double high = 1.0;
    const auto range = parameters["range"].toArray();
    if (range.size() >= 2 && std::isfinite(range.at(0).toDouble())
        && std::isfinite(range.at(1).toDouble())
        && range.at(1).toDouble() > range.at(0).toDouble()) {
        low = range.at(0).toDouble();
        high = range.at(1).toDouble();
    }
    preview.SetRange(low, high);
    preview.SetShowOutOfRange(true);
    preview.SetBelowColor(ColorFromJson(parameters["belowColor"], QColor(QStringLiteral("#252525"))));
    preview.SetAboveColor(ColorFromJson(parameters["aboveColor"], QColor(QStringLiteral("#252525"))));
    preview.ClearAlphaPolyline();
    const bool reversed = parameters["isReversed"].toBool();
    QList<VgmaxBandSegment> segments;
    for (const auto& value : parameters["segments"].toArray()) {
        const auto row = value.toObject();
        if (!row.contains(QStringLiteral("segmentFrom"))
            || !row.contains(QStringLiteral("segmentTo"))) continue;
        VgmaxBandSegment segment;
        segment.from = row["segmentFrom"].isNull() ? low : row["segmentFrom"].toDouble();
        segment.to = row["segmentTo"].isNull() ? high : row["segmentTo"].toDouble();
        if (!std::isfinite(segment.from) || !std::isfinite(segment.to)
            || segment.to <= segment.from) continue;
        const auto palette = row["palette"].toString(QStringLiteral("Gradient"));
        const auto lowColor = ColorFromJson(row["lowColor"], QColor(QStringLiteral("#4b4bd6")));
        const auto highColor = ColorFromJson(row["highColor"], QColor(QStringLiteral("#d64b4b")));
        segment.low = lowColor;
        segment.high = palette == QLatin1String("Constant") ? lowColor : highColor;
        if (reversed) std::swap(segment.low, segment.high);
        segments.append(segment);
    }
    if (!segments.isEmpty()) {
        preview.SetSegments(segments);
        preview.SetMode(VgmaxBandMode::Segmented);
        return;
    }
    const auto palette = parameters["palette"].toString(QStringLiteral("Rainbow"));
    QList<VgmaxBandStop> stops;
    if (palette == QLatin1String("Constant")) {
        const auto color = ColorFromJson(parameters["constantColor"],
            QColor(QStringLiteral("#b3b3b3")));
        stops.append({low, color});
        stops.append({high, color});
    } else if (palette == QLatin1String("Gradient")) {
        auto lowColor = ColorFromJson(parameters["lowColor"], QColor(QStringLiteral("#4b4bd6")));
        auto highColor = ColorFromJson(parameters["highColor"], QColor(QStringLiteral("#d64b4b")));
        if (reversed) std::swap(lowColor, highColor);
        stops.append({low, lowColor});
        stops.append({high, highColor});
    } else {
        const auto colors = VgmaxPaletteStops(palette, reversed);
        for (int index = 0; index < colors.size(); ++index) {
            const double fraction = colors.size() > 1
                ? double(index) / (colors.size() - 1) : 0.0;
            stops.append({low + fraction * (high - low), colors.at(index)});
        }
    }
    preview.SetContinuous(stops);
    preview.SetMode(VgmaxBandMode::Continuous);
}

QJsonObject PresetPatch(const QString& presetId, const QString& module, const QString& action,
    const QJsonObject& parameters)
{
    const bool alignment = module == QLatin1String("Alignment")
        || action == QLatin1String("SetDeviationDisplay");
    const auto reset = [](QJsonObject patch) {
        patch["segments"] = QJsonArray{};
        patch["isReversed"] = false;
        return patch;
    };
    if (presetId == QLatin1String("grayscale"))
        return reset({{"palette", QStringLiteral("Gradient")},
            {"lowColor", QJsonArray{0.06, 0.06, 0.06}},
            {"highColor", QJsonArray{0.94, 0.94, 0.94}}});
    if (presetId == QLatin1String("diverging")) {
        if (alignment)
            return reset({{"palette", QStringLiteral("Diverging")}});
        // 壁厚/孔隙没有 Diverging 枚举：用两段 Gradient 组成蓝白红。
        double low = 0.0;
        double high = 1.0;
        const auto range = parameters["range"].toArray();
        if (range.size() >= 2 && std::isfinite(range.at(1).toDouble())
            && range.at(1).toDouble() > range.at(0).toDouble()) {
            low = range.at(0).toDouble();
            high = range.at(1).toDouble();
        }
        const double middle = low + (high - low) * 0.5;
        const QJsonArray segments{
            QJsonObject{{"segmentFrom", low}, {"segmentTo", middle},
                {"palette", QStringLiteral("Gradient")},
                {"lowColor", QJsonArray{0.294, 0.294, 0.84}},
                {"highColor", QJsonArray{0.88, 0.88, 0.88}}},
            QJsonObject{{"segmentFrom", middle}, {"segmentTo", high},
                {"palette", QStringLiteral("Gradient")},
                {"lowColor", QJsonArray{0.88, 0.88, 0.88}},
                {"highColor", QJsonArray{0.84, 0.294, 0.294}}}};
        return {{"segments", segments}, {"isReversed", false}};
    }
    if (presetId == QLatin1String("iron"))
        return reset({{"palette", QStringLiteral("Gradient")},
            {"lowColor", QJsonArray{0.10, 0.02, 0.0}},
            {"highColor", QJsonArray{1.0, 0.55, 0.12}}});
    if (presetId == QLatin1String("coolwarm"))
        return reset({{"palette", QStringLiteral("Gradient")},
            {"lowColor", QJsonArray{0.18, 0.36, 0.85}},
            {"highColor", QJsonArray{0.85, 0.30, 0.18}}});
    if (presetId == QLatin1String("rainbow"))
        return reset({{"palette", QStringLiteral("Rainbow")}});
    return {};
}

void StyleColorSwatch(QWidget* swatch, const QColor& color)
{
    if (!swatch) return;
    const auto audit = VgmaxDialog::AuditColor(color);
    swatch->setStyleSheet(QStringLiteral(
        "QWidget{background:rgba(%1,%2,%3,%4);border:1px solid #505050;border-radius:2px;}")
        .arg(audit.red()).arg(audit.green()).arg(audit.blue())
        .arg(QString::number(color.alphaF(), 'f', 3)));
}

void VgmaxBandModel::ApplyPreset(const VgmaxPalettePreset& preset)
{
    stops.clear();
    if (preset.stops.size() < 2) return;
    for (int index = 0; index < preset.stops.size(); ++index) {
        VgmaxBandStopModel stop;
        stop.position = double(index) / (preset.stops.size() - 1);
        stop.color = preset.stops.at(index);
        stops.append(stop);
    }
    Normalize();
}

void VgmaxBandModel::Normalize()
{
    for (auto& stop : stops) stop.position = Clamped(stop.position, 0.0, 1.0);
    std::sort(stops.begin(), stops.end(),
        [](const VgmaxBandStopModel& left, const VgmaxBandStopModel& right) {
            return left.position < right.position;
        });
}

QColor VgmaxBandModel::ColorAt(double value) const
{
    if (stops.isEmpty()) return Qt::white;
    const double span = maximum > minimum ? maximum - minimum : 1.0;
    const double position = Clamped((value - minimum) / span, 0.0, 1.0);
    if (position <= stops.first().position) return stops.first().color;
    if (position >= stops.last().position) return stops.last().color;
    for (int index = 1; index < stops.size(); ++index) {
        const auto& right = stops.at(index);
        if (position > right.position) continue;
        const auto& left = stops.at(index - 1);
        const double width = right.position - left.position;
        return Blend(left.color, right.color, width > 0 ? (position - left.position) / width : 0.0);
    }
    return stops.last().color;
}

void VgmaxBandModel::ApplyToPreview(VgmaxBandPreview& preview) const
{
    preview.SetRange(minimum, maximum);
    preview.SetShowOutOfRange(true);
    preview.SetBelowColor(below);
    preview.SetAboveColor(above);
    preview.ClearAlphaPolyline();
    if (stops.isEmpty()) {
        preview.SetContinuous({{minimum, Qt::white}, {maximum, Qt::white}});
        preview.SetMode(VgmaxBandMode::Continuous);
        return;
    }
    const double span = maximum > minimum ? maximum - minimum : 1.0;
    if (discrete) {
        QList<VgmaxBandSegment> segments;
        for (int index = 0; index < stops.size(); ++index) {
            VgmaxBandSegment segment;
            segment.from = index == 0 ? minimum : minimum + stops.at(index).position * span;
            segment.to = index + 1 < stops.size()
                ? minimum + stops.at(index + 1).position * span : maximum;
            segment.low = stops.at(index).color;
            segment.high = stops.at(index).color;
            if (segment.to > segment.from) segments.append(segment);
        }
        preview.SetSegments(segments);
        preview.SetMode(VgmaxBandMode::Segmented);
        return;
    }
    QList<VgmaxBandStop> band;
    for (const auto& stop : stops) band.append({minimum + stop.position * span, stop.color});
    preview.SetContinuous(band);
    preview.SetMode(VgmaxBandMode::Continuous);
}

QJsonObject VgmaxBandModel::ToJson() const
{
    QJsonArray rows;
    for (const auto& stop : stops)
        rows.append(QJsonObject{{"position", stop.position},
            {"color", stop.color.name(QColor::HexArgb)}});
    return {{"minimum", minimum}, {"maximum", maximum}, {"discrete", discrete},
        {"below", below.name(QColor::HexArgb)}, {"above", above.name(QColor::HexArgb)},
        {"stops", rows}};
}

VgmaxBandModel VgmaxBandModel::FromJson(const QJsonObject& json)
{
    VgmaxBandModel band;
    band.minimum = json.value("minimum").toDouble(0.0);
    band.maximum = json.value("maximum").toDouble(1.0);
    if (!(band.maximum > band.minimum)) band.maximum = band.minimum + 1.0;
    band.discrete = json.value("discrete").toBool(false);
    band.below = ColorFromJson(json.value("below"), band.below);
    band.above = ColorFromJson(json.value("above"), band.above);
    for (const auto& value : json.value("stops").toArray()) {
        const auto row = value.toObject();
        VgmaxBandStopModel stop;
        stop.position = row.value("position").toDouble(0.0);
        stop.color = ColorFromJson(row.value("color"), Qt::white);
        band.stops.append(stop);
    }
    band.Normalize();
    return band;
}

void WireColorDialogs(TestWindow& window)
{
    static bool handlerRegistered = false;
    if (!handlerRegistered) {
        handlerRegistered = true;
        RegisterExtensionStateHandler(HandleColorExtensionState);
    }
    if (window.GetObjectBrowser()) {
        InstallObjectMenu(window);
        return;
    }
    // 对象树在 BuildSession 中创建；按 120 ms 轮询接线，找到后停止并自回收。
    auto* timer = new QTimer(&window);
    timer->setInterval(120);
    QObject::connect(timer, &QTimer::timeout, &window, [&window, timer] {
        if (!window.GetObjectBrowser()) return;
        InstallObjectMenu(window);
        timer->stop();
        timer->deleteLater();
    });
    timer->start();
}
}
