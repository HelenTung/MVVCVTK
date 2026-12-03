#include "TransferEditor.h"
#include "Modules/ModulePanel.h"
#include "ThemeTokens.h"
#include "VgmaxBandPreview.h"
#include "VgmaxColorPicker.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionFrame>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
namespace Manual {
namespace {
bool Numeric(const QString& raw, double& value)
{
    bool ok = false;
    value = QLocale::c().toDouble(raw.trimmed(), &ok);
    return !raw.trimmed().isEmpty() && ok && std::isfinite(value);
}
QString Number(double value)
{
    return QString::number(value, 'g', 10);
}
// 显示用：按数据范围保留合适有效位，避免 float 尾差（0.2249999866 → 0.225）。
// 模型仍保存原始双精度；只有文本确实被改动时才按用户输入重新解析。
QString ScalarText(double value)
{
    return QString::number(value, 'g', 6);
}
QString ChannelText(double value)
{
    return QString::number(value, 'g', 5);
}
QString NodeKey(bool color, int index)
{
    return QString("transfer:%1:%2").arg(color ? "color" : "opacity").arg(index);
}
bool ParseKey(const QString& key, bool& color, int& index)
{
    const auto parts = key.split(':');
    if (parts.size() != 3 || parts[0] != "transfer") return false;
    if (parts[1] != "color" && parts[1] != "opacity") return false;
    bool ok = false;
    index = parts[2].toInt(&ok);
    color = parts[1] == "color";
    return ok && index >= 0;
}
double Clamped(double value)
{
    return std::isfinite(value) ? std::min(1.0, std::max(0.0, value)) : 0.0;
}
// 全局样式未覆盖 QListWidget；暗色传输窗内的节点/梯度列表不得出现原生白底。
void StyleDarkList(QListWidget* list)
{
    if (!list) return;
    const auto& tokens = IndustrialDarkTokens();
    const auto css = [](const QColor& color) {
        return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
    };
    list->setStyleSheet(QStringLiteral(
        "QListWidget{background:%1;color:%2;border:1px solid %3;border-radius:2px;}"
        "QListWidget::item{min-height:18px;}"
        "QListWidget::item:selected{background:%4;color:%5;}")
        .arg(css(tokens.inputSurface))
        .arg(css(tokens.text))
        .arg(css(tokens.divider))
        .arg(css(tokens.selected))
        .arg(css(tokens.text)));
}
// 在统一节点列表上按标量线性插值颜色；两端外推取端点。
TransferEditor::Node InterpolatedNode(const std::vector<TransferEditor::Node>& nodes, double scalar)
{
    if (nodes.empty()) return {scalar, 0, 0, 0, 0};
    if (scalar <= nodes.front().scalar) {
        auto node = nodes.front();
        node.scalar = scalar;
        return node;
    }
    if (scalar >= nodes.back().scalar) {
        auto node = nodes.back();
        node.scalar = scalar;
        return node;
    }
    for (size_t index = 1; index < nodes.size(); ++index) {
        if (scalar > nodes[index].scalar) continue;
        const auto& a = nodes[index - 1];
        const auto& b = nodes[index];
        const double span = b.scalar - a.scalar;
        const double t = span > 0 ? (scalar - a.scalar) / span : 0.0;
        return {scalar, a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
            a.alpha + (b.alpha - a.alpha) * t};
    }
    auto node = nodes.back();
    node.scalar = scalar;
    return node;
}
}
TransferEditor::TransferEditor(QWidget* parent)
    : VgmaxDialog(QStringLiteral("体渲染节点"), parent,
          VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, false, true, 460, 360})
{
    setObjectName("transfer-dialog");
    setWindowTitle("体渲染节点");
    setModal(false);
    setAttribute(Qt::WA_DeleteOnClose, false);
    m_publishTimer = new QTimer(this);
    m_publishTimer->setSingleShot(true);
    m_publishTimer->setInterval(40);
    connect(m_publishTimer, &QTimer::timeout, this, [this] {
        if (!m_finalPending) return;
        m_finalPending = false;
        Publish(true);
    });
    BuildUi();
    resize(660, 620);
    setMinimumSize(520, 460);
}
void TransferEditor::BuildUi()
{
    // VgmaxDialog 已提供暗色正文容器；本窗口不再自建根布局。
    auto* outer = Body();
    auto* headerRow = new QHBoxLayout;
    m_header = new QLabel(this);
    m_header->setObjectName("tf-title");
    m_header->setProperty("prototypeGroupTitle", true);
    headerRow->addWidget(m_header, 1);
    outer->addLayout(headerRow);
    m_preview = new VgmaxBandPreview(this);
    m_preview->setObjectName("tf-transfer-preview");
    m_preview->setMinimumHeight(46);
    outer->addWidget(m_preview);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("tf-body-scroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* body = new QHBoxLayout(content);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(12);
    scroll->setWidget(content);
    outer->addWidget(scroll, 1);
    auto* left = new QWidget(content);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);
    body->addWidget(left, 1);
    auto* right = new QWidget(content);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);
    body->addWidget(right, 1);
    auto* disclosure = new QToolButton(left);
    disclosure->setText("节点列表");
    disclosure->setCheckable(true);
    disclosure->setArrowType(Qt::RightArrow);
    disclosure->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    leftLayout->addWidget(disclosure);
    m_list = new QListWidget(left);
    m_list->setObjectName("tf-node-list");
    m_list->setMaximumHeight(180);
    StyleDarkList(m_list);
    m_list->hide();
    leftLayout->addWidget(m_list);
    leftLayout->addStretch(1);
    auto* properties = new QGroupBox("节点参数", right);
    properties->setObjectName("tf-node-parameters");
    properties->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* form = new QVBoxLayout(properties);
    // QGroupBox 标题占据框架上沿；留出上边距避免与标题重叠。
    form->setContentsMargins(10, 18, 10, 10);
    form->setSpacing(6);
    m_nodeTitle = new QLabel(properties);
    m_nodeTitle->setObjectName("tf-node-title");
    m_nodeTitle->setProperty("prototypeGroupTitle", true);
    form->addWidget(m_nodeTitle);
    auto* scalarRow = new QWidget(properties);
    scalarRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* scalarLayout = new QVBoxLayout(scalarRow);
    scalarLayout->setContentsMargins(0, 0, 0, 0);
    scalarLayout->setSpacing(2);
    auto* scalarLabel = new QLabel("值", scalarRow);
    m_scalar = new QLineEdit(scalarRow);
    m_scalar->setObjectName("tf-node-scalar");
    scalarLayout->addWidget(scalarLabel);
    scalarLayout->addWidget(m_scalar);
    form->addWidget(scalarRow);
    auto* rgbRow = new QWidget(properties);
    rgbRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* rgbLayout = new QVBoxLayout(rgbRow);
    rgbLayout->setContentsMargins(0, 0, 0, 0);
    rgbLayout->setSpacing(2);
    auto* rgbLabel = new QLabel("颜色 RGB", rgbRow);
    auto* rgbFields = new QHBoxLayout;
    for (int index = 0; index < 3; ++index) {
        m_rgb[index] = new QLineEdit(rgbRow);
        m_rgb[index]->setObjectName("tf-rgb-" + QString::number(index));
        auto* edit = m_rgb[index];
        edit->ensurePolished();
        QStyleOptionFrame option;
        option.initFrom(edit);
        option.lineWidth = edit->style()->pixelMetric(QStyle::PM_DefaultFrameWidth, &option, edit);
        const QSize textSize(edit->fontMetrics().horizontalAdvance(QStringLiteral("0.0017654")) + 6,
                             edit->fontMetrics().height());
        edit->setMinimumWidth(edit->style()->sizeFromContents(QStyle::CT_LineEdit, &option, textSize, edit).width());
        rgbFields->addWidget(edit, 1);
    }
    auto* picker = new QPushButton("选色…", rgbRow);
    picker->setObjectName("tf-color-picker");
    picker->setProperty("uiCompact", true);
    auto* rgbHeader = new QHBoxLayout;
    rgbHeader->addWidget(rgbLabel, 1);
    rgbHeader->addWidget(picker);
    rgbLayout->addLayout(rgbHeader);
    rgbLayout->addLayout(rgbFields);
    form->addWidget(rgbRow);
    auto* alphaRow = new QWidget(properties);
    alphaRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* alphaLayout = new QVBoxLayout(alphaRow);
    alphaLayout->setContentsMargins(0, 0, 0, 0);
    alphaLayout->setSpacing(2);
    auto* alphaLabel = new QLabel("不透明度", alphaRow);
    auto* alphaFields = new QHBoxLayout;
    m_alphaSlider = new QSlider(Qt::Horizontal, alphaRow);
    m_alphaSlider->setObjectName("tf-alpha-slider");
    m_alphaSlider->setRange(0, 10000);
    m_alpha = new QLineEdit(alphaRow);
    m_alpha->setObjectName("tf-node-alpha");
    m_alpha->setMaximumWidth(90);
    alphaFields->addWidget(m_alphaSlider, 1);
    alphaFields->addWidget(m_alpha);
    alphaLayout->addWidget(alphaLabel);
    alphaLayout->addLayout(alphaFields);
    form->addWidget(alphaRow);
    m_remove = new QPushButton("删除当前节点", properties);
    m_remove->setObjectName("tf-delete-node");
    form->addWidget(m_remove);
    rightLayout->addWidget(properties);
    auto* overall = new QGroupBox("整体不透明度", right);
    auto* overallLayout = new QHBoxLayout(overall);
    overallLayout->setContentsMargins(8, 16, 8, 8);
    m_overallSlider = new QSlider(Qt::Horizontal, overall);
    m_overallSlider->setObjectName("tf-overall-slider");
    m_overallSlider->setRange(0, 10000);
    m_overall = new QLineEdit(overall);
    m_overall->setObjectName("tf-overall-opacity");
    m_overall->setMaximumWidth(90);
    overallLayout->addWidget(m_overallSlider, 1);
    overallLayout->addWidget(m_overall);
    rightLayout->addWidget(overall);
    // 自定义梯度节点独立于灰度不透明度曲线。
    auto* gradient = new QGroupBox("梯度不透明度", right);
    auto* gradientLayout = new QVBoxLayout(gradient);
    gradientLayout->setContentsMargins(8, 16, 8, 8);
    gradientLayout->setSpacing(4);
    m_gradientOn = new QCheckBox("启用", gradient);
    m_gradientOn->setObjectName("tf-gradient-on");
    m_gradientOn->setChecked(true);
    m_gradientOn->setToolTip(QStringLiteral("添加梯度节点后应用梯度不透明度。"));
    m_gradientList = new QListWidget(gradient);
    m_gradientList->setObjectName("tf-gradient-list");
    m_gradientList->setMaximumHeight(96);
    StyleDarkList(m_gradientList);
    auto* gradientFields = new QWidget(gradient);
    auto* gradientFieldsLayout = new QHBoxLayout(gradientFields);
    gradientFieldsLayout->setContentsMargins(0, 0, 0, 0);
    gradientFieldsLayout->setSpacing(6);
    m_gradientScalar = new QLineEdit(gradientFields);
    m_gradientScalar->setObjectName("tf-gradient-scalar");
    m_gradientScalar->setPlaceholderText("梯度");
    m_gradientAlpha = new QLineEdit(gradientFields);
    m_gradientAlpha->setObjectName("tf-gradient-alpha");
    m_gradientAlpha->setPlaceholderText("不透明度");
    auto* gradientAdd = new QPushButton("添加", gradientFields);
    gradientAdd->setObjectName("tf-gradient-add");
    gradientAdd->setProperty("uiCompact", true);
    auto* gradientRemove = new QPushButton("删除", gradientFields);
    gradientRemove->setObjectName("tf-gradient-remove");
    gradientRemove->setProperty("uiCompact", true);
    gradientFieldsLayout->addWidget(m_gradientScalar, 1);
    gradientFieldsLayout->addWidget(m_gradientAlpha, 1);
    gradientFieldsLayout->addWidget(gradientAdd);
    gradientFieldsLayout->addWidget(gradientRemove);
    gradientLayout->addWidget(m_gradientOn);
    gradientLayout->addWidget(m_gradientList);
    gradientLayout->addWidget(gradientFields);
    rightLayout->addWidget(gradient);
    rightLayout->addStretch(1);
    m_error = new QLabel(this);
    m_error->setObjectName("tf-error");
    m_error->setWordWrap(true);
    m_error->hide();
    outer->addWidget(m_error);
    auto* add = new QPushButton("添加节点", this);
    add->setObjectName("tf-add-node");
    auto* close = new QPushButton("关闭", this);
    close->setObjectName("tf-close");
    Footer()->addWidget(add);
    Footer()->addWidget(close);
    connect(disclosure, &QToolButton::toggled, this, [disclosure, this](bool show) {
        m_list->setVisible(show);
        disclosure->setArrowType(show ? Qt::DownArrow : Qt::RightArrow);
    });
    connect(close, &QPushButton::clicked, this, &QDialog::hide);
    connect(add, &QPushButton::clicked, this, [this] { AddNode(); });
    connect(gradientAdd, &QPushButton::clicked, this, [this] { AddGradientNode(); });
    connect(gradientRemove, &QPushButton::clicked, this, [this] { RemoveGradientNode(); });
    connect(m_gradientOn, &QCheckBox::toggled, this, [this](bool) { Publish(true); });
    connect(m_scalar, &QLineEdit::textChanged, this, [this] { EditCurrent(); });
    connect(m_alpha, &QLineEdit::textChanged, this, [this] { EditCurrent(); });
    for (auto* edit : m_rgb) connect(edit, &QLineEdit::textChanged, this, [this] { EditCurrent(); });
    connect(m_alphaSlider, &QSlider::valueChanged, this, [this](int value) {
        m_alpha->setText(QString::number(value / 10000.0, 'g', 10));
    });
    connect(m_overallSlider, &QSlider::valueChanged, this, [this](int value) {
        m_overall->setText(QString::number(value / 10000.0, 'g', 10));
    });
    connect(m_overall, &QLineEdit::textChanged, this, [this](const QString& raw) {
        double value = 0;
        const bool ok = Numeric(raw, value) && value >= 0 && value <= 1;
        SetInvalidInput(m_overall, !ok);
        if (!ok) return;
        {
            const QSignalBlocker blocker(m_overallSlider);
            m_overallSlider->setValue(qRound(value * 10000));
        }
        const auto generation = m_contextGeneration;
        if (!CanPublish(generation)) return;
        if (onOverallOpacity) onOverallOpacity(value);
        const QPointer<TransferEditor> self(this);
        try {
            m_viewPanel->SendAction("Set", QJsonObject{{"viewId", "primary-3d"}, {"opacity", value}},
                [self, generation](const QString& status, const QJsonObject& result) {
                    if (!self || !self->CanPublish(generation) || status == "Succeeded" || status == "Observed") return;
                    self->ShowBackendError("后端未接受整体不透明度。");
                    std::cout << "TRANSFER opacity status=" << status.toStdString()
                              << " message=" << result.value("message").toString().toStdString() << '\n';
                });
        } catch (const std::exception&) {
        }
    });
    connect(m_remove, &QPushButton::clicked, this, [this] { RemoveCurrent(); });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && !m_invalid) SelectNode(row);
    });
    connect(picker, &QPushButton::clicked, this, [this] { PickColor(m_selected); });
    UpdatePreview();
}
bool TransferEditor::HasCurrentContext(ModulePanel* panel) const
{
    const auto session = panel ? panel->GetSession() : nullptr;
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    return panel == m_viewPanel && session == m_session.lock()
        && m_sourceRevision == (input ? GetRefText(input->dataRevision) : QString{});
}

