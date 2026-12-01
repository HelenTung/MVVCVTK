// 测试用途：Stage-15.3 Lane E 自动化：进度/加载/属性/报告 VGMAX 美化与截图验收状态。
#include "Stage15_3VgmaxTests.h"
#include "App/TestWindow.h"
#include "Support/SurfaceProperties.h"
#include "Support/VgmaxProgressBar.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFrame>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTableView>
#include <QThread>
#include <QTreeWidget>
#include <cstdint>
#include <iostream>
#include <optional>

namespace Manual {
namespace {
void Check(Stage15_3Result& result, bool condition, const QString& name)
{
    ++result.checked;
    if (!condition) ++result.failed;
    std::cout << "STAGE15_3 " << (condition ? "PASS" : "FAIL") << " " << name.toStdString() << '\n';
}
// 只派发布局请求，不跑通用事件循环：避免在 Lane 执行中重入 Stage15.3 轮询定时器。
void FlushLayouts()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
}
bool SaveShot(QWidget* widget, const QString& workDir, const QString& name)
{
    if (!widget || widget->size().isEmpty()) return false;
    QDir().mkpath(workDir);
    FlushLayouts();
    return widget->grab().save(QDir(workDir).filePath(name));
}
bool Animates(QWidget* widget)
{
    if (!widget) return false;
    FlushLayouts();
    const auto first = widget->grab().toImage();
    // VgmaxProgressBar 按 elapsed 时钟绘制；阻塞 180ms 即可得到不同相位，无需泵事件。
    QThread::msleep(180);
    const auto second = widget->grab().toImage();
    return !first.isNull() && !second.isNull() && first != second;
}
QWidget* FindStatePreview(TestWindow& window, const QString& state)
{
    for (auto* widget : window.GetOverlayWidgets())
        if (widget && widget->property("vgmaxExtensionState").toString() == state)
            return widget;
    return nullptr;
}
void DeletePreview(QWidget* widget)
{
    if (!widget) return;
    widget->hide();
    delete widget;
}
QJsonObject ReadySummary()
{
    QJsonObject summary;
    summary["purpose"] = 2;
    summary["isCurrentInput"] = true;
    summary["method"] = 7;
    summary["objectCount"] = 2;
    summary["points"] = 2048;
    summary["acceptedPoints"] = 2000;
    summary["isDisplayComplete"] = true;
    summary["hasDisplayFailure"] = false;
    summary["displayLoadedBatches"] = "4";
    summary["displayRequestedBatches"] = "4";
    QJsonArray objects;
    objects.append(QJsonObject{{"objectIndex", 1}, {"closed", true}, {"manifold", true},
        {"truncated", false}, {"orientationValid", true}, {"pointCount", 1024},
        {"triangleCount", 2048}, {"area", 120.5}, {"areaValidity", 0},
        {"volume", 42.25}, {"volumeValidity", 0}, {"volumeMethod", 1}});
    objects.append(QJsonObject{{"objectIndex", 2}, {"closed", false}, {"manifold", true},
        {"truncated", false}, {"orientationValid", true}, {"pointCount", 1024},
        {"triangleCount", 2048}, {"area", 98.0}, {"areaValidity", 0},
        {"volume", 0.0}, {"volumeValidity", 1}, {"volumeMethod", 0}});
    summary["objects"] = objects;
    summary["nextObjectOffset"] = 2;
    summary["objectsComplete"] = true;
    return summary;
}
}

