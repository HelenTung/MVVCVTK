#include "TransferEditor.h"
#include "Modules/ModulePanel.h"
#include <QButtonGroup>
#include <QCloseEvent>
#include <QColorDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QListWidget>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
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
}
class TransferRails final : public QWidget {
public:
    explicit TransferRails(TransferEditor* editor) : QWidget(editor), m_editor(editor)
    {
        setObjectName("tf-rails");
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName("颜色与不透明度节点轨道");
        setMinimumSize(280, 250);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto fm = QFontMetricsF(font());
        const auto textColor = palette().color(QPalette::Text);
        const QColor railBase("#171b21"), border("#3c444e"), accent("#5a9cff"), line("#9dc1e8");
        const auto domain = Range();
        const auto colorRail = Rail(true);
        const auto opacityRail = Rail(false);
        p.setPen(textColor);
        p.drawText(QPointF(36, colorRail.top() - 24 + fm.ascent()), "颜色");
        p.drawText(QPointF(36, opacityRail.top() - 24 + fm.ascent()), "不透明度");
        const auto drawBase = [&](const QRectF& rect) {
            p.setPen(QPen(border, 1));
            p.setBrush(railBase);
            p.drawRect(rect);
        };
        drawBase(colorRail);
        const auto& colors = m_editor->m_colors;
        if (colors.size() >= 2) {
            QLinearGradient gradient(colorRail.topLeft(), colorRail.topRight());
            for (const auto& node : colors) {
                const double t = qBound(0.0, Fraction(node.scalar, domain.first, domain.second), 1.0);
                gradient.setColorAt(t, QColor::fromRgbF(node.r, node.g, node.b));
            }
            p.fillRect(colorRail.adjusted(1, 1, -1, -1), gradient);
        }
        drawBase(opacityRail);
        const auto opacityInner = opacityRail.adjusted(1, 1, -1, -1);
        const auto& opacities = m_editor->m_opacities;
        if (opacities.size() >= 2) {
            QPolygonF curve, fill;
            fill << QPointF(opacityInner.left(), opacityInner.bottom());
            for (const auto& node : opacities) {
                const double x = Position(node.scalar);
                const double y = opacityInner.bottom() - qBound(0.0, node.alpha, 1.0) * opacityInner.height();
                curve << QPointF(x, y);
                fill << QPointF(x, y);
            }
            fill << QPointF(opacityInner.right(), opacityInner.bottom());
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(90, 150, 230, 55));
            p.drawPolygon(fill);
            p.setPen(QPen(line, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawPolyline(curve);
        }
        for (bool color : {true, false}) {
            const auto& nodes = color ? m_editor->m_colors : m_editor->m_opacities;
            for (int i = 0; i < int(nodes.size()); ++i) {
                const auto center = NodePoint(color, i);
                const bool selected = m_editor->m_colorMode == color && m_editor->m_selected == i;
                if (color) {
                    const QRectF square(center - QPointF(4, 4), QSizeF(8, 8));
                    p.setPen(QPen(selected ? accent : QColor("#0d1014"), selected ? 2 : 1));
                    p.setBrush(QColor::fromRgbF(nodes[size_t(i)].r, nodes[size_t(i)].g, nodes[size_t(i)].b));
                    p.drawRect(square);
                    if (selected) {
                        p.setPen(QPen(accent, 1, Qt::DashLine));
                        p.setBrush(Qt::NoBrush);
                        p.drawRect(QRectF(center - QPointF(8, 8), QSizeF(16, 16)));
                    }
                } else {
                    p.setPen(QPen(selected ? accent : QColor("#0d1014"), selected ? 2 : 1));
                    p.setBrush(line);
                    p.drawEllipse(center, 4.5, 4.5);
                    if (selected) {
                        p.setPen(QPen(accent, 1));
                        p.setBrush(Qt::NoBrush);
                        p.drawEllipse(center, 7.5, 7.5);
                    }
                }
            }
        }
        p.setPen(textColor);
        const qreal axisY = height() - 26;
        p.drawLine(QPointF(36, axisY), QPointF(width() - 36, axisY));
        for (int i = 0; i < 3; ++i) {
            const double t = i / 2.0;
            const QString label = QString::number(domain.first * (1 - t) + domain.second * t, 'g', 5);
            const double x = 36 + t * (width() - 72);
            const double tw = fm.horizontalAdvance(label);
            const double left = qBound(0.0, x - tw * .5, width() - tw);
            p.drawText(QPointF(left, axisY + fm.ascent() + 2), label);
        }
        if (hasFocus()) {
            p.setPen(QPen(accent, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRect(rect().adjusted(1, 1, -2, -2));
        }
    }
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton || m_editor->m_invalid) return;
        setFocus();
        for (bool color : {true, false}) {
            const auto& nodes = color ? m_editor->m_colors : m_editor->m_opacities;
            for (int i = 0; i < int(nodes.size()); ++i) {
                const auto center = NodePoint(color, i);
                if (QLineF(center, event->pos()).length() < 18) {
                    m_editor->Select(color, i);
                    m_dragging = true;
                    return;
                }
            }
        }
    }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!m_dragging) return;
        const auto domain = Range();
        const double t = qBound(0.0, (event->pos().x() - 36.0) / qMax(1.0, width() - 72.0), 1.0);
        m_editor->MoveNodeByKey(m_editor->SelectedKey(), domain.first * (1 - t) + domain.second * t);
    }
    void mouseReleaseEvent(QMouseEvent*) override { m_dragging = false; }
    void keyPressEvent(QKeyEvent* event) override
    {
        if (m_editor->m_invalid) {
            QWidget::keyPressEvent(event);
            return;
        }
        if (event->key() == Qt::Key_Delete) {
            m_editor->RemoveCurrent();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown) {
            const int count = int(m_editor->Nodes().size());
            if (count <= 0) return;
            const int delta = event->key() == Qt::Key_PageDown ? 1 : count - 1;
            m_editor->Select(m_editor->m_colorMode, (m_editor->m_selected + delta) % count);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) {
            const auto domain = Range();
            const double step = (domain.second - domain.first) / 1000.0
                * (event->modifiers().testFlag(Qt::ShiftModifier) ? 0.1 : 1.0);
            const auto& nodes = m_editor->Nodes();
            if (m_editor->m_selected >= int(nodes.size())) return;
            const double value = nodes[size_t(m_editor->m_selected)].scalar
                + (event->key() == Qt::Key_Right ? step : -step);
            m_editor->MoveNodeByKey(m_editor->SelectedKey(), value);
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
    }
    void resizeEvent(QResizeEvent*) override { m_dragging = false; }
private:
    TransferEditor* m_editor;
    bool m_dragging = false;
    QRectF Rail(bool color) const
    {
        return QRectF(36, color ? 76 : 150, qMax(1, width() - 72), 38);
    }
    QPointF NodePoint(bool color, int index) const
    {
        const auto& nodes = color ? m_editor->m_colors : m_editor->m_opacities;
        if (index < 0 || index >= int(nodes.size())) return {};
        const auto rect = Rail(color);
        const double x = Position(nodes[size_t(index)].scalar);
        if (color) return QPointF(x, rect.center().y());
        const auto inner = rect.adjusted(1, 1, -1, -1);
        const double alpha = qBound(0.0, nodes[size_t(index)].alpha, 1.0);
        return QPointF(x, inner.bottom() - alpha * inner.height());
    }
    QPair<double, double> Range() const
    {
        double low = m_editor->m_domainLow, high = m_editor->m_domainHigh;
        for (const auto* nodes : {&m_editor->m_colors, &m_editor->m_opacities})
            for (const auto& node : *nodes) {
                low = qMin(low, node.scalar);
                high = qMax(high, node.scalar);
            }
        if (!(high > low)) high = low + 1.0;
        return {low, high};
    }
    double Fraction(double value, double low, double high) const
    {
        return high <= low ? 0.0 : qBound(0.0, (value - low) / (high - low), 1.0);
    }
    double Position(double value) const
    {
        const auto domain = Range();
        return 36 + Fraction(value, domain.first, domain.second) * (width() - 72);
    }
};
TransferEditor::TransferEditor(ModulePanel* viewPanel, QWidget* parent)
    : QDialog(parent, Qt::Tool), m_viewPanel(viewPanel)
{
    setObjectName("transfer-dialog");
    setWindowTitle("体渲染节点");
    setModal(false);
    setAttribute(Qt::WA_DeleteOnClose, false);
    m_publishTimer = new QTimer(this);
    m_publishTimer->setSingleShot(true);
    m_publishTimer->setInterval(120);
    connect(m_publishTimer, &QTimer::timeout, this, [this] { Publish(); });
    BuildUi();
    resize(820, 620);
    setMinimumSize(760, 560);
}
void TransferEditor::BuildUi()
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 10, 12, 10);
    outer->setSpacing(8);
    auto* headerRow = new QHBoxLayout;
    m_header = new QLabel(this);
    m_header->setObjectName("tf-title");
    m_header->setProperty("prototypeGroupTitle", true);
    headerRow->addWidget(m_header, 1);
    auto* closeTop = new QPushButton("×", this);
    closeTop->setObjectName("tf-close-top");
    closeTop->setProperty("uiCompact", true);
    closeTop->setMaximumWidth(28);
    headerRow->addWidget(closeTop);
    outer->addLayout(headerRow);
    auto* body = new QHBoxLayout;
    body->setSpacing(12);
    outer->addLayout(body, 1);
    auto* left = new QWidget(this);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(8);
    body->addWidget(left, 1);
    auto* right = new QWidget(this);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);
    body->addWidget(right, 1);
    auto* types = new QHBoxLayout;
    auto* group = new QButtonGroup(this);
    const QStringList names{"颜色节点", "不透明度节点"};
    for (int index = 0; index < names.size(); ++index) {
        auto* button = new QPushButton(names[index], left);
        button->setObjectName(index == 0 ? "tf-color-mode" : "tf-opacity-mode");
        button->setCheckable(true);
        button->setChecked(index == 0);
        button->setProperty("uiMode", true);
        group->addButton(button, index);
        types->addWidget(button);
    }
    leftLayout->addLayout(types);
    m_rails = new TransferRails(this);
    leftLayout->addWidget(m_rails, 1);
    auto* disclosure = new QToolButton(left);
    disclosure->setText("节点列表");
    disclosure->setCheckable(true);
    disclosure->setArrowType(Qt::RightArrow);
    disclosure->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    leftLayout->addWidget(disclosure);
    m_list = new QListWidget(left);
    m_list->setMaximumHeight(120);
    m_list->hide();
    leftLayout->addWidget(m_list);
    auto* properties = new QGroupBox("节点参数", right);
    auto* form = new QVBoxLayout(properties);
    // QGroupBox 标题占据框架上沿；留出上边距避免与“颜色节点/不透明度节点”标题重叠。
    form->setContentsMargins(10, 18, 10, 10);
    form->setSpacing(6);
    m_nodeTitle = new QLabel(properties);
    m_nodeTitle->setObjectName("tf-node-title");
    m_nodeTitle->setProperty("prototypeGroupTitle", true);
    form->addWidget(m_nodeTitle);
    auto* scalarRow = new QWidget(properties);
    auto* scalarLayout = new QVBoxLayout(scalarRow);
    scalarLayout->setContentsMargins(0, 0, 0, 0);
    scalarLayout->setSpacing(2);
    auto* scalarLabel = new QLabel("灰度值", scalarRow);
    m_scalar = new QLineEdit(scalarRow);
    m_scalar->setObjectName("tf-node-scalar");
    scalarLayout->addWidget(scalarLabel);
    scalarLayout->addWidget(m_scalar);
    form->addWidget(scalarRow);
    m_rgbRow = new QWidget(properties);
    auto* rgbLayout = new QVBoxLayout(m_rgbRow);
    rgbLayout->setContentsMargins(0, 0, 0, 0);
    rgbLayout->setSpacing(2);
    auto* rgbLabel = new QLabel("RGB", m_rgbRow);
    auto* rgbFields = new QHBoxLayout;
    for (int index = 0; index < 3; ++index) {
        m_rgb[index] = new QLineEdit(m_rgbRow);
        m_rgb[index]->setObjectName("tf-rgb-" + QString::number(index));
        rgbFields->addWidget(m_rgb[index]);
    }
    auto* picker = new QPushButton("选色…", m_rgbRow);
    picker->setObjectName("tf-color-picker");
    picker->setProperty("uiCompact", true);
    rgbFields->addWidget(picker);
    rgbLayout->addWidget(rgbLabel);
    rgbLayout->addLayout(rgbFields);
    form->addWidget(m_rgbRow);
    m_alphaRow = new QWidget(properties);
    auto* alphaLayout = new QVBoxLayout(m_alphaRow);
    alphaLayout->setContentsMargins(0, 0, 0, 0);
    alphaLayout->setSpacing(2);
    auto* alphaLabel = new QLabel("不透明度", m_alphaRow);
    auto* alphaFields = new QHBoxLayout;
    m_alphaSlider = new QSlider(Qt::Horizontal, m_alphaRow);
    m_alphaSlider->setObjectName("tf-alpha-slider");
    m_alphaSlider->setRange(0, 10000);
    m_alpha = new QLineEdit(m_alphaRow);
    m_alpha->setObjectName("tf-node-alpha");
    m_alpha->setMaximumWidth(90);
    alphaFields->addWidget(m_alphaSlider, 1);
    alphaFields->addWidget(m_alpha);
    alphaLayout->addWidget(alphaLabel);
    alphaLayout->addLayout(alphaFields);
    form->addWidget(m_alphaRow);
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
    rightLayout->addStretch(1);
    m_error = new QLabel(this);
    m_error->setObjectName("tf-error");
    m_error->setWordWrap(true);
    m_error->hide();
    outer->addWidget(m_error);
    auto* footer = new QHBoxLayout;
    auto* addColor = new QPushButton("添加颜色节点", this);
    addColor->setObjectName("tf-add-color");
    auto* addOpacity = new QPushButton("添加不透明度节点", this);
    addOpacity->setObjectName("tf-add-opacity");
    auto* close = new QPushButton("关闭", this);
    close->setObjectName("tf-close");
    footer->addWidget(addColor);
    footer->addWidget(addOpacity);
    footer->addStretch();
    footer->addWidget(close);
    outer->addLayout(footer);
    connect(disclosure, &QToolButton::toggled, this, [disclosure, this](bool show) {
        m_list->setVisible(show);
        disclosure->setArrowType(show ? Qt::DownArrow : Qt::RightArrow);
    });
    connect(closeTop, &QPushButton::clicked, this, &QDialog::hide);
    connect(close, &QPushButton::clicked, this, &QDialog::hide);
    connect(group, QOverload<int>::of(&QButtonGroup::buttonClicked), this,
        [this](int index) { Select(index == 0, 0); });
    connect(addColor, &QPushButton::clicked, this, [this] { AddNode(true); });
    connect(addOpacity, &QPushButton::clicked, this, [this] { AddNode(false); });
    connect(m_scalar, &QLineEdit::textChanged, this, [this] { EditCurrent(); });
    connect(m_alpha, &QLineEdit::textChanged, this, [this] { EditCurrent(); });
    for (auto* edit : m_rgb) connect(edit, &QLineEdit::textChanged, this, [this] { EditCurrent(); });
    connect(m_alphaSlider, &QSlider::valueChanged, this, [this](int value) {
        if (!m_colorMode) m_alpha->setText(QString::number(value / 10000.0, 'g', 10));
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
        if (onOverallOpacity) onOverallOpacity(value);
        try {
            if (m_viewPanel) m_viewPanel->SendAction("Set", QJsonObject{{"viewId", "primary-3d"}, {"opacity", value}},
                [this](const QString& status, const QJsonObject& result) {
                    if (status == "Succeeded" || status == "Observed") return;
                    ShowBackendError("后端未接受整体不透明度。");
                    std::cout << "TRANSFER opacity status=" << status.toStdString()
                              << " message=" << result.value("message").toString().toStdString() << std::endl;
                });
        } catch (const std::exception&) {
        }
    });
    connect(m_remove, &QPushButton::clicked, this, [this] { RemoveCurrent(); });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && !m_invalid) Select(m_colorMode, row);
    });
    connect(picker, &QPushButton::clicked, this, [this] {
        if (!m_colorMode || m_invalid) return;
        const auto node = Nodes()[size_t(m_selected)];
        auto* dialog = new QColorDialog(QColor::fromRgbF(node.r, node.g, node.b), this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setModal(false);
        const int selected = m_selected;
        connect(dialog, &QColorDialog::colorSelected, this, [this, selected](const QColor& color) {
            if (!m_colorMode || m_invalid || m_selected != selected) return;
            const QSignalBlocker a(m_rgb[0]), b(m_rgb[1]), c(m_rgb[2]);
            m_rgb[0]->setText(QString::number(color.redF(), 'g', 10));
            m_rgb[1]->setText(QString::number(color.greenF(), 'g', 10));
            m_rgb[2]->setText(QString::number(color.blueF(), 'g', 10));
            EditCurrent();
        });
        dialog->open();
    });
    // 图册默认选中“不透明度节点 1”。
    m_colorMode = false;
    m_selected = 0;
    if (auto* opacityMode = findChild<QPushButton*>("tf-opacity-mode")) opacityMode->setChecked(true);
}