bool TransferEditor::CanPublish(std::uint64_t generation) const
{
    return generation == m_contextGeneration && m_viewPanel && !m_sourceRevision.isEmpty()
        && (!getActivePanel || getActivePanel() == m_viewPanel)
        && HasCurrentContext(m_viewPanel);
}

void TransferEditor::SetContext(ModulePanel* panel, const QString& dataset, const QString& viewName,
    double scalarLow, double scalarHigh, const QJsonObject& appliedTransfer, double overallOpacity)
{
    if (!HasCurrentContext(panel)) {
        const auto session = panel ? panel->GetSession() : nullptr;
        const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        m_viewPanel = panel;
        m_session = session;
        m_sourceRevision = input ? GetRefText(input->dataRevision) : QString{};
        ++m_contextGeneration;
        m_publishTimer->stop();
        m_finalPending = m_pendingPublish = m_pendingFinal = m_publishInFlight = false;
        m_degraded = m_initialized = m_invalid = false;
        m_restoreQuality.clear();
        m_selected = 0;
        m_nodes.clear();
        m_gradientNodes.clear();
        {
            const QSignalBlocker blocker(m_gradientOn);
            m_gradientOn->setChecked(true);
        }
        RefreshGradientList();
        ShowBackendError({});
    }
    setEnabled(!m_sourceRevision.isEmpty());
    m_dataset = dataset;
    m_viewName = viewName;
    m_domainLow = std::isfinite(scalarLow) ? scalarLow : 0.0;
    m_domainHigh = std::isfinite(scalarHigh) && scalarHigh > m_domainLow ? scalarHigh : m_domainLow + 1.0;
    UpdateTitle();
    if (!m_initialized) {
        const auto colors = appliedTransfer["colorNodes"].toArray();
        const auto opacities = appliedTransfer["opacityNodes"].toArray();
        std::vector<double> scalars;
        for (const auto& value : colors) {
            const auto node = value.toArray();
            if (node.size() >= 4) scalars.push_back(node[0].toDouble());
        }
        for (const auto& value : opacities) {
            const auto node = value.toArray();
            if (node.size() >= 2) scalars.push_back(node[0].toDouble());
        }
        std::sort(scalars.begin(), scalars.end());
        scalars.erase(std::unique(scalars.begin(), scalars.end()), scalars.end());
        if (scalars.size() < 2) {
            const double mid = m_domainLow + (m_domainHigh - m_domainLow) * 0.5;
            scalars = {m_domainLow, mid, m_domainHigh};
        }
        // 后端默认体渲染常给出单一灰度颜色；首次打开时按标量铺成黑→白，便于辨认颜色。
        bool uniform = colors.size() >= 2;
        if (uniform) {
            const auto first = colors[0].toArray();
            for (const auto& value : colors) {
                const auto node = value.toArray();
                if (node.size() < 4 || std::abs(node[1].toDouble() - first[1].toDouble()) > 1e-9
                    || std::abs(node[2].toDouble() - first[2].toDouble()) > 1e-9
                    || std::abs(node[3].toDouble() - first[3].toDouble()) > 1e-9) {
                    uniform = false;
                    break;
                }
            }
        }
        const auto colorAt = [&](double scalar) {
            if (colors.size() < 2 || uniform) {
                const double t = qBound(0.0, (scalar - m_domainLow) / std::max(1e-12, m_domainHigh - m_domainLow), 1.0);
                return std::array<double, 3>{t, t, t};
            }
            std::vector<std::array<double, 4>> stops;
            for (const auto& value : colors) {
                const auto node = value.toArray();
                if (node.size() >= 4) stops.push_back({node[0].toDouble(), node[1].toDouble(), node[2].toDouble(), node[3].toDouble()});
            }
            if (stops.empty()) return std::array<double, 3>{0.0, 0.0, 0.0};
            if (scalar <= stops.front()[0]) return std::array<double, 3>{stops.front()[1], stops.front()[2], stops.front()[3]};
            for (size_t index = 1; index < stops.size(); ++index) {
                if (scalar > stops[index][0]) continue;
                const double span = stops[index][0] - stops[index - 1][0];
                const double t = span > 0 ? (scalar - stops[index - 1][0]) / span : 0.0;
                return std::array<double, 3>{stops[index - 1][1] + (stops[index][1] - stops[index - 1][1]) * t,
                    stops[index - 1][2] + (stops[index][2] - stops[index - 1][2]) * t,
                    stops[index - 1][3] + (stops[index][3] - stops[index - 1][3]) * t};
            }
            const auto& last = stops.back();
            return std::array<double, 3>{last[1], last[2], last[3]};
        };
        const auto alphaAt = [&](double scalar) {
            if (opacities.size() < 2) {
                const double span = std::max(1e-12, m_domainHigh - m_domainLow);
                const double t = qBound(0.0, (scalar - m_domainLow) / span, 1.0);
                if (t < 0.5) return t * 0.64;
                return 0.32 + (t - 0.5) * 1.36;
            }
            for (int index = 0; index + 1 < opacities.size(); ++index) {
                const auto a = opacities[index].toArray(), b = opacities[index + 1].toArray();
                if (a.size() < 2 || b.size() < 2 || scalar < a[0].toDouble() || scalar > b[0].toDouble()) continue;
                const double span = b[0].toDouble() - a[0].toDouble();
                const double t = span > 0 ? (scalar - a[0].toDouble()) / span : 0.0;
                return a[1].toDouble() + (b[1].toDouble() - a[1].toDouble()) * t;
            }
            if (scalar < opacities[0].toArray()[0].toDouble()) return opacities[0].toArray()[1].toDouble();
            const auto last = opacities[opacities.size() - 1].toArray();
            return last.size() >= 2 ? last[1].toDouble() : 0.0;
        };
        for (double scalar : scalars) {
            const auto rgb = colorAt(scalar);
            m_nodes.push_back({scalar, Clamped(rgb[0]), Clamped(rgb[1]), Clamped(rgb[2]), Clamped(alphaAt(scalar))});
        }
        std::sort(m_nodes.begin(), m_nodes.end(), [](const Node& a, const Node& b) { return a.scalar < b.scalar; });
        m_selected = qBound(0, m_selected, int(Nodes().size()) - 1);
        m_initialized = true;
        SyncFields();
        NotifyModelChanged();
    }
    UpdatePreview();
    SetOverallOpacity(overallOpacity);
}
void TransferEditor::UpdateTitle()
{
    if (!m_header) return;
    m_header->setText(QString("体渲染节点 · %1 / %2").arg(m_dataset.isEmpty() ? "当前输入" : m_dataset, m_viewName));
}
void TransferEditor::SetOverallOpacity(double value)
{
    if (!m_overall || !m_overallSlider) return;
    if (!std::isfinite(value)) value = 1.0;
    const QSignalBlocker a(m_overall), b(m_overallSlider);
    m_overall->setText(Number(value));
    m_overallSlider->setValue(qRound(qBound(0.0, value, 1.0) * 10000));
}
QString TransferEditor::SelectedKey() const
{
    return NodeKey(false, m_selected);
}
QJsonObject TransferEditor::GetModel() const
{
    QJsonArray colors, opacities;
    for (const auto& node : m_nodes) {
        colors.append(QJsonArray{node.scalar, node.r, node.g, node.b});
        opacities.append(QJsonArray{node.scalar, node.alpha});
    }
    return {{"colors", colors}, {"opacities", opacities}, {"selectedColor", false},
        {"selectedIndex", m_selected}, {"selectedKey", SelectedKey()}, {"invalid", m_invalid}};
}
QJsonArray TransferEditor::GetNodes() const
{
    QJsonArray nodes;
    for (const auto& node : m_nodes)
        nodes.append(QJsonArray{node.scalar, node.r, node.g, node.b, node.alpha});
    return nodes;
}
void TransferEditor::SelectNode(int index)
{
    if (m_invalid || m_nodes.empty()) return;
    m_selected = qBound(0, index, int(Nodes().size()) - 1);
    SyncFields();
    if (onSelectionChanged) onSelectionChanged();
    NotifyModelChanged();
}
void TransferEditor::SelectNodeByKey(const QString& key)
{
    bool color = true;
    int index = 0;
    if (!ParseKey(key, color, index)) return;
    SelectNode(index);
}
void TransferEditor::SyncFields()
{
    if (!m_initialized) return;
    const auto& nodes = Nodes();
    if (nodes.empty()) { UpdatePreview(); return; }
    m_selected = qBound(0, m_selected, int(nodes.size()) - 1);
    const auto& node = nodes[size_t(m_selected)];
    {
        const QSignalBlocker a(m_scalar), b(m_alpha);
        m_scalar->setText(ScalarText(node.scalar));
        m_alpha->setText(ChannelText(node.alpha));
    }
    for (int index = 0; index < 3; ++index) {
        const QSignalBlocker blocker(m_rgb[index]);
        m_rgb[index]->setText(ChannelText(index == 0 ? node.r : index == 1 ? node.g : node.b));
        SetInvalidInput(m_rgb[index], false);
    }
    {
        const QSignalBlocker blocker(m_alphaSlider);
        m_alphaSlider->setValue(qRound(node.alpha * 10000));
    }
    m_nodeTitle->setText(QString("节点 %1").arg(m_selected + 1));
    {
        const QSignalBlocker blocker(m_list);
        m_list->clear();
        for (const auto& value : nodes)
            m_list->addItem(ScalarText(value.scalar) + " · alpha " + ChannelText(value.alpha)
                + " · " + QColor::fromRgbF(Clamped(value.r), Clamped(value.g), Clamped(value.b)).name().toUpper());
        m_list->setCurrentRow(m_selected);
    }
    m_error->clear();
    m_error->hide();
    m_invalid = false;
    SetInvalidInput(m_scalar, false);
    SetInvalidInput(m_alpha, false);
    m_remove->setEnabled(nodes.size() > 2);
    UpdatePreview();
}
void TransferEditor::UpdatePreview()
{
    if (!m_preview) return;
    m_preview->SetRange(m_domainLow, m_domainHigh);
    m_preview->SetShowOutOfRange(false);
    if (m_nodes.empty()) {
        m_preview->SetContinuous({{m_domainLow, QColor(QStringLiteral("#3a3a3a"))},
            {m_domainHigh, QColor(QStringLiteral("#d0d0d0"))}});
        m_preview->ClearAlphaPolyline();
        return;
    }
    const double span = std::max(1e-12, m_domainHigh - m_domainLow);
    QList<VgmaxBandStop> stops;
    QVector<QPointF> alpha;
    // 预览条按节点 alpha 与输入面底色混合后再作不透明填充：初始节点均为纯白高 alpha 之外
    // 的透明区间应呈深灰炭底，而不是丢弃 alpha 后整条刺眼纯白；折线仍按原始 alpha 绘制。
    const QColor background = VgmaxDialog::AuditColor(IndustrialDarkTokens().inputSurface);
    for (const auto& node : m_nodes) {
        const double ratio = qBound(0.0, (node.scalar - m_domainLow) / span, 1.0);
        const double a = Clamped(node.alpha);
        VgmaxBandStop stop;
        stop.position = node.scalar;
        stop.color = QColor::fromRgbF(background.redF() * (1.0 - a) + Clamped(node.r) * a,
            background.greenF() * (1.0 - a) + Clamped(node.g) * a,
            background.blueF() * (1.0 - a) + Clamped(node.b) * a);
        stops.append(stop);
        alpha.append(QPointF(ratio, a));
    }
    m_preview->SetContinuous(stops);
    m_preview->SetAlphaPolyline(alpha);
    m_preview->update();
}
void TransferEditor::SetInvalidInput(QWidget* widget, bool bad)
{
    if (!widget) return;
    widget->setProperty("uiInvalid", bad);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}
