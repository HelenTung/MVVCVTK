// 测试用途：Stage-15.3 Lane A 自动化：导入弹窗/扩展点/裁切微调回归。
#include "Stage15_3VgmaxTests.h"
#include "App/TestWindow.h"
#include "App/ImportDialog.h"
#include "App/PrototypePages.h"
#include "Support/PrototypePage.h"
#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QElapsedTimer>
#include <QTimer>
#include <algorithm>
#include <iostream>
#include <memory>

namespace Manual {
namespace {
void Check(Stage15_3Result& result, bool condition, const QString& name)
{
    ++result.checked;
    if (!condition) ++result.failed;
    std::cout << "STAGE15_3 " << (condition ? "PASS" : "FAIL") << " " << name.toStdString() << '\n';
}
bool WriteFixture(const QString& path, qint64 bytes, char fill = 0)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray block(1 << 20, fill);
    qint64 remaining = bytes;
    while (remaining > 0) {
        const auto chunk = std::min<qint64>(remaining, block.size());
        if (file.write(block.constData(), chunk) != chunk) return false;
        remaining -= chunk;
    }
    return true;
}
}

int RunStage15_3LaneATests(TestWindow& window, const QString& workDir, Stage15_3Result& result)
{
    QDir().mkpath(workDir);
    const int before = result.failed;
    // ---- 扩展点：自定义字段工厂 / 页面构建钩子 / alwaysSubmit / 镜像揭示 ----
    PrototypePage::RegisterCustomFieldFactory(QStringLiteral("stage15-custom-field"),
        [](const ProtoField&, QWidget* parent) -> QWidget* {
            auto* label = new QLabel(QStringLiteral("custom"), parent);
            label->setProperty("stage15Custom", true);
            return label;
        });
    auto hookFired = std::make_shared<bool>(false);
    PrototypePage::RegisterPageBuiltHook(QStringLiteral("stage15-hook-page"),
        [hookFired](PrototypePage& page) { *hookFired = true; page.setProperty("stage15Hook", true); });
    {
        ProtoPageSpec spec;
        spec.id = QStringLiteral("stage15-hook-page");
        ProtoGroup customGroup;
        ProtoField custom;
        custom.id = QStringLiteral("stage15-custom-field");
        custom.type = QStringLiteral("stage15-custom-field");
        customGroup.fields.append(custom);
        ProtoField hiddenMain;
        hiddenMain.id = QStringLiteral("stage15-hidden-submit");
        hiddenMain.type = QStringLiteral("text");
        hiddenMain.text = QStringLiteral("yes");
        hiddenMain.bindAction = QStringLiteral("TestAction");
        hiddenMain.bindPath = QStringLiteral("alwaysSubmitKey");
        hiddenMain.hidden = true;
        hiddenMain.alwaysSubmit = true;
        ProtoField hiddenOther;
        hiddenOther.id = QStringLiteral("stage15-hidden-other");
        hiddenOther.type = QStringLiteral("text");
        hiddenOther.text = QStringLiteral("no");
        hiddenOther.bindAction = QStringLiteral("TestAction");
        hiddenOther.bindPath = QStringLiteral("hiddenOnlyKey");
        hiddenOther.hidden = true;
        customGroup.fields.append(hiddenMain);
        customGroup.fields.append(hiddenOther);
        spec.groups.append(customGroup);
        PrototypePage page(nullptr, spec);
        Check(result, page.findChild<QWidget*>(QStringLiteral("stage15-custom-field")) != nullptr,
            QStringLiteral("custom-field-factory"));
        Check(result, *hookFired && page.property("stage15Hook").toBool(),
            QStringLiteral("page-built-hook"));
        const auto collected = page.CollectForTest(QStringLiteral("TestAction"));
        Check(result, collected.value("alwaysSubmitKey").toString() == QStringLiteral("yes"),
            QStringLiteral("always-submit-hidden-field-collected"));
        Check(result, !collected.contains("hiddenOnlyKey"),
            QStringLiteral("hidden-field-without-always-submit-skipped"));
        auto* mirror = new QPushButton(QStringLiteral("mirror"), &page);
        mirror->setObjectName(QStringLiteral("stage15-mirror"));
        page.onRevealField = [mirror](const QString&, const QString&) -> QWidget* { return mirror; };
        page.RegisterVisibleMirror(QStringLiteral("stage15-hidden-submit"), mirror);
        page.show();
        mirror->show();
        QCoreApplication::processEvents();
        Check(result, page.RevealField(QStringLiteral("stage15-hidden-submit")),
            QStringLiteral("reveal-field-mirror"));
        Check(result, page.FindVisibleMirror(QStringLiteral("stage15-hidden-submit")) == mirror,
            QStringLiteral("find-visible-mirror"));
        page.hide();
    }
    // ---- 导入弹窗 ----
    const QString validPath = QDir(workDir).filePath(QStringLiteral("stage15-3-64x64x64.raw"));
    const QString truncPath = QDir(workDir).filePath(QStringLiteral("stage15-3-64x64x64-trunc.raw"));
    const QString cubePath = QDir(workDir).filePath(QStringLiteral("stage15-3-cube.raw"));
    Check(result, WriteFixture(validPath, 64LL * 64 * 64 * 2), QStringLiteral("fixture-valid-raw"));
    Check(result, WriteFixture(truncPath, 500000), QStringLiteral("fixture-truncated-raw"));
    Check(result, WriteFixture(cubePath, 32LL * 32 * 32 * 4), QStringLiteral("fixture-cube-raw"));
    ImportDialog::ResetSessionMemoryForTest();
    auto* dialog = ShowImportDialog(window);
    Check(result, dialog != nullptr, QStringLiteral("import-dialog-created"));
    if (!dialog) return result.failed - before;
    Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal,
        QStringLiteral("import-dialog-nonmodal"));
    Check(result, QApplication::activeModalWidget() == nullptr,
        QStringLiteral("import-dialog-no-active-modal"));
    Check(result, dialog->objectName() == QStringLiteral("vgmaxImportDialog"),
        QStringLiteral("import-dialog-object-name"));
    const auto page = dynamic_cast<PrototypePage*>(window.GetPageWidget(QStringLiteral("import")));
    Check(result, page != nullptr, QStringLiteral("import-page-present"));
    if (!page) return result.failed - before;
    dialog->SetTypeForTest(QStringLiteral("UInt16"));
    const bool valid = dialog->SetPathForTest(validPath);
    auto state = dialog->GetStateForTest();
    Check(result, valid && state.value("submitEnabled").toBool(),
        QStringLiteral("raw-valid-byte-match"));
    const auto dimsAre = [](const QJsonArray& dims, int x, int y, int z) {
        return dims.size() == 3 && dims.at(0).toInt() == x
            && dims.at(1).toInt() == y && dims.at(2).toInt() == z;
    };
    Check(result, dimsAre(state.value("dims").toArray(), 64, 64, 64),
        QStringLiteral("raw-dims-from-filename"));
    Check(result, page->GetFieldValueForTest(QStringLiteral("import-file")).toString() == validPath,
        QStringLiteral("import-file-page-sync"));
    Check(result, dimsAre(page->GetFieldValueForTest(QStringLiteral("import-dimension")).toArray(), 64, 64, 64),
        QStringLiteral("import-dimension-page-sync"));
    Check(result, state.value("expectedBytes").toString() == QStringLiteral("524288")
            && state.value("actualBytes").toString() == QStringLiteral("524288"),
        QStringLiteral("raw-byte-labels"));
    // 红态：截断文件
    dialog->SetPathForTest(truncPath);
    state = dialog->GetStateForTest();
    Check(result, !state.value("submitEnabled").toBool()
            && state.value("status").toString().contains(QStringLiteral("不一致")),
        QStringLiteral("raw-mismatch-blocked"));
    Check(result, state.value("actualBytes").toString() == QStringLiteral("500000"),
        QStringLiteral("raw-mismatch-actual-bytes"));
    // 类型字节数：Float32 4B / UInt16 2B / Float16 2B
    dialog->SetTypeForTest(QStringLiteral("Float32"));
    Check(result, !dialog->GetSubmitEnabledForTest(), QStringLiteral("float32-bytes-4"));
    dialog->SetTypeForTest(QStringLiteral("UInt16"));
    Check(result, dialog->SetPathForTest(validPath) && dialog->GetSubmitEnabledForTest(),
        QStringLiteral("uint16-bytes-2"));
    dialog->SetTypeForTest(QStringLiteral("Float16"));
    Check(result, dialog->GetSubmitEnabledForTest(), QStringLiteral("float16-bytes-2"));
    // 立方根识别
    dialog->SetTypeForTest(QStringLiteral("Float32"));
    Check(result, dialog->SetPathForTest(cubePath)
            && dimsAre(dialog->GetStateForTest().value("dims").toArray(), 32, 32, 32),
        QStringLiteral("cube-root-dims"));
    // 会话间距记忆
    dialog->SetTypeForTest(QStringLiteral("UInt16"));
    dialog->SetPathForTest(validPath);
    dialog->SetSpacingForTest(0.3, 0.4, 0.5);
    const auto memory = ImportDialog::GetSessionSpacingForTest();
    Check(result, memory.size() == 3 && qAbs(memory.at(0).toDouble() - 0.3) < 1e-12
            && qAbs(memory.at(1).toDouble() - 0.4) < 1e-12
            && qAbs(memory.at(2).toDouble() - 0.5) < 1e-12,
        QStringLiteral("session-spacing-memory"));
    Check(result, page->GetFieldValueForTest(QStringLiteral("import-spacing")).toArray().size() == 3
            && qAbs(page->GetFieldValueForTest(QStringLiteral("import-spacing")).toArray().at(2).toDouble() - 0.5) < 1e-12,
        QStringLiteral("import-spacing-page-sync"));
    // 3×3 矩阵展开与单位矩阵重置
    dialog->SetMatrixExpandedForTest(true);
    Check(result, dialog->GetStateForTest().value("matrixExpanded").toBool(),
        QStringLiteral("matrix-expanded"));
    if (auto* first = dialog->findChild<QLineEdit*>(QStringLiteral("vgmax-import-direction-0")))
        first->setText(QStringLiteral("2"));
    if (auto* reset = dialog->findChild<QPushButton*>(QStringLiteral("vgmax-import-reset-direction")))
        reset->click();
    const auto direction = page->GetFieldValueForTest(QStringLiteral("import-direction")).toArray();
    const QJsonArray identity{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    bool identityOk = direction.size() == 9;
    for (int index = 0; identityOk && index < 9; ++index)
        identityOk = qAbs(direction.at(index).toDouble() - identity.at(index).toDouble()) < 1e-12;
    Check(result, identityOk, QStringLiteral("matrix-reset-identity-page-sync"));
    if (auto* summary = dialog->findChild<QLabel*>(QStringLiteral("vgmax-import-matrix-summary")))
        Check(result, summary->text() == QStringLiteral("标准 LPS 单位矩阵"),
            QStringLiteral("matrix-summary-identity"));
    // TIFF 负例：空文件夹扫描失败按红态阻断
    const QString emptyTiffDir = QDir(workDir).filePath(QStringLiteral("stage15-3-empty-tiff"));
    QDir().mkpath(emptyTiffDir);
    dialog->SetModeForTest(QStringLiteral("TiffFolder"));
    dialog->SetPathForTest(emptyTiffDir);
    state = dialog->GetStateForTest();
    Check(result, !state.value("submitEnabled").toBool(),
        QStringLiteral("tiff-empty-folder-blocked"));
    dialog->SetModeForTest(QStringLiteral("RawFile"));
    dialog->hide();
    // ---- 裁切微调：crop-region-state 仍可读但视觉隐藏；无“当前”灰徽标 ----
    std::unique_ptr<PrototypePage> cropPage(BuildPrototypePage(QStringLiteral("crop"), nullptr));
    Check(result, cropPage != nullptr, QStringLiteral("crop-page-standalone"));
    if (cropPage) {
        auto* badge = cropPage->findChild<QLabel*>(QStringLiteral("crop-region-state"));
        Check(result, badge != nullptr && badge->text() == QStringLiteral("未选择") && badge->isHidden(),
            QStringLiteral("crop-region-state-hidden-but-readable"));
        bool hasCurrentBadge = false;
        for (auto* label : cropPage->findChildren<QLabel*>())
            if (label->text() == QStringLiteral("当前") && label->property("readonlyBadge").toBool())
                hasCurrentBadge = true;
        Check(result, !hasCurrentBadge, QStringLiteral("crop-input-current-badge-removed"));
    }
    return result.failed - before;
}

