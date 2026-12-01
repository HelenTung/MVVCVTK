// 测试用途：VGMAX 标量色标弹窗实现；预设、停点列表、范围与连续/离散开关。
#include "VgmaxColorScaleDialog.h"
#include "VgmaxBandPreview.h"
#include "VgmaxColorPicker.h"
#include "VgmaxDialog.h"
#include "ThemeTokens.h"
#include <QCheckBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>

namespace Manual {
namespace {
QString CssColor(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}
// 全局样式未覆盖 QListWidget；停点列表必须保持暗色卡片，不出现原生白底。
void StyleDarkList(QListWidget* list)
{
    if (!list) return;
    const auto& tokens = IndustrialDarkTokens();
    list->setStyleSheet(QStringLiteral(
        "QListWidget{background:%1;color:%2;border:1px solid %3;border-radius:2px;}"
        "QListWidget::item{min-height:18px;}"
        "QListWidget::item:selected{background:%4;color:%5;}")
        .arg(CssColor(tokens.inputSurface))
        .arg(CssColor(tokens.text))
        .arg(CssColor(tokens.divider))
        .arg(CssColor(tokens.selected))
        .arg(CssColor(tokens.text)));
}
}
VgmaxColorScaleDialog::VgmaxColorScaleDialog(QWidget* parent)
    : VgmaxDialog(QStringLiteral("色标"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 460, 420})
{
    setObjectName(QStringLiteral("vgmaxColorScaleDialog"));
    setAttribute(Qt::WA_DeleteOnClose, false);
    BuildUi();
    ApplyPreset(QStringLiteral("rainbow"));
    resize(480, 560);
}

VgmaxColorScaleDialog::~VgmaxColorScaleDialog() = default;

VgmaxColorScaleDialog* VgmaxColorScaleDialog::ShowFor(QWidget* parent)
{
    if (!parent) return nullptr;
    auto* dialog = dynamic_cast<VgmaxColorScaleDialog*>(
        parent->findChild<QWidget*>(QStringLiteral("vgmaxColorScaleDialog")));
    if (!dialog) dialog = new VgmaxColorScaleDialog(parent);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    return dialog;
}

void VgmaxColorScaleDialog::BuildUi()
{
    auto* previewCard = AddCard(QStringLiteral("vgmax-color-scale-preview-card"));
    auto* previewLayout = qobject_cast<QVBoxLayout*>(previewCard->layout());
    m_preview = new VgmaxBandPreview(previewCard);
    m_preview->setObjectName(QStringLiteral("vgmax-color-scale-preview"));
    m_preview->setMinimumHeight(46);
    previewLayout->addWidget(m_preview);
    auto* rangeRow = new QWidget(previewCard);
    auto* rangeLayout = new QHBoxLayout(rangeRow);
    rangeLayout->setContentsMargins(0, 0, 0, 0);
    rangeLayout->setSpacing(6);
    rangeLayout->addWidget(new QLabel(QStringLiteral("最小值"), rangeRow));
    m_minimum = new QLineEdit(rangeRow);
    m_minimum->setObjectName(QStringLiteral("vgmax-color-scale-min"));
    m_minimum->setMaximumWidth(100);
    rangeLayout->addWidget(m_minimum);
    rangeLayout->addWidget(new QLabel(QStringLiteral("最大值"), rangeRow));
    m_maximum = new QLineEdit(rangeRow);
    m_maximum->setObjectName(QStringLiteral("vgmax-color-scale-max"));
    m_maximum->setMaximumWidth(100);
    rangeLayout->addWidget(m_maximum);
    rangeLayout->addStretch(1);
    previewLayout->addWidget(rangeRow);
    m_discrete = new QCheckBox(QStringLiteral("离散分段（区间取常量色）"), previewCard);
    m_discrete->setObjectName(QStringLiteral("vgmax-color-scale-discrete"));
    previewLayout->addWidget(m_discrete);

    auto* presetCard = AddCard(QStringLiteral("vgmax-color-scale-preset-card"));
    auto* presetLayout = qobject_cast<QVBoxLayout*>(presetCard->layout());
    presetLayout->addWidget(new QLabel(QStringLiteral("内置色标预设"), presetCard));
    auto* presetGrid = new QGridLayout;
    presetGrid->setContentsMargins(0, 0, 0, 0);
    presetGrid->setSpacing(6);
    int index = 0;
    for (const auto& preset : VgmaxPalettePresets()) {
        auto* button = new QPushButton(preset.name, presetCard);
        button->setObjectName(QStringLiteral("vgmax-color-scale-preset-") + preset.id);
        button->setProperty("uiMode", true);
        button->setCheckable(true);
        button->setToolTip(preset.description);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QPushButton::clicked, this,
            [this, id = preset.id] { ApplyPreset(id); });
        m_presetButtons.insert(preset.id, button);
        presetGrid->addWidget(button, index / 3, index % 3);
        ++index;
    }
    presetLayout->addLayout(presetGrid);

