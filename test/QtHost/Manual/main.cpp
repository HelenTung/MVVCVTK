// 测试用途：启动交互式功能手动测试窗口；自动回归由独立自动化项目执行。
#include "../../VtkTestDiagnostics.h"
#include "App/TestWindow.h"
#include "App/UiStallSampler.h"
#include "App/RenderBench.h"
#include "App/SurfaceBench.h"
#include "Support/PrototypePage.h"
#include "Support/JsonInput.h"
#include "Support/RenderWindowRebindProbe.h"
#include "Host/HostFeature.h"
#include "Host/SurfaceDeterminationHostFeature.h"
#include "Host/VtkAppHostSession.h"
#include "Support/BusinessStatistics.h"
#include "Support/Version.h"
#include "Support/WorkbenchStyle.h"
#include "Support/AlignedMenuStyle.h"
#include "Support/VgmaxDialog.h"
#include <QAbstractButton>
#include <QAction>
#include <optional>
#include <QApplication>
#include <QStyleFactory>
#include <QCheckBox>
#include <QCommandLineParser>
#include <QDir>
#include <QDialog>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFile>
#include <QImage>
#include <QFontInfo>
#include <QFontMetrics>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QPixmap>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QSplitterHandle>
#include <QSurfaceFormat>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVTKOpenGLNativeWidget.h>
#include <QDateTime>
#include <exception>
#include <cstdlib>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dbghelp.h>
#include <signal.h>
#include <crtdbg.h>
#endif
#include <QWindow>
#include <algorithm>
#include <array>
// Qt 5.14 的文件级事件注入入口在 QtGui 的 qpa 头中；直接按安装版本路径引用。
#include <QtGui/5.14.2/QtGui/qpa/qwindowsysteminterface.h>
#include <QWidget>
#include <QtTest/QTest>
#include <algorithm>
#include <functional>
#include <iostream>
#include <iterator>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
// 真实交互证据：Win32 SendInput 产生系统级鼠标/键盘事件；只做位置命中，
// 不直接调用控件槽函数或状态钩子。
#ifdef Q_OS_WIN
void SendMouseButton(DWORD flag)
{
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flag;
    SendInput(1, &input, sizeof(INPUT));
}
void RealClick(QWidget* widget)
{
    if (!widget || !widget->isVisible()) return;
    const auto global = widget->mapToGlobal(widget->rect().center());
    SetCursorPos(global.x(), global.y());
    QThread::msleep(70);
    SendMouseButton(MOUSEEVENTF_LEFTDOWN);
    QThread::msleep(45);
    SendMouseButton(MOUSEEVENTF_LEFTUP);
    QCoreApplication::processEvents();
    QThread::msleep(120);
}
void RealHover(QWidget* widget)
{
    if (!widget || !widget->isVisible()) return;
    const auto global = widget->mapToGlobal(widget->rect().center());
    // 先移出再移入，确保产生 Enter/HoverEnter，而不是“位置未变”的无事件移动。
    SetCursorPos(global.x() + 120, global.y() + 60);
    QCoreApplication::processEvents();
    QThread::msleep(150);
    SetCursorPos(global.x(), global.y());
    QCoreApplication::processEvents();
    QThread::msleep(450);
}
void RealDrag(QWidget* handle, const QPoint& offset)
{
    if (!handle || !handle->isVisible() || !handle->isEnabled()) return;
    // QtTest 按下/抬起 + 带左键状态的移动事件；QSplitterHandle 只在按下的拖动链里改尺寸。
    const auto start = handle->rect().center();
    const auto startGlobal = handle->mapToGlobal(start);
    QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, start);
    constexpr int steps = 8;
    for (int step = 1; step <= steps; ++step) {
        const auto point = start + offset * step / steps;
        // 全局坐标固定在按下时的坐标系，避免手柄移动后 mapToGlobal 形成反馈放大。
        const auto global = startGlobal + offset * step / steps;
        QMouseEvent move(QEvent::MouseMove, point, global,
            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(handle, &move);
        QCoreApplication::processEvents();
        QThread::msleep(40);
    }
    QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, start + offset);
    QCoreApplication::processEvents();
    QThread::msleep(150);
}
// 在进程内把鼠标事件交给本应用窗口分发，走 Qt 的命中测试；不触碰系统光标或前台。
void InjectMouseDrag(QWidget& window, const QPoint& fromGlobal, const QPoint& toGlobal)
{
    auto* target = window.windowHandle();
    if (!target) return;
    const auto send = [&window, target](QEvent::Type type, const QPoint& global, Qt::MouseButtons buttons, Qt::MouseButton button) {
        const QPointF local = window.mapFromGlobal(global);
        QWindowSystemInterface::handleMouseEvent(target, local, QPointF(global), buttons, button, type);
        QCoreApplication::processEvents();
    };
    send(QEvent::MouseButtonPress, fromGlobal, Qt::LeftButton, Qt::LeftButton);
    constexpr int steps = 12;
    for (int step = 1; step <= steps; ++step) {
        send(QEvent::MouseMove, fromGlobal + (toGlobal - fromGlobal) * step / steps, Qt::LeftButton, Qt::NoButton);
        QThread::msleep(8);
    }
    send(QEvent::MouseButtonRelease, toGlobal, Qt::NoButton, Qt::LeftButton);
    QCoreApplication::processEvents();
}
void CaptureWindowScreen(Manual::TestWindow& window, const QString& path)
{
    if (auto* screen = window.screen()) screen->grabWindow(window.winId()).save(path);
}

