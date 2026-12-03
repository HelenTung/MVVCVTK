// 测试用途：Stage-15.5 真瓶闭环（T1–T6、T9–T11）与专项入口编排。
// 只经真实 Qt 控件、对象树/菜单、显示页与公开 Session/View 观察接口驱动。
#include "Stage15_5UserFixTests.h"
#include "Stage15_5TestSupport.h"
#include "App/ImportDialog.h"
#include "App/TestWindow.h"
#include "Data/ImageReadTypes.h"
#include "Data/RoiTypes.h"
#include "Modules/ModulePanel.h"
#include "Support/JsonInput.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVTKOpenGLNativeWidget.h>
#include <QtTest/QTest>
#include <vtkCamera.h>
#include <vtkCell.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkImageSlice.h>
#include <vtkMapper.h>
#include <vtkMatrix4x4.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkVolume.h>
#include <vtkVolumeMapper.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <optional>
#include <vector>

namespace Manual {
namespace {
constexpr int kPreviewCount = 6;
constexpr int kWaitComputeMs = 1800000;
constexpr int kWaitRenderMs = 600000;

struct PreviewInfo final {
    QString nodeId;
    QString title;
};

struct BottleContext final {
    QString rawPath;
    std::array<double, 6> modelBounds{};
    std::array<double, 6> worldBounds{};
    QString rootNodeId;
    QVector<PreviewInfo> previews;
    QString roi5Name;
    QString roi3Name;
    QString roi3DupName;
    QString result3Output;
    QString result4Output;
    QString surfaceMesh;
    QString originalRevision;
    bool imported = false;
    bool previewsReady = false;
};

struct BoxSpec final {
    std::array<double, 3> center{};
    std::array<double, 3> size{};
    std::array<double, 3> angles{};
};

QString RoiName(const RoiDescriptor& roi)
{
    return QString::fromStdString(roi.metadata.name);
}

std::optional<RoiDescriptor> FindRoi(TestWindow& window, const QString& name)
{
    const auto session = window.GetSession();
    if (!session) return {};
    for (const auto& roi : session->GetRoiDescriptors(true))
        if (RoiName(roi) == name) return roi;
    return {};
}

int CountPrimitiveNodes(const RoiDefinition& definition)
{
    int count = 0;
    for (const auto& node : definition.nodes)
        if (node.kind == RoiNodeKind::Primitive) ++count;
    return count;
}

const RoiNode* LastPrimitiveNode(const RoiDefinition& definition)
{
    const RoiNode* last = nullptr;
    for (const auto& node : definition.nodes)
        if (node.kind == RoiNodeKind::Primitive) last = &node;
    return last;
}

QTreeWidgetItem* FindRoiItem(TestWindow& window, const QString& name)
{
    return FindTreeItem(window, [&](const QJsonObject& node) {
        if (node.value(QStringLiteral("kind")).toString() != QStringLiteral("roi")) return false;
        const auto title = node.value(QStringLiteral("title")).toString();
        return title == name || title.endsWith(name);
    });
}

QTreeWidgetItem* FindPreviewItem(TestWindow& window, const QString& nodeId)
{
    return FindTreeItem(window, [&](const QJsonObject& node) {
        return node.value(QStringLiteral("kind")).toString() == QStringLiteral("crop-preview")
            && node.value(QStringLiteral("nodeId")).toString() == nodeId;
    });
}

QTreeWidgetItem* FindCropOriginalItem(TestWindow& window)
{
    return FindTreeItem(window, [](const QJsonObject& node) {
        return node.value(QStringLiteral("kind")).toString() == QStringLiteral("crop-original");
    });
}

QTreeWidgetItem* FindCropResultItem(TestWindow& window, const QString& ref)
{
    return FindTreeItem(window, [&](const QJsonObject& node) {
        return node.value(QStringLiteral("kind")).toString() == QStringLiteral("crop-result")
            && node.value(QStringLiteral("ref")).toString() == ref;
    });
}

void DumpCropTree(TestWindow& window, const QString& expectedRef)
{
    auto* tree = ObjectTree(window);
    std::cout << "STAGE15_5 CROP_TREE_EXPECT ref=" << expectedRef.toStdString() << std::endl;
    if (!tree) {
        std::cout << "STAGE15_5 CROP_TREE no-tree" << std::endl;
        return;
    }
    int count = 0;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        const auto node = TreeNode(*it);
        const auto kind = node.value(QStringLiteral("kind")).toString();
        if (!kind.startsWith(QStringLiteral("crop-"))) continue;
        ++count;
        std::cout << "STAGE15_5 CROP_TREE kind=" << kind.toStdString()
                  << " id=" << node.value(QStringLiteral("id")).toString().toStdString()
                  << " ref=" << node.value(QStringLiteral("ref")).toString().toStdString()
                  << " node=" << node.value(QStringLiteral("node")).toString().toStdString()
                  << " sourceDatasetId="
                  << node.value(QStringLiteral("sourceDatasetId")).toString().toStdString()
                  << " title=" << node.value(QStringLiteral("title")).toString().toStdString()
                  << std::endl;
    }
    std::cout << "STAGE15_5 CROP_TREE count=" << count << std::endl;
}

QTreeWidgetItem* FindSurfaceItem(TestWindow& window)
{
    return FindTreeItem(window, [](const QJsonObject& node) {
        return node.value(QStringLiteral("kind")).toString() == QStringLiteral("surface");
    });
}

bool ClickTreeItem(TestWindow& window, QTreeWidgetItem* item)
{
    auto* tree = ObjectTree(window);
    if (!tree || !item) return false;
    for (auto* ancestor = item->parent(); ancestor; ancestor = ancestor->parent())
        ancestor->setExpanded(true);
    tree->scrollToItem(item);
    const QRect rect = tree->visualItemRect(item);
    if (!rect.isValid()) return false;
    std::cout << "STAGE15_5 TREE click=" << rect.x() << "," << rect.y() << " "
              << rect.width() << "x" << rect.height()
              << " treeFocus=" << (tree->hasFocus() ? 1 : 0)
              << " viewportFocus=" << (tree->viewport()->hasFocus() ? 1 : 0)
              << std::endl;
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
    Pump(120);
    return true;
}

bool SetPreviewCheck(TestWindow& window, const QString& nodeId, bool checked, int timeoutMs)
{
    auto* item = FindPreviewItem(window, nodeId);
    if (!item) return false;
    const Qt::CheckState target = checked ? Qt::Checked : Qt::Unchecked;
    if (item->checkState(0) != target) item->setCheckState(0, target);
    Pump(120);
    return WaitUntil([&] {
        const auto state = CropState(window);
        if (state.value(QStringLiteral("isBusy")).toBool()) return false;
        const auto head = state.value(QStringLiteral("appliedHead")).toString();
        if (checked)
            return head == nodeId
                && state.value(QStringLiteral("renderedHead")).toString() == nodeId;
        return head != nodeId;
    }, timeoutMs);
}

bool SelectPreview(TestWindow& window, const QString& nodeId, int timeoutMs)
{
    auto* item = FindPreviewItem(window, nodeId);
    if (!item) return false;
    if (!ClickTreeItem(window, item)) return false;
    std::cout << "STAGE15_5 SELECT node=" << nodeId.toStdString() << " clicked" << std::endl;
    const bool ok = WaitUntil([&] {
        const auto state = CropState(window);
        return state.value(QStringLiteral("appliedHead")).toString() == nodeId
            && state.value(QStringLiteral("renderedHead")).toString() == nodeId
            && state.value(QStringLiteral("cropBaseNode")).toString() == nodeId;
    }, timeoutMs);
    std::cout << "STAGE15_5 SELECT node=" << nodeId.toStdString()
              << " ok=" << (ok ? 1 : 0) << std::endl;
    return ok;
}

bool ApplyBox(PrototypePage* page, const BoxSpec& spec)
{
    if (!page) {
        return false;
    }
    const QJsonArray center{spec.center[0], spec.center[1], spec.center[2]};
    const QJsonArray size{spec.size[0], spec.size[1], spec.size[2]};
    const QJsonArray angles{spec.angles[0], spec.angles[1], spec.angles[2]};
    const bool centerOk = page->SetFieldVectorForTest(QStringLiteral("crop-center"), center);
    const bool sizeOk = page->SetFieldVectorForTest(QStringLiteral("crop-size"), size);
    const bool anglesOk = page->SetFieldVectorForTest(QStringLiteral("crop-angles"), angles);
    const auto valueText = [page](const char* id) {
        const QJsonObject object{
            {QStringLiteral("v"), page->GetFieldValueForTest(QString::fromLatin1(id))}};
        return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact))
            .toStdString();
    };
    std::cout << "STAGE15_5 APPLYBOX center=" << (centerOk ? 1 : 0)
              << " size=" << (sizeOk ? 1 : 0) << " angles=" << (anglesOk ? 1 : 0)
              << " shape=" << valueText("crop-shape")
              << " keep=" << valueText("crop-keep")
              << " c=" << valueText("crop-center")
              << " s=" << valueText("crop-size")
              << " a=" << valueText("crop-angles") << std::endl;
    return centerOk && sizeOk && anglesOk;
}

bool WaitForPreview(TestWindow& window, const QString& parentId, const QString& previousHead,
    QString* nodeId, int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    QElapsedTimer printer;
    printer.start();
    bool dumped = false;
    return WaitUntil([&] {
        const auto state = CropState(window);
        if (printer.elapsed() >= 2000) {
            printer.restart();
            auto* page = window.GetPageWidgetForTest(QStringLiteral("crop"));
            auto* timer = page
                ? page->findChild<QTimer*>(QStringLiteral("crop-auto-preview-timer")) : nullptr;
            auto* feedback = page
                ? page->findChild<QLabel*>(QStringLiteral("moduleFeedback")) : nullptr;
            std::cout << "STAGE15_5 PREVIEW_WAIT ms=" << clock.elapsed()
                      << " timer=" << (timer && timer->isActive() ? 1 : 0)
                      << " feedback="
                      << (feedback ? feedback->text().toStdString() : std::string())
                      << " head=" << state.value(QStringLiteral("appliedHead")).toString().toStdString()
                      << " rendered="
                      << state.value(QStringLiteral("renderedHead")).toString().toStdString()
                      << " base="
                      << state.value(QStringLiteral("cropBaseNode")).toString().toStdString()
                      << " busy=" << (state.value(QStringLiteral("isBusy")).toBool() ? 1 : 0)
                      << " problem="
                      << state.value(QStringLiteral("previewDisplayProblem")).toString().toStdString()
                      << " nodes=" << state.value(QStringLiteral("nodes")).toArray().size()
                      << std::endl;
            if (!dumped) {
                dumped = true;
                std::cout << "STAGE15_5 PREVIEW_STATE "
                          << QJsonDocument(state).toJson(QJsonDocument::Compact).toStdString()
                          << std::endl;
            }
        }
        if (state.value(QStringLiteral("isBusy")).toBool()) return false;
        const auto head = state.value(QStringLiteral("appliedHead")).toString();
        if (head.isEmpty() || head == previousHead) return false;
        if (head != state.value(QStringLiteral("renderedHead")).toString()) return false;
        for (const auto& value : state.value(QStringLiteral("nodes")).toArray()) {
            const auto node = value.toObject();
            if (node.value(QStringLiteral("nodeId")).toString() != head) continue;
            if (node.value(QStringLiteral("parentNodeId")).toString() != parentId) return false;
            if (nodeId) *nodeId = head;
            return true;
        }
        return false;
    }, timeoutMs);
}

