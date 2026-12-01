// 测试用途：色标编辑弹窗实现；VGMAX 暗色卡片 + 实时色带预览 + 内置预设。
#include "ColorLegendEditor.h"
#include "ParameterEditor.h"
#include "VgmaxBandPreview.h"
#include "VgmaxColorSystem.h"
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonValue>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QVBoxLayout>
#include <QWidget>
#include <exception>
#include <utility>

namespace Manual {
ColorLegendEditor::ColorLegendEditor(QString module, QString action, QJsonObject parameters,
    std::function<void(QJsonObject)> submit, QWidget* parent)
    : VgmaxDialog(QStringLiteral("色标"), parent,
          VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 460, 540}),
      m_module(std::move(module)), m_action(std::move(action)),
      m_parameters(std::move(parameters))
{
    setObjectName(QStringLiteral("colorLegendEditor"));
    setAttribute(Qt::WA_DeleteOnClose, true);
    // 标题不显示修订哈希；用结果类别说明当前编辑对象。
    const auto ref = m_parameters[m_module == QLatin1String("Alignment")
        ? QStringLiteral("deviation") : QStringLiteral("result")].toString();
    setWindowTitle(ref.isEmpty() ? QStringLiteral("色标")
                                 : QStringLiteral("色标 · 当前结果"));
    resize(460, 620);

    auto* summaryCard = AddCard(QStringLiteral("colorLegendSummary"));
    auto* summaryLayout = qobject_cast<QVBoxLayout*>(summaryCard->layout());
    m_applied = new QLabel(summaryCard);
    m_applied->setWordWrap(true);
    m_applied->setProperty("mutedText", true);
    summaryLayout->addWidget(m_applied);
    m_preview = new VgmaxBandPreview(summaryCard);
    m_preview->setObjectName(QStringLiteral("colorLegendPreview"));
    m_preview->setMinimumHeight(44);
    summaryLayout->addWidget(m_preview);
    auto* presetRow = new QWidget(summaryCard);
    auto* presetLayout = new QGridLayout(presetRow);
    presetLayout->setContentsMargins(0, 0, 0, 0);
    presetLayout->setSpacing(4);
    int presetIndex = 0;
    for (const auto& preset : VgmaxPalettePresets()) {
        auto* button = new QPushButton(preset.name, presetRow);
        button->setObjectName(QStringLiteral("colorLegendPreset-") + preset.id);
        button->setProperty("uiMode", true);
        button->setToolTip(preset.description);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QPushButton::clicked, this,
            [this, id = preset.id] { ApplyPreset(id); });
        presetLayout->addWidget(button, presetIndex / 3, presetIndex % 3);
        ++presetIndex;
    }
    summaryLayout->addWidget(presetRow);

    m_editor = new ParameterEditor(m_module, m_action, {}, m_parameters, m_parameters, this);
    m_editor->setObjectName(QStringLiteral("colorLegendParameters"));
    Body()->addWidget(m_editor, 1);
    m_editor->onEdited = [this] { RefreshPreview(); };

    auto* close = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("colorLegendClose"));
    auto* apply = AddFooterButton(QStringLiteral("应用到此结果"), true,
        QStringLiteral("applyColorLegend"));
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(apply, &QPushButton::clicked, this, [this, submit] {
        try {
            submit(m_editor->GetValue().toObject());
        } catch (const std::exception& error) {
            m_applied->setText(QString::fromUtf8(error.what()));
        }
    });
    RefreshPreview();
}

void ColorLegendEditor::showEvent(QShowEvent* event)
{
    // ModulePanel 已按点击位置/图例槽位计算好位置；保留它，不被基座的首次居中覆盖。
    const auto position = pos();
    VgmaxDialog::showEvent(event);
    move(position);
}

void ColorLegendEditor::SetApplied(const QString& description)
{
    if (m_applied) m_applied->setText(description);
}

void ColorLegendEditor::RefreshPreview()
{
    if (!m_preview) return;
    auto values = m_parameters;
    try {
        const auto current = m_editor ? m_editor->GetValue() : QJsonValue{};
        if (current.isObject()) {
            const auto object = current.toObject();
            for (auto it = object.begin(); it != object.end(); ++it)
                values[it.key()] = it.value();
        }
    } catch (const std::exception&) {
        // 草稿暂不完整时沿用上次参数，预览不阻塞编辑。
    }
    ApplyDisplayParametersToPreview(*m_preview, values);
}

void ColorLegendEditor::ApplyPreset(const QString& presetId)
{
    if (!m_editor) return;
    auto values = m_parameters;
    try {
        const auto current = m_editor->GetValue();
        if (current.isObject()) {
            const auto object = current.toObject();
            for (auto it = object.begin(); it != object.end(); ++it)
                values[it.key()] = it.value();
        }
    } catch (const std::exception&) {
    }
    const auto patch = PresetPatch(presetId, m_module, m_action, values);
    if (patch.isEmpty()) return;
    try {
        m_editor->SetPatch(patch);
    } catch (const std::exception& error) {
        if (m_applied) m_applied->setText(QString::fromUtf8(error.what()));
        return;
    }
    RefreshPreview();
}
}