    auto* stopsCard = AddCard(QStringLiteral("vgmax-color-scale-stops-card"));
    auto* stopsLayout = qobject_cast<QVBoxLayout*>(stopsCard->layout());
    stopsLayout->addWidget(new QLabel(QStringLiteral("颜色停点"), stopsCard));
    m_stops = new QListWidget(stopsCard);
    m_stops->setObjectName(QStringLiteral("vgmax-color-scale-stops"));
    m_stops->setMinimumHeight(110);
    m_stops->setMaximumHeight(170);
    StyleDarkList(m_stops);
    stopsLayout->addWidget(m_stops);
    auto* editRow = new QHBoxLayout;
    editRow->setContentsMargins(0, 0, 0, 0);
    editRow->setSpacing(6);
    editRow->addWidget(new QLabel(QStringLiteral("值"), stopsCard));
    m_value = new QLineEdit(stopsCard);
    m_value->setObjectName(QStringLiteral("vgmax-color-scale-value"));
    m_value->setMaximumWidth(110);
    editRow->addWidget(m_value);
    m_swatch = new QWidget(stopsCard);
    m_swatch->setObjectName(QStringLiteral("vgmax-color-scale-swatch"));
    m_swatch->setFixedSize(48, 22);
    editRow->addWidget(m_swatch);
    m_color = new QPushButton(QStringLiteral("颜色…"), stopsCard);
    m_color->setObjectName(QStringLiteral("vgmax-color-scale-color"));
    m_color->setProperty("uiCompact", true);
    editRow->addWidget(m_color);
    editRow->addStretch(1);
    stopsLayout->addLayout(editRow);
    auto* buttonRow = new QHBoxLayout;
    buttonRow->setContentsMargins(0, 0, 0, 0);
    buttonRow->setSpacing(6);
    auto* add = new QPushButton(QStringLiteral("添加停点"), stopsCard);
    add->setObjectName(QStringLiteral("vgmax-color-scale-add"));
    m_remove = new QPushButton(QStringLiteral("删除停点"), stopsCard);
    m_remove->setObjectName(QStringLiteral("vgmax-color-scale-remove"));
    buttonRow->addWidget(add);
    buttonRow->addWidget(m_remove);
    buttonRow->addStretch(1);
    stopsLayout->addLayout(buttonRow);

