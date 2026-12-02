// 测试用途：Stage-15.4 Wave 1 定向验收：导入去页、D5 切档/离页安全取消与空工程显示页。
#include "App/TestWindow.h"
#include "App/ImportDialog.h"
#include "App/PrototypePages.h"
#include "Support/PrototypePage.h"
#include <QAbstractButton>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>
#include <algorithm>
#include <functional>
#include <iostream>

namespace Manual {
namespace {
bool PumpUntil(const std::function<bool()>& condition, int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (condition()) return true;
        QThread::msleep(50);
    }
    return condition();
}

bool WriteRaw(const QString& path, int side)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray block = QByteArray(side * side * 4, '\0');
    for (int z = 0; z < side; ++z)
        if (file.write(block) != block.size()) return false;
    return true;
}

int Fail(const QString& reason)
{
    std::cerr << "STAGE15_4_WAVE1 FAIL " << reason.toStdString() << '\n';
    return 1;
}
}

int CheckStage15_4Wave1(TestWindow& window)
{
    if (!PumpUntil([&] { return window.GetIsReady(); }, 180000))
        return Fail(QStringLiteral("workbench not ready"));
    // 1) 空工程：右栏停在显示页；导入页只作为隐藏模型，不在页面栈/顶栏。
    window.ShowPage(QStringLiteral("display"));
    if (!PumpUntil([&] {
            auto* display = window.GetPageWidgetForTest(QStringLiteral("display"));
            auto* import = window.GetPageWidgetForTest(QStringLiteral("import"));
            auto* legacy = window.findChild<QToolButton*>(QStringLiteral("mode-Data"));
            auto* view = window.findChild<QToolButton*>(QStringLiteral("mode-View"));
            return display && display->isVisible() && import && !import->isVisible()
                && legacy && !legacy->isVisible() && view && view->isVisible();
        }, 30000))
        return Fail(QStringLiteral("empty startup did not land on display without import page"));

    // 2) ImportDialog 提交后仍停在显示页；数据真正激活。
    if (auto* guide = window.findChild<QPushButton*>(QStringLiteral("open-data-guide"));
        guide && !guide->isVisible()) {
        // 已有数据时引导卡隐藏是预期；空工程首轮应可见。
    }
    window.OpenImportDialog();
    auto* dialog = window.findChild<ImportDialog*>(QStringLiteral("vgmaxImportDialog"));
    if (!dialog || !dialog->isVisible()) return Fail(QStringLiteral("ImportDialog not visible"));
    QTemporaryDir fixtureDir;
    if (!fixtureDir.isValid()) return Fail(QStringLiteral("fixture dir invalid"));
    const auto raw = QDir(fixtureDir.path()).filePath(QStringLiteral("stage15-4-wave1-32x32x32.raw"));
    if (!WriteRaw(raw, 32)) return Fail(QStringLiteral("fixture write failed"));
    dialog->SetModeForTest(QStringLiteral("RawFile"));
    dialog->SetTypeForTest(QStringLiteral("Float32"));
    dialog->SetPathForTest(raw);
    if (!dialog->GetSubmitEnabledForTest()) return Fail(QStringLiteral("import dialog did not validate fixture"));
    dialog->SubmitForTest();
    if (!PumpUntil([&] { return window.HasActiveData(); }, 180000))
        return Fail(QStringLiteral("import did not activate data"));
    if (!PumpUntil([&] {
            auto* display = window.GetPageWidgetForTest(QStringLiteral("display"));
            auto* import = window.GetPageWidgetForTest(QStringLiteral("import"));
            return display && display->isVisible() && import && !import->isVisible();
        }, 30000))
        return Fail(QStringLiteral("import submit left the display page or revealed import page"));

    // 3) D5：基础开草稿 → 进阶 → 高级 → 基础，全程零手动取消。
    window.ShowPage(QStringLiteral("roi"));
    auto* roi = window.GetPageWidgetForTest(QStringLiteral("roi"));
    if (!roi) return Fail(QStringLiteral("ROI page missing"));
    const auto tierChecked = [&](const QString& tier) {
        auto* button = roi->findChild<QAbstractButton*>(QStringLiteral("roi-tier-") + tier);
        return button && button->isChecked();
    };
    const auto selectTier = [&](const QString& tier) {
        auto* button = roi->findChild<QAbstractButton*>(QStringLiteral("roi-tier-") + tier);
        if (!button) return false;
        // 安全取消期间正文被禁用；等上一档切换收口后再点，模拟真实用户操作。
        PumpUntil([&] { return button->isEnabled(); }, 10000);
        button->click();
        QCoreApplication::processEvents();
        return true;
    };
    if (!selectTier(QStringLiteral("basic"))) return Fail(QStringLiteral("basic tier missing"));
    if (auto* box = roi->findChild<QAbstractButton*>(QStringLiteral("roi-mode-shape-Box"))) {
        box->click();
    }
    if (!PumpUntil([&] { return roi->HasRoiDraft(); }, 30000))
        return Fail(QStringLiteral("ROI draft did not open"));
    if (!selectTier(QStringLiteral("intermediate")))
        return Fail(QStringLiteral("intermediate tier missing"));
    if (!PumpUntil([&] {
            return tierChecked(QStringLiteral("intermediate")) && !roi->HasRoiDraft();
        }, 30000))
        return Fail(QStringLiteral("tier basic->intermediate did not auto-cancel draft"));
    if (!selectTier(QStringLiteral("expert")))
        return Fail(QStringLiteral("expert tier missing"));
    if (!PumpUntil([&] {
            return tierChecked(QStringLiteral("expert")) && !roi->HasRoiDraft();
        }, 30000))
        return Fail(QStringLiteral("tier intermediate->expert did not auto-cancel draft"));
    if (!selectTier(QStringLiteral("basic")))
        return Fail(QStringLiteral("basic tier missing on return"));
    if (!PumpUntil([&] {
            return tierChecked(QStringLiteral("basic")) && !roi->HasRoiDraft();
        }, 30000))
        return Fail(QStringLiteral("tier expert->basic did not auto-cancel draft"));

    // 4) D5：ROI 开草稿 → 裁切/表面 → 回 ROI，零手动取消。
    if (auto* box = roi->findChild<QAbstractButton*>(QStringLiteral("roi-mode-shape-Box"))) {
        box->click();
    }
    if (!PumpUntil([&] { return roi->HasRoiDraft(); }, 30000))
        return Fail(QStringLiteral("second ROI draft did not open"));
    window.ShowPage(QStringLiteral("crop"));
    PumpUntil([&] { return window.GetPageWidgetForTest(QStringLiteral("crop"))->isVisible(); }, 15000);
    window.ShowPage(QStringLiteral("surface"));
    PumpUntil([&] { return window.GetPageWidgetForTest(QStringLiteral("surface"))->isVisible(); }, 15000);
    window.ShowPage(QStringLiteral("roi"));
    if (!PumpUntil([&] { return !roi->HasRoiDraft(); }, 30000))
        return Fail(QStringLiteral("ROI leave/return did not safely cancel draft"));

    std::cout << "STAGE15_4_WAVE1 PASS import-hidden display-stays tier-auto-cancel leave-return-cancel\n";
    window.close();
    const bool stopped = PumpUntil([&] { return window.IsShutdownSettled(); }, 60000);
    return stopped && window.GetShutdownExitCode() == 0 ? 0 : 1;
}
}
