// 测试用途：点击兼容垫片实现；可见路径与既有 clickWidget 等价，隐藏路径优先镜像。
#include "VgmaxUiCompat.h"
#include "PrototypePage.h"
#include "App/TestWindow.h"
#include <QAbstractButton>
#include <QApplication>
#include <QAbstractScrollArea>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QThread>
#include <QWidget>
#include <atomic>
#include <iostream>

namespace Manual {
namespace {
std::atomic<int> g_programmaticFallbacks{0};

void Emit(const VgmaxLog& log, const QString& text)
{
    if (log) log(text);
    else std::cout << text.toStdString() << '\n';
}

void SendMouse(QWidget* receiver, QEvent::Type type, const QPoint& global,
    Qt::MouseButtons buttons, Qt::MouseButton button)
{
    if (!receiver) return;
    QMouseEvent event(type, receiver->mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
    QApplication::sendEvent(receiver, &event);
    QCoreApplication::processEvents();
}

bool ClickVisible(QWidget* target, const VgmaxLog& log)
{
    if (!target) { Emit(log, QStringLiteral("CLICK target=null")); return false; }
    Emit(log, QStringLiteral("CLICK_HIT target=%1 class=%2 enabled=%3 visible=%4")
        .arg(target->objectName()).arg(target->metaObject()->className())
        .arg(target->isEnabled() ? 1 : 0).arg(target->isVisible() ? 1 : 0));
    QWidget* viewport = nullptr;
    QScrollArea* scroll = nullptr;
    for (auto* ancestor = target->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
        if (!scroll) scroll = qobject_cast<QScrollArea*>(ancestor);
        if (!viewport) if (auto* area = qobject_cast<QAbstractScrollArea*>(ancestor))
            viewport = area->viewport();
    }
    if (scroll && viewport) {
        scroll->ensureWidgetVisible(target, 12, 12);
        QCoreApplication::processEvents();
    }
    auto local = target->rect().center();
    if (viewport) {
        const auto visibleRect = target->rect().intersected(
            QRect(target->mapFrom(viewport, QPoint(0, 0)), viewport->size()));
        if (visibleRect.isEmpty()) {
            Emit(log, QStringLiteral("RESULT item=%1 status=fail reason=click-invisible")
                .arg(target->objectName()));
            return false;
        }
        local = visibleRect.center();
    }
    if (auto* hit = QApplication::widgetAt(target->mapToGlobal(local))) {
        if (hit != target && !target->isAncestorOf(hit) && !hit->isAncestorOf(target)) {
            Emit(log, QStringLiteral("RESULT item=%1 status=fail reason=click-occluded hit=%2")
                .arg(target->objectName(), hit->objectName()));
            return false;
        }
    }
    auto* topWindow = target->window();
    if (!topWindow) { Emit(log, QStringLiteral("CLICK window=null")); return false; }
    const QPoint global = target->mapToGlobal(local);
    QWidget* hit = topWindow->childAt(topWindow->mapFromGlobal(global));
    Emit(log, QStringLiteral("CLICK global=%1,%2 window=%3 hit=%4")
        .arg(global.x()).arg(global.y())
        .arg(topWindow == qobject_cast<QWidget*>(target->window()) && topWindow->objectName().isEmpty()
            ? QStringLiteral("main") : topWindow->objectName())
        .arg(hit ? (hit->objectName().isEmpty() ? QString(hit->metaObject()->className())
                                               : hit->objectName()) : QStringLiteral("none")));
    QWidget* receiver = hit ? hit : topWindow;
    SendMouse(receiver, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
    SendMouse(receiver, QEvent::MouseButtonRelease, global, Qt::NoButton, Qt::LeftButton);
    return true;
}

PrototypePage* FindPage(QWidget* target)
{
    for (auto* widget = target; widget; widget = widget->parentWidget())
        if (auto* page = dynamic_cast<PrototypePage*>(widget)) return page;
    return nullptr;
}
}

void EnsureWidgetVisible(QWidget* target)
{
    if (!target) return;
    QScrollArea* scroll = nullptr;
    for (auto* ancestor = target->parentWidget(); ancestor; ancestor = ancestor->parentWidget())
        if ((scroll = qobject_cast<QScrollArea*>(ancestor))) break;
    if (scroll) scroll->ensureWidgetVisible(target, 12, 12);
    QCoreApplication::processEvents();
}

bool ClickControlCompat(QWidget* target, const VgmaxLog& log)
{
    if (!target) { Emit(log, QStringLiteral("CLICK target=null")); return false; }
    if (target->isVisible()) return ClickVisible(target, log);
    auto* page = FindPage(target);
    QString value;
    const auto fieldId = page ? page->ResolveFieldIdForWidget(target, &value) : QString();
    Emit(log, QStringLiteral("CLICK_COMPAT hidden target=%1 field=%2 value=%3 page=%4")
        .arg(target->objectName(), fieldId.isEmpty() ? QStringLiteral("?") : fieldId,
            value, page ? page->GetPageId() : QStringLiteral("?")));
    // 1) 目标页签未显示：先切回该模块页，目标副本可能直接变为可见。
    if (page && !page->isVisible()) {
        if (auto* owner = dynamic_cast<TestWindow*>(page->window())) {
            owner->ShowPage(page->GetPageId());
            QCoreApplication::processEvents();
            QThread::msleep(60);
            QCoreApplication::processEvents();
        }
    }
    if (target->isVisible()) return ClickVisible(target, log);
    // 2) 揭示代理：打开工具弹窗/切到目标页签，并查找可见镜像。
    if (page && !fieldId.isEmpty()) {
        if (page->RevealField(fieldId, value)) {
            if (auto* mirror = page->FindVisibleMirror(fieldId, value)) {
                Emit(log, QStringLiteral("CLICK_COMPAT mirror=%1 field=%2 value=%3")
                    .arg(mirror->objectName(), fieldId, value));
                return ClickVisible(mirror, log);
            }
        }
    }
    // 3) 无镜像：仅按钮可安全程序化点击，并明确记录回退计数。
    if (auto* button = qobject_cast<QAbstractButton*>(target)) {
        if (button->isEnabled()) {
            const int count = ++g_programmaticFallbacks;
            Emit(log, QStringLiteral("CLICK_COMPAT programmatic-fallback target=%1 field=%2 count=%3")
                .arg(target->objectName(), fieldId, QString::number(count)));
            button->click();
            QCoreApplication::processEvents();
            return true;
        }
    }
    const int count = ++g_programmaticFallbacks;
    Emit(log, QStringLiteral("RESULT item=%1 status=fail reason=click-invisible programmatic-fallback=%2")
        .arg(target->objectName()).arg(count));
    return false;
}

int GetProgrammaticFallbackCount()
{
    return g_programmaticFallbacks.load();
}

void ResetProgrammaticFallbackCount()
{
    g_programmaticFallbacks.store(0);
}
}