int RunStage15_3LaneETests(TestWindow& window, const QString& workDir, Stage15_3Result& result)
{
    QDir().mkpath(workDir);
    const int before = result.failed;
    // ---- AlgorithmBusyDialog：VGMAX 暗黑卡片 + 8px 平滑往复进度条 ----
    {
        QDialog* busy = TestWindow::CreateAlgorithmBusyDialogForTest(&window);
        Check(result, busy != nullptr, QStringLiteral("busy-created"));
        if (busy) {
            auto* bar = busy->findChild<QProgressBar*>(QStringLiteral("algoBusyProgress"));
            auto* heading = busy->findChild<QLabel*>(QStringLiteral("algoBusyHeading"));
            auto* dot = busy->findChild<QLabel*>(QStringLiteral("algoBusyStatusDot"));
            auto* divider = busy->findChild<QFrame*>(QStringLiteral("algoBusyDivider"));
            auto* label = busy->findChild<QLabel*>(QStringLiteral("algoBusyLabel"));
            auto* percent = busy->findChild<QLabel*>(QStringLiteral("algoBusyPercent"));
            auto* cancel = busy->findChild<QPushButton*>(QStringLiteral("algoBusyCancel"));
            Check(result, dynamic_cast<VgmaxProgressBar*>(bar) != nullptr,
                QStringLiteral("busy-progress-is-vgmax"));
            Check(result, bar && bar->objectName() == QStringLiteral("algoBusyProgress")
                    && bar->minimumHeight() == 8 && bar->maximumHeight() == 8,
                QStringLiteral("busy-progress-eight-pixels"));
            Check(result, heading && heading->text() == QStringLiteral("后台任务运行中")
                    && dot && divider,
                QStringLiteral("busy-header-present"));
            Check(result, label && label->wordWrap(), QStringLiteral("busy-label-wraps"));
            Check(result, busy->minimumWidth() >= 380 && busy->maximumWidth() <= 420,
                QStringLiteral("busy-width-380-420"));
            Check(result, !busy->isModal() && busy->windowModality() == Qt::NonModal
                    && busy->parentWidget() == &window,
                QStringLiteral("busy-nonmodal"));
            QElapsedTimer showClock;
            showClock.start();
            busy->show();
            const auto showMs = showClock.elapsed();
            FlushLayouts();
            Check(result, busy->isVisible() && showMs < 1000,
                QStringLiteral("busy-show-nonblocking"));
            Check(result, busy->width() >= 380 && busy->width() <= 420 && busy->height() > 30,
                QStringLiteral("busy-shown-geometry"));
            Check(result, dot && dot->isVisible() && dot->size() == QSize(8, 8),
                QStringLiteral("busy-status-dot-visible"));
            Check(result, TestWindow::ConfigureAlgorithmBusyDialogForTest(busy,
                    QStringLiteral("表面测定正在测定中…"), std::nullopt, false)
                    && bar && bar->minimum() == 0 && bar->maximum() == 0
                    && percent && !percent->isVisible() && cancel && !cancel->isVisible(),
                QStringLiteral("busy-indeterminate-contract"));
            Check(result, Animates(busy), QStringLiteral("busy-indeterminate-animates"));
            Check(result, SaveShot(busy, workDir, QStringLiteral("stage15-3-laneE-busy-indeterminate.png")),
                QStringLiteral("busy-shot-indeterminate"));
            Check(result, TestWindow::ConfigureAlgorithmBusyDialogForTest(busy,
                    QStringLiteral("区域膨胀正在计算中…"), 0.0, true)
                    && cancel && cancel->isVisible() && cancel->isEnabled()
                    && percent && !percent->isVisible(),
                QStringLiteral("busy-cancel-contract"));
            Check(result, SaveShot(busy, workDir, QStringLiteral("stage15-3-laneE-busy-cancel.png")),
                QStringLiteral("busy-shot-cancel"));
            Check(result, TestWindow::ConfigureAlgorithmBusyDialogForTest(busy,
                    QStringLiteral("区域膨胀正在计算中…"), 0.62, true)
                    && bar && bar->maximum() == 100 && bar->value() == 62
                    && percent && percent->isVisible() && percent->text() == QStringLiteral("62%"),
                QStringLiteral("busy-determinate-contract"));
            Check(result, SaveShot(busy, workDir, QStringLiteral("stage15-3-laneE-busy-determinate.png")),
                QStringLiteral("busy-shot-determinate"));
            busy->hide();
            delete busy;
        }
    }
    // ---- LoadStageDialog：WindowModal 合同保留，进度条同样平滑往复 ----
    {
        QDialog* load = TestWindow::CreateLoadStageDialogForTest(&window);
        Check(result, load != nullptr, QStringLiteral("load-created"));
        if (load) {
            auto* bar = load->findChild<QProgressBar*>(QStringLiteral("loadStageBar"));
            auto* heading = load->findChild<QLabel*>(QStringLiteral("loadStageHeading"));
            auto* dot = load->findChild<QLabel*>(QStringLiteral("loadStageStatusDot"));
            auto* divider = load->findChild<QFrame*>(QStringLiteral("loadStageDivider"));
            auto* label = load->findChild<QLabel*>(QStringLiteral("loadStageLabel"));
            Check(result, dynamic_cast<VgmaxProgressBar*>(bar) != nullptr,
                QStringLiteral("load-progress-is-vgmax"));
            Check(result, bar && bar->objectName() == QStringLiteral("loadStageBar")
                    && bar->minimumHeight() == 8 && bar->maximumHeight() == 8,
                QStringLiteral("load-progress-eight-pixels"));
            Check(result, heading && heading->text() == QStringLiteral("正在读取体数据")
                    && dot && divider && label && label->wordWrap(),
                QStringLiteral("load-header-present"));
            Check(result, load->minimumWidth() >= 380 && load->maximumWidth() <= 420,
                QStringLiteral("load-width-380-420"));
            Check(result, load->windowModality() == Qt::WindowModal,
                QStringLiteral("load-window-modal-contract"));
            QElapsedTimer showClock;
            showClock.start();
            load->show();
            const auto showMs = showClock.elapsed();
            FlushLayouts();
            Check(result, load->isVisible() && showMs < 1000,
                QStringLiteral("load-show-nonblocking"));
            Check(result, load->width() >= 380 && load->width() <= 420 && load->height() > 30,
                QStringLiteral("load-shown-geometry"));
            Check(result, bar && bar->minimum() == 0 && bar->maximum() == 0,
                QStringLiteral("load-indeterminate-range"));
            Check(result, Animates(load), QStringLiteral("load-indeterminate-animates"));
            Check(result, SaveShot(load, workDir, QStringLiteral("stage15-3-laneE-load-stage.png")),
                QStringLiteral("load-shot"));
            load->hide();
            delete load;
        }
    }
    // ---- SurfacePropertiesDialog：暗黑卡片、状态胶囊与分页 ----
    {
        auto* props = new SurfacePropertiesDialog(&window);
        props->setAttribute(Qt::WA_DeleteOnClose, false);
        const auto summary = ReadySummary();
        props->ShowProperties([summary](std::uint64_t, std::size_t) { return summary; });
        FlushLayouts();
        auto* tree = props->findChild<QTreeWidget*>(QStringLiteral("surfacePropertySummary"));
        auto* objects = props->findChild<QTreeWidget*>(QStringLiteral("surfacePropertyObjects"));
        auto* pill = props->findChild<QLabel*>(QStringLiteral("surfacePropertiesDisplayStatus"));
        Check(result, props->objectName() == QStringLiteral("surfaceProperties") && tree && objects,
            QStringLiteral("surface-props-object-names"));
        Check(result, pill && pill->text() == QStringLiteral("完整显示就绪")
                && pill->property("displayState").toString() == QStringLiteral("ready"),
            QStringLiteral("surface-props-status-pill-ready"));
        Check(result, props->styleSheet().contains(QStringLiteral("surfacePropertiesDisplayStatus"))
                && props->styleSheet().contains(QStringLiteral("QTreeWidget#surfacePropertySummary")),
            QStringLiteral("surface-props-dark-stylesheet"));
        Check(result, !props->isModal() && props->windowModality() == Qt::NonModal,
            QStringLiteral("surface-props-nonmodal"));
        Check(result, tree && tree->topLevelItemCount() > 0 && objects && objects->topLevelItemCount() == 2,
            QStringLiteral("surface-props-populated"));
        Check(result, SaveShot(props, workDir, QStringLiteral("stage15-3-laneE-surface-properties.png")),
            QStringLiteral("surface-props-shot"));
        auto loading = ReadySummary();
        loading["isDisplayComplete"] = false;
        loading["displayLoadedBatches"] = "2";
        loading["displayRequestedBatches"] = "4";
        props->ShowProperties([loading](std::uint64_t, std::size_t) { return loading; });
        Check(result, pill && pill->text() == QStringLiteral("分批载入中（2/4）")
                && pill->property("displayState").toString() == QStringLiteral("loading"),
            QStringLiteral("surface-props-status-pill-loading"));
        auto failed = ReadySummary();
        failed["isDisplayComplete"] = false;
        failed["hasDisplayFailure"] = true;
        props->ShowProperties([failed](std::uint64_t, std::size_t) { return failed; });
        Check(result, pill && pill->text() == QStringLiteral("显示载入失败")
                && pill->property("displayState").toString() == QStringLiteral("error"),
            QStringLiteral("surface-props-status-pill-error"));
        props->hide();
        delete props;
    }
    // ---- ResultReport：既有 objectName/语义不变，暗色卡片与 1px 分割线 ----
    {
        auto* report = window.findChild<QWidget*>(QStringLiteral("resultReport"));
        auto* reportWindow = window.findChild<QDialog*>(QStringLiteral("reportWindow"));
        if (reportWindow) reportWindow->show();
        FlushLayouts();
        Check(result, report && !report->styleSheet().isEmpty(),
            QStringLiteral("result-report-styled"));
        Check(result, report && report->findChild<QTableView*>(QStringLiteral("reportTable"))
                && report->findChild<QTreeWidget*>(QStringLiteral("reportList"))
                && report->findChild<QLabel*>(QStringLiteral("reportTaskStatus"))
                && report->findChild<QProgressBar*>(QStringLiteral("reportExportProgress")),
            QStringLiteral("result-report-contract"));
        Check(result, report && !report->property("reportTaskBusy").toBool()
                && report->findChild<QFrame*>(QStringLiteral("resultReportDivider")),
            QStringLiteral("result-report-idle-divider"));
        Check(result, SaveShot(report, workDir, QStringLiteral("stage15-3-laneE-result-report.png")),
            QStringLiteral("result-report-shot"));
        if (reportWindow) reportWindow->hide();
    }
    // ---- 截图扩展状态：真实弹窗类、非阻塞、可实拍 ----
    {
        QElapsedTimer stateClock;
        stateClock.start();
        const bool busyAccepted = window.ApplyState(QStringLiteral("vgmax-busy-indeterminate"));
        Check(result, busyAccepted && stateClock.elapsed() < 1000,
            QStringLiteral("state-busy-indeterminate-nonblocking"));
        auto* busy = FindStatePreview(window, QStringLiteral("vgmax-busy-indeterminate"));
        Check(result, busy && busy->isVisible()
                && busy->objectName() == QStringLiteral("algoBusyDialog")
                && dynamic_cast<VgmaxProgressBar*>(busy->findChild<QProgressBar*>(
                    QStringLiteral("algoBusyProgress"))) != nullptr,
            QStringLiteral("state-busy-indeterminate-dialog"));
        Check(result, QApplication::activeModalWidget() == nullptr,
            QStringLiteral("state-busy-no-active-modal"));
        Check(result, SaveShot(busy, workDir, QStringLiteral("stage15-3-laneE-state-busy-indeterminate.png")),
            QStringLiteral("state-busy-shot"));
        stateClock.restart();
        const bool cancelAccepted = window.ApplyState(QStringLiteral("vgmax-busy-cancel"));
        Check(result, cancelAccepted && stateClock.elapsed() < 1000,
            QStringLiteral("state-busy-cancel-nonblocking"));
        auto* cancelButton = busy ? busy->findChild<QPushButton*>(QStringLiteral("algoBusyCancel")) : nullptr;
        Check(result, cancelButton && cancelButton->isVisible() && cancelButton->isEnabled(),
            QStringLiteral("state-busy-cancel-button"));
        Check(result, SaveShot(busy, workDir, QStringLiteral("stage15-3-laneE-state-busy-cancel.png")),
            QStringLiteral("state-busy-cancel-shot"));
        DeletePreview(busy);

        stateClock.restart();
        const bool loadAccepted = window.ApplyState(QStringLiteral("vgmax-load-stage"));
        Check(result, loadAccepted && stateClock.elapsed() < 1000,
            QStringLiteral("state-load-stage-nonblocking"));
        auto* load = FindStatePreview(window, QStringLiteral("vgmax-load-stage"));
        Check(result, load && load->isVisible()
                && dynamic_cast<VgmaxProgressBar*>(load->findChild<QProgressBar*>(
                    QStringLiteral("loadStageBar"))) != nullptr
                && load->windowModality() == Qt::WindowModal,
            QStringLiteral("state-load-stage-dialog"));
        Check(result, SaveShot(load, workDir, QStringLiteral("stage15-3-laneE-state-load-stage.png")),
            QStringLiteral("state-load-stage-shot"));
        DeletePreview(load);

        stateClock.restart();
        const bool propsAccepted = window.ApplyState(QStringLiteral("vgmax-surface-props"));
        Check(result, propsAccepted && stateClock.elapsed() < 1000,
            QStringLiteral("state-surface-props-nonblocking"));
        auto* props = FindStatePreview(window, QStringLiteral("vgmax-surface-props"));
        Check(result, props && props->isVisible()
                && props->objectName() == QStringLiteral("surfaceProperties")
                && props->findChild<QTreeWidget*>(QStringLiteral("surfacePropertySummary")),
            QStringLiteral("state-surface-props-dialog"));
        Check(result, QApplication::activeModalWidget() == nullptr,
            QStringLiteral("state-surface-props-no-active-modal"));
        Check(result, SaveShot(props, workDir, QStringLiteral("stage15-3-laneE-state-surface-properties.png")),
            QStringLiteral("state-surface-props-shot"));
        DeletePreview(props);

        stateClock.restart();
        const bool boxAccepted = window.ApplyState(QStringLiteral("vgmax-messagebox-dark"));
        Check(result, boxAccepted && stateClock.elapsed() < 1000,
            QStringLiteral("state-messagebox-nonblocking"));
        auto* box = FindStatePreview(window, QStringLiteral("vgmax-messagebox-dark"));
        auto* messageBox = dynamic_cast<QMessageBox*>(box);
        Check(result, messageBox && messageBox->isVisible() && !messageBox->isModal()
                && messageBox->windowModality() == Qt::NonModal,
            QStringLiteral("state-messagebox-dark-nonmodal"));
        Check(result, QApplication::activeModalWidget() == nullptr,
            QStringLiteral("state-messagebox-no-active-modal"));
        Check(result, SaveShot(box, workDir, QStringLiteral("stage15-3-laneE-state-messagebox-dark.png")),
            QStringLiteral("state-messagebox-shot"));
        DeletePreview(box);
    }
    return result.failed - before;
}
}