void RealEscape(QWidget* menu)
{
    // Esc 必须落到当前弹层；菜单是独立顶层窗口，SendInput 的键盘事件不保证转给它。
    if (!menu) return;
    QTest::keyClick(menu, Qt::Key_Escape);
    QCoreApplication::processEvents();
    QThread::msleep(250);
}
#else
void RealClick(QWidget*) {}
void RealHover(QWidget*) {}
void RealDrag(QWidget*, const QPoint&) {}
void RealEscape(QWidget*) {}
#endif
void LogReal(const char* name, bool ok, const QString& detail){
    std::cout << "REAL " << name << " ok=" << (ok ? 1 : 0)
              << " " << detail.toStdString() << '\n';
}
// 加载阶段弹窗取证：发起一次真实加载，按 150ms 抓主窗口与弹窗，记录阶段与出现延迟。
void StartLoadDialogShots(Manual::TestWindow& window, const QString& dirPath,
    const QString& path, const QJsonArray& dims, const QJsonArray& spacing,
    const QJsonArray& origin, const QJsonArray& direction, const QString& valueType)
{
    QDir dir(dirPath);
    QDir().mkpath(dirPath);
    auto* clock = new QElapsedTimer;
    clock->start();
    auto frame = std::make_shared<int>(0);
    auto seenDialog = std::make_shared<bool>(false);
    auto quiet = std::make_shared<int>(0);
    auto* log = new QFile(dir.filePath("load-dialog.log"));
    if (!log->open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    auto* timer = new QTimer(&window);
    timer->setInterval(80);
    const auto grab = [&window, dir, clock, frame, seenDialog, quiet, timer, log] {
        const int index = (*frame)++;
        const auto elapsed = clock->elapsed();
        const bool active = window.HasActiveData();
        auto* dialog = window.findChild<QDialog*>("loadStageDialog");
        const bool visible = dialog && dialog->isVisible();
        if (visible && !*seenDialog) {
            *seenDialog = true;
            log->write(QString("DIALOG_FIRST_MS %1\n").arg(elapsed).toUtf8());
        }
        QString stage;
        if (visible) {
            if (auto* label = dialog->findChild<QLabel*>("loadStageLabel")) stage = label->text();
            dialog->grab().save(dir.filePath(QString("frame_%1_dialog.png").arg(index, 3, 10, QChar('0'))));
        }
        window.grab().save(dir.filePath(QString("frame_%1_main.png").arg(index, 3, 10, QChar('0'))));
        log->write(QString("FRAME %1 ms=%2 active=%3 dialog=%4 stage=%5\n")
            .arg(index).arg(elapsed).arg(active ? 1 : 0).arg(visible ? 1 : 0).arg(stage).toUtf8());
        log->flush();
        std::cout << "LOAD_DIALOG_FRAME " << index << " ms=" << elapsed
                  << " active=" << (active ? 1 : 0) << " dialog=" << (visible ? 1 : 0)
                  << " stage=" << stage.toStdString() << std::endl;
        if (active && !visible) ++*quiet; else *quiet = 0;
        if ((active && *quiet >= 3) || elapsed > 120000) {
            timer->stop();
            log->write(QString("LOAD_DIALOG_DONE ms=%1\n").arg(clock->elapsed()).toUtf8());
            log->close();
            std::cout << "LOAD_DIALOG_DONE ms=" << clock->elapsed() << std::endl;
            QCoreApplication::instance()->setProperty("mvvcvtk.automation-chain", true);
            window.close();
        }
    };
    QObject::connect(timer, &QTimer::timeout, &window, grab);
    timer->start();
    window.OpenRaw(path, dims, spacing, origin, direction, valueType);
    // OpenRaw 返回时加载已发起；立即抓一帧，保证捕获“读取文件”阶段（小数据可能几十毫秒内完成）。
    grab();
}
// 四种以上布局逐条真拖动：记录分隔条命中窗口类、拖动前后 splitter sizes 和视图几何。
// 遮挡分析 + 进程内命中测试：不抢前台、不注入系统输入。
void DragInjectAllLayouts(Manual::TestWindow& window)
{
    const auto evidenceDir = window.property("evidenceDir").toString();
    const int layouts[] = {0, 2, 3, 4, 5};
    int tested = 0, changedCount = 0;
    for (const int layout : layouts) {
        window.SetViewLayout(layout);
        QCoreApplication::processEvents();
        QThread::msleep(350);
        // 遮挡证据：分隔条全局矩形 vs 每个 VTK 原生子窗口矩形。
        for (auto* splitter : window.findChildren<QSplitter*>()) {
            if (!splitter || !splitter->isVisible()) continue;
            const auto splitterSizes = splitter->sizes();
            if (std::all_of(splitterSizes.cbegin(), splitterSizes.cend(), [](int value) { return value == 0; })) continue;
            for (int index = 1; index < splitter->count(); ++index) {
                auto* handle = splitter->handle(index);
                if (!handle || !handle->isVisible()) continue;
                const QRect handleRect(handle->mapToGlobal(QPoint(0, 0)), handle->size());
                for (auto* vtk : window.findChildren<QVTKOpenGLNativeWidget*>()) {
                    if (!vtk || !vtk->isVisible()) continue;
                    const QRect vtkRect(vtk->mapToGlobal(QPoint(0, 0)), vtk->size());
                    const auto overlap = handleRect.intersected(vtkRect);
                    std::cout << "OCCLUSION layout=" << layout << " handle=" << index
                              << " orientation=" << (splitter->orientation() == Qt::Horizontal ? "H" : "V")
                              << " handleRect=" << handleRect.x() << "," << handleRect.y()
                              << "," << handleRect.width() << "x" << handleRect.height()
                              << " vtk=" << vtk->objectName().toStdString() << ":" << vtkRect.x() << "," << vtkRect.y()
                              << "," << vtkRect.width() << "x" << vtkRect.height()
                              << " overlap=" << (overlap.isEmpty() ? 0 : overlap.width() * overlap.height())
                              << " vtkWinId=" << vtk->internalWinId() << '\n';
                }
            }
        }
        for (auto* splitter : window.findChildren<QSplitter*>()) {
            if (!splitter || !splitter->isVisible()) continue;
            const auto sizes = splitter->sizes();
            if (std::all_of(sizes.cbegin(), sizes.cend(), [](int value) { return value == 0; })) continue;
            for (int index = 1; index < splitter->count(); ++index) {
                auto* handle = splitter->handle(index);
                if (!handle || !handle->isVisible() || !handle->isEnabled()) continue;
                const auto center = handle->mapToGlobal(handle->rect().center());
                const auto before = splitter->sizes();
                auto offset = splitter->orientation() == Qt::Horizontal ? QPoint(48, 0) : QPoint(0, 48);
                if (index + 1 == splitter->count()) offset = -offset;
                const auto tag = QString("inject-layout%1-%2-%3-%4x%5").arg(layout)
                    .arg(splitter->orientation() == Qt::Horizontal ? "H" : "V").arg(index)
                    .arg(window.width()).arg(window.height());
                if (!evidenceDir.isEmpty())
                    CaptureWindowScreen(window, QDir(evidenceDir).filePath("drag-" + tag + "-before.png"));
                InjectMouseDrag(window, center, center + offset);
                const auto after = splitter->sizes();
                QStringList beforeText, afterText;
                for (const int value : before) beforeText.append(QString::number(value));
                for (const int value : after) afterText.append(QString::number(value));
                const bool changed = before != after;
                ++tested;
                if (changed) ++changedCount;
                std::cout << "INJECTDRAG layout=" << layout
                          << " orientation=" << (splitter->orientation() == Qt::Horizontal ? "H" : "V")
                          << " handle=" << index << " at=" << center.x() << "," << center.y()
                          << " before=" << beforeText.join(',').toStdString()
                          << " after=" << afterText.join(',').toStdString()
                          << " changed=" << (changed ? 1 : 0) << '\n';
                if (!evidenceDir.isEmpty())
                    CaptureWindowScreen(window, QDir(evidenceDir).filePath("drag-" + tag + "-after.png"));
            }
        }
    }
    bool lockedChanged = false;
    if (auto* lock = window.findChild<QAction*>("lockWorkbenchLayout")) {
        lock->setChecked(true);
        window.SetViewLayout(0);
        QCoreApplication::processEvents();
        QThread::msleep(300);
        for (auto* splitter : window.findChildren<QSplitter*>()) {
            if (!splitter || !splitter->isVisible() || splitter->count() < 2) continue;
            const auto sizes = splitter->sizes();
            if (std::all_of(sizes.cbegin(), sizes.cend(), [](int value) { return value == 0; })) continue;
            for (int index = 1; index < splitter->count(); ++index) {
                auto* handle = splitter->handle(index);
                if (!handle || !handle->isVisible()) continue;
                const auto center = handle->mapToGlobal(handle->rect().center());
                const auto before = splitter->sizes();
                auto offset = splitter->orientation() == Qt::Horizontal ? QPoint(48, 0) : QPoint(0, 48);
                if (index + 1 == splitter->count()) offset = -offset;
                InjectMouseDrag(window, center, center + offset);
                if (splitter->sizes() != before) lockedChanged = true;
            }
        }
        lock->setChecked(false);
    }
    LogReal("drag-inject-all", tested > 0 && changedCount > 0 && !lockedChanged,
        QString("handles=%1 changed=%2 lockedUnchanged=%3").arg(tested).arg(changedCount).arg(!lockedChanged));
}


QMenu* ButtonMenu(QToolButton* button)
{
    return button ? button->menu() : nullptr;
}
// 菜单按钮的弹出可能进入自己的事件循环；在循环内用定时器观察并关闭，再让点击返回。
void ClickMenuButtonAndObserve(QToolButton* button, QToolButton* other, const char* tag, QString& out)
{
    if (!button || !button->isVisible()) { out += QString("%1:missing ").arg(tag); return; }
    QTimer::singleShot(500, button, [button, other, tag, &out] {
        const bool open = button->menu() && button->menu()->isVisible();
        const bool otherOpen = other && other->menu() && other->menu()->isVisible();
        out += QString("%1:open=%2:otherOpen=%3 ").arg(tag).arg(open).arg(otherOpen);
        if (auto* popup = QApplication::activePopupWidget())
            QTest::keyClick(popup, Qt::Key_Escape);
    });
    RealClick(button);
    QCoreApplication::processEvents();
    QThread::msleep(150);
}
// 点击目标控件中心；位置由控件全局坐标决定，不调用控件接口。
bool ClickWidget(QWidget&, QWidget* target)
{
    if (!target || !target->isVisible()) return false;
    RealClick(target);
    return true;
}
QString ColorOf(const QImage& image)
{
    const auto color = image.pixelColor(image.width() / 2, image.height() / 2);
    return color.name(QColor::HexRgb);
}
void ForceForeground(QWidget& window)
{
#ifdef Q_OS_WIN
    // 系统级输入必须落到本窗口；先置前再激活，避免点击被其它窗口截获。
    auto* handle = reinterpret_cast<HWND>(window.winId());
    SetWindowPos(handle, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(handle, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetForegroundWindow(handle);
    SetActiveWindow(handle);
    BringWindowToTop(handle);
    QThread::msleep(200);
#else
    Q_UNUSED(window);
#endif
}
// 各交互场景；返回后由截图钩子继续取证。
void RunRealInteraction(Manual::TestWindow& window, const QString& name)
{
    // 分隔条验证只在进程内注入鼠标事件，不抢前台、不注入系统输入。
    if (name == "drag-inject-all") { DragInjectAllLayouts(window); return; }
    ForceForeground(window);
    auto* settingsButton = window.findChild<QToolButton*>("settingsMenu");
    auto* windowButton = window.findChild<QToolButton*>("windowLayoutMenu");
    auto* view = window.findChild<QWidget*>("primary3D");
    if (name == "probe-sendinput") {
        auto* mode = window.findChild<QToolButton*>("mode-Surface");
        const bool foreground = GetForegroundWindow() == reinterpret_cast<HWND>(window.winId());
        bool clicked = false;
        if (mode && mode->isVisible()) {
            RealClick(mode);
            clicked = true;
        }
        QCoreApplication::processEvents(); QThread::msleep(900);
        const bool checked = mode && mode->isChecked();
        LogReal("probe-sendinput", foreground && clicked && checked,
            QString("foreground=%1 clicked=%2 surfaceChecked=%3").arg(foreground).arg(clicked).arg(checked));
        return;
    }
    if (name == "settings-click-view") {
        window.ApplyState("settings-menu");
        QCoreApplication::processEvents(); QThread::msleep(400);
        const bool opened = ButtonMenu(settingsButton) && ButtonMenu(settingsButton)->isVisible();
        const bool clicked = ClickWidget(window, view);
        QCoreApplication::processEvents(); QThread::msleep(600);
        const bool closed = ButtonMenu(settingsButton) && !ButtonMenu(settingsButton)->isVisible();
        LogReal("settings-click-view", opened && clicked && closed,
            QString("opened=%1 clickedView=%2 closed=%3").arg(opened).arg(clicked).arg(closed));
        return;
    }
    if (name == "window-settings-exclusive") {
        QString observed;
        ClickMenuButtonAndObserve(windowButton, settingsButton, "window", observed);
        ClickMenuButtonAndObserve(settingsButton, windowButton, "settings", observed);
        const bool ok = observed.contains("window:open=1:otherOpen=0")
            && observed.contains("settings:open=1:otherOpen=0");
        LogReal("window-settings-exclusive", ok, observed.trimmed());
        return;
    }
    if (name == "esc-close") {
        window.ApplyState("settings-menu");
        QCoreApplication::processEvents(); QThread::msleep(400);
        const bool opened = ButtonMenu(settingsButton) && ButtonMenu(settingsButton)->isVisible();
        RealEscape(ButtonMenu(settingsButton));
        const bool closed = ButtonMenu(settingsButton) && !ButtonMenu(settingsButton)->isVisible();
        LogReal("esc-close", opened && closed, QString("opened=%1 closed=%2").arg(opened).arg(closed));
        return;
    }
    if (name == "click-active-view") {
        auto* first = window.findChild<QWidget*>("primary3D");
        auto* third = window.findChild<QWidget*>("slice-front-back");
        const bool firstClicked = ClickWidget(window, first);
        QCoreApplication::processEvents(); QThread::msleep(300);
        const int afterFirst = window.GetActiveView();
        const bool thirdClicked = ClickWidget(window, third);
        QCoreApplication::processEvents(); QThread::msleep(300);
        const int afterThird = window.GetActiveView();
        LogReal("click-active-view", firstClicked && thirdClicked && afterFirst == 0 && afterThird == 2,
            QString("afterFirstClick=%1 afterThirdClick=%2").arg(afterFirst).arg(afterThird));
        return;
    }
    if (name == "layout-reuse") {
        const auto collect = [&window] {
            QStringList pointers;
            for (const auto* object : {"primary3D", "slice-top-down", "slice-front-back", "slice-left-right"})
                if (auto* widget = window.findChild<QWidget*>(QString::fromLatin1(object)))
                    pointers << QString::number(reinterpret_cast<quintptr>(widget));
                else pointers << "missing";
            return pointers;
        };
        const auto before = collect();
        for (const int layout : {0, 2, 3, 4, 5, 1, 0}) {
            window.SetViewLayout(layout);
            QCoreApplication::processEvents();
            QThread::msleep(180);
        }
        const auto after = collect();
        const bool samePointers = before.join(",") == after.join(",");
        LogReal("layout-reuse", samePointers && !before.contains("missing"),
            QString("before=%1 after=%2").arg(before.join(","), after.join(",")));
        return;
    }
    if (name == "layout-menu-state") {
        auto* menu = window.findChild<QMenu*>("viewLayoutMenu");
        QStringList parts;
        const auto actions = menu ? menu->actions() : QList<QAction*>();
        bool ok = actions.size() == 6;
        for (auto* action : actions)
            parts << QString("%1:%2").arg(action->text()).arg(action->isChecked() ? 1 : 0);
        LogReal("layout-menu-state", ok, parts.join(" "));
        return;
    }
    if (name == "reset-layout") {
        auto* lock = window.findChild<QAction*>("lockWorkbenchLayout");
        if (lock) lock->setChecked(false);
        window.SetViewLayout(3);
        QCoreApplication::processEvents(); QThread::msleep(300);
        const bool threeChecked = window.findChild<QAction*>("viewLayout-3")
            && window.findChild<QAction*>("viewLayout-3")->isChecked();
        auto* reset = window.findChild<QAction*>("resetWorkbenchLayout");
        if (reset) reset->trigger();
        QCoreApplication::processEvents(); QThread::msleep(400);
        auto* zero = window.findChild<QAction*>("viewLayout-0");
        const bool zeroChecked = zero && zero->isChecked();
        LogReal("reset-layout", threeChecked && zeroChecked,
            QString("layout3CheckedBefore=%1 layout0CheckedAfterReset=%2").arg(threeChecked).arg(zeroChecked));
        return;
    }
    if (name == "lock-disabled") {
        auto* lock = window.findChild<QAction*>("lockWorkbenchLayout");
        if (lock) lock->setChecked(true);
        window.SetViewLayout(0);
        QCoreApplication::processEvents(); QThread::msleep(400);
        int total = 0, enabledCount = 0;
        QList<int> before;
        for (auto* splitter : window.findChildren<QSplitter*>()) {
            if (!splitter->isVisible()) continue;
            for (int index = 1; index < splitter->count(); ++index) {
                auto* handle = splitter->handle(index);
                if (!handle) continue;
                ++total;
                if (handle->isEnabled()) ++enabledCount;
                if (before.isEmpty()) {
                    before = splitter->sizes();
                    const auto offset = handle->orientation() == Qt::Horizontal ? QPoint(45, 0) : QPoint(0, 45);
                    RealDrag(handle, offset);
                }
            }
        }
        QList<int> after;
        for (auto* splitter : window.findChildren<QSplitter*>()) if (splitter->isVisible() && splitter->count() > 1) { after = splitter->sizes(); break; }
        if (lock) lock->setChecked(false);
        LogReal("lock-disabled", total > 0 && enabledCount == 0 && before == after,
            QString("handles=%1 enabled=%2 sizesUnchanged=%3").arg(total).arg(enabledCount).arg(before == after));
        return;
    }
    if (name.startsWith("drag-layout-")) {
        const int layout = name.mid(QString("drag-layout-").size()).toInt();
        // 测试前置：恢复为未锁定布局；锁定态由单独场景验证。
        if (auto* lock = window.findChild<QAction*>("lockWorkbenchLayout")) lock->setChecked(false);
        window.SetViewLayout(layout);
        QCoreApplication::processEvents(); QThread::msleep(400);
        const auto splitters = window.findChildren<QSplitter*>();
        int dragged = 0;
        bool changed = false;
        for (auto* splitter : splitters) {
            std::cout << "REALDRAG splitter visible=" << (splitter->isVisible() ? 1 : 0)
                      << " count=" << splitter->count()
                      << " orientation=" << (splitter->orientation() == Qt::Horizontal ? "H" : "V")
                      << " size=" << splitter->width() << "x" << splitter->height() << '\n';
            if (!splitter->isVisible()) continue;
            const auto initial = splitter->sizes();
            if (std::all_of(initial.cbegin(), initial.cend(), [](int value) { return value == 0; })) continue;
            for (int index = 1; index < splitter->count(); ++index) {
                auto* handle = splitter->handle(index);
                std::cout << "REALDRAG handle=" << index
                          << " exists=" << (handle ? 1 : 0)
                          << " visible=" << (handle && handle->isVisible() ? 1 : 0)
                          << " enabled=" << (handle && handle->isEnabled() ? 1 : 0) << '\n';
                if (!handle || !handle->isVisible() || !handle->isEnabled()) continue;
                const auto before = splitter->sizes();
                const auto offset = handle->orientation() == Qt::Horizontal ? QPoint(45, 0) : QPoint(0, 45);
                RealDrag(handle, offset);
                const auto after = splitter->sizes();
                ++dragged;
                if (before != after) changed = true;
                QString log;
                for (const int value : before) log += QString::number(value) + ",";
                log += " -> ";
                for (const int value : after) log += QString::number(value) + ",";
                std::cout << "REALDRAG layout=" << layout
                          << " orientation=" << (handle->orientation() == Qt::Horizontal ? "H" : "V")
                          << " before=" << log.section("->", 0, 0).toStdString()
                          << " after=" << log.section("->", 1, 1).toStdString() << '\n';
            }
        }
        LogReal("drag-layout", dragged > 0 && changed,
            QString("layout=%1 draggedHandles=%2 sizesChanged=%3").arg(layout).arg(dragged).arg(changed));
        return;
    }
    if (name == "open-button-states") {
        auto* open = window.findChild<QWidget*>("openVolume");
        if (!open) { LogReal("open-button-states", false, "openVolume missing"); return; }
        const auto shotPath = [&window, open](const char* state) {
            const auto path = QDir(window.property("evidenceDir").toString())
                .filePath(QString("open-button-%1.png").arg(state));
            open->grab().save(path);
            return path;
        };
        const auto defaultColor = ColorOf(open->grab().toImage());
        const bool defaultUnder = open->underMouse();
        const auto defaultPath = shotPath("default");
        // 真实悬停：移动鼠标到按钮中心，等待 hover 态重绘。
        RealHover(open);
        bool hoverUnder = open->underMouse();
        auto hoverColor = ColorOf(open->grab().toImage());
        if (!hoverUnder || hoverColor == defaultColor) {
            // 某些远程会话不投递 WM_MOUSEMOVE 的 hover；用 QtTest 的移动事件补一次。
            QTest::mouseMove(open, open->rect().center(), 60);
            QCoreApplication::processEvents(); QThread::msleep(350);
            hoverUnder = open->underMouse();
            hoverColor = ColorOf(open->grab().toImage());
        }
        const auto hoverPath = shotPath("hover");
        // 真实点击“表面测定”一级项，再取“打开”按钮底色。
        if (auto* mode = window.findChild<QToolButton*>("mode-Surface")) {
            ClickWidget(window, mode);
            QCoreApplication::processEvents(); QThread::msleep(400);
        }
        const auto afterColor = ColorOf(open->grab().toImage());
        const auto afterPath = shotPath("after-mode-switch");
        LogReal("open-button-states", !defaultColor.isEmpty() && hoverColor != defaultColor,
            QString("default=%1(%2,under=%3) hover=%4(%5,under=%6) afterModeSwitch=%7(%8)")
                .arg(defaultColor, QFileInfo(defaultPath).fileName()).arg(defaultUnder)
                .arg(hoverColor, QFileInfo(hoverPath).fileName()).arg(hoverUnder)
                .arg(afterColor, QFileInfo(afterPath).fileName()));
        return;
    }
    if (name == "scrollbar-edges") {
        QStringList parts;
        bool consistent = true;
        int reference = -1;
        for (const auto& page : {QString("display"), QString("import"), QString("pose")}) {
            window.ShowPage(page);
            QCoreApplication::processEvents(); QThread::msleep(350);
            if (auto* area = window.findChild<QScrollArea*>("prototypeScroll_" + page)) {
                const int right = area->mapToGlobal(QPoint(0, 0)).x() + area->width();
                const bool vertical = area->verticalScrollBar()->isVisible();
                parts << QString("%1:right=%2:vbar=%3:viewport=%4")
                    .arg(page).arg(right).arg(vertical ? 1 : 0).arg(area->viewport()->width());
                if (reference < 0) reference = right;
                else if (right != reference) consistent = false;
            }
        }
        LogReal("scrollbar-edges", consistent && reference > 0, parts.join(" "));
        return;
    }
    LogReal("unknown", false, name);
}
#ifdef Q_OS_WIN
// 与自动化测试相同：在独立桌面启动子进程，交互桌面锁定时仍可渲染并截图。
struct DesktopHandle {
    HDESK value=nullptr;
    ~DesktopHandle(){if(value)CloseDesktop(value);}
};
int RunOnBackgroundDesktop()
{
    auto name=L"MVVCVTK-QtManualTest-"+std::to_wstring(GetCurrentProcessId());
    DesktopHandle desktop{CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr)};
    if(!desktop.value){std::cerr<<"Cannot create Qt test desktop: "<<GetLastError()<<'\n';return 2;}
    wchar_t image[32768]{};const auto length=GetModuleFileNameW(nullptr,image,32768);
    if(!length || length>=32768){std::cerr<<"Cannot resolve Qt test executable."<<'\n';return 2;}
    auto command=std::wstring(GetCommandLineW())+L" --background-child="+name;
    STARTUPINFOW startup{};startup.cb=sizeof(startup);startup.lpDesktop=name.data();
    startup.dwFlags=STARTF_USESTDHANDLES;startup.hStdInput=GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);startup.hStdError=GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child{};
    if(!CreateProcessW(image,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)){
        std::cerr<<"Cannot launch background Qt test: "<<GetLastError()<<'\n';return 2;
    }
    CloseHandle(child.hThread);
    std::cout<<"BACKGROUND_DESKTOP: MVVCVTK-QtManualTest-"<<GetCurrentProcessId()<<" child="<<child.dwProcessId<<'\n';
    DWORD result=2;
    if(WaitForSingleObject(child.hProcess,INFINITE)==WAIT_OBJECT_0)GetExitCodeProcess(child.hProcess,&result);
    else{TerminateProcess(child.hProcess,2);WaitForSingleObject(child.hProcess,5000);}
    CloseHandle(child.hProcess);
    return static_cast<int>(result);
}
bool IsBackgroundDesktop(const std::string& token)
{
    const std::wstring expected(token.begin(),token.end());wchar_t actual[256]{};DWORD size=0;
    return expected.rfind(L"MVVCVTK-QtManualTest-",0)==0
        && GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,actual,sizeof(actual),&size)
        && expected==actual;
}
#endif
}