void TransferEditor::SortWithSelected(const std::vector<Node>& source, Node node,
    std::vector<Node>& candidate, int& selected) const
{
    candidate = source;
    candidate.erase(candidate.begin() + selected);
    const auto position = std::lower_bound(candidate.begin(), candidate.end(), node.scalar,
        [](const Node& value, double scalar) { return value.scalar < scalar; });
    const int index = int(position - candidate.begin());
    candidate.insert(position, node);
    selected = index;
}
bool TransferEditor::Validate(const std::vector<Node>& candidate, int selected) const
{
    if (candidate.size() < 2 || selected < 0 || selected >= int(candidate.size())) return false;
    for (size_t index = 0; index < candidate.size(); ++index) {
        const auto& node = candidate[index];
        if (!std::isfinite(node.scalar) || (index && candidate[index - 1].scalar >= node.scalar)) return false;
        for (double value : {node.r, node.g, node.b, node.alpha})
            if (!std::isfinite(value) || value < 0 || value > 1) return false;
    }
    if (candidate.front().scalar > m_domainHigh || candidate.back().scalar < m_domainLow) return false;
    return true;
}
void TransferEditor::EditCurrent()
{
    if (!m_initialized) return;
    const auto source = Nodes();
    if (m_selected < 0 || m_selected >= int(source.size())) return;
    Node node = source[size_t(m_selected)];
    double scalar = node.scalar;
    bool valid = true;
    // 未被改动的字段沿用模型原值，避免把显示用的有效位截断写回模型。
    if (m_scalar->text() != ScalarText(node.scalar)) {
        valid = Numeric(m_scalar->text(), scalar);
        SetInvalidInput(m_scalar, !valid);
    } else {
        SetInvalidInput(m_scalar, false);
    }
    double* values[3] = {&node.r, &node.g, &node.b};
    for (int index = 0; index < 3; ++index) {
        if (m_rgb[index]->text() == ChannelText(*values[index])) {
            SetInvalidInput(m_rgb[index], false);
            continue;
        }
        double value = 0;
        const bool ok = Numeric(m_rgb[index]->text(), value) && value >= 0 && value <= 1;
        SetInvalidInput(m_rgb[index], !ok);
        valid = valid && ok;
        if (ok) *values[index] = value;
    }
    if (m_alpha->text() != ChannelText(node.alpha)) {
        double alpha = 0;
        const bool ok = Numeric(m_alpha->text(), alpha) && alpha >= 0 && alpha <= 1;
        SetInvalidInput(m_alpha, !ok);
        valid = valid && ok;
        if (ok) node.alpha = alpha;
    } else {
        SetInvalidInput(m_alpha, false);
    }
    if (!valid) {
        m_invalid = true;
        m_error->setText("请输入有效节点值，组内灰度不得重合。");
        m_error->show();
        return;
    }
    node.scalar = scalar;
    std::vector<Node> candidate;
    int selected = m_selected;
    SortWithSelected(source, node, candidate, selected);
    if (!Validate(candidate, selected)) {
        m_invalid = true;
        m_error->setText("请输入有效节点值，组内灰度不得重合。");
        m_error->show();
        return;
    }
    Nodes() = candidate;
    m_selected = selected;
    m_invalid = false;
    m_error->clear();
    m_error->hide();
    {
        const QSignalBlocker blocker(m_alphaSlider);
        m_alphaSlider->setValue(qRound(node.alpha * 10000));
    }
    m_remove->setEnabled(Nodes().size() > 2);
    UpdatePreview();
    if (onSelectionChanged) onSelectionChanged();
    NotifyModelChanged();
    SchedulePublish(true);
}
void TransferEditor::AddGradientNode()
{
    double gradient = 0.0;
    double alpha = 0.0;
    if (!Numeric(m_gradientScalar ? m_gradientScalar->text() : QString(), gradient)
        || !Numeric(m_gradientAlpha ? m_gradientAlpha->text() : QString(), alpha)
        || !std::isfinite(gradient) || gradient < 0.0
        || !std::isfinite(alpha) || alpha < 0.0 || alpha > 1.0) {
        ShowBackendError("梯度节点需要非负梯度值和 0..1 的不透明度。");
        return;
    }
    auto position = std::lower_bound(
        m_gradientNodes.begin(), m_gradientNodes.end(), gradient,
        [](const std::pair<double, double>& node, const double value) {
            return node.first < value;
        });
    m_gradientNodes.insert(position, { gradient, alpha });
    RefreshGradientList();
    Publish(true);
}