BoxSpec MakeBoxSpec(const BottleContext& context, int index)
{
    BoxSpec spec;
    const double extentX = context.modelBounds[1] - context.modelBounds[0];
    const double extentY = context.modelBounds[3] - context.modelBounds[2];
    const double extentZ = context.modelBounds[5] - context.modelBounds[4];
    const double centerX = 0.5 * (context.modelBounds[0] + context.modelBounds[1]);
    const double centerY = 0.5 * (context.modelBounds[2] + context.modelBounds[3]);
    const double centerZ = 0.5 * (context.modelBounds[4] + context.modelBounds[5]);
    const std::array<double, 6> shiftsX{0.0, 2.0, -2.0, 3.0, 4.0, 5.0};
    const std::array<double, 6> shiftsY{0.0, -2.0, 2.0, -3.0, 3.0, -4.0};
    const std::array<double, 6> shiftsZ{0.0, 3.0, -3.0, 4.0, 5.0, 6.0};
    const std::array<double, 6> fractionsX{1.05, 1.10, 1.15, 1.20, 1.25, 0.95};
    const std::array<double, 6> fractionsY{1.03, 1.08, 1.13, 1.18, 1.23, 0.93};
    const std::array<double, 6> fractionsZ{1.02, 1.07, 1.12, 1.17, 1.22, 0.92};
    const std::array<double, 6> angleX{8.0, 12.0, 18.0, 24.0, 30.0, 32.0};
    const std::array<double, 6> angleY{0.0, 8.0, 14.0, 18.0, 22.0, 24.0};
    const std::array<double, 6> angleZ{0.0, 0.0, 10.0, 16.0, 20.0, 24.0};
    spec.center = {centerX + shiftsX[index], centerY + shiftsY[index],
        centerZ + shiftsZ[index]};
    spec.size = {extentX * fractionsX[index], extentY * fractionsY[index],
        extentZ * fractionsZ[index]};
    spec.angles = {angleX[index], angleY[index], angleZ[index]};
    return spec;
}

bool InvokePreviewMenu(TestWindow& window, const QString& nodeId, const QString& actionText,
    Stage15_5Case& test, const QString& shotPath = QString())
{
    auto* item = FindPreviewItem(window, nodeId);
    if (!item) {
        test.Check(false, QStringLiteral("preview-item-missing ") + nodeId);
        return false;
    }
    bool found = false;
    const bool handled = OpenTreeMenu(window, item, [&](QMenu& menu) {
        const auto texts = MenuActionTexts(menu);
        found = texts.contains(actionText);
        if (!found) return true;
        if (!shotPath.isEmpty()) {
            Stage15_5Shot shot;
            const bool saved = SaveMenuShot(&menu, shotPath, &shot);
            QString validate;
            const bool valid = saved && ValidateShotFile(shotPath, &shot, &validate);
            test.Check(valid, QStringLiteral("preview-menu-shot ") + validate);
            if (saved) {
                shot.note = QStringLiteral("crop preview menu");
                test.Note(QStringLiteral("menu-actions=%1").arg(texts.join(QLatin1Char('|'))));
            }
        }
        TriggerMenuAction(menu, actionText);
        return true;
    });
    test.Check(handled && found,
        QStringLiteral("menu-action=%1 handled=%2 found=%3")
            .arg(actionText).arg(handled ? 1 : 0).arg(found ? 1 : 0));
    return handled && found;
}

bool InvokeNodeMenu(TestWindow& window, QTreeWidgetItem* item, const QString& actionText,
    Stage15_5Case& test, QStringList* textsOut = nullptr)
{
    if (!item) return false;
    bool found = false;
    const bool handled = OpenTreeMenu(window, item, [&](QMenu& menu) {
        const auto texts = MenuActionTexts(menu);
        if (textsOut) *textsOut = texts;
        found = texts.contains(actionText);
        if (found) TriggerMenuAction(menu, actionText);
        return true;
    });
    return handled && found;
}

bool SetSliceCursor(TestWindow& window, const std::array<double, 3>& world, double tolerance)
{
    window.ShowPage(QStringLiteral("display"));
    Pump(200);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("display"));
    const auto session = window.GetSession();
    if (!page || !session) return false;
    static const char* const sliceFields[] = {"display-slice-x", "display-slice-y",
        "display-slice-z"};
    const auto initial = session->GetRenderViewState({std::string("slice-top-down")});
    // 三轴逐轴走真实编辑链（textEdited → editingFinished）并等待落位：
    // SetFieldText 只 setText，不更新 -aux 层号，DispatchSlice 会发旧坐标；
    // View.Cursor 在 <8ms 内并发也会被忙态拒绝。
    for (int axis = 0; axis < 3; ++axis) {
        if (initial && std::abs(initial->cursorWorld[axis] - world[axis]) <= 1.0e-6) {
            continue;
        }
        const QString field = QString::fromLatin1(sliceFields[axis]);
        auto* edit = page->findChild<QLineEdit*>(field);
        if (!edit) return false;
        edit->setText(QString::number(world[axis], 'g', 17));
        QMetaObject::invokeMethod(edit, "textEdited", Q_ARG(QString, edit->text()));
        QMetaObject::invokeMethod(edit, "editingFinished");
        const bool moved = WaitUntil([&] {
            const auto state = session->GetRenderViewState({std::string("slice-top-down")});
            return state && std::abs(state->cursorWorld[axis] - world[axis]) <= tolerance;
        }, 30000);
        if (!moved) return false;
        (void)WaitUiSettled(window, 30000);
    }
    return WaitUntil([&] {
        const auto state = session->GetRenderViewState({std::string("slice-top-down")});
        if (!state) return false;
        for (int axis = 0; axis < 3; ++axis)
            if (std::abs(state->cursorWorld[axis] - world[axis]) > tolerance) return false;
        return true;
    }, 60000);
}

double PrimaryOpacity(TestWindow& window)
{
    const auto session = window.GetSession();
    const auto state = session ? session->GetRenderViewState({std::string("primary-3d")})
                               : std::optional<HostRenderViewState>{};
    return state ? state->material.opacity : -1.0;
}

bool DisplayChecked(TestWindow& window, const char* name, bool* checked)
{
    auto* page = window.GetPageWidgetForTest(QStringLiteral("display"));
    auto* box = page ? page->findChild<QCheckBox*>(QString::fromLatin1(name)) : nullptr;
    if (!box || !checked) return false;
    *checked = box->isChecked();
    return true;
}

bool WaitLayerState(TestWindow& window, bool contentVisible, bool surface3DVisible, int timeoutMs)
{
    return WaitUntil([&] {
        bool content = false;
        bool surface = false;
        if (!DisplayChecked(window, "layer-content", &content)) return false;
        if (!DisplayChecked(window, "layer-surface-3d", &surface)) return false;
        const double opacity = PrimaryOpacity(window);
        if (content != contentVisible || surface != surface3DVisible) return false;
        if (contentVisible) return opacity > 0.0;
        return opacity <= 1.0e-9;
    }, timeoutMs);
}

bool WaitHostOpacityNonZero(TestWindow& window, int timeoutMs)
{
    return WaitUntil([&] {
        return PrimaryOpacity(window) > 0.0;
    }, timeoutMs);
}

struct SliceEvidence final {
    bool ok = false;
    int pixels = 0;
    QRect bbox;
    double overImage = 0.0;
    double chromatic = 0.0;
    QString detail;
};

SliceEvidence AnalyzeSlice(TestWindow& window, const QString& viewId, const QString& roiName,
    Stage15_5Case& test, double minOverImage = 0.25, double minChromatic = 0.60)
{
    SliceEvidence evidence;
    auto* roiItem = FindRoiItem(window, roiName);
    if (!roiItem) {
        evidence.detail = QStringLiteral("roi-item-missing");
        return evidence;
    }
    if (roiItem->checkState(0) != Qt::Checked) {
        roiItem->setCheckState(0, Qt::Checked);
        WaitUiSettled(window, 30000);
    }
    WaitUiSettled(window, 30000);
    const QImage withRoi = GrabView(window, viewId);
    roiItem = FindRoiItem(window, roiName);
    if (roiItem) roiItem->setCheckState(0, Qt::Unchecked);
    WaitUiSettled(window, 30000);
    const QImage withoutRoi = GrabView(window, viewId);
    roiItem = FindRoiItem(window, roiName);
    if (roiItem) roiItem->setCheckState(0, Qt::Checked);
    WaitUiSettled(window, 30000);
    if (withRoi.isNull() || withoutRoi.isNull() || withRoi.size() != withoutRoi.size()) {
        evidence.detail = QStringLiteral("frames-invalid");
        return evidence;
    }
    int minX = withRoi.width();
    int minY = withRoi.height();
    int maxX = -1;
    int maxY = -1;
    int overImage = 0;
    int chromatic = 0;
    for (int y = 0; y < withRoi.height(); ++y) {
        const auto* current = reinterpret_cast<const QRgb*>(withRoi.constScanLine(y));
        const auto* baseline = reinterpret_cast<const QRgb*>(withoutRoi.constScanLine(y));
        for (int x = 0; x < withRoi.width(); ++x) {
            const int distance = std::abs(qRed(current[x]) - qRed(baseline[x]))
                + std::abs(qGreen(current[x]) - qGreen(baseline[x]))
                + std::abs(qBlue(current[x]) - qBlue(baseline[x]));
            if (distance <= 24) continue;
            ++evidence.pixels;
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
            if (qGray(baseline[x]) > 32) ++overImage;
            const int maximum = std::max({qRed(current[x]), qGreen(current[x]),
                qBlue(current[x])});
            const int minimum = std::min({qRed(current[x]), qGreen(current[x]),
                qBlue(current[x])});
            if (maximum - minimum > 30) ++chromatic;
        }
    }
    if (maxX >= minX && maxY >= minY) {
        evidence.bbox = QRect(QPoint(minX, minY), QPoint(maxX, maxY));
    }
    evidence.overImage = evidence.pixels > 0 ? double(overImage) / evidence.pixels : 0.0;
    evidence.chromatic = evidence.pixels > 0 ? double(chromatic) / evidence.pixels : 0.0;
    const double widthFraction = withRoi.width() > 0
        ? double(evidence.bbox.width()) / withRoi.width() : 0.0;
    const double heightFraction = withRoi.height() > 0
        ? double(evidence.bbox.height()) / withRoi.height() : 0.0;
    evidence.ok = evidence.pixels > 250 && evidence.chromatic > minChromatic
        && evidence.overImage > minOverImage
        && widthFraction > 0.15 && heightFraction > 0.15;
    evidence.detail = QStringLiteral("%1 pixels=%2 bbox=%3 overImage=%4 chroma=%5")
        .arg(viewId).arg(evidence.pixels).arg(RectText(evidence.bbox))
        .arg(evidence.overImage, 0, 'f', 2).arg(evidence.chromatic, 0, 'f', 2);
    test.Check(evidence.ok, evidence.detail);
    return evidence;
}

QString SliceCompositePath(const QString& outputDir, const QString& suffix,
    const QString& name)
{
    return QDir(outputDir).filePath(QStringLiteral("%1-%2.png").arg(name, suffix));
}

bool SaveCompositeShot(Stage15_5Case& test, Stage15_5Recorder& recorder, TestWindow& window,
    const QString& path, const QString& note)
{
    const double dpr = window.devicePixelRatioF();
    const int width = qRound(window.width() * dpr);
    const int height = qRound(window.height() * dpr);
    Stage15_5Shot shot;
    const bool saved = SaveWindowShot(window, path, width, height, &shot);
    QString validate;
    const bool valid = saved && ValidateShotFile(path, &shot, &validate);
    test.Check(valid, QStringLiteral("shot=%1 %2").arg(QFileInfo(path).fileName(), validate));
    if (saved) {
        shot.note = note;
        recorder.AddShot(shot);
    }
    return valid;
}

