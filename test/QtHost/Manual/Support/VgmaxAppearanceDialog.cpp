// 测试用途：VGMAX 对象外观弹窗实现；零件/ROI 走既有 Host 动作，表面只读诚实边界。
#include "VgmaxAppearanceDialog.h"
#include "VgmaxColorPicker.h"
#include "VgmaxColorSystem.h"
#include "App/TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Support/JsonInput.h"
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLayoutItem>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>
#include <cmath>
#include <exception>

namespace Manual {
namespace {
QString Compact(const QJsonObject& value)
{
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
}
QString TypeName(const QString& kind)
{
    if (kind == QLatin1String("part")) return QStringLiteral("零件");
    if (kind == QLatin1String("roi")) return QStringLiteral("区域 ROI");
    if (kind == QLatin1String("surface")) return QStringLiteral("表面");
    return QStringLiteral("对象");
}
}

VgmaxAppearanceDialog::VgmaxAppearanceDialog(QWidget* parent)
    : VgmaxDialog(QStringLiteral("外观与颜色"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 460, 360})
{
    setObjectName(QStringLiteral("vgmaxAppearanceDialog"));
    setAttribute(Qt::WA_DeleteOnClose, false);
    auto* summaryCard = AddCard(QStringLiteral("vgmax-appearance-summary-card"));
    // 示例卡片按内容高度收紧，避免与内容卡平分纵向空间产生标题空洞。
    summaryCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* summaryLayout = qobject_cast<QVBoxLayout*>(summaryCard->layout());
    m_heading = new QLabel(summaryCard);
    m_heading->setObjectName(QStringLiteral("vgmax-appearance-heading"));
    m_heading->setProperty("prototypeGroupTitle", true);
    m_heading->setWordWrap(true);
    summaryLayout->addWidget(m_heading);
    m_summary = new QLabel(summaryCard);
    m_summary->setObjectName(QStringLiteral("vgmax-appearance-summary"));
    m_summary->setWordWrap(true);
    m_summary->setProperty("mutedText", true);
    summaryLayout->addWidget(m_summary);
    m_content = AddCard(QStringLiteral("vgmax-appearance-content-card"));
    m_contentLayout = qobject_cast<QVBoxLayout*>(m_content->layout());
    Body()->addStretch(1);
    m_apply = AddFooterButton(QStringLiteral("应用外观"), true,
        QStringLiteral("vgmax-appearance-apply"));
    auto* close = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-appearance-close"));
    connect(close, &QPushButton::clicked, this, &QDialog::hide);
    connect(m_apply, &QPushButton::clicked, this, [this] { Apply(); });
    m_apply->setEnabled(false);
    resize(480, 460);
}

VgmaxAppearanceDialog::~VgmaxAppearanceDialog() = default;

VgmaxAppearanceDialog* VgmaxAppearanceDialog::ShowForNode(TestWindow& window,
    const QJsonObject& node, const QString& sourceId)
{
    auto* dialog = dynamic_cast<VgmaxAppearanceDialog*>(
        window.findChild<QWidget*>(QStringLiteral("vgmaxAppearanceDialog")));
    if (!dialog) dialog = new VgmaxAppearanceDialog(&window);
    dialog->SetTarget(node, sourceId);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    return dialog;
}

void VgmaxAppearanceDialog::SetTarget(const QJsonObject& node, const QString& sourceId)
{
    m_node = node;
    m_sourceId = sourceId.isEmpty() ? node["sourceDatasetId"].toString() : sourceId;
    m_kind = node["kind"].toString();
    // 原始数据图节点可能没有 kind：按稳定 id 前缀归一，避免只读/可调分支走错。
    if (m_kind.isEmpty()) {
        const auto id = node["id"].toString();
        if (id.startsWith(QStringLiteral("surface:"))) m_kind = QStringLiteral("surface");
        else if (id.startsWith(QStringLiteral("roi:"))) m_kind = QStringLiteral("roi");
        else if (id.startsWith(QStringLiteral("part:")) && node["binding"].isObject())
            m_kind = QStringLiteral("part");
    }
    m_color = QColor(QStringLiteral("#315f9d"));
    m_opacity = m_kind == QLatin1String("part") ? 0.85 : 1.0;
    m_volumeEnabled = false;
    m_colourByObject = false;
    m_archived = node["isArchived"].toBool();
    m_boundaryValue = QStringLiteral("Default");
    auto* owner = dynamic_cast<TestWindow*>(parentWidget());
    if (m_kind == QLatin1String("part") && owner) {
        // 当前颜色/不透明度从零件目录观察状态读取；目录未生成时保留默认值。
        auto* part = owner->GetModule(QStringLiteral("Part"));
        const auto observed = part ? part->GetObservedState() : QJsonObject{};
        const auto key = Compact(node["binding"].toObject());
        for (const auto& value : observed["parts"].toArray()) {
            const auto entry = value.toObject();
            if (Compact(entry["binding"].toObject()) != key) continue;
            m_color = ColorFromJson(entry["colorRGBA"], m_color);
            m_opacity = entry["opacity"].toDouble(0.85);
            break;
        }
    } else if (m_kind == QLatin1String("roi") && owner) {
        const auto session = owner->GetSession();
        const auto ref = node["ref"].toString();
        if (session && !ref.isEmpty()) {
            try {
                if (const auto descriptor = session->GetRoiDescriptor(GetRef(ref))) {
                    if (descriptor->metadata.presentation) {
                        const auto& presentation = *descriptor->metadata.presentation;
                        m_color = QColor::fromRgbF(presentation.colour[0],
                            presentation.colour[1], presentation.colour[2]);
                        m_opacity = presentation.opacityScale;
                        m_volumeEnabled = presentation.volumeEnabled;
                        m_colourByObject = presentation.isColourByObject;
                        m_boundaryValue = presentation.boundary == RoiBoundaryDisplay::AllOnTop
                            ? QStringLiteral("AllOnTop")
                            : presentation.boundary == RoiBoundaryDisplay::Off
                                ? QStringLiteral("Off") : QStringLiteral("Default");
                    }
                }
            } catch (const std::exception&) {
                // 预览或无效引用：保留默认外观，不中断弹窗。
            }
        }
    }
    Rebuild();
}

void VgmaxAppearanceDialog::ClearContent()
{
    m_swatch = nullptr;
    m_colorButton = nullptr;
    m_opacitySlider = nullptr;
    m_opacityValue = nullptr;
    m_boundary = nullptr;
    m_volume = nullptr;
    m_byObject = nullptr;
    m_badge = nullptr;
    m_note = nullptr;
    if (!m_contentLayout) return;
    // 同步删除：切换目标时旧控件不得以同名隐藏控件残留，findChild 必须只命中新控件。
    while (QLayoutItem* item = m_contentLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}

QString VgmaxAppearanceDialog::NodeTitle() const
{
    for (const auto* key : {"title", "name", "label"}) {
        const auto value = m_node[key].toString();
        if (!value.isEmpty()) return value;
    }
    return QStringLiteral("未命名对象");
}

QString VgmaxAppearanceDialog::NodeRef() const
{
    if (m_kind == QLatin1String("part")) {
        const auto binding = m_node["binding"].toObject();
        if (!binding.isEmpty()) return Compact(binding);
    }
    const auto ref = m_node["ref"].toString();
    if (!ref.isEmpty()) return ref;
    const auto id = m_node["id"].toString();
    if (id.startsWith(QStringLiteral("surface:"))) return id.mid(8);
    return {};
}

QString VgmaxAppearanceDialog::NodeStatus() const
{
    QStringList parts;
    const auto status = m_node["status"].toString();
    if (!status.isEmpty()) parts << status;
    if (m_node["isVisible"].isBool()) parts << (m_node["isVisible"].toBool()
        ? QStringLiteral("可见") : QStringLiteral("已隐藏"));
    if (m_node["isArchived"].toBool()) parts << QStringLiteral("已归档");
    if (m_node["preview"].toBool()) parts << QStringLiteral("界面预览");
    return parts.join(QStringLiteral(" · "));
}

void VgmaxAppearanceDialog::Rebuild()
{
    ClearContent();
    m_heading->setText(NodeTitle());
    QStringList lines;
    lines << QStringLiteral("类型：") + TypeName(m_kind);
    if (!m_sourceId.isEmpty()) lines << QStringLiteral("数据源：") + m_sourceId;
    const auto ref = NodeRef();
    if (!ref.isEmpty() && m_kind != QLatin1String("part"))
        lines << QStringLiteral("引用：") + ref;
    const auto status = NodeStatus();
    if (!status.isEmpty()) lines << QStringLiteral("状态：") + status;
    m_summary->setText(lines.join(QLatin1Char('\n')));
    if (m_kind == QLatin1String("part")) AddPartControls();
    else if (m_kind == QLatin1String("roi")) AddRoiControls();
    else AddSurfaceReadOnly();
    m_apply->setVisible(m_kind != QLatin1String("surface"));
    RefreshSwatch();
}

void VgmaxAppearanceDialog::AddPartControls()
{
    auto* colorRow = new QWidget(m_content);
    auto* colorLayout = new QHBoxLayout(colorRow);
    colorLayout->setContentsMargins(0, 0, 0, 0);
    colorLayout->setSpacing(8);
    colorLayout->addWidget(new QLabel(QStringLiteral("显示颜色"), colorRow));
    m_swatch = new QWidget(colorRow);
    m_swatch->setObjectName(QStringLiteral("vgmax-appearance-swatch"));
    m_swatch->setFixedSize(48, 22);
    colorLayout->addWidget(m_swatch);
    m_colorButton = new QPushButton(QStringLiteral("选择颜色…"), colorRow);
    m_colorButton->setObjectName(QStringLiteral("vgmax-appearance-color"));
    m_colorButton->setProperty("uiCompact", true);
    colorLayout->addWidget(m_colorButton);
    colorLayout->addStretch(1);
    m_contentLayout->addWidget(colorRow);

    auto* opacityRow = new QWidget(m_content);
    auto* opacityLayout = new QHBoxLayout(opacityRow);
    opacityLayout->setContentsMargins(0, 0, 0, 0);
    opacityLayout->setSpacing(8);
    opacityLayout->addWidget(new QLabel(QStringLiteral("不透明度"), opacityRow));
    m_opacitySlider = new QSlider(Qt::Horizontal, opacityRow);
    m_opacitySlider->setObjectName(QStringLiteral("vgmax-appearance-opacity"));
    m_opacitySlider->setRange(0, 10000);
    m_opacitySlider->setValue(qRound(m_opacity * 10000));
    opacityLayout->addWidget(m_opacitySlider, 1);
    m_opacityValue = new QLabel(opacityRow);
    m_opacityValue->setObjectName(QStringLiteral("vgmax-appearance-opacity-value"));
    m_opacityValue->setText(QString::number(m_opacity, 'f', 2));
    opacityLayout->addWidget(m_opacityValue);
    m_contentLayout->addWidget(opacityRow);

    m_note = new QLabel(QStringLiteral(
        "零件暂不提供独立的边界/面片显示参数；此处只调整显示颜色与不透明度。"), m_content);
    m_note->setObjectName(QStringLiteral("vgmax-appearance-part-note"));
    m_note->setWordWrap(true);
    m_note->setProperty("mutedText", true);
    m_contentLayout->addWidget(m_note);

    connect(m_colorButton, &QPushButton::clicked, this, [this] { PickColor(); });
    connect(m_opacitySlider, &QSlider::valueChanged, this, [this](int value) {
        m_opacity = value / 10000.0;
        if (m_opacityValue) m_opacityValue->setText(QString::number(m_opacity, 'f', 2));
    });
    const bool hasBinding = m_node["binding"].isObject()
        && !m_node["binding"].toObject().isEmpty();
    m_apply->setEnabled(hasBinding);
    m_apply->setToolTip(hasBinding ? QString()
        : QStringLiteral("当前对象没有可下发的零件绑定（界面预览）。"));
}

void VgmaxAppearanceDialog::AddRoiControls()
{
    auto* colorRow = new QWidget(m_content);
    auto* colorLayout = new QHBoxLayout(colorRow);
    colorLayout->setContentsMargins(0, 0, 0, 0);
    colorLayout->setSpacing(8);
    colorLayout->addWidget(new QLabel(QStringLiteral("显示颜色"), colorRow));
    m_swatch = new QWidget(colorRow);
    m_swatch->setObjectName(QStringLiteral("vgmax-appearance-swatch"));
    m_swatch->setFixedSize(48, 22);
    colorLayout->addWidget(m_swatch);
    m_colorButton = new QPushButton(QStringLiteral("选择颜色…"), colorRow);
    m_colorButton->setObjectName(QStringLiteral("vgmax-appearance-color"));
    m_colorButton->setProperty("uiCompact", true);
    colorLayout->addWidget(m_colorButton);
    colorLayout->addStretch(1);
    m_contentLayout->addWidget(colorRow);

    auto* opacityRow = new QWidget(m_content);
    auto* opacityLayout = new QHBoxLayout(opacityRow);
    opacityLayout->setContentsMargins(0, 0, 0, 0);
    opacityLayout->setSpacing(8);
    opacityLayout->addWidget(new QLabel(QStringLiteral("不透明度"), opacityRow));
    m_opacitySlider = new QSlider(Qt::Horizontal, opacityRow);
    m_opacitySlider->setObjectName(QStringLiteral("vgmax-appearance-opacity"));
    m_opacitySlider->setRange(0, 10000);
    m_opacitySlider->setValue(qRound(m_opacity * 10000));
    opacityLayout->addWidget(m_opacitySlider, 1);
    m_opacityValue = new QLabel(opacityRow);
    m_opacityValue->setObjectName(QStringLiteral("vgmax-appearance-opacity-value"));
    m_opacityValue->setText(QString::number(m_opacity, 'f', 2));
    opacityLayout->addWidget(m_opacityValue);
    m_contentLayout->addWidget(opacityRow);

    auto* boundaryRow = new QWidget(m_content);
    auto* boundaryLayout = new QHBoxLayout(boundaryRow);
    boundaryLayout->setContentsMargins(0, 0, 0, 0);
    boundaryLayout->setSpacing(8);
    boundaryLayout->addWidget(new QLabel(QStringLiteral("边界显示"), boundaryRow));
    m_boundary = new QComboBox(boundaryRow);
    m_boundary->setObjectName(QStringLiteral("vgmax-appearance-boundary"));
    m_boundary->addItem(QStringLiteral("默认边界"), QStringLiteral("Default"));
    m_boundary->addItem(QStringLiteral("始终置顶"), QStringLiteral("AllOnTop"));
    m_boundary->addItem(QStringLiteral("隐藏边界"), QStringLiteral("Off"));
    const int boundaryIndex = m_boundary->findData(m_boundaryValue);
    if (boundaryIndex >= 0) m_boundary->setCurrentIndex(boundaryIndex);
    boundaryLayout->addWidget(m_boundary, 1);
    m_contentLayout->addWidget(boundaryRow);

    m_volume = new QCheckBox(QStringLiteral("显示体渲染叠加"), m_content);
    m_volume->setObjectName(QStringLiteral("vgmax-appearance-volume"));
    m_volume->setChecked(m_volumeEnabled);
    m_contentLayout->addWidget(m_volume);
    m_byObject = new QCheckBox(QStringLiteral("按对象自动配色"), m_content);
    m_byObject->setObjectName(QStringLiteral("vgmax-appearance-byobject"));
    m_byObject->setChecked(m_colourByObject);
    m_contentLayout->addWidget(m_byObject);

    connect(m_colorButton, &QPushButton::clicked, this, [this] { PickColor(); });
    connect(m_opacitySlider, &QSlider::valueChanged, this, [this](int value) {
        m_opacity = value / 10000.0;
        if (m_opacityValue) m_opacityValue->setText(QString::number(m_opacity, 'f', 2));
    });
    connect(m_byObject, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_colorButton) m_colorButton->setEnabled(!checked);
        if (m_swatch) m_swatch->setEnabled(!checked);
    });
    if (m_colorButton) m_colorButton->setEnabled(!m_colourByObject);
    if (m_swatch) m_swatch->setEnabled(!m_colourByObject);

