// 测试用途：菜单项统一绘制（勾选列/图标列/文本左缘/快捷键/子菜单箭头），
// 配合清理全局 QMenu 子控件 QSS 规则，确保 Qt 5.14 下代理样式不会被绕过。
#include "AlignedMenuStyle.h"
#include "ThemeTokens.h"
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QFontMetrics>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QStyleOptionMenuItem>
#include <algorithm>
namespace Manual {
namespace {
constexpr int kLeftPadding = 6;
constexpr int kCheckWidth = 20;
constexpr int kIconWidth = 18;
constexpr int kShortcutGap = 20;
constexpr int kRightPadding = 12;
constexpr int kArrowWidth = 14;
constexpr int kArrowGap = 8;
constexpr int kMinRowHeight = 28;
constexpr int kSeparatorHeight = 9;
// 菜单框外观：替代原全局 QSS QMenu 规则的 1px 边框 + 4px 内边距 + 2px 圆角。
constexpr int kMenuBorder = 1;
constexpr int kMenuPadding = 4;
constexpr double kMenuRadius = 2.0;
QColor AuditMenuColor(const QColor& color)
{
    if (!qApp || !qApp->property("uiAuditGrayscale").toBool()) {
        return color;
    }
    const int gray = qGray(color.rgb());
    return QColor(gray, gray, gray, color.alpha());
}
void SplitMenuText(const QString& source, QString* text, QString* shortcut)
{
    const int tab = source.indexOf(QLatin1Char('\t'));
    if (tab < 0) {
        *text = source;
        shortcut->clear();
        return;
    }
    *text = source.left(tab);
    *shortcut = source.mid(tab + 1);
}
// 仅当同一菜单存在图标项时预留 18px 图标槽；无图标菜单紧邻勾选列显示文本。
int MenuIconSlotWidth(const QWidget* widget)
{
    const auto* menu = qobject_cast<const QMenu*>(widget);
    if (!menu) {
        return kIconWidth;
    }
    for (const auto* action : menu->actions()) {
        if (action && !action->icon().isNull()) {
            return kIconWidth;
        }
    }
    return 0;
}
// 勾选标记与子菜单箭头全部矢量化，避免 Win10/11 UxTheme 原生浅色位图
// 在深色菜单底上对比度异常，同时让颜色走 AuditMenuColor 灰度链路。
void DrawMenuCheckMark(QPainter* painter, const QRect& rect, const QColor& color)
{
    const QPointF center = rect.center();
    const qreal size = std::min(10.0, rect.height() * 0.38);
    QPainterPath path;
    path.moveTo(center.x() - size * 0.55, center.y() + size * 0.02);
    path.lineTo(center.x() - size * 0.12, center.y() + size * 0.42);
    path.lineTo(center.x() + size * 0.60, center.y() - size * 0.38);
    painter->setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path);
}
void DrawMenuArrow(QPainter* painter, const QRect& rect, const QColor& color)
{
    const QPointF center = rect.center();
    const qreal size = std::min(4.5, rect.height() * 0.18);
    QPainterPath path;
    path.moveTo(center.x() - size * 0.70, center.y() - size);
    path.lineTo(center.x() + size * 0.50, center.y());
    path.lineTo(center.x() - size * 0.70, center.y() + size);
    painter->setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path);
}
}
AlignedMenuProxyStyle::AlignedMenuProxyStyle(QStyle* baseStyle) : QProxyStyle(baseStyle)
{
}
int AlignedMenuProxyStyle::pixelMetric(PixelMetric metric, const QStyleOption* option,
    const QWidget* widget) const
{
    switch (metric) {
    case PM_MenuPanelWidth:
        return kMenuBorder;
    case PM_MenuHMargin:
    case PM_MenuVMargin:
        return kMenuPadding;
    case PM_MenuDesktopFrameWidth:
        return 0;
    default:
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
}
void AlignedMenuProxyStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* option,
    QPainter* painter, const QWidget* widget) const
{
    if (!painter || !option || (element != PE_PanelMenu && element != PE_FrameMenu)) {
        QProxyStyle::drawPrimitive(element, option, painter, widget);
        return;
    }
    const auto& tokens = IndustrialDarkTokens();
    const QRect rect = option->rect;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->fillRect(rect, AuditMenuColor(tokens.surface));
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(AuditMenuColor(tokens.divider), kMenuBorder));
    painter->drawRoundedRect(QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5),
        kMenuRadius, kMenuRadius);
    painter->restore();
}
QSize AlignedMenuProxyStyle::sizeFromContents(ContentsType type, const QStyleOption* option,
    const QSize& size, const QWidget* widget) const
{
    if (type != CT_MenuItem) {
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    }
    const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
    if (!item) {
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    }
    if (item->menuItemType == QStyleOptionMenuItem::Separator) {
        return QSize(2, kSeparatorHeight);
    }
    QString text;
    QString shortcut;
    SplitMenuText(item->text, &text, &shortcut);
    const QFontMetrics metrics(item->font);
    int width = kLeftPadding + kCheckWidth + MenuIconSlotWidth(widget);
    width += metrics.horizontalAdvance(text);
    if (!shortcut.isEmpty()) {
        width += kShortcutGap + metrics.horizontalAdvance(shortcut);
    }
    if (item->menuItemType == QStyleOptionMenuItem::SubMenu) {
        width += kArrowGap + kArrowWidth;
    }
    width += kRightPadding;
    const int height = std::max(kMinRowHeight, metrics.height() + 10);
    return QSize(width, height);
}
void AlignedMenuProxyStyle::drawControl(ControlElement element, const QStyleOption* option,
    QPainter* painter, const QWidget* widget) const
{
    if (element == CE_MenuEmptyArea) {
        if (painter && option) {
            painter->fillRect(option->rect, AuditMenuColor(IndustrialDarkTokens().surface));
        }
        return;
    }
    if (element != CE_MenuItem || !painter) {
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }
    const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
    if (!item) {
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }
    const auto& tokens = IndustrialDarkTokens();
    if (item->menuItemType == QStyleOptionMenuItem::Separator) {
        const int y = item->rect.center().y();
        painter->save();
        painter->setPen(QPen(AuditMenuColor(tokens.divider), 1.0));
        painter->drawLine(item->rect.left() + 8, y, item->rect.right() - 8, y);
        painter->restore();
        return;
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRect rect = item->rect;
    const bool enabled = item->state & State_Enabled;
    const bool selected = enabled && (item->state & State_Selected);
    const bool checkable = item->checkType != QStyleOptionMenuItem::NotCheckable;
    const QColor textColor = !enabled ? AuditMenuColor(tokens.disabledText)
        : selected ? QColor(255, 255, 255) : AuditMenuColor(tokens.text);
    if (selected) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(AuditMenuColor(tokens.primary));
        painter->drawRoundedRect(rect.adjusted(0, 1, 0, -1), 2.0, 2.0);
    }
    const int left = rect.left() + kLeftPadding;
    if (checkable && item->checked) {
        DrawMenuCheckMark(painter, QRect(left, rect.top(), kCheckWidth, rect.height()), textColor);
    }
    const int iconSlot = MenuIconSlotWidth(widget);
    const int iconLeft = left + kCheckWidth;
    if (!item->icon.isNull() && iconSlot > 0) {
        const int iconSide = std::min(kIconWidth, std::max(0, rect.height() - 6));
        QRect iconRect(iconLeft + (iconSlot - iconSide) / 2,
            rect.top() + (rect.height() - iconSide) / 2, iconSide, iconSide);
        const QIcon::Mode mode = enabled ? QIcon::Normal : QIcon::Disabled;
        const QIcon::State state = item->checked ? QIcon::On : QIcon::Off;
        item->icon.paint(painter, iconRect, Qt::AlignCenter, mode, state);
    }
    QString text;
    QString shortcut;
    SplitMenuText(item->text, &text, &shortcut);
    const QFontMetrics metrics(item->font);
    const bool hasArrow = item->menuItemType == QStyleOptionMenuItem::SubMenu;
    int rightReserve = kRightPadding;
    if (hasArrow) {
        rightReserve += kArrowGap + kArrowWidth;
    }
    if (!shortcut.isEmpty()) {
        rightReserve += kShortcutGap + metrics.horizontalAdvance(shortcut);
    }
    const int textLeft = iconLeft + iconSlot;
    const QRect textRect(textLeft, rect.top(), std::max(0, rect.right() - rightReserve - textLeft + 1),
        rect.height());
    painter->setFont(item->font);
    painter->setPen(textColor);
    painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine
        | Qt::TextShowMnemonic, text);
    if (!shortcut.isEmpty()) {
        const int shortcutWidth = metrics.horizontalAdvance(shortcut);
        const QRect shortcutRect(rect.right() - kRightPadding - shortcutWidth + 1, rect.top(),
            shortcutWidth, rect.height());
        painter->setPen(enabled ? AuditMenuColor(tokens.muted) : AuditMenuColor(tokens.disabledText));
        painter->drawText(shortcutRect, Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine,
            shortcut);
    }
    if (hasArrow) {
        DrawMenuArrow(painter,
            QRect(rect.right() - kRightPadding - kArrowWidth + 1, rect.top(),
                kArrowWidth, rect.height()),
            textColor);
    }
    painter->restore();
}
void AlignedMenuStyle::ApplyMenuStyle(QMenu* menu)
{
    if (!menu) {
        return;
    }
    menu->setWindowFlags(menu->windowFlags() | Qt::NoDropShadowWindowHint);
    menu->setAttribute(Qt::WA_TranslucentBackground, false);
}
}