struct ShellAnalysis final {
    bool ok = false;
    int polygons = 0;
    int capTotal = 0;
    std::array<int, 6> caps{};
    // 每个域面有效 cap 三角形的质心（仅用于近景相机对焦，不参与法向断言）。
    std::array<std::array<double, 3>, 6> capFocus{};
    std::array<bool, 6> hasCapFocus{};
    QString detail;
};

ShellAnalysis AnalyzeShell(TestWindow& window, const BottleContext& context,
    Stage15_5Case& test)
{
    ShellAnalysis analysis;
    auto* renderer = window.GetRenderer(QStringLiteral("primary-3d"));
    if (!renderer) {
        analysis.detail = QStringLiteral("primary-3d-missing");
        return analysis;
    }
    QString classNames;
    int visibleCount = 0;
    vtkPolyData* mesh = nullptr;
    const bool found = WaitUntil([&] {
        mesh = FindActorMesh(renderer, QStringLiteral("RoiShellActor"), &classNames,
            &visibleCount);
        return mesh && mesh->GetNumberOfPolys() > 0;
    }, 120000);
    test.Check(found, QStringLiteral("shell-mesh props=%1 visible=%2")
        .arg(classNames).arg(visibleCount));
    if (!found) {
        analysis.detail = QStringLiteral("shell-mesh-missing");
        return analysis;
    }
    analysis.polygons = int(mesh->GetNumberOfPolys());
    const double tolerance = std::max(1.0e-3,
        1.0e-5 * std::abs(context.worldBounds[1] - context.worldBounds[0])
        + 1.0e-5 * std::abs(context.worldBounds[3] - context.worldBounds[2])
        + 1.0e-5 * std::abs(context.worldBounds[5] - context.worldBounds[4]));
    bool boundsOk = true;
    for (int axis = 0; axis < 3; ++axis) {
        const double minimum = context.worldBounds[axis * 2];
        const double maximum = context.worldBounds[axis * 2 + 1];
        const double meshMinimum = mesh->GetBounds()[axis * 2];
        const double meshMaximum = mesh->GetBounds()[axis * 2 + 1];
        if (meshMinimum < minimum - tolerance || meshMaximum > maximum + tolerance)
            boundsOk = false;
    }
    test.Check(boundsOk, QStringLiteral("shell-bounds mesh=%1/%2 %3/%4 %5/%6 domain=%7/%8 %9/%10 %11/%12")
        .arg(mesh->GetBounds()[0]).arg(mesh->GetBounds()[1])
        .arg(mesh->GetBounds()[2]).arg(mesh->GetBounds()[3])
        .arg(mesh->GetBounds()[4]).arg(mesh->GetBounds()[5])
        .arg(context.worldBounds[0]).arg(context.worldBounds[1])
        .arg(context.worldBounds[2]).arg(context.worldBounds[3])
        .arg(context.worldBounds[4]).arg(context.worldBounds[5]));
    auto* points = mesh->GetPoints();
    auto* cells = mesh->GetPolys();
    if (!points || !cells) {
        analysis.detail = QStringLiteral("shell-polygons-missing");
        return analysis;
    }
    int badNormals = 0;
    int checkedNormals = 0;
    int badPointNormals = 0;
    int badSliver = 0;
    int badSolid = 0;
    int badAxisPoint = 0;
    int badRotatedPoint = 0;
    std::array<int, 6> faceTotal{};
    std::array<int, 6> faceBadCell{};
    std::array<int, 6> faceBadPoint{};
    std::array<std::array<double, 3>, 6> capSums{};
    std::array<int, 6> capCounts{};
    const char* faceNames[] = {"-X", "+X", "-Y", "+Y", "-Z", "+Z"};
    vtkDataArray* pointNormals = mesh->GetPointData()
        ? mesh->GetPointData()->GetNormals() : nullptr;
    const vtkIdType cellCount = cells->GetNumberOfCells();
    for (vtkIdType cellId = 0; cellId < cellCount; ++cellId) {
        vtkIdType cellSize = 0;
        const vtkIdType* ids = nullptr;
        cells->GetCellAtId(cellId, cellSize, ids);
        if (!ids || cellSize < 3) continue;
        std::array<double, 3> first{};
        std::array<double, 3> second{};
        std::array<double, 3> third{};
        points->GetPoint(ids[0], first.data());
        points->GetPoint(ids[1], second.data());
        points->GetPoint(ids[2], third.data());
        const std::array<double, 3> edgeA{second[0] - first[0], second[1] - first[1],
            second[2] - first[2]};
        const std::array<double, 3> edgeB{third[0] - first[0], third[1] - first[1],
            third[2] - first[2]};
        const std::array<double, 3> normal{
            edgeA[1] * edgeB[2] - edgeA[2] * edgeB[1],
            edgeA[2] * edgeB[0] - edgeA[0] * edgeB[2],
            edgeA[0] * edgeB[1] - edgeA[1] * edgeB[0]};
        const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1]
            + normal[2] * normal[2]);
        if (length <= 1.0e-12) continue;
        const std::array<double, 3> edgeC{second[0] - third[0], second[1] - third[1],
            second[2] - third[2]};
        const double edgeALength = std::sqrt(edgeA[0] * edgeA[0] + edgeA[1] * edgeA[1]
            + edgeA[2] * edgeA[2]);
        const double edgeBLength = std::sqrt(edgeB[0] * edgeB[0] + edgeB[1] * edgeB[1]
            + edgeB[2] * edgeB[2]);
        const double edgeCLength = std::sqrt(edgeC[0] * edgeC[0] + edgeC[1] * edgeC[1]
            + edgeC[2] * edgeC[2]);
        const double maxEdge = std::max({edgeALength, edgeBLength, edgeCLength});
        // 薄片判定：面积（|cross|/2）相对最长边平方小于 1e-2，几何法向由舍入噪声主导。
        const bool sliver = maxEdge > 0.0 && length < 1.0e-2 * maxEdge * maxEdge;
        double pointAverage[3]{};
        if (pointNormals) {
            for (int corner = 0; corner < 3; ++corner) {
                double value[3]{};
                pointNormals->GetTuple(ids[corner], value);
                for (int axis = 0; axis < 3; ++axis) pointAverage[axis] += value[axis] / 3.0;
            }
        }
        for (int axis = 0; axis < 3; ++axis) {
            const double minimum = context.worldBounds[axis * 2];
            const double maximum = context.worldBounds[axis * 2 + 1];
            for (const bool maximumFace : {false, true}) {
                const double plane = maximumFace ? maximum : minimum;
                bool onPlane = true;
                for (vtkIdType index = 0; index < cellSize; ++index) {
                    double point[3]{};
                    points->GetPoint(ids[index], point);
                    if (std::abs(point[axis] - plane) > tolerance) onPlane = false;
                }
                if (!onPlane) continue;
                const int face = axis * 2 + (maximumFace ? 1 : 0);
                ++analysis.caps[face];
                ++analysis.capTotal;
                ++faceTotal[face];
                const double outward = maximumFace ? 1.0 : -1.0;
                const bool cellBad = normal[axis] * outward <= 0.0;
                const bool pointBad = pointNormals && pointAverage[axis] * outward <= 0.0;
                if (cellBad) {
                    ++badNormals;
                    ++faceBadCell[face];
                    if (sliver) ++badSliver;
                    else ++badSolid;
                    const double otherAxis = std::max(std::abs(pointAverage[(axis + 1) % 3]),
                        std::abs(pointAverage[(axis + 2) % 3]));
                    const bool axisAligned = pointNormals && otherAxis <= 1.0e-3
                        && std::abs(std::abs(pointAverage[axis]) - 1.0) <= 1.0e-3;
                    if (axisAligned) ++badAxisPoint;
                    else ++badRotatedPoint;
                }
                if (pointBad) {
                    ++badPointNormals;
                    ++faceBadPoint[face];
                }
                if (!sliver) {
                    for (int part = 0; part < 3; ++part) {
                        capSums[face][part] +=
                            (first[part] + second[part] + third[part]) / 3.0;
                    }
                    ++capCounts[face];
                }
                ++checkedNormals;
            }
        }
    }
    for (int face = 0; face < 6; ++face) {
        if (capCounts[face] <= 0) continue;
        for (int part = 0; part < 3; ++part) {
            analysis.capFocus[face][part] = capSums[face][part] / capCounts[face];
        }
        analysis.hasCapFocus[face] = true;
    }
    for (int face = 0; face < 6; ++face) {
        std::cout << "STAGE15_5 SHELL_FACE face=" << faceNames[face]
                  << " total=" << faceTotal[face] << " badCell=" << faceBadCell[face]
                  << " badPoint=" << faceBadPoint[face] << std::endl;
    }
    std::cout << "STAGE15_5 SHELL_NORMALS checked=" << checkedNormals
              << " badCell=" << badNormals << " badPoint=" << badPointNormals
              << " badSliver=" << badSliver << " badSolid=" << badSolid
              << " badAxisPoint=" << badAxisPoint
              << " badRotatedPoint=" << badRotatedPoint
              << " pointNormals=" << (pointNormals ? 1 : 0) << std::endl;
    test.Check(analysis.capTotal > 0, QStringLiteral("domain-caps total=%1 caps=%2")
        .arg(analysis.capTotal).arg(analysis.caps[0]).arg(analysis.caps[1])
        .arg(analysis.caps[2]).arg(analysis.caps[3]).arg(analysis.caps[4])
        .arg(analysis.caps[5]));
    test.Check(badNormals == 0 && badPointNormals == 0,
        QStringLiteral("cap-normals checked=%1 bad=%2 pointBad=%3")
            .arg(checkedNormals).arg(badNormals).arg(badPointNormals));
    bool touchedOk = true;
    for (int axis = 0; axis < 3; ++axis) {
        for (const bool maximumFace : {false, true}) {
            const double plane = context.worldBounds[axis * 2 + (maximumFace ? 1 : 0)];
            const bool touched = std::abs(mesh->GetBounds()[axis * 2 + (maximumFace ? 1 : 0)]
                - plane) <= tolerance;
            const int cap = analysis.caps[axis * 2 + (maximumFace ? 1 : 0)];
            if (touched && cap == 0) touchedOk = false;
        }
    }
    test.Check(touchedOk, QStringLiteral("touched-faces-have-caps"));
    analysis.ok = boundsOk && analysis.capTotal > 0 && badNormals == 0
        && badPointNormals == 0 && touchedOk;
    analysis.detail = QStringLiteral("polys=%1 caps=%2 total=%3")
        .arg(analysis.polygons).arg(analysis.capTotal).arg(analysis.caps[0]);
    return analysis;
}