    auto* cancel = AddFooterButton(QStringLiteral("取消"), false,
        QStringLiteral("vgmax-color-scale-cancel"));
    auto* apply = AddFooterButton(QStringLiteral("应用"), true,
        QStringLiteral("vgmax-color-scale-apply"));
    connect(cancel, &QPushButton::clicked, this, &QDialog::hide);
    connect(apply, &QPushButton::clicked, this, [this] { Apply(); });
    connect(m_stops, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_syncing || row < 0) return;
        m_selected = row;
        SyncEditors();
    });
    connect(m_minimum, &QLineEdit::editingFinished, this, [this] {
        bool ok = false;
        const double value = m_minimum->text().trimmed().toDouble(&ok);
        if (!ok || !std::isfinite(value) || value >= m_band.maximum) {
            m_minimum->setText(ValueText(m_band.minimum));
            return;
        }
        m_band.minimum = value;
        RefreshStops();
        RefreshPreview();
    });
    connect(m_maximum, &QLineEdit::editingFinished, this, [this] {
        bool ok = false;
        const double value = m_maximum->text().trimmed().toDouble(&ok);
        if (!ok || !std::isfinite(value) || value <= m_band.minimum) {
            m_maximum->setText(ValueText(m_band.maximum));
            return;
        }
        m_band.maximum = value;
        RefreshStops();
        RefreshPreview();
    });
    connect(m_discrete, &QCheckBox::toggled, this, [this](bool checked) {
        m_band.discrete = checked;
        RefreshPreview();
    });
    connect(add, &QPushButton::clicked, this, [this] { AddStop(); });
    connect(m_remove, &QPushButton::clicked, this, [this] { RemoveStop(); });
    connect(m_color, &QPushButton::clicked, this, [this] { PickStopColor(); });
    connect(m_value, &QLineEdit::editingFinished, this, [this] {
        if (m_syncing || m_selected < 0 || m_selected >= m_band.stops.size()) return;
        bool ok = false;
        const double value = m_value->text().trimmed().toDouble(&ok);
        if (!ok || !std::isfinite(value)) {
            SyncEditors();
            return;
        }
        const double span = m_band.maximum > m_band.minimum
            ? m_band.maximum - m_band.minimum : 1.0;
        const double position = std::clamp((value - m_band.minimum) / span, 0.0, 1.0);
        auto stop = m_band.stops.at(m_selected);
        stop.position = position;
        m_band.stops.removeAt(m_selected);
        m_band.stops.append(stop);
        m_band.Normalize();
        m_selected = 0;
        for (int index = 0; index < m_band.stops.size(); ++index)
            if (std::abs(m_band.stops.at(index).position - position) < 1e-12) {
                m_selected = index;
                break;
            }
        RefreshStops();
        RefreshPreview();
    });
}

void VgmaxColorScaleDialog::SetBand(const VgmaxBandModel& band)
{
    m_band = band;
    m_band.Normalize();
    m_presetId.clear();
    m_selected = 0;
    RefreshPresetButtons();
    RefreshStops();
    RefreshPreview();
}

void VgmaxColorScaleDialog::ApplyPreset(const QString& presetId)
{
    const auto* preset = FindVgmaxPalettePreset(presetId);
    if (!preset) return;
    m_band.ApplyPreset(*preset);
    m_presetId = presetId;
    m_selected = 0;
    RefreshPresetButtons();
    RefreshStops();
    RefreshPreview();
}

void VgmaxColorScaleDialog::RefreshPresetButtons()
{
    for (auto it = m_presetButtons.begin(); it != m_presetButtons.end(); ++it) {
        const QSignalBlocker blocker(it.value());
        it.value()->setChecked(it.key() == m_presetId);
    }
}

double VgmaxColorScaleDialog::ValueAt(int index) const
{
    if (index < 0 || index >= m_band.stops.size()) return m_band.minimum;
    const double span = m_band.maximum > m_band.minimum
        ? m_band.maximum - m_band.minimum : 1.0;
    return m_band.minimum + m_band.stops.at(index).position * span;
}

QString VgmaxColorScaleDialog::ValueText(double value) const
{
    return QString::number(value, 'g', 6);
}

void VgmaxColorScaleDialog::RefreshStops()
{
    if (!m_stops) return;
    const QSignalBlocker blocker(m_stops);
    m_stops->clear();
    for (const auto& stop : m_band.stops) {
        auto* item = new QListWidgetItem(m_stops);
        item->setText(QStringLiteral("%1 · %2")
            .arg(ValueText(m_band.minimum + stop.position * (m_band.maximum - m_band.minimum)),
                stop.color.name(QColor::HexRgb).toUpper()));
        QPixmap swatch(16, 16);
        swatch.fill(VgmaxDialog::AuditColor(stop.color));
        item->setIcon(QIcon(swatch));
    }
    m_selected = std::clamp(m_selected, 0, std::max(0, m_band.stops.size() - 1));
    m_stops->setCurrentRow(m_band.stops.isEmpty() ? -1 : m_selected);
    SyncEditors();
}

void VgmaxColorScaleDialog::SyncEditors()
{
    m_syncing = true;
    m_minimum->setText(ValueText(m_band.minimum));
    m_maximum->setText(ValueText(m_band.maximum));
    {
        const QSignalBlocker blocker(m_discrete);
        m_discrete->setChecked(m_band.discrete);
    }
    const bool hasStop = m_selected >= 0 && m_selected < m_band.stops.size();
    m_value->setEnabled(hasStop);
    m_color->setEnabled(hasStop);
    m_remove->setEnabled(m_band.stops.size() > 2);
    if (hasStop) {
        m_value->setText(ValueText(ValueAt(m_selected)));
        StyleColorSwatch(m_swatch, m_band.stops.at(m_selected).color);
    } else {
        m_value->clear();
    }
    m_syncing = false;
}

