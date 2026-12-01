// 测试用途：HSV 色环 + SV 方块自绘取色器；替代原生 QColorDialog（白底/模态均禁止）。
#include "VgmaxColorPicker.h"
#include "ThemeTokens.h"
#include <QConicalGradient>
#include <QGridLayout>
#include <QIntValidator>
#include <QLinearGradient>
#include <QPointer>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QSlider>
#include <QVBoxLayout>
#include <QWidget>
#include <cmath>

namespace Manual {
namespace {
constexpr double kPi = 3.14159265358979323846;
QString Hex(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}
}
class VgmaxColorWheel final : public QWidget {
public:
    explicit VgmaxColorWheel(QWidget* parent = nullptr) : QWidget(parent)
    {
        setObjectName(QStringLiteral("vgmax-color-wheel"));
        setMinimumSize(176, 176);
        setMaximumSize(176, 176);
        setCursor(Qt::CrossCursor);
    }
    void SetColor(const QColor& color)
    {
        const int hue = color.hsvHue() < 0 ? 0 : color.hsvHue();
        m_hue = hue;
        m_saturation = color.hsvSaturationF();
        m_value = color.valueF();
        update();
    }
    QColor Color() const
    {
        QColor color = QColor::fromHsvF(qBound(0, m_hue, 359) / 359.0, m_saturation, m_value);
        return color;
    }
    std::function<void(const QColor&)> onChanged;
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QPointF center(width() / 2.0, height() / 2.0);
        const double outer = std::min(width(), height()) / 2.0 - 2.0;
        const double inner = outer - 20.0;
        QConicalGradient hue(center, 90.0);
        for (int step = 0; step <= 36; ++step)
            hue.setColorAt(step / 36.0, QColor::fromHsvF((step % 36) / 36.0, 1.0, 1.0));
        painter.setPen(Qt::NoPen);
        QPainterPath ring;
        ring.addEllipse(center, outer, outer);
        ring.addEllipse(center, inner, inner);
        painter.setClipPath(ring);
        painter.setBrush(hue);
        painter.drawEllipse(center, outer, outer);
        painter.setClipping(false);
        // 色相指示：环形上的小方块。
        const double angle = (m_hue / 359.0) * 2.0 * kPi - kPi / 2.0;
        const double radius = (outer + inner) / 2.0;
        const QPointF marker(center.x() + std::cos(angle) * radius,
            center.y() + std::sin(angle) * radius);
        painter.setPen(QPen(Qt::white, 2.0));
        painter.setBrush(QColor::fromHsvF(m_hue / 359.0, 1.0, 1.0));
        painter.drawRect(QRectF(marker.x() - 5, marker.y() - 5, 10, 10));
        // SV 方块（内接方形）。
        const double side = inner * 1.41421356237;
        const QRectF square(center.x() - side / 2.0, center.y() - side / 2.0, side, side);
        QLinearGradient whiteToHue(square.topLeft(), square.topRight());
        whiteToHue.setColorAt(0.0, Qt::white);
        whiteToHue.setColorAt(1.0, QColor::fromHsvF(m_hue / 359.0, 1.0, 1.0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(whiteToHue);
        painter.drawRect(square);
        QLinearGradient transparentToBlack(square.topLeft(), square.bottomLeft());
        transparentToBlack.setColorAt(0.0, QColor(0, 0, 0, 0));
        transparentToBlack.setColorAt(1.0, QColor(0, 0, 0, 255));
        painter.setBrush(transparentToBlack);
        painter.drawRect(square);
        // SV 指示点。
        const QPointF sv(square.left() + m_saturation * side, square.top() + (1.0 - m_value) * side);
        painter.setPen(QPen(Qt::white, 2.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(sv, 5.0, 5.0);
        painter.setPen(QPen(Qt::black, 1.0));
        painter.drawEllipse(sv, 6.0, 6.0);
    }
    void mousePressEvent(QMouseEvent* event) override { Handle(event->pos()); }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (event->buttons() & Qt::LeftButton) Handle(event->pos());
    }
private:
    void Handle(const QPoint& position)
    {
        const QPointF center(width() / 2.0, height() / 2.0);
        const double outer = std::min(width(), height()) / 2.0 - 2.0;
        const double inner = outer - 20.0;
        const double dx = position.x() - center.x();
        const double dy = position.y() - center.y();
        const double distance = std::hypot(dx, dy);
        const double side = inner * 1.41421356237;
        const QRectF square(center.x() - side / 2.0, center.y() - side / 2.0, side, side);
        if (distance >= inner && distance <= outer + 2.0) {
            double angle = std::atan2(dy, dx) + kPi / 2.0;
            if (angle < 0) angle += 2.0 * kPi;
            m_hue = qBound(0, qRound(angle / (2.0 * kPi) * 359.0), 359);
        } else if (square.contains(position)) {
            m_saturation = qBound(0.0, (position.x() - square.left()) / square.width(), 1.0);
            m_value = qBound(0.0, 1.0 - (position.y() - square.top()) / square.height(), 1.0);
        } else {
            return;
        }
        update();
        if (onChanged) onChanged(Color());
    }
    int m_hue = 0;
    double m_saturation = 0.0;
    double m_value = 1.0;
};

VgmaxColorPicker::VgmaxColorPicker(QWidget* parent, const QColor& initial, bool withAlpha)
    : VgmaxDialog(QStringLiteral("颜色"), parent,
        Options{FrameStyle::FramelessTool, false, false, 448, 276}),
    m_color(initial.isValid() ? initial : QColor(Qt::white)), m_withAlpha(withAlpha)
{
    setObjectName(QStringLiteral("vgmaxColorPicker"));
    setMinimumSize(448, 276);
    auto* row = new QWidget(this);
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(12);
    m_wheel = new VgmaxColorWheel(row);
    m_wheel->SetColor(m_color);
    m_wheel->onChanged = [this](const QColor& color) {
        if (m_syncing) return;
        ApplyColor(color, true);
    };
    rowLayout->addWidget(m_wheel, 0, Qt::AlignTop);
    auto* column = new QWidget(row);
    auto* columnLayout = new QVBoxLayout(column);
    columnLayout->setContentsMargins(0, 0, 0, 0);
    columnLayout->setSpacing(6);
    auto* hexRow = new QHBoxLayout;
    hexRow->setSpacing(6);
    auto* hexLabel = new QLabel(QStringLiteral("Hex"), column);
    hexLabel->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
    m_hex = new QLineEdit(column);
    m_hex->setObjectName(QStringLiteral("vgmax-color-hex"));
    m_hex->setMaxLength(9);
    m_hex->setMinimumWidth(110);
    hexRow->addWidget(hexLabel, 0);
    hexRow->addWidget(m_hex, 1);
    columnLayout->addLayout(hexRow);
    auto* rgbRow = new QHBoxLayout;
    rgbRow->setSpacing(4);
    const auto makeChannelEdit = [&](const QString& name, const QString& prefix) {
        auto* label = new QLabel(prefix, column);
        label->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
        auto* edit = new QLineEdit(column);
        edit->setObjectName(name);
        edit->setValidator(new QIntValidator(0, 255, edit));
        edit->setMaxLength(3);
        edit->setAlignment(Qt::AlignCenter);
        edit->setFixedWidth(52);
        edit->setStyleSheet(QStringLiteral("QLineEdit{padding:1px 4px;}"));
        rgbRow->addWidget(label, 0);
        rgbRow->addWidget(edit, 0);
        return edit;
    };
    m_red = makeChannelEdit(QStringLiteral("vgmax-color-red"), QStringLiteral("R"));
    m_green = makeChannelEdit(QStringLiteral("vgmax-color-green"), QStringLiteral("G"));
    m_blue = makeChannelEdit(QStringLiteral("vgmax-color-blue"), QStringLiteral("B"));
    rgbRow->addStretch(1);
    columnLayout->addLayout(rgbRow);
    if (m_withAlpha) {
        auto* alphaRow = new QHBoxLayout;
        alphaRow->setSpacing(6);
        auto* label = new QLabel(QStringLiteral("A"), column);
        label->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
        m_alphaSlider = new QSlider(Qt::Horizontal, column);
        m_alphaSlider->setObjectName(QStringLiteral("vgmax-color-alpha-slider"));
        m_alphaSlider->setRange(0, 255);
        m_alpha = new QLineEdit(column);
        m_alpha->setObjectName(QStringLiteral("vgmax-color-alpha"));
        m_alpha->setValidator(new QIntValidator(0, 255, m_alpha));
        m_alpha->setMaxLength(3);
        m_alpha->setAlignment(Qt::AlignCenter);
        m_alpha->setFixedWidth(52);
        m_alpha->setStyleSheet(QStringLiteral("QLineEdit{padding:1px 4px;}"));
        alphaRow->addWidget(label, 0);
        alphaRow->addWidget(m_alphaSlider, 1);
        alphaRow->addWidget(m_alpha, 0);
        columnLayout->addLayout(alphaRow);
    }
    auto* presetTitle = new QLabel(QStringLiteral("常用"), column);
    presetTitle->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
    columnLayout->addWidget(presetTitle, 0);
    auto* presets = new QWidget(column);
    auto* presetGrid = new QGridLayout(presets);
    presetGrid->setContentsMargins(0, 0, 0, 0);
    presetGrid->setSpacing(4);
    const QStringList colors{
        "#ffffff", "#000000", "#d9534f", "#f0ad4e", "#5cb85c", "#5bc0de",
        "#337ab7", "#9b59b6", "#bdbdbd", "#315f9d", "#ff9292", "#e2bc7a"};
    for (int index = 0; index < colors.size(); ++index) {
        auto* swatch = new QPushButton(presets);
        swatch->setObjectName(QStringLiteral("vgmax-color-preset-%1").arg(index));
        swatch->setFixedSize(26, 20);
        swatch->setCursor(Qt::PointingHandCursor);
        swatch->setStyleSheet(QStringLiteral(
            "QPushButton{background:%1;border:1px solid #505050;border-radius:2px;}"
            "QPushButton:hover{border:2px solid #b7d5ff;}").arg(colors.at(index)));
        swatch->setToolTip(colors.at(index));
        connect(swatch, &QPushButton::clicked, this, [this, color = QColor(colors.at(index))] {
            SetColor(color);
            ApplyColor(color, false);
        });
        presetGrid->addWidget(swatch, index / 6, index % 6);
    }
    columnLayout->addWidget(presets, 0);
    auto* swatchRow = new QHBoxLayout;
    swatchRow->setSpacing(6);
    auto* swatchCaption = new QLabel(QStringLiteral("预览"), column);
    swatchCaption->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
    m_swatch = new QWidget(column);
    m_swatch->setObjectName(QStringLiteral("vgmax-color-swatch"));
    m_swatch->setMinimumSize(72, 24);
    swatchRow->addWidget(swatchCaption, 0);
    swatchRow->addWidget(m_swatch, 1);
    columnLayout->addLayout(swatchRow);
    columnLayout->addStretch(1);
    rowLayout->addWidget(column, 1);
    Body()->addWidget(row, 1);
    auto* cancel = AddFooterButton(QStringLiteral("取消"), false,
        QStringLiteral("vgmax-color-cancel"));
    auto* accept = AddFooterButton(QStringLiteral("确定"), true,
        QStringLiteral("vgmax-color-accept"));
    connect(cancel, &QPushButton::clicked, this, &QDialog::close);
    connect(accept, &QPushButton::clicked, this, [this] {
        const auto color = m_color;
        const auto callback = m_accepted;
        hide();
        if (callback) callback(color);
    });
    connect(m_hex, &QLineEdit::editingFinished, this, [this] {
        auto text = m_hex->text().trimmed();
        if (!text.startsWith('#')) text.prepend('#');
        const QColor color(text);
        if (color.isValid()) ApplyColor(color, false);
        else UpdateHex();
    });
    // QLineEdit 通道：当前文本都能解析为 0..255 整数时实时应用；失焦时规范回写。
    const auto channelValues = [this](int& red, int& green, int& blue, int& alpha) {
        bool redOk = false, greenOk = false, blueOk = false, alphaOk = true;
        red = m_red->text().toInt(&redOk);
        green = m_green->text().toInt(&greenOk);
        blue = m_blue->text().toInt(&blueOk);
        alpha = 255;
        if (m_alpha) alpha = m_alpha->text().toInt(&alphaOk);
        return redOk && greenOk && blueOk && alphaOk
            && red >= 0 && red <= 255 && green >= 0 && green <= 255
            && blue >= 0 && blue <= 255 && alpha >= 0 && alpha <= 255;
    };
    const auto applyChannels = [this, channelValues] {
        if (m_syncing) return;
        int red = 0, green = 0, blue = 0, alpha = 255;
        if (!channelValues(red, green, blue, alpha)) return;
        ApplyColor(QColor(red, green, blue, alpha), false);
    };
    const auto commitChannel = [this, applyChannels] {
        if (m_syncing) return;
        applyChannels();
        SyncControls();
    };
    for (auto* edit : {m_red, m_green, m_blue}) {
        connect(edit, &QLineEdit::textEdited, this,
            [applyChannels](const QString&) { applyChannels(); });
        connect(edit, &QLineEdit::editingFinished, this, commitChannel);
    }
    if (m_alpha) {
        connect(m_alpha, &QLineEdit::textEdited, this,
            [applyChannels](const QString&) { applyChannels(); });
        connect(m_alpha, &QLineEdit::editingFinished, this, commitChannel);
        connect(m_alphaSlider, &QSlider::valueChanged, this,
            [this, applyChannels](int value) {
                if (m_syncing) return;
                m_alpha->setText(QString::number(value));
                applyChannels();
            });
    }
    SyncControls();
}

void VgmaxColorPicker::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    SyncControls();
}

void VgmaxColorPicker::SetColor(const QColor& color)
{
    if (!color.isValid()) return;
    m_color = color;
    SyncControls();
}

void VgmaxColorPicker::ApplyColor(const QColor& color, bool fromWheel)
{
    if (!color.isValid()) return;
    m_color = color;
    if (fromWheel) {
        SyncControls();
    } else {
        if (m_wheel) {
            m_syncing = true;
            m_wheel->SetColor(color);
            m_syncing = false;
        }
        SyncControls();
    }
    if (onColorChanged) onColorChanged(m_color);
}

void VgmaxColorPicker::UpdateHex()
{
    if (!m_hex) return;
    const bool alpha = m_withAlpha && m_color.alpha() < 255;
    m_hex->setText(alpha ? m_color.name(QColor::HexArgb) : m_color.name(QColor::HexRgb));
}

void VgmaxColorPicker::SyncControls()
{
    m_syncing = true;
    UpdateHex();
    if (m_red) m_red->setText(QString::number(m_color.red()));
    if (m_green) m_green->setText(QString::number(m_color.green()));
    if (m_blue) m_blue->setText(QString::number(m_color.blue()));
    if (m_alpha) m_alpha->setText(QString::number(m_color.alpha()));
    if (m_alphaSlider) m_alphaSlider->setValue(m_color.alpha());
    if (m_swatch) {
        const auto audit = AuditColor(m_color);
        m_swatch->setStyleSheet(QStringLiteral(
            "QWidget#vgmax-color-swatch{background:rgba(%1,%2,%3,%4);"
            "border:1px solid %5;border-radius:2px;}")
            .arg(audit.red()).arg(audit.green()).arg(audit.blue())
            .arg(QString::number(m_color.alphaF(), 'f', 3))
            .arg(Hex(IndustrialDarkTokens().divider)));
    }
    m_syncing = false;
}

VgmaxColorPicker* VgmaxColorPicker::ShowFor(QWidget* parent, const QColor& initial,
    bool withAlpha, std::function<void(const QColor&)> onAccepted)
{
    if (!parent) return nullptr;
    static QPointer<VgmaxColorPicker> current;
    if (current) {
        current->SetColor(initial);
        current->m_accepted = std::move(onAccepted);
        current->show();
        current->raise();
        current->activateWindow();
        return current;
    }
    auto* picker = new VgmaxColorPicker(parent, initial, withAlpha);
    picker->setAttribute(Qt::WA_DeleteOnClose, true);
    picker->m_accepted = std::move(onAccepted);
    current = picker;
    picker->show();
    picker->raise();
    return picker;
}
}