bool AimCameraAtCapCorner(TestWindow& window, const BottleContext& context,
    const ShellAnalysis& analysis)
{
    auto* renderer = window.GetRenderer(QStringLiteral("primary-3d"));
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return false;
    int faceIndex = -1;
    for (int index = 0; index < 6; ++index)
        if (analysis.caps[index] > 0) {
            faceIndex = index;
            break;
        }
    if (faceIndex < 0) return false;
    const int axis = faceIndex / 2;
    const bool maximumFace = (faceIndex % 2) == 1;
    // 选中面上取离真实 cap 质心最近的域 90° 角点；焦点向 cap 质心加权，
    // 保证旋转盒切出的斜盖落在视口中心，相机仍沿该角三向外侧斜看。
    const bool hasFocus = analysis.hasCapFocus[faceIndex];
    std::array<double, 3> capFocus{};
    if (hasFocus) {
        capFocus = analysis.capFocus[faceIndex];
    }
    std::array<double, 3> corner{};
    for (int index = 0; index < 3; ++index) {
        if (index == axis) {
            corner[index] = context.worldBounds[index * 2 + (maximumFace ? 1 : 0)];
        } else if (hasFocus) {
            const double minimum = context.worldBounds[index * 2];
            const double maximum = context.worldBounds[index * 2 + 1];
            corner[index] = std::abs(capFocus[index] - minimum)
                    <= std::abs(capFocus[index] - maximum)
                ? minimum : maximum;
        } else {
            corner[index] = context.worldBounds[index * 2 + 1];
        }
    }
    std::array<double, 3> focal = corner;
    if (hasFocus) {
        for (int index = 0; index < 3; ++index) {
            focal[index] = 0.5 * corner[index] + 0.5 * capFocus[index];
        }
    }
    std::array<double, 3> diagonal{0.0, 0.0, 0.0};
    for (int index = 0; index < 3; ++index) {
        diagonal[index] = index == axis ? (maximumFace ? 1.0 : -1.0) : 1.0;
    }
    const double diagonalLength = std::sqrt(diagonal[0] * diagonal[0]
        + diagonal[1] * diagonal[1] + diagonal[2] * diagonal[2]);
    const double extent = std::max({std::abs(context.worldBounds[1]
            - context.worldBounds[0]), std::abs(context.worldBounds[3]
            - context.worldBounds[2]), std::abs(context.worldBounds[5]
            - context.worldBounds[4])});
    const double scale = 0.45 * extent;
    camera->SetFocalPoint(focal[0], focal[1], focal[2]);
    camera->SetPosition(focal[0] + diagonal[0] / diagonalLength * scale,
        focal[1] + diagonal[1] / diagonalLength * scale,
        focal[2] + diagonal[2] / diagonalLength * scale);
    camera->SetViewUp(0.0, 0.0, 1.0);
    camera->ParallelProjectionOn();
    camera->SetParallelScale(0.12 * extent);
    // 近景相机必须重算裁剪面：沿用全瓶视角的近裁剪面会把整瓶几何全部裁掉。
    renderer->ResetCameraClippingRange();
    if (auto* window3d = window.GetRenderWindow(QStringLiteral("primary-3d"))) {
        window3d->Render();
    }
    Pump(500);
    return true;
}

bool RunSurfaceFormal(TestWindow& window, Stage15_5Case& test, QString* failure)
{
    window.ShowPage(QStringLiteral("surface"));
    Pump(600);
    auto* run = window.findChild<QAbstractButton*>(QStringLiteral("surface-run"));
    const bool enabled = run && WaitUntil([run] {
        return run->isEnabled();
    }, 60000);
    if (!enabled) {
        if (failure) *failure = QStringLiteral("surface-run-disabled");
        return false;
    }
    run->click();
    Pump(200);
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < kWaitComputeMs) {
        const auto state = SurfaceState(window);
        const bool busy = state.value(QStringLiteral("isBusy")).toBool();
        const auto mesh = state.value(QStringLiteral("formalMesh")).toString();
        if (!busy && !mesh.isEmpty() && state.value(QStringLiteral("isFormalCurrent")).toBool())
            return true;
        const auto error = state.value(QStringLiteral("error")).toString();
        const int failureReason = state.value(QStringLiteral("failureReason")).toInt();
        if (!busy && (!error.isEmpty() || failureReason != 0)) {
            if (failure) *failure = error.isEmpty()
                ? QStringLiteral("failureReason=%1").arg(failureReason) : error;
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        QThread::msleep(20);
    }
    if (failure) *failure = QStringLiteral("surface-timeout");
    return false;
}

bool CreatePreviewChain(TestWindow& window, PrototypePage* page, BottleContext& context,
    Stage15_5Case& test)
{
    // 即时步骤日志：预览链卡住时可直接定位到 index/阶段与观察状态。
    const auto logStep = [&](int index, const char* stage, qint64 elapsedMs) {
        const auto state = CropState(window);
        auto* timer = page->findChild<QTimer*>(QStringLiteral("crop-auto-preview-timer"));
        auto* feedback = page->findChild<QLabel*>(QStringLiteral("moduleFeedback"));
        std::cout << "STAGE15_5 PREVIEW index=" << (index + 1)
                  << " stage=" << stage << " ms=" << elapsedMs
                  << " timer=" << (timer && timer->isActive() ? 1 : 0)
                  << " retry=" << (page->HasLiveCropRetryCallbacksForTest() ? 1 : 0)
                  << " head=" << state.value(QStringLiteral("appliedHead")).toString().toStdString()
                  << " rendered=" << state.value(QStringLiteral("renderedHead")).toString().toStdString()
                  << " base=" << state.value(QStringLiteral("cropBaseNode")).toString().toStdString()
                  << " busy=" << (state.value(QStringLiteral("isBusy")).toBool() ? 1 : 0)
                  << " problem="
                  << state.value(QStringLiteral("previewDisplayProblem")).toString().toStdString()
                  << " feedback="
                  << (feedback ? feedback->text().toStdString() : std::string()) << std::endl;
    };
    QString base = context.rootNodeId;
    for (int index = 0; index < kPreviewCount; ++index) {
        QElapsedTimer stepClock;
        stepClock.start();
        logStep(index, "begin", 0);
        if (!ApplyBox(page, MakeBoxSpec(context, index))) {
            test.Check(false, QStringLiteral("apply-box-%1").arg(index + 1));
            return false;
        }
        logStep(index, "applied", stepClock.elapsed());
        QString nodeId;
        if (!WaitForPreview(window, base, base, &nodeId, kWaitComputeMs)) {
            const auto state = CropState(window);
            std::cout << "STAGE15_5 PREVIEW_TIMEOUT index=" << (index + 1)
                      << " state=" << QJsonDocument(state).toJson(QJsonDocument::Compact).toStdString()
                      << std::endl;
            test.Check(false, QStringLiteral("preview-%1-timeout").arg(index + 1));
            return false;
        }
        logStep(index, "preview-ready", stepClock.elapsed());
        window.RefreshObjects();
        Pump(250);
        auto* item = FindPreviewItem(window, nodeId);
        const QString title = item ? item->text(0) : QString();
        context.previews.append(PreviewInfo{nodeId, title});
        test.Check(title == QStringLiteral("裁切预览 %1").arg(index + 1),
            QStringLiteral("preview-%1 title=%2 node=%3")
                .arg(index + 1).arg(title, nodeId));
        if (!SelectPreview(window, nodeId, kWaitRenderMs)) {
            test.Check(false, QStringLiteral("preview-%1-select").arg(index + 1));
            return false;
        }
        logStep(index, "selected", stepClock.elapsed());
        // 选中预览节点会触发 Crop.Node + View.SetContentVisible 收口与页面 base 变更，
        // 页面在该状态落地时会结束页内草稿；必须等收口完成再改参数，否则新排定的
        // 自动预览会被迟到的 detachDraft 停掉且不再重排。
        if (!WaitUiSettled(window, 60000)) {
            test.Check(false, QStringLiteral("preview-%1-settle").arg(index + 1));
            return false;
        }
        logStep(index, "settled", stepClock.elapsed());
        base = nodeId;
    }
    return context.previews.size() == kPreviewCount;
}

void RunT1(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    const QString& node5 = context.previews[4].nodeId;
    if (!InvokePreviewMenu(window, node5, QStringLiteral("保存为 ROI"), test)) {
        test.Block(QStringLiteral("save-roi-menu-unavailable"));
        return;
    }
    const QString expected = QStringLiteral("裁切预览 5 ROI");
    const bool saved = WaitUntil([&] { return FindRoi(window, expected).has_value(); },
        kWaitRenderMs);
    test.Check(saved, QStringLiteral("roi-name=%1").arg(expected));
    if (!saved) return;
    context.roi5Name = expected;
    window.RefreshObjects();
    Pump(300);
    auto* roiItem = FindRoiItem(window, expected);
    test.Check(roiItem != nullptr, QStringLiteral("roi-tree-item"));
    const auto state = CropState(window);
    test.Check(state.value(QStringLiteral("appliedHead")).toString() == node5,
        QStringLiteral("appliedHead-after-save=%1 expected=%2")
            .arg(state.value(QStringLiteral("appliedHead")).toString(), node5));
    const auto roi = FindRoi(window, expected);
    if (!roi) return;
    test.Check(CountPrimitiveNodes(roi->definition) == 5,
        QStringLiteral("roi-primitives=%1 expected=5")
            .arg(CountPrimitiveNodes(roi->definition)));
    test.Check(GetRefText(roi->definition.source) == context.originalRevision,
        QStringLiteral("roi-source=%1").arg(GetRefText(roi->definition.source)));
    const std::array<double, 3> cursor{0.5 * (context.worldBounds[0]
            + context.worldBounds[1]),
        0.5 * (context.worldBounds[2] + context.worldBounds[3]),
        0.5 * (context.worldBounds[4] + context.worldBounds[5])};
    const double tolerance = 0.6 * std::max({0.2, context.worldBounds[1]
        - context.worldBounds[0], context.worldBounds[3] - context.worldBounds[2],
        context.worldBounds[5] - context.worldBounds[4]});
    test.Check(SetSliceCursor(window, cursor, tolerance), QStringLiteral("cursor-set"));
    WaitUiSettled(window, 60000);
    QList<SliceEvidence> evidence;
    evidence << AnalyzeSlice(window, QStringLiteral("slice-top-down"), expected, test);
    evidence << AnalyzeSlice(window, QStringLiteral("slice-front-back"), expected, test);
    evidence << AnalyzeSlice(window, QStringLiteral("slice-left-right"), expected, test);
    int passing = 0;
    for (const auto& entry : evidence)
        if (entry.ok) ++passing;
    test.Check(passing == 3, QStringLiteral("slices-passing=%1/3").arg(passing));
    Stage15_5Shot shot;
    const QString path = SliceCompositePath(outputDir, suffix, QStringLiteral("roi-slices"));
    if (SaveSliceComposite(window, {QStringLiteral("slice-top-down"),
            QStringLiteral("slice-front-back"), QStringLiteral("slice-left-right")}, path,
            &shot)) {
        QString validate;
        const bool valid = ValidateShotFile(path, &shot, &validate);
        test.Check(valid, QStringLiteral("slices-shot ") + validate);
        shot.note = QStringLiteral("XY/XZ/YZ ROI outline at ROI5");
        recorder.AddShot(shot);
    } else {
        test.Check(false, QStringLiteral("slices-shot-save"));
    }
}

