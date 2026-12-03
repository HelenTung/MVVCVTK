// 测试用途：顶栏按钮工厂、分隔符与 4 档宽度自适应；QSS 负责纵向内边距与配色，
// 左右外边距由首尾对称占位控件承担，避免 QToolBarLayout 非对称 contentsMargins 的纵向错位。
#include "TopBarLayout.h"
#include "Support/WorkbenchStyle.h"
#include <QFrame>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QSizePolicy>
#include <QToolBar>
#include <QToolButton>
#include <algorithm>
#include <iostream>
namespace Manual {
namespace {
struct DensitySpec final {
    int extraPadding;
    int iconGap;
    int spacing;
    int margin;
    int groupGap;
};
constexpr DensitySpec kDensitySpecs[] = {
    {0, 2, 2, 2, 0},
    {0, 4, 3, 4, 0},
    {4, 6, 4, 8, 12},
    {8, 8, 6, 12, 24},
};
const DensitySpec& GetSpec(TopBarDensity density)
{
    const int index = std::clamp(static_cast<int>(density), 0, 3);
    return kDensitySpecs[index];
}
// 顶栏下拉箭头：自绘 1px 分隔线 + 细笔画“⌄”，按 dpr 抗锯齿，随按钮状态取色。
class TopBarArrow final : public QWidget {
public:
    explicit TopBarArrow(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFixedSize(14, 20);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        auto* button = qobject_cast<QToolButton*>(parentWidget());
        const bool light = button && (button->isChecked() || button->property("uiPrimary").toBool());
        const QColor tone = light ? QColor(255, 255, 255, 204) : QColor(237, 237, 237, 204);
        const qreal cy = height() / 2.0;
        QPen separator(tone, 1.0);
        separator.setCapStyle(Qt::FlatCap);
        painter.setPen(separator);
        painter.drawLine(QPointF(1.5, cy - 6), QPointF(1.5, cy + 6));
        QPen pen(tone, 1.4);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(pen);
        const qreal cx = width() - 5.5;
        painter.drawLine(QPointF(cx - 3.5, cy - 2.0), QPointF(cx, cy + 1.5));
        painter.drawLine(QPointF(cx, cy + 1.5), QPointF(cx + 3.5, cy - 2.0));
    }
};
// 顶栏 16×16 单色线图标：不引入外部资源，随按钮统一绘制。
QPixmap TopBarIconPixmap(const QString& kind)
{
    QPixmap pixmap(16, 16);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(QColor(237, 237, 237, 220), 1.4);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    if (kind == QLatin1String("folder")) {
        painter.drawLine(2, 5, 7, 5);
        painter.drawLine(7, 5, 8, 6);
        painter.drawLine(8, 6, 14, 6);
        painter.drawRect(QRectF(2.0, 6.0, 12.0, 7.0));
    } else if (kind == QLatin1String("eye")) {
        QPainterPath path;
        path.moveTo(1.5, 8.0);
        path.cubicTo(4.0, 3.5, 12.0, 3.5, 14.5, 8.0);
        path.cubicTo(12.0, 12.5, 4.0, 12.5, 1.5, 8.0);
        painter.drawPath(path);
        painter.drawEllipse(QPointF(8.0, 8.0), 2.2, 2.2);
    } else if (kind == QLatin1String("cube")) {
        painter.drawRect(QRectF(3.0, 5.0, 8.0, 8.0));
        painter.drawLine(3, 5, 6, 2);
        painter.drawLine(11, 5, 14, 2);
        painter.drawLine(6, 2, 14, 2);
        painter.drawLine(14, 2, 14, 10);
        painter.drawLine(14, 10, 11, 13);
    } else if (kind == QLatin1String("layers")) {
        painter.drawLine(2, 5, 8, 2);
        painter.drawLine(8, 2, 14, 5);
        painter.drawLine(14, 5, 8, 8);
        painter.drawLine(8, 8, 2, 5);
        painter.drawLine(2, 9, 8, 12);
        painter.drawLine(8, 12, 14, 9);
    } else if (kind == QLatin1String("ruler")) {
        painter.drawRect(QRectF(2.0, 6.0, 12.0, 5.0));
        for (int x = 4; x <= 12; x += 2) {
            painter.drawLine(x, 6, x, 9);
        }
    } else if (kind == QLatin1String("wrench")) {
        painter.drawEllipse(QPointF(5.0, 5.0), 2.6, 2.6);
        painter.drawLine(7, 7, 13, 13);
        painter.drawLine(11, 11, 13, 9);
    } else if (kind == QLatin1String("file-text")) {
        painter.drawRect(QRectF(3.0, 2.0, 10.0, 12.0));
        painter.drawLine(5, 5, 11, 5);
        painter.drawLine(5, 8, 11, 8);
        painter.drawLine(5, 11, 9, 11);
    }
    return pixmap;
}
// 分隔符容器：中间 1px 线，两侧留可随档位调整的组间隙。
class TopBarSeparator final : public QWidget {
public:
    explicit TopBarSeparator(QWidget* parent) : QWidget(parent)
    {
        setFixedHeight(24);
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        layout->addStretch(1);
        auto* line = new QFrame(this);
        line->setObjectName(QStringLiteral("topBarButtonSeparator"));
        line->setFrameShape(QFrame::VLine);
        line->setFixedWidth(1);
        line->setFixedHeight(24);
        layout->addWidget(line);
        layout->addStretch(1);
    }
};
}
TopBarLayout::TopBarLayout(QToolBar* bar) : m_bar(bar)
{
}
QToolButton* TopBarLayout::MakeButton(const QString& text, const QString& objectName, bool primary,
    bool checkable, bool menuArrow, const QString& iconKind)
{
    auto* button = new QToolButton(m_bar);
    button->setObjectName(objectName);
    button->setAccessibleName(text);
    button->setProperty("uiMode", true);
    if (primary) {
        button->setProperty("uiPrimary", true);
    }
    button->setCheckable(checkable);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setFont(GetWorkbenchFont());
    button->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    button->setFixedHeight(35);
    auto* line = new QHBoxLayout(button);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(0);
    // 两侧对称 stretch：宽屏多出的按钮宽度只变成文本两侧留白，不改图标/箭头位置。
    line->addStretch(1);
    QWidget* iconGap = nullptr;
    if (!iconKind.isEmpty()) {
        auto* icon = new QLabel(button);
        icon->setObjectName(QStringLiteral("topBarButtonIcon"));
        icon->setFixedSize(16, 16);
        icon->setPixmap(TopBarIconPixmap(iconKind));
        icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        line->addWidget(icon, 0);
        iconGap = new QWidget(button);
        iconGap->setAttribute(Qt::WA_TransparentForMouseEvents);
        iconGap->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        iconGap->setFixedWidth(GetSpec(m_density).iconGap);
        line->addWidget(iconGap, 0);
    }
    auto* label = new QLabel(text, button);
    label->setObjectName(QStringLiteral("topBarButtonText"));
    label->setAlignment(Qt::AlignCenter);
    label->setAttribute(Qt::WA_TransparentForMouseEvents);
    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    line->addWidget(label, 0);
    if (menuArrow) {
        // 下拉指示：自绘细竖线 + ⌄，不再依赖 QToolButton 默认菜单箭头。
        auto* arrow = new TopBarArrow(button);
        arrow->setObjectName(QStringLiteral("topBarButtonArrow"));
        line->addWidget(arrow, 0);
    }
    line->addStretch(1);
    Button record;
    record.widget = button;
    record.iconGap = iconGap;
    record.text = text;
    record.hasIcon = !iconKind.isEmpty();
    record.hasArrow = menuArrow;
    button->setMinimumWidth(ButtonWidth(record, m_density));
    m_buttons.append(record);
    return button;
}
void TopBarLayout::AddSeparator()
{
    if (!m_bar) {
        return;
    }
    auto* separator = new TopBarSeparator(m_bar);
    separator->setFixedWidth(1 + GetSpec(m_density).groupGap);
    m_bar->addWidget(separator);
    m_separators.append(Separator{separator});
}
int TopBarLayout::ButtonWidth(const Button& button, TopBarDensity density) const
{
    const auto& spec = GetSpec(density);
    const int textWidth = QFontMetrics(GetWorkbenchFont()).horizontalAdvance(button.text);
    // 16px 为 QSS padding 3px 7px 与 1px 边框的左右合计，与原型公式一致。
    int width = textWidth + 16 + 2 * spec.extraPadding;
    if (button.hasIcon) {
        width += 16 + spec.iconGap;
    }
    if (button.hasArrow) {
        width += 14;
    }
    return width;
}
int TopBarLayout::RequiredWidth(TopBarDensity density) const
{
    const auto& spec = GetSpec(density);
    int total = 2 * spec.margin;
    total += static_cast<int>(m_separators.size()) * (1 + spec.groupGap);
    // 工具栏内共 buttons + separators + 末尾 stretch 个项，项间间距比项数少一个。
    total += static_cast<int>(m_buttons.size() + m_separators.size()) * spec.spacing;
    for (const auto& button : m_buttons) {
        total += ButtonWidth(button, density);
    }
    return total;
}
void TopBarLayout::EnsureEdgeSpacers()
{
    if (!m_bar) {
        return;
    }
    // 首尾各一个零交互占位控件：QToolBarLayout 会在占位与首/尾按钮之间再插入
    // spec.spacing，因此占位宽度按 margin - spacing 计算，边缘总留白恰为 margin。
    if (!m_leftSpacer) {
        m_leftSpacer = new QWidget(m_bar);
        m_leftSpacer->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_leftSpacer->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        auto* firstAction = m_bar->actions().value(0, nullptr);
        m_bar->insertWidget(firstAction, m_leftSpacer);
    }
    if (!m_rightSpacer) {
        m_rightSpacer = new QWidget(m_bar);
        m_rightSpacer->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_rightSpacer->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        m_bar->insertWidget(nullptr, m_rightSpacer);
    }
}
void TopBarLayout::Apply(int availableWidth)
{
    if (!m_bar || availableWidth <= 0) {
        return;
    }
    EnsureEdgeSpacers();
    TopBarDensity chosen = TopBarDensity::UltraCompact;
    bool fits = false;
    for (int index = static_cast<int>(TopBarDensity::Wide); index >= 0; --index) {
        const auto density = static_cast<TopBarDensity>(index);
        if (RequiredWidth(density) <= availableWidth) {
            chosen = density;
            fits = true;
            break;
        }
    }
    if (!fits && m_bar->isVisible() && !m_overflowReported) {
        m_overflowReported = true;
        std::cout << "TOPBAR layout overflow available=" << availableWidth
                  << " required=" << RequiredWidth(TopBarDensity::UltraCompact) << std::endl;
    }
    // 只在档位真正变化时改布局，逐像素 resize 不重建、不 repolish。
    if (m_applied && chosen == m_density) {
        return;
    }
    m_applied = true;
    m_density = chosen;
    const auto& spec = GetSpec(chosen);
    // 不再改 QToolBarLayout 的 contentsMargins：Qt 5.14 对该边距按 QSize(top,left)
    // 取横纵起点，横向非对称设置会把按钮整体下移 margin 像素并裁掉底边。
    if (auto* layout = m_bar->layout()) {
        layout->setSpacing(spec.spacing);
    }
    const int edgeWidth = std::max(0, spec.margin - spec.spacing);
    if (m_leftSpacer) {
        m_leftSpacer->setFixedWidth(edgeWidth);
    }
    if (m_rightSpacer) {
        m_rightSpacer->setFixedWidth(edgeWidth);
    }
    for (auto& button : m_buttons) {
        if (button.iconGap) {
            button.iconGap->setFixedWidth(spec.iconGap);
        }
        if (button.widget) {
            button.widget->setMinimumWidth(ButtonWidth(button, chosen));
        }
    }
    for (auto& separator : m_separators) {
        if (separator.widget) {
            separator.widget->setFixedWidth(1 + spec.groupGap);
        }
    }
}
}
