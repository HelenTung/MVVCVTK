// 后台桌面回归：经工作台正常动作入口运行算法，断言真实浮窗与控件。
#include "TestWindow.h"
#include "Support/VgmaxProgressBar.h"
#include <QCoreApplication>
#include <QDialog>
#include <QEvent>
#include <QJsonDocument>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTest>
#include <QVTKOpenGLNativeWidget.h>
#include <iostream>

namespace Manual {
namespace {
class DialogShows final : public QObject {
public:
    int count = 0;
protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Show) ++count;
        return QObject::eventFilter(watched, event);
    }
};
}

bool TestWindow::RunAlgorithmBusyProbe()
{
    const auto check = [](const char* name, bool passed) {
        std::cout << "ALGO_BUSY " << name << " pass=" << (passed ? 1 : 0) << std::endl;
        return passed;
    };
    const auto wait = [](const auto& predicate) {
        QElapsedTimer clock;
        clock.start();
        while (!predicate() && clock.elapsed() < 30000) QTest::qWait(20);
        return predicate();
    };
    const auto terminal = [&](ModulePanel* panel, std::uint64_t id, const char* expected) {
        const bool done = wait([&] { return panel->GetRecord(id)["isTerminal"].toBool(); });
        const auto record = panel->GetRecord(id);
        return check(expected, done && record["status"].toString() == QLatin1String(expected))
            || (std::cout << QJsonDocument(record).toJson(QJsonDocument::Compact).constData() << std::endl, false);
    };
    const auto dialog = [&] { return findChild<QDialog*>("algoBusyDialog"); };
    const auto hidden = [&] { return !dialog() || !dialog()->isVisible(); };
    const auto cancel = [&] { return dialog()->findChild<QPushButton*>("algoBusyCancel"); };
    const auto showing = [&](const QString& message, bool determinate) {
        auto* popup = dialog();
        const auto* label = popup ? popup->findChild<QLabel*>("algoBusyLabel") : nullptr;
        const auto* progress = popup ? popup->findChild<QProgressBar*>("algoBusyProgress") : nullptr;
        const auto* percent = popup ? popup->findChild<QLabel*>("algoBusyPercent") : nullptr;
        return popup && popup->isVisible() && !popup->isModal()
            && popup->windowModality() == Qt::NonModal && popup->parentWidget() == this
            && popup->testAttribute(Qt::WA_ShowWithoutActivating)
            && label && label->text() == message && progress && progress->minimum() == 0
            && percent && percent->isVisible() == determinate
            && (determinate ? progress->maximum() == 100 && progress->value() >= 0
                            : progress->maximum() == 0);
    };
    const auto running = [&](ModulePanel* panel, std::uint64_t id, const QString& message, bool determinate) {
        // 仅投递本面板的 UI 通知，先验证接纳后的状态，再让 Host owner tick 推进任务。
        QCoreApplication::sendPostedEvents(panel, QEvent::MetaCall);
        return check(message.toUtf8().constData(),
            panel->GetRecord(id)["status"].toString() == "AcceptedPending" && showing(message, determinate));
    };

    auto* surface = GetModule("Surface");
    auto* roi = GetModule("Roi");
    auto* crop = GetModule("Crop");
    auto* view = GetModule("View");
    const auto input = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!check("setup", surface && roi && crop && view && input.has_value())) return false;
    {
        // 0%/无进度一律不定态；>0 才切确定态并显示右侧百分比。直接走真实 UpdateActivity。
        QDialog* synthetic = CreateAlgorithmBusyDialogForTest(this);
        const auto progressBar = [&] {
            return synthetic ? synthetic->findChild<QProgressBar*>("algoBusyProgress") : nullptr;
        };
        const auto percentLabel = [&] {
            return synthetic ? synthetic->findChild<QLabel*>("algoBusyPercent") : nullptr;
        };
        const auto cancelButton = [&] {
            return synthetic ? synthetic->findChild<QPushButton*>("algoBusyCancel") : nullptr;
        };
        const auto heading = [&] {
            return synthetic ? synthetic->findChild<QLabel*>("algoBusyHeading") : nullptr;
        };
        const auto statusDot = [&] {
            return synthetic ? synthetic->findChild<QLabel*>("algoBusyStatusDot") : nullptr;
        };
        if (synthetic) synthetic->show();
        QCoreApplication::processEvents();
        // Stage-15.3：进度条必须是平滑往复的 VgmaxProgressBar，标题行与状态点同帧可见。
        const bool vgmaxBar = dynamic_cast<VgmaxProgressBar*>(progressBar()) != nullptr;
        const bool header = heading() && heading()->text() == QStringLiteral("后台任务运行中")
            && statusDot() && statusDot()->isVisible() && statusDot()->size() == QSize(8, 8);
        const bool zero = synthetic && progressBar() && percentLabel() && cancelButton()
            && ConfigureAlgorithmBusyDialogForTest(synthetic, QStringLiteral("探针同步状态"), 0.0, true)
            && progressBar()->maximum() == 0 && !percentLabel()->isVisible()
            && cancelButton()->isVisible() && cancelButton()->isEnabled();
        const bool middle = synthetic && progressBar() && percentLabel() && cancelButton()
            && ConfigureAlgorithmBusyDialogForTest(synthetic, QStringLiteral("探针同步状态"), 0.62, false)
            && progressBar()->maximum() == 100 && progressBar()->value() == 62
            && percentLabel()->isVisible() && percentLabel()->text() == QStringLiteral("62%")
            && !cancelButton()->isVisible();
        const bool missing = synthetic && progressBar() && percentLabel()
            && ConfigureAlgorithmBusyDialogForTest(synthetic, QStringLiteral("探针同步状态"),
                std::nullopt, false)
            && progressBar()->maximum() == 0 && !percentLabel()->isVisible();
        if (synthetic) { synthetic->hide(); delete synthetic; }
        if (!check("vgmax-progress-bar", vgmaxBar) || !check("header-contract", header)
            || !check("progress-zero-runs-indeterminate", zero)
            || !check("progress-positive-runs-determinate", middle)
            || !check("progress-missing-runs-indeterminate", missing)) return false;
    }
    QString switchError;
    const auto* idleRuntime = CreateRuntime("algorithm-probe-idle", &switchError);
    if (!check("create-idle-session", idleRuntime != nullptr)) {
        std::cout << switchError.toStdString() << std::endl;
        return false;
    }

    auto surfaceParams = surface->GetActionParameters("GlobalAutomatic");
    const QString surfaceMessage = QStringLiteral("表面测定正在测定中…");
    const auto firstSurface = surface->SendAction("GlobalAutomatic", surfaceParams);
    if (!running(surface, firstSurface, surfaceMessage, false)
        || !terminal(surface, firstSurface, "Succeeded") || !check("surface-hidden-after-success", hidden())) return false;

    DialogShows shows;
    dialog()->installEventFilter(&shows);
    auto badSurface = surfaceParams;
    badSurface["initialIsoValue"] = "invalid";
    const auto bad = surface->SendAction("GlobalAutomatic", badSurface);
    if (!terminal(surface, bad, "InvalidInput") || !check("invalid-surface-no-popup", shows.count == 0 && hidden())) return false;
    const auto slice = surface->SendAction("SetSliceVisible", {{"isVisible", false}});
    if (!terminal(surface, slice, "Succeeded")
        || !check("slice-visibility-no-popup", shows.count == 0 && hidden())) return false;

    NavigateTo("Roi");
    auto threshold = roi->GetActionParameters("Threshold");
    const auto range = input->scalarRange;
    threshold["grayRange"] = QJsonArray{(range[0] + range[1]) / 2., range[1]};
    const QString thresholdMessage = QStringLiteral("阈值分割正在分割中…");
    const auto thresholdId = roi->SendAction("Threshold", threshold);
    if (!running(roi, thresholdId, thresholdMessage, false)
        || !terminal(roi, thresholdId, "PreviewReady") || !check("roi-hidden-after-preview", hidden())) return false;

    auto* roiPage = GetPageWidget("roi");
    auto* operationTab = roiPage ? roiPage->findChild<QAbstractButton*>("roi-task-operation") : nullptr;
    auto* intermediate = roiPage ? roiPage->findChild<QAbstractButton*>("roi-tier-intermediate") : nullptr;
    auto* growMode = roiPage ? roiPage->findChild<QAbstractButton*>("roi-mode-grow-Static") : nullptr;
    auto* pickSeed = roiPage ? roiPage->findChild<QAbstractButton*>("roi-grow-seeds-pick") : nullptr;
    if (!operationTab || !intermediate || !growMode || !pickSeed) return false;
    if (!operationTab->isChecked()) operationTab->click();
    if (!intermediate->isChecked()) intermediate->click();
    growMode->click();

    // Host supplies the picked coordinate. The Grow form owns submission of the
    // new preview, including after CancelOperation restores the previous draft.
    const auto armSeed = [&] {
        const auto boundary = GetRecords().GetRecords()["records"].toArray().size();
        pickSeed->click();
        std::uint64_t pickId = 0;
        const bool recorded = wait([&] {
            const auto records = GetRecords().GetRecords()["records"].toArray();
            for (int i = boundary; i < records.size(); ++i) {
                const auto record = records[i].toObject();
                if (record["module"] == "Roi" && record["action"] == "PickSeed")
                    pickId = record["operationId"].toString().toULongLong();
            }
            return pickId != 0;
        });
        return recorded && terminal(roi, pickId, "PreviewReady");
    };
    auto* sliceView = GetRuntime().views.at(1).widget;
    const auto pickPreview = [&] {
        QTest::mouseClick(sliceView, Qt::LeftButton, Qt::NoModifier, sliceView->rect().center(), 0);
        SyncRoiDraftForm();
        QCoreApplication::sendPostedEvents(roi, QEvent::MetaCall);
        return roi->getRunningRoiAction() == "Grow";
    };
    const QString growMessage = QStringLiteral("区域生长正在分割中…");
    if (!armSeed() || !check("seed-arm-no-popup", hidden())) return false;
    const int beforeSeed = shows.count;
    if (!check("seed-preview-started", pickPreview())) return false;
    if (!check("seed-preview-popup", shows.count == beforeSeed + 1 && showing(growMessage, false))
        || !check("seed-preview-hidden", wait(hidden))) return false;

    auto dilate = roi->GetActionParameters("Dilate");
    const QString dilateMessage = QStringLiteral("区域膨胀正在计算中…");
    const auto superseding = roi->SendAction("Dilate", dilate);
    if (!running(roi, superseding, dilateMessage, false)) return false;
    const auto cancelOperation = roi->SendAction("CancelOperation", {});
    if (!terminal(roi, cancelOperation, "Succeeded") || !terminal(roi, superseding, "Cancelled")
        || !check("d2-cancel-restores-idle-preview", hidden())) return false;

    const int beforeRestoredSeed = shows.count;
    if (!armSeed()
        || !check("d2-restored-seed-arm-no-popup", hidden() && shows.count == beforeRestoredSeed
            && roi->getRunningRoiAction().isEmpty())) return false;
    if (!check("d2-restored-seed-grow-popup", pickPreview()
            && shows.count == beforeRestoredSeed + 1 && showing(growMessage, false))
        || !check("d2-restored-seed-hidden", wait(hidden))) return false;

    const auto dilateId = roi->SendAction("Dilate", dilate);
    if (!running(roi, dilateId, QStringLiteral("区域膨胀正在计算中…"), false)) return false;
    auto* footer = roiPage ? roiPage->findChild<QPushButton*>("roi-cancel") : nullptr;
    if (!check("roi-footer-available-with-popup", footer && footer->isVisible() && footer->isEnabled())) return false;
    QTest::mouseClick(footer, Qt::LeftButton, Qt::NoModifier, {}, 0);
    if (!terminal(roi, dilateId, "Cancelled") || !check("roi-hidden-after-footer-cancel", hidden())) return false;