void RunT2(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    const QString& node5 = context.previews[4].nodeId;
    const QString& node6 = context.previews[5].nodeId;
    if (!SelectPreview(window, node5, kWaitRenderMs)) {
        test.Check(false, QStringLiteral("select-preview5"));
        return;
    }
    WaitUiSettled(window, 60000);
    QList<SliceEvidence> preview5;
    preview5 << AnalyzeSlice(window, QStringLiteral("slice-top-down"), context.roi5Name, test);
    preview5 << AnalyzeSlice(window, QStringLiteral("slice-front-back"), context.roi5Name, test);
    preview5 << AnalyzeSlice(window, QStringLiteral("slice-left-right"), context.roi5Name, test);
    int passing5 = 0;
    for (const auto& entry : preview5)
        if (entry.ok) ++passing5;
    test.Check(passing5 == 3, QStringLiteral("preview5-passing=%1/3").arg(passing5));
    Stage15_5Shot shot5;
    const QString path5 = SliceCompositePath(outputDir, suffix,
        QStringLiteral("roi-slices-preview5"));
    if (SaveSliceComposite(window, {QStringLiteral("slice-top-down"),
            QStringLiteral("slice-front-back"), QStringLiteral("slice-left-right")}, path5,
            &shot5)) {
        QString validate;
        test.Check(ValidateShotFile(path5, &shot5, &validate),
            QStringLiteral("preview5-shot ") + validate);
        shot5.note = QStringLiteral("preview5 slices");
        recorder.AddShot(shot5);
    }
    test.Check(SetPreviewCheck(window, node6, true, kWaitRenderMs),
        QStringLiteral("check-preview6"));
    WaitUiSettled(window, 60000);
    QList<SliceEvidence> preview6;
    preview6 << AnalyzeSlice(window, QStringLiteral("slice-top-down"), context.roi5Name, test,
        0.05, 0.85);
    preview6 << AnalyzeSlice(window, QStringLiteral("slice-front-back"), context.roi5Name, test,
        0.05, 0.85);
    preview6 << AnalyzeSlice(window, QStringLiteral("slice-left-right"), context.roi5Name, test,
        0.05, 0.85);
    int passing6 = 0;
    for (const auto& entry : preview6)
        if (entry.ok) ++passing6;
    test.Check(passing6 == 3, QStringLiteral("preview6-passing=%1/3").arg(passing6));
    // 预览 6 裁掉边缘暗背景后 overImage 会下降，但轮廓几何必须与预览 5 逐切片一致。
    for (int index = 0; index < preview6.size() && index < preview5.size(); ++index) {
        const auto& current = preview6[index];
        const auto& previous = preview5[index];
        const double pixelRatio = previous.pixels > 0
            ? double(current.pixels) / previous.pixels : 0.0;
        test.Check(pixelRatio >= 0.90 && pixelRatio <= 1.10,
            QStringLiteral("preview6-pixels-%1 current=%2 previous=%3 ratio=%4")
                .arg(index).arg(current.pixels).arg(previous.pixels)
                .arg(pixelRatio, 0, 'f', 3));
        const bool bboxValid = !current.bbox.isEmpty() && !previous.bbox.isEmpty();
        const bool bboxClose = bboxValid
            && std::abs(current.bbox.x() - previous.bbox.x()) <= 2
            && std::abs(current.bbox.y() - previous.bbox.y()) <= 2
            && std::abs(current.bbox.width() - previous.bbox.width()) <= 4
            && std::abs(current.bbox.height() - previous.bbox.height()) <= 4;
        test.Check(bboxClose, QStringLiteral("preview6-bbox-%1 current=%2 previous=%3")
            .arg(index).arg(RectText(current.bbox), RectText(previous.bbox)));
    }
    Stage15_5Shot shot6;
    const QString path6 = SliceCompositePath(outputDir, suffix,
        QStringLiteral("roi-slices-preview6"));
    if (SaveSliceComposite(window, {QStringLiteral("slice-top-down"),
            QStringLiteral("slice-front-back"), QStringLiteral("slice-left-right")}, path6,
            &shot6)) {
        QString validate;
        test.Check(ValidateShotFile(path6, &shot6, &validate),
            QStringLiteral("preview6-shot ") + validate);
        shot6.note = QStringLiteral("preview6 slices");
        recorder.AddShot(shot6);
    }
    test.Check(SelectPreview(window, node5, kWaitRenderMs),
        QStringLiteral("restore-preview5"));
}

void RunT3(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    // 近景相机是临时状态：T3 内保存并在末尾完整恢复，避免把近裁剪面带进 T4。
    auto* renderer3d = window.GetRenderer(QStringLiteral("primary-3d"));
    auto* camera3d = renderer3d ? renderer3d->GetActiveCamera() : nullptr;
    std::array<double, 3> savedPosition{};
    std::array<double, 3> savedFocal{};
    std::array<double, 3> savedUp{};
    bool savedParallel = false;
    double savedScale = 0.0;
    double savedAngle = 0.0;
    if (camera3d) {
        camera3d->GetPosition(savedPosition.data());
        camera3d->GetFocalPoint(savedFocal.data());
        camera3d->GetViewUp(savedUp.data());
        savedParallel = camera3d->GetParallelProjection() != 0;
        savedScale = camera3d->GetParallelScale();
        savedAngle = camera3d->GetViewAngle();
    }
    auto* roiItem = FindRoiItem(window, context.roi5Name);
    if (roiItem && roiItem->checkState(0) != Qt::Checked)
        roiItem->setCheckState(0, Qt::Checked);
    WaitUiSettled(window, 120000);
    const ShellAnalysis analysis = AnalyzeShell(window, context, test);
    if (!analysis.ok) {
        test.Block(QStringLiteral("shell-analysis-incomplete"));
        return;
    }
    test.Check(AimCameraAtCapCorner(window, context, analysis),
        QStringLiteral("camera-closeup"));
    bool content = true;
    DisplayChecked(window, "layer-content", &content);
    if (content) {
        auto* page = window.GetPageWidgetForTest(QStringLiteral("display"));
        if (page) page->SetFieldChecked(QStringLiteral("layer-content"), false);
        Pump(300);
        WaitUiSettled(window, 60000);
    }
    // 关闭体内容后重新确认近景裁剪面，再抓壳体近景。
    if (renderer3d) {
        renderer3d->ResetCameraClippingRange();
    }
    if (auto* window3d = window.GetRenderWindow(QStringLiteral("primary-3d"))) {
        window3d->Render();
    }
    Pump(200);
    Stage15_5Shot shot;
    const QString path = SliceCompositePath(outputDir, suffix, QStringLiteral("roi-shell"));
    auto* widget = window.findChild<QVTKOpenGLNativeWidget*>(QStringLiteral("primary3D"));
    const bool saved = widget && SaveWidgetShot(widget, path, &shot);
    QString validate;
    const bool valid = saved && ValidateShotFile(path, &shot, &validate);
    test.Check(valid, QStringLiteral("shell-shot ") + validate);
    if (saved) {
        shot.note = QStringLiteral("3D domain cap close-up");
        recorder.AddShot(shot);
    }
    SaveCompositeShot(test, recorder, window,
        SliceCompositePath(outputDir, suffix, QStringLiteral("roi-shell-window")),
        QStringLiteral("3D shell full window"));
    if (camera3d) {
        camera3d->SetPosition(savedPosition.data());
        camera3d->SetFocalPoint(savedFocal.data());
        camera3d->SetViewUp(savedUp.data());
        camera3d->SetParallelProjection(savedParallel ? 1 : 0);
        camera3d->SetParallelScale(savedScale);
        camera3d->SetViewAngle(savedAngle);
    }
    if (renderer3d) {
        renderer3d->ResetCameraClippingRange();
    }
    if (auto* window3d = window.GetRenderWindow(QStringLiteral("primary-3d"))) {
        window3d->Render();
    }
    auto* page = window.GetPageWidgetForTest(QStringLiteral("display"));
    if (content && page) {
        page->SetFieldChecked(QStringLiteral("layer-content"), true);
        const bool restoredOpacity = WaitHostOpacityNonZero(window, 60000);
        const double restoredValue = PrimaryOpacity(window);
        test.Check(restoredOpacity,
            QStringLiteral("t3-restored-opacity=%1").arg(restoredValue));
    }
    // 必须等 View.SetContentVisible 收口，避免 T4 的裁切 shader 提交等不到绘制。
    if (!WaitUiSettled(window, 60000)) {
        test.Check(false, QStringLiteral("t3-restored-settle"));
    }
}

void RunT4(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    const QString& node3 = context.previews[2].nodeId;
    const QString& node5 = context.previews[4].nodeId;
    test.Check(SelectPreview(window, node5, kWaitRenderMs), QStringLiteral("head-preview5"));
    auto* rootItem = FindCropOriginalItem(window);
    test.Check(rootItem != nullptr, QStringLiteral("crop-original-item"));
    if (rootItem) {
        QStringList rootTexts;
        const bool handled = OpenTreeMenu(window, rootItem, [&](QMenu& menu) {
            rootTexts = MenuActionTexts(menu);
            return true;
        });
        test.Check(handled, QStringLiteral("root-menu-open"));
        test.Check(!rootTexts.contains(QStringLiteral("保存为 ROI"))
                && !rootTexts.contains(QStringLiteral("生成新体数据对象")),
            QStringLiteral("root-menu-no-materialize actions=%1")
                .arg(rootTexts.join(QLatin1Char('|'))));
    }
    const QString menuShot = QDir(outputDir).filePath(
        QStringLiteral("menu-preview3-%1.png").arg(suffix));
    if (!InvokePreviewMenu(window, node3, QStringLiteral("保存为 ROI"), test, menuShot)) {
        test.Block(QStringLiteral("preview3-save-menu-unavailable"));
        return;
    }
    const QString expected = QStringLiteral("裁切预览 3 ROI");
    const bool saved = WaitUntil([&] { return FindRoi(window, expected).has_value(); },
        kWaitRenderMs);
    test.Check(saved, QStringLiteral("roi3-name=%1").arg(expected));
    if (!saved) return;
    context.roi3Name = expected;
    window.RefreshObjects();
    Pump(300);
    auto state = CropState(window);
    test.Check(state.value(QStringLiteral("appliedHead")).toString() == node3,
        QStringLiteral("appliedHead-stays-preview3=%1")
            .arg(state.value(QStringLiteral("appliedHead")).toString()));
    test.Check(state.value(QStringLiteral("renderedHead")).toString() == node3,
        QStringLiteral("renderedHead-preview3"));
    const auto roi = FindRoi(window, expected);
    if (!roi) return;
    test.Check(RoiName(*roi) != QStringLiteral("crop-roi"),
        QStringLiteral("name-not-internal"));
    test.Check(CountPrimitiveNodes(roi->definition) == 3,
        QStringLiteral("roi3-primitives=%1 expected=3")
            .arg(CountPrimitiveNodes(roi->definition)));
    const auto* last = LastPrimitiveNode(roi->definition);
    const auto operation = state.value(QStringLiteral("appliedOperation")).toObject();
    const auto matrix = operation.value(QStringLiteral("matrix")).toArray();
    test.Check(last && SameMatrix(last->primitive.localToSource, matrix, 1.0e-9),
        QStringLiteral("roi3-geometry-matches-preview3"));
    const QString second = QStringLiteral("裁切预览 3 ROI (2)");
    if (InvokePreviewMenu(window, node3, QStringLiteral("保存为 ROI"), test)) {
        const bool duplicated = WaitUntil([&] {
            return FindRoi(window, second).has_value();
        }, kWaitRenderMs);
        test.Check(duplicated, QStringLiteral("roi3-duplicate-name=%1").arg(second));
        if (duplicated) context.roi3DupName = second;
    }
}

QString FindCatalogResultForNode(TestWindow& window, const QString& nodeId,
    const QString& previousOutput)
{
    const auto state = CropState(window);
    for (const auto& value : state.value(QStringLiteral("catalogResults")).toArray()) {
        const auto entry = value.toObject();
        if (entry.value(QStringLiteral("node")).toString() != nodeId) continue;
        const auto output = entry.value(QStringLiteral("output")).toString();
        if (output.isEmpty() || output == previousOutput) continue;
        return output;
    }
    return {};
}