void TransferEditor::SetContext(const QString& dataset, const QString& viewName,
    double scalarLow, double scalarHigh, const QJsonObject& appliedTransfer, double overallOpacity)
{
    m_dataset = dataset;
    m_viewName = viewName;
    m_domainLow = std::isfinite(scalarLow) ? scalarLow : 0.0;
    m_domainHigh = std::isfinite(scalarHigh) && scalarHigh > m_domainLow ? scalarHigh : m_domainLow + 1.0;
    UpdateTitle();
    if (!m_initialized) {
        const auto colors = appliedTransfer["colorNodes"].toArray();
        const auto opacities = appliedTransfer["opacityNodes"].toArray();
        for (const auto& value : colors) {
            const auto node = value.toArray();
            if (node.size() < 4) continue;
            m_colors.push_back({node[0].toDouble(), node[1].toDouble(), node[2].toDouble(), node[3].toDouble(), 0.0});
        }
        for (const auto& value : opacities) {
            const auto node = value.toArray();
            if (node.size() < 2) continue;
            m_opacities.push_back({node[0].toDouble(), 0, 0, 0, node[1].toDouble()});
        }
        if (m_colors.size() < 2) {
            const double mid = m_domainLow + (m_domainHigh - m_domainLow) * 0.5;
            m_colors = {{m_domainLow, 0, 0, 0, 0}, {mid, .75, .78, .8, 0}, {m_domainHigh, 1, 1, 1, 0}};
        }
        if (m_opacities.size() < 2) {
            const double mid = m_domainLow + (m_domainHigh - m_domainLow) * 0.5;
            m_opacities = {{m_domainLow, 0, 0, 0, 0}, {mid, 0, 0, 0, .32}, {m_domainHigh, 0, 0, 0, 1}};
        }
        // 后端默认体渲染常给出单一灰度颜色；首次打开时按标量铺成黑→白，便于辨认颜色轨。
        if (m_colors.size() >= 2) {
            const auto first = m_colors.front();
            const bool uniform = std::all_of(m_colors.begin(), m_colors.end(), [&](const Node& node) {
                return std::abs(node.r - first.r) < 1e-9 && std::abs(node.g - first.g) < 1e-9
                    && std::abs(node.b - first.b) < 1e-9;
            });
            if (uniform) {
                for (auto& node : m_colors) {
                    const double t = qBound(0.0, (node.scalar - m_domainLow)
                        / std::max(1e-12, m_domainHigh - m_domainLow), 1.0);
                    node.r = node.g = node.b = t;
                }
            }
        }
        std::sort(m_colors.begin(), m_colors.end(), [](const Node& a, const Node& b) { return a.scalar < b.scalar; });
        std::sort(m_opacities.begin(), m_opacities.end(), [](const Node& a, const Node& b) { return a.scalar < b.scalar; });
        m_selected = qBound(0, m_selected, int(Nodes().size()) - 1);
        m_initialized = true;
        SyncFields();
    } else {
        m_rails->update();
    }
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
std::vector<TransferEditor::Node>& TransferEditor::Nodes()
{
    return m_colorMode ? m_colors : m_opacities;
}
QString TransferEditor::SelectedKey() const
{
    return NodeKey(m_colorMode, m_selected);
}
QJsonObject TransferEditor::GetModel() const
{
    QJsonArray colors, opacities;
    for (const auto& node : m_colors) colors.append(QJsonArray{node.scalar, node.r, node.g, node.b});
    for (const auto& node : m_opacities) opacities.append(QJsonArray{node.scalar, node.alpha});
    return {{"colors", colors}, {"opacities", opacities}, {"selectedColor", m_colorMode},
        {"selectedIndex", m_selected}, {"selectedKey", SelectedKey()}, {"invalid", m_invalid}};
}
void TransferEditor::Select(bool color, int index)
{
    if (m_invalid) return;
    m_colorMode = color;
    const int count = int(Nodes().size());
    m_selected = count > 0 ? qBound(0, index, count - 1) : 0;
    SyncFields();
    if (onSelectionChanged) onSelectionChanged();
}
void TransferEditor::SelectNodeByKey(const QString& key)
{
    bool color = true;
    int index = 0;
    if (!ParseKey(key, color, index)) return;
    const auto& nodes = color ? m_colors : m_opacities;
    if (index < 0 || index >= int(nodes.size())) return;
    Select(color, index);
}
void TransferEditor::SyncFields()
{
    if (!m_initialized) return;
    const auto& nodes = Nodes();
    if (nodes.empty()) return;
    m_selected = qBound(0, m_selected, int(nodes.size()) - 1);
    const auto& node = nodes[size_t(m_selected)];
    {
        const QSignalBlocker a(m_scalar), b(m_alpha);
        m_scalar->setText(Number(node.scalar));
        m_alpha->setText(Number(node.alpha));
    }
    for (int index = 0; index < 3; ++index) {
        const QSignalBlocker blocker(m_rgb[index]);
        m_rgb[index]->setText(Number(index == 0 ? node.r : index == 1 ? node.g : node.b));
        SetInvalidInput(m_rgb[index], false);
    }
    m_rgbRow->setVisible(m_colorMode);
    m_alphaRow->setVisible(!m_colorMode);
    {
        const QSignalBlocker blocker(m_alphaSlider);
        m_alphaSlider->setValue(qRound(node.alpha * 10000));
    }
    m_nodeTitle->setText(QString("%1节点 %2").arg(m_colorMode ? "颜色" : "不透明度").arg(m_selected + 1));
    if (auto* colorButton = findChild<QPushButton*>("tf-color-mode")) colorButton->setChecked(m_colorMode);
    if (auto* opacityButton = findChild<QPushButton*>("tf-opacity-mode")) opacityButton->setChecked(!m_colorMode);
    {
        const QSignalBlocker blocker(m_list);
        m_list->clear();
        for (const auto& value : nodes)
            m_list->addItem(QString::number(value.scalar, 'g', 8)
                + (m_colorMode ? QString() : " · alpha " + QString::number(value.alpha, 'g', 6)));
        m_list->setCurrentRow(m_selected);
    }
    m_error->clear();
    m_error->hide();
    m_invalid = false;
    SetInvalidInput(m_scalar, false);
    SetInvalidInput(m_alpha, false);
    m_remove->setEnabled(nodes.size() > 2);
    m_rails->update();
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
        if (m_colorMode) {
            for (double value : {node.r, node.g, node.b})
                if (!std::isfinite(value) || value < 0 || value > 1) return false;
        } else if (!std::isfinite(node.alpha) || node.alpha < 0 || node.alpha > 1) return false;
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
    double scalar = 0;
    bool valid = Numeric(m_scalar->text(), scalar);
    SetInvalidInput(m_scalar, !valid);
    if (m_colorMode) {
        double* values[3] = {&node.r, &node.g, &node.b};
        for (int index = 0; index < 3; ++index) {
            double value = 0;
            const bool ok = Numeric(m_rgb[index]->text(), value) && value >= 0 && value <= 1;
            SetInvalidInput(m_rgb[index], !ok);
            valid = valid && ok;
            if (ok) *values[index] = value;
        }
    } else {
        double value = 0;
        const bool ok = Numeric(m_alpha->text(), value) && value >= 0 && value <= 1;
        SetInvalidInput(m_alpha, !ok);
        valid = valid && ok;
        if (ok) node.alpha = value;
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
    m_rails->update();
    if (onSelectionChanged) onSelectionChanged();
    m_publishTimer->start();
}
void TransferEditor::AddNode(bool color)
{
    if (m_invalid) return;
    const bool previous = m_colorMode;
    m_colorMode = color;
    auto& nodes = Nodes();
    size_t best = 0;
    double gap = -1;
    for (size_t index = 0; index + 1 < nodes.size(); ++index) {
        const double value = nodes[index + 1].scalar - nodes[index].scalar;
        if (value > gap) { gap = value; best = index; }
    }
    Node node = nodes[best];
    const auto other = nodes[best + 1];
    node.scalar = node.scalar * .5 + other.scalar * .5;
    node.r = (node.r + other.r) * .5;
    node.g = (node.g + other.g) * .5;
    node.b = (node.b + other.b) * .5;
    node.alpha = (node.alpha + other.alpha) * .5;
    auto candidate = nodes;
    candidate.insert(candidate.begin() + ptrdiff_t(best + 1), node);
    int selected = int(best + 1);
    if (!Validate(candidate, selected)) {
        m_colorMode = previous;
        return;
    }
    nodes = candidate;
    m_selected = selected;
    m_invalid = false;
    SyncFields();
    m_publishTimer->start();
    if (onSelectionChanged) onSelectionChanged();
}
void TransferEditor::RemoveCurrent()
{
    if (m_invalid) return;
    auto& nodes = Nodes();
    if (nodes.size() <= 2) return;
    auto candidate = nodes;
    candidate.erase(candidate.begin() + m_selected);
    const int selected = qMin(m_selected, int(candidate.size()) - 1);
    if (!Validate(candidate, selected)) return;
    nodes = candidate;
    m_selected = selected;
    SyncFields();
    m_publishTimer->start();
    if (onSelectionChanged) onSelectionChanged();
}
QJsonObject TransferEditor::BuildTransfer() const
{
    QJsonArray colors, opacities;
    for (const auto& node : m_colors) colors.append(QJsonArray{node.scalar, node.r, node.g, node.b});
    for (const auto& node : m_opacities) opacities.append(QJsonArray{node.scalar, node.alpha});
    return {{"colorNodes", colors}, {"opacityNodes", opacities}};
}
void TransferEditor::Publish()
{
    if (!m_viewPanel || !m_initialized) return;
    // 合法草稿先留在本地；后端失败只提示，不回滚。
    const auto transfer = BuildTransfer();
    try {
        m_viewPanel->SendAction("Set", QJsonObject{{"viewId", "primary-3d"}, {"transfer", transfer}},
            [this](const QString& status, const QJsonObject& result) {
                if (status == "Succeeded" || status == "Observed") {
                    if (onPublished) onPublished();
                    return;
                }
                ShowBackendError("后端未接受当前传递函数。");
                std::cout << "TRANSFER backend status=" << status.toStdString()
                          << " message=" << result.value("message").toString().toStdString() << std::endl;
            });
    } catch (const std::exception& exception) {
        ShowBackendError("后端未接受当前传递函数。");
        std::cout << "TRANSFER backend exception=" << exception.what() << std::endl;
    }
}
void TransferEditor::ShowBackendError(const QString& message)
{
    m_error->setText(message);
    m_error->show();
}
bool TransferEditor::MoveNodeByKey(const QString& key, double scalar)
{
    bool color = true;
    int index = 0;
    if (!ParseKey(key, color, index) || !std::isfinite(scalar) || m_invalid) return false;
    const auto& source = color ? m_colors : m_opacities;
    if (index < 0 || index >= int(source.size())) return false;
    Node node = source[size_t(index)];
    node.scalar = scalar;
    std::vector<Node> candidate;
    int selected = index;
    SortWithSelected(source, node, candidate, selected);
    m_colorMode = color;
    if (!Validate(candidate, selected)) {
        m_error->setText("该位置与相邻节点重合，未发布。");
        m_error->show();
        return false;
    }
    (color ? m_colors : m_opacities) = candidate;
    m_selected = selected;
    m_invalid = false;
    SyncFields();
    m_publishTimer->start();
    if (onSelectionChanged) onSelectionChanged();
    return true;
}
void TransferEditor::closeEvent(QCloseEvent* event)
{
    // 关闭只隐藏；再次打开保留模型与选择。
    event->accept();
    hide();
}
}