    const auto ref = m_node["ref"].toString();
    const bool editable = !ref.isEmpty() && !m_archived;
    m_apply->setEnabled(editable);
    m_apply->setToolTip(editable ? QString() : m_archived
        ? QStringLiteral("归档区域不可修改显示外观。")
        : QStringLiteral("当前对象没有可下发的区域引用（界面预览）。"));
}

void VgmaxAppearanceDialog::AddSurfaceReadOnly()
{
    m_badge = new QLabel(QStringLiteral("只读"), m_content);
    m_badge->setObjectName(QStringLiteral("vgmax-appearance-readonly-badge"));
    m_badge->setProperty("readonlyBadge", true);
    m_contentLayout->addWidget(m_badge);
    m_note = new QLabel(QStringLiteral(
        "表面网格颜色由当前主题统一管理，当前 SDK 暂不支持单表面自定义着色。"), m_content);
    m_note->setObjectName(QStringLiteral("vgmax-appearance-readonly-note"));
    m_note->setWordWrap(true);
    m_note->setProperty("mutedText", true);
    m_contentLayout->addWidget(m_note);
    m_apply->setEnabled(false);
    m_apply->setToolTip(QStringLiteral("表面颜色由主题统一管理，不提供写入口。"));
}

void VgmaxAppearanceDialog::RefreshSwatch()
{
    if (m_swatch) StyleColorSwatch(m_swatch, m_color);
}