void RunT5(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const QString& node3 = context.previews[2].nodeId;
    const QString& node5 = context.previews[4].nodeId;
    const QString originalRevision = InputRevision(window);
    test.Check(SelectPreview(window, node5, kWaitRenderMs), QStringLiteral("head-preview5"));
    auto* page = window.GetPageWidgetForTest(QStringLiteral("crop"));
    const auto roi3 = FindRoi(window, context.roi3Name);
    const QString roi3Ref = roi3 ? GetRefText(roi3->revision) : QString();
    test.Check(!roi3Ref.isEmpty(), QStringLiteral("roi3-ref=%1").arg(roi3Ref));
    test.Check(page && !roi3Ref.isEmpty()
            && page->SetFieldText(QStringLiteral("crop-region"), roi3Ref),
        QStringLiteral("residual-input-roi-set ref=%1").arg(roi3Ref));
    const QString catalogBefore = FindCatalogResultForNode(window, node3, QString());
    if (!InvokePreviewMenu(window, node3, QStringLiteral("生成新体数据对象"), test)) {
        test.Block(QStringLiteral("build-result-menu-unavailable"));
        return;
    }
    QString output = FindCatalogResultForNode(window, node3, catalogBefore);
    const bool published = WaitUntil([&] {
        const auto state = CropState(window);
        if (state.value(QStringLiteral("isBusy")).toBool()) return false;
        output = FindCatalogResultForNode(window, node3, catalogBefore);
        return !output.isEmpty();
    }, kWaitComputeMs);
    test.Check(published, QStringLiteral("result3-published output=%1").arg(output));
    if (!published) return;
    context.result3Output = output;
    test.Check(InputRevision(window) == originalRevision,
        QStringLiteral("input-unchanged=%1").arg(InputRevision(window)));
    // bac02448 后节点动作成功即由 Manual 调 Observe(true) 重建场景节点；
    // 这里保持停留在 display 页，只刷新对象树并等待 crop-result 自动出现。
    window.RefreshObjects();
    Pump(300);
    auto* resultItem = FindCropResultItem(window, output);
    for (int attempt = 0; !resultItem && attempt < 40; ++attempt) {
        Pump(100);
        window.RefreshObjects();
        resultItem = FindCropResultItem(window, output);
    }
    if (!resultItem) {
        DumpCropTree(window, output);
    }
    test.Check(resultItem != nullptr, QStringLiteral("result3-tree-item"));
    if (resultItem) {
        const auto node = TreeNode(resultItem);
        test.Check(node.value(QStringLiteral("node")).toString() == node3,
            QStringLiteral("result3-node=%1 expected=%2")
                .arg(node.value(QStringLiteral("node")).toString(), node3));
    }
    if (resultItem) {
        resultItem->setCheckState(0, Qt::Checked);
        const bool inputSwitched = WaitUntil([&] { return InputRevision(window) == output; },
            kWaitRenderMs);
        test.Check(inputSwitched, QStringLiteral("result3-as-input=%1").arg(output));
        const auto session = window.GetSession();
        // volume 行只有在 primary-3d 的渲染修订追平输入后才带 SetVolumeVisible，
        // 右键菜单的“隐藏/显示当前三维体数据”依赖该动作先就绪。
        const bool viewRevision = WaitUntil([&] {
            const auto view = session
                ? session->GetRenderViewState({std::string("primary-3d")})
                : std::optional<HostRenderViewState>{};
            return view && GetRefText(view->dataRevision) == output;
        }, kWaitRenderMs);
        test.Check(viewRevision, QStringLiteral("result3-primary-revision"));
        (void)WaitUiSettled(window, 60000);
        const auto descriptor = session ? session->GetImageDescriptor()
                                        : std::optional<ImageDescriptor>{};
        test.Check(descriptor.has_value(), QStringLiteral("result3-descriptor"));
        if (descriptor && context.imported) {
            test.Check(descriptor->dims[0] <= 384 && descriptor->dims[1] <= 380
                    && descriptor->dims[2] <= 741,
                QStringLiteral("result3-dims=%1x%2x%3")
                    .arg(descriptor->dims[0]).arg(descriptor->dims[1]).arg(descriptor->dims[2]));
        }
        window.RefreshObjects();
        Pump(250);
        resultItem = FindCropResultItem(window, output);
        const double before = PrimaryOpacity(window);
        auto findVolume = [&]() -> QTreeWidgetItem* {
            return FindTreeItem(window, [&](const QJsonObject& node) {
                return node.value(QStringLiteral("kind")).toString()
                        == QStringLiteral("volume")
                    && node.value(QStringLiteral("ref")).toString() == output;
            });
        };
        auto* volumeItem = findVolume();
        test.Check(volumeItem != nullptr, QStringLiteral("result3-volume-item"));
        test.Check(before > 0.0,
            QStringLiteral("result3-opacity-before=%1").arg(before));
        if (volumeItem) {
            const bool hideInvoked = InvokeNodeMenu(window, volumeItem,
                QStringLiteral("隐藏当前三维体数据"), test);
            test.Check(hideInvoked, QStringLiteral("result3-hide-menu-invoked"));
            const bool hidden = WaitUntil([&] {
                return PrimaryOpacity(window) <= 1.0e-9;
            }, 60000);
            window.RefreshObjects();
            Pump(250);
            auto* checkedItem = FindCropResultItem(window, output);
            const double hiddenOpacity = PrimaryOpacity(window);
            test.Check(hidden, QStringLiteral("result3-volume-hidden opacity=%1")
                .arg(hiddenOpacity));
            test.Check(checkedItem && checkedItem->checkState(0) == Qt::Checked,
                QStringLiteral("result3-check-kept-after-hide"));
            test.Check(InputRevision(window) == output,
                QStringLiteral("result3-input-kept-after-hide=%1")
                    .arg(InputRevision(window)));
            volumeItem = findVolume();
            test.Check(volumeItem != nullptr,
                QStringLiteral("result3-volume-item-after-hide"));
            bool showInvoked = false;
            if (volumeItem) {
                showInvoked = InvokeNodeMenu(window, volumeItem,
                    QStringLiteral("显示当前三维体数据"), test);
            }
            test.Check(showInvoked, QStringLiteral("result3-show-menu-invoked"));
            const bool shown = WaitUntil([&] {
                return PrimaryOpacity(window) > 0.0;
            }, 60000);
            window.RefreshObjects();
            Pump(250);
            auto* shownItem = FindCropResultItem(window, output);
            const double shownOpacity = PrimaryOpacity(window);
            test.Check(shown, QStringLiteral("result3-volume-shown opacity=%1")
                .arg(shownOpacity));
            test.Check(shownItem && shownItem->checkState(0) == Qt::Checked,
                QStringLiteral("result3-check-kept-after-show"));
            test.Check(InputRevision(window) == output,
                QStringLiteral("result3-input-kept-after-show=%1")
                    .arg(InputRevision(window)));
        }
        window.RefreshObjects();
        Pump(250);
        resultItem = FindCropResultItem(window, output);
        if (resultItem) {
            resultItem->setCheckState(0, Qt::Unchecked);
            const bool restored = WaitUntil([&] {
                return InputRevision(window) == originalRevision;
            }, kWaitRenderMs);
            test.Check(restored, QStringLiteral("result3-uncheck-restores-source=%1")
                .arg(InputRevision(window)));
            // 取消勾选会触发 Crop.Visibility；等视图/状态收口后再进入下一用例，
            // 避免 T6 首个 SelectPreview 撞上仍在途的 op=Crop.Visibility。
            (void)WaitUiSettled(window, 60000);
        }
    }
}

void RunT6(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const QString& node2 = context.previews[1].nodeId;
    const QString& node4 = context.previews[3].nodeId;
    const auto session = window.GetSession();
    const int roiCountBefore = session ? int(session->GetRoiDescriptors(true).size()) : -1;
    test.Check(SelectPreview(window, node4, kWaitRenderMs), QStringLiteral("head-preview4"));
    auto* panel = window.GetModule(QStringLiteral("Crop"));
    if (!panel) {
        test.Block(QStringLiteral("crop-panel-missing"));
        return;
    }
    const QString catalogBefore = FindCatalogResultForNode(window, node4, QString());
    if (!InvokePreviewMenu(window, node4, QStringLiteral("生成新体数据对象"), test)) {
        test.Block(QStringLiteral("build-menu-unavailable"));
        return;
    }
    const bool busy = WaitUntil([&] {
        const auto state = CropState(window);
        return panel->GetHasPending() || state.value(QStringLiteral("isBusy")).toBool();
    }, 60000);
    test.Check(busy, QStringLiteral("build-in-flight"));
    if (busy) {
        auto* item = FindPreviewItem(window, node2);
        int attempts = 0;
        while (!item && attempts < 20) {
            Pump(100);
            item = FindPreviewItem(window, node2);
            ++attempts;
        }
        bool triggered = false;
        if (item) {
            triggered = OpenTreeMenu(window, item, [&](QMenu& menu) {
                const auto texts = MenuActionTexts(menu);
                if (!texts.contains(QStringLiteral("保存为 ROI"))) return true;
                TriggerMenuAction(menu, QStringLiteral("保存为 ROI"));
                return true;
            });
        }
        test.Check(triggered, QStringLiteral("busy-save-triggered"));
        const bool rejected = WaitUntil([&] {
            const auto feedback = window.GetFeedback();
            return feedback.contains(QStringLiteral("请等待"))
                || feedback.contains(QStringLiteral("当前裁切操作"));
        }, 15000);
        test.Check(rejected, QStringLiteral("busy-reject-feedback=%1").arg(window.GetFeedback()));
    }
    QString output = FindCatalogResultForNode(window, node4, catalogBefore);
    const bool published = WaitUntil([&] {
        const auto state = CropState(window);
        if (state.value(QStringLiteral("isBusy")).toBool()) return false;
        output = FindCatalogResultForNode(window, node4, catalogBefore);
        return !output.isEmpty();
    }, kWaitComputeMs);
    test.Check(published, QStringLiteral("result4-published output=%1").arg(output));
    if (published) context.result4Output = output;
    const auto sessionAfter = window.GetSession();
    const int roiCountAfter = sessionAfter
        ? int(sessionAfter->GetRoiDescriptors(true).size()) : -1;
    test.Check(roiCountAfter == roiCountBefore,
        QStringLiteral("roi-count before=%1 after=%2").arg(roiCountBefore).arg(roiCountAfter));
    test.Check(FindRoi(window, QStringLiteral("裁切预览 2 ROI")).has_value() == false,
        QStringLiteral("no-preview2-roi"));
    const auto state = CropState(window);
    bool node2Result = false;
    for (const auto& value : state.value(QStringLiteral("catalogResults")).toArray())
        if (value.toObject().value(QStringLiteral("node")).toString() == node2) node2Result = true;
    test.Check(!node2Result, QStringLiteral("no-preview2-result"));
}

std::array<double, 3> SurfaceCenter(const BottleContext& context)
{
    return {0.5 * (context.worldBounds[0] + context.worldBounds[1]),
        0.5 * (context.worldBounds[2] + context.worldBounds[3]),
        0.5 * (context.worldBounds[4] + context.worldBounds[5])};
}