#ifdef Q_OS_WIN
namespace {
// 稳定性长跑用的崩溃捕获：未处理异常、CRT 非法参数/purecall、SIGABRT 和
// std::terminate 都落一个 MiniDump 并在 stdout/stderr 留标记，便于统计。
LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS* info)
{
    std::cout.flush();
    std::cerr.flush();
    const auto path = QDir(QCoreApplication::applicationDirPath()).filePath(
        QString("crash-%1-%2.dmp").arg(GetCurrentProcessId())
            .arg(QDateTime::currentMSecsSinceEpoch()));
    HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()),
        GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exceptionInfo{};
        exceptionInfo.ThreadId = GetCurrentThreadId();
        exceptionInfo.ExceptionPointers = info;
        exceptionInfo.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
            static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
            info ? &exceptionInfo : nullptr, nullptr, nullptr);
        CloseHandle(file);
    }
    std::cerr << "CRASH_DUMP " << path.toStdString() << '\n';
    return EXCEPTION_EXECUTE_HANDLER;
}
void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t)
{ std::cerr << "CRASH invalid_parameter" << '\n'; WriteCrashDump(nullptr); }
void OnPureCall() { std::cerr << "CRASH purecall" << '\n'; WriteCrashDump(nullptr); }
void OnAbort(int) { std::cerr << "CRASH SIGABRT" << '\n'; WriteCrashDump(nullptr); std::_Exit(3); }
void InstallCrashCapture()
{
    SetUnhandledExceptionFilter(WriteCrashDump);
    _set_invalid_parameter_handler(OnInvalidParameter);
    _set_purecall_handler(OnPureCall);
    signal(SIGABRT, OnAbort);
    std::set_terminate([] { std::cerr << "CRASH terminate" << '\n'; WriteCrashDump(nullptr); std::_Exit(4); });
}
}
#endif
// 复用现有截图钩子采集真实控件值；换 spacing 的检查仅由显式测试参数触发。
void CaptureDataDefaults(Manual::TestWindow& window, const QString& outputDir,
    const QString& rawPath, const QJsonArray& dims, const QJsonArray& spacing,
    const QJsonArray& origin, const QJsonArray& direction, bool checkSwitch)
{
    QDir dir(outputDir);
    dir.mkpath(".");
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) { QCoreApplication::processEvents(); QThread::msleep(10); }
    };
    QHash<QString, Manual::PrototypePage*> pages;
    for (auto* widget : window.findChildren<QWidget*>())
        if (auto* page = dynamic_cast<Manual::PrototypePage*>(widget)) pages.insert(page->GetPageId(), page);
    QJsonObject values;
    QString initialTier = "basic";
    for (const auto& tier : {"basic", "intermediate", "expert"})
        if (auto* button = window.findChild<QAbstractButton*>(QString("roi-tier-") + tier))
            if (button->isChecked()) initialTier = tier;
    QJsonObject data;
    if (const auto input = window.GetSession()->GetImageDescriptor()) {
        QJsonArray size, step, base;
        for (int axis = 0; axis < 3; ++axis) {
            size.append(input->dims[axis]); step.append(input->spacing[axis]); base.append(input->origin[axis]);
        }
        data = {{"dims", size}, {"spacing", step}, {"origin", base}};
    }
    bool ok = true;
    for (const auto& id : {"roi", "crop", "surface", "part", "wall", "gap", "alignment", "artifact", "display", "pose"}) {
        auto* page = pages.value(id);
        if (!page) { ok = false; continue; }
        window.ShowPage(id); page->Refresh(); pump(150);
        QJsonObject fields;
        for (auto* edit : page->findChildren<QLineEdit*>())
            if (edit->objectName().startsWith(QString(id) + "-") || edit->objectName().startsWith("deviation-"))
                fields.insert(edit->objectName(), edit->text());
        for (auto* edit : page->findChildren<QPlainTextEdit*>())
            if (edit->objectName().startsWith(QString(id) + "-")) fields.insert(edit->objectName(), edit->toPlainText());
        values.insert(id, fields);
        ok = window.grab().save(dir.filePath(QString(id) + ".png")) && ok;
    }
    // 显示受条件控制的尺寸/半径与运算参数，截图中保留当前数据视图作参照。
    const auto mode = [&window, &ok](const QString& id, const QString& value) {
        auto* button = window.findChild<QAbstractButton*>(id + "-" + value);
        if (button) button->click(); else ok = false;
    };
    const auto shot = [&](const QString& pageId, const QString& focus, const QString& name) {
        window.ShowPage(pageId);
        auto* page = pages.value(pageId);
        if (!page) { ok = false; return; }
        for (auto* toggle : page->findChildren<QToolButton*>("prototypeGroupToggle")) toggle->setChecked(true);
        page->ScrollToField(focus); pump(160);
        ok = window.grab().save(dir.filePath(name + ".png")) && ok;
    };
    window.ShowPage("roi"); mode("roi-tier", "expert");
    mode("roi-shape", "Cylinder"); shot("roi", "roi-center", "roi-cylinder");
    mode("roi-shape", "RoundedRectangle"); shot("roi", "roi-rounded-size", "roi-rounded");
    mode("roi-task", "operation"); mode("roi-family", "morphology");
    shot("roi", "roi-morph-radius", "roi-morphology");
    mode("roi-family", "grow"); shot("roi", "roi-grow-max-radius", "roi-grow");
    mode("roi-family", "crack"); shot("roi", "roi-crack-bounds", "roi-crack");
    window.ShowPage("crop"); mode("crop-shape", "Cylinder"); shot("crop", "crop-radius", "crop-cylinder");
    window.ShowPage("wall"); mode("wall-tabs", "evaluate"); shot("wall", "wall-upper", "wall-evaluate");
    window.ShowPage("part"); mode("part-tabs", "edit"); mode("part-tools", "paint");
    shot("part", "part-brush-radius", "part-brush");
    mode("part-tools", "grow"); shot("part", "part-grow-seeds", "part-grow");
    mode("part-tools", "split"); shot("part", "part-split-seeds", "part-split");
    window.ShowPage("alignment"); mode("alignment-tabs", "deviation");
    shot("alignment", "deviation-distance", "alignment-deviation");

    QJsonObject switching;
    if (checkSwitch && !rawPath.isEmpty() && spacing.size() == 3) {
        window.ShowPage("roi"); mode("roi-task", "create"); mode("roi-shape", "Cylinder");
        auto* radius = window.findChild<QLineEdit*>("roi-radius");
        auto* height = window.findChild<QLineEdit*>("roi-height");
        const auto before = window.GetSession()->GetImageDescriptor();
        const double oldHeight = height ? height->text().toDouble() : 0;
        if (radius && height && before) {
            const QString manual = QString::number(radius->text().toDouble() * 0.75, 'g', 12);
            radius->setText(manual);
            QMetaObject::invokeMethod(radius, "editingFinished");
            QJsonArray nextSpacing;
            for (const auto& value : spacing) nextSpacing.append(value.toDouble() * 2);
            window.OpenRaw(rawPath, dims, nextSpacing, origin, direction);
            QElapsedTimer wait; wait.start(); bool changed = false;
            while (wait.elapsed() < 60000) {
                pump(50);
                const auto input = window.GetSession()->GetImageDescriptor();
                if (input && input->spacing[0] == nextSpacing[0].toDouble()) { changed = true; break; }
            }
            pages.value("roi")->Refresh();
            const bool preserved = radius->text() == manual;
            const bool updated = std::abs(height->text().toDouble() - oldHeight * 2) < 1e-7;
            switching = {{"dataChanged", changed}, {"manualRadiusPreserved", preserved},
                {"untouchedHeightUpdated", updated}, {"radius", radius->text()}, {"height", height->text()}};
            ok = changed && preserved && updated && ok;
            shot("roi", "roi-center", "spacing-switch");
        } else ok = false;
    }
    mode("roi-tier", initialTier);
    QFile file(dir.filePath("defaults.json"));
    if (file.open(QIODevice::WriteOnly))
        file.write(QJsonDocument(QJsonObject{{"data", data}, {"pages", values}, {"switch", switching}, {"ok", ok}}).toJson());
    else ok = false;
    std::cout << "DATA_DEFAULTS ok=" << ok << " output=" << outputDir.toStdString() << '\n';
}

// busy 负例：OpenRaw 之前记录当前 operationId 上界，只让 hook 认本次 Load/Activate 记录。
std::uint64_t GetRecordBoundary(Manual::TestWindow& window)
{
    const auto records = window.GetRecords().GetRecords()["records"].toArray();
    std::uint64_t boundary = 0;
    for (const auto& value : records) {
        bool valid = false;
        const auto id = value.toObject()["operationId"].toString().toULongLong(&valid);
        if (valid && id > boundary) boundary = id;
    }
    return boundary;
}

QImage CaptureForegroundClient(QWidget& window)
{
    auto* screen = window.screen();
    if (!screen || !window.isActiveWindow()) return {};
    const auto origin = window.mapToGlobal(QPoint()) - screen->geometry().topLeft();
    return screen->grabWindow(0, origin.x(), origin.y(), window.width(), window.height()).toImage();
}

bool HasForegroundContent(const QWidget& window, const QWidget* control, const QImage& pixels)
{
    if (pixels.isNull() || !control || !control->isVisible()) return false;
    const QRect zone(control->mapTo(&window, QPoint()), control->size());
    int dark = 0;
    int sampled = 0;
    for (int y = 1; y < 6; ++y) {
        for (int x = 1; x < 6; ++x) {
            const int px = (zone.x() + zone.width() * x / 6) * pixels.width() / window.width();
            const int py = (zone.y() + zone.height() * y / 6) * pixels.height() / window.height();
            if (!pixels.rect().contains(px, py)) continue;
            const auto color = pixels.pixelColor(px, py);
            if (std::max({color.red(), color.green(), color.blue()}) < 220) ++dark;
            ++sampled;
        }
    }
    return sampled >= 15 && dark >= sampled / 2;
}

int RunForegroundStartupProbe(QApplication& app, Manual::TestWindow& window, const QString& output)
{
    if (!QDir().mkpath(output)) return 2;
    app.setProperty("mvvcvtk.automation-chain", true);
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer poll;
    bool opened = false;
    bool passed = false;
    QObject::connect(&poll, &QTimer::timeout, &window, [&] {
        const auto pixels = CaptureForegroundClient(window);
        if (elapsed.elapsed() >= 25000 || !window.GetFailure().isEmpty()) {
            poll.stop();
            if (!pixels.isNull()) pixels.save(QDir(output).filePath("failed.png"));
            window.close();
            return;
        }
        if (!window.GetIsReady() || pixels.isNull()) return;
        if (!opened) {
            for (const auto* name : {"mainToolbar", "workbenchObjects", "parameterDock",
                    "primary3D", "slice-top-down", "slice-front-back", "slice-left-right"}) {
                if (!HasForegroundContent(window, window.findChild<QWidget*>(name), pixels)) return;
            }
            auto* open = window.findChild<QToolButton*>("openVolume");
            if (!open || !open->isEnabled() || !pixels.save(QDir(output).filePath("startup.png"))) return;
            std::cout << "FOREGROUND_STARTUP toolbar=1 tree=1 panel=1 views=4" << std::endl;
            opened = true;
            QTest::mouseClick(open, Qt::LeftButton);
            return;
        }
        if (!HasForegroundContent(window, window.GetPageWidgetForTest("import"), pixels)
            || !pixels.save(QDir(output).filePath("import.png"))) return;
        passed = true;
        poll.stop();
        window.close();
    });
    poll.start(200);
    const int code = app.exec();
    const int shutdown = window.GetShutdownExitCode();
    std::cout << "FOREGROUND_STARTUP_PROBE pass=" << passed << " shutdown=" << shutdown << std::endl;
    return code != 0 ? code : (passed ? shutdown : 1);
}


static bool WriteUiRegressionVolume(const QString& path)
{
    constexpr int size = 64;
    std::vector<float> voxels(size * size * size);
    for (int z = 0; z < size; ++z)
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const double dx = x - 31.5, dy = y - 31.5, dz = z - 31.5;
                voxels[x + size * (y + size * z)] = dx * dx + dy * dy + dz * dz < 225.0 ? 2000.0f : 0.0f;
            }
    QFile file(path);
    const auto bytes = static_cast<qint64>(voxels.size() * sizeof(float));
    return file.open(QIODevice::WriteOnly) && file.write(reinterpret_cast<const char*>(voxels.data()), bytes) == bytes;
}

#ifdef Q_OS_WIN
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
// 仅显式 --screenshot-native-frame 使用：抓取含原生标题栏的整窗；失败返回 false 由调用方回退 grab。
static bool GrabNativeWindowFrame(QWidget* widget, QPixmap* pixmap, QPoint* screenOrigin)
{
    if (!widget || !widget->isWindow() || !widget->internalWinId()) return false;
    const HWND hwnd = reinterpret_cast<HWND>(widget->internalWinId());
    RECT frame{};
    if (!::GetWindowRect(hwnd, &frame)) return false;
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;
    if (width <= 0 || height <= 0) return false;
    HDC screen = ::GetDC(nullptr);
    HDC memory = ::CreateCompatibleDC(screen);
    HBITMAP bitmap = ::CreateCompatibleBitmap(screen, width, height);
    const HGDIOBJ previous = ::SelectObject(memory, bitmap);
    const BOOL ok = ::PrintWindow(hwnd, memory, PW_RENDERFULLCONTENT);
    bool captured = false;
    if (ok) {
        QImage image(width, height, QImage::Format_RGB32);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        if (::GetDIBits(memory, bitmap, 0, height, image.bits(), &info, DIB_RGB_COLORS))
            captured = !image.isNull();
        if (captured) *pixmap = QPixmap::fromImage(image);
        if (screenOrigin) *screenOrigin = QPoint(frame.left, frame.top);
    }
    ::SelectObject(memory, previous);
    ::DeleteObject(bitmap);
    ::DeleteDC(memory);
    ::ReleaseDC(nullptr, screen);
    return captured;
}
#else
static bool GrabNativeWindowFrame(QWidget*, QPixmap*, QPoint*) { return false; }
#endif
static int RunWorkbench(int argc, char* argv[]);

int main(int argc, char* argv[])
{
#ifdef Q_OS_WIN
    InstallCrashCapture();
#endif
    bool background=false;std::string childDesktop;
    for(int i=1;i<argc;++i){
        background=background || std::strcmp(argv[i],"--background")==0;
        const std::string arg=argv[i];const std::string prefix="--background-child=";
        if(arg.rfind(prefix,0)==0)childDesktop=arg.substr(prefix.size());
    }
    if(background){
#ifdef Q_OS_WIN
        if(childDesktop.empty())return RunOnBackgroundDesktop();
        if(!IsBackgroundDesktop(childDesktop)){std::cerr<<"Qt test desktop isolation mismatch."<<'\n';return 2;}
        std::cout<<"BACKGROUND_CHILD_DESKTOP: "<<childDesktop<<'\n';
#else
        std::cerr<<"Background Qt tests require Windows desktop isolation."<<'\n';return 2;
#endif
    }else if(!childDesktop.empty()){std::cerr<<"Background child requires desktop isolation."<<'\n';return 2;}
    // A host that supplies a custom VTK output window must call
    // vtkOutputWindow::SetInstance during startup, before its first MVVCVTK
    // call (including initialization or session creation) and before concurrent
    // VTK pipeline work begins. The diagnostics wrapper installs ours here.
    return TestSupport::RunWithVtkDiagnostics([&] { return RunWorkbench(argc, argv); });
}