#if defined(MANUAL_WALL)
    auto* part = GetModule("Part");
    auto* wall = GetModule("Wall");
    if (!check("d1-wall-fixture-modules", part && wall)) return false;
    const auto labels = part->SendAction("Start", part->GetActionParameters("Start"));
    if (!terminal(part, labels, "Succeeded")) return false;
    auto wallStart = wall->GetActionParameters("Start");
    wallStart["directionCount"] = 1;
    const auto wallResult = wall->SendAction("Start", wallStart);
    if (!terminal(wall, wallResult, "Succeeded")) return false;

    auto evaluation = wall->GetActionParameters("SetEvaluation");
    evaluation["histogramBins"] = 16;
    const auto evaluationId = wall->SendAction("SetEvaluation", evaluation);
    const auto requestId = wall->GetRecord(evaluationId)["admission"].toObject()["requestId"].toString();
    if (!running(wall, evaluationId, QStringLiteral("壁厚分析正在计算中…"), false)
        || !check("d1-evaluation-popup-cancel-enabled", requestId.toULongLong() > 0 && cancel() && cancel()->isEnabled()))
        return false;
    const auto cancelId = std::uint64_t(GetRecords().GetRecords()["records"].toArray().size()) + 1;
    QTest::mouseClick(cancel(), Qt::LeftButton, Qt::NoModifier, {}, 0);
    const auto cancelRecord = wall->GetRecord(cancelId);
    if (!check("d1-evaluation-cancel-target", cancelRecord["module"] == "Wall" && cancelRecord["action"] == "Cancel"
            && cancelRecord["parameters"].toObject()["targetRequestId"].toString() == requestId)
        || !terminal(wall, cancelId, "Succeeded")
        || !terminal(wall, evaluationId, "Cancelled")
        || !check("d1-evaluation-hidden-after-cancel", hidden())) return false;

    const auto previous = wall->SendAction("SetEvaluation", evaluation);
    if (!running(wall, previous, QStringLiteral("壁厚分析正在计算中…"), false)) return false;
    auto* held = cancel();
    if (!check("stale-cancel-press-present", held && held->isEnabled())) return false;
    const auto previousRequest = wall->GetRecord(previous)["admission"].toObject()["requestId"].toString();
    QTest::mousePress(held, Qt::LeftButton);
    const auto externalCancel = wall->SendAction("Cancel", {{"targetRequestId", previousRequest}});
    if (!terminal(wall, externalCancel, "Succeeded") || !terminal(wall, previous, "Cancelled")) return false;

    const auto next = wall->SendAction("SetEvaluation", evaluation);
    if (!running(wall, next, QStringLiteral("壁厚分析正在计算中…"), false)) return false;
    const auto recordCount = GetRecords().GetRecords()["records"].toArray().size();
    QMetaObject::invokeMethod(held, "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    if (!check("stale-cancel-release-rejected", GetRecords().GetRecords()["records"].toArray().size() == recordCount))
        return false;
    held->setDown(false);
    QTest::mouseClick(held, Qt::LeftButton);
    if (!terminal(wall, next, "Cancelled")) return false;
#else
    std::cout << "ALGO_BUSY_SKIP D-1 WallThickness disabled" << std::endl;
#endif

    // 正式表面完成后工作台默认隐藏灰度等值面；裁切预览要求恢复三维输入内容。
    const auto showContent = view->SendAction("SetContentVisible", {{"isVisible", true}});
    if (!terminal(view, showContent, "Succeeded")) return false;
    const int beforeCrop = shows.count;
    NavigateTo("Crop");
    // 切页会自动 Start；等待真实预热完成，避免第二次 Start 抢占裁切文档。
    if (!check("crop-started", wait([&] {
            crop->Observe(false);
            const auto state = crop->GetObservedState();
            return state["isActive"].toBool() && !state["isBusy"].toBool();
        }))) return false;
    auto append = crop->GetActionParameters("AppendExact");
    // 裁切矩阵位于输入 RAS 空间，裁切框沿体素轴覆盖每轴中央一半。
    QJsonArray matrix;
    for (int row = 0; row < 3; ++row) {
        double center = input->origin[row];
        for (int axis = 0; axis < 3; ++axis) {
            const double step = input->direction[3 * row + axis] * input->spacing[axis];
            const double first = input->extent[2 * axis];
            const double last = input->extent[2 * axis + 1];
            center += step * (first + last) / 2.;
            matrix.append(step * (last - first) / 4.);
        }
        matrix.append(center);
    }
    for (const int value : {0, 0, 0, 1}) matrix.append(value);
    append["matrix"] = matrix;
    const auto preview = crop->SendAction("AppendExact", append);
    if (!terminal(crop, preview, "Succeeded") || !check("crop-draft-no-popup", shows.count == beforeCrop && hidden())) return false;
    if (!check("crop-preview-rendered", wait([&] {
            crop->Observe(false);
            const auto state = crop->GetObservedState();
            return state["hasCurrentPreview"].toBool()
                && state["disabled"].toObject()["FinishEditing"].toString().isEmpty();
        }))) return false;
    if (!terminal(crop, crop->SendAction("FinishEditing", {}), "PreviewConfirmed")) return false;
    const auto build = crop->SendAction("BuildResult", crop->GetActionParameters("BuildResult"));
    if (!running(crop, build, QStringLiteral("正交裁切正在计算中…"), false)
        || !check("crop-cancel-disabled",
            cancel() && !cancel()->isVisible() && !cancel()->isEnabled())
        || !terminal(crop, build, "Published") || !check("crop-hidden-after-publication", hidden())) return false;

    NavigateTo("Surface");
    const auto stopSurface = surface->SendAction("GlobalAutomatic", surfaceParams);
    if (!running(surface, stopSurface, surfaceMessage, false)
        || !check("surface-popup-cancel-enabled", cancel() && cancel()->isEnabled())) return false;
    QTest::mouseClick(cancel(), Qt::LeftButton, Qt::NoModifier, {}, 0);
    if (!terminal(surface, stopSurface, "Cancelled") || !check("surface-hidden-after-popup-cancel", hidden())) return false;

    const auto parked = surface->SendAction("GlobalAutomatic", surfaceParams);
    if (!running(surface, parked, surfaceMessage, false)
        || !check("idle-session-hides-popup", ActivateRuntime("algorithm-probe-idle", &switchError) && hidden())
        || !check("restore-original-session", ActivateRuntime("default", &switchError))
        || !terminal(surface, parked, "Succeeded") || !check("restored-session-settles-popup", hidden())) return false;

    const auto closing = surface->SendAction("GlobalAutomatic", surfaceParams);
    if (!running(surface, closing, surfaceMessage, false)) return false;
    close();
    if (!check("phased-close-hides-popup", IsShutdownRequested() && hidden())) return false;
    return check("phased-close-stops-both-sessions", wait([&] {
        return IsShutdownSettled() && GetShutdownExitCode() == 0
            && !GetSession() && !idleRuntime->runtime.GetSession() && hidden();
    }));
}
}