void RunT9(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test, QImage* sliceBefore,
    QImage* view3dBefore, QImage* sliceAfterCrop, QImage* view3dAfterCrop)
{
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    const QString& node5 = context.previews[4].nodeId;
    const QString& node6 = context.previews[5].nodeId;
    // 以 preview5 为切入基线：点击 rootNodeId 会按产品契约触发 ReturnToSource
    // 并退役已发布结果，T11 需要这些结果继续存在。
    test.Check(SelectPreview(window, node5, kWaitRenderMs),
        QStringLiteral("t9-head-preview5"));
    QString failure;
    const bool surfaceReady = RunSurfaceFormal(window, test, &failure);
    if (!surfaceReady) {
        const bool environment = failure.contains(QStringLiteral("GPU"))
            || failure.contains(QStringLiteral("显示"))
            || failure.contains(QStringLiteral("不可用"));
        if (environment) test.Block(QStringLiteral("surface-unavailable: ") + failure);
        else test.Check(false, QStringLiteral("surface-failed: ") + failure);
        return;
    }
    const auto state = SurfaceState(window);
    context.surfaceMesh = state.value(QStringLiteral("formalMesh")).toString();
    test.Check(!context.surfaceMesh.isEmpty(),
        QStringLiteral("surface-mesh=%1").arg(context.surfaceMesh));
    const bool defaultApplied = WaitLayerState(window, false, true, 120000);
    test.Check(defaultApplied, QStringLiteral("surface-default-layer-state"));
    const double defaultOpacity = PrimaryOpacity(window);
    test.Check(defaultOpacity <= 1.0e-9,
        QStringLiteral("surface-default-opacity=%1").arg(defaultOpacity));
    window.RefreshObjects();
    Pump(300);
    auto* surfaceItem = FindSurfaceItem(window);
    test.Check(surfaceItem != nullptr, QStringLiteral("surface-tree-item"));
    if (surfaceItem) {
        test.Check(surfaceItem->text(0).startsWith(QStringLiteral("表面")),
            QStringLiteral("surface-title=%1").arg(surfaceItem->text(0)));
    }
    WaitUiSettled(window, 60000);
    if (sliceBefore) *sliceBefore = GrabView(window, QStringLiteral("slice-top-down"));
    if (view3dBefore) *view3dBefore = GrabView(window, QStringLiteral("primary-3d"));
    test.Check(SetPreviewCheck(window, node6, false, kWaitRenderMs),
        QStringLiteral("preview6-unchecked-before-switch"));
    // 保留“取消勾选 → 重新勾选”的严苛覆盖；两步之间等图层/视图收口，避免踩忙。
    (void)WaitUiSettled(window, 60000);
    test.Check(SetPreviewCheck(window, node6, true, kWaitRenderMs),
        QStringLiteral("preview6-checked-switch"));
    const bool switched = WaitLayerState(window, true, false, 120000);
    test.Check(switched, QStringLiteral("crop-preview-layer-switch"));
    const bool cropOpacityOk = WaitHostOpacityNonZero(window, 60000);
    const double cropOpacity = PrimaryOpacity(window);
    test.Check(cropOpacityOk,
        QStringLiteral("crop-preview-opacity=%1").arg(cropOpacity));
    WaitUiSettled(window, 60000);
    if (sliceAfterCrop) *sliceAfterCrop = GrabView(window, QStringLiteral("slice-top-down"));
    if (view3dAfterCrop) *view3dAfterCrop = GrabView(window, QStringLiteral("primary-3d"));
    SaveCompositeShot(test, recorder, window,
        SliceCompositePath(outputDir, suffix, QStringLiteral("surface-crop")),
        QStringLiteral("crop preview after surface default"));
    auto* restoreSurface = FindSurfaceItem(window);
    test.Check(restoreSurface != nullptr, QStringLiteral("surface-item-after-switch"));
    if (restoreSurface) {
        ClickTreeItem(window, restoreSurface);
        const bool restored = WaitLayerState(window, false, true, 120000);
        test.Check(restored, QStringLiteral("surface-restore-layer-state"));
    }
    auto* page = window.GetPageWidgetForTest(QStringLiteral("display"));
    if (page) {
        page->SetFieldChecked(QStringLiteral("layer-content"), true);
        const bool manualOpacityOk = WaitHostOpacityNonZero(window, 60000);
        const double manualOpacity = PrimaryOpacity(window);
        test.Check(manualOpacityOk,
            QStringLiteral("manual-content-opacity=%1").arg(manualOpacity));
        bool content = false;
        bool surface = false;
        DisplayChecked(window, "layer-content", &content);
        DisplayChecked(window, "layer-surface-3d", &surface);
        const bool surfaceBefore = surface;
        SetPreviewCheck(window, node6, false, kWaitRenderMs);
        (void)WaitUiSettled(window, 60000);
        SetPreviewCheck(window, node6, true, kWaitRenderMs);
        Pump(300);
        WaitUiSettled(window, 60000);
        bool contentAfter = false;
        bool surfaceAfter = false;
        DisplayChecked(window, "layer-content", &contentAfter);
        DisplayChecked(window, "layer-surface-3d", &surfaceAfter);
        test.Check(contentAfter == content && surfaceAfter == surfaceBefore,
            QStringLiteral("manual-mode-no-overwrite content=%1/%2 surface=%3/%4")
                .arg(content ? 1 : 0).arg(contentAfter ? 1 : 0)
                .arg(surfaceBefore ? 1 : 0).arg(surfaceAfter ? 1 : 0));
        const double opacity = PrimaryOpacity(window);
        bool contentBox = false;
        DisplayChecked(window, "layer-content", &contentBox);
        test.Check((contentBox ? opacity > 0.0 : opacity <= 1.0e-9),
            QStringLiteral("no-fake-check content=%1 opacity=%2")
                .arg(contentBox ? 1 : 0).arg(opacity));
        // 次协调者核准：Manual 模式零透明度下仍须完成“取消/重选预览”的真实呈现。
        page->SetFieldChecked(QStringLiteral("layer-content"), false);
        const bool manualZeroHidden = WaitUntil([&] {
            return PrimaryOpacity(window) <= 1.0e-9;
        }, 60000);
        const double manualZeroOpacity = PrimaryOpacity(window);
        test.Check(manualZeroHidden,
            QStringLiteral("manual-zero-opacity=%1").arg(manualZeroOpacity));
        (void)WaitUiSettled(window, 60000);
        test.Check(SetPreviewCheck(window, node6, false, kWaitRenderMs),
            QStringLiteral("manual-zero-uncheck"));
        (void)WaitUiSettled(window, 60000);
        const auto offState = CropState(window);
        const QString offApplied = offState.value(QStringLiteral("appliedHead")).toString();
        const QString offRendered = offState.value(QStringLiteral("renderedHead")).toString();
        test.Check(!node5.isEmpty() && offApplied == node5 && offRendered == offApplied,
            QStringLiteral("manual-zero-uncheck-rendered applied=%1 rendered=%2 expected=%3")
                .arg(offApplied, offRendered, node5));
        const double offOpacity = PrimaryOpacity(window);
        test.Check(offOpacity <= 1.0e-9,
            QStringLiteral("manual-zero-uncheck-opacity=%1").arg(offOpacity));
        test.Check(SetPreviewCheck(window, node6, true, kWaitRenderMs),
            QStringLiteral("manual-zero-recheck"));
        (void)WaitUiSettled(window, 60000);
        const auto onState = CropState(window);
        const QString onRendered = onState.value(QStringLiteral("renderedHead")).toString();
        test.Check(onRendered == node6,
            QStringLiteral("manual-zero-recheck-rendered rendered=%1 expected=%2")
                .arg(onRendered, node6));
        const double onOpacity = PrimaryOpacity(window);
        test.Check(onOpacity <= 1.0e-9,
            QStringLiteral("manual-zero-recheck-opacity=%1").arg(onOpacity));
        page->SetFieldChecked(QStringLiteral("layer-content"), true);
        const bool manualRestored = WaitHostOpacityNonZero(window, 60000);
        const double manualRestoredOpacity = PrimaryOpacity(window);
        test.Check(manualRestored,
            QStringLiteral("manual-zero-restore-opacity=%1").arg(manualRestoredOpacity));
        (void)WaitUiSettled(window, 60000);
    }
}

void RunT10(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test, const QImage& sliceBefore,
    const QImage& view3dBefore, const QImage& sliceAfter, const QImage& view3dAfter)
{
    const QString suffix = highDpi ? QStringLiteral("125") : QStringLiteral("100");
    const double twoDChanged = ChangedFraction(sliceBefore, sliceAfter, 24);
    const double threeDChanged = ChangedFraction(view3dBefore, view3dAfter, 24);
    // @100%(488x388 W/H≈1.258 -> 0.0456)与 @125%(319x310 W/H≈1.029 -> 0.0534)视口宽高比不同，按比例约 0.0557，高分屏阈值取 0.08。
    test.Check(twoDChanged < (highDpi ? 0.08 : 0.05), QStringLiteral("2d-changed=%1").arg(twoDChanged, 0, 'f', 4));
    test.Check(threeDChanged > 0.01, QStringLiteral("3d-changed=%1")
        .arg(threeDChanged, 0, 'f', 4));
    test.Check(ImageHasContent(view3dAfter), QStringLiteral("3d-content"));
    if (!sliceAfter.isNull()) {
        Stage15_5Shot shot;
        const QString path = SliceCompositePath(outputDir, suffix,
            QStringLiteral("surface-crop-views"));
        QImage canvas(sliceAfter.width() + view3dAfter.width(),
            std::max(sliceAfter.height(), view3dAfter.height()), QImage::Format_RGB32);
        canvas.fill(QColor(24, 26, 30));
        QPainter painter(&canvas);
        painter.drawImage(QPoint(0, 0), sliceAfter);
        painter.drawImage(QPoint(sliceAfter.width(), 0), view3dAfter);
        painter.end();
        QDir().mkpath(QFileInfo(path).absolutePath());
        if (canvas.save(path)) {
            shot.path = path;
            shot.width = canvas.width();
            shot.height = canvas.height();
            shot.dpr = 1.0;
            shot.note = QStringLiteral("2D/3D consistency after crop preview");
            recorder.AddShot(shot);
        }
    }
}

void RunT11(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi, Stage15_5Case& test)
{
    const auto session = window.GetSession();
    const auto rois = session ? session->GetRoiDescriptors(true)
                              : std::vector<RoiDescriptor>{};
    const auto findName = [&](const QString& name) -> const RoiDescriptor* {
        for (const auto& roi : rois)
            if (RoiName(roi) == name) return &roi;
        return nullptr;
    };
    const auto* roi5 = findName(context.roi5Name);
    const auto* roi3 = findName(context.roi3Name);
    const auto* roi3Dup = findName(context.roi3DupName);
    test.Check(roi5 && roi3 && roi3Dup, QStringLiteral("roi-catalog=%1 size=%2")
        .arg(QStringLiteral("%1/%2/%3").arg(roi5 ? 1 : 0).arg(roi3 ? 1 : 0)
            .arg(roi3Dup ? 1 : 0)).arg(rois.size()));
    if (roi5) {
        test.Check(!roi5->definition.nodes.empty(),
            QStringLiteral("roi5-definition-nodes=%1").arg(roi5->definition.nodes.size()));
        test.Check(roi5->metadata.presentation.has_value()
                ? roi5->metadata.presentation->boundary == RoiBoundaryDisplay::Default
                : true,
            QStringLiteral("roi5-boundary-default"));
    }
    const auto cropState = CropState(window);
    int resultCount = 0;
    bool result3 = false;
    bool result4 = false;
    for (const auto& value : cropState.value(QStringLiteral("catalogResults")).toArray()) {
        const auto entry = value.toObject();
        ++resultCount;
        if (entry.value(QStringLiteral("output")).toString() == context.result3Output)
            result3 = true;
        if (entry.value(QStringLiteral("output")).toString() == context.result4Output)
            result4 = true;
    }
    test.Check(resultCount >= 2 && result3 && result4,
        QStringLiteral("crop-results count=%1 result3=%2 result4=%3")
            .arg(resultCount).arg(result3 ? 1 : 0).arg(result4 ? 1 : 0));
    if (context.surfaceMesh.isEmpty()) {
        test.Block(QStringLiteral("surface-regression-unavailable"));
    } else {
        test.Check(!SurfaceState(window).value(QStringLiteral("isBusy")).toBool(),
            QStringLiteral("surface-regression mesh=%1").arg(context.surfaceMesh));
    }
    window.ShowPage(QStringLiteral("display"));
    Pump(300);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("display"));
    const auto before = session ? session->GetRenderViewState({std::string("slice-top-down")})
                                : std::optional<HostRenderViewState>{};
    const double delta = 0.08 * (context.worldBounds[1] - context.worldBounds[0]);
    const std::array<double, 3> target{before ? before->cursorWorld[0] + delta : delta,
        before ? before->cursorWorld[1] : 0.0, before ? before->cursorWorld[2] : 0.0};
    const bool moved = SetSliceCursor(window, target, 1.5);
    const auto after = session ? session->GetRenderViewState({std::string("slice-top-down")})
                               : std::optional<HostRenderViewState>{};
    test.Check(moved && after
            && std::abs(after->cursorWorld[0] - target[0]) < 1.5,
        QStringLiteral("slice-cursor moved=%1 before=%2 after=%3")
            .arg(moved ? 1 : 0)
            .arg(before ? before->cursorWorld[0] : -1.0)
            .arg(after ? after->cursorWorld[0] : -1.0));
    if (before) {
        SetSliceCursor(window, {before->cursorWorld[0], before->cursorWorld[1],
            before->cursorWorld[2]}, 1.5);
    }
}

