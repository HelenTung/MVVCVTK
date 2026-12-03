// 测试用途：应用级菜单代理样式，统一菜单框、勾选列/图标列/文本左缘，并共享菜单外观入口。
#pragma once
#include <QProxyStyle>
class QMenu;
class QPainter;
class QStyle;
class QStyleOption;
class QWidget;
namespace Manual {
class AlignedMenuProxyStyle final : public QProxyStyle {
public:
    explicit AlignedMenuProxyStyle(QStyle* baseStyle = nullptr);
    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
        QPainter* painter, const QWidget* widget = nullptr) const override;
    void drawControl(ControlElement element, const QStyleOption* option,
        QPainter* painter, const QWidget* widget = nullptr) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr,
        const QWidget* widget = nullptr) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption* option,
        const QSize& size, const QWidget* widget) const override;
};
class AlignedMenuStyle final {
public:
    // 统一菜单窗口属性：无系统重阴影，边框/圆角由 QSS token 控制。
    static void ApplyMenuStyle(QMenu* menu);
};
}
