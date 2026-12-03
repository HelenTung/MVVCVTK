// 测试用途：菜单项统一绘制（勾选列/图标列/文本左缘/快捷键/子菜单箭头），
// 配合清理全局 QMenu 子控件 QSS 规则，确保 Qt 5.14 下代理样式不会被绕过。
#include "AlignedMenuStyle.h"
#include "ThemeTokens.h"
#include <QApplication>
#include <QColor>
#include <QFontMetrics>
#include <QMenu>
#include <QPainter>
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
constexpr int kMinRowHeight = 28;
constexpr int kSeparatorHeight = 9;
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
void SetTextPalette(QStyleOptionMenuItem* option, const QColor& color)
{
    option->palette.setColor(QPalette::Text, color);
    option->palette.setColor(QPalette::ButtonText, color);
    option->palette.setColor(QPalette::WindowText, color);
}
}
AlignedMenuProxyStyle::AlignedMenuProxyStyle(QStyle* baseStyle) : QProxyStyle(baseStyle)
{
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
    int width = kLeftPadding + kCheckWidth + kIconWidth;
    width += metrics.horizontalAdvance(text);
    if (!shortcut.isEmpty()) {
        width += kShortcutGap + metrics.horizontalAdvance(shortcut);
    }
    if (item->menuItemType == QStyleOptionMenuItem::SubMenu) {
        width += kArrowWidth;
    }
    width += kRightPadding;
    const int height = std::max(kMinRowHeight, metrics.height() + 10);
    return QSize(width, height);
}
void AlignedMenuProxyStyle::drawControl(ControlElement element, const QStyleOption* option,
    QPainter* painter, const QWidget* widget) const
{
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
        QStyleOptionMenuItem checkOption = *item;
        checkOption.rect = QRect(left, rect.top(), kCheckWidth, rect.height());
        SetTextPalette(&checkOption, textColor);
        QProxyStyle::drawPrimitive(PE_IndicatorMenuCheckMark, &checkOption, painter, widget);
    }
    const int iconLeft = left + kCheckWidth;
    if (!item->icon.isNull()) {
        const int iconSide = std::min(kIconWidth, std::max(0, rect.height() - 6));
        QRect iconRect(iconLeft + (kIconWidth - iconSide) / 2,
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
        rightReserve += kArrowWidth;
    }
    if (!shortcut.isEmpty()) {
        rightReserve += kShortcutGap + metrics.horizontalAdvance(shortcut);
    }
    const int textLeft = iconLeft + kIconWidth;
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
        QStyleOptionMenuItem arrowOption = *item;
        arrowOption.rect = QRect(rect.right() - kRightPadding - kArrowWidth + 1, rect.top(),
            kArrowWidth, rect.height());
        SetTextPalette(&arrowOption, textColor);
        QProxyStyle::drawPrimitive(PE_IndicatorArrowRight, &arrowOption, painter, widget);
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