bool ImportBottle(TestWindow& window, BottleContext& context, Stage15_5Case& test)
{
    const QFileInfo info(context.rawPath);
    test.Check(info.exists(), QStringLiteral("raw-exists path=%1").arg(context.rawPath));
    if (!info.exists()) {
        test.Block(QStringLiteral("raw-missing"));
        return false;
    }
    test.Check(info.size() == 216253440LL, QStringLiteral("raw-bytes=%1").arg(info.size()));
    if (!LoadRawThroughDialog(window, context.rawPath, QStringLiteral("UInt16"), 0.2)) {
        test.Block(QStringLiteral("raw-load-failed"));
        return false;
    }
    const auto session = window.GetSession();
    const auto descriptor = session ? session->GetImageDescriptor()
                                    : std::optional<ImageDescriptor>{};
    test.Check(descriptor.has_value(), QStringLiteral("bottle-descriptor"));
    if (!descriptor) {
        test.Block(QStringLiteral("bottle-descriptor-missing"));
        return false;
    }
    const bool dimsOk = descriptor->dims[0] == 384 && descriptor->dims[1] == 380
        && descriptor->dims[2] == 741;
    test.Check(dimsOk, QStringLiteral("bottle-dims=%1x%2x%3").arg(descriptor->dims[0])
        .arg(descriptor->dims[1]).arg(descriptor->dims[2]));
    test.Check(std::abs(descriptor->spacing[0] - 0.2) < 1.0e-9,
        QStringLiteral("bottle-spacing=%1").arg(descriptor->spacing[0]));
    if (!dimsOk) return false;
    context.imported = true;
    context.originalRevision = InputRevision(window);
    context.modelBounds = ReadModelBounds(window);
    test.Check(context.modelBounds[1] > context.modelBounds[0],
        QStringLiteral("model-bounds=%1/%2 %3/%4 %5/%6")
            .arg(context.modelBounds[0]).arg(context.modelBounds[1])
            .arg(context.modelBounds[2]).arg(context.modelBounds[3])
            .arg(context.modelBounds[4]).arg(context.modelBounds[5]));
    if (!ReadVolumeWorldBounds(window, &context.worldBounds, nullptr)) {
        test.Block(QStringLiteral("world-bounds-missing"));
        return false;
    }
    return true;
}

bool PrepareCropPage(TestWindow& window, PrototypePage** pageOut, BottleContext& context,
    Stage15_5Case& test)
{
    window.ShowPage(QStringLiteral("crop"));
    Pump(600);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("crop"));
    test.Check(page != nullptr, QStringLiteral("crop-page"));
    if (!page) return false;
    auto* keep = page->findChild<QAbstractButton*>(QStringLiteral("crop-keep-KeepInside"));
    auto* box = page->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Box"));
    if (keep && !keep->isChecked()) ClickHidden(keep);
    if (box && !box->isChecked()) ClickHidden(box);
    Pump(300);
    auto* panel = window.GetModule(QStringLiteral("Crop"));
    const bool document = panel && WaitUntil([&] {
        const auto state = CropState(window);
        return !state.value(QStringLiteral("documentId")).toString().isEmpty()
            && state.value(QStringLiteral("documentId")).toString() != QStringLiteral("0");
    }, 120000);
    if (!document) {
        const auto state = CropState(window);
        test.Block(QStringLiteral("crop-document-missing status=%1")
            .arg(state.value(QStringLiteral("previewDisplayProblem")).toString()));
        return false;
    }
    context.rootNodeId = CropState(window).value(QStringLiteral("rootNodeId")).toString();
    test.Check(!context.rootNodeId.isEmpty(), QStringLiteral("crop-root=%1")
        .arg(context.rootNodeId));
    *pageOut = page;
    return !context.rootNodeId.isEmpty();
}

void RunBottleTests(TestWindow& window, Stage15_5Recorder& recorder, BottleContext& context,
    const QString& outputDir, bool highDpi)
{
    auto* page = window.GetPageWidgetForTest(QStringLiteral("crop"));
    bool setup = context.imported && page != nullptr;
    if (setup) {
        Stage15_5Case setupCase(recorder, QStringLiteral("SETUP"));
        setup = PrepareCropPage(window, &page, context, setupCase);
        if (setup) setup = CreatePreviewChain(window, page, context, setupCase);
        context.previewsReady = setup;
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T1"));
        if (!context.previewsReady) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT1(window, recorder, context, outputDir, highDpi, test);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T2"));
        if (!context.previewsReady || context.roi5Name.isEmpty()) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT2(window, recorder, context, outputDir, highDpi, test);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T3"));
        if (!context.previewsReady || context.roi5Name.isEmpty()) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT3(window, recorder, context, outputDir, highDpi, test);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T4"));
        if (!context.previewsReady) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT4(window, recorder, context, outputDir, highDpi, test);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T5"));
        if (!context.previewsReady || context.roi3Name.isEmpty()) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT5(window, recorder, context, outputDir, highDpi, test);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T6"));
        if (!context.previewsReady) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT6(window, recorder, context, outputDir, highDpi, test);
        }
    }
    QImage sliceBefore;
    QImage view3dBefore;
    QImage sliceAfterCrop;
    QImage view3dAfterCrop;
    {
        Stage15_5Case test(recorder, QStringLiteral("T9"));
        if (!context.previewsReady) {
            test.Block(QStringLiteral("crop-preview-fixture-unavailable"));
        } else {
            RunT9(window, recorder, context, outputDir, highDpi, test, &sliceBefore,
                &view3dBefore, &sliceAfterCrop, &view3dAfterCrop);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T10"));
        if (!context.previewsReady || sliceBefore.isNull() || view3dBefore.isNull()
            || sliceAfterCrop.isNull() || view3dAfterCrop.isNull()) {
            test.Block(QStringLiteral("surface-crop-transition-unavailable"));
        } else {
            RunT10(window, recorder, context, outputDir, highDpi, test, sliceBefore,
                view3dBefore, sliceAfterCrop, view3dAfterCrop);
        }
    }
    {
        Stage15_5Case test(recorder, QStringLiteral("T11"));
        if (!context.imported) {
            test.Block(QStringLiteral("real-bottle-unavailable"));
        } else {
            RunT11(window, recorder, context, outputDir, highDpi, test);
        }
    }
}

bool LoadSyntheticFixture(TestWindow& window, const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray block(32 * 32 * 2, '\x40');
    for (int z = 0; z < 32; ++z)
        if (file.write(block) != block.size()) return false;
    file.close();
    return LoadRawThroughDialog(window, path, QStringLiteral("UInt16"), 0.1);
}

void RunStage15_5Work(TestWindow& window, Stage15_5Recorder& recorder,
    const QString& outputDir, const QString& rawPath, bool highDpi)
{
    QDir().mkpath(outputDir);
    const bool rawProvided = !rawPath.isEmpty();
    recorder.SetContext(QStringLiteral("rawPath"), rawPath);
    recorder.SetContext(QStringLiteral("rawProvided"), rawProvided);
    recorder.SetContext(QStringLiteral("highDpi"), highDpi);
    recorder.SetContext(QStringLiteral("qtScaleFactor"),
        qEnvironmentVariable("QT_SCALE_FACTOR"));
    recorder.SetContext(QStringLiteral("devicePixelRatio"), window.devicePixelRatioF());
    if (highDpi) {
        window.resize(1280, 800);
    } else {
        window.resize(1920, 1080);
    }
    window.ResetLayout();
    Pump(500);
    window.ShowPage(QStringLiteral("display"));
    Pump(300);
    BottleContext context;
    context.rawPath = rawPath;
    if (rawProvided) {
        Stage15_5Case importCase(recorder, QStringLiteral("IMPORT"));
        ImportBottle(window, context, importCase);
    }
    if (!context.imported) {
        QTemporaryDir fixtureDir;
        const QString fixture = fixtureDir.isValid()
            ? QDir(fixtureDir.path()).filePath(QStringLiteral("stage15-5-32x32x32.raw"))
            : QString();
        const bool synthetic = !fixture.isEmpty() && LoadSyntheticFixture(window, fixture);
        if (!synthetic) {
            std::cout << "STAGE15_5 synthetic fixture unavailable; T8 node menu may block\n";
        }
    }
    RunStage15_5UiChecks(window, recorder, outputDir, highDpi);
    if (highDpi) {
        window.resize(1280, 800);
    } else {
        window.resize(1920, 1080);
    }
    window.ResetLayout();
    Pump(400);
    if (context.imported) {
        RunBottleTests(window, recorder, context, outputDir, highDpi);
    } else {
        for (const auto* id : {"T1", "T2", "T3", "T4", "T5", "T6", "T9", "T10", "T11"}) {
            Stage15_5Case test(recorder, QString::fromLatin1(id));
            test.Block(rawProvided ? QStringLiteral("bottle-load-failed")
                                   : QStringLiteral("raw-not-provided"));
        }
    }
    const QString reportPath = QDir(outputDir).filePath(
        QStringLiteral("stage15-5-results.json"));
    recorder.SetContext(QStringLiteral("reportPath"), reportPath);
    recorder.SetContext(QStringLiteral("summary"), recorder.SummaryLine());
    const bool written = recorder.Write(reportPath);
    std::cout << "STAGE15_5 REPORT path=" << reportPath.toStdString()
              << " written=" << (written ? 1 : 0) << " "
              << recorder.SummaryLine().toStdString() << '\n';
    std::cout.flush();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
}

int StartAsyncStage15_5(TestWindow& window, const QString& outputDir,
    const QString& rawPath, bool highDpi)
{
    struct AsyncState final {
        int stage = 0;
        int failed = 0;
        bool readyBeforeClose = false;
        QElapsedTimer clock;
    };
    auto state = std::make_shared<AsyncState>();
    state->clock.start();
    auto* timer = new QTimer(&window);
    timer->setInterval(200);
    QObject::connect(timer, &QTimer::timeout, &window,
        [state, windowPtr = &window, outputDir, rawPath, highDpi, timer] {
            if (state->stage == 0) {
                if (!windowPtr->GetIsReady() && windowPtr->GetFailure().isEmpty()
                    && state->clock.elapsed() < 240000)
                    return;
                if (!windowPtr->GetIsReady()) {
                    std::cout << "STAGE15_5_FAIL workbench not ready: "
                              << windowPtr->GetFailure().toStdString() << '\n';
                    state->failed = 1;
                } else {
                    state->failed = 0;
                }
                if (state->failed == 0) {
                    Stage15_5Recorder recorder;
                    RunStage15_5Work(*windowPtr, recorder, outputDir, rawPath, highDpi);
                    state->failed = recorder.HasFailure() ? 1 : 0;
                }
                std::cout << "STAGE15_5_RESULT failed=" << state->failed
                          << " ready=" << (windowPtr->GetIsReady() ? 1 : 0) << '\n';
                std::cout.flush();
                state->stage = 1;
                state->readyBeforeClose = windowPtr->GetIsReady();
                windowPtr->close();
                return;
            }
            if (!windowPtr->IsShutdownSettled()) return;
            timer->stop();
            const bool ok = state->failed == 0 && state->readyBeforeClose
                && windowPtr->GetShutdownExitCode() == 0;
            QCoreApplication::exit(ok ? 0 : 1);
        });
    timer->start();
    return 0;
}
}

void RunStage15_5UserFixTests(TestWindow& window, const QString& outputDir,
    const QString& rawPath, bool highDpi)
{
    StartAsyncStage15_5(window, outputDir, rawPath, highDpi);
}
}