void TransferEditor::RemoveGradientNode()
{
    if (!m_gradientList) return;
    const int index = m_gradientList->currentRow();
    if (index < 0 || index >= static_cast<int>(m_gradientNodes.size())) return;
    m_gradientNodes.erase(m_gradientNodes.begin() + index);
    RefreshGradientList();
    Publish(true);
}

void TransferEditor::RefreshGradientList()
{
    if (!m_gradientList) return;
    const QSignalBlocker blocker(m_gradientList);
    m_gradientList->clear();
    for (const auto& [gradient, alpha] : m_gradientNodes) {
        m_gradientList->addItem(QString("%1 → %2")
            .arg(QString::number(gradient, 'g', 8),
                QString::number(alpha, 'g', 4)));
    }
}

QJsonArray TransferEditor::GradientNodesJson() const
{
    QJsonArray nodes;
    for (const auto& [gradient, alpha] : m_gradientNodes) {
        nodes.append(QJsonArray{ gradient, alpha });
    }
    return nodes;
}

void TransferEditor::AddNode()
{
    if (m_invalid || m_nodes.empty()) return;
    size_t best = 0;
    double gap = -1;
    for (size_t index = 0; index + 1 < m_nodes.size(); ++index) {
        const double value = m_nodes[index + 1].scalar - m_nodes[index].scalar;
        if (value > gap) { gap = value; best = index; }
    }
    const double scalar = m_nodes[best].scalar * .5 + m_nodes[best + 1].scalar * .5;
    const int index = AddNodeAt(scalar, (m_nodes[best].alpha + m_nodes[best + 1].alpha) * .5);
    if (index < 0) m_error->setText("该位置已有节点，未添加。");
    if (index < 0) m_error->show();
}
int TransferEditor::AddNodeAt(double scalar, double alpha)
{
    if (!m_initialized || m_invalid || m_nodes.empty()) return -1;
    if (!std::isfinite(scalar) || !std::isfinite(alpha)) return -1;
    scalar = std::min(m_domainHigh, std::max(m_domainLow, scalar));
    for (const auto& node : m_nodes)
        if (std::abs(node.scalar - scalar) < 1e-12) return -1;
    auto node = InterpolatedNode(m_nodes, scalar);
    node.alpha = Clamped(alpha);
    std::vector<Node> candidate = m_nodes;
    const auto position = std::lower_bound(candidate.begin(), candidate.end(), scalar,
        [](const Node& value, double target) { return value.scalar < target; });
    const int index = int(position - candidate.begin());
    candidate.insert(position, node);
    if (!Validate(candidate, index)) return -1;
    m_nodes = candidate;
    m_selected = index;
    m_invalid = false;
    SyncFields();
    if (onSelectionChanged) onSelectionChanged();
    NotifyModelChanged();
    SchedulePublish(true);
    return m_selected;
}
int TransferEditor::RemoveNodeAt(int index)
{
    if (m_invalid || m_nodes.size() <= 2) return -1;
    if (index < 0 || index >= int(m_nodes.size())) return -1;
    auto candidate = m_nodes;
    candidate.erase(candidate.begin() + index);
    const int selected = std::min(index, int(candidate.size()) - 1);
    if (!Validate(candidate, selected)) return -1;
    m_nodes = candidate;
    m_selected = selected;
    m_invalid = false;
    SyncFields();
    if (onSelectionChanged) onSelectionChanged();
    NotifyModelChanged();
    SchedulePublish(true);
    return m_selected;
}
void TransferEditor::RemoveCurrent()
{
    RemoveNodeAt(m_selected);
}
void TransferEditor::SetNodeColor(int index, double r, double g, double b)
{
    if (m_invalid || index < 0 || index >= int(m_nodes.size())) return;
    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) return;
    m_nodes[size_t(index)].r = Clamped(r);
    m_nodes[size_t(index)].g = Clamped(g);
    m_nodes[size_t(index)].b = Clamped(b);
    SyncFields();
    NotifyModelChanged();
    SchedulePublish(true);
}
void TransferEditor::PickColor(int index)
{
    if (m_invalid || index < 0 || index >= int(m_nodes.size())) return;
    const auto node = m_nodes[size_t(index)];
    // 非模态 HSV 取色器；颜色写入节点后仍走既有发布与灰度审计链路。
    const QPointer<TransferEditor> self(this);
    const auto generation = m_contextGeneration;
    QWidget* owner = parentWidget() ? parentWidget()->window() : nullptr;
    VgmaxColorPicker::ShowFor(owner,
        QColor::fromRgbF(Clamped(node.r), Clamped(node.g), Clamped(node.b)), false,
        [self, index, generation](const QColor& color) {
            if (!self || !self->CanPublish(generation)) return;
            self->SetNodeColor(index, color.redF(), color.greenF(), color.blueF());
        });
}
int TransferEditor::MoveNodeAt(int index, double scalar, double alpha, bool final)
{
    if (!m_initialized || m_invalid || index < 0 || index >= int(m_nodes.size())) return -1;
    if (!std::isfinite(scalar) || !std::isfinite(alpha)) return -1;
    scalar = std::min(m_domainHigh, std::max(m_domainLow, scalar));
    Node node = m_nodes[size_t(index)];
    node.scalar = scalar;
    node.alpha = Clamped(alpha);
    std::vector<Node> candidate;
    int selected = index;
    SortWithSelected(m_nodes, node, candidate, selected);
    if (!Validate(candidate, selected)) {
        if (final) FinishNodeDrag();
        return -1;
    }
    m_nodes = candidate;
    m_selected = selected;
    m_invalid = false;
    SyncFields();
    if (onSelectionChanged) onSelectionChanged();
    NotifyModelChanged();
    SchedulePublish(final);
    return selected;
}
void TransferEditor::FinishNodeDrag()
{
    if (m_degraded || m_pendingPublish) SchedulePublish(true);
}
void TransferEditor::hideEvent(QHideEvent* event)
{
    FinishNodeDrag();
    // 经基座注销截图叠层；直接调 QDialog 会漏掉注册表。
    VgmaxDialog::hideEvent(event);
}
bool TransferEditor::MoveNodeByKey(const QString& key, double scalar)
{
    bool color = true;
    int index = 0;
    if (!ParseKey(key, color, index) || !std::isfinite(scalar) || index < 0 || index >= int(m_nodes.size())) return false;
    return MoveNodeAt(index, scalar, m_nodes[size_t(index)].alpha, true) >= 0;
}
QJsonObject TransferEditor::BuildTransfer() const
{
    QJsonArray colors, opacities;
    for (const auto& node : m_nodes) {
        colors.append(QJsonArray{node.scalar, node.r, node.g, node.b});
        opacities.append(QJsonArray{node.scalar, node.alpha});
    }
    return {{"colorNodes", colors}, {"opacityNodes", opacities}};
}
void TransferEditor::SchedulePublish(bool final)
{
    if (!m_initialized || !CanPublish(m_contextGeneration)) return;
    if (final) m_finalPending = true;
    if (m_publishTimer->isActive()) return;
    Publish(final);
    if (final) m_finalPending = false;
    m_publishTimer->start();
}
void TransferEditor::Publish(bool final)
{
    const auto generation = m_contextGeneration;
    if (!m_initialized || !CanPublish(generation)) return;
    if (m_publishInFlight) {
        m_pendingPublish = true;
        m_pendingFinal = m_pendingFinal || final;
        return;
    }
    // 拖动预览走现有 Set 的 Low 质量档；松手恢复用户原档位。数值编辑只在末尾提交一次。
    QJsonObject params{{"viewId", "primary-3d"}, {"transfer", BuildTransfer()}};
    // 梯度不透明度按节点下发（梯度幅值, 不透明度）；关闭时下发空数组回到默认。
    if (m_gradientOn && !m_gradientOn->isChecked()) {
        params["gradientOpacity"] = QJsonArray{};
    }
    else if (!m_gradientNodes.empty()) {
        params["gradientOpacity"] = GradientNodesJson();
    }
    if (!final && !m_restoreQuality.isEmpty() && m_restoreQuality != "Low") {
        params["quality"] = "Low";
        m_degraded = true;
    } else if (final && m_degraded) {
        params["quality"] = m_restoreQuality.isEmpty() ? "High" : m_restoreQuality;
        m_degraded = false;
    }
    m_publishInFlight = true;
    try {
        std::cout << "TRANSFER publish final=" << (final ? 1 : 0)
                  << " quality=" << params.value("quality").toString().toStdString()
                  << " nodes=" << m_nodes.size() << '\n';
        m_viewPanel->SendAction("Set", params,
            [self = QPointer<TransferEditor>(this), generation, final](const QString& status, const QJsonObject& result) {
                if (self) self->CompletePublish(generation, final, status, result);
            });
    } catch (const std::exception& exception) {
        CompletePublish(generation, final, "Failed", {{"message", QString::fromUtf8(exception.what())}});
    }
}

void TransferEditor::CompletePublish(std::uint64_t generation, bool final, const QString& status, const QJsonObject& result)
{
    if (!CanPublish(generation)) return;
    m_publishInFlight = false;
    if (status == "Succeeded" || status == "Observed") {
        if (final && onPublished) onPublished();
        if (!final && onPreviewPublished) onPreviewPublished();
    } else {
        ShowBackendError("后端未接受当前传递函数。");
        std::cout << "TRANSFER backend status=" << status.toStdString()
                  << " message=" << result.value("message").toString().toStdString() << '\n';
    }
    if (CanPublish(generation) && m_pendingPublish) {
        m_pendingPublish = false;
        const bool again = std::exchange(m_pendingFinal, false);
        Publish(again);
    }
}
void TransferEditor::NotifyModelChanged()
{
    if (onModelChanged) onModelChanged();
}
void TransferEditor::ShowBackendError(const QString& message)
{
    m_error->setText(message);
    m_error->show();
}
void TransferEditor::closeEvent(QCloseEvent* event)
{
    // 关闭只隐藏；再次打开保留模型与选择。
    event->accept();
    hide();
}
}
