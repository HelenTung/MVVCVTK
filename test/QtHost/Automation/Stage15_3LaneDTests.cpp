// 测试用途：Stage-15.3 Lane D 自动化：ROI 页 U1–U7 与运算工具弹窗真用闭环。
#include "Stage15_3VgmaxTests.h"
#include "App/RoiToolsDialog.h"
#include "App/TestWindow.h"
#include "Support/JsonInput.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "Support/VgmaxColorPicker.h"
#include "Host/VtkAppHostSession.h"
#include <QAbstractButton>
#include <QJsonArray>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPoint>
#include <QPushButton>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>

namespace Manual {
namespace {
void Check(Stage15_3Result& result, bool condition, const QString& name,
    const QString& detail = {})
{
    ++result.checked;
    if (!condition) ++result.failed;
    std::cout << "STAGE15_3 " << (condition ? "PASS" : "FAIL") << " "
              << name.toStdString();
    if (!detail.isEmpty()) std::cout << " detail=\"" << detail.toStdString() << "\"";
    std::cout << '\n';
}

void Pump(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        QThread::msleep(10);
    }
}

template <typename Predicate>
bool WaitUntil(Predicate predicate, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        QThread::msleep(15);
    }
    return predicate();
}

bool WriteRawFixture(const QString& path, qint64 bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray block(1 << 20, '\x40');
    qint64 remaining = bytes;
    while (remaining > 0) {
        const auto chunk = std::min<qint64>(remaining, block.size());
        if (file.write(block.constData(), chunk) != chunk) return false;
        remaining -= chunk;
    }
    return true;
}

QString RoiNameOf(const RoiDescriptor& roi)
{
    return QString::fromStdString(roi.metadata.name);
}

// Lane D 真用闭环实拍：窗口自身绘制为底，再按屏幕位置叠绘已注册的非模态弹窗。
// 只做 grab/Painter 合成，不进入任何阻塞事件循环。
bool SaveRoiClosureShot(TestWindow& window, const QString& workDir, const QString& fileName)
{
    if (!window.isVisible()) return false;
    QPixmap canvas = window.grab();
    if (canvas.isNull()) return false;
    QPainter painter(&canvas);
    const auto windowOrigin = window.mapToGlobal(QPoint(0, 0));
    for (auto* overlay : window.GetOverlayWidgets()) {
        if (!overlay || !overlay->isVisible()) continue;
        const auto origin = overlay->mapToGlobal(QPoint(0, 0)) - windowOrigin;
        painter.drawPixmap(origin, overlay->grab());
    }
    painter.end();
    return canvas.save(QDir(workDir).filePath(fileName));
}
}