static int RunWorkbench(int argc, char* argv[])
{
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    auto format = QVTKOpenGLNativeWidget::defaultFormat(); format.setSamples(0); format.setAlphaBufferSize(8);
    QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc, argv);
    // 标准输出改为按周期落盘：避免每行 std::endl 在界面线程同步刷新文件；
    // 退出与崩溃路径另行 flush，保证异常时尽量不丢最近输出。
    QTimer stdoutFlushTimer;
    QObject::connect(&stdoutFlushTimer, &QTimer::timeout, [] { std::cout.flush(); });
    stdoutFlushTimer.start(1000);
    QCoreApplication::setApplicationName(Manual::kApplicationName);
    QCoreApplication::setApplicationVersion(Manual::kApplicationVersion);
    std::cout << "APP name=" << Manual::kApplicationName << " version=" << Manual::kApplicationVersion << '\n';
    // 原型字体由 token 决定；先设置 QFont，QSS 只负责尺寸/颜色/粗细。
    app.setFont(Manual::GetWorkbenchFont());
    // 菜单项统一由应用级代理样式绘制；必须在 setStyleSheet 之前安装，
    // 使 QStyleSheetStyle 包裹代理作为基样式（全局 QSS 已无 QMenu 子控件规则）。
    QStyle* menuBaseStyle = QStyleFactory::create(app.style()->objectName());
    if (!menuBaseStyle) {
        menuBaseStyle = QStyleFactory::create(QStringLiteral("Fusion"));
    }
    if (menuBaseStyle) {
        app.setStyle(new Manual::AlignedMenuProxyStyle(menuBaseStyle));
    } else {
        app.setStyle(new Manual::AlignedMenuProxyStyle());
        std::cout << "APP menu-proxy-base-style unavailable" << std::endl;
    }
    app.setStyleSheet(Manual::GetWorkbenchStyle());
    Manual::InstallWorkbenchWindowTheme();
    QCommandLineParser parser;
    parser.setApplicationDescription("全功能手动测试；结构化参数支持 JSON 导入。");
    parser.addHelpOption();
    parser.addOption({"alignment-ui-probe", "Run the workbench alignment UI regression", "dir"});
    parser.addOption({"alignment-reference", "Reference document for --alignment-ui-probe with --open-raw", "file"});
    parser.addOption({"crop-roi-source-regression", "Run the crop matrix with a generated volume", "dir"});
    parser.addOption({"foreground-startup-probe", "Check visible cold startup and the import page on the foreground desktop", "dir"});
    parser.addOption({"memory-budget-mib", "算法工作集上限（MiB），0 为不启用估算工作集硬限额", "MiB", "0"});
    parser.addOption({"background", "在独立后台桌面运行实际 Qt/VTK 窗口，不显示在当前桌面（测试钩子）"});
    parser.addOption({"background-child", "内部测试子进程桌面标识", "name"});
    parser.addOption({"layout-config", "测试使用独立布局文件（测试钩子）", "path"});
    parser.addOption({"test-data-root", "测试夹具/产物根目录（测试钩子；缺省为 exe 所在目录）", "dir"});
    // 测试钩子：就绪后截图并退出，不参与业务界面。
    parser.addOption({"screenshot", "就绪后保存初始界面截图（测试钩子）", "path"});
    parser.addOption({"screenshot-delay", "启动到截图的最短等待毫秒数（测试钩子）", "ms", "1500"});
    parser.addOption({"screenshot-size", "截图前把窗口客户区设为 WxH（测试钩子）", "WxH"});
    // 测试专用：业务期 UI 卡顿六步总链（monitor-ready 握手后再导入，六步+一致性后截图退出）。
    parser.addOption({"business-stall-chain", "业务卡顿六步总链证据根（测试钩子）", "dir"});
    parser.addOption({"business-ready-file", "monitor-ready 握手文件（测试钩子）", "path"});
    parser.addOption({"business-run-nonce", "本轮唯一 nonce（测试钩子）", "string"});
    parser.addOption({"business-timeout-ms", "握手/总链单一绝对预算毫秒（测试钩子）", "ms", "180000"});
    parser.addOption({"business-consistency-dir", "六步后一致性导出目录（测试钩子）", "dir"});
    parser.addOption({"panel-width", "截图前把参数停靠面板宽度设为 px（测试钩子）", "px", "0"});
    parser.addOption({"page", "启动后切到指定原型页 id（测试钩子）", "id"});
    parser.addOption({"open-raw", "就绪后经既有协议加载 RAW 体数据（测试钩子）", "path"});
    parser.addOption({"open-raw-early", "窗口显示后、就绪前立即调用 OpenRaw（H058 静默返回验证）"});
    parser.addOption({"raw-dims", "加载 RAW 的体素数量 X,Y,Z（测试钩子；缺省按立方体推断）", "X,Y,Z"});
    parser.addOption({"raw-spacing", "加载 RAW 的体素间距 mm X,Y,Z（测试钩子；缺省 1,1,1）", "X,Y,Z"});
    parser.addOption({"raw-origin", "加载 RAW 的物理原点 mm X,Y,Z（测试钩子；缺省 0,0,0）", "X,Y,Z"});
    parser.addOption({"raw-direction", "加载 RAW 的 3×3 方向余弦行主序（测试钩子；缺省单位矩阵）", "9 个数"});
    parser.addOption({"raw-type", "加载 RAW 的标量类型 Float32/UInt16/Float16（测试钩子；缺省 Float32）", "type"});
    parser.addOption({"roi-bottle-drag-perf", "Run the bottle ROI drag performance state"});
    parser.addOption({"state", "就绪后切到图册状态（测试钩子）", "id"});
    parser.addOption({"click-chain", "载入数据后以进程内鼠标事件跑通 12 页点击链（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"click-chain2", "第二轮点击调查与修复验证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"chain-combo", "10 条业务组合链（测试钩子，参数为证据根目录）", "dir"});
    parser.addOption({"chain-id", "组合链编号 C1..C12", "id"});
    parser.addOption({"surface-delete-probe", "真实数据表面结果删除与内存/目录断言（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-delete-probe-negative", "表面删除反向探针：wall|alignment|invalid-id|duplicate（测试钩子，配合 --surface-delete-probe 目录）", "mode"});
    parser.addOption({"algo-busy-dialog-probe", "算法进度浮窗与生命周期回归（需提供 --open-raw）"});
    parser.addOption({"surface-history-probe", "表面历史结果选择只读/切回恢复探针（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-parent-probe", "多次表面测定“表面”父节点定位端到端探针（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-shapes", "逐形状 ROI 保存验证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-source-matrix", "真实数据 ROI 来源查询（手动/裁切后）与树文本取证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"crop-check-matrix", "裁切勾选进入/取消/切换/重复/切页与圆柱两方向证据（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"crop-tree-ux-probe", "Stage-15.2 模块A：裁切预览树、勾选显隐、任意节点续裁切与输入源选择器实拍取证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-multi-show-probe", "Stage-14 路 D：真实数据两个大裁切 ROI 同时勾选/单隐截图与 3D 耗时（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"crop-roi-direct-probe", "Stage-15 线 1：分析页 ROI 选择器直接选取活动裁切文档（零烘焙物化）验证（测试钩子，参数为证据目录）", "dir"});
    // C2 门禁：两个独立渲染窗口交替绑定，测切回首帧与体纹理重传；仅测试。
    parser.addOption({"window-rebind-probe", "两个独立渲染窗口交替绑定的首帧/体纹理重传探针（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"window-rebind-probe-rounds", "窗口交替绑定轮数", "count", "5"});
    parser.addOption({"dataset-session-matrix", "A/B 数据集切换、切换耗时与姿态隔离矩阵（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"tree-sources", "双 runtime 源根/归属、选择镜像与跨源路由证据（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"dataset-b-raw", "A/B 矩阵的 B 数据集 RAW 路径", "path"});
    parser.addOption({"dataset-b-dims", "B 数据集体素数量 X,Y,Z", "X,Y,Z"});
    parser.addOption({"dataset-b-spacing", "B 数据集间距 mm X,Y,Z", "X,Y,Z"});
    parser.addOption({"dataset-b-type", "B 数据集标量类型 UInt16/Float32", "type", "UInt16"});
    parser.addOption({"roi-color-states", "ROI 未选中/选中/拖动三态与多对象同屏截图（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-input-summary-shot", "ROI 运算输入只读状态与集合运算实拍（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-editop", "ROI 编辑与运算页签点击闭环（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"gap-bottle-probe", "真实体数据孔隙全卷/ROI 端到端探针与截图（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"gap-drag-bench", "孔隙结果 3D 相机拖拽帧时间/网格规模/显隐对照与截图（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"gap-roi-mode", "gap-bottle-probe/gap-drag-bench 的区域模式：roi（缺省）或 full", "mode", "roi"});
    parser.addOption({"roi-control3d", "ROI 三维控制点逐形状真实拖动验证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-control3d-cancel-only", "只跑 ROI 可见 Cancel 专项（配合 --roi-control3d，跳过 11 形状拖动）"});
    parser.addOption({"roi-layout", "ROI 页面布局矩阵截图（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"roi-tiers-shots", "ROI 三档逐模式截图与切档自动切换/HalfSpace 隐藏证据（测试钩子）", "dir"});
    parser.addOption({"roi-params-shots", "ROI 每个模式连同参数区一起截图（测试钩子）", "dir"});
    parser.addOption({"roi-shape-resolution", "验证对象适用性按当前任务/运算输入解析（测试钩子）", "dir"});
    parser.addOption({"sync-probe", "统一联动探针（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"occlusion-evidence", "ROI 遮挡证据：内部/包裹盒与相机方位截图（测试钩子，参数为证据目录）", "dir"});
    // 性能普查：载入数据后顺序执行显示开关，逐项记录提交/稳定耗时并写出 JSON。
    parser.addOption({"perf-sweep", "载入数据后顺序执行显示开关并输出耗时证据（测试钩子）", "path"});
    parser.addOption({"perf-actions", "分号分隔的显示开关动作（配合 --perf-sweep）", "list"});
    parser.addOption({"render-bench", "整卷裁切/ROI 拖动渲染基准（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-bench", "表面测定工作台端到端耗时基准（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"bench-busy-negative", "测试专用负例：真实 Part 在途 busy 下验证 WaitForWorkflowIdle 超时（参数为证据目录，始终非零退出）", "dir"});
    parser.addOption({"surface-export", "跑一次自动表面测定并导出逐点 CSV 与全网格 PLY（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-export-hash", "跑一次自动表面测定并流式计算 CSV 正文/PLY 的 SHA-256（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-order-hash", "导出显示空间索引 order/inverse 的全量 SHA-256（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-bench-repeats", "表面测速每种路径的重复次数", "count", "3"});
    parser.addOption({"surface-bench-modes", "表面测速路径：all/auto/iso/range", "modes", "all"});
    parser.addOption({"surface-interact-bench", "先完成表面测定再测完整表面相机交互帧时间（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"surface-lifecycle-bench", "表面生命周期/优先级/三态相机帧时间矩阵（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"render-bench-moves", "每个拖动场景的移动事件数（测试钩子）", "count", "100"});
    parser.addOption({"preview-repeats", "每种裁切形状的页面预览重复次数（测试钩子）", "count", "1"});
    parser.addOption({"camera-bench", "整卷 3D 相机交互基准（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"camera-bench-moves", "每个相机交互场景的移动事件数（测试钩子）", "count", "100"});
    parser.addOption({"long-bench", "整卷连续操作基准（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"long-bench-seconds", "连续旋转/平移/悬停时长（测试钩子，秒）", "s", "30"});
    parser.addOption({"long-bench-wheel-seconds", "连续滚轮缩放时长（测试钩子，秒）", "s", "15"});
    parser.addOption({"slice-wheel-bench", "三个切片视图各连续滚轮 50 次的取证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"layout-probe", "裁切页按钮/直方图几何与命中取证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"cold-preview", "冷启动首次预览（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"cold-preview-shape", "冷启动首次预览的形状（测试钩子）", "shape", "Box"});
    parser.addOption({"load-dialog-shots", "加载阶段弹窗取证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"part-batches", "零件/孔隙批次收纳证据（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"volume-shot", "整卷体渲染静止帧截图（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"upgrade-teardown-timing", "首帧标记后升级提交窗口的关窗/切源时序探针（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"upgrade-teardown-mode", "时序探针动作：close=立即关窗；switch-close=切B真实RAW后关窗", "mode", "close"});
    parser.addOption({"view-shot", "显示画质取证：默认视角与 3D 近距离截图（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"transfer-probe", "传递函数 Auto/手动语义取证（测试钩子，参数为证据目录）", "dir"});
    parser.addOption({"transfer-probe-alt", "传递函数探针换数据用的显式输入文件", "path"});
    parser.addOption({"transfer-probe-alt-dims", "换数据输入的体素数量 X,Y,Z", "X,Y,Z"});
    parser.addOption({"transfer-probe-alt-spacing", "换数据输入的间距 mm X,Y,Z", "X,Y,Z"});
    parser.addOption({"grab-window", "截图只抓窗口自身绘制（测试钩子；无原生视窗时需要）"});
    parser.addOption({"screenshot-focus", "截图前把该 objectName 滚动到参数区可见位置（测试钩子）", "name"});
    parser.addOption({"interact", "截图前模拟一次交互（测试钩子：slice-layer/slice-invalid/iso-outside/pose-edit）", "name"});
    parser.addOption({"real-interact", "截图前用 Win32 SendInput 执行真实交互（测试钩子）", "name"});
    parser.addOption({"screenshot-render", "用窗口自身绘制截图，避免被其他实例遮挡（测试钩子）"});
    // Stage-15.3：交互默认自动弹窗；--background 未显式开启时关闭，保持既有自动化断言。
    parser.addOption({"vgmax-dialogs", "启用 VGMAX 自动弹窗（导入弹窗等；Stage-15.3 测试钩子）"});
    parser.addOption({"vgmax-import-path", "VGMAX 导入弹窗验收使用的 RAW 文件或 TIFF 文件夹（测试钩子）", "path"});
    parser.addOption({"screenshot-native-frame", "叠层弹窗改用 PrintWindow 抓取含原生边框的整窗（测试钩子，失败自动回退 grab）"});
    parser.addOption({"ui-stall-ms", "UI 卡顿栈采样阈值毫秒（测试钩子；0=关闭）", "ms", "0"});
    parser.process(app);
    // Stage-15.3：交互默认 true；--background 默认 false，除非显式 --vgmax-dialogs。
    const bool vgmaxDialogs = parser.isSet("vgmax-dialogs");
    app.setProperty("vgmax.autoDialogs", vgmaxDialogs || !parser.isSet("background"));
    app.setProperty("screenshot.nativeFrame", parser.isSet("screenshot-native-frame"));
    if (parser.isSet("vgmax-import-path"))
        app.setProperty("vgmax.importPath", parser.value("vgmax-import-path"));
    else if (parser.isSet("open-raw"))
        app.setProperty("vgmax.importPath", parser.value("open-raw"));
    if (parser.isSet("foreground-startup-probe") && (parser.isSet("background") || parser.isSet("open-raw"))) {
        std::cerr << "The foreground startup probe requires an empty session on the input desktop.\n";
        return 2;
    }
    // 测试钩子：独立布局文件，避免复用上次手工退出时保存的工作台状态。
    if (parser.isSet("layout-config")) app.setProperty("workbenchLayoutPath", parser.value("layout-config"));
    else if (parser.isSet("background") || qEnvironmentVariable("QT_QPA_PLATFORM") == "offscreen")
        app.setProperty("disableLayoutPersistence", true);
    if (parser.isSet("test-data-root")) app.setProperty("testDataRoot", parser.value("test-data-root"));
    bool valid = false; const auto budget = parser.value("memory-budget-mib").toULongLong(&valid);
    if (!valid) parser.showHelp(2);
    // 两个 bench 共用“证据目录”语义且都会独占链退出；同时使用会让链分支静默忽略后者。
    // 在任何加载/Part Start/bench 链之前直接拒绝并非零退出，不依赖分支先后。
    if (parser.isSet("surface-bench") && parser.isSet("bench-busy-negative")) {
        std::cerr << "CONFLICT --surface-bench and --bench-busy-negative are mutually exclusive"
                  << " surface-bench=" << parser.value("surface-bench").toStdString()
                  << " bench-busy-negative=" << parser.value("bench-busy-negative").toStdString()
                  << '\n';
        return 2;
    }
    // Keep the standalone first-frame gate, then verify the real workbench lifecycle.
    const bool isWindowRebindProbe = parser.isSet("window-rebind-probe");
    const int rebindRounds = std::max(1, parser.value("window-rebind-probe-rounds").toInt());
    if (isWindowRebindProbe) {
        const int gate = Manual::RunRenderWindowRebindProbe(parser.value("window-rebind-probe"), rebindRounds);
        if (gate != 0) return gate;
    }
    // 性能普查需要现有 UI 响应探针记录超过 1 s 的事件循环停顿。
    if (parser.isSet("perf-sweep")) app.setProperty("measureUiResponsiveness", true);
    try {
        Manual::TestWindow window(budget);
        {
            const auto requested=parser.value("screenshot-size").split('x');
            bool widthOk=false,heightOk=false;
            if(requested.size()==2){
                const auto width=requested[0].toInt(&widthOk),height=requested[1].toInt(&heightOk);
                if(widthOk&&heightOk&&width>0&&height>0){
                    window.resize(width,height);
                    // 窄窗按原型收缩列宽/底行高，重建默认布局提示。
                    window.ResetLayout();
                }
            }
        }
        window.show();
        if (parser.isSet("foreground-startup-probe"))
            return RunForegroundStartupProbe(app, window, parser.value("foreground-startup-probe"));
        if (isWindowRebindProbe) {
            app.setProperty("mvvcvtk.automation-chain", true);
            QElapsedTimer startup;
            startup.start();
            QTimer probe;
            bool passed = false;
            QObject::connect(&probe, &QTimer::timeout, &window, [&] {
                if (!window.GetIsReady() && window.GetFailure().isEmpty() && startup.elapsed() < 120000) return;
                probe.stop();
                passed = window.GetIsReady() && window.RunWorkbenchWindowRebind(rebindRounds);
                window.close();
            });
            probe.start(100);
            const int code = app.exec();
            const int stopCode = window.GetShutdownExitCode();
            std::cout << "WINDOW_REBIND_SHUTDOWN code=" << stopCode << std::endl;
            return code != 0 ? code : (passed ? stopCode : 1);
        }
        // UI 卡顿栈采样（测试钩子）：阈值来自 --ui-stall-ms，0 关闭。
        std::shared_ptr<Manual::UiStallSampler> uiStallWatch;
        {
            const int uiStallMs = parser.value("ui-stall-ms").toInt();
            if (uiStallMs > 0) uiStallWatch = Manual::BeginUiStallWatch(&app, uiStallMs);
        }
        // show 时会恢复上次保存的窗口几何，截图钩子要求的客户区尺寸必须在显示后重新应用。
        {
            const auto requested=parser.value("screenshot-size").split('x');
            bool widthOk=false,heightOk=false;
            if(requested.size()==2){
                const auto width=requested[0].toInt(&widthOk),height=requested[1].toInt(&heightOk);
                if(widthOk&&heightOk&&width>0&&height>0
                    &&(window.width()!=width||window.height()!=height
                        ||window.isMaximized()||window.isFullScreen())){
                    // 保存的几何可能带最大化标志，先退出最大化再改客户区。
                    if(window.isMaximized()||window.isFullScreen())window.showNormal();
                    window.resize(width,height);
                    window.ResetLayout();
                }
            }
        }
        const auto panelWidth = parser.value("panel-width").toInt();
        if (panelWidth > 0) window.SetParameterDockWidth(panelWidth);
        const auto screenshot = parser.value("screenshot");
        const auto page = parser.value("page");
        const auto openRaw = parser.value("open-raw");
        const auto state = parser.isSet("roi-bottle-drag-perf")
            ? QStringLiteral("roi-bottle-drag-perf") : parser.value("state");
        const auto clickChain = parser.value("click-chain");
        const auto clickChain2 = parser.value("click-chain2");
        const auto chainCombo = parser.value("chain-combo");
        const auto chainId = parser.value("chain-id");
        const auto surfaceDeleteProbe = parser.value("surface-delete-probe");
        const auto surfaceDeleteProbeNegative = parser.value("surface-delete-probe-negative");
        const auto surfaceHistoryProbe = parser.value("surface-history-probe");
        const auto surfaceParentProbe = parser.value("surface-parent-probe");
        const bool algorithmBusyProbe = parser.isSet("algo-busy-dialog-probe");
        const auto roiShapes = parser.value("roi-shapes");
        const auto roiSourceMatrix = parser.value("roi-source-matrix");
        const auto cropCheckMatrix = parser.value("crop-check-matrix");
        const auto roiMultiShow = parser.value("roi-multi-show-probe");
        const auto cropRoiDirect = parser.value("crop-roi-direct-probe");
        const auto roiColorStates = parser.value("roi-color-states");
        const auto roiInputSummaryShot = parser.value("roi-input-summary-shot");
        const auto roiEditOp = parser.value("roi-editop");
        const auto gapBottleProbe = parser.value("gap-bottle-probe");
        const auto gapDragBench = parser.value("gap-drag-bench");
        const bool gapRoiMode = parser.value("gap-roi-mode") != QStringLiteral("full");
        const auto roiControl3D = parser.value("roi-control3d");
        const bool roiControl3DCancelOnly = parser.isSet("roi-control3d-cancel-only");
        const auto roiLayout = parser.value("roi-layout");
        const auto roiTiersShots = parser.value("roi-tiers-shots");
        const auto roiParamsShots = parser.value("roi-params-shots");
        const auto roiShapeResolution = parser.value("roi-shape-resolution");
        const auto syncProbe = parser.value("sync-probe");
        // 只在联动探针下输出刷新计时，避免界面线程无谓刷盘。
        if (!syncProbe.isEmpty()) qputenv("MVVCVTK_SYNC_PROBE", "1");
        const auto loadDialogShots = parser.value("load-dialog-shots");
        const auto occlusionEvidence = parser.value("occlusion-evidence");
        const auto perfSweep = parser.value("perf-sweep");
        const auto renderBench = parser.value("render-bench");
        const auto surfaceBench = parser.value("surface-bench");
        const auto benchBusyNegative = parser.value("bench-busy-negative");
        const auto surfaceExport = parser.value("surface-export");
        const auto surfaceExportHash = parser.value("surface-export-hash");
        const auto surfaceOrderHash = parser.value("surface-order-hash");
        const auto surfaceInteractBench = parser.value("surface-interact-bench");
        const auto surfaceLifecycleBench = parser.value("surface-lifecycle-bench");
        const auto surfaceBenchModes = parser.value("surface-bench-modes");
        bool surfaceBenchRepeatsValid = false;
        const int surfaceBenchRepeats = std::max(1, parser.value("surface-bench-repeats").toInt(&surfaceBenchRepeatsValid));
        const auto cameraBench = parser.value("camera-bench");
        const auto longBench = parser.value("long-bench");
        const auto coldPreview = parser.value("cold-preview");
        const auto coldPreviewShape = parser.value("cold-preview-shape");
        const auto partBatches = parser.value("part-batches");
        const auto volumeShot = parser.value("volume-shot");
        const auto upgradeTeardownTiming = parser.value("upgrade-teardown-timing");
        const auto upgradeTeardownMode = parser.value("upgrade-teardown-mode");
        const auto viewShot = parser.value("view-shot");
        const auto transferProbe = parser.value("transfer-probe");
        const auto transferProbeAlt = parser.value("transfer-probe-alt");
        bool longSecondsValid = false;
        const int longBenchSeconds = std::max(1, parser.value("long-bench-seconds").toInt(&longSecondsValid));
        bool longWheelValid = false;
        const int longWheelSeconds = std::max(1, parser.value("long-bench-wheel-seconds").toInt(&longWheelValid));
        bool benchMovesValid = false;
        const int renderBenchMoves = std::max(1, parser.value("render-bench-moves").toInt(&benchMovesValid));
        bool previewRepeatsValid = false;
        const int previewRepeats = std::max(1, parser.value("preview-repeats").toInt(&previewRepeatsValid));
        bool cameraMovesValid = false;
        const int cameraBenchMoves = std::max(1, parser.value("camera-bench-moves").toInt(&cameraMovesValid));
        const auto sliceWheelBench = parser.value("slice-wheel-bench");
        const auto layoutProbe = parser.value("layout-probe");
        // 数值列表按逗号/空白拆分；数量不符时留空，由读取器按原有缺省处理。
        const auto numberList = [](const QString& raw) {
            QJsonArray values;
            for (const auto& token : raw.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts)) {
                bool ok = false;
                const auto value = QLocale::c().toDouble(token, &ok);
                if (!ok) return QJsonArray{};
                values.append(value);
            }
            return values;
        };
        const auto rawDims = numberList(parser.value("raw-dims"));
        const auto datasetSessionMatrix = parser.value("dataset-session-matrix");
        const auto treeSources = parser.value("tree-sources");
        const auto datasetBRaw = parser.value("dataset-b-raw");
        const auto datasetBDims = numberList(parser.value("dataset-b-dims"));
        const auto datasetBSpacing = numberList(parser.value("dataset-b-spacing"));
        const auto datasetBType = parser.value("dataset-b-type");
        const auto rawSpacing = numberList(parser.value("raw-spacing"));
        const auto rawOrigin = numberList(parser.value("raw-origin"));
        const auto rawDirection = numberList(parser.value("raw-direction"));
        const auto rawType = parser.value("raw-type");
        const auto transferProbeAltDims = numberList(parser.value("transfer-probe-alt-dims"));
        const auto transferProbeAltSpacing = numberList(parser.value("transfer-probe-alt-spacing"));
        const bool alignmentUiProbe = parser.isSet("alignment-ui-probe");
        const bool cropTreeUxProbe = parser.isSet("crop-tree-ux-probe");
        if (alignmentUiProbe || cropTreeUxProbe || parser.isSet("crop-roi-source-regression")) {
            const auto outputDir = parser.value(alignmentUiProbe ? "alignment-ui-probe"
                : cropTreeUxProbe ? "crop-tree-ux-probe" : "crop-roi-source-regression");
            const auto reference = parser.value("alignment-reference");
            if (!QDir().mkpath(outputDir) || (alignmentUiProbe && openRaw.isEmpty() != reference.isEmpty())) return 2;
            const bool generated = openRaw.isEmpty();
            const auto input = generated ? QDir(outputDir).absoluteFilePath("ui-fixture.raw") : openRaw;
            if (generated && !WriteUiRegressionVolume(input)) return 2;
            app.setProperty("mvvcvtk.automation-chain", true);
            app.setAttribute(Qt::AA_DontUseNativeDialogs);
            QElapsedTimer elapsed;
            elapsed.start();
            QTimer probe;
            bool opened = false, passed = false;
            QObject::connect(&probe, &QTimer::timeout, &window, [&] {
                if (!opened && window.GetIsReady()) {
                    opened = true;
                    window.OpenRaw(input, generated ? QJsonArray{64, 64, 64} : rawDims,
                        generated ? QJsonArray{1, 1, 1} : rawSpacing, rawOrigin, rawDirection,
                        generated ? QStringLiteral("Float32") : rawType);
                }
                const bool ready = opened && window.GetIsDataEvidenceReady();
                if (!ready && window.GetFailure().isEmpty() && !window.GetIsDataEvidenceFailed()
                    && elapsed.elapsed() < 180000) return;
                probe.stop();
                if (ready && alignmentUiProbe) passed = window.RunAlignmentUiProbe(outputDir, reference);
                else if (ready && cropTreeUxProbe) {
                    window.RunCropTreeUxProbe(outputDir);
                    passed = window.GetAutomationExitCode() == 0;
                }
                else if (ready) {
                    window.RunCropCheckMatrix(outputDir, true);
                    passed = window.GetAutomationExitCode() == 0;
                }
                window.close();
            });
            probe.start(100);
            const int code = app.exec();
            const int shutdown = window.GetShutdownExitCode();
            std::cout << "UI_REGRESSION_SHUTDOWN passed=" << passed << " code=" << shutdown << std::endl;
            return code != 0 ? code : (passed ? shutdown : 1);
        }
        // 启动轮询无条件创建：--open-raw/--page/--state/链等不依赖截图；
        // --screenshot 只控制截图与证据输出，未传时完成载入/切页后退出。
        if (!screenshot.isEmpty() || perfSweep.isEmpty()) {
            const auto minimumDelay = std::max(0, parser.value("screenshot-delay").toInt());
            auto* poll = new QTimer(&window);
            auto* clock = new QElapsedTimer;
            clock->start();
            auto navigated = std::make_shared<bool>(false);
            auto opened = std::make_shared<bool>(false);
            auto loadRecordBase = std::make_shared<qsizetype>(0);
            auto stateApplied = std::make_shared<bool>(false);
            auto interacted = std::make_shared<bool>(false);
            auto realInteracted = std::make_shared<bool>(false);
            auto chainDone = std::make_shared<bool>(false);
            auto chainExitCode = std::make_shared<int>(0);
            auto busyRecordBoundary = std::make_shared<std::uint64_t>(0);
            auto stateAt = std::make_shared<qint64>(0);
            const auto focusName = parser.value("screenshot-focus");
            const auto interact = parser.value("interact");
        const auto realInteract = parser.value("real-interact");
        const auto businessChain = parser.value("business-stall-chain");
        const auto businessReadyFile = parser.value("business-ready-file");
        const auto businessRunNonce = parser.value("business-run-nonce");
        const auto businessTimeoutMs = parser.value("business-timeout-ms").toInt();
        const auto businessConsistencyDir = parser.value("business-consistency-dir");
        if (!businessChain.isEmpty()) QDir().mkpath(businessChain);
        const auto processStartFileTimeUtc = []() {
            FILETIME creation{}, exitTime{}, kernel{}, user{};
            if (!GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user)) return QString();
            ULARGE_INTEGER value{}; value.LowPart = creation.dwLowDateTime; value.HighPart = creation.dwHighDateTime;
            return QString::number(value.QuadPart);
        }();
        struct BusinessLaunchState final { bool targetReady=false; bool handshake=false; bool importStarted=false; bool importDone=false; bool eventFailed=false; qint64 seq=0; };
        auto businessState = std::make_shared<BusinessLaunchState>();
        if (!screenshot.isEmpty())
            window.setProperty("evidenceDir", QFileInfo(screenshot).absolutePath());
            const bool forceRender = parser.isSet("screenshot-render") || parser.isSet("grab-window");
            poll->setInterval(100);
        if(businessChain.isEmpty() && parser.isSet("open-raw-early") && !openRaw.isEmpty()) {
            *loadRecordBase = window.GetRecords().GetRecords().value(QStringLiteral("records")).toArray().size();
            if (!benchBusyNegative.isEmpty()) *busyRecordBoundary = GetRecordBoundary(window);
            window.OpenRaw(openRaw, rawDims, rawSpacing, rawOrigin, rawDirection, rawType);
        }
QObject::connect(poll, &QTimer::timeout, &window, [&window, screenshot, minimumDelay, clock, poll, page, openRaw, state, navigated, opened, loadRecordBase, stateApplied, interacted, realInteracted, chainDone, clickChain, clickChain2, chainCombo, chainId, surfaceDeleteProbe, surfaceDeleteProbeNegative, surfaceHistoryProbe, surfaceParentProbe, algorithmBusyProbe, roiShapes, roiSourceMatrix, cropCheckMatrix, roiInputSummaryShot, roiMultiShow, cropRoiDirect, roiControl3D, roiControl3DCancelOnly, roiColorStates, roiEditOp, gapBottleProbe, gapDragBench, gapRoiMode, stateAt, focusName, interact, realInteract, forceRender, rawDims, rawSpacing, rawOrigin, rawDirection, rawType, chainExitCode, busyRecordBoundary, datasetSessionMatrix, treeSources, datasetBRaw, datasetBDims, datasetBSpacing, datasetBType, renderBench, renderBenchMoves, previewRepeats, surfaceBench, benchBusyNegative, surfaceExport, surfaceExportHash, surfaceOrderHash, surfaceBenchModes, surfaceBenchRepeats, surfaceInteractBench, surfaceLifecycleBench, cameraBench, cameraBenchMoves, longBench, longBenchSeconds, longWheelSeconds, sliceWheelBench, layoutProbe, roiLayout, roiTiersShots, roiParamsShots, roiShapeResolution, syncProbe, loadDialogShots, coldPreview, coldPreviewShape, partBatches, volumeShot, viewShot, transferProbe, transferProbeAlt, transferProbeAltDims, transferProbeAltSpacing, occlusionEvidence, upgradeTeardownTiming, upgradeTeardownMode, businessChain, businessReadyFile, businessRunNonce, businessTimeoutMs, businessConsistencyDir, processStartFileTimeUtc, businessState] {
                const auto elapsed = clock->elapsed();
                if (!businessChain.isEmpty()) {
                    const auto uiTid = qint64(GetCurrentThreadId());
                    const auto hwnd = QStringLiteral("0x") + QString::number(quint64(window.winId()), 16);
                    wchar_t desktopName[256]{}; DWORD desktopSize = 0;
                    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktopName, sizeof(desktopName), &desktopSize);
                    const auto desktopText = QString::fromWCharArray(desktopName);
                    const auto emitEvent = [&](const QString& event, QJsonObject payload) {
                        payload["event"] = event; payload["runNonce"] = businessRunNonce;
                        payload["pid"] = QString::number(QCoreApplication::applicationPid()); payload["tid"] = QString::number(uiTid);
                        payload["hwnd"] = hwnd; payload["processStartFileTimeUtc"] = processStartFileTimeUtc;
                        payload["tickUs"] = QString::number(clock->nsecsElapsed() / 1000);
                        payload["utc"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
                        payload["seq"] = QString::number(++businessState->seq);
                        const auto line = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
                        std::cout << "BSEVENT " << line.toStdString() << '\n'; std::cout.flush();
                        QFile log(QDir(businessChain).filePath(QStringLiteral("business-chain.ndjson")));
                        if (!log.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) { businessState->eventFailed = true; return; }
                        const auto bytes = line.toUtf8() + QByteArray("\n", 1);
                        if (log.write(bytes) != bytes.size() || !log.flush()) businessState->eventFailed = true;
                    };
                    const auto failLaunch = [&](int code, const QString& reason) {
                        emitEvent(QStringLiteral("chain_error"), QJsonObject{{"status","Failed"},{"reason",reason},{"exitCode",code}});
                        QCoreApplication::exit(code);
                    };
                    if (!businessState->targetReady) {
                        emitEvent(QStringLiteral("target_ready"), QJsonObject{{"status","Ready"},{"desktop",desktopText}});
                        businessState->targetReady = true;
                        if (businessState->eventFailed) { failLaunch(3, QStringLiteral("event-write-failed")); return; }
                    }
                    if (!businessState->handshake) {
                        if (elapsed >= businessTimeoutMs) { failLaunch(4, QStringLiteral("monitor-ready-timeout")); return; }
                        QFile readyFile(businessReadyFile);
                        if (!readyFile.exists() || !readyFile.open(QIODevice::ReadOnly)) return;
                        const auto readyBytes = readyFile.readAll();
                        const auto readySha = QString::fromLatin1(QCryptographicHash::hash(readyBytes, QCryptographicHash::Sha256).toHex());
                        const auto ready = QJsonDocument::fromJson(readyBytes).object();
                        const auto readyNonce = ready.value("runNonce").toString();
                        const auto readyPid = ready.value("pid").toVariant().toString();
                        const auto readyTid = ready.value("tid").toVariant().toString();
                        const auto readyHwnd = ready.value("hwnd").toVariant().toString();
                        const auto readyStart = ready.value("processStartFileTimeUtc").toVariant().toString();
                        const auto version = ready.value("monitorVersion").toString();
                        const bool matches = readyNonce == businessRunNonce && readyPid == QString::number(QCoreApplication::applicationPid())
                            && readyTid == QString::number(uiTid) && readyHwnd == hwnd && readyStart == processStartFileTimeUtc
                            && ready.value("samplingEnabled").toBool() && !version.isEmpty();
                        if (!matches) { failLaunch(4, QStringLiteral("monitor-ready-mismatch")); return; }
                        emitEvent(QStringLiteral("monitor_ready_verified"), QJsonObject{{"readyFile",businessReadyFile},
                            {"readySHA256",readySha},{"samplingEnabled",1},{"monitorVersion",version}});
                        businessState->handshake = true;
                        if (businessState->eventFailed) { failLaunch(3, QStringLiteral("event-write-failed")); return; }
                    }
                    if (!businessState->importStarted) {
                        emitEvent(QStringLiteral("step_start"), QJsonObject{{"step","import"}});
                        emitEvent(QStringLiteral("import_start"), QJsonObject{{"rawPath",openRaw},{"dims",QString::fromUtf8(QJsonDocument(rawDims).toJson(QJsonDocument::Compact))},
                            {"spacing",QString::fromUtf8(QJsonDocument(rawSpacing).toJson(QJsonDocument::Compact))},{"type",rawType}});
                        window.OpenRaw(openRaw, rawDims, rawSpacing, rawOrigin, rawDirection, rawType);
                        businessState->importStarted = true;
                        return;
                    }
                    if (!businessState->importDone) {
                        QString dataReason;
                        if (window.GetIsDataEvidenceReady(&dataReason)) {
                            const auto descriptor = window.GetSession() ? window.GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
                            emitEvent(QStringLiteral("import_done"), QJsonObject{{"status","Succeeded"},
                                {"dataRevision", descriptor ? Manual::GetRefText(descriptor->dataRevision) : QString()},
                                {"datasetId", descriptor ? QString::fromStdString(descriptor->metadata.identity.datasetId) : QString()}});
                            businessState->importDone = true;
                            if (businessState->eventFailed) { failLaunch(3, QStringLiteral("event-write-failed")); return; }
                        } else if (window.GetIsDataEvidenceFailed(&dataReason)) {
                            failLaunch(3, QStringLiteral("import-failed:") + dataReason); return;
                        } else if (elapsed >= businessTimeoutMs) {
                            failLaunch(4, QStringLiteral("import-timeout")); return;
                        } else return;
                    }
                    QString chainError;
                    if (!window.RunBusinessStallChain(businessChain, businessRunNonce, businessConsistencyDir,
                            screenshot, openRaw, rawDims, rawSpacing, rawType, businessTimeoutMs, clock,
                            &businessState->seq, processStartFileTimeUtc, &chainError))
                        failLaunch(3, QStringLiteral("business-chain-failed:") + chainError);
                    else QCoreApplication::exit(0);
                    return;
                }
                const auto ready = window.GetIsReady();
                if ((!screenshot.isEmpty() && elapsed < minimumDelay) || (!ready && elapsed < 120000)) return;
                // 加载阶段弹窗取证：自行发起加载并按固定间隔抓帧，完成后退出。
                if (!loadDialogShots.isEmpty()) {
                    if (!*opened) {
                        *opened = true;
                        StartLoadDialogShots(window, loadDialogShots, openRaw, rawDims, rawSpacing, rawOrigin, rawDirection, rawType);
                    }
                    return;
                }
                // 测试体数据先按既有加载协议装载，激活完成后再切页/切状态。
                if (!openRaw.isEmpty() && !*opened) {
                    *loadRecordBase = window.GetRecords().GetRecords().value(QStringLiteral("records")).toArray().size();
                    if (!benchBusyNegative.isEmpty()) *busyRecordBoundary = GetRecordBoundary(window);
                    window.OpenRaw(openRaw, rawDims, rawSpacing, rawOrigin, rawDirection, rawType);
                    *opened = true;
                    return;
                }
                if (!openRaw.isEmpty() && !*stateApplied && !*chainDone
                    && !window.HasActiveData() && elapsed < 420000) return;
                // I15 专属 Data 成功门：只约束 surfaceLifecycleBench，绑定本次加载后的 ActivateAccepted
                // 记录、目标输入与成功终态；不改变其他 bench，也不靠全局最新记录提前放行。
                if (!surfaceLifecycleBench.isEmpty() && !openRaw.isEmpty() && window.HasActiveData() && !*chainDone) {
                    const auto records = window.GetRecords().GetRecords().value(QStringLiteral("records")).toArray();
                    const auto descriptor = window.GetSession() ? window.GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
                    const auto activeRef = descriptor ? Manual::GetRefText(descriptor->dataRevision) : QString();
                    bool dataActivated = false;
                    bool dataPending = false;
                    bool dataTargetInvalid = false;
                    bool dataFailed = false;
                    QString failure;
                    QString invalidTarget;
                    for (int index = static_cast<int>(*loadRecordBase); index < records.size(); ++index) {
                        const auto record = records.at(index).toObject();
                        if (record.value(QStringLiteral("module")).toString() != QStringLiteral("Data")
                            || record.value(QStringLiteral("action")).toString() != QStringLiteral("ActivateAccepted")) continue;
                        if (!record.value(QStringLiteral("isTerminal")).toBool()) { dataPending = true; continue; }
                        const auto status = record.value(QStringLiteral("status")).toString();
                        if (status == QStringLiteral("Succeeded")) {
                            const auto target = record.value(QStringLiteral("admission")).toObject()
                                .value(QStringLiteral("target")).toString();
                            // activeRef 与 target 必须均非空且相等；缺 target 不得回退放行。
                            if (!activeRef.isEmpty() && !target.isEmpty() && target == activeRef) {
                                dataActivated = true;
                            } else {
                                dataTargetInvalid = true;
                                invalidTarget = target;
                            }
                            continue;
                        }
                        dataFailed = true;
                        failure = status + QStringLiteral(" ")
                            + record.value(QStringLiteral("result")).toObject().value(QStringLiteral("message")).toString();
                    }
                    if (!dataActivated) {
                        if (dataPending) {
                            if (elapsed < 420000) return;
                        } else if (dataFailed) {
                            std::cout << "DATA_ACTIVATION_FAILED " << failure.toStdString() << std::endl;
                            QCoreApplication::exit(2);
                            return;
                        } else if (dataTargetInvalid) {
                            std::cout << "DATA_ACTIVATION_TARGET_INVALID activeRef=" << activeRef.toStdString()
                                      << " target=" << invalidTarget.toStdString()
                                      << " load_record_base=" << *loadRecordBase << std::endl;
                            QCoreApplication::exit(2);
                            return;
                        } else if (elapsed < 420000) {
                            return;
                        }
                        std::cout << "DATA_ACTIVATION_TIMEOUT elapsed_ms=" << elapsed
                                  << " load_record_base=" << *loadRecordBase << std::endl;
                        QCoreApplication::exit(2);
                        return;
                    }
                    if (window.GetWorkflow().GetBusyOperation() != 0) {
                        if (elapsed < 420000) return;
                        std::cout << "DATA_ACTIVATION_TIMEOUT elapsed_ms=" << elapsed
                                  << " load_record_base=" << *loadRecordBase << std::endl;
                        QCoreApplication::exit(2);
                        return;
                    }
                }
                // 点击链模式独占事件循环：只负责载入数据并跑链，不走常规截图/状态流程，
                // 避免链内嵌套 processEvents 时常规截图路径抢走窗口或提前退出。
                if (algorithmBusyProbe || !clickChain.isEmpty() || !clickChain2.isEmpty() || !chainCombo.isEmpty() || !surfaceDeleteProbe.isEmpty() || !surfaceDeleteProbeNegative.isEmpty() || !surfaceHistoryProbe.isEmpty() || !surfaceParentProbe.isEmpty() || !roiShapes.isEmpty() || !roiSourceMatrix.isEmpty() || !cropCheckMatrix.isEmpty() || !roiInputSummaryShot.isEmpty() || !roiMultiShow.isEmpty() || !cropRoiDirect.isEmpty() || !roiControl3D.isEmpty() || !roiColorStates.isEmpty() || !roiEditOp.isEmpty() || !gapBottleProbe.isEmpty() || !gapDragBench.isEmpty() || !roiLayout.isEmpty() || !roiTiersShots.isEmpty() || !roiParamsShots.isEmpty() || !roiShapeResolution.isEmpty() || !syncProbe.isEmpty() || !occlusionEvidence.isEmpty() || !partBatches.isEmpty() || !renderBench.isEmpty() || !surfaceBench.isEmpty() || !surfaceExport.isEmpty() || !surfaceExportHash.isEmpty() || !surfaceOrderHash.isEmpty() || !surfaceInteractBench.isEmpty() || !surfaceLifecycleBench.isEmpty() || !cameraBench.isEmpty() || !longBench.isEmpty() || !sliceWheelBench.isEmpty() || !layoutProbe.isEmpty() || !loadDialogShots.isEmpty() || !coldPreview.isEmpty() || !volumeShot.isEmpty() || !viewShot.isEmpty() || !transferProbe.isEmpty() || !datasetSessionMatrix.isEmpty() || !treeSources.isEmpty() || !benchBusyNegative.isEmpty() || !upgradeTeardownTiming.isEmpty()) {
                    // 本次加载/激活必须真实到终态且 descriptor 匹配、工作流空闲，
                    // 再进入任何数据依赖取证链；不能用 HasActiveData 提前开链。
                    QString evidenceReason;
                    if (!openRaw.isEmpty() && !window.GetIsDataEvidenceReady(&evidenceReason)) {
                        QString failureReason;
                        if (window.GetIsDataEvidenceFailed(&failureReason)) {
                            std::cout << "CHAIN_GATE fail reason=" << failureReason.toStdString() << '\n';
                            QCoreApplication::exit(3);
                            return;
                        }
                        if (elapsed < 600000) return;
                        std::cout << "CHAIN_GATE timeout reason=" << evidenceReason.toStdString() << '\n';
                        QCoreApplication::exit(3);
                        return;
                    }
                    if (!*chainDone) {
                        *chainDone = true;
                        // 自动化链标记：关闭超时由 TestWindow 据此明确失败退出，不伪装成功。
                        QCoreApplication::instance()->setProperty("mvvcvtk.automation-chain", true);
                        // 证据：链启动时的就绪/数据/耗时状态，便于区分挂起发生在链内还是链前。
                        std::cout << "CHAIN_START ready=" << (ready ? 1 : 0)
                                  << " data=" << (window.HasActiveData() ? 1 : 0)
                                  << " elapsed_ms=" << elapsed << '\n';
                        if (algorithmBusyProbe) {
                            if (!window.RunAlgorithmBusyProbe()) {
                                *chainExitCode = 1;
                                window.setProperty("benchFailures", 1);
                                if (!window.IsShutdownRequested()) window.close();
                            }
                        }
                        else if (!clickChain.isEmpty()) window.RunClickChain(clickChain);
                        else if (!clickChain2.isEmpty()) window.RunClickChain2(clickChain2);
                        else if (!chainCombo.isEmpty()) {
                            window.RunChainCombo(chainCombo, chainId);
                            // 链结束不能直接落到 QCoreApplication::exit：Host 停止与渲染收尾
                            // 仍可能忙，必须交给关闭控制器在 100 ms 重试中排空 Stop 与
                            // DrainPendingStops；否则 TestWindow 栈析构会把仍忙的 Impl 挂进
                            // 静态 s_pendingStops，CRT atexit 销毁注册表时堆损坏（0xC0000374）。
                            if (!window.IsShutdownRequested()) window.close();
                        }
                        else if (!surfaceDeleteProbeNegative.isEmpty()) window.RunSurfaceDeleteProbeNegative(surfaceDeleteProbe, surfaceDeleteProbeNegative);
                        else if (!surfaceDeleteProbe.isEmpty()) window.RunSurfaceDeleteProbe(surfaceDeleteProbe);
                        else if (!surfaceHistoryProbe.isEmpty()) {
                            const bool passed = window.RunSurfaceHistoryProbe(surfaceHistoryProbe);
                            if (!passed) window.setProperty("benchFailures", 1);
                            // Keep the event loop alive for both runtimes' phased shutdown.
                            window.close();
                            return;
                        }
                        else if (!surfaceParentProbe.isEmpty()) {
                            const bool passed = window.RunSurfaceParentProbe(surfaceParentProbe, openRaw,
                                rawDims, rawSpacing, rawOrigin, rawDirection, rawType);
                            if (!passed) window.setProperty("benchFailures", 1);
                            window.close();
                            return;
                        }
                        else if (!roiShapes.isEmpty()) window.RunRoiShapes(roiShapes);
                        else if (!roiSourceMatrix.isEmpty()) window.RunRoiSourceMatrix(roiSourceMatrix);
                        else if (!cropCheckMatrix.isEmpty()) {
                            window.RunCropCheckMatrix(cropCheckMatrix);
                            // Keep Qt and the render windows alive while Host
                            // finishes queued render work during shutdown.
                            window.close();
                            return;
                        }
                        else if (!roiMultiShow.isEmpty()) {
                            window.RunMultiRoiShowProbe(roiMultiShow);
                            *chainExitCode = window.GetAutomationExitCode();
                            window.close();
                            return;
                        }
                        else if (!cropRoiDirect.isEmpty()) {
                            window.RunCropRoiDirectProbe(cropRoiDirect);
                            *chainExitCode = window.GetAutomationExitCode();
                            window.close();
                            return;
                        }
                        else if (!roiColorStates.isEmpty()) window.RunRoiColorStates(roiColorStates);
                        else if (!roiInputSummaryShot.isEmpty()) {
                            window.RunRoiInputSummaryShot(roiInputSummaryShot);
                            window.close();
                            return;
                        }
                        else if (!roiLayout.isEmpty()) window.RunRoiLayoutSweep(roiLayout);
                        else if (!roiTiersShots.isEmpty()) window.RunRoiTierModeShots(roiTiersShots);
                        else if (!roiParamsShots.isEmpty()) window.RunRoiParamsShots(roiParamsShots);
                        else if (!roiShapeResolution.isEmpty()) window.RunRoiShapeResolution(roiShapeResolution);
                        else if (!syncProbe.isEmpty()) window.RunSyncProbe(syncProbe);
                        else if (!gapBottleProbe.isEmpty()) { const bool passed = window.RunGapBottleProbe(gapBottleProbe, gapRoiMode); if (!passed) window.setProperty("benchFailures", 1); window.close(); return; }
                        else if (!gapDragBench.isEmpty()) { const bool passed = window.RunGapDragBench(gapDragBench, gapRoiMode); if (!passed) window.setProperty("benchFailures", 1); window.close(); return; }
                        else if (!roiEditOp.isEmpty()) {
                            window.RunRoiEditOp(roiEditOp);
                            window.close();
                            return;
                        }
                        else if (!roiControl3D.isEmpty()) {
                            window.RunRoiControl3D(roiControl3D, roiControl3DCancelOnly);
                            window.close();
                            return;
                        }
                        else if (!partBatches.isEmpty()) {
                            window.RunPartBatches(partBatches);
                            window.close();
                            return;
                        }
                        else if (!occlusionEvidence.isEmpty()) window.RunOcclusionEvidence(occlusionEvidence);
                        else if (!renderBench.isEmpty()) RunRenderBench(window, renderBench, renderBenchMoves, previewRepeats);
                        else if (!surfaceBench.isEmpty()) { if (!RunSurfaceBench(window, surfaceBench, surfaceBenchRepeats, surfaceBenchModes)) *chainExitCode = 1; }
                        else if (!benchBusyNegative.isEmpty()) {
                            // 负例预期就是真实 busy 下的 WaitForWorkflowIdle 超时/bench 失败；
                            // 覆盖与未覆盖都必须非零退出，covered 由 stdout/日志显式区分。
                            const bool covered = RunBenchBusyNegative(window, benchBusyNegative, *busyRecordBoundary);
                            std::cout << "BENCH_BUSY_NEGATIVE covered=" << (covered ? 1 : 0) << '\n';
                            *chainExitCode = 1;
                        }
                        else if (!surfaceExport.isEmpty()) {
                            const auto benchOutcome = RunSurfaceExport(window, surfaceExport);
                            // 关闭请求归属的取消由关闭控制器决定最终退出；真失败仍非零。
                            if (benchOutcome == Manual::BenchOutcome::Failed
                                || (benchOutcome == Manual::BenchOutcome::Cancelled && !window.IsShutdownRequested()))
                                *chainExitCode = 1;
                        }
                        else if (!surfaceExportHash.isEmpty()) {
                            const auto benchOutcome = RunSurfaceExportHash(window, surfaceExportHash);
                            if (benchOutcome == Manual::BenchOutcome::Failed
                                || (benchOutcome == Manual::BenchOutcome::Cancelled && !window.IsShutdownRequested()))
                                *chainExitCode = 1;
                        }
                        else if (!surfaceOrderHash.isEmpty()) { if (!RunSurfaceOrderHash(window, surfaceOrderHash)) *chainExitCode = 1; }
                        else if (!surfaceInteractBench.isEmpty()) { if (!RunSurfaceInteractBench(window, surfaceInteractBench, cameraBenchMoves)) *chainExitCode = 1; }
                        else if (!surfaceLifecycleBench.isEmpty()) window.RunSurfaceLifecycleBench(surfaceLifecycleBench);
                        else if (!cameraBench.isEmpty()) RunCameraBench(window, cameraBench, cameraBenchMoves);
                        else if (!longBench.isEmpty()) RunLongBench(window, longBench, longBenchSeconds, longWheelSeconds);
                        else if (!sliceWheelBench.isEmpty()) window.RunSliceWheelBench(sliceWheelBench);
                        else if (!volumeShot.isEmpty()) {
                            RunVolumeShot(window, volumeShot);
                            window.close();
                            return;
                        }
                        else if (!upgradeTeardownTiming.isEmpty()) RunUpgradeTeardownTiming(window, upgradeTeardownTiming, upgradeTeardownMode, datasetBRaw, datasetBDims, datasetBSpacing, datasetBType);
                        else if (!viewShot.isEmpty()) RunViewShot(window, viewShot);
                        else if (!treeSources.isEmpty() || !datasetSessionMatrix.isEmpty()) {
                            if (!treeSources.isEmpty())
                                window.RunTreeSourcesMatrix(treeSources, datasetBRaw, datasetBDims, datasetBSpacing, datasetBType);
                            else
                                window.RunDatasetSessionMatrix(datasetSessionMatrix, datasetBRaw, datasetBDims, datasetBSpacing, datasetBType);
                            window.close();
                            return;
                        }
                        else if (!transferProbe.isEmpty()) RunTransferProbe(window, transferProbe,
                            openRaw, rawDims, rawSpacing, transferProbeAlt,
                            transferProbeAltDims, transferProbeAltSpacing);
                        else if (!layoutProbe.isEmpty()) window.ProbeCropLayout(layoutProbe);
                        else RunColdPreview(window, coldPreview, coldPreviewShape);
                        int chainResult = *chainExitCode;
                        if (window.IsShutdownRequested()) {
                            if (!window.IsShutdownSettled()) {
                                // 关闭仍处于 StopPending/重试：不得在这里抢先结束事件循环。
                                // 由 TestWindow 关闭控制器在 Host 真正 Stopped 后完成最终退出。
                                std::cout << "CHAIN_CLOSE_PENDING exit=0" << static_cast<char>(10);
                                return;
                            }
                            // 关闭已收口（或超时）：取消归属成功为 0，超时明确为 1；
                            // 链自身真实失败已置 1，不在这里吞掉。
                            if (chainResult == 0) chainResult = window.GetShutdownExitCode();
                        }
                        std::cout << "CHAIN_DONE_WAIT exit=" << chainResult << static_cast<char>(10);
                        QCoreApplication::exit(chainResult);
                    }
                    return;
                }
                if (ready && !*navigated) { if (!page.isEmpty()) window.ShowPage(page); *navigated = true; return; }
                if (!*stateApplied) { if (!state.isEmpty()) window.ApplyState(state); *stateApplied = true; *stateAt = clock->elapsed(); return; }
                // 交互证据：在截图前按名称模拟一次用户操作，之后走既有提交信号。
                if (!interact.isEmpty() && !*interacted) {
                    // 直方图拖动依赖分块统计完成；先等分布就绪，再按标线位置注入事件。
                    if (interact.startsWith("histogram-drag-") && window.HasActiveData()
                        && !window.IsGrayHistogramReady() && clock->elapsed() - *stateAt < 30000) return;
                    *interacted = true;
                    *stateAt = clock->elapsed();
                    if (interact == "data-defaults" || interact == "data-defaults-switch") {
                        poll->stop();
                        CaptureDataDefaults(window, QFileInfo(screenshot).absolutePath(), openRaw,
                            rawDims, rawSpacing, rawOrigin, rawDirection, interact == "data-defaults-switch");
                        poll->start();
                    } else if (interact == "slice-layer") {
                        if (auto* edit = window.findChild<QLineEdit*>("display-slice-x-aux")) {
                            edit->setText("500");
                            QMetaObject::invokeMethod(edit, "editingFinished");
                        }
                    } else if (interact == "slice-invalid") {
                        if (auto* edit = window.findChild<QLineEdit*>("display-slice-x")) {
                            edit->setText("99999");
                            QMetaObject::invokeMethod(edit, "editingFinished");
                        }
                    } else if (interact == "iso-outside") {
                        if (auto* edit = window.findChild<QLineEdit*>("display-iso")) edit->setText("5");
                    } else if (interact == "pose-edit") {
                        if (auto* button = window.findChild<QPushButton*>("pose-begin")) button->click();
                    } else if (interact == "roi-data-range") {
                        // ROI 页“使用数据范围”紧凑按钮：只点 ROI 页内的按钮，避免命中其他页的同类控件。
                        if (auto* page = window.findChild<QWidget*>("prototypePage_roi"))
                            if (auto* button = page->findChild<QPushButton*>("prototypeTrailingButton"))
                                button->click();
                    } else if (interact.startsWith("roi-shape-")) {
                        const auto shape = interact.mid(QString("roi-shape-").size());
                        if (auto* button = window.findChild<QAbstractButton*>("roi-shape-" + shape)) button->click();
                    } else if (interact.startsWith("crop-keep-")) {
                        // 测试钩子：只点击裁切页已有的保留方式按钮，不绕过业务动作。
                        if (auto* button = window.findChild<QAbstractButton*>(interact)) button->click();
                    } else if (interact.startsWith("roi-tab-")) {
                        const auto mode = interact.mid(QString("roi-tab-").size());
                        if (auto* button = window.findChild<QAbstractButton*>("roi-task-" + mode)) button->click();
                    } else if (interact.startsWith("slice-zoom-shots:")) {
                        // 显示取证：三个切片视图分别放大到 1:1 与 4:1 并各截一张窗口图；
                        // 目录后可附“|插值”切换 linear/cubic 以对比放大画质。
                        const auto payload = interact.mid(QString("slice-zoom-shots:").size());
                        const auto separator = payload.lastIndexOf('|');
                        window.CaptureSliceZoomShots(
                            separator > 0 ? payload.left(separator) : payload,
                            separator > 0 ? payload.mid(separator + 1) : QString());
                    } else if (interact == "gray-probe") {
                        window.ProbeGrayVisibility();
                    } else if (interact == "rotate-p95") {
                        // 3D 旋转帧间隔 P95（测试钩子）。
                        window.StartRotationMeasurement(3000);
                    } else if (interact == "display-mode-timing") {
                        // 显示图层切换耗时（整卷验收 < 1 s）。
                        window.MeasureDisplayModeToggles();
                    } else if (interact.startsWith("display-mode-shots:")) {
                        // 显示组合取证：灰度/轮廓/体/表面各组合四视图截图。
                        window.CaptureDisplayModeShots(interact.mid(QString("display-mode-shots:").size()));
                    } else if (interact == "surface-preview-contour") {
                        // 测试钩子：勾选表面页“预览阈值截线”，由既有 toggled 信号走真实预览请求。
                        if (auto* surfacePage = window.findChild<QWidget*>(QStringLiteral("prototypePage_surface")))
                            if (auto* preview = surfacePage->findChild<QCheckBox*>(QStringLiteral("surface-preview-contour")))
                                preview->setChecked(true);
                        // 等三轴轮廓真正挂接后再让截图继续；先停主轮询，避免 processEvents
                        // 递归进入本截图回调。这里按前端轮询同样的方式显式推进 OnHostTick，
                        // 不依赖 worker 唤醒与宿主 update 的调度时序；判定用轻量轮廓自身
                        // 的 plane count，hasPreview 是完整 3D 预览网格状态，不能混用。
                        auto surfaceFeature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
                            window.GetTestFeature("surface-determination"));
                        poll->stop();
                        QElapsedTimer previewWait; previewWait.start();
                        int previewPlanes = -1;
                        while (previewWait.elapsed() < 90000) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            if (surfaceFeature) {
                                (void)surfaceFeature->OnHostTick();
                                previewPlanes = static_cast<int>(
                                    surfaceFeature->GetContourPreviewPlaneCount());
                                if (surfaceFeature->GetHasContourPreview() && previewPlanes == 3) break;
                            }
                            QThread::msleep(20);
                        }
                        std::cout << "SURFACE_PREVIEW_INTERACT elapsed_ms=" << previewWait.elapsed()
                                  << " planes=" << previewPlanes
                                  << " hasContour=" << (surfaceFeature && surfaceFeature->GetHasContourPreview() ? 1 : 0)
                                  << '\n';
                        poll->start();
                    } else if (interact.startsWith("surface-mode-verify:")) {
                        // 表面模式进入预览、切页清理、重复进出与正式网格取证。
                        window.VerifySurfaceMode(interact.mid(QString("surface-mode-verify:").size()));
                    } else if (interact.startsWith("histogram-drag-")) {
                        // 直方图标线：进程内窗口事件路径，命中测试与真实鼠标一致，不触碰桌面。
                        const auto key = interact.mid(QString("histogram-drag-").size());
                        auto* panel = window.ActivePanel();
                        auto* statistics = panel ? panel->GetGrayStatisticsWidget() : nullptr;
                        auto* plot = statistics ? statistics->findChild<QWidget*>("businessHistogramPlot") : nullptr;
                        const auto histogram = statistics ? statistics->GetHistogram() : QJsonObject{};
                        const auto edges = histogram["edges"].toArray();
                        if (plot && edges.size() >= 2) {
                            const double low = edges.first().toDouble(), high = edges.last().toDouble();
                            QJsonObject target;
                            for (const auto& value : histogram["markers"].toArray()) {
                                const auto marker = value.toObject();
                                if (marker["key"].toString() == key) target = marker;
                            }
                            if (!target.isEmpty() && high > low) {
                                const int textHeight = plot->fontMetrics().height() + 2;
                                const int areaLeft = 46;
                                const int areaWidth = std::max(1, plot->width() - 54);
                                const double x = areaLeft + areaWidth * (target["value"].toDouble() - low) / (high - low);
                                const int y = (textHeight + 6 + plot->height() - (textHeight + 8)) / 2;
                                const QPoint from = plot->mapToGlobal(QPoint(qRound(x), y));
                                const QPoint delta = x + 60 < plot->width() - 8 ? QPoint(60, 0) : QPoint(-60, 0);
                                InjectMouseDrag(window, from, from + delta);
                            }
                        }
                    }
                    QCoreApplication::processEvents();
                    return;
                }
                // 真实交互证据：系统级鼠标/键盘事件，截图前执行并记录结果。
                if (!realInteract.isEmpty() && !*realInteracted) {
                    *realInteracted = true;
                    *stateAt = clock->elapsed();
                    window.raise();
                    window.activateWindow();
                    QCoreApplication::processEvents();
                    QThread::msleep(350);
                    RunRealInteraction(window, realInteract);
                    QCoreApplication::processEvents();
                    return;
                }
                // 直方图为分块统计，等分布就绪再截图；有灰度直方图的页都等待。
                // 整卷首次体渲染可能长时间占用界面线程，传递函数状态给足同一长测期限。
                const bool histogramState = page.isEmpty() || page == "display" || page == "part"
                    || page == "wall" || page == "gap" || page == "alignment"
                    || state.startsWith("histogram") || state == "analysis-menu";
                const int histogramWaitMs = state.startsWith("tf-") ? 420000 : 30000;
                if (histogramState && window.HasActiveData() && !window.IsGrayHistogramReady()
                    && clock->elapsed() - *stateAt < histogramWaitMs) return;
                // 导入首次载入 600 体数据可能超过 30 s；B 类全链状态也会跑真实数据与计算。
                const bool longState = state == "import-run" || state.startsWith("bclass-") || state.startsWith("roi-") || state.startsWith("fix-") || state.startsWith("fix3-") || state.startsWith("report-") || state.startsWith("tf-");
                const int stateWaitMs = longState ? 420000 : 30000;
                if (!window.IsStateReady() && clock->elapsed() - *stateAt < stateWaitMs) return;
                // 交互后留出后端回执时间：拖动直方图标线会提交一次显示请求，1.2 s 内常拿不到完成记录。
                if (clock->elapsed() - *stateAt < (interact.isEmpty() ? 1200 : 8000)) return;
                poll->stop();
                // 需要截到参数区下方的控件时，先把目标滚动到可见位置。
                if (!focusName.isEmpty()) {
                    if (auto* target = window.findChild<QWidget*>(focusName)) {
                        for (QWidget* owner = target->parentWidget(); owner; owner = owner->parentWidget()) {
                            if (auto* scroll = qobject_cast<QScrollArea*>(owner)) {
                                // 先让布局完成再按内容坐标滚动，否则滑杆范围仍为 0。
                                QCoreApplication::processEvents();
                                const int offset = target->mapTo(scroll->widget(), QPoint(0, 0)).y();
                                scroll->verticalScrollBar()->setValue(std::max(0, offset - 72));
                                QCoreApplication::processEvents();
                                std::cout << "FOCUS name=" << focusName.toStdString()
                                          << " offset=" << offset
                                          << " value=" << scroll->verticalScrollBar()->value()
                                          << " max=" << scroll->verticalScrollBar()->maximum()
                                          << '\n';
                                break;
                            }
                        }
                    }
                }
                // 未传 --screenshot：有启动任务（载入/切页/状态/交互）时完成后退出；
                // 普通交互启动不自动退出，只停轮询。已请求关闭时交由关闭控制器收口
                // （I08 超时负例需要活到 30 s 超时），不得在这里抢先退出。
                if (screenshot.isEmpty()) {
                    if (window.IsShutdownRequested()) { poll->stop(); return; }
                    if (!openRaw.isEmpty() || !page.isEmpty() || !state.isEmpty() || !interact.isEmpty()) {
                        QCoreApplication::instance()->setProperty("mvvcvtk.automation-chain", true);
                        window.close();
                    }
                    return;
                }
                const bool onScreen = window.screen()
                    && window.screen()->availableGeometry().contains(window.geometry());
                // 远程/锁屏等会话下屏幕合成可能返回整幅黑色，此时回退到窗口自身绘制。
                const auto blank = [](const QPixmap& pixmap) {
                    auto image = pixmap.toImage().convertToFormat(QImage::Format_RGB32);
                    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return true;
                    for (int y = 0; y < image.height(); y += 8) {
                        const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
                        for (int x = 0; x < image.width(); x += 8) {
                            if (qRed(line[x]) > 8 || qGreen(line[x]) > 8 || qBlue(line[x]) > 8) return false;
                        }
                    }
                    return true;
                };
                // 被其他窗口遮挡时屏幕合成可能返回整幅白色（单一颜色），此时同样回退到窗口自身绘制。
                const auto uniform = [](const QPixmap& pixmap) {
                    auto image = pixmap.toImage().convertToFormat(QImage::Format_RGB32);
                    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return true;
                    const auto first = image.pixel(0, 0);
                    for (int y = 0; y < image.height(); y += 8) {
                        const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
                        for (int x = 0; x < image.width(); x += 8)
                            if (line[x] != first) return false;
                    }
                    return true;
                };
                const auto overlays = window.GetOverlayWidgets();
                // 窗口被其他程序遮挡时屏幕合成可能返回整幅白色；截图前先置顶并等一帧。
                // 菜单弹层状态不能抢焦点，否则 QMenu 会在截图前关闭。
                if(!state.contains("-menu") && !state.startsWith("tf-")){
                    window.raise();
                    window.activateWindow();
                    QCoreApplication::processEvents();
                    QThread::msleep(400);
                    QCoreApplication::processEvents();
                }
                QPixmap pixels;
                // 优先抓取屏幕合成结果，包含原生 OpenGL 视窗；窗口超出屏幕时改为窗口自身绘制，避免右侧被裁成黑边。
                pixels = window.screen() ? window.screen()->grabWindow(window.winId()) : QPixmap();
                // 菜单弹层状态下窗口可能被弹层遮住；以窗口自身绘制为底，再合成弹层。
                if (forceRender || state.contains("-menu") || !onScreen || blank(pixels) || uniform(pixels)) pixels = window.grab();
                // 浮出 dock 与弹层菜单是独立顶层窗口，抓窗口不会包含它们；按屏幕位置合成到同一张图。
                // 浮出 dock 的原生窗框（标题栏）由系统绘制，不属于窗口部件绘制结果，合成图为客户区。
                const bool nativeFrame = qApp->property("screenshot.nativeFrame").toBool();
                for (auto* overlayWidget : overlays) {
                    QPainter painter(&pixels);
                    if (nativeFrame && dynamic_cast<Manual::VgmaxDialog*>(overlayWidget)) {
                        QPixmap nativePixmap;
                        QPoint nativeOrigin;
                        if (GrabNativeWindowFrame(overlayWidget, &nativePixmap, &nativeOrigin)) {
                            painter.drawPixmap(QPointF(nativeOrigin - window.mapToGlobal(QPoint(0, 0))),
                                nativePixmap);
                            continue;
                        }
                    }
                    const auto origin = overlayWidget->mapToGlobal(QPoint(0, 0)) - window.mapToGlobal(QPoint(0, 0));
                    painter.drawPixmap(QPointF(origin), overlayWidget->grab());
                }
                const auto saved = pixels.save(screenshot);
                // Stage-15.3：弹窗标题栏与几何可读证据（原生边框不在 grab 内，单独输出）。
                for (auto* overlayWidget : overlays) {
                    if (auto* dialog = dynamic_cast<Manual::VgmaxDialog*>(overlayWidget)) {
                        const auto origin = dialog->mapToGlobal(QPoint(0, 0)) - window.mapToGlobal(QPoint(0, 0));
                        std::cout << "VGMAX_OVERLAY name=" << dialog->objectName().toStdString()
                                  << " title=\"" << dialog->windowTitle().toStdString() << "\""
                                  << " origin=" << origin.x() << "," << origin.y()
                                  << " size=" << dialog->width() << "x" << dialog->height()
                                  << " visible=" << (dialog->isVisible() ? 1 : 0)
                                  << " darkTitleBar=" << (Manual::VgmaxDialog::IsDarkTitleBarEnabled(dialog) ? 1 : 0)
                                  << " frameless=" << (dialog->GetFrameStyle() == Manual::VgmaxDialog::FrameStyle::FramelessTool ? 1 : 0)
                                  << '\n';
                    }
                }
                std::cout << "SCREENSHOT path=" << screenshot.toStdString()
                          << " saved=" << (saved ? 1 : 0)
                          << " client=" << window.width() << "x" << window.height()
                          << " image=" << pixels.width() << "x" << pixels.height()
                          << " dpr=" << window.devicePixelRatioF()
                          << " font=" << window.font().family().toStdString()
                          << " fontPt=" << window.font().pointSizeF()
                          << " ready=" << (ready ? 1 : 0)
                          << " page=" << page.toStdString()
                          << " title=\"" << window.windowTitle().toStdString() << "\""
                          << " state=" << state.toStdString()
                          << " data=" << (window.HasActiveData() ? 1 : 0)
                          << " histogram=" << (window.IsGrayHistogramReady() ? 1 : 0)
                          << " failure=\"" << window.GetFailure().toStdString() << "\""
                          << " feedback=\"" << window.GetFeedback().toStdString() << "\"" << '\n';
                const auto dump = [&window](const char* name) {
                    auto* widget = window.findChild<QWidget*>(QString::fromLatin1(name));
                    if (!widget) return;
                    const auto origin = widget->mapTo(&window, QPoint(0, 0));
                    std::cout << "GEOMETRY " << name << "=" << origin.x() << "," << origin.y()
                              << "," << widget->width() << "x" << widget->height()
                              << " visible=" << (widget->isVisible() ? 1 : 0) << '\n';
                };
                // 证据：输出后端实际发布的几何，区分“界面显示值”和“数据真源”。
                if (const auto session = window.GetSession()) {
                    const auto descriptor = session->GetImageDescriptor();
                    if (descriptor) {
                        std::cout << "DATA dims=" << descriptor->dims[0] << "," << descriptor->dims[1]
                                  << "," << descriptor->dims[2]
                                  << " spacing=" << descriptor->spacing[0] << "," << descriptor->spacing[1]
                                  << "," << descriptor->spacing[2]
                                  << " origin=" << descriptor->origin[0] << "," << descriptor->origin[1]
                                  << "," << descriptor->origin[2]
                                  << " scalarRange=" << descriptor->scalarRange[0] << ","
                                  << descriptor->scalarRange[1] << " direction=";
                        for (std::size_t i = 0; i < descriptor->direction.size(); ++i)
                            std::cout << (i ? "," : "") << descriptor->direction[i];
                        std::cout << '\n';
                    }
                    // 证据：已发布 ROI 的后端几何（世界坐标矩阵/形状参数），核对 UI 数值与落库结果。
                    for (const auto& roi : session->GetRoiDescriptors(true)) {
                        std::cout << "ROI name=\"" << roi.metadata.name << "\" gen=" << roi.revision.generation
                                  << " nodes=" << roi.definition.nodes.size();
                        for (const auto& node : roi.definition.nodes) {
                            const auto& primitive = node.primitive;
                            std::cout << " shape=" << static_cast<int>(primitive.shape)
                                      << " origin=" << primitive.origin[0] << "," << primitive.origin[1]
                                      << "," << primitive.origin[2]
                                      << " radius=" << primitive.radius
                                      << " height=" << primitive.height
                                      << " normal=" << primitive.normal[0] << "," << primitive.normal[1]
                                      << "," << primitive.normal[2]
                                      << " matrix=";
                            for (std::size_t i = 0; i < primitive.localToSource.size(); ++i)
                                std::cout << (i ? "," : "") << primitive.localToSource[i];
                            // Box 局部域 [-1,1]，由矩阵 8 角点求世界范围，供与数据范围逐轴比对。
                            if (primitive.shape == RoiShape::Box || primitive.shape == RoiShape::Ellipsoid) {
                                std::array<double, 3> low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
                                for (int corner = 0; corner < 8; ++corner) {
                                    std::array<double, 3> local{
                                        (corner & 1) ? 1.0 : -1.0,
                                        (corner & 2) ? 1.0 : -1.0,
                                        (corner & 4) ? 1.0 : -1.0};
                                    for (int row = 0; row < 3; ++row) {
                                        double value = primitive.localToSource[row * 4 + 3];
                                        for (int axis = 0; axis < 3; ++axis)
                                            value += primitive.localToSource[row * 4 + axis] * local[axis];
                                        low[row] = std::min(low[row], value);
                                        high[row] = std::max(high[row], value);
                                    }
                                }
                                std::cout << " boxWorld=" << low[0] << "," << low[1] << "," << low[2]
                                          << ".." << high[0] << "," << high[1] << "," << high[2];
                            }
                        }
                        std::cout << '\n';
                    }
                }
                // 证据：模式1 页面控件的实际显示值（切片分母、世界位置、灰度值），
                // 与 DATA 行给出的数据真源逐项对照。
                for (auto* edit : window.findChildren<QLineEdit*>()) {
                    const auto name = edit->objectName();
                    if (!name.startsWith("display-") && !name.startsWith("import-")
                        && !name.startsWith("pose-") && !name.startsWith("part-")
                        && !name.startsWith("wall-") && !name.startsWith("gap-")
                        && !name.startsWith("align-") && !name.startsWith("roi-")) continue;
                    if (!edit->isVisible()) continue;
                    std::cout << "FIELD " << name.toStdString()
                              << "=\"" << edit->text().toStdString() << "\""
                              << " enabled=" << (edit->isEnabled() ? 1 : 0)
                              << " readonly=" << (edit->isReadOnly() ? 1 : 0)
                              << '\n';
                }
                for (auto* label : window.findChildren<QLabel*>()) {
                    const auto name = label->objectName();
                    if (!name.endsWith("-total") || !label->isVisible()) continue;
                    std::cout << "FIELD " << name.toStdString()
                              << "=\"" << label->text().toStdString() << "\""
                              << " enabled=" << (label->isEnabled() ? 1 : 0)
                              << '\n';
                }
                // 证据：ROI 页“使用数据范围”紧凑按钮的 tooltip 与实际语义一致。
                if (auto* roiPage = window.findChild<QWidget*>("prototypePage_roi"))
                    if (auto* button = roiPage->findChild<QPushButton*>("prototypeTrailingButton"))
                        std::cout << "ROITRAILING text=\"" << button->text().toStdString() << "\""
                                  << " visible=" << (button->isVisible() ? 1 : 0)
                                  << " enabled=" << (button->isEnabled() ? 1 : 0)
                                  << " tooltip=\"" << button->toolTip().toStdString() << "\""
                                  << '\n';
                // 证据：ROI 页按钮/矩阵控件的显隐、可用态与 tooltip，核对禁用原因是否只在 tooltip。
                for (auto* button : window.findChildren<QAbstractButton*>()) {
                    const auto name = button->objectName();
                    if (!name.startsWith("roi-")) continue;
                    std::cout << "ROIBUTTON " << name.toStdString()
                              << " text=\"" << button->text().toStdString() << "\""
                              << " visible=" << (button->isVisible() ? 1 : 0)
                              << " enabled=" << (button->isEnabled() ? 1 : 0)
                              << " checked=" << (button->isChecked() ? 1 : 0)
                              << " tooltip=\"" << button->toolTip().toStdString() << "\""
                              << '\n';
                }
                for (auto* edit : window.findChildren<QPlainTextEdit*>()) {
                    const auto name = edit->objectName();
                    if (!name.startsWith("roi-")) continue;
                    const auto text = edit->toPlainText().replace('\n', '|');
                    std::cout << "ROIMATRIX " << name.toStdString()
                              << " text=\"" << text.toStdString() << "\""
                              << " visible=" << (edit->isVisible() ? 1 : 0)
                              << " enabled=" << (edit->isEnabled() ? 1 : 0)
                              << " tooltip=\"" << edit->toolTip().toStdString() << "\""
                              << '\n';
                }
                for (auto* row : window.findChildren<QWidget*>()) {
                    const auto name = row->objectName();
                    if (!name.startsWith("prototypeField_roi-")) continue;
                    std::cout << "ROIROW " << name.toStdString()
                              << " visible=" << (row->isVisible() ? 1 : 0)
                              << " enabled=" << (row->isEnabled() ? 1 : 0)
                              << " tooltip=\"" << row->toolTip().toStdString() << "\""
                              << '\n';
                }
                // 证据：实际请求/解析的字体族与字重，以及中文字形是否来自请求字族。
                for (const auto* name : {"openVolume", "histogramToggle", "mode-Data", "mode-Surface",
                         "windowLayoutMenu", "testTools", "appearanceMenu", "workbenchTitle",
                         "prototypeGroupTitle", "businessHistogramPlot"}) {
                    auto* widget = window.findChild<QWidget*>(QString::fromLatin1(name));
                    if (!widget) continue;
                    const auto& font = widget->font();
                    const QFontInfo info(font);
                    const QFontMetrics metrics(font);
                    std::cout << "FONT " << name
                              << " requested=" << font.family().toStdString()
                              << " resolved=" << info.family().toStdString()
                              << " style=" << info.styleName().toStdString()
                              << " pt=" << info.pointSizeF()
                              << " weightReq=" << font.weight()
                              << " weightResolved=" << info.weight()
                              << " bold=" << (font.bold() ? 1 : 0)
                              << " styleStrategy=" << static_cast<int>(font.styleStrategy())
                              << " exactMatch=" << (info.exactMatch() ? 1 : 0)
                              << " cjkInRequested=" << (metrics.inFontUcs4(0x6253) ? 1 : 0)
                              << '\n';
                }
                // 证据：直方图实际绘制的分箱范围/样本数和主峰，区分数据真源与固定演示轴。
                if (auto* page = window.ActivePanel()) {
                    if (auto* statistics = page->GetGrayStatisticsWidget()) {
                        const auto histogram = statistics->GetHistogram();
                        const auto counts = histogram["counts"].toArray();
                        const auto edges = histogram["edges"].toArray();
                        if (!counts.isEmpty() && edges.size() == counts.size() + 1) {
                            double total = 0.0, peak = 0.0;
                            int peakBin = 0, nonzero = 0;
                            for (int i = 0; i < counts.size(); ++i) {
                                const auto value = counts[i].toDouble();
                                total += value;
                                if (value > 0) ++nonzero;
                                if (value > peak) { peak = value; peakBin = i; }
                            }
                            std::cout << "HIST edges=" << edges.first().toDouble() << ".."
                                      << edges.last().toDouble() << " bins=" << counts.size()
                                      << " nonzero=" << nonzero << " samples=" << total
                                      << " peakBin=" << peakBin << " peakCount=" << peak
                                      << '\n';
                        }
                    }
                }
                for (const auto* name : {"mainToolbar", "settingsMenu", "openVolume", "mode-Data", "sceneDock", "parameterDock", "grayHistogramDock",
                                         "viewGrid", "viewFrame_primary-3d", "viewFrame_slice-top-down",
                                         "viewFrame_slice-front-back", "viewFrame_slice-left-right"})
                    dump(name);
                // 证据：导入页几何控件当前文本，核对是否真的绑定到 descriptor。
                for (const auto* name : {"import-dimension-0", "import-dimension-1", "import-dimension-2",
                         "import-spacing-0", "import-spacing-1", "import-spacing-2",
                         "import-origin-0", "import-origin-1", "import-origin-2"}) {
                    auto* edit = window.findChild<QLineEdit*>(QString::fromLatin1(name));
                    if (!edit) continue;
                    std::cout << "INVALUE " << name << "=" << edit->text().toStdString() << '\n';
                }
                // 证据：场景树节点路径/类型/显隐/计数，供与原型逐节点对照。
                if (auto* tree = window.findChild<QTreeWidget*>("workbenchObjects")) {
                    std::function<void(QTreeWidgetItem*, const QString&)> walk =
                        [&](QTreeWidgetItem* item, const QString& parentPath) {
                            if (!item) return;
                            const auto node = item->data(0, Qt::UserRole).toJsonObject();
                            const auto path = parentPath + "/" + item->text(0);
                            std::cout << "TREE path=" << path.toStdString()
                                      << " kind=" << node["kind"].toString().toStdString()
                                      << " visible=" << (item->checkState(0) == Qt::Checked ? 1 : 0)
                                      << " count=" << item->text(1).toStdString()
                                      << " expanded=" << (item->isExpanded() ? 1 : 0)
                                      << " actions=" << QJsonDocument(node["actions"].toArray())
                                          .toJson(QJsonDocument::Compact).toStdString()
                                      << " group=" << node["group"].toString().toStdString() << '\n';
                            for (int index = 0; index < item->childCount(); ++index)
                                walk(item->child(index), path);
                        };
                    for (int index = 0; index < tree->topLevelItemCount(); ++index)
                        walk(tree->topLevelItem(index), QString());
                }
                // 证据：参数区滚动条占位固定，右边界不随内容多少跳变；hbar 暴露横向溢出。
                for (auto* area : window.findChildren<QScrollArea*>()) {
                    const auto name = area->objectName();
                    if (!name.startsWith("prototypeScroll_")) continue;
                    std::cout << "SCROLL " << name.toStdString() << " viewport=" << area->viewport()->width()
                              << " vbar=" << (area->verticalScrollBar()->isVisible() ? 1 : 0)
                              << " hbar=" << (area->horizontalScrollBar()->isVisible() ? 1 : 0)
                              << " policy=" << static_cast<int>(area->verticalScrollBarPolicy()) << '\n';
                }
                // 测试钩子：核对 dock 标题按钮是否按原型显示（诊断用）。
                for (auto* dock : window.findChildren<QDockWidget*>())
                    for (auto* button : dock->findChildren<QAbstractButton*>())
                        if (button->objectName().startsWith("qt_dockwidget_")) {
                            const auto origin = button->mapTo(&window, QPoint(0, 0));
                            std::cout << "DOCKBUTTON " << dock->objectName().toStdString() << " "
                                      << button->objectName().toStdString()
                                      << "=" << origin.x() << "," << origin.y()
                                      << "," << button->width() << "x" << button->height()
                                      << " visible=" << (button->isVisible() ? 1 : 0)
                                      << " hidden=" << (button->isHidden() ? 1 : 0)
                                      << " enabled=" << (button->isEnabled() ? 1 : 0)
                                      << " iconNull=" << (button->icon().isNull() ? 1 : 0) << '\n';
                        }
                QCoreApplication::instance()->setProperty("mvvcvtk.automation-chain", true);
                window.close();
            });
            poll->start();
        }
        // 性能普查独占事件循环：只负责载入数据、切页并顺序执行动作，不进入截图流程。
        else if (!perfSweep.isEmpty()) {
            const auto perfActions = parser.value("perf-actions").split(';', Qt::SkipEmptyParts);
            auto* poll = new QTimer(&window);
            auto* clock = new QElapsedTimer;
            clock->start();
            auto opened = std::make_shared<bool>(false);
            auto navigated = std::make_shared<bool>(false);
            auto started = std::make_shared<bool>(false);
            poll->setInterval(100);
            QObject::connect(poll, &QTimer::timeout, &window, [&window, poll, clock, perfSweep, perfActions, page, openRaw, rawDims, rawSpacing, rawOrigin, rawDirection, rawType, opened, navigated, started] {
                const auto elapsed = clock->elapsed();
                if (!window.GetIsReady() && elapsed < 120000) return;
                if (!openRaw.isEmpty() && !*opened) { window.OpenRaw(openRaw, rawDims, rawSpacing, rawOrigin, rawDirection, rawType); *opened = true; return; }
                if (!openRaw.isEmpty() && !window.HasActiveData() && elapsed < 480000) return;
                if (!page.isEmpty() && !*navigated) { window.ShowPage(page); *navigated = true; return; }
                if (*started) return;
                *started = true;
                poll->stop();
                std::cout << "PERF_START elapsed_ms=" << elapsed << " actions=" << perfActions.size() << '\n';
                window.RunPerfSweep(perfSweep, perfActions);
                std::cout << "PERF_DONE elapsed_ms=" << clock->elapsed() << '\n';
                QCoreApplication::instance()->setProperty("mvvcvtk.automation-chain", true);
                window.close();
            });
            poll->start();
        }
        const int exitCode = app.exec();
        const char* shutdownMarker = nullptr;
        if (parser.isSet("surface-history-probe")) shutdownMarker = "SURFACE_HISTORY_SHUTDOWN";
        else if (parser.isSet("surface-parent-probe")) shutdownMarker = "SURFACE_PARENT_SHUTDOWN";
        else if (parser.isSet("crop-check-matrix")) shutdownMarker = "CROP_SHUTDOWN";
        else if (parser.isSet("roi-control3d")) shutdownMarker = roiControl3DCancelOnly
            ? "ROI_CANCEL_SHUTDOWN" : "ROI_CONTROL3D_SHUTDOWN";
        else if (parser.isSet("volume-shot")) shutdownMarker = "VOLUME_SHOT_SHUTDOWN";
        else if (parser.isSet("dataset-session-matrix")) shutdownMarker = "DATASET_SESSION_SHUTDOWN";
        else if (parser.isSet("tree-sources")) shutdownMarker = "TREE_SOURCES_SHUTDOWN";
        else if (algorithmBusyProbe) shutdownMarker = "ALGO_BUSY_DIALOG_SHUTDOWN";
        else if (state == "roi-bottle-drag-perf") shutdownMarker = "ROI_BOTTLE_SHUTDOWN";
        else if (!state.isEmpty() && window.IsShutdownRequested()) shutdownMarker = "STATE_SHUTDOWN";
        if (shutdownMarker) {
            const int stopCode = window.GetShutdownExitCode();
            std::cout << shutdownMarker << " code=" << stopCode << std::endl;
            if (stopCode != 0 && exitCode == 0) return stopCode;
        }
        std::cout.flush();
        if (window.property("benchFailures").toInt() > 0) return 1;
        if (const int automationExit = window.GetAutomationExitCode(); automationExit != 0) return automationExit;
        return exitCode;
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 2; }
}
