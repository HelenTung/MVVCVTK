// 测试用途：顶栏一级按钮/分隔符工厂与按可用宽度切换的响应式密度。
#pragma once
#include <QList>
#include <QString>
class QToolBar;
class QToolButton;
class QWidget;
namespace Manual {
enum class TopBarDensity { UltraCompact, Compact, Normal, Wide };
class TopBarLayout final {
public:
    explicit TopBarLayout(QToolBar* bar);
    QToolButton* MakeButton(const QString& text, const QString& objectName, bool primary,
        bool checkable, bool menuArrow, const QString& iconKind = QString());
    void AddSeparator();
    void Apply(int availableWidth);
    TopBarDensity GetDensity() const { return m_density; }
private:
    struct Button final {
        QToolButton* widget = nullptr;
        QWidget* iconGap = nullptr;
        QString text;
        bool hasIcon = false;
        bool hasArrow = false;
    };
    struct Separator final {
        QWidget* widget = nullptr;
    };
    int RequiredWidth(TopBarDensity density) const;
    int ButtonWidth(const Button& button, TopBarDensity density) const;
    void EnsureEdgeSpacers();
    QToolBar* m_bar = nullptr;
    QWidget* m_leftSpacer = nullptr;
    QWidget* m_rightSpacer = nullptr;
    QList<Button> m_buttons;
    QList<Separator> m_separators;
    TopBarDensity m_density = TopBarDensity::Compact;
    bool m_applied = false;
    bool m_overflowReported = false;
};
}