int RunStage15_3LaneDTests(TestWindow& window, const QString& workDir, Stage15_3Result& result)
{
    QDir().mkpath(workDir);
    const int before = result.failed;
    // Lane D 的等待泵会处理事件；运行器自身的 200 ms 重复定时器若在等待期间再次触发，
    // 会在 stage 仍为 0 时重入整条 Lane 序列。测试期间暂停该定时器，返回前恢复。
    QTimer* runnerTimer = nullptr;
    for (auto* timer : window.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (timer->isActive() && !timer->isSingleShot() && timer->interval() == 200
            && timer->objectName().isEmpty()) {
            runnerTimer = timer;
            break;
        }
    }
    if (runnerTimer) runnerTimer->stop();
    struct RunnerTimerRestart final {
        QTimer* timer = nullptr;
        ~RunnerTimerRestart() { if (timer) timer->start(); }
    } runnerTimerRestart{runnerTimer};
    window.ShowPage(QStringLiteral("roi"));
    Pump(700);
    auto* page = dynamic_cast<PrototypePage*>(window.GetPageWidget(QStringLiteral("roi")));
    Check(result, page != nullptr, QStringLiteral("lane-d-roi-page"));
    if (!page) return result.failed - before;

    // ---- 数据夹具：无输入时加载 64³ 合成 RAW，供真实 ROI 运算 ----
    bool datasetReady = false;
    if (const auto session = window.GetHostSession())
        datasetReady = session->GetImageDescriptor().has_value();
    if (!datasetReady) {
        const QString fixture = QDir(workDir).filePath(
            QStringLiteral("stage15-3-laneD-64x64x64.raw"));
        Check(result, WriteRawFixture(fixture, 64LL * 64 * 64 * 2),
            QStringLiteral("lane-d-fixture"));
        window.OpenRaw(fixture, QJsonArray{64, 64, 64}, QJsonArray{1, 1, 1},
            {}, {}, QStringLiteral("UInt16"));
        datasetReady = WaitUntil([&window] {
            const auto session = window.GetHostSession();
            return session && session->GetImageDescriptor().has_value();
        }, 180000);
    }
    Check(result, datasetReady, QStringLiteral("lane-d-dataset-ready"));
    if (!datasetReady) return result.failed - before;
    Pump(2500);
    window.ShowPage(QStringLiteral("roi"));
    Pump(600);

    const auto clickButton = [page](const QString& name) -> bool {
        auto* button = page->findChild<QAbstractButton*>(name);
        if (!button) return false;
        button->click();
        Pump(120);
        return true;
    };
    const auto visibleText = [page] {
        QStringList texts;
        for (auto* widget : page->findChildren<QWidget*>()) {
            if (!widget->isVisible()) continue;
            if (auto* label = qobject_cast<QLabel*>(widget)) texts << label->text();
            else if (auto* button = qobject_cast<QAbstractButton*>(widget)) texts << button->text();
        }
        return texts.join('\n');
    };

    // ---- U1：可见文案无英文/开发黑话 ----
    const QStringList forbidden{QStringLiteral("Static"), QStringLiteral("Dynamic"),
        QStringLiteral("Adaptive"), QStringLiteral("Legacy"), QStringLiteral("Reencode"),
        QStringLiteral("InverseMapped"), QStringLiteral("Faces"), QStringLiteral("Full"),
        QStringLiteral("Box"), QStringLiteral("Sphere"), QStringLiteral("Cylinder"),
        QStringLiteral("Ellipsoid"), QStringLiteral("Cone"), QStringLiteral("HalfSpace"),
        QStringLiteral("Contour"), QStringLiteral("Brush"), QStringLiteral("MaskReference")};
    QStringList jargonHits;
    {
        const auto text = visibleText();
        for (const auto& token : forbidden)
            if (text.contains(token)) jargonHits << token;
    }
    Check(result, jargonHits.isEmpty(), QStringLiteral("roi-visible-english-clean"),
        jargonHits.join(','));

    // ---- U3：三档互斥分段控制与深色样式 ----
    auto* tierBasic = page->findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic"));
    auto* tierIntermediate = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-tier-intermediate"));
    auto* tierExpert = page->findChild<QAbstractButton*>(QStringLiteral("roi-tier-expert"));
    const bool tiersPresent = tierBasic && tierIntermediate && tierExpert;
    bool tierExclusive = tiersPresent;
    if (tiersPresent) {
        tierBasic->click(); Pump(150);
        tierExclusive = tierExclusive && tierBasic->isChecked()
            && !tierIntermediate->isChecked() && !tierExpert->isChecked();
        tierIntermediate->click(); Pump(150);
        tierExclusive = tierExclusive && tierIntermediate->isChecked()
            && !tierBasic->isChecked() && !tierExpert->isChecked();
        tierExpert->click(); Pump(150);
        tierExclusive = tierExclusive && tierExpert->isChecked()
            && !tierBasic->isChecked() && !tierIntermediate->isChecked();
        tierBasic->click(); Pump(150);
    }
    Check(result, tierExclusive, QStringLiteral("roi-tier-exclusive-segments"));
    const bool tierStyled = tierBasic && tierBasic->parentWidget()
        && tierBasic->parentWidget()->objectName() == QLatin1String("roiTierSegments")
        && !tierBasic->parentWidget()->styleSheet().isEmpty();
    Check(result, tierStyled, QStringLiteral("roi-tier-segmented-style"));

    // ---- U4：冗余模式图例已删除；画笔中文名称/Tooltip 保持 ----
    Check(result, page->findChild<QLabel*>(QStringLiteral("roi-mode-grid-legend")) == nullptr,
        QStringLiteral("roi-mode-grid-legend-removed"));
    auto* brushButton = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-mode-tool-DrawBrush2D"));
    const auto brushLabel = brushButton
        ? brushButton->property("plainLabel").toString() : QString();
    Check(result, brushButton && brushLabel == QStringLiteral("二维笔刷"),
        QStringLiteral("roi-brush-chinese-name"), brushLabel);

    // ---- U5：复选框条件联显 ----
    clickButton(QStringLiteral("roi-tier-intermediate"));
    clickButton(QStringLiteral("roi-mode-grow-Static"));
    Pump(400);
    auto* growMaxRow = page->findChild<QWidget*>(
        QStringLiteral("prototypeField_roi-grow-max-radius"));
    auto* growLimit = page->findChild<QCheckBox*>(QStringLiteral("roi-grow-limit-radius"));
    const bool growMaxHidden = growMaxRow && growLimit && !growMaxRow->isVisible();
    if (growLimit) growLimit->click();
    Pump(200);
    const bool growMaxShown = growMaxRow && growMaxRow->isVisible();
    if (growLimit) growLimit->click();
    Pump(200);
    const bool growMaxHiddenAgain = growMaxRow && !growMaxRow->isVisible();
    Check(result, growMaxHidden && growMaxShown && growMaxHiddenAgain,
        QStringLiteral("roi-grow-radius-conditional"));

    auto* grow2d = page->findChild<QCheckBox*>(QStringLiteral("roi-grow-2d"));
    auto* growSliceRow = page->findChild<QWidget*>(QStringLiteral("prototypeField_roi-grow-slice"));
    const bool sliceHidden = grow2d && growSliceRow && !growSliceRow->isVisible();
    if (grow2d) grow2d->click();
    Pump(200);
    const bool sliceShown = growSliceRow && growSliceRow->isVisible();
    if (grow2d) grow2d->click();
    Pump(200);
    const bool sliceHiddenAgain = growSliceRow && !growSliceRow->isVisible();
    Check(result, sliceHidden && sliceShown && sliceHiddenAgain,
        QStringLiteral("roi-grow-slice-conditional"));

    // 参考灰度生长与闭区间灰度范围互斥：未勾选时显示灰度范围，勾选后只显示灰度容差。
    auto* growUseVg = page->findChild<QCheckBox*>(QStringLiteral("roi-grow-use-vg"));
    auto* growRangeRow = page->findChild<QWidget*>(QStringLiteral("prototypeField_roi-grow-range"));
    auto* growToleranceRow = page->findChild<QWidget*>(
        QStringLiteral("prototypeField_roi-grow-tolerance"));
    const bool rangeByDefault = growRangeRow && growRangeRow->isVisible();
    const bool toleranceHiddenByDefault = growToleranceRow && !growToleranceRow->isVisible();
    if (growUseVg) growUseVg->click();
    Pump(200);
    const bool rangeHiddenWithVg = growRangeRow && !growRangeRow->isVisible();
    const bool toleranceShownWithVg = growToleranceRow && growToleranceRow->isVisible();
    if (growUseVg) growUseVg->click();
    Pump(200);
    const bool rangeRestored = growRangeRow && growRangeRow->isVisible();
    Check(result, rangeByDefault && toleranceHiddenByDefault && rangeHiddenWithVg
            && toleranceShownWithVg && rangeRestored,
        QStringLiteral("roi-grow-range-tolerance-exclusive"));

    clickButton(QStringLiteral("roi-tier-expert"));
    clickButton(QStringLiteral("roi-mode-family-crack"));
    Pump(400);
    auto* crackBoundsRow = page->findChild<QWidget*>(
        QStringLiteral("prototypeField_roi-crack-bounds"));
    auto* crackLimit = page->findChild<QCheckBox*>(QStringLiteral("roi-crack-limit-box"));
    const bool boundsHidden = crackBoundsRow && crackLimit && !crackBoundsRow->isVisible();
    if (crackLimit) crackLimit->click();
    Pump(200);
    const bool boundsShown = crackBoundsRow && crackBoundsRow->isVisible();
    if (crackLimit) crackLimit->click();
    Pump(200);
    const bool boundsHiddenAgain = crackBoundsRow && !crackBoundsRow->isVisible();
    Check(result, boundsHidden && boundsShown && boundsHiddenAgain,
        QStringLiteral("roi-crack-bounds-conditional"));

    // ---- U5：高级约束默认折叠且可展开 ----
    clickButton(QStringLiteral("roi-tier-intermediate"));
    clickButton(QStringLiteral("roi-mode-grow-Static"));
    Pump(400);
    auto* stayRow = page->findChild<QWidget*>(QStringLiteral("prototypeField_roi-grow-stay-roi"));
    QToolButton* advancedToggle = nullptr;
    for (auto* toggle : page->findChildren<QToolButton*>())
        if (toggle->text().contains(QStringLiteral("高级约束"))) advancedToggle = toggle;
    const bool collapsedDefault = stayRow && advancedToggle && !advancedToggle->isChecked()
        && !stayRow->isVisible();
    page->SetGroupExpanded(QStringLiteral("高级约束"), true);
    Pump(250);
    const bool expanded = stayRow && stayRow->isVisible();
    Check(result, collapsedDefault && expanded,
        QStringLiteral("roi-advanced-constraints-collapsed"));
    page->SetGroupExpanded(QStringLiteral("高级约束"), false);
    Pump(150);

    // ---- U6：自适应类型三枚按钮完整、等距、可互切 ----
    clickButton(QStringLiteral("roi-tier-expert"));
    clickButton(QStringLiteral("roi-mode-family-adaptive"));
    Pump(500);
    auto* adaptiveRectangle = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-adaptive-mode-AdaptiveRectangle"));
    auto* adaptivePolygon = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-adaptive-mode-AdaptivePolygon"));
    auto* adaptiveLine = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-adaptive-mode-AdaptiveLine"));
    const auto adaptiveVisible = [](QAbstractButton* button) {
        return button && button->isVisible() && button->isEnabled()
            && button->width() > 0 && button->height() > 0;
    };
    Check(result, adaptiveVisible(adaptiveRectangle) && adaptiveVisible(adaptivePolygon)
            && adaptiveVisible(adaptiveLine),
        QStringLiteral("roi-adaptive-modes-visible"));
    const bool adaptiveEqualWidth = adaptiveRectangle && adaptivePolygon && adaptiveLine
        && adaptiveRectangle->width() > 10 && adaptivePolygon->width() > 10
        && adaptiveLine->width() > 10
        && std::abs(adaptiveRectangle->width() - adaptivePolygon->width()) <= 2
        && std::abs(adaptivePolygon->width() - adaptiveLine->width()) <= 2;
    Check(result, adaptiveEqualWidth, QStringLiteral("roi-adaptive-modes-equal-width"));
    Check(result, adaptiveRectangle && adaptiveRectangle->text().contains(QStringLiteral("矩形"))
            && adaptivePolygon && adaptivePolygon->text().contains(QStringLiteral("多边形"))
            && adaptiveLine && adaptiveLine->text().contains(QStringLiteral("线")),
        QStringLiteral("roi-adaptive-modes-text"));
    bool adaptiveSwitched = adaptiveRectangle && adaptivePolygon && adaptiveLine;
    if (adaptiveSwitched) {
        adaptivePolygon->click(); Pump(150);
        adaptiveSwitched = adaptivePolygon->isChecked();
        adaptiveLine->click(); Pump(150);
        adaptiveSwitched = adaptiveSwitched && adaptiveLine->isChecked();
        adaptiveRectangle->click(); Pump(150);
        adaptiveSwitched = adaptiveSwitched && adaptiveRectangle->isChecked();
    }
    Check(result, adaptiveSwitched, QStringLiteral("roi-adaptive-modes-switch"));

    // ---- 真实 ROI 夹具：A/B 由页面草稿提交链创建 ----
    const auto findRoi = [&window](const QString& name) -> std::optional<RoiDescriptor> {
        const auto session = window.GetHostSession();
        if (!session) return {};
        for (const auto& roi : session->GetRoiDescriptors(true))
            if (RoiNameOf(roi) == name) return roi;
        return {};
    };
    const auto discardDraft = [&] {
        if (!page->HasRoiDraft()) return;
        page->DiscardRoiDraft(false);
        WaitUntil([page] { return !page->HasRoiDraft(); }, 20000);
    };
    // 真用闭环夹具：A=球体、B=圆柱（同一数据中心，球体减圆柱差集非空）。
    const auto createRoi = [&](const QString& shape, const QString& name,
            const QString& radius, const QString& height, QString* refOut) -> bool {
        discardDraft();
        if (!clickButton(QStringLiteral("roi-tier-basic"))) return false;
        if (!clickButton(QStringLiteral("roi-task-create"))) return false;
        auto* shapeButton = page->findChild<QAbstractButton*>(
            QStringLiteral("roi-mode-shape-") + shape);
        if (!shapeButton) return false;
        shapeButton->click();
        Pump(150);
        if (!WaitUntil([page] {
                return page->IsPageActionEnabled(QStringLiteral("roi-save"));
            }, 30000)) return false;
        if (!radius.isEmpty()) page->SetFieldText(QStringLiteral("roi-radius"), radius);
        if (!height.isEmpty()) page->SetFieldText(QStringLiteral("roi-height"), height);
        if (!page->SetFieldText(QStringLiteral("roi-name"), name)) return false;
        Pump(150);
        page->SaveRoiDraft();
        std::optional<RoiDescriptor> created;
        const bool saved = WaitUntil([&] {
            created = findRoi(name);
            return created.has_value();
        }, 60000);
        if (saved && refOut) *refOut = GetRefText(created->revision);
        return saved;
    };
    QString refA;
    QString refB;
    const bool roiA = createRoi(QStringLiteral("Sphere"), QStringLiteral("LaneD-A"),
        QStringLiteral("30"), QString(), &refA);
    Check(result, roiA, QStringLiteral("lane-d-roi-a-created"));
    if (roiA) {
        window.RefreshObjects();
        Pump(300);
        Check(result, SaveRoiClosureShot(window, workDir,
                QStringLiteral("stage15-3-roi-step1-create-a.png")),
            QStringLiteral("roi-closure-step1-shot"));
    }
    const bool roiB = roiA && createRoi(QStringLiteral("Cylinder"), QStringLiteral("LaneD-B"),
        QStringLiteral("15"), QStringLiteral("60"), &refB);
    Check(result, roiB, QStringLiteral("lane-d-roi-b-created"));
    if (roiB) {
        window.RefreshObjects();
        Pump(300);
        Check(result, SaveRoiClosureShot(window, workDir,
                QStringLiteral("stage15-3-roi-step2-create-b.png")),
            QStringLiteral("roi-closure-step2-shot"));
    }
    if (!roiA || !roiB) return result.failed - before;

    // ---- U7：顶部模式胶囊（新建态隐藏冗余胶囊） ----
    // Wave 1 审美约束 #3：新建态由顶部“新建 ROI | 更新已有”分段表达，
    // 胶囊只在编辑态出现。截图 step1-step4 与 step6 都必须保持该隐藏状态。
    clickButton(QStringLiteral("roi-task-create"));
    Pump(500);
    auto* capsule = page->findChild<QLabel*>(QStringLiteral("roi-mode-capsule"));
    auto* capsuleBar = page->findChild<QWidget*>(QStringLiteral("roi-mode-capsule-bar"));
    const bool capsuleCreate = capsule && capsuleBar
        && !capsule->isVisible() && !capsuleBar->isVisible();
    Check(result, capsuleCreate, QStringLiteral("roi-mode-capsule-create"),
        capsuleBar && capsuleBar->isVisible()
            ? QStringLiteral("新建态胶囊不应可见：") + capsule->text()
            : QStringLiteral("新建态胶囊已隐藏"));

    // ---- U2：运算工具弹窗（非模态 + A/B + 互换 + 输出 + 颜色） ----
    auto* trigger = page->findChild<QPushButton*>(QStringLiteral("roi-op-tools-open"));
    Check(result, trigger && trigger->isVisible(), QStringLiteral("roi-tools-open-trigger"));
    if (trigger) trigger->click();
    Pump(400);
    auto* dialog = dynamic_cast<RoiToolsDialog*>(
        window.findChild<QWidget*>(QStringLiteral("vgmaxRoiToolsDialog")));
    Check(result, dialog != nullptr, QStringLiteral("roi-tools-dialog-created"));
    if (dialog) {
        Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal
                && QApplication::activeModalWidget() == nullptr,
            QStringLiteral("roi-tools-dialog-nonmodal"));
        const auto initialState = dialog->GetStateForTest();
        Check(result, initialState.value(QStringLiteral("choices")).toInt() >= 2,
            QStringLiteral("roi-tools-choices"),
            QString::number(initialState.value(QStringLiteral("choices")).toInt()));
        auto* comboA = dialog->findChild<QComboBox*>(QStringLiteral("roi-tools-operand-a"));
        auto* comboB = dialog->findChild<QComboBox*>(QStringLiteral("roi-tools-operand-b"));
        const int indexA = comboA ? comboA->findData(refA) : -1;
        const int indexB = comboB ? comboB->findData(refB) : -1;
        Check(result, indexA >= 0 && indexB >= 0,
            QStringLiteral("roi-tools-choices-contain-a-b"));
        if (indexA >= 0) comboA->setCurrentIndex(indexA);
        if (indexB >= 0) comboB->setCurrentIndex(indexB);
        Pump(200);
        Check(result, dialog->GetExpressionForTest().contains(QStringLiteral("∪")),
            QStringLiteral("roi-tools-expression-union"),
            dialog->GetExpressionForTest());
        auto* difference = dialog->findChild<QAbstractButton*>(
            QStringLiteral("roi-tools-set-difference"));
        if (difference) difference->click();
        Pump(200);
        Check(result, dialog->GetExpressionForTest().contains(QStringLiteral("−")),
            QStringLiteral("roi-tools-expression-difference"),
            dialog->GetExpressionForTest());
        auto* swap = dialog->findChild<QAbstractButton*>(QStringLiteral("roi-tools-swap"));
        if (swap) swap->click();
        Pump(150);
        Check(result, dialog->GetOperandRefForTest(QStringLiteral("a")) == refB
                && dialog->GetOperandRefForTest(QStringLiteral("b")) == refA,
            QStringLiteral("roi-tools-swap"));
        if (swap) swap->click();
        Pump(150);
        auto* outputCreate = dialog->findChild<QAbstractButton*>(
            QStringLiteral("roi-tools-output-CreateNew"));
        if (outputCreate) outputCreate->click();
        Pump(150);

        // 颜色预览：非模态取色器 → 回写 roi-colour 与弹窗色块。
        auto* colorButton = dialog->findChild<QAbstractButton*>(
            QStringLiteral("roi-tools-color"));
        if (colorButton) colorButton->click();
        Pump(300);
        auto* picker = dynamic_cast<VgmaxColorPicker*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxColorPicker")));
        Check(result, picker && !picker->isModal(), QStringLiteral("roi-tools-color-nonmodal"));
        if (picker) {
            auto* preset = picker->findChild<QAbstractButton*>(
                QStringLiteral("vgmax-color-preset-2"));
            if (preset) preset->click();
            Pump(150);
            auto* accept = picker->findChild<QPushButton*>(
                QStringLiteral("vgmax-color-accept"));
            if (accept) accept->click();
            Pump(300);
            const auto colour = page->GetFieldValueForTest(QStringLiteral("roi-colour")).toArray();
            Check(result, colour.size() == 3, QStringLiteral("roi-tools-color-page-sync"));
            auto* preview = dialog->findChild<QLabel*>(
                QStringLiteral("roi-tools-color-preview"));
            Check(result, preview && !preview->styleSheet().isEmpty(),
                QStringLiteral("roi-tools-color-preview"));
            picker->close();
            Pump(100);
        }

        // 其余运算页签的输入选择器可见可用。
        const auto tabReady = [dialog](const QString& family, const QString& comboName) {
            dialog->SetTabForTest(family);
            Pump(120);
            auto* combo = dialog->findChild<QComboBox*>(comboName);
            return combo && combo->isVisible() && combo->isEnabled();
        };
        Check(result, tabReady(QStringLiteral("morphology"),
                QStringLiteral("roi-tools-input-morphology")),
            QStringLiteral("roi-tools-tab-morphology"));
        Check(result, tabReady(QStringLiteral("components"),
                QStringLiteral("roi-tools-input-components")),
            QStringLiteral("roi-tools-tab-components"));
        Check(result, tabReady(QStringLiteral("invert"),
                QStringLiteral("roi-tools-input-invert")),
            QStringLiteral("roi-tools-tab-invert"));
        Check(result, tabReady(QStringLiteral("transform"),
                QStringLiteral("roi-tools-input-transform")),
            QStringLiteral("roi-tools-tab-transform"));
        dialog->SetTabForTest(QStringLiteral("set"));
        Pump(150);
        window.RefreshObjects();
        Pump(200);
        Check(result, SaveRoiClosureShot(window, workDir,
                QStringLiteral("stage15-3-roi-step3-tools-diff.png")),
            QStringLiteral("roi-closure-step3-shot"));

        QSet<QString> beforeRefs;
        if (const auto session = window.GetHostSession())
            for (const auto& roi : session->GetRoiDescriptors(true))
                beforeRefs.insert(GetRefText(roi.revision));
        QString applyError;
        const bool applied = dialog->ApplyOperation(&applyError);
        Check(result, applied, QStringLiteral("roi-tools-apply"), applyError);
        std::optional<RoiDescriptor> setResult;
        const bool setCreated = applied && WaitUntil([&] {
            const auto session = window.GetHostSession();
            if (!session) return false;
            for (const auto& roi : session->GetRoiDescriptors(true)) {
                const auto ref = GetRefText(roi.revision);
                if (beforeRefs.contains(ref)) continue;
                if (!RoiNameOf(roi).startsWith(QStringLiteral("ROI差集"))) continue;
                setResult = roi;
                return true;
            }
            return false;
        }, 120000);
        Check(result, setCreated, QStringLiteral("roi-tools-set-result"));
        Check(result, page->GetFieldValueForTest(QStringLiteral("roi-op-family"))
                .toString() == QLatin1String("set"),
            QStringLiteral("roi-tools-family-page-sync"));
        auto* operandA = page->findChild<QLineEdit*>(QStringLiteral("roi-operand-a"));
        auto* operandB = page->findChild<QLineEdit*>(QStringLiteral("roi-operand-b"));
        Check(result, operandA && operandA->property("refId").toString() == refA
                && operandB && operandB->property("refId").toString() == refB,
            QStringLiteral("roi-tools-operands-page-sync"));
        Check(result, page->GetFieldValueForTest(QStringLiteral("roi-set-operation"))
                .toString() == QLatin1String("difference"),
            QStringLiteral("roi-tools-set-operation-page-sync"));
        Check(result, page->GetFieldValueForTest(QStringLiteral("roi-output-mode"))
                .toString() == QLatin1String("CreateNew"),
            QStringLiteral("roi-tools-output-page-sync"));

        // 实拍 step4：差集结果入树后；先关闭工具窗，避免遮挡左侧场景树。
        dialog->close();
        Pump(200);
        window.RefreshObjects();
        Pump(300);
        Check(result, SaveRoiClosureShot(window, workDir,
                QStringLiteral("stage15-3-roi-step4-result-tree.png")),
            QStringLiteral("roi-closure-step4-shot"));
    }

    // ---- U7：编辑态胶囊与一键切回新建 ----
    discardDraft();
    clickButton(QStringLiteral("roi-task-create"));
    Pump(400);
    page->OpenRoiTargetForEdit(refA);
    const bool capsuleEdit = WaitUntil([&] {
        return capsule && capsuleBar && capsuleBar->isVisible() && capsule->isVisible()
            && capsule->text().contains(QStringLiteral("正在编辑"))
            && capsule->text().contains(QStringLiteral("LaneD-A"));
    }, 15000);
    auto* backToCreate = page->findChild<QPushButton*>(
        QStringLiteral("roi-mode-capsule-create"));
    const bool backVisible = backToCreate && backToCreate->isVisible()
        && capsuleBar && capsuleBar->isVisible();
    window.RefreshObjects();
    Pump(200);
    Check(result, SaveRoiClosureShot(window, workDir,
            QStringLiteral("stage15-3-roi-step5-edit-capsule.png")),
        QStringLiteral("roi-closure-step5-shot"));
    if (backToCreate) backToCreate->click();
    // 返回新建态：胶囊整条重新隐藏；编辑草稿的 Cancel 异步收口后必须清空。
    const bool capsuleBack = WaitUntil([&] {
        return capsuleBar && !capsuleBar->isVisible()
            && capsule && !capsule->isVisible();
    }, 15000);
    const bool draftCleared = WaitUntil([page] { return !page->HasRoiDraft(); }, 20000);
    Pump(200);
    Check(result, SaveRoiClosureShot(window, workDir,
            QStringLiteral("stage15-3-roi-step6-back-to-create.png")),
        QStringLiteral("roi-closure-step6-shot"));
    std::cout << "STAGE15_3 SHOT stage15-3-roi-step6-back-to-create.png"
                 " expects=capsule-hidden,draft-cleared\n";
    Check(result, capsuleEdit && backVisible && capsuleBack && draftCleared,
        QStringLiteral("roi-mode-capsule-edit-and-back"),
        QStringLiteral("edit=%1 back=%2 capsuleBack=%3 draftCleared=%4 bar=%5 label=%6 text=%7")
            .arg(capsuleEdit ? 1 : 0).arg(backVisible ? 1 : 0)
            .arg(capsuleBack ? 1 : 0).arg(draftCleared ? 1 : 0)
            .arg(capsuleBar && capsuleBar->isVisible() ? 1 : 0)
            .arg(capsule && capsule->isVisible() ? 1 : 0)
            .arg(capsule ? capsule->text() : QString()));
    // 编辑会话的 Cancel 为异步收口；离开本 Lane 前等待草稿清空。
    WaitUntil([page] { return !page->HasRoiDraft(); }, 20000);

    // 收尾：关闭 Lane D 自有弹窗并回到中性创建态，避免影响后续 Lane。
    if (auto* family = page->findChild<QAbstractButton*>(QStringLiteral("roi-op-family-set"));
        family && family->isChecked())
        family->click();
    page->SetRoiInputs({}, {}, {});
    clickButton(QStringLiteral("roi-tier-basic"));
    if (dialog) dialog->close();
    Pump(200);
    std::cout << "STAGE15_3 LaneD done checked=" << result.checked
              << " failed=" << result.failed << '\n';
    return result.failed - before;
}
}
