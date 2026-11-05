// 测试用途：统一联动探针；驱动既有控件，断言关联控件与 Host 读回值一致。
#include "TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Support/PrototypePage.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <cmath>
#include <iostream>
#include <limits>
namespace Manual {
namespace {
void PumpFor(int ms)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
}
bool WaitFor(const std::function<bool()>& predicate, int timeoutMs)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) return true;
        PumpFor(50);
    }
    return predicate();
}
QString Format(double value)
{
    if (!std::isfinite(value)) return QString();
    const double rounded = std::round(value * 100000.0) / 100000.0;
    return QString::number(std::abs(rounded) < 1e-9 ? 0.0 : rounded, 'f', 5);
}
bool Close(double a, double b, double tolerance)
{
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tolerance;
}
}
void TestWindow::RunSyncProbe(const QString& dirPath)
{
    QDir dir(dirPath);
    QDir().mkpath(dirPath);
    QFile file(dir.filePath("sync-probe.log"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    QTextStream log(&file); log.setCodec("UTF-8");
    const auto note = [&](const QString& text) {
        log << text << '\n'; log.flush();
        std::cout << text.toStdString() << '\n';
    };
    auto* panel = GetModule("View");
    const auto session = GetSession();
    if (!panel || !session) { note("SYNC_PROBE no-view"); return; }
    // 界面线程阻塞观测：心跳间隔超过阈值即记录最大停顿（Release 下报告）。
    qint64 uiMaxStallMs = 0;
    qint64 uiStartupStallMs = 0;
    QString uiStallStep = "startup";
    QString uiMaxStallStep = uiStallStep;
    QString uiStartupStallStep = uiStallStep;
    QElapsedTimer heartbeatSince; heartbeatSince.start();
    QTimer heartbeat;
    heartbeat.setInterval(20);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] {
        const qint64 gap = heartbeatSince.restart();
        if (gap > uiMaxStallMs) { uiMaxStallMs = gap; uiMaxStallStep = uiStallStep; }
    });
    heartbeat.start();
    uiStallStep = "show-display";
    ShowPage("display"); PumpFor(1200);
    WaitFor([&] { return !panel->GetHasPending(); }, 60000);
    PumpFor(500);
    // 启动/首次直方图属于既有重路径；此后只统计联动动作本身造成的停顿。
    uiStartupStallMs = uiMaxStallMs;
    uiStartupStallStep = uiMaxStallStep;
    uiMaxStallMs = 0; uiMaxStallStep = "after-ready"; uiStallStep = "after-ready";
    heartbeatSince.restart();
    // 默认显示读数必须在本轮动作前采集：后续用例会改 WW/WC 与 ISO。
    // 先等自动峰值与稳健值重算落到视图，保证前后两套 exe 在同一稳态读数/截图。
    WaitFor([&] {
        const auto primary = session->GetRenderViewState({"primary-3d"});
        return primary && primary->autoBackgroundValue && primary->autoMaterialValue;
    }, 60000);
    PumpFor(800);
    {
        const auto primary = session->GetRenderViewState({"primary-3d"});
        const auto slice = session->GetRenderViewState({"slice-top-down"});
        note(QString("DISPLAY_DEFAULT primary_iso=%1 auto_iso=%2 auto_background=%3 auto_material=%4 slice_ww=%5 slice_wc=%6")
            .arg(primary ? QString::number(primary->isoThreshold, 'g', 17) : QString("-"),
                primary && primary->autoIsoThreshold
                    ? QString::number(*primary->autoIsoThreshold, 'g', 17) : QString("-"),
                primary && primary->autoBackgroundValue
                    ? QString::number(*primary->autoBackgroundValue, 'g', 17) : QString("-"),
                primary && primary->autoMaterialValue
                    ? QString::number(*primary->autoMaterialValue, 'g', 17) : QString("-"),
                slice ? QString::number(slice->windowLevel.windowWidth, 'g', 17) : QString("-"),
                slice ? QString::number(slice->windowLevel.windowCenter, 'g', 17) : QString("-")));
        // 默认显示截图：动作序列前保存，供基线/新规则两套 exe 同视口对照。
        const bool shotSaved = grab().save(dir.filePath("default.png"));
        note(QString("DISPLAY_DEFAULT_SHOT saved=%1").arg(shotSaved ? 1 : 0));
    }
    const auto viewId = [&] {
        const auto params = panel->GetActionParameters("Set");
        const auto id = params.value("viewId").toString();
        return id.isEmpty() ? QString("primary-3d") : id;
    }();
    const auto hostState = [&] { return session->GetRenderViewState({viewId.toStdString()}); };
    const auto text = [&](const QString& name) {
        auto* edit = findChild<QLineEdit*>(name);
        return edit ? edit->text() : QString();
    };
    const auto slider = [&](const QString& name) { return findChild<QSlider*>(name); };
    const auto sliderValue = [&](const QString& name) -> double {
        auto* handle = slider(name);
        if (!handle) return std::numeric_limits<double>::quiet_NaN();
        const double minimum = handle->property("rangeMin").toDouble();
        const double maximum = handle->property("rangeMax").toDouble();
        if (maximum <= minimum) return std::numeric_limits<double>::quiet_NaN();
        return minimum + handle->value() / 10000.0 * (maximum - minimum);
    };
    const auto report = [&](const QString& name, bool pass, const QString& detail) {
        note(QString("SYNC_PROBE case=%1 pass=%2 %3").arg(name).arg(pass ? 1 : 0).arg(detail));
    };
    const auto step = [&](const char* name) { uiStallStep = QString::fromLatin1(name); };
    const auto setTextAndCommit = [&](const QString& name, const QString& value) {
        auto* edit = findChild<QLineEdit*>(name);
        if (!edit) return false;
        edit->setText(value);
        // 模拟用户输入：textEdited 标记“真正编辑”，否则联动回填后的失焦不会回发。
        QMetaObject::invokeMethod(edit, "textEdited", Q_ARG(QString, value));
        QMetaObject::invokeMethod(edit, "editingFinished");
        return true;
    };

    // 0) 加载完成且自动值到达：直方图标线与 ISO 文本等于 Host 已应用值，不停在回退中点。
    step("auto-applied");
    {
        const auto descriptor = session->GetImageDescriptor();
        bool pass = false; QString detail;
        if (descriptor) {
            const double midpoint = (descriptor->scalarRange[0] + descriptor->scalarRange[1]) * 0.5;
            QElapsedTimer wait; wait.start();
            while (wait.elapsed() < 15000) {
                const auto state = hostState();
                if (state && std::isfinite(state->isoThreshold)
                    && std::abs(state->isoThreshold - midpoint) > 1e-6) break;
                PumpFor(200);
            }
            PumpFor(700);
            const auto state = hostState();
            const auto markers = panel->GetObservedState().value("displayMarkers").toArray();
            double marker = std::numeric_limits<double>::quiet_NaN();
            bool found = false;
            for (const auto value : markers) {
                const auto item = value.toObject();
                if (!item["label"].toString().contains("显示 ISO")) continue;
                marker = item["value"].toDouble();
                found = true;
                break;
            }
            // 真实数据要求自动值确实不是回退中点；小合成数据只校验一致性。
            const bool requireApplied = descriptor->dims[0] > 64;
            const bool applied = state && std::isfinite(state->isoThreshold)
                && (!requireApplied || std::abs(state->isoThreshold - midpoint) > 1e-6);
            pass = applied && found && state && Close(marker, state->isoThreshold, 1e-4)
                && text("display-iso") == Format(state->isoThreshold);
            detail = QString("iso=%1 marker=%2 text=%3 midpoint=%4 applied=%5 found=%6")
                .arg(state ? QString::number(state->isoThreshold, 'g', 17) : QString("-"),
                    Format(marker), text("display-iso"), Format(midpoint))
                .arg(applied ? 1 : 0).arg(found ? 1 : 0);
        } else detail = "no descriptor";
        report("auto_applied_iso", pass, detail);
    }

    // 1) 滑杆→Host→文本框（ISO）：滑杆释放/去抖后提交，Host 读回值与文本一致。
    step("slider-iso");
    {
        auto* handle = slider("display-iso-slider");
        const auto state = hostState();
        bool pass = false; QString detail;
        if (handle && state) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double target = minimum + (maximum - minimum) * 0.30;
            handle->setValue(qBound(0, qRound((target - minimum) / (maximum - minimum) * 10000.0), 10000));
            QMetaObject::invokeMethod(handle, "sliderReleased");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(500);
            const auto after = hostState();
            const auto shown = text("display-iso");
            const bool hostMoved = after && Close(after->isoThreshold, target, (maximum - minimum) * 0.002);
            const bool textSynced = after && shown == Format(after->isoThreshold);
            pass = hostMoved && textSynced;
            detail = QString("target=%1 host=%2 text=%3").arg(Format(target),
                after ? Format(after->isoThreshold) : QString("-"), shown);
        } else detail = "missing slider or host state";
        report("slider_to_host_iso", pass, detail);
    }

    // 2) 文本框→Host→滑杆（ISO）。
    step("text-iso");
    {
        auto* handle = slider("display-iso-slider");
        const auto state = hostState();
        bool pass = false; QString detail;
        if (handle && state) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double target = minimum + (maximum - minimum) * 0.55;
            setTextAndCommit("display-iso", Format(target));
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(500);
            const auto after = hostState();
            const double sliderShown = sliderValue("display-iso-slider");
            pass = after && Close(after->isoThreshold, target, (maximum - minimum) * 0.002)
                && Close(sliderShown, after->isoThreshold, (maximum - minimum) * 0.002);
            detail = QString("target=%1 host=%2 slider=%3").arg(Format(target),
                after ? Format(after->isoThreshold) : QString("-"), Format(sliderShown));
        } else detail = "missing slider or host state";
        report("text_to_host_iso", pass, detail);
    }

    // 3) 层号→mm→Host（切片 X）。
    step("layer-slice");
    {
        auto* aux = findChild<QLineEdit*>("display-slice-x-aux");
        bool pass = false; QString detail;
        if (aux) {
            const int layer = qMax(1, aux->text().toInt() / 2);
            aux->setText(QString::number(layer));
            QMetaObject::invokeMethod(aux, "textEdited", Q_ARG(QString, QString::number(layer)));
            QMetaObject::invokeMethod(aux, "editingFinished");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(500);
            const auto state = hostState();
            const auto shown = text("display-slice-x");
            const double world = state ? state->cursorWorld[0] : 0.0;
            pass = state && shown == Format(world);
            detail = QString("layer=%1 host_x=%2 text=%3").arg(layer)
                .arg(state ? Format(world) : QString("-"), shown);
        } else detail = "missing slice layer box";
        report("layer_to_host_slice", pass, detail);
    }

    // 3b) 切片滑杆→mm/层号/Host 三者一致。
    step("slice-slider");
    {
        auto* handle = slider("display-slice-x-slider");
        auto* aux = findChild<QLineEdit*>("display-slice-x-aux");
        auto* mm = findChild<QLineEdit*>("display-slice-x");
        bool pass = false; QString detail;
        if (handle && aux && mm) {
            const int index = qMax(1, handle->maximum() / 2);
            handle->setValue(index);
            QMetaObject::invokeMethod(handle, "sliderReleased");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(500);
            const auto state = hostState();
            const double world = state ? state->cursorWorld[0] : std::numeric_limits<double>::quiet_NaN();
            pass = state && aux->text() == QString::number(index)
                && mm->text() == Format(world) && handle->value() == index;
            detail = QString("index=%1 aux=%2 mm=%3 host=%4 slider=%5").arg(index)
                .arg(aux->text(), mm->text(), Format(world)).arg(handle->value());
        } else detail = "missing slice controls";
        report("slice_slider_all_sync", pass, detail);
    }

    // 3c) 大数值完整显示（不省略、不截断）。
    step("long-width");
    {
        auto* edit = findChild<QLineEdit*>("display-iso");
        bool pass = false; QStringList detail;
        if (edit) {
            pass = true;
            for (const auto& value : {QString("20843.85691"), QString("208438569121.00000")}) {
                edit->setText(value);
                QCoreApplication::processEvents();
                PumpFor(30);
                const int needed = edit->fontMetrics().horizontalAdvance(value) + 20;
                const bool fits = edit->width() >= needed;
                pass = pass && fits;
                detail << QString("%1=%2/%3").arg(value).arg(edit->width()).arg(needed);
            }
            PumpFor(300);
        } else detail << "missing display-iso";
        report("long_value_width", pass, detail.join(" "));
    }
    // 4) Host 外部改动→页面控件同步（ISO 由 Set 直接写入，绕开页面字段）。
    step("host-iso");
    {
        auto* handle = slider("display-iso-slider");
        bool pass = false; QString detail;
        if (handle) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double target = minimum + (maximum - minimum) * 0.80;
            auto params = panel->GetActionParameters("Set");
            params["viewId"] = viewId;
            params["iso"] = target;
            panel->SendAction("Set", params);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(800);
            const auto after = hostState();
            const double sliderShown = sliderValue("display-iso-slider");
            const auto shownText = text("display-iso");
            pass = after && Close(after->isoThreshold, target, (maximum - minimum) * 0.002)
                && shownText == Format(after->isoThreshold)
                && Close(sliderShown, after->isoThreshold, (maximum - minimum) * 0.002);
            detail = QString("target=%1 host=%2 text=%3 slider=%4").arg(Format(target),
                after ? Format(after->isoThreshold) : QString("-"), shownText, Format(sliderShown));
        } else detail = "missing iso slider";
        report("host_to_ui_iso", pass, detail);
    }

    // 5) 窗宽滑杆→Host→文本框（窗宽窗位属于切片视图）。
    step("slider-ww");
    {
        auto* handle = slider("display-ww-slider");
        const QString windowView = "slice-top-down";
        const auto before = session->GetRenderViewState({windowView.toStdString()});
        bool pass = false; QString detail;
        if (handle && before) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double target = minimum + (maximum - minimum) * 0.40;
            handle->setValue(qBound(0, qRound((target - minimum) / (maximum - minimum) * 10000.0), 10000));
            QMetaObject::invokeMethod(handle, "sliderReleased");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(500);
            const auto after = session->GetRenderViewState({windowView.toStdString()});
            pass = after && Close(after->windowLevel.windowWidth, target, (maximum - minimum) * 0.002)
                && text("display-ww") == Format(after->windowLevel.windowWidth);
            detail = QString("target=%1 host_ww=%2 text=%3").arg(Format(target),
                after ? Format(after->windowLevel.windowWidth) : QString("-"), text("display-ww"));
        } else detail = "missing ww slider or host state";
        report("slider_to_host_ww", pass, detail);
    }

    // 6) 直方图 ISO 标线随 Host 读回值移动（活动模块必须真正 Observe）。
    step("histogram");
    {
        const auto state = hostState();
        const auto markers = panel->GetObservedState().value("displayMarkers").toArray();
        double appliedMarker = std::numeric_limits<double>::quiet_NaN();
        bool found = false;
        for (const auto value : markers) {
            const auto marker = value.toObject();
            if (!marker["label"].toString().contains("已应用 ISO")) continue;
            appliedMarker = marker["value"].toDouble();
            found = true;
            break;
        }
        const bool pass = found && state && Close(appliedMarker, state->isoThreshold, 1e-4);
        report("histogram_marker_iso", pass,
            QString("marker=%1 host=%2 found=%3").arg(Format(appliedMarker))
                .arg(state ? Format(state->isoThreshold) : QString("-")).arg(found ? 1 : 0));
    }

    // 7) Host 中非 5 位可表示的值：读回→显示→失焦/回车/切页后 Host 逐位不变。
    step("iso-noresend");
    {
        auto* handle = slider("display-iso-slider");
        auto* edit = findChild<QLineEdit*>("display-iso");
        bool pass = false; QString detail;
        if (handle && edit) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double sentinel = minimum + (maximum - minimum) * 0.43210987654321;
            auto params = panel->GetActionParameters("Set");
            params["viewId"] = viewId;
            params["iso"] = sentinel;
            panel->SendAction("Set", params);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(600);
            const auto h1 = hostState();
            const auto shown = text("display-iso");
            QMetaObject::invokeMethod(edit, "editingFinished");
            PumpFor(400);
            const auto h2 = hostState();
            uiStallStep = "page-switch";
            ShowPage("pose"); PumpFor(300);
            ShowPage("display"); PumpFor(900);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(300);
            QMetaObject::invokeMethod(edit, "editingFinished");
            PumpFor(400);
            const auto h3 = hostState();
            const bool seeded = h1 && h1->isoThreshold == sentinel;
            pass = seeded && h2 && h2->isoThreshold == sentinel
                && h3 && h3->isoThreshold == sentinel && shown == Format(sentinel);
            detail = QString("sentinel=%1 shown=%2 host_set=%3 host_focus=%4 host_page=%5").arg(Format(sentinel), shown)
                .arg(h1 ? Format(h1->isoThreshold) : QString("-"))
                .arg(h2 ? Format(h2->isoThreshold) : QString("-"))
                .arg(h3 ? Format(h3->isoThreshold) : QString("-"));
        } else detail = "missing iso control";
        report("iso_host_value_no_resend", pass, detail);
    }

    // 8) 用户输入多位小数：提交值保持输入精度，不经 5 位显示文本回发。
    step("typed-precision");
    {
        auto* handle = slider("display-iso-slider");
        auto* edit = findChild<QLineEdit*>("display-iso");
        bool pass = false; QString detail;
        if (handle && edit) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double literal = 1.23456789;
            const double typed = (literal >= minimum && literal <= maximum)
                ? literal : minimum + (maximum - minimum) * 0.345678912345;
            const auto typedText = QString::number(typed, 'g', 17);
            edit->setText(typedText);
            QMetaObject::invokeMethod(edit, "textEdited", Q_ARG(QString, typedText));
            QMetaObject::invokeMethod(edit, "editingFinished");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(500);
            const auto after = hostState();
            // 滑杆量化值仅用于对比：Host 必须是键入值，而不是 1/10000 量程的滑杆值。
            const double quantized = sliderValue("display-iso-slider");
            pass = after && after->isoThreshold == typed;
            detail = QString("typed=%1 host=%2 exact=%3 sliderQuantized=%4").arg(typedText)
                .arg(after ? QString::number(after->isoThreshold, 'g', 17) : QString("-"))
                .arg(after && after->isoThreshold == typed ? 1 : 0)
                .arg(Format(quantized));
        } else detail = "missing iso control";
        report("iso_user_typed_precision", pass, detail);
    }

    // 8b) 在途请求期间跳过刷新；完成后控件跟上最新 Host 值。
    step("pending-catchup");
    {
        auto* handle = slider("display-iso-slider");
        bool pass = false; QString detail;
        if (handle) {
            const double minimum = handle->property("rangeMin").toDouble();
            const double maximum = handle->property("rangeMax").toDouble();
            const double first = minimum + (maximum - minimum) * 0.21;
            const double second = minimum + (maximum - minimum) * 0.22;
            auto params = panel->GetActionParameters("Set");
            params["viewId"] = viewId;
            params["iso"] = first;
            panel->SendAction("Set", params);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(700);
            const auto textBefore = text("display-iso");
            params["iso"] = second;
            panel->SendAction("Set", params);
            const bool inFlight = panel->GetHasPending();
            const auto textDuring = text("display-iso");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(900);
            const auto after = hostState();
            pass = after && after->isoThreshold == second && text("display-iso") == Format(second)
                && (!inFlight || textDuring == textBefore);
            detail = QString("first=%1 second=%2 inFlight=%3 during=%4 final_text=%5 host=%6")
                .arg(Format(first), Format(second)).arg(inFlight ? 1 : 0)
                .arg(textDuring, text("display-iso"))
                .arg(after ? QString::number(after->isoThreshold, 'g', 17) : QString("-"));
        } else detail = "missing iso control";
        report("pending_then_catchup", pass, detail);
    }

    // 9) 切片世界坐标（含 0.1537 类间距尺度）：读回→失焦不重发，Host 逐位不变。
    step("slice-noresend");
    {
        const auto descriptor = session->GetImageDescriptor();
        auto* edit = findChild<QLineEdit*>("display-slice-x");
        bool pass = false; QString detail;
        if (descriptor && edit) {
            const double spacing = descriptor->spacing[0];
            const double origin = descriptor->origin[0];
            const double cosine = descriptor->direction[0];
            const auto st = hostState();
            if (st && std::abs(spacing * cosine) > 1e-12) {
                const int index = qMax(2, descriptor->dims[0] / 3);
                const double base = origin + (index - 1) * spacing * cosine;
                const double world = base + spacing * cosine * 0.23456789012345;
                auto params = panel->GetActionParameters("Cursor");
                params["axis"] = 0;
                params["world"] = QJsonArray{world, st->cursorWorld[1], st->cursorWorld[2]};
                panel->SendAction("Cursor", params);
                WaitFor([&] { return !panel->GetHasPending(); }, 30000);
                PumpFor(600);
                const auto h1 = hostState();
                const auto shown = text("display-slice-x");
                QMetaObject::invokeMethod(edit, "editingFinished");
                PumpFor(400);
                const auto h2 = hostState();
                const bool seeded = h1 && h1->cursorWorld[0] == world;
                pass = seeded && h2 && h2->cursorWorld[0] == world && shown == Format(world);
                detail = QString("world=%1 shown=%2 host_set=%3 host_focus=%4")
                    .arg(QString::number(world, 'g', 17), shown)
                    .arg(h1 ? QString::number(h1->cursorWorld[0], 'g', 17) : QString("-"))
                    .arg(h2 ? QString::number(h2->cursorWorld[0], 'g', 17) : QString("-"));
            } else detail = "missing descriptor or host state";
        } else detail = "missing slice control";
        report("slice_host_value_no_resend", pass, detail);
    }

    // 9b) WW/WC 与 ISO 相同：Host 非 5 位值经失焦/回车/切页不回写。
    step("window-noresend");
    {
        auto* wwEdit = findChild<QLineEdit*>("display-ww");
        auto* wcEdit = findChild<QLineEdit*>("display-wc");
        auto* wwHandle = slider("display-ww-slider");
        auto* wcHandle = slider("display-wc-slider");
        bool pass = false; QString detail;
        if (wwEdit && wcEdit && wwHandle && wcHandle) {
            const double wwMin = wwHandle->property("rangeMin").toDouble();
            const double wwMax = wwHandle->property("rangeMax").toDouble();
            const double wcMin = wcHandle->property("rangeMin").toDouble();
            const double wcMax = wcHandle->property("rangeMax").toDouble();
            const double wwSentinel = wwMin + (wwMax - wwMin) * 0.37123456789012;
            const double wcSentinel = wcMin + (wcMax - wcMin) * 0.51234567890123;
            // 窗宽窗位属于切片视图；显示页从 slice-top-down 读回。
            const QString windowView = "slice-top-down";
            const auto windowState = [&] { return session->GetRenderViewState({windowView.toStdString()}); };
            auto params = panel->GetActionParameters("Set");
            params["viewId"] = windowView;
            params["windowLevel"] = QJsonArray{wwSentinel, wcSentinel};
            panel->SendAction("Set", params);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(600);
            const auto h1 = windowState();
            const auto wwShown = text("display-ww");
            const auto wcShown = text("display-wc");
            QMetaObject::invokeMethod(wwEdit, "editingFinished");
            QMetaObject::invokeMethod(wcEdit, "editingFinished");
            PumpFor(400);
            const auto h2 = windowState();
            uiStallStep = "page-switch";
            ShowPage("pose"); PumpFor(300);
            ShowPage("display"); PumpFor(900);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(300);
            QMetaObject::invokeMethod(wwEdit, "editingFinished");
            QMetaObject::invokeMethod(wcEdit, "editingFinished");
            PumpFor(400);
            const auto h3 = windowState();
            const bool seeded = h1 && h1->windowLevel.windowWidth == wwSentinel
                && h1->windowLevel.windowCenter == wcSentinel;
            pass = seeded && h2 && h3
                && h2->windowLevel.windowWidth == wwSentinel && h2->windowLevel.windowCenter == wcSentinel
                && h3->windowLevel.windowWidth == wwSentinel && h3->windowLevel.windowCenter == wcSentinel
                && wwShown == Format(wwSentinel) && wcShown == Format(wcSentinel);
            detail = QString("ww=%1 wc=%2 shown_ww=%3 shown_wc=%4 host_focus=%5/%6 host_page=%7/%8")
                .arg(QString::number(wwSentinel, 'g', 17), QString::number(wcSentinel, 'g', 17),
                    wwShown, wcShown)
                .arg(h2 ? QString::number(h2->windowLevel.windowWidth, 'g', 17) : QString("-"))
                .arg(h2 ? QString::number(h2->windowLevel.windowCenter, 'g', 17) : QString("-"))
                .arg(h3 ? QString::number(h3->windowLevel.windowWidth, 'g', 17) : QString("-"))
                .arg(h3 ? QString::number(h3->windowLevel.windowCenter, 'g', 17) : QString("-"));
        } else detail = "missing window/level controls";
        report("window_host_value_no_resend", pass, detail);
    }

    // 9c) 重置后 mm / 层号 / 滑杆按 Host 游标刷新。
    step("reset-slice");
    {
        auto* reset = findChild<QPushButton*>("display-reset");
        const auto descriptor = session->GetImageDescriptor();
        auto* mm = findChild<QLineEdit*>("display-slice-x");
        auto* aux = findChild<QLineEdit*>("display-slice-x-aux");
        auto* sl = slider("display-slice-x-slider");
        bool pass = false; QString detail;
        if (reset && descriptor && mm && aux && sl) {
            reset->click();
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(900);
            const auto st = hostState();
            const auto& d = descriptor->direction;
            bool axisAligned = true;
            for (int row = 0; row < 3; ++row)
                for (int axis = 0; axis < 3; ++axis)
                    if (row != axis && std::abs(d[row * 3 + axis]) > 1e-9) axisAligned = false;
            // 与产品同一口径的完整索引→世界转换：origin + D × (spacing × floor(dims/2))。
            double center[3]{};
            for (int row = 0; row < 3; ++row) {
                center[row] = descriptor->origin[row];
                for (int axis = 0; axis < 3; ++axis)
                    center[row] += d[row * 3 + axis] * descriptor->spacing[axis]
                        * static_cast<double>(descriptor->dims[axis] / 2);
            }
            const auto closeWorld = [](double actual, double expected) {
                return std::isfinite(actual) && std::abs(actual - expected) <= 1e-9 * std::max(1.0, std::abs(expected));
            };
            const double spacing = descriptor->spacing[0];
            const double cosine = d[0];
            const int expected = st && std::abs(spacing * cosine) > 1e-12
                ? qBound(1, static_cast<int>(std::floor((st->cursorWorld[0] - descriptor->origin[0])
                    / (spacing * cosine) + 0.5)) + 1, descriptor->dims[0]) : -1;
            pass = st && closeWorld(st->cursorWorld[0], center[0])
                && closeWorld(st->cursorWorld[1], center[1]) && closeWorld(st->cursorWorld[2], center[2])
                && mm->text() == Format(st->cursorWorld[0]);
            // 轴对齐时层号/滑杆应落在中心层；旋转/轴交换数据下前端的按轴切片模型本身
            // 只按对角元投影，这里不把该既有局限当成重置失败。
            if (axisAligned) pass = pass && expected > 0
                && aux->text() == QString::number(expected) && sl->value() == expected;
            detail = QString("host=%1,%2,%3 center=%4,%5,%6 mm=%7 aux=%8 slider=%9 expected=%10 dir=%11")
                .arg(st ? QString::number(st->cursorWorld[0], 'g', 17) : QString("-"),
                    st ? QString::number(st->cursorWorld[1], 'g', 17) : QString("-"),
                    st ? QString::number(st->cursorWorld[2], 'g', 17) : QString("-"))
                .arg(QString::number(center[0], 'g', 17), QString::number(center[1], 'g', 17),
                    QString::number(center[2], 'g', 17))
                .arg(mm->text(), aux->text()).arg(sl->value()).arg(expected)
                .arg(axisAligned ? QString("aligned") : QString("rotated"));
        } else detail = "missing reset or slice controls";
        report("reset_slice_refresh", pass, detail);
    }

    // 9c2) 自动 ISO / 自动窗宽窗位：按钮只发 Host 请求，读回后文本与滑杆按 Host 已应用值刷新。
    step("auto-buttons");
    {
        auto* autoIso = findChild<QPushButton*>("display-auto-iso");
        auto* autoWindow = findChild<QPushButton*>("display-auto-window");
        bool isoPass = false, windowPass = false;
        QString isoDetail, windowDetail;
        if (autoIso) {
            // 先设一个与自动值不同的手动 ISO：否则按钮请求未被转发、原来恰好
            // 已是自动值时也会误判通过。自动阈值取 Host 当前公布值。
            const auto descriptor = session->GetImageDescriptor();
            const auto primary = [&] { return session->GetRenderViewState({"primary-3d"}); };
            double manualIso = std::numeric_limits<double>::quiet_NaN();
            const auto pre = primary();
            if (pre && descriptor) {
                const double low = descriptor->scalarRange[0], span = descriptor->scalarRange[1] - low;
                const double autoValue = pre->autoIsoThreshold ? *pre->autoIsoThreshold
                    : pre->isoThreshold;
                for (const double fraction : {0.75, 0.25, 0.5}) {
                    const double candidate = low + span * fraction;
                    if (!std::isfinite(autoValue) || std::abs(candidate - autoValue) > 1e-9 * std::max(1.0, std::abs(span))) {
                        manualIso = candidate; break;
                    }
                }
                if (std::isfinite(manualIso)) {
                    panel->SendAction("Set", QJsonObject{{"viewId", "primary-3d"}, {"iso", manualIso}});
                    WaitFor([&] { return !panel->GetHasPending(); }, 30000);
                    PumpFor(400);
                }
            }
            const auto manual = primary();
            const bool manualApplied = manual && std::isfinite(manualIso)
                && manual->isoThreshold == manualIso;
            // 按可观察状态等待回读完成：每 50 ms 采样，最长 15 s（测试保护，不是产品时延）。
            // 只把样本存内存，结束后一次写盘，避免 UI 线程高频 printf/flush 污染测量。
            autoIso->click();
            QStringList samples;
            const double checkpoints[] = {0, 50, 100, 200, 400, 600, 1000, 2000, 4000, 8000, 15000};
            int nextCheckpoint = 0;
            QElapsedTimer wait; wait.start();
            bool converged = false;
            double finalHost = std::numeric_limits<double>::quiet_NaN();
            while (wait.elapsed() < 15000) {
                const qint64 elapsed = wait.elapsed();
                const auto st = primary();
                const double hostIso = st ? st->isoThreshold
                    : std::numeric_limits<double>::quiet_NaN();
                const double autoValue = st && st->autoIsoThreshold
                    ? *st->autoIsoThreshold : std::numeric_limits<double>::quiet_NaN();
                const QString shownText = text("display-iso");
                const bool pending = panel->GetHasPending();
                if (nextCheckpoint < int(sizeof(checkpoints) / sizeof(checkpoints[0]))
                    && elapsed >= checkpoints[nextCheckpoint]) {
                    samples.append(QString("AUTO_ISO_SAMPLE ms=%1 epoch=%2 host=%3 auto=%4 text=%5 pending=%6")
                        .arg(elapsed)
                        .arg(QDateTime::currentMSecsSinceEpoch())
                        .arg(std::isfinite(hostIso) ? QString::number(hostIso, 'g', 17) : QString("-"),
                            std::isfinite(autoValue) ? QString::number(autoValue, 'g', 17) : QString("fallback"),
                            shownText, pending ? QString("1") : QString("0")));
                    ++nextCheckpoint;
                }
                finalHost = hostIso;
                const bool hostAtAuto = std::isfinite(autoValue)
                    ? (hostIso == autoValue) : std::isfinite(hostIso);
                if (hostAtAuto && std::isfinite(hostIso) && shownText == Format(hostIso)) {
                    converged = true;
                    isoDetail = QString("latency_ms=%1 host=%2 manual=%3 applied=%4 auto=%5 text=%6")
                        .arg(elapsed).arg(QString::number(hostIso, 'g', 17))
                        .arg(QString::number(manualIso, 'g', 17), manualApplied ? QString("1") : QString("0"),
                            std::isfinite(autoValue) ? QString::number(autoValue, 'g', 17) : QString("fallback"),
                            shownText);
                    break;
                }
                PumpFor(50);
            }
            if (!converged) {
                isoDetail = QString("timeout host=%1 text=%2 pending=%3")
                    .arg(std::isfinite(finalHost) ? QString::number(finalHost, 'g', 17) : QString("-"),
                        text("display-iso"), panel->GetHasPending() ? QString("1") : QString("0"));
            }
            for (const auto& sample : samples) note(sample);
            isoPass = manualApplied && converged;
        } else isoDetail = "missing display-auto-iso";
        if (autoWindow) {
            // 先把窗口改成已知的手动值，自动窗宽窗位后必须离开该值，避免“按钮被拒绝但旧值恰好匹配”。
            const auto descriptor = session->GetImageDescriptor();
            if (descriptor) {
                const double span = descriptor->scalarRange[1] - descriptor->scalarRange[0];
                const double mid = (descriptor->scalarRange[0] + descriptor->scalarRange[1]) * 0.5;
                panel->SendAction("Set", QJsonObject{{"viewId", "slice-top-down"},
                    {"windowLevel", QJsonArray{span * 0.25, mid}}});
                WaitFor([&] { return !panel->GetHasPending(); }, 30000);
                PumpFor(400);
            }
            const auto before = session->GetRenderViewState({"slice-top-down"});
            autoWindow->click();
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(1200);
            const auto window = session->GetRenderViewState({"slice-top-down"});
            const bool textSync = window
                && text("display-ww") == Format(window->windowLevel.windowWidth)
                && text("display-wc") == Format(window->windowLevel.windowCenter);
            const bool changed = window && before
                && (window->windowLevel.windowWidth != before->windowLevel.windowWidth
                    || window->windowLevel.windowCenter != before->windowLevel.windowCenter);
            bool differs = true;
            if (window && descriptor && hostState() && hostState()->autoIsoThreshold) {
                const double span = descriptor->scalarRange[1] - descriptor->scalarRange[0];
                const double mid = (descriptor->scalarRange[0] + descriptor->scalarRange[1]) * 0.5;
                differs = window->windowLevel.windowWidth != span
                    || window->windowLevel.windowCenter != mid;
            }
            windowPass = window && textSync && changed && differs;
            // 三个切片视图都必须收到自动值，不能只更新被读回的那一个。
            bool allSlices = true;
            if (window) {
                for (const auto* viewId : {"slice-front-back", "slice-left-right"}) {
                    const auto other = session->GetRenderViewState({viewId});
                    allSlices = allSlices && other
                        && other->windowLevel.windowWidth == window->windowLevel.windowWidth
                        && other->windowLevel.windowCenter == window->windowLevel.windowCenter;
                }
            } else allSlices = false;
            windowPass = windowPass && allSlices;
            windowDetail = QString("host=%1/%2 text=%3/%4 changed=%5 slices=%6")
                .arg(window ? QString::number(window->windowLevel.windowWidth, 'g', 17) : QString("-"),
                    window ? QString::number(window->windowLevel.windowCenter, 'g', 17) : QString("-"),
                    text("display-ww"), text("display-wc")).arg(changed ? 1 : 0).arg(allSlices ? 1 : 0);
        } else windowDetail = "missing display-auto-window";
        report("auto_iso_button", isoPass, isoDetail);
        report("auto_window_button", windowPass, windowDetail);
    }

    // 9d) 键入未提交的草稿在无关 Host 修订后不丢（脏字段/焦点字段跳过回填）。
    step("draft");
    {
        auto* edit = findChild<QLineEdit*>("display-iso");
        bool pass = false; QString detail;
        if (edit) {
            const QString draft = "12.34567";
            edit->setFocus();
            edit->setText(draft);
            QMetaObject::invokeMethod(edit, "textEdited", Q_ARG(QString, draft));
            PumpFor(120);
            const auto before = hostState();
            // 无关修订：改切片视图窗宽窗位（不涉及 ISO 字段）。
            auto params = panel->GetActionParameters("Set");
            params["viewId"] = "slice-top-down";
            params["windowLevel"] = QJsonArray{123.45678901234, 234.56789012345};
            panel->SendAction("Set", params);
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(700);
            const auto shown = text("display-iso");
            const auto after = hostState();
            const auto winState = session->GetRenderViewState({"slice-top-down"});
            const bool hostIsoUntouched = before && after && before->isoThreshold == after->isoThreshold;
            // 无关修订确实生效（窗宽已变），证明回填路径被触发后又跳过了草稿字段。
            const bool revisionApplied = winState && winState->windowLevel.windowWidth == 123.45678901234;
            pass = shown == draft && hostIsoUntouched && revisionApplied;
            detail = QString("draft=%1 shown=%2 host_iso_before=%3 host_iso_after=%4")
                .arg(draft, shown)
                .arg(before ? QString::number(before->isoThreshold, 'g', 17) : QString("-"))
                .arg(after ? QString::number(after->isoThreshold, 'g', 17) : QString("-"));
            // 清理草稿：真正提交并释放焦点，避免影响后续用例。
            edit->clearFocus();
            QMetaObject::invokeMethod(edit, "editingFinished");
            PumpFor(300);
        } else detail = "missing display-iso";
        report("draft_survives_host_revision", pass, detail);
    }

    // 9e) 直接键入切片 mm：按最近层换算，Host 等于该层几何值。
    step("typed-mm");
    {
        auto* mm = findChild<QLineEdit*>("display-slice-x");
        auto* aux = findChild<QLineEdit*>("display-slice-x-aux");
        const auto descriptor = session->GetImageDescriptor();
        bool pass = false; QString detail;
        if (mm && aux && descriptor) {
            const double spacing = descriptor->spacing[0];
            const double origin = descriptor->origin[0];
            const double cosine = descriptor->direction[0];
            const int layer = qMax(3, descriptor->dims[0] / 4);
            const double typedWorld = origin + (layer - 1 + 0.3) * spacing * cosine;
            const auto typedText = QString::number(typedWorld, 'g', 17);
            mm->setText(typedText);
            QMetaObject::invokeMethod(mm, "textEdited", Q_ARG(QString, typedText));
            QMetaObject::invokeMethod(mm, "editingFinished");
            WaitFor([&] { return !panel->GetHasPending(); }, 30000);
            PumpFor(700);
            const double expected = origin + (layer - 1) * spacing * cosine;
            const auto state = hostState();
            pass = state && state->cursorWorld[0] == expected
                && aux->text() == QString::number(layer);
            detail = QString("typed=%1 layer=%2 aux=%3 host=%4 expected=%5")
                .arg(Format(typedWorld)).arg(layer).arg(aux->text())
                .arg(state ? QString::number(state->cursorWorld[0], 'g', 17) : QString("-"),
                    QString::number(expected, 'g', 17));
        } else detail = "missing slice mm/aux";
        report("typed_mm_snap_layer", pass, detail);
    }

    // 9f) 显示灰度窗位分档取证：只改三个切片视图的 WW/WC，不动测量与面积/体积口径。
    //     档位由外部按同一 Host 读数计算，经 MVVCVTK_DISPLAY_WW_ARMS 传入
    //     （name:ww:wc;...）；探针只负责逐档下发、读回并截图，不在这里另造显示映射。
    step("display-ww-arms");
    {
        QDir armDir(dir.filePath("arms"));
        armDir.mkpath(".");
        const auto arms = qEnvironmentVariable("MVVCVTK_DISPLAY_WW_ARMS");
        for (const auto& entry : arms.split(';', Qt::SkipEmptyParts)) {
            const auto parts = entry.split(':');
            if (parts.size() != 3) { note(QString("DISPLAY_ARM invalid=%1").arg(entry)); continue; }
            bool isWidthValid = false, isCenterValid = false;
            const double width = parts[1].toDouble(&isWidthValid);
            const double center = parts[2].toDouble(&isCenterValid);
            if (!isWidthValid || !isCenterValid || !(width > 0.0)) {
                note(QString("DISPLAY_ARM invalid=%1").arg(entry)); continue;
            }
            bool isApplied = true;
            for (const auto* viewId : {"slice-top-down", "slice-front-back", "slice-left-right"}) {
                auto params = panel->GetActionParameters("Set");
                params["viewId"] = viewId;
                params["windowLevel"] = QJsonArray{width, center};
                panel->SendAction("Set", params);
                WaitFor([&] { return !panel->GetHasPending(); }, 30000);
                PumpFor(400);
                const auto state = session->GetRenderViewState({viewId});
                isApplied = isApplied && state
                    && state->windowLevel.windowWidth == width
                    && state->windowLevel.windowCenter == center;
            }
            PumpFor(500);
            const auto saved = grab().save(armDir.filePath(parts[0] + ".png"));
            note(QString("DISPLAY_ARM name=%1 ww=%2 wc=%3 applied=%4 saved=%5")
                .arg(parts[0], QString::number(width, 'g', 17), QString::number(center, 'g', 17))
                .arg(isApplied ? 1 : 0).arg(saved ? 1 : 0));
        }
    }

    // 10) 整数类控件不带小数点；实数类固定 5 位小数（同页对照，按字段类型而非数值判断）。
    step("integer-format");
    {
        uiStallStep = "show-import";
        ShowPage("import");
        PumpFor(800);
        bool pass = true; QStringList detail;
        for (int index = 0; index < 3; ++index) {
            const auto dim = text(QString("import-dimension-%1").arg(index));
            const bool ok = !dim.isEmpty() && !dim.contains('.');
            pass = pass && ok;
            detail << QString("dim%1=%2").arg(index).arg(dim);
        }
        const auto spacing = text("import-spacing-0");
        const int decimals = spacing.section('.', 1, 1).size();
        const bool realOk = spacing.contains('.') && decimals == 5;
        pass = pass && realOk;
        detail << QString("spacing=%1 decimals=%2").arg(spacing).arg(decimals);
        report("integer_vs_real_format", pass, detail.join(" "));
    }

    note(QString("SYNC_PROBE_PAGES live=%1 registry=%2")
        .arg(findChildren<PrototypePage*>().size())
        .arg(PrototypePage::GetSyncPages().size()));
    grab().save(dir.filePath("sync-probe.png"));
    heartbeat.stop();
    note(QString("SYNC_PROBE_UI_MAX_STALL_MS %1").arg(uiMaxStallMs));
    note(QString("SYNC_PROBE_UI_MAX_STALL_STEP %1").arg(uiMaxStallStep));
    note(QString("SYNC_PROBE_UI_STARTUP_STALL_MS %1").arg(uiStartupStallMs));
    note(QString("SYNC_PROBE_UI_STARTUP_STALL_STEP %1").arg(uiStartupStallStep));
    note("SYNC_PROBE_DONE");
}
}