void VgmaxColorScaleDialog::RefreshPreview()
{
    if (!m_preview) return;
    m_band.ApplyToPreview(*m_preview);
    m_preview->update();
}

void VgmaxColorScaleDialog::AddStop()
{
    double bestFrom = 0.0;
    double bestTo = 1.0;
    double bestGap = -1.0;
    double previous = 0.0;
    for (int index = 0; index < m_band.stops.size(); ++index) {
        const double position = m_band.stops.at(index).position;
        if (position - previous > bestGap) {
            bestGap = position - previous;
            bestFrom = previous;
            bestTo = position;
        }
        previous = position;
    }
    if (1.0 - previous > bestGap) {
        bestGap = 1.0 - previous;
        bestFrom = previous;
        bestTo = 1.0;
    }
    if (bestGap <= 1e-9) return;
    const double position = (bestFrom + bestTo) * 0.5;
    const double span = m_band.maximum > m_band.minimum
        ? m_band.maximum - m_band.minimum : 1.0;
    VgmaxBandStopModel stop;
    stop.position = position;
    stop.color = m_band.ColorAt(m_band.minimum + position * span);
    m_band.stops.append(stop);
    m_band.Normalize();
    for (int index = 0; index < m_band.stops.size(); ++index)
        if (std::abs(m_band.stops.at(index).position - position) < 1e-12) {
            m_selected = index;
            break;
        }
    m_presetId.clear();
    RefreshPresetButtons();
    RefreshStops();
    RefreshPreview();
}

void VgmaxColorScaleDialog::RemoveStop()
{
    if (m_band.stops.size() <= 2 || m_selected < 0 || m_selected >= m_band.stops.size()) return;
    m_band.stops.removeAt(m_selected);
    m_selected = std::clamp(m_selected, 0, m_band.stops.size() - 1);
    m_presetId.clear();
    RefreshPresetButtons();
    RefreshStops();
    RefreshPreview();
}

void VgmaxColorScaleDialog::PickStopColor()
{
    if (m_selected < 0 || m_selected >= m_band.stops.size()) return;
    const QPointer<VgmaxColorScaleDialog> self(this);
    const int index = m_selected;
    // 取色器挂到宿主工作台（截图叠层可识别），而不是本弹窗自身。
    QWidget* owner = parentWidget() ? parentWidget()->window() : nullptr;
    VgmaxColorPicker::ShowFor(owner, m_band.stops.at(index).color, true,
        [self, index](const QColor& color) {
            if (!self || index < 0 || index >= self->m_band.stops.size()) return;
            self->m_band.stops[index].color = color;
            self->m_presetId.clear();
            self->RefreshPresetButtons();
            self->RefreshStops();
            self->RefreshPreview();
        });
}

void VgmaxColorScaleDialog::Apply()
{
    auto state = m_band.ToJson();
    state["preset"] = m_presetId;
    if (onApply) {
        onApply(state);
        SetStatus(QStringLiteral("已应用色标（%1 个停点）。").arg(m_band.stops.size()));
    } else {
        // 独立打开时没有绑定的结果目标；如实说明，不伪造下发成功。
        SetStatus(QStringLiteral("当前没有绑定色标目标（界面预览）。"));
    }
}

QJsonObject VgmaxColorScaleDialog::GetStateForTest() const
{
    QJsonArray values;
    for (int index = 0; index < m_band.stops.size(); ++index) values.append(ValueAt(index));
    return {{"preset", m_presetId}, {"stopCount", m_band.stops.size()},
        {"minimum", m_band.minimum}, {"maximum", m_band.maximum},
        {"discrete", m_band.discrete}, {"selected", m_selected},
        {"previewMode", static_cast<int>(m_preview ? m_preview->GetMode()
                                                   : VgmaxBandMode::Continuous)},
        {"values", values}, {"band", m_band.ToJson()}};
}
}