void RunStage15_3VgmaxTests(TestWindow& window, const QString& workDir)
{
    TestWindow* windowPtr = &window;
    struct RunnerState {
        int stage = 0;
        bool readyBeforeClose = false;
        Stage15_3Result result;
    };
    auto state = std::make_shared<RunnerState>();
    auto* timer = new QTimer(&window);
    timer->setInterval(200);
    auto* clock = new QElapsedTimer;
    clock->start();
    QObject::connect(timer, &QTimer::timeout, &window, [state, windowPtr, workDir, timer, clock] {
        if (state->stage == 0) {
            if (!windowPtr->GetIsReady() && windowPtr->GetFailure().isEmpty()
                && clock->elapsed() < 180000) return;
            delete clock;
            const int laneAFailed = RunStage15_3LaneATests(*windowPtr, workDir, state->result);
            const int laneBFailed = RunStage15_3LaneBTests(*windowPtr, workDir, state->result);
            const int laneCFailed = RunStage15_3LaneCTests(*windowPtr, workDir, state->result);
            const int laneDFailed = RunStage15_3LaneDTests(*windowPtr, workDir, state->result);
            const int laneEFailed = RunStage15_3LaneETests(*windowPtr, workDir, state->result);
            std::cout << "STAGE15_3 RESULT checked=" << state->result.checked
                      << " failed=" << state->result.failed
                      << " laneA=" << laneAFailed << " laneB=" << laneBFailed
                      << " laneC=" << laneCFailed << " laneD=" << laneDFailed
                      << " laneE=" << laneEFailed
                      << " ready=" << (windowPtr->GetIsReady() ? 1 : 0)
                      << " failure=\"" << windowPtr->GetFailure().toStdString() << "\"" << std::endl;
            std::cout.flush();
            state->stage = 1;
            // StopSession/StopSessionPhased 会在收口时置 m_isReady=false；先记录关闭前状态。
            state->readyBeforeClose = windowPtr->GetIsReady();
            // 与既有自动化链一致：先走关闭控制器停止 Host/页面，再退出事件循环，
            // 不在 Host/渲染仍在运行时直接析构 TestWindow。
            windowPtr->close();
            return;
        }
        if (!windowPtr->IsShutdownSettled()) return;
        timer->stop();
        QCoreApplication::exit(state->result.failed == 0 && state->readyBeforeClose
            && windowPtr->GetShutdownExitCode() == 0 ? 0 : 1);
    });
    timer->start();
}
}
