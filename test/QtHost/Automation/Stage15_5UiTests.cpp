// 测试用途：Stage-15.5 T7 顶栏三档宽度与 T8 菜单/下拉/对象树对齐近景实拍。
// 只经真实工具栏、菜单、对象树与导入弹窗控件取证；不读 Feature 私有成员。
#include "Stage15_5UserFixTests.h"
#include "Stage15_5TestSupport.h"
#include "App/ImportDialog.h"
#include "App/TestWindow.h"
#include "Support/ObjectBrowser.h"
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFontMetrics>
#include <QFrame>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QList>
#include <QMargins>
#include <QMenu>
#include <QPainter>
#include <QPair>
#include <QPointer>
#include <QStyle>
#include <QStyleOptionMenuItem>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <algorithm>
#include <cmath>

namespace Manual {
namespace {
constexpr int kCheckColumnWidth = 20;
constexpr int kIconColumnWidth = 18;
constexpr int kLeftPadding = 6;

struct AlignmentResult final {
    int items = 0;
    int expected = 0;
    int minLeft = 0;
    int maxLeft = 0;
    int minHeight = 0;
    int maxHeight = 0;
    bool aligned = false;
    QString detail;
};

QImage RenderMenuItem(QMenu* menu, QAction* action, const QRect& rect, const QString& text)
{
    QImage canvas(rect.size(), QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    QPainter painter(&canvas);
    QStyleOptionMenuItem option;
    option.initFrom(menu);
    option.rect = QRect(QPoint(0, 0), rect.size());
    option.state = QStyle::State_Enabled;
    option.menuItemType = action->menu() ? QStyleOptionMenuItem::SubMenu
        : QStyleOptionMenuItem::Normal;
    option.checkType = action->isCheckable() ? QStyleOptionMenuItem::NonExclusive
        : QStyleOptionMenuItem::NotCheckable;
    option.checked = action->isChecked();
    option.text = text;
    option.font = action->font().resolve(menu->font());
    option.icon = action->icon();
    menu->style()->drawControl(QStyle::CE_MenuItem, &option, &painter, menu);
    painter.end();
    return canvas;
}

int PixelDistance(QRgb left, QRgb right)
{
    return std::abs(qRed(left) - qRed(right)) + std::abs(qGreen(left) - qGreen(right))
        + std::abs(qBlue(left) - qBlue(right)) + std::abs(qAlpha(left) - qAlpha(right));
}

int MeasureTextInkLeft(QMenu* menu, QAction* action, const QRect& rect)
{
    const QImage filled = RenderMenuItem(menu, action, rect, action->text());
    const QImage blank = RenderMenuItem(menu, action, rect, QString());
    if (filled.isNull() || blank.isNull()) return -1;
    for (int x = 0; x < filled.width(); ++x) {
        for (int y = 0; y < filled.height(); ++y) {
            if (PixelDistance(filled.pixel(x, y), blank.pixel(x, y)) > 16) return x;
        }
    }
    return -1;
}

AlignmentResult MeasureMenuAlignment(QMenu& menu)
{
    AlignmentResult result;
    int iconSlot = 0;
    for (const auto* action : menu.actions()) {
        if (action && !action->icon().isNull()) {
            iconSlot = kIconColumnWidth;
            break;
        }
    }
    result.expected = kLeftPadding + kCheckColumnWidth + iconSlot;
    bool first = true;
    bool measurable = true;
    QStringList offsets;
    QStringList heights;
    for (auto* action : menu.actions()) {
        if (!action || action->isSeparator() || action->text().isEmpty()) continue;
        const QRect rect = menu.actionGeometry(action);
        if (!rect.isValid()) {
            measurable = false;
            continue;
        }
        const int left = MeasureTextInkLeft(&menu, action, rect);
        if (left < 0) {
            measurable = false;
            continue;
        }
        if (first) {
            result.minLeft = left;
            result.maxLeft = left;
            result.minHeight = rect.height();
            result.maxHeight = rect.height();
            first = false;
        } else {
            result.minLeft = std::min(result.minLeft, left);
            result.maxLeft = std::max(result.maxLeft, left);
            result.minHeight = std::min(result.minHeight, rect.height());
            result.maxHeight = std::max(result.maxHeight, rect.height());
        }
        ++result.items;
        offsets << QString::number(left);
        if (std::abs(left - result.expected) > 1) measurable = false;
        heights << QString::number(rect.height());
    }
    // 验收口径：每项文本左缘 = 6px 左内边距 + 20px 勾选列（+18px 图标槽）±1px；
    // 项间跨度允许 ≤2px 以容纳中英文字形左轴承差异；行高不低于 28px。
    // 代理样式未被绕过时首项即应命中该常数。
    result.aligned = measurable && result.items > 0
        && result.maxLeft - result.minLeft <= 2
        && result.maxHeight - result.minHeight <= 1
        && result.minHeight >= 28;
    result.detail = QStringLiteral("items=%1 expected=%2 lefts=%3 heights=%4")
        .arg(result.items).arg(result.expected).arg(offsets.join(QLatin1Char('/')),
            heights.join(QLatin1Char('/')));
    return result;
}

bool PopupMenu(QMenu* menu, const QPoint& global)
{
    if (!menu) return false;
    menu->popup(global);
    const bool shown = WaitUntil([menu] {
        return menu->isVisible();
    }, 3000);
    Pump(140);
    return shown;
}

bool MenuHasText(QMenu* menu, const QString& text)
{
    if (!menu) return false;
    for (const auto* action : menu->actions())
        if (action && !action->isSeparator() && action->text() == text) return true;
    return false;
}

QMenu* FindSubmenu(QMenu* menu, const QString& title)
{
    if (!menu) return nullptr;
    for (auto* action : menu->actions()) {
        if (action && action->menu() && action->text() == title) return action->menu();
    }
    return nullptr;
}

void CheckMenu(Stage15_5Case& test, Stage15_5Recorder& recorder, QMenu* menu,
    const QString& context, const QString& shotPath, QMenu* extra = nullptr)
{
    if (!menu || !menu->isVisible()) {
        test.Check(false, context + QStringLiteral(" menu-not-visible"));
        return;
    }
    test.Check(menu->windowFlags().testFlag(Qt::NoDropShadowWindowHint),
        context + QStringLiteral(" no-drop-shadow"));
    const AlignmentResult alignment = MeasureMenuAlignment(*menu);
    test.Check(alignment.aligned, context + QStringLiteral(" align ") + alignment.detail);
    Stage15_5Shot shot;
    const bool saved = SaveMenuShot(menu, shotPath, &shot, extra);
    QString validate;
    const bool valid = saved && ValidateShotFile(shotPath, &shot, &validate);
    test.Check(valid, context + QStringLiteral(" shot ") + validate);
    if (saved) {
        shot.note = context;
        recorder.AddShot(shot);
    }
}

void RunTopBarCase(TestWindow& window, Stage15_5Recorder& recorder, const QString& outputDir,
    bool highDpi)
{
    Stage15_5Case test(recorder, QStringLiteral("T7"));
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    QList<QPair<int, int>> sizes;
    if (highDpi) {
        sizes << qMakePair(1280, 800) << qMakePair(1024, 640);
    } else {
        sizes << qMakePair(1920, 1080) << qMakePair(1440, 900)
              << qMakePair(1280, 800) << qMakePair(1024, 640);
    }
    const QStringList buttonNames{QStringLiteral("openVolume"), QStringLiteral("mode-View"),
        QStringLiteral("mode-Roi"), QStringLiteral("mode-Surface"), QStringLiteral("mode-Part"),
        QStringLiteral("mode-Artifact"), QStringLiteral("mode-results"),
        QStringLiteral("windowLayoutMenu"), QStringLiteral("settingsMenu")};
    struct DensitySpec final {
        int margin;
        int spacing;
        int groupGap;
    };
    const DensitySpec specs[] = {{2, 2, 0}, {4, 3, 0}, {8, 4, 12}, {12, 6, 24}};
    int previousDensity = -1;
    int previousOpenWidth = -1;
    for (const auto& size : sizes) {
        const int requestedWidth = size.first;
        const int requestedHeight = size.second;
        window.showNormal();
        window.resize(requestedWidth, requestedHeight);
        Pump(260);
        WaitUiSettled(window, 8000);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        auto* bar = window.findChild<QToolBar*>(QStringLiteral("mainToolbar"));
        if (!bar) {
            test.Check(false, QStringLiteral("missing mainToolbar"));
            continue;
        }
        test.Check(std::abs(window.width() - requestedWidth) <= 16,
            QStringLiteral("width request=%1 actual=%2").arg(requestedWidth).arg(window.width()));
        auto* layout = bar->layout();
        if (!layout) {
            test.Check(false, QStringLiteral("missing toolbar layout"));
            continue;
        }
        // 横向内容边距已由首尾对称占位控件承担，档位只按 QToolBarLayout 间距判定。
        const int spacing = layout->spacing();
        int density = -1;
        for (int index = 0; index < 4; ++index) {
            if (spacing == specs[index].spacing) {
                density = index;
            }
        }
        test.Check(density >= 0, QStringLiteral("density spacing=%1").arg(spacing));
        test.Check(bar->height() == 43,
            QStringLiteral("bar-height=%1").arg(bar->height()));
        if (density >= 0) {
            const int expectedDensity = requestedWidth >= 1440 ? 3
                : requestedWidth >= 1280 ? 2 : 1;
            test.Check(density == expectedDensity,
                QStringLiteral("density expected=%1 actual=%2")
                    .arg(expectedDensity).arg(density));
            test.Check(previousDensity < 0 || density <= previousDensity,
                QStringLiteral("density monotonic %1->%2").arg(previousDensity).arg(density));
            previousDensity = density;
        }
        QList<QToolButton*> buttons;
        QList<QRect> rects;
        bool labelsFit = true;
        QStringList geometry;
        for (const auto& name : buttonNames) {
            auto* button = bar->findChild<QToolButton*>(name);
            if (!button) {
                test.Check(false, QStringLiteral("missing button ") + name);
                continue;
            }
            buttons << button;
            test.Check(button->isVisible(), name + QStringLiteral(" visible"));
            const QRect rect(button->mapTo(bar, QPoint(0, 0)), button->size());
            rects << rect;
            geometry << name + QLatin1Char(':') + RectText(rect);
            // 纵向防切底：按钮上下各至少留 2px，底边不得越过 43px 顶栏的 1px 边框。
            test.Check(rect.top() >= 2 && rect.bottom() <= bar->height() - 2,
                name + QStringLiteral(" vertical ") + RectText(rect));
            if (rect.left() < 0 || rect.right() > bar->width() - 1) {
                test.Check(false, name + QStringLiteral(" outside-toolbar ") + RectText(rect));
            }
            auto* label = button->findChild<QLabel*>(QStringLiteral("topBarButtonText"));
            if (!label || !label->isVisible()
                || label->width() + 1 < label->sizeHint().width()) {
                labelsFit = false;
            } else {
                const QRect labelRect(label->mapTo(bar, QPoint(0, 0)), label->size());
                if (labelRect.left() < 2 || labelRect.right() > bar->width() - 3)
                    test.Check(false, name + QStringLiteral(" label-edge ")
                        + RectText(labelRect));
            }
        }
        test.Check(buttons.size() == 9, QStringLiteral("button-count=%1").arg(buttons.size()));
        test.Check(labelsFit, QStringLiteral("labels-not-clipped"));
        std::sort(rects.begin(), rects.end(),
            [](const QRect& left, const QRect& right) {
                return left.left() < right.left();
            });
        bool overlap = false;
        for (int index = 1; index < rects.size(); ++index)
            if (rects[index].left() <= rects[index - 1].right()) overlap = true;
        test.Check(!overlap, QStringLiteral("no-overlap ") + geometry.join(QLatin1Char(',')));
        auto* settings = bar->findChild<QToolButton*>(QStringLiteral("settingsMenu"));
        auto* windowButton = bar->findChild<QToolButton*>(QStringLiteral("windowLayoutMenu"));
        if (density >= 0 && !rects.isEmpty()) {
            const int expectedMargin = specs[density].margin;
            const int leftMargin = rects.first().left();
            int maxRight = rects.first().right();
            for (const auto& rect : rects) {
                maxRight = std::max(maxRight, rect.right());
            }
            const int rightMargin = bar->width() - 1 - maxRight;
            test.Check(std::abs(leftMargin - expectedMargin) <= 2,
                QStringLiteral("left-margin=%1 expected=%2")
                    .arg(leftMargin).arg(expectedMargin));
            test.Check(std::abs(rightMargin - expectedMargin) <= 2,
                QStringLiteral("right-margin=%1 expected=%2")
                    .arg(rightMargin).arg(expectedMargin));
            test.Check(std::abs(leftMargin - rightMargin) <= 2,
                QStringLiteral("margin-symmetry left=%1 right=%2")
                    .arg(leftMargin).arg(rightMargin));
        }
        if (settings && windowButton) {
            const QRect settingsRect(settings->mapTo(bar, QPoint(0, 0)), settings->size());
            const QRect windowRect(windowButton->mapTo(bar, QPoint(0, 0)), windowButton->size());
            test.Check(windowRect.right() < settingsRect.left()
                    && windowRect.left() > bar->width() / 2,
                QStringLiteral("right-pair window=%1 settings=%2")
                    .arg(RectText(windowRect), RectText(settingsRect)));
        }
        auto* openButton = bar->findChild<QToolButton*>(QStringLiteral("openVolume"));
        if (openButton) {
            const int width = openButton->width();
            test.Check(previousOpenWidth < 0 || width <= previousOpenWidth,
                QStringLiteral("open-width=%1 previous=%2").arg(width).arg(previousOpenWidth));
            previousOpenWidth = width;
        }
        auto* line = bar->findChild<QFrame*>(QStringLiteral("topBarButtonSeparator"));
        if (line && line->parentWidget())
            test.Check(line->parentWidget()->width() == 1 + (density >= 0 ? specs[density].groupGap : 0),
                QStringLiteral("separator-width=%1").arg(line->parentWidget()->width()));
        QString shotName = QStringLiteral("topbar-%1-%2").arg(requestedWidth).arg(suffix);
        if (highDpi && requestedWidth == 1024)
            shotName = QStringLiteral("topbar-1280x800-%1").arg(suffix);
        const QString shotPath = QDir(outputDir).filePath(shotName + QStringLiteral(".png"));
        Stage15_5Shot shot;
        const bool saved = SaveWidgetShot(bar, shotPath, &shot);
        QString validate;
        const bool valid = saved && ValidateShotFile(shotPath, &shot, &validate);
        const int expectedWidth = qRound(bar->width() * window.devicePixelRatioF());
        test.Check(valid && std::abs(shot.width - expectedWidth) <= 2,
            QStringLiteral("shot=%1 %2 expectedWidth=%3")
                .arg(shotName, validate).arg(expectedWidth));
        if (saved) {
            shot.note = QStringLiteral("topbar logical=%1x%2").arg(requestedWidth)
                .arg(requestedHeight);
            recorder.AddShot(shot);
        }
        if (highDpi && requestedWidth == 1024) {
            const QString alias = QDir(outputDir).filePath(
                QStringLiteral("topbar-1024-%1.png").arg(suffix));
            Stage15_5Shot aliasShot;
            const bool aliasSaved = SaveWidgetShot(bar, alias, &aliasShot);
            test.Check(aliasSaved, QStringLiteral("alias-shot=topbar-1024-%1").arg(suffix));
            if (aliasSaved) recorder.AddShot(aliasShot);
        }
    }
    window.resize(1280, 800);
    Pump(200);
}

void RunMenuCase(TestWindow& window, Stage15_5Recorder& recorder, const QString& outputDir,
    bool highDpi)
{
    Stage15_5Case test(recorder, QStringLiteral("T8"));
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    auto* viewButton = window.findChild<QToolButton*>(QStringLiteral("mode-View"));
    auto* viewMenu = viewButton ? viewButton->menu() : nullptr;
    if (viewButton
        && PopupMenu(viewMenu, viewButton->mapToGlobal(QPoint(0, viewButton->height())))) {
        auto* navView = window.findChild<QAction*>(QStringLiteral("nav-View"));
        test.Check(navView && navView->isCheckable() && navView->isChecked(),
            QStringLiteral("view-nav-checkable"));
        test.Check(MenuHasText(viewMenu, QStringLiteral("相机…"))
                && MenuHasText(viewMenu, QStringLiteral("灯光…")),
            QStringLiteral("view-menu-normal-actions"));
        CheckMenu(test, recorder, viewMenu, QStringLiteral("view"),
            QDir(outputDir).filePath(QStringLiteral("menu-view-%1.png").arg(suffix)));
        // 悬停激活态：激活首项后实拍，实证代理样式绘制的 tokens.primary 高亮条生效。
        QAction* hoverAction = nullptr;
        for (auto* action : viewMenu->actions()) {
            if (action && !action->isSeparator() && !action->text().isEmpty()) {
                hoverAction = action;
                break;
            }
        }
        const QImage normalImage(QDir(outputDir).filePath(
            QStringLiteral("menu-view-%1.png").arg(suffix)));
        if (hoverAction) {
            viewMenu->setActiveAction(hoverAction);
            Pump(120);
            const QString hoverPath = QDir(outputDir).filePath(
                QStringLiteral("menu-view-hover-%1.png").arg(suffix));
            Stage15_5Shot hoverShot;
            const bool hoverSaved = SaveMenuShot(viewMenu, hoverPath, &hoverShot);
            QString hoverValidate;
            const bool hoverValid = hoverSaved
                && ValidateShotFile(hoverPath, &hoverShot, &hoverValidate);
            test.Check(hoverValid, QStringLiteral("view-hover shot ") + hoverValidate);
            const QImage hoverImage(hoverPath);
            test.Check(!normalImage.isNull() && normalImage.size() == hoverImage.size(),
                QStringLiteral("view-hover size=%1x%2 normal=%3x%4")
                    .arg(hoverImage.width()).arg(hoverImage.height())
                    .arg(normalImage.width()).arg(normalImage.height()));
            const double changed = ChangedFraction(normalImage, hoverImage, 16);
            test.Check(changed > 0.02,
                QStringLiteral("view-hover changed=%1").arg(changed, 0, 'f', 3));
            const QRect activeRect = viewMenu->actionGeometry(hoverAction);
            bool primaryHit = false;
            if (!hoverImage.isNull() && !activeRect.isEmpty()) {
                const double scale = double(hoverImage.width())
                    / double(std::max(1, viewMenu->width()));
                const QImage sampleImage = hoverImage.convertToFormat(QImage::Format_RGB32);
                const QPoint sample(qRound((activeRect.left() + 4) * scale),
                    qRound((activeRect.top() + activeRect.height() / 2.0) * scale));
                if (sampleImage.rect().contains(sample)) {
                    const QRgb rgb = sampleImage.pixel(sample);
                    primaryHit = std::abs(qRed(rgb) - 0x31) <= 10
                        && std::abs(qGreen(rgb) - 0x5f) <= 10
                        && std::abs(qBlue(rgb) - 0x9d) <= 10;
                }
            }
            test.Check(primaryHit, QStringLiteral("view-hover primary rect=%1")
                .arg(RectText(activeRect)));
            if (hoverSaved) {
                hoverShot.note = QStringLiteral("view menu active item hover");
                recorder.AddShot(hoverShot);
            }
        } else {
            test.Check(false, QStringLiteral("view-hover action-missing"));
        }
        viewMenu->close();
        Pump(120);
    } else {
        test.Check(false, QStringLiteral("view-menu-not-shown"));
    }
    for (const auto& item : QList<QPair<QString, QString>>{
             {QStringLiteral("mode-Roi"), QStringLiteral("geometry")},
             {QStringLiteral("mode-Part"), QStringLiteral("analysis")},
             {QStringLiteral("mode-Artifact"), QStringLiteral("advanced")}}) {
        auto* button = window.findChild<QToolButton*>(item.first);
        QMenu* menu = button ? button->menu() : nullptr;
        if (!button
            || !PopupMenu(menu, button->mapToGlobal(QPoint(0, button->height())))) {
            test.Check(false, item.second + QStringLiteral("-menu-not-shown"));
            continue;
        }
        CheckMenu(test, recorder, menu, item.second,
            QDir(outputDir).filePath(QStringLiteral("menu-%1-%2.png").arg(item.second, suffix)));
        menu->close();
        Pump(120);
    }
    auto* windowButton = window.findChild<QToolButton*>(QStringLiteral("windowLayoutMenu"));
    QMenu* windowMenu = windowButton ? windowButton->menu() : nullptr;
    if (windowButton
        && PopupMenu(windowMenu, windowButton->mapToGlobal(QPoint(0, windowButton->height())))) {
        QMenu* layoutMenu = FindSubmenu(windowMenu, QStringLiteral("视图布局"));
        QMenu* floatingMenu = FindSubmenu(windowMenu, QStringLiteral("浮动窗口"));
        test.Check(layoutMenu != nullptr, QStringLiteral("window-layout-submenu"));
        test.Check(floatingMenu != nullptr, QStringLiteral("window-floating-submenu"));
        const QPoint subPos = windowMenu->mapToGlobal(QPoint(windowMenu->width() + 2, 4));
        if (layoutMenu && PopupMenu(layoutMenu, subPos)) {
            CheckMenu(test, recorder, layoutMenu, QStringLiteral("window-layout"),
                QDir(outputDir).filePath(QStringLiteral("menu-window-layout-%1.png").arg(suffix)),
                windowMenu);
            layoutMenu->close();
            Pump(100);
        }
        if (floatingMenu && PopupMenu(floatingMenu, subPos + QPoint(0, 40))) {
            CheckMenu(test, recorder, floatingMenu, QStringLiteral("window-floating"),
                QDir(outputDir).filePath(QStringLiteral("menu-window-floating-%1.png").arg(suffix)),
                windowMenu);
            floatingMenu->close();
            Pump(100);
        }
        CheckMenu(test, recorder, windowMenu, QStringLiteral("window"),
            QDir(outputDir).filePath(QStringLiteral("menu-window-%1.png").arg(suffix)));
        windowMenu->close();
        Pump(120);
    } else {
        test.Check(false, QStringLiteral("window-menu-not-shown"));
    }
    auto* settingsButton = window.findChild<QToolButton*>(QStringLiteral("settingsMenu"));
    QMenu* settingsMenu = settingsButton ? settingsButton->menu() : nullptr;
    if (settingsButton
        && PopupMenu(settingsMenu, settingsButton->mapToGlobal(QPoint(0, settingsButton->height())))) {
        CheckMenu(test, recorder, settingsMenu, QStringLiteral("settings"),
            QDir(outputDir).filePath(QStringLiteral("menu-settings-%1.png").arg(suffix)));
        QMenu* toolsMenu = FindSubmenu(settingsMenu, QStringLiteral("工具"));
        test.Check(toolsMenu != nullptr, QStringLiteral("settings-tools-submenu"));
        if (toolsMenu) {
            const QPoint toolsPos = settingsMenu->mapToGlobal(
                QPoint(settingsMenu->width() + 2, 8));
            if (PopupMenu(toolsMenu, toolsPos)) {
                QMenu* diagnostics = FindSubmenu(toolsMenu, QStringLiteral("诊断"));
                QMenu* inputDetails = FindSubmenu(toolsMenu, QStringLiteral("当前输入详情"));
                test.Check(diagnostics != nullptr, QStringLiteral("settings-diagnostics-submenu"));
                test.Check(inputDetails != nullptr,
                    QStringLiteral("settings-input-details-submenu"));
                if (diagnostics && PopupMenu(diagnostics, toolsPos + QPoint(toolsMenu->width(), 4))) {
                    CheckMenu(test, recorder, diagnostics, QStringLiteral("settings-diagnostics"),
                        QDir(outputDir).filePath(
                            QStringLiteral("menu-settings-diagnostics-%1.png").arg(suffix)),
                        toolsMenu);
                    diagnostics->close();
                    Pump(100);
                }
                if (inputDetails
                    && PopupMenu(inputDetails, toolsPos + QPoint(toolsMenu->width(), 4))) {
                    CheckMenu(test, recorder, inputDetails, QStringLiteral("settings-input-details"),
                        QDir(outputDir).filePath(
                            QStringLiteral("menu-settings-input-%1.png").arg(suffix)),
                        toolsMenu);
                    inputDetails->close();
                    Pump(100);
                }
                CheckMenu(test, recorder, toolsMenu, QStringLiteral("settings-tools"),
                    QDir(outputDir).filePath(QStringLiteral("menu-settings-tools-%1.png").arg(suffix)),
                    settingsMenu);
                toolsMenu->close();
                Pump(100);
            } else {
                test.Check(false, QStringLiteral("settings-tools-not-shown"));
            }
        }
        settingsMenu->close();
        Pump(120);
    } else {
        test.Check(false, QStringLiteral("settings-menu-not-shown"));
    }
    window.OpenImportDialog();
    auto* dialog = window.findChild<ImportDialog*>(QStringLiteral("vgmaxImportDialog"));
    const bool dialogVisible = dialog && WaitUntil(
        [dialog] {
            return dialog->isVisible();
        },
        8000);
    if (!dialogVisible) {
        test.Check(false, QStringLiteral("import-dialog-not-shown"));
    } else {
        auto* combo = dialog->findChild<QComboBox*>(QStringLiteral("vgmax-import-type"));
        test.Check(combo != nullptr, QStringLiteral("import-type-combo"));
        if (combo) {
            combo->showPopup();
            Pump(260);
            QWidget* popup = combo->view() ? combo->view()->window() : nullptr;
            test.Check(popup && popup->isVisible(), QStringLiteral("combo-popup-visible"));
            test.Check(combo->count() > 1,
                QStringLiteral("combo-items=%1").arg(combo->count()));
            if (popup && popup->isVisible()) {
                Stage15_5Shot shot;
                const QString path = QDir(outputDir).filePath(
                    QStringLiteral("combo-%1.png").arg(suffix));
                QString validate;
                const bool saved = SaveWidgetShot(popup, path, &shot);
                const bool valid = saved && ValidateShotFile(path, &shot, &validate);
                test.Check(valid, QStringLiteral("combo-shot ") + validate);
                if (saved) {
                    shot.note = QStringLiteral("import type combo popup");
                    recorder.AddShot(shot);
                }
            }
            combo->hidePopup();
            Pump(120);
        }
        dialog->close();
        Pump(120);
    }
    auto* tree = ObjectTree(window);
    if (!tree) {
        test.Check(false, QStringLiteral("object-tree-missing"));
        return;
    }
    tree->expandAll();
    QPoint emptyPos(10, tree->viewport()->height() - 10);
    if (tree->itemAt(emptyPos)) emptyPos = QPoint(tree->viewport()->width() - 6, 4);
    const bool emptyHandled = OpenTreeMenuAt(window, emptyPos, [&](QMenu& menu) {
        const auto texts = MenuActionTexts(menu);
        test.Check(!texts.isEmpty(), QStringLiteral("empty-menu-actions=%1")
            .arg(texts.join(QLatin1Char('|'))));
        CheckMenu(test, recorder, &menu, QStringLiteral("object-empty"),
            QDir(outputDir).filePath(QStringLiteral("menu-object-empty-%1.png").arg(suffix)));
        return true;
    });
    test.Check(emptyHandled, QStringLiteral("object-empty-menu"));
    QTreeWidgetItem* nodeItem = FindTreeItem(window, [](const QJsonObject& node) {
        const auto kind = node.value(QStringLiteral("kind")).toString();
        const auto actions = node.value(QStringLiteral("actions")).toArray();
        if (actions.isEmpty()) return false;
        return kind != QStringLiteral("category") && kind != QStringLiteral("group")
            && kind != QStringLiteral("root") && kind != QStringLiteral("empty")
            && kind != QStringLiteral("roi-draft");
    });
    test.Check(nodeItem != nullptr, QStringLiteral("object-node-item"));
    if (nodeItem) {
        const bool handled = OpenTreeMenu(window, nodeItem, [&](QMenu& menu) {
            const auto texts = MenuActionTexts(menu);
            test.Check(!texts.isEmpty(), QStringLiteral("node-menu-actions=%1")
                .arg(texts.join(QLatin1Char('|'))));
            CheckMenu(test, recorder, &menu, QStringLiteral("object-node"),
                QDir(outputDir).filePath(QStringLiteral("menu-object-%1.png").arg(suffix)));
            return true;
        });
        test.Check(handled, QStringLiteral("object-node-menu"));
    }
    std::cout << "STAGE15_5 T8 style-class="
              << QApplication::style()->metaObject()->className() << '\n';
}

// T7/T8 只依赖界面与少量节点；真实瓶缺失时调用方先载入合成小体。
void RunUiChecks(TestWindow& window, Stage15_5Recorder& recorder, const QString& outputDir,
    bool highDpi)
{
    RunTopBarCase(window, recorder, outputDir, highDpi);
    RunMenuCase(window, recorder, outputDir, highDpi);
}
}

void RunStage15_5UiChecks(TestWindow& window, Stage15_5Recorder& recorder,
    const QString& outputDir, bool highDpi)
{
    QDir().mkpath(outputDir);
    RunUiChecks(window, recorder, outputDir, highDpi);
}
}