void VgmaxAppearanceDialog::PickColor()
{
    const QPointer<VgmaxAppearanceDialog> self(this);
    QWidget* owner = parentWidget() ? parentWidget()->window() : nullptr;
    VgmaxColorPicker::ShowFor(owner, m_color, false, [self](const QColor& color) {
        if (!self) return;
        self->m_color = color;
        self->RefreshSwatch();
    });
}

void VgmaxAppearanceDialog::Apply()
{
    auto* owner = dynamic_cast<TestWindow*>(parentWidget());
    if (!owner) return;
    const QPointer<VgmaxAppearanceDialog> self(this);
    if (m_kind == QLatin1String("part")) {
        const auto binding = m_node["binding"].toObject();
        if (binding.isEmpty()) {
            SetStatus(QStringLiteral("当前对象没有可下发的零件绑定。"), true);
            return;
        }
        const QJsonObject params{{"target", binding}, {"expectedCatalogRevision", "current"},
            {"opacity", m_opacity}, {"colorRGBA", ColorToJson(m_color, true)}};
        SetStatus(QStringLiteral("正在应用零件外观…"));
        owner->InvokeHostAction(QStringLiteral("part"), QStringLiteral("SetState"), params,
            [self](const QString& status, const QJsonObject& result) {
                if (!self) return;
                const auto message = result.value("message").toString();
                if (status == QLatin1String("Succeeded"))
                    self->SetStatus(QStringLiteral("已应用零件外观。"));
                else self->SetStatus(message.isEmpty()
                    ? QStringLiteral("应用失败：") + status : message, true);
            });
        return;
    }
    if (m_kind == QLatin1String("roi")) {
        const auto ref = m_node["ref"].toString();
        if (ref.isEmpty() || m_archived) {
            SetStatus(QStringLiteral("当前区域没有可下发的引用或已归档。"), true);
            return;
        }
        const bool byObject = m_byObject && m_byObject->isChecked();
        const QJsonObject params{{"roi", ref},
            {"volumeEnabled", m_volume && m_volume->isChecked()},
            {"colourByObject", byObject}, {"colourExplicit", !byObject},
            {"roiColour", ColorToJson(m_color)}, {"roiOpacity", m_opacity},
            {"boundaryDisplay", m_boundary ? m_boundary->currentData().toString()
                                           : QStringLiteral("Default")}};
        SetStatus(QStringLiteral("正在应用区域外观…"));
        owner->InvokeHostAction(QStringLiteral("roi"), QStringLiteral("SetPresentation"), params,
            [self](const QString& status, const QJsonObject& result) {
                if (!self) return;
                const auto message = result.value("message").toString();
                if (status == QLatin1String("Succeeded"))
                    self->SetStatus(QStringLiteral("已应用区域外观。"));
                else self->SetStatus(message.isEmpty()
                    ? QStringLiteral("应用失败：") + status : message, true);
            });
    }
}

QJsonObject VgmaxAppearanceDialog::GetStateForTest() const
{
    return {{"kind", m_kind}, {"title", NodeTitle()}, {"readOnly", IsReadOnlyForTest()},
        {"hasTarget", m_kind == QLatin1String("part")
            ? m_node["binding"].isObject() && !m_node["binding"].toObject().isEmpty()
            : !m_node["ref"].toString().isEmpty()},
        {"applyHidden", m_apply ? m_apply->isHidden() : true},
        {"applyEnabled", m_apply ? m_apply->isEnabled() : false},
        {"color", m_color.name(QColor::HexRgb)}, {"opacity", m_opacity},
        {"boundary", m_boundary ? m_boundary->currentData().toString() : QString()},
        {"badge", m_badge ? m_badge->text() : QString()},
        {"note", m_note ? m_note->text() : QString()},
        {"summary", m_summary ? m_summary->text() : QString()}};
}
}
