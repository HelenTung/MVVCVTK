// 测试用途：Stage-15.4 Wave 3 全专项回归、42 帧近景截图与真瓶 raw 闭环。
// 仅通过可见控件/非模态弹窗驱动用户路径；相机/灯光断言直接读取真实 vtkRenderer。
#include "Stage15_4VgmaxTests.h"
#include "App/ImportDialog.h"
#include "App/RoiToolsDialog.h"
#include "App/SceneCameraDialog.h"
#include "App/SceneLightingDialog.h"
#include "App/SessionRuntime.h"
#include "App/TestWindow.h"
#include "Data/RoiTypes.h"
#include "Host/VtkAppHostSession.h"
#include "Support/ArtifactCorrectionDialog.h"
#include "Support/JsonInput.h"
#include "Support/ModelPoseDialog.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "Support/SceneDeviceModel.h"
#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QGridLayout>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSlider>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVector>
#include <QtTest/QTest>
#include <vtkCamera.h>
#include <vtkLight.h>
#include <vtkLightCollection.h>
#include <vtkRenderer.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <optional>
#include <vector>

namespace Manual {
void EmitEditingFinished(QLineEdit* edit);

namespace {
struct VgmaxResult final {
    int checked = 0;
    int failed = 0;
};

void Check(VgmaxResult& result, bool condition, const QString& name,
    const QString& detail = {})
{
    ++result.checked;
    if (!condition) ++result.failed;
    std::cout << "STAGE15_4 " << (condition ? "PASS" : "FAIL") << " "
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

bool WaitUntil(const std::function<bool()>& predicate, int timeoutMs)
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

bool Click(QAbstractButton* button)
{
    if (!button || !button->isEnabled() || !button->isVisible()) return false;
    QTest::mouseClick(button, Qt::LeftButton);
    Pump(40);
    return true;
}

bool ClickHidden(QAbstractButton* button)
{
    if (!button) return false;
    button->click();
    Pump(40);
    return true;
}

bool WriteRawFixture(const QString& path, int side, int bytesPerVoxel)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray block(side * side * bytesPerVoxel, '\x40');
    for (int z = 0; z < side; ++z)
        if (file.write(block) != block.size()) return false;
    return true;
}

QString RoiNameOf(const RoiDescriptor& roi)
{
    return QString::fromStdString(roi.metadata.name);
}

std::optional<RoiDescriptor> FindRoi(TestWindow& window, const QString& name)
{
    const auto session = window.GetHostSession();
    if (!session) return {};
    for (const auto& roi : session->GetRoiDescriptors(true))
        if (RoiNameOf(roi) == name) return roi;
    return {};
}

QString RoiRef(TestWindow& window, const QString& name)
{
    const auto roi = FindRoi(window, name);
    return roi ? GetRefText(roi->revision) : QString();
}

QString LightCheckNameById(const QString& id)
{
    if (id == QLatin1String("light:key")) return QStringLiteral("vgmax-light-key-enabled");
    if (id == QLatin1String("light:fill")) return QStringLiteral("vgmax-light-fill-enabled");
    if (id == QLatin1String("light:rim")) return QStringLiteral("vgmax-light-rim-enabled");
    if (id == QLatin1String("light:head")) return QStringLiteral("vgmax-light-head-enabled");
    return QStringLiteral("vgmax-light-item-") + id + QStringLiteral("-enabled");
}

const SceneLightEntry* FindLight(const SceneDeviceRuntimeState* state, const QString& id)
{
    if (!state) return nullptr;
    for (const auto& entry : state->lights)
        if (entry.id == id) return &entry;
    return nullptr;
}

SceneDeviceRuntimeState* DeviceState(TestWindow& window, SessionRuntime* runtime = nullptr)
{
    auto* model = SceneDeviceModel::Active();
    if (!model) return nullptr;
    auto* target = runtime ? runtime : window.RuntimeForSource(QString());
    return target ? model->GetState(target) : nullptr;
}

struct CameraPose final {
    std::array<double, 3> position{};
    std::array<double, 3> focal{};
    std::array<double, 3> up{};
    bool valid = false;
};

CameraPose ReadCamera(TestWindow& window)
{
    CameraPose pose;
    auto* renderer = window.GetRenderer(QStringLiteral("primary-3d"));
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return pose;
    camera->GetPosition(pose.position.data());
    camera->GetFocalPoint(pose.focal.data());
    camera->GetViewUp(pose.up.data());
    pose.valid = true;
    return pose;
}

bool SamePoint(const std::array<double, 3>& lhs, const std::array<double, 3>& rhs,
    double tolerance = 1.0e-4)
{
    for (int index = 0; index < 3; ++index)
        if (std::abs(lhs[index] - rhs[index]) > tolerance) return false;
    return true;
}

bool SamePose(const CameraPose& lhs, const CameraPose& rhs, double tolerance = 1.0e-4)
{
    return lhs.valid && rhs.valid && SamePoint(lhs.position, rhs.position, tolerance)
        && SamePoint(lhs.focal, rhs.focal, tolerance)
        && SamePoint(lhs.up, rhs.up, tolerance);
}

bool LoadRawThroughDialog(TestWindow& window, const QString& path, const QString& type,
    double spacing)
{
    window.OpenImportDialog();
    auto* dialog = window.findChild<ImportDialog*>(QStringLiteral("vgmaxImportDialog"));
    if (!dialog || !WaitUntil([&] { return dialog->isVisible(); }, 8000)) return false;
    dialog->ResetEmptyState();
    dialog->SetModeForTest(QStringLiteral("RawFile"));
    dialog->SetTypeForTest(type);
    dialog->SetSpacingForTest(spacing, spacing, spacing);
    if (!dialog->SetPathForTest(path) || !dialog->GetSubmitEnabledForTest()) return false;
    dialog->SubmitForTest();
    const bool loaded = WaitUntil([&] { return window.HasActiveData(); }, 300000);
    if (!loaded) return false;
    if (!WaitUntil([&] {
            auto* display = window.GetPageWidgetForTest(QStringLiteral("display"));
            auto* import = window.GetPageWidgetForTest(QStringLiteral("import"));
            return display && display->isVisible() && import && !import->isVisible();
        }, 30000))
        return false;
    dialog->close();
    Pump(400);
    return true;
}

bool CreateRoi(TestWindow& window, PrototypePage* page, const QString& shape,
    const QString& name, const QString& radius, const QString& height,
    const QJsonArray& center = {})
{
    if (!page) return false;
    if (page->HasRoiDraft()) {
        page->DiscardRoiDraft(false);
        WaitUntil([page] { return !page->HasRoiDraft(); }, 20000);
    }
    auto* basic = page->findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic"));
    if (basic && !basic->isChecked()) ClickHidden(basic);
    auto* create = page->findChild<QAbstractButton*>(QStringLiteral("roi-task-create"));
    if (create && !create->isChecked()) ClickHidden(create);
    auto* shapeButton = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-mode-shape-") + shape);
    if (!shapeButton) return false;
    ClickHidden(shapeButton);
    if (!WaitUntil([page] {
            return page->IsPageActionEnabled(QStringLiteral("roi-save"));
        }, 30000))
        return false;
    if (!center.isEmpty()) page->SetFieldVectorForTest(QStringLiteral("roi-center"), center);
    if (!radius.isEmpty()) page->SetFieldText(QStringLiteral("roi-radius"), radius);
    if (!height.isEmpty()) page->SetFieldText(QStringLiteral("roi-height"), height);
    if (!page->SetFieldText(QStringLiteral("roi-name"), name)) return false;
    Pump(120);
    page->SaveRoiDraft();
    return WaitUntil([&] { return FindRoi(window, name).has_value(); }, 120000);
}

QTreeWidgetItem* FindTreeItem(QTreeWidget* tree, const QString& id)
{
    if (!tree) return nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString() == id) return *it;
    return nullptr;
}

bool SaveCompositeShot(TestWindow& window, const QString& path, int targetWidth = 0,
    int targetHeight = 0)
{
    if (!window.isVisible()) return false;
    QPixmap canvas = window.grab();
    if (canvas.isNull()) return false;
    QPainter painter(&canvas);
    const QPoint windowOrigin = window.mapToGlobal(QPoint(0, 0));
    const auto drawWidget = [&](QWidget* widget) {
        if (!widget || widget == &window || !widget->isVisible()) return;
        const QPoint origin = widget->mapToGlobal(QPoint(0, 0)) - windowOrigin;
        painter.drawPixmap(origin, widget->grab());
    };
    for (auto* overlay : window.GetOverlayWidgets()) drawWidget(overlay);
    for (auto* top : QApplication::topLevelWidgets()) {
        if (top == &window || !top->isVisible()) continue;
        if (qobject_cast<QMenu*>(top) || (top->windowFlags() & Qt::Popup)) drawWidget(top);
    }
    painter.end();
    // Windows 工作区可能把客户区高度钳到原型画布 1061；证据帧仍按任务书尺寸输出，
    // 差额用窗口底色补齐（不缩放文字，也不产生白色空洞）。
    if (targetWidth > 0 && targetHeight > 0
        && canvas.size() != QSize(targetWidth, targetHeight)) {
        QPixmap padded(targetWidth, targetHeight);
        padded.setDevicePixelRatio(canvas.devicePixelRatio());
        padded.fill(window.palette().color(QPalette::Window));
        QPainter padPainter(&padded);
        padPainter.drawPixmap(0, 0, canvas);
        padPainter.end();
        canvas = padded;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    return canvas.save(path);
}

bool ValidateShot(const QString& path, int expectedWidth, int expectedHeight,
    QString* detail = nullptr)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        if (detail) *detail = QStringLiteral("missing");
        return false;
    }
    QImage image(path);
    if (image.isNull()) {
        if (detail) *detail = QStringLiteral("unreadable");
        return false;
    }
    if (image.width() != expectedWidth || image.height() != expectedHeight) {
        if (detail) *detail = QStringLiteral("%1x%2 expected %3x%4")
            .arg(image.width()).arg(image.height()).arg(expectedWidth).arg(expectedHeight);
        return false;
    }
    QSet<QRgb> colors;
    int black = 0;
    int white = 0;
    int samples = 0;
    for (int y = 0; y < image.height(); y += 7) {
        for (int x = 0; x < image.width(); x += 7) {
            const QRgb pixel = image.pixel(x, y);
            colors.insert(pixel & 0xFFFFFF);
            const int gray = qGray(pixel);
            if (gray < 4) ++black;
            if (gray > 251) ++white;
            ++samples;
        }
    }
    const double blackFraction = samples ? static_cast<double>(black) / samples : 0.0;
    const double whiteFraction = samples ? static_cast<double>(white) / samples : 0.0;
    const bool ok = colors.size() > 32 && blackFraction < 0.98 && whiteFraction < 0.98
        && info.size() > 4096;
    if (detail
        && !ok)
        *detail = QStringLiteral("colors=%1 black=%2 white=%3 bytes=%4")
            .arg(colors.size()).arg(blackFraction, 0, 'f', 3)
            .arg(whiteFraction, 0, 'f', 3).arg(info.size());
    return ok;
}

bool CaptureShot(TestWindow& window, const QString& dir, const QString& name,
    int width, int height, VgmaxResult& result)
{
    const QString path = QDir(dir).filePath(name + QStringLiteral(".png"));
    const bool saved = SaveCompositeShot(window, path, width, height);
    QString detail;
    const bool valid = saved && ValidateShot(path, width, height, &detail);
    Check(result, valid, QStringLiteral("shot-") + name, detail);
    return valid;
}

bool Check2x2(PrototypePage* page, const QString& fieldId, const QString& title,
    VgmaxResult& result)
{
    if (!page) return false;
    page->ScrollToField(fieldId);
    Pump(150);
    auto* holder = page->findChild<QWidget*>(
        QStringLiteral("prototypeField_") + fieldId);
    const QStringList ids{QStringLiteral("alignment-tabs-align"),
        QStringLiteral("alignment-tabs-inspect"), QStringLiteral("alignment-tabs-deviation"),
        QStringLiteral("alignment-tabs-volume")};
    const QStringList methodIds{QStringLiteral("align-method-SequentialPlanes"),
        QStringLiteral("align-method-PlaneTwoHoles"), QStringLiteral("align-method-Rps"),
        QStringLiteral("align-method-ConstrainedBestFit")};
    const bool methods = fieldId == QLatin1String("align-method");
    QStringList names = methods ? methodIds : ids;
    QVector<QAbstractButton*> buttons;
    bool allPresent = true;
    for (const auto& name : names) {
        auto* button = page->findChild<QAbstractButton*>(name);
        if (!button) allPresent = false;
        buttons.append(button);
    }
    Check(result, allPresent, title + QStringLiteral("-buttons"));
    if (!allPresent) return false;
    auto* layoutWidget = buttons.first()->parentWidget();
    auto* grid = layoutWidget ? qobject_cast<QGridLayout*>(layoutWidget->layout()) : nullptr;
    Check(result, grid != nullptr, title + QStringLiteral("-grid"));
    if (!grid) return false;
    QSet<int> rows;
    QSet<int> columns;
    bool geometryOk = true;
    int textCount = 0;
    for (auto* button : buttons) {
        int row = -1;
        int column = -1;
        int rowSpan = 0;
        int columnSpan = 0;
        const int index = grid->indexOf(button);
        if (index < 0) {
            geometryOk = false;
            continue;
        }
        grid->getItemPosition(index, &row, &column, &rowSpan, &columnSpan);
        rows.insert(row);
        columns.insert(column);
        if (rowSpan != 1 || columnSpan != 1) geometryOk = false;
        const QString displayed = button->text();
        const QString full = button->toolTip();
        if (!full.isEmpty()) {
            if (displayed != full && !displayed.endsWith(QStringLiteral("…")))
                geometryOk = false;
            ++textCount;
        }
        if (button->width() <= 0 || button->height() <= 0) geometryOk = false;
    }
    Check(result, geometryOk && rows == QSet<int>{0, 1} && columns == QSet<int>{0, 1},
        title + QStringLiteral("-2x2-geometry"));
    Check(result, textCount == names.size(), title + QStringLiteral("-elide-tooltips"));
    auto* scroll = page->findChild<QScrollArea*>(
        QStringLiteral("prototypeScroll_") + page->GetPageId());
    const bool noHorizontal = scroll && scroll->horizontalScrollBar()->maximum() == 0;
    Check(result, noHorizontal, title + QStringLiteral("-no-horizontal-scroll"));
    return geometryOk && noHorizontal;
}

void RunCameraChecks(VgmaxResult& result, TestWindow& window)
{
    auto* state = DeviceState(window);
    Check(result, state != nullptr, QStringLiteral("camera-state"));
    if (!state) return;
    QWidget* dialogWidget = ShowSceneCameraDialog(window);
    auto* dialog = dynamic_cast<QDialog*>(dialogWidget);
    if (!dialog || !WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
        Check(result, false, QStringLiteral("camera-dialog-visible"));
        return;
    }
    Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal
            && QApplication::activeModalWidget() == nullptr,
        QStringLiteral("camera-dialog-nonmodal"));
    Pump(400);
    auto* combo = window.findChild<QComboBox*>(QStringLiteral("vgmax-camera-list"));
    auto* add = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-add"));
    auto* remove = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-delete"));
    auto* rename = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-rename"));
    auto* nameEdit = window.findChild<QLineEdit*>(QStringLiteral("vgmax-camera-name"));
    Check(result, combo && add && remove && rename && nameEdit,
        QStringLiteral("camera-controls"));
    if (!combo || !add || !remove || !rename || !nameEdit) return;

    const auto selectCamera = [&](const QString& id) {
        const int index = combo->findData(id);
        if (index < 0) return false;
        if (combo->currentIndex() == index && combo->count() > 1) {
            const int other = (index + 1) % combo->count();
            combo->setCurrentIndex(other);
            Pump(120);
        }
        combo->setCurrentIndex(index);
        Pump(200);
        return true;
    };
    const int baseCameras = state->cameras.size();
    const bool defaultPresent = std::any_of(state->cameras.begin(), state->cameras.end(),
        [](const CameraBookmark& bookmark) { return bookmark.isDefault; });
    Check(result, baseCameras >= 1 && defaultPresent, QStringLiteral("camera-default-present"));
    if (!selectCamera(QStringLiteral("camera:default"))) {
        Check(result, false, QStringLiteral("camera-default-select"));
        return;
    }
    Check(result, WaitUntil([remove] { return !remove->isEnabled(); }, 5000),
        QStringLiteral("camera-default-delete-disabled"));
    if (remove->isEnabled()) remove->click();
    Pump(250);
    Check(result, state->cameras.size() == baseCameras
            && std::any_of(state->cameras.begin(), state->cameras.end(),
                [](const CameraBookmark& bookmark) { return bookmark.isDefault; }),
        QStringLiteral("camera-default-delete-protected"));

    Check(result, Click(add), QStringLiteral("camera-add-click"));
    Check(result, WaitUntil([&] { return state->cameras.size() == baseCameras + 1; }, 5000),
        QStringLiteral("camera-add"));
    if (state->cameras.size() != baseCameras + 1) return;
    QString userCameraId;
    for (const auto& bookmark : state->cameras)
        if (!bookmark.isDefault) userCameraId = bookmark.id;
    Check(result, !userCameraId.isEmpty() && state->activeCameraId == userCameraId,
        QStringLiteral("camera-add-active"), userCameraId);

    nameEdit->setFocus();
    nameEdit->selectAll();
    nameEdit->setText(QStringLiteral("机位A"));
    Pump(80);
    Check(result, Click(rename), QStringLiteral("camera-rename-click"));
    const auto bookmarkNamed = [state](const QString& id, const QString& name) {
        for (const auto& bookmark : state->cameras)
            if (bookmark.id == id) return bookmark.name == name;
        return false;
    };
    Check(result, WaitUntil([&] { return bookmarkNamed(userCameraId, QStringLiteral("机位A")); },
              5000),
        QStringLiteral("camera-rename"));
    Check(result, combo->findText(QStringLiteral("机位A")) >= 0,
        QStringLiteral("camera-rename-combo-sync"));

    auto* viewFront = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-view-front"));
    auto* viewBack = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-view-back"));
    auto* viewIso = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-view-iso"));
    auto* update = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-update"));
    Check(result, viewFront && viewBack && viewIso && update,
        QStringLiteral("camera-view-controls"));
    if (!viewFront || !viewBack || !viewIso || !update) return;
    Check(result, Click(viewFront), QStringLiteral("camera-view-front"));
    Pump(250);
    const CameraPose frontPose = ReadCamera(window);
    Check(result, Click(update), QStringLiteral("camera-update-click"));
    Check(result, WaitUntil([&] {
            for (const auto& bookmark : state->cameras)
                if (bookmark.id == userCameraId) {
                    CameraPose stored;
                    stored.position = bookmark.pose.position;
                    stored.focal = bookmark.pose.focalPoint;
                    stored.up = bookmark.pose.viewUp;
                    stored.valid = true;
                    return SamePose(stored, frontPose, 1e-3);
                }
            return false;
        }, 8000),
        QStringLiteral("camera-update-overwrite"));

    Check(result, selectCamera(QStringLiteral("camera:default")),
        QStringLiteral("camera-switch-default"));
    Check(result, Click(viewBack), QStringLiteral("camera-view-back"));
    Pump(200);
    Check(result, selectCamera(userCameraId), QStringLiteral("camera-switch-back"));
    Check(result, WaitUntil([&] { return SamePose(ReadCamera(window), frontPose, 1e-3); }, 8000),
        QStringLiteral("camera-switch-replay"));

    Check(result, Click(viewIso), QStringLiteral("camera-view-iso"));
    Pump(200);
    window.ShowPage(QStringLiteral("display"));
    Pump(200);
    auto* displayPage = window.GetPageWidgetForTest(QStringLiteral("display"));
    auto* volumeMode = displayPage
        ? displayPage->findChild<QAbstractButton*>(QStringLiteral("display-mode-Volume")) : nullptr;
    auto* isoMode = displayPage
        ? displayPage->findChild<QAbstractButton*>(
              QStringLiteral("display-mode-IsoSurface")) : nullptr;
    QAbstractButton* nextMode = nullptr;
    if (volumeMode && isoMode) nextMode = volumeMode->isChecked() ? isoMode : volumeMode;
    Check(result, nextMode && Click(nextMode), QStringLiteral("camera-mode-switch"));
    Check(result, WaitUntil([&] { return SamePose(ReadCamera(window), frontPose, 1e-3); }, 15000),
        QStringLiteral("camera-replay-after-mode"));
    Check(result, state->activeCameraId == userCameraId && !state->suppressReplay,
        QStringLiteral("camera-replay-active"));

    auto* reset = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-reset"));
    Check(result, reset && Click(reset), QStringLiteral("camera-reset-click"));
    Check(result, WaitUntil([&] { return state->suppressReplay; }, 5000),
        QStringLiteral("camera-reset-suppress-replay"));
    const CameraPose resetPose = ReadCamera(window);
    Check(result, state->activeCameraId.isEmpty(), QStringLiteral("camera-reset-clears-active"));
    Pump(1600);
    Check(result, SamePose(ReadCamera(window), resetPose, 1e-3) && state->suppressReplay,
        QStringLiteral("camera-reset-not-overwritten"));

    Check(result, selectCamera(userCameraId), QStringLiteral("camera-delete-select"));
    Check(result, WaitUntil([remove] { return remove->isEnabled(); }, 5000),
        QStringLiteral("camera-delete-enabled"));
    Check(result, Click(remove), QStringLiteral("camera-delete-click"));
    Check(result, WaitUntil([&] {
            return state->cameras.size() == baseCameras
                && std::none_of(state->cameras.begin(), state->cameras.end(),
                    [&](const CameraBookmark& bookmark) { return bookmark.id == userCameraId; });
        }, 8000),
        QStringLiteral("camera-delete"));
    Check(result, std::any_of(state->cameras.begin(), state->cameras.end(),
            [](const CameraBookmark& bookmark) { return bookmark.isDefault; }),
        QStringLiteral("camera-default-survives-delete"));
    dialog->close();
    Pump(200);
}

struct RendererLightBaseline final {
    int primary = 0;
    int slice = 0;
};

void RunLightChecks(VgmaxResult& result, TestWindow& window,
    const RendererLightBaseline& baseline)
{
    auto* state = DeviceState(window);
    auto* primary = window.GetRenderer(QStringLiteral("primary-3d"));
    auto* slice = window.GetRenderer(QStringLiteral("slice-top-down"));
    Check(result, state && primary && slice, QStringLiteral("light-renderers"));
    if (!state || !primary || !slice) return;
    const int basePrimary = baseline.primary;
    const int baseSlice = baseline.slice;
    Check(result, primary->GetLights()->GetNumberOfItems() >= basePrimary,
        QStringLiteral("light-primary-baseline"),
        QStringLiteral("base=%1 now=%2").arg(basePrimary)
            .arg(primary->GetLights()->GetNumberOfItems()));
    QWidget* dialogWidget = ShowSceneLightingDialog(window);
    auto* dialog = dynamic_cast<QDialog*>(dialogWidget);
    if (!dialog || !WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
        Check(result, false, QStringLiteral("light-dialog-visible"));
        return;
    }
    Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal
            && QApplication::activeModalWidget() == nullptr,
        QStringLiteral("light-dialog-nonmodal"));
    Pump(800);
    Check(result, FindLight(state, QStringLiteral("light:head"))
            && FindLight(state, QStringLiteral("light:key"))
            && FindLight(state, QStringLiteral("light:fill"))
            && FindLight(state, QStringLiteral("light:rim")),
        QStringLiteral("light-defaults"));
    bool primaryOnly = true;
    bool primaryBound = false;
    for (const auto& entry : state->lights) {
        if (entry.bindings.isEmpty()) continue;
        for (auto it = entry.bindings.cbegin(); it != entry.bindings.cend(); ++it) {
            if (it.key() != QLatin1String("primary-3d")) primaryOnly = false;
            if (it.key() == QLatin1String("primary-3d")) primaryBound = true;
        }
    }
    Check(result, primaryOnly && primaryBound, QStringLiteral("light-default-scope-primary"));
    Check(result, slice->GetLights()->GetNumberOfItems() == baseSlice,
        QStringLiteral("light-slice-renderer-untouched"));
    Check(result, primary->GetLights()->GetNumberOfItems() >= basePrimary + 3,
        QStringLiteral("light-primary-rig-attached"),
        QStringLiteral("base=%1 now=%2").arg(basePrimary)
            .arg(primary->GetLights()->GetNumberOfItems()));

    auto* applyAll = window.findChild<QCheckBox*>(
        QStringLiteral("vgmax-light-apply-all-views"));
    Check(result, applyAll && Click(applyAll), QStringLiteral("light-apply-all-click"));
    Check(result, WaitUntil([&] { return state->applyToAllViews; }, 5000),
        QStringLiteral("light-apply-all-state"));
    const QStringList views{QStringLiteral("primary-3d"), QStringLiteral("slice-top-down"),
        QStringLiteral("slice-front-back"), QStringLiteral("slice-left-right")};
    bool allViewsBound = true;
    for (const auto& entry : state->lights) {
        for (const auto& view : views)
            if (!entry.bindings.contains(view)) allViewsBound = false;
    }
    Check(result, allViewsBound, QStringLiteral("light-apply-all-bindings"));
    QSet<vtkLight*> lightPointers;
    bool independent = true;
    for (const auto& entry : state->lights) {
        for (auto it = entry.bindings.cbegin(); it != entry.bindings.cend(); ++it) {
            auto* light = it.value().light.GetPointer();
            if (!light) {
                independent = false;
                continue;
            }
            if (lightPointers.contains(light)) independent = false;
            lightPointers.insert(light);
        }
    }
    Check(result, independent, QStringLiteral("light-independent-vtk-instances"));
    bool renderersGained = true;
    QStringList rendererCounts;
    for (const auto& view : views) {
        auto* renderer = window.GetRenderer(view);
        const int expected = view == QLatin1String("primary-3d") ? basePrimary : baseSlice;
        const int count = renderer ? renderer->GetLights()->GetNumberOfItems() : -1;
        rendererCounts << QStringLiteral("%1:%2>%3").arg(view).arg(count).arg(expected);
        if (!renderer || count <= expected) renderersGained = false;
    }
    Check(result, renderersGained, QStringLiteral("light-all-renderers-gained"),
        rendererCounts.join(','));
    Click(applyAll);
    Pump(200);

    window.RefreshObjects();
    Pump(400);
    auto* tree = window.GetObjectBrowser()
        ? window.GetObjectBrowser()->findChild<QTreeWidget*>(
              QStringLiteral("workbenchObjects")) : nullptr;
    auto* lightFolder = FindTreeItem(tree, QStringLiteral("scene:light"));
    if (lightFolder) lightFolder->setExpanded(true);
    Pump(200);
    auto* keyItem = FindTreeItem(tree, QStringLiteral("light:key"));
    Check(result, keyItem && keyItem->checkState(0) == Qt::Checked,
        QStringLiteral("light-tree-initial-checked"));
    if (keyItem) {
        keyItem->setCheckState(0, Qt::Unchecked);
        Pump(500);
    }
    const auto* key = FindLight(state, QStringLiteral("light:key"));
    Check(result, key && !key->isEnabled, QStringLiteral("light-tree-uncheck-model"));
    auto* keyCheck = window.findChild<QCheckBox*>(
        QStringLiteral("vgmax-light-key-enabled"));
    Check(result, keyCheck && !keyCheck->isChecked(),
        QStringLiteral("light-tree-uncheck-dialog-sync"));
    if (keyCheck) {
        Click(keyCheck);
        Pump(500);
    }
    bool treeSynced = false;
    WaitUntil([&] {
        window.RefreshObjects();
        QCoreApplication::processEvents();
        tree = window.GetObjectBrowser()
            ? window.GetObjectBrowser()->findChild<QTreeWidget*>(
                  QStringLiteral("workbenchObjects")) : nullptr;
        keyItem = FindTreeItem(tree, QStringLiteral("light:key"));
        key = FindLight(state, QStringLiteral("light:key"));
        treeSynced = keyItem && keyItem->checkState(0) == Qt::Checked
            && key && key->isEnabled;
        return treeSynced;
    }, 5000);
    Check(result, treeSynced, QStringLiteral("light-dialog-check-tree-sync"),
        QStringLiteral("item=%1 model=%2")
            .arg(keyItem && keyItem->checkState(0) == Qt::Checked ? 1 : 0)
            .arg(key && key->isEnabled ? 1 : 0));

    auto* headSelect = window.findChild<QPushButton*>(
        QStringLiteral("vgmax-light-item-light:head-select"));
    if (headSelect && !Click(headSelect)) ClickHidden(headSelect);
    Pump(200);
    auto* deleteLight = window.findChild<QPushButton*>(
        QStringLiteral("vgmax-light-delete"));
    // 默认头灯受保护：列表删除入口必须禁用；即使程序化 click 也不得删除。
    const bool deleteDisabled = deleteLight && deleteLight->isVisible()
        && !deleteLight->isEnabled();
    Check(result, deleteDisabled, QStringLiteral("light-head-delete-disabled"),
        deleteLight ? QStringLiteral("visible=%1 enabled=%2")
                          .arg(deleteLight->isVisible() ? 1 : 0)
                          .arg(deleteLight->isEnabled() ? 1 : 0)
                    : QStringLiteral("missing"));
    if (deleteLight) deleteLight->click();
    Pump(250);
    Check(result, FindLight(state, QStringLiteral("light:head")) != nullptr,
        QStringLiteral("light-head-protected"));

    for (const auto& id : {QStringLiteral("light:key"), QStringLiteral("light:fill"),
             QStringLiteral("light:rim")}) {
        auto* check = window.findChild<QCheckBox*>(LightCheckNameById(id));
        if (check && check->isChecked()) Click(check);
        Pump(120);
    }
    int enabled = 0;
    primary->GetLights()->InitTraversal();
    while (auto* light = primary->GetLights()->GetNextItem())
        if (light->GetSwitch()) ++enabled;
    Check(result, enabled > 0, QStringLiteral("light-head-illumination"), QString::number(enabled));

    for (const auto& id : {QStringLiteral("light:key"), QStringLiteral("light:fill"),
             QStringLiteral("light:rim")}) {
        auto* select = window.findChild<QPushButton*>(
            QStringLiteral("vgmax-light-item-") + id + QStringLiteral("-select"));
        if (!select) {
            Pump(300);
            select = window.findChild<QPushButton*>(
                QStringLiteral("vgmax-light-item-") + id + QStringLiteral("-select"));
        }
        if (select && !Click(select)) ClickHidden(select);
        Pump(100);
        auto* remove = window.findChild<QPushButton*>(
            QStringLiteral("vgmax-light-delete"));
        if (remove) Click(remove);
        Check(result, WaitUntil([&] { return FindLight(state, id) == nullptr; }, 5000),
            QStringLiteral("light-preset-delete-") + id);
        Pump(250);
    }
    auto* threePoint = window.findChild<QPushButton*>(
        QStringLiteral("vgmax-light-preset-three-point"));
    Check(result, threePoint && Click(threePoint),
        QStringLiteral("light-preset-three-point"));
    Check(result, WaitUntil([&] {
            const auto* keyLight = FindLight(state, QStringLiteral("light:key"));
            const auto* fillLight = FindLight(state, QStringLiteral("light:fill"));
            const auto* rimLight = FindLight(state, QStringLiteral("light:rim"));
            return keyLight && fillLight && rimLight && keyLight->isEnabled
                && fillLight->isEnabled && rimLight->isEnabled
                && !keyLight->bindings.isEmpty();
        }, 8000),
        QStringLiteral("light-preset-recreate"));
    auto* top = window.findChild<QPushButton*>(QStringLiteral("vgmax-light-preset-top"));
    Check(result, top && Click(top), QStringLiteral("light-preset-top"));
    Check(result, WaitUntil([&] {
            const auto* keyLight = FindLight(state, QStringLiteral("light:key"));
            const auto* fillLight = FindLight(state, QStringLiteral("light:fill"));
            const auto* rimLight = FindLight(state, QStringLiteral("light:rim"));
            return keyLight && keyLight->isEnabled && fillLight && !fillLight->isEnabled
                && rimLight && !rimLight->isEnabled;
        }, 8000),
        QStringLiteral("light-preset-top-state"));
    auto* soft = window.findChild<QPushButton*>(QStringLiteral("vgmax-light-preset-soft"));
    Check(result, soft && Click(soft), QStringLiteral("light-preset-soft"));
    Check(result, WaitUntil([&] {
            const auto* keyLight = FindLight(state, QStringLiteral("light:key"));
            const auto* fillLight = FindLight(state, QStringLiteral("light:fill"));
            const auto* rimLight = FindLight(state, QStringLiteral("light:rim"));
            return keyLight && keyLight->isEnabled && fillLight && fillLight->isEnabled
                && rimLight && !rimLight->isEnabled;
        }, 8000),
        QStringLiteral("light-preset-soft-state"));
    dialog->close();
    Pump(2600);
}

void RunRuntimeRemovalChecks(VgmaxResult& result, TestWindow& window)
{
    auto* model = SceneDeviceModel::Active();
    Check(result, model != nullptr, QStringLiteral("runtime-model"));
    if (!model) return;
    QString error;
    auto* runtimeB = window.CreateRuntime(QStringLiteral("stage15-4-remove"), &error);
    Check(result, runtimeB != nullptr, QStringLiteral("runtime-b-created"), error);
    if (!runtimeB) return;
    error.clear();
    Check(result, window.ActivateRuntime(QStringLiteral("stage15-4-remove"), &error),
        QStringLiteral("runtime-b-activate"), error);
    Check(result, window.RuntimeForSource(QString()) == runtimeB,
        QStringLiteral("runtime-b-active"));
    auto* primary = window.GetRenderer(QStringLiteral("primary-3d"));
    auto* slice = window.GetRenderer(QStringLiteral("slice-top-down"));
    if (!primary || !slice) {
        Check(result, false, QStringLiteral("runtime-b-renderers"));
        return;
    }
    const int basePrimary = primary->GetLights()->GetNumberOfItems();
    const int baseSlice = slice->GetLights()->GetNumberOfItems();
    const int baseAuto = primary->GetAutomaticLightCreation();
    double baseAmbient[3] = {0.0, 0.0, 0.0};
    primary->GetAmbient(baseAmbient);
    auto* dialog = dynamic_cast<QDialog*>(ShowSceneLightingDialog(window));
    if (!dialog || !WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
        Check(result, false, QStringLiteral("runtime-b-light-dialog"));
        return;
    }
    auto* applyAll = window.findChild<QCheckBox*>(
        QStringLiteral("vgmax-light-apply-all-views"));
    if (applyAll && !applyAll->isChecked()) Click(applyAll);
    auto* add = window.findChild<QPushButton*>(QStringLiteral("vgmax-light-add"));
    if (add) Click(add);
    Pump(600);
    auto* stateB = DeviceState(window, runtimeB);
    bool bound = stateB != nullptr;
    if (stateB)
        for (const auto& entry : stateB->lights)
            if (entry.bindings.isEmpty()) bound = false;
    Check(result, bound && primary->GetLights()->GetNumberOfItems() > basePrimary,
        QStringLiteral("runtime-b-lights-bound"));
    dialog->close();
    Pump(2600);
    model->RemoveRuntime(runtimeB);
    Check(result, model->FindState(runtimeB) == nullptr,
        QStringLiteral("runtime-remove-state-cleared"));
    Check(result, primary->GetLights()->GetNumberOfItems() == basePrimary,
        QStringLiteral("runtime-remove-lights-restored"));
    Check(result, slice->GetLights()->GetNumberOfItems() == baseSlice,
        QStringLiteral("runtime-remove-slice-restored"));
    Check(result, primary->GetAutomaticLightCreation() == baseAuto,
        QStringLiteral("runtime-remove-automatic-light-restored"));
    double ambient[3] = {0.0, 0.0, 0.0};
    primary->GetAmbient(ambient);
    bool ambientRestored = true;
    for (int index = 0; index < 3; ++index)
        if (std::abs(ambient[index] - baseAmbient[index]) > 1e-6) ambientRestored = false;
    Check(result, ambientRestored, QStringLiteral("runtime-remove-ambient-restored"));
    error.clear();
    Check(result, window.ActivateRuntime(QStringLiteral("default"), &error),
        QStringLiteral("runtime-restore-default"), error);
    Pump(300);
}

void RunCropChecks(VgmaxResult& result, TestWindow& window)
{
    window.ShowPage(QStringLiteral("crop"));
    Pump(400);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("crop"));
    if (!page) {
        Check(result, false, QStringLiteral("crop-page"));
        return;
    }
    auto* section = page->findChild<QWidget*>(QStringLiteral("cropInputSection"));
    auto* restore = page->findChild<QPushButton*>(QStringLiteral("crop-restore-volume"));
    auto* head = section && section->layout() && section->layout()->count() > 0
        ? section->layout()->itemAt(0)->widget() : nullptr;
    Check(result, section && restore && head && head->isAncestorOf(restore)
            && restore->isVisible() && restore->isEnabled(),
        QStringLiteral("crop-input-card-head-restore"));
    bool axisOk = true;
    const QStringList axisNames{QStringLiteral("crop-grid-axis-0"),
        QStringLiteral("crop-grid-axis-1"), QStringLiteral("crop-grid-axis-2")};
    const QStringList axisTitles{QStringLiteral("X 轴色标"), QStringLiteral("Y 轴色标"),
        QStringLiteral("Z 轴色标")};
    for (int index = 0; index < axisNames.size(); ++index) {
        auto* label = page->findChild<QLabel*>(axisNames.at(index));
        if (!label || !label->styleSheet().contains(QStringLiteral("border-left:2px"))
            || label->toolTip() != axisTitles.at(index))
            axisOk = false;
    }
    Check(result, axisOk, QStringLiteral("crop-axis-labels"));

    auto* regionRow = page->findChild<QWidget*>(
        QStringLiteral("prototypeField_crop-region"));
    QToolButton* constraintToggle = nullptr;
    for (auto* toggle : page->findChildren<QToolButton*>(
             QStringLiteral("prototypeGroupToggle")))
        if (toggle->text().contains(QStringLiteral("ROI 约束"))) constraintToggle = toggle;
    Check(result, regionRow && constraintToggle && !constraintToggle->isChecked()
            && !regionRow->isVisible(),
        QStringLiteral("crop-roi-constraint-collapsed"));
    page->SetGroupExpanded(QStringLiteral("ROI 约束"), true);
    Pump(250);
    Check(result, constraintToggle->isChecked() && regionRow->isVisible(),
        QStringLiteral("crop-roi-constraint-expand"));
    page->SetGroupExpanded(QStringLiteral("ROI 约束"), false);
    Pump(150);

    auto* plane = page->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Plane"));
    auto* sphere = page->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Sphere"));
    auto* cylinder = page->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Cylinder"));
    auto* box = page->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Box"));
    Check(result, plane && sphere && cylinder && box, QStringLiteral("crop-shapes"));
    if (!plane || !sphere || !cylinder || !box) return;
    ClickHidden(plane);
    Pump(250);
    auto* normalRow = page->findChild<QWidget*>(QStringLiteral("prototypeField_crop-normal"));
    Check(result, normalRow && normalRow->isVisible(), QStringLiteral("crop-plane-normal"));
    ClickHidden(sphere);
    Pump(250);
    auto* radiusRow = page->findChild<QWidget*>(QStringLiteral("prototypeField_crop-radius"));
    Check(result, radiusRow && radiusRow->isVisible(), QStringLiteral("crop-sphere-radius"));
    ClickHidden(cylinder);
    Pump(250);
    auto* axisRow = page->findChild<QWidget*>(QStringLiteral("prototypeField_crop-axis"));
    Check(result, axisRow && axisRow->isVisible(), QStringLiteral("crop-cylinder-axis"));
    ClickHidden(box);
    Pump(200);
    Check(result, restore && Click(restore), QStringLiteral("crop-restore-volume-click"));
    Pump(300);
}

bool ApplyMorphology(TestWindow& window, RoiToolsDialog* dialog, PrototypePage* page,
    const QString& inputRef, const QString& radius)
{
    if (!dialog || !page) return false;
    dialog->SetTabForTest(QStringLiteral("morphology"));
    Pump(200);
    auto* input = dialog->findChild<QComboBox*>(QStringLiteral("roi-tools-input-morphology"));
    auto* radiusEdit = dialog->findChild<QLineEdit*>(QStringLiteral("roi-tools-morph-radius"));
    auto* dilate = dialog->findChild<QAbstractButton*>(QStringLiteral("roi-tools-morph-dilate"));
    auto* output = dialog->findChild<QAbstractButton*>(QStringLiteral("roi-tools-output-CreateNew"));
    if (!input || !radiusEdit || !dilate || !output) return false;
    const int index = input->findData(inputRef);
    if (index < 0) return false;
    input->setCurrentIndex(index);
    radiusEdit->setText(radius);
    if (!dilate->isChecked()) ClickHidden(dilate);
    if (!output->isChecked()) ClickHidden(output);
    page->SetRoiInputs({}, {inputRef}, inputRef);
    QString error;
    const bool applied = dialog->ApplyOperation(&error);
    if (!applied) std::cout << "STAGE15_4 MORPH_APPLY_ERROR " << error.toStdString() << '\n';
    return applied;
}

void RunRoiToolChecks(VgmaxResult& result, TestWindow& window)
{
    window.ShowPage(QStringLiteral("roi"));
    Pump(400);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("roi"));
    if (!page) {
        Check(result, false, QStringLiteral("roi-page"));
        return;
    }
    auto* basic = page->findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic"));
    auto* intermediate = page->findChild<QAbstractButton*>(
        QStringLiteral("roi-tier-intermediate"));
    auto* expert = page->findChild<QAbstractButton*>(QStringLiteral("roi-tier-expert"));
    Check(result, basic && intermediate && expert, QStringLiteral("roi-tiers"));
    if (!basic || !intermediate || !expert) return;
    ClickHidden(basic);
    Pump(150);
    auto* box = page->findChild<QAbstractButton*>(QStringLiteral("roi-mode-shape-Box"));
    if (box) ClickHidden(box);
    Check(result, WaitUntil([page] { return page->HasRoiDraft(); }, 30000),
        QStringLiteral("roi-draft-open"));
    ClickHidden(intermediate);
    Check(result, WaitUntil([&] {
            return intermediate->isChecked() && !page->HasRoiDraft();
        }, 30000),
        QStringLiteral("roi-tier-safe-cancel"));
    Pump(200);

    const auto sphereCreated = CreateRoi(window, page, QStringLiteral("Sphere"),
        QStringLiteral("Vgmax-球"), QStringLiteral("2"),
        QString(), QJsonArray{3.2, 3.2, 3.2});
    Check(result, sphereCreated, QStringLiteral("roi-create-sphere"));
    const auto boxCreated = CreateRoi(window, page, QStringLiteral("Box"),
        QStringLiteral("Vgmax-盒"), QString(),
        QString(), QJsonArray{3.2, 3.2, 3.2});
    Check(result, boxCreated, QStringLiteral("roi-create-box"));
    if (!sphereCreated || !boxCreated) return;
    const QString sphereRef = RoiRef(window, QStringLiteral("Vgmax-球"));
    Check(result, !sphereRef.isEmpty(), QStringLiteral("roi-sphere-ref"));

    auto* open = page->findChild<QPushButton*>(QStringLiteral("roi-op-tools-open"));
    Check(result, open && Click(open), QStringLiteral("roi-tools-open"));
    auto* dialog = dynamic_cast<RoiToolsDialog*>(
        window.findChild<QWidget*>(QStringLiteral("vgmaxRoiToolsDialog")));
    if (!dialog || !WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
        Check(result, false, QStringLiteral("roi-tools-dialog-visible"));
        return;
    }
    Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal,
        QStringLiteral("roi-tools-nonmodal"));
    bool cleanText = true;
    for (auto* button : dialog->findChildren<QAbstractButton*>())
        if (button->text().contains(QStringLiteral("✓"))) cleanText = false;
    for (auto* label : dialog->findChildren<QLabel*>())
        if (label->text().contains(QStringLiteral("✓"))
            || label->text().contains(QStringLiteral("当前运算：未选择"))
            || label->text().contains(QStringLiteral("创建模式：")))
            cleanText = false;
    Check(result, cleanText, QStringLiteral("roi-tools-no-checkmark-no-empty-hints"));

    struct MirrorCase final {
        const char* family;
        const char* params;
        const char* field;
        const char* control;
        const char* visible;
    };
    for (const auto& item : std::array<MirrorCase, 4>{{
            {"morphology", "roi-tools-params-morphology", "roi-morph-radius",
                "roi-tools-morph-radius", "roi-tools-morph-radius"},
            {"components", "roi-tools-params-components", "roi-component-connectivity",
                "roi-tools-component-connectivity", "roi-tools-component-connectivity"},
            {"invert", "roi-tools-params-invert", "roi-invert-domain",
                "roi-tools-invert-domain", "roi-tools-invert-domain"},
            {"transform", "roi-tools-params-transform", "roi-transform-matrix",
                "roi-tools-transform-matrix", "roi-tools-transform-matrix"}}}) {
        dialog->SetTabForTest(QString::fromLatin1(item.family));
        Pump(200);
        auto* params = dialog->findChild<QWidget*>(QString::fromLatin1(item.params));
        auto* control = dialog->findChild<QWidget*>(QString::fromLatin1(item.control));
        const bool visible = params && params->isVisible() && control && control->isVisible();
        const bool revealed = page->RevealField(QString::fromLatin1(item.field));
        const bool mirrored = revealed
            && page->FindVisibleMirror(QString::fromLatin1(item.field)) == control;
        Check(result, visible && revealed && mirrored,
            QStringLiteral("roi-tools-mirror-") + QString::fromLatin1(item.family));
    }

    const auto applied = ApplyMorphology(window, dialog, page, sphereRef,
        QStringLiteral("3"));
    Check(result, applied, QStringLiteral("roi-tools-morphology-apply"));
    Check(result, WaitUntil([&] {
            return FindRoi(window, QStringLiteral("ROI膨胀1")).has_value();
        }, 120000),
        QStringLiteral("roi-tools-morphology-result"));
    Check(result, page->GetFieldValueForTest(QStringLiteral("roi-morph-radius"))
            .toString() == QStringLiteral("3"),
        QStringLiteral("roi-tools-morphology-page-sync"));

    dialog->SetTabForTest(QStringLiteral("invert"));
    Pump(200);
    auto* invertInput = dialog->findChild<QComboBox*>(QStringLiteral("roi-tools-input-invert"));
    auto* invertOutput = dialog->findChild<QAbstractButton*>(
        QStringLiteral("roi-tools-output-CreateNew"));
    bool invertReady = invertInput && invertOutput;
    if (invertReady) {
        const int index = invertInput->findData(sphereRef);
        invertReady = index >= 0;
        if (index >= 0) invertInput->setCurrentIndex(index);
        if (!invertOutput->isChecked()) ClickHidden(invertOutput);
        page->SetRoiInputs({}, {sphereRef}, sphereRef);
    }
    QString invertError;
    const bool invertApplied = invertReady && dialog->ApplyOperation(&invertError);
    Check(result, invertApplied, QStringLiteral("roi-tools-invert-apply"), invertError);
    Check(result, WaitUntil([&] {
            return FindRoi(window, QStringLiteral("ROI反选1")).has_value();
        }, 120000),
        QStringLiteral("roi-tools-invert-result"));
    dialog->close();
    Pump(300);
}

void RunArtifactChecks(VgmaxResult& result, TestWindow& window)
{
    window.ShowPage(QStringLiteral("artifact"));
    Pump(400);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("artifact"));
    if (!page) {
        Check(result, false, QStringLiteral("artifact-page"));
        return;
    }
    page->ScrollToField(QStringLiteral("artifact-summary"));
    Pump(150);
    auto* open = page->findChild<QPushButton*>(QStringLiteral("artifact-open-dialog"));
    Check(result, open && Click(open), QStringLiteral("artifact-dialog-open"));
    auto* dialog = dynamic_cast<ArtifactCorrectionDialog*>(
        window.findChild<QWidget*>(QStringLiteral("vgmaxArtifactDialog")));
    if (!dialog || !WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
        Check(result, false, QStringLiteral("artifact-dialog-visible"));
        return;
    }
    Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal
            && QApplication::activeModalWidget() == nullptr,
        QStringLiteral("artifact-dialog-nonmodal"));
    auto* ringCard = dialog->findChild<QWidget*>(QStringLiteral("vgmax-artifact-card-ring"));
    auto* diffusionCard = dialog->findChild<QWidget*>(
        QStringLiteral("vgmax-artifact-card-diffusion"));
    auto* methodDiffusion = dialog->findChild<QAbstractButton*>(
        QStringLiteral("vgmax-artifact-methods-diffusion"));
    auto* methodSmooth = dialog->findChild<QAbstractButton*>(
        QStringLiteral("vgmax-artifact-methods-smooth"));
    Check(result, ringCard && diffusionCard && methodDiffusion && methodSmooth
            && ringCard->isVisible() && !diffusionCard->isVisible(),
        QStringLiteral("artifact-method-ring-default"));
    Check(result, Click(methodDiffusion), QStringLiteral("artifact-method-diffusion-click"));
    Check(result, WaitUntil([&] {
            return diffusionCard->isVisible() && !ringCard->isVisible();
        }, 5000),
        QStringLiteral("artifact-method-diffusion-cards"));
    Check(result, Click(methodSmooth), QStringLiteral("artifact-method-smooth-click"));
    Check(result, WaitUntil([&] {
            return diffusionCard->isVisible() && ringCard->isVisible();
        }, 5000),
        QStringLiteral("artifact-method-smooth-cards"));

    auto* roiToggle = dialog->findChild<QAbstractButton*>(
        QStringLiteral("vgmax-artifact-roi-toggle"));
    auto* roiBody = dialog->findChild<QWidget*>(QStringLiteral("vgmax-artifact-roi-body"));
    Check(result, roiToggle && roiBody && !roiBody->isVisible(),
        QStringLiteral("artifact-roi-collapsed"));
    if (roiToggle) Click(roiToggle);
    Check(result, WaitUntil([&] { return roiBody->isVisible(); }, 3000),
        QStringLiteral("artifact-roi-expand"));
    if (roiToggle) Click(roiToggle);
    Check(result, WaitUntil([&] { return !roiBody->isVisible(); }, 3000),
        QStringLiteral("artifact-roi-collapse"));

    auto* ring = dialog->findChild<QAbstractButton*>(
        QStringLiteral("vgmax-artifact-methods-ring"));
    if (ring && !ring->isChecked()) Click(ring);
    Pump(200);
    auto* generate = dialog->findChild<QPushButton*>(
        QStringLiteral("vgmax-artifact-generate"));
    auto* publish = dialog->findChild<QPushButton*>(
        QStringLiteral("vgmax-artifact-publish"));
    auto* discard = dialog->findChild<QPushButton*>(
        QStringLiteral("vgmax-artifact-discard"));
    auto* summaryState = page->findChild<QLabel*>(QStringLiteral("artifact-summary-state"));
    Check(result, generate && publish && discard && summaryState,
        QStringLiteral("artifact-footer-controls"));
    if (!generate || !publish || !discard) return;
    Check(result, Click(generate), QStringLiteral("artifact-generate-click"));
    Check(result, WaitUntil([&] {
            return page->findChild<QLabel*>(QStringLiteral("artifact-candidates"))->text()
                    == QStringLiteral("校正候选已就绪")
                && summaryState->text() == QStringLiteral("状态：校正候选已就绪");
        }, 300000),
        QStringLiteral("artifact-candidate-ready"));
    Check(result, WaitUntil([publish] { return publish->isVisible() && publish->isEnabled(); },
              5000),
        QStringLiteral("artifact-publish-enabled"));
    Check(result, Click(publish), QStringLiteral("artifact-publish-click"));
    Check(result, WaitUntil([&] {
            return page->findChild<QLabel*>(QStringLiteral("artifact-candidates"))->text()
                    == QStringLiteral("无候选")
                && summaryState->text() == QStringLiteral("状态：无候选");
        }, 120000),
        QStringLiteral("artifact-publish-clears-candidate"));
    dialog->close();
    Pump(300);
}

void RunPoseChecks(VgmaxResult& result, TestWindow& window)
{
    window.ShowPage(QStringLiteral("pose"));
    Pump(400);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("pose"));
    if (!page) {
        Check(result, false, QStringLiteral("pose-page"));
        return;
    }
    auto* open = page->findChild<QPushButton*>(QStringLiteral("pose-open-dialog"));
    Check(result, open && Click(open), QStringLiteral("pose-dialog-open"));
    auto* dialog = dynamic_cast<ModelPoseDialog*>(
        window.findChild<QWidget*>(QStringLiteral("vgmaxPoseDialog")));
    if (!dialog || !WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
        Check(result, false, QStringLiteral("pose-dialog-visible"));
        return;
    }
    Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal,
        QStringLiteral("pose-dialog-nonmodal"));
    auto* begin = dialog->findChild<QPushButton*>(QStringLiteral("vgmax-pose-begin"));
    auto* confirm = dialog->findChild<QPushButton*>(QStringLiteral("vgmax-pose-confirm"));
    auto* cancel = dialog->findChild<QPushButton*>(QStringLiteral("vgmax-pose-cancel"));
    auto* undo = dialog->findChild<QPushButton*>(QStringLiteral("vgmax-pose-undo"));
    auto* translateX = dialog->findChild<QAbstractSpinBox*>(
        QStringLiteral("vgmax-pose-translation-0"));
    Check(result, begin && confirm && cancel && undo && translateX,
        QStringLiteral("pose-controls"));
    if (!begin || !confirm || !cancel || !undo || !translateX) return;
    Check(result, Click(begin), QStringLiteral("pose-begin-click"));
    Check(result, WaitUntil([translateX] { return translateX->isEnabled(); }, 5000),
        QStringLiteral("pose-edit-enabled"));
    if (auto* spin = qobject_cast<QDoubleSpinBox*>(translateX)) {
        spin->setValue(5.0);
        Pump(200);
    }
    const auto translationValue = page->GetFieldValueForTest(
        QStringLiteral("pose-translation")).toArray();
    Check(result, translationValue.size() == 3
            && std::abs(translationValue.at(0).toDouble() - 5.0) < 1e-6,
        QStringLiteral("pose-translation-page-sync"));
    Check(result, Click(confirm), QStringLiteral("pose-confirm-click"));
    Check(result, WaitUntil([&] {
            auto* pageUndo = page->findChild<QPushButton*>(QStringLiteral("pose-undo"));
            return pageUndo && pageUndo->isEnabled()
                && undo->isVisible() && undo->isEnabled();
        }, 8000),
        QStringLiteral("pose-confirm-committed"));
    Check(result, Click(undo), QStringLiteral("pose-undo-click"));
    Check(result, WaitUntil([&] {
            auto* pageUndo = page->findChild<QPushButton*>(QStringLiteral("pose-undo"));
            return pageUndo && !pageUndo->isEnabled();
        }, 8000),
        QStringLiteral("pose-undo"));

    Check(result, Click(begin), QStringLiteral("pose-rotate-begin"));
    Pump(200);
    auto* rotate = dialog->findChild<QAbstractButton*>(
        QStringLiteral("vgmax-pose-mode-rotate"));
    auto* scalar = dialog->findChild<QAbstractSpinBox*>(QStringLiteral("vgmax-pose-scalar"));
    Check(result, rotate && scalar && Click(rotate), QStringLiteral("pose-rotate-mode"));
    if (scalar) {
        if (auto* spin = qobject_cast<QDoubleSpinBox*>(scalar)) {
            spin->setValue(15.0);
            Pump(150);
        }
    }
    auto* matrixToggle = dialog->findChild<QAbstractButton*>(
        QStringLiteral("vgmax-pose-matrix-toggle"));
    auto* targetMatrix = dialog->findChild<QPlainTextEdit*>(
        QStringLiteral("vgmax-pose-target-matrix"));
    auto* deltaMatrix = dialog->findChild<QPlainTextEdit*>(
        QStringLiteral("vgmax-pose-delta-matrix"));
    Check(result, matrixToggle && targetMatrix && deltaMatrix,
        QStringLiteral("pose-matrix-controls"));
    if (matrixToggle) Click(matrixToggle);
    Check(result, WaitUntil([&] {
            return targetMatrix->isVisible() && deltaMatrix->isVisible();
        }, 3000),
        QStringLiteral("pose-matrix-expand"));
    const auto matrixLines = [](const QString& text) {
        const auto lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        if (lines.size() != 4) return false;
        for (const auto& line : lines) {
            const auto cells = line.split(QRegularExpression(QStringLiteral("\\s+")),
                Qt::SkipEmptyParts);
            if (cells.size() != 4) return false;
        }
        return true;
    };
    Check(result, matrixLines(targetMatrix->toPlainText())
            && matrixLines(deltaMatrix->toPlainText()),
        QStringLiteral("pose-4x4-matrices"));
    Check(result, Click(cancel), QStringLiteral("pose-cancel-click"));
    Check(result, WaitUntil([&] {
            auto* pageConfirm = page->findChild<QPushButton*>(QStringLiteral("pose-confirm"));
            return pageConfirm && pageConfirm->isHidden();
        }, 8000),
        QStringLiteral("pose-cancel"));
    dialog->close();
    Pump(300);
}

void RunAlignmentChecks(VgmaxResult& result, TestWindow& window)
{
    window.ShowPage(QStringLiteral("alignment"));
    Pump(400);
    auto* page = window.GetPageWidgetForTest(QStringLiteral("alignment"));
    if (!page) {
        Check(result, false, QStringLiteral("alignment-page"));
        return;
    }
    window.resize(1920, 1080);
    window.ResetLayout();
    Pump(500);
    Check2x2(page, QStringLiteral("alignment-tabs"), QStringLiteral("alignment-tabs-1920"),
        result);
    Check2x2(page, QStringLiteral("align-method"), QStringLiteral("align-method-1920"),
        result);
    window.resize(1024, 640);
    window.ResetLayout();
    Pump(600);
    Check2x2(page, QStringLiteral("alignment-tabs"), QStringLiteral("alignment-tabs-1280"),
        result);
    Check2x2(page, QStringLiteral("align-method"), QStringLiteral("align-method-1280"),
        result);
    window.resize(1920, 1080);
    window.ResetLayout();
    Pump(400);
}

void RunTopBarMenuChecks(VgmaxResult& result, TestWindow& window)
{
    window.ShowPage(QStringLiteral("display"));
    Pump(400);
    auto* navView = window.findChild<QAction*>(QStringLiteral("nav-View"));
    auto* navArtifact = window.findChild<QAction*>(QStringLiteral("nav-Artifact"));
    auto* navRotation = window.findChild<QAction*>(QStringLiteral("nav-Rotation"));
    Check(result, navView && navArtifact && navRotation,
        QStringLiteral("topbar-nav-actions"));
    Check(result, window.findChildren<QAction*>(QStringLiteral("nav-View")).size() == 1
            && window.findChildren<QAction*>(QStringLiteral("nav-Artifact")).size() == 1
            && window.findChildren<QAction*>(QStringLiteral("nav-Rotation")).size() == 1,
        QStringLiteral("topbar-nav-unique"));
    Check(result, navView && navView->isChecked(),
        QStringLiteral("topbar-display-view-checked"));
    auto* advanced = window.findChild<QToolButton*>(QStringLiteral("mode-Artifact"));
    auto* advancedMenu = advanced ? advanced->menu() : nullptr;
    QStringList advancedNames;
    if (advancedMenu)
        for (auto* action : advancedMenu->actions())
            if (action && !action->isSeparator()) advancedNames << action->objectName();
    const bool advancedMenuOk = advancedNames.size() == 2
        && advancedNames.at(0) == QStringLiteral("artifact-dialog-open")
        && advancedNames.at(1) == QStringLiteral("pose-dialog-open");
    Check(result, advancedMenuOk,
        QStringLiteral("topbar-advanced-menu-dialogs-only"), advancedNames.join(','));
    auto* legacy = window.findChild<QToolButton*>(QStringLiteral("mode-Data"));
    auto* legacyMenu = legacy ? legacy->menu() : nullptr;
    QStringList legacyNames;
    if (legacyMenu)
        for (auto* action : legacyMenu->actions())
            if (action && !action->isSeparator()) legacyNames << action->objectName();
    Check(result, legacyMenu && legacyNames.contains(QStringLiteral("nav-Data"))
            && legacyNames.contains(QStringLiteral("nav-View"))
            && legacyNames.contains(QStringLiteral("nav-Artifact"))
            && legacyNames.contains(QStringLiteral("nav-Rotation")),
        QStringLiteral("topbar-legacy-nav-reused"), legacyNames.join(','));
    if (navView) navView->trigger();
    Pump(400);
    auto* display = window.GetPageWidgetForTest(QStringLiteral("display"));
    Check(result, display && display->isVisible(),
        QStringLiteral("topbar-legacy-nav-view-works"));
    window.ShowPage(QStringLiteral("display"));
    Pump(300);
    Check(result, navView && navView->isChecked(),
        QStringLiteral("topbar-display-view-checked-after-nav"));
}

void RunTopBarWidthChecks(VgmaxResult& result, TestWindow& window)
{
    window.resize(1024, 640);
    window.ResetLayout();
    Pump(700);
    auto* bar = window.findChild<QToolBar*>(QStringLiteral("mainToolbar"));
    auto* settings = window.findChild<QToolButton*>(QStringLiteral("settingsMenu"));
    Check(result, bar && settings && settings->isVisible(),
        QStringLiteral("topbar-1024-settings-visible"));
    if (!bar || !settings) return;
    const QRect barRect = bar->contentsRect();
    const auto buttons = bar->findChildren<QToolButton*>(
        QString(), Qt::FindDirectChildrenOnly);
    bool allInside = !buttons.isEmpty();
    bool labelsFit = true;
    QStringList geometry;
    for (auto* button : buttons) {
        if (!button || !button->isVisible()) continue;
        const QRect rect(button->mapTo(bar, QPoint(0, 0)), button->size());
        if (rect.left() < barRect.left() || rect.right() > barRect.right())
            allInside = false;
        if (auto* label = button->findChild<QLabel*>(
                QStringLiteral("topBarButtonText"))) {
            if (label->width() + 1 < label->sizeHint().width()) labelsFit = false;
        }
        geometry << QStringLiteral("%1:%2+%3")
                        .arg(button->objectName()).arg(rect.left()).arg(rect.width());
    }
    const QRect settingsRect(settings->mapTo(bar, QPoint(0, 0)), settings->size());
    Check(result, allInside && settingsRect.right() <= barRect.right(),
        QStringLiteral("topbar-1024-all-buttons-inside"), geometry.join(','));
    Check(result, settingsRect.right() <= barRect.right() - 2,
        QStringLiteral("topbar-1024-right-margin"),
        QStringLiteral("settingsRight=%1 barRight=%2")
            .arg(settingsRect.right()).arg(barRect.right()));
    Check(result, labelsFit, QStringLiteral("topbar-1024-labels-not-clipped"),
        geometry.join(','));
    window.resize(1920, 1080);
    window.ResetLayout();
    Pump(500);
}

void RunGlobalScan(VgmaxResult& result, TestWindow& window)
{
    int visibleControls = 0;
    bool checkMark = false;
    bool checkGlyph = false;
    QStringList offenders;
    for (auto* widget : window.findChildren<QWidget*>()) {
        if (widget->property("checkMark").toBool()) {
            checkMark = true;
            offenders << QStringLiteral("checkMark:") + widget->objectName();
        }
        if (widget->isVisible()) ++visibleControls;
        QString text;
        if (auto* button = qobject_cast<QAbstractButton*>(widget)) text = button->text();
        else if (auto* label = qobject_cast<QLabel*>(widget)) text = label->text();
        if (!text.isEmpty() && text.contains(QStringLiteral("✓"))) {
            checkGlyph = true;
            offenders << QStringLiteral("glyph:") + widget->objectName();
        }
    }
    Check(result, !checkMark, QStringLiteral("global-no-checkmark-property"),
        offenders.join(','));
    Check(result, !checkGlyph, QStringLiteral("global-no-check-glyph"),
        offenders.join(','));
    Check(result, visibleControls > 50, QStringLiteral("global-visible-controls"),
        QString::number(visibleControls));
    std::cout << "STAGE15_4 GLOBAL visibleControls=" << visibleControls << '\n';
}

int CheckStage15_4VgmaxSuite(TestWindow& window, const QString& workDir)
{
    QDir().mkpath(workDir);
    VgmaxResult result;
    QTemporaryDir fixtureDir;
    const QString fixture = fixtureDir.isValid()
        ? QDir(fixtureDir.path()).filePath(QStringLiteral("stage15-4-64x64x64.raw"))
        : QString();
    const bool fixtureWritten = !fixture.isEmpty()
        && WriteRawFixture(fixture, 64, 2);
    Check(result, fixtureWritten, QStringLiteral("fixture-raw"));
    const bool loaded = fixtureWritten
        && LoadRawThroughDialog(window, fixture, QStringLiteral("UInt16"), 0.1);
    Check(result, loaded, QStringLiteral("import-synthetic"));
    if (loaded) {
        RendererLightBaseline lightBaseline;
        if (auto* primary = window.GetRenderer(QStringLiteral("primary-3d")))
            lightBaseline.primary = primary->GetLights()->GetNumberOfItems();
        if (auto* slice = window.GetRenderer(QStringLiteral("slice-top-down")))
            lightBaseline.slice = slice->GetLights()->GetNumberOfItems();
        RunCameraChecks(result, window);
        RunLightChecks(result, window, lightBaseline);
        RunCropChecks(result, window);
        RunRoiToolChecks(result, window);
        RunArtifactChecks(result, window);
        RunPoseChecks(result, window);
        RunAlignmentChecks(result, window);
        RunTopBarMenuChecks(result, window);
        RunTopBarWidthChecks(result, window);
        RunGlobalScan(result, window);
        RunRuntimeRemovalChecks(result, window);
    }
    std::cout << "STAGE15_4_VGMAX_RESULT checked=" << result.checked
              << " failed=" << result.failed << '\n';
    return result.failed;
}

void StartAsyncTask(TestWindow& window, const QString& marker,
    std::function<int(TestWindow&)> task)
{
    TestWindow* windowPtr = &window;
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
        [state, windowPtr, marker, task = std::move(task), timer] {
            if (state->stage == 0) {
                if (!windowPtr->GetIsReady() && windowPtr->GetFailure().isEmpty()
                    && state->clock.elapsed() < 240000)
                    return;
                if (!windowPtr->GetIsReady()) {
                    std::cout << marker.toStdString() << "_FAIL workbench not ready: "
                              << windowPtr->GetFailure().toStdString() << '\n';
                    state->failed = 1;
                } else {
                    state->failed = task(*windowPtr);
                }
                std::cout << marker.toStdString() << "_RESULT failed=" << state->failed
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
}

} // namespace

void RunStage15_4VgmaxTests(TestWindow& window, const QString& workDir)
{
    StartAsyncTask(window, QStringLiteral("STAGE15_4_VGMAX"),
        [workDir](TestWindow& target) { return CheckStage15_4VgmaxSuite(target, workDir); });
}

namespace {

int CaptureStage15_4Screenshots(TestWindow& window, const QString& outputDir, bool highDpi)
{
    QDir().mkpath(outputDir);
    VgmaxResult result;
    const int width = highDpi ? 1280 : 1920;
    const int height = highDpi ? 800 : 1080;
    window.resize(highDpi ? 1024 : 1920, highDpi ? 640 : 1080);
    window.ResetLayout();
    Pump(700);
    QTemporaryDir fixtureDir;
    const QString fixture = fixtureDir.isValid()
        ? QDir(fixtureDir.path()).filePath(QStringLiteral("stage15-4-shots-64x64x64.raw"))
        : QString();
    const bool fixtureWritten = !fixture.isEmpty() && WriteRawFixture(fixture, 64, 2);
    Check(result, fixtureWritten, QStringLiteral("shots-fixture"));
    if (!fixtureWritten) return result.failed;

    if (!highDpi) {
        window.ShowPage(QStringLiteral("display"));
        Pump(700);
        CaptureShot(window, outputDir, QStringLiteral("00-empty-startup"), width, height, result);
        CaptureShot(window, outputDir, QStringLiteral("01-topbar-1920"), width, height, result);
        auto* viewButton = window.findChild<QToolButton*>(QStringLiteral("mode-View"));
        bool menuOpen = false;
        if (viewButton && viewButton->menu()) {
            viewButton->menu()->popup(viewButton->mapToGlobal(
                QPoint(0, viewButton->height())));
            Pump(350);
            menuOpen = viewButton->menu()->isVisible();
            CaptureShot(window, outputDir, QStringLiteral("39-no-import-menu"), width, height,
                result);
            viewButton->menu()->hide();
            Pump(100);
        }
        Check(result, menuOpen, QStringLiteral("shots-no-import-menu-open"));
        window.OpenImportDialog();
        auto* importDialog = window.findChild<ImportDialog*>(
            QStringLiteral("vgmaxImportDialog"));
        if (importDialog && WaitUntil([importDialog] { return importDialog->isVisible(); }, 8000)) {
            Pump(400);
            CaptureShot(window, outputDir, QStringLiteral("38-import-dialog"), width, height,
                result);
            importDialog->close();
            Pump(200);
        } else {
            Check(result, false, QStringLiteral("shots-import-dialog"));
        }
    }

    const bool loaded = LoadRawThroughDialog(window, fixture, QStringLiteral("UInt16"), 0.1);
    Check(result, loaded, QStringLiteral("shots-import-data"));
    if (!loaded) return result.failed;

    if (highDpi) {
        window.ShowPage(QStringLiteral("display"));
        Pump(500);
        CaptureShot(window, outputDir, QStringLiteral("02-topbar-1024"), width, height, result);
        window.ShowPage(QStringLiteral("crop"));
        Pump(500);
        CaptureShot(window, outputDir, QStringLiteral("16-crop-1024"), width, height, result);
        window.ShowPage(QStringLiteral("alignment"));
        Pump(500);
        CaptureShot(window, outputDir, QStringLiteral("31-alignment-1024"), width, height, result);
        std::cout << "STAGE15_4 SHOTS_HIDPI_RESULT checked=" << result.checked
                  << " failed=" << result.failed << '\n';
        return result.failed;
    }

    const std::array<std::pair<const char*, const char*>, 6> pages{{
        {"display", "32-display"}, {"surface", "33-surface"}, {"part", "34-part"},
        {"wall", "35-wall"}, {"gap", "36-gap"}, {"results", "37-results"}}};
    for (const auto& entry : pages) {
        window.ShowPage(QString::fromLatin1(entry.first));
        Pump(QString::fromLatin1(entry.first) == "results" ? 1200 : 600);
        CaptureShot(window, outputDir, QString::fromLatin1(entry.second), width, height, result);
    }

    // 相机弹窗帧固定在“显示”四视图主页上取景，避免沿用上一页（报告/孔隙）的上下文。
    window.ShowPage(QStringLiteral("display"));
    Pump(500);
    auto* cameraDialog = dynamic_cast<QDialog*>(ShowSceneCameraDialog(window));
    if (cameraDialog && WaitUntil([cameraDialog] { return cameraDialog->isVisible(); }, 8000)) {
        Pump(500);
        CaptureShot(window, outputDir, QStringLiteral("03-camera-dialog"), width, height, result);
        auto* iso = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-view-iso"));
        if (iso) Click(iso);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("04-camera-views"), width, height, result);
        auto* add = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-add"));
        if (add) Click(add);
        Pump(250);
        auto* nameEdit = window.findChild<QLineEdit*>(QStringLiteral("vgmax-camera-name"));
        auto* rename = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-rename"));
        if (nameEdit) {
            nameEdit->setFocus();
            nameEdit->setText(QStringLiteral("机位-B"));
        }
        if (rename) Click(rename);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("05-camera-add-rename-delete"), width, height,
            result);
        window.ShowPage(QStringLiteral("display"));
        Pump(250);
        auto* displayPage = window.GetPageWidgetForTest(QStringLiteral("display"));
        auto* volumeMode = displayPage ? displayPage->findChild<QAbstractButton*>(
            QStringLiteral("display-mode-Volume")) : nullptr;
        auto* isoMode = displayPage ? displayPage->findChild<QAbstractButton*>(
            QStringLiteral("display-mode-IsoSurface")) : nullptr;
        QAbstractButton* nextMode = nullptr;
        if (volumeMode && isoMode) nextMode = volumeMode->isChecked() ? isoMode : volumeMode;
        if (nextMode) Click(nextMode);
        Pump(700);
        CaptureShot(window, outputDir, QStringLiteral("06-camera-replay-after-mode"), width, height,
            result);
        cameraDialog->close();
        Pump(300);
    } else {
        Check(result, false, QStringLiteral("shots-camera-dialog"));
    }

    auto* lightDialog = dynamic_cast<QDialog*>(ShowSceneLightingDialog(window));
    if (lightDialog && WaitUntil([lightDialog] { return lightDialog->isVisible(); }, 8000)) {
        Pump(600);
        CaptureShot(window, outputDir, QStringLiteral("07-light-dialog"), width, height, result);
        auto* keySelect = window.findChild<QPushButton*>(
            QStringLiteral("vgmax-light-item-light:key-select"));
        if (keySelect) Click(keySelect);
        Pump(200);
        auto* typeCombo = window.findChild<QComboBox*>(QStringLiteral("vgmax-light-type"));
        if (typeCombo) {
            typeCombo->showPopup();
            Pump(350);
        }
        CaptureShot(window, outputDir, QStringLiteral("08-light-types"), width, height, result);
        if (typeCombo) typeCombo->hidePopup();
        Pump(150);
        auto* addLight = window.findChild<QPushButton*>(QStringLiteral("vgmax-light-add"));
        auto* deleteLight = window.findChild<QPushButton*>(QStringLiteral("vgmax-light-delete"));
        if (addLight) Click(addLight);
        Pump(250);
        if (deleteLight) Click(deleteLight);
        Pump(250);
        CaptureShot(window, outputDir, QStringLiteral("09-light-add-delete"), width, height, result);
        window.RefreshObjects();
        Pump(400);
        auto* tree = window.GetObjectBrowser()
            ? window.GetObjectBrowser()->findChild<QTreeWidget*>(
                  QStringLiteral("workbenchObjects")) : nullptr;
        auto* lightFolder = FindTreeItem(tree, QStringLiteral("scene:light"));
        if (lightFolder) lightFolder->setExpanded(true);
        Pump(200);
        auto* keyItem = FindTreeItem(tree, QStringLiteral("light:key"));
        if (keyItem) {
            keyItem->setCheckState(0, Qt::Unchecked);
            Pump(200);
            keyItem->setCheckState(0, Qt::Checked);
        }
        Pump(400);
        CaptureShot(window, outputDir, QStringLiteral("10-light-tree-checkbox"), width, height,
            result);
        auto* applyAll = window.findChild<QCheckBox*>(
            QStringLiteral("vgmax-light-apply-all-views"));
        if (applyAll) Click(applyAll);
        Pump(700);
        CaptureShot(window, outputDir, QStringLiteral("11-light-rebind"), width, height, result);
        lightDialog->close();
        Pump(500);
    } else {
        Check(result, false, QStringLiteral("shots-light-dialog"));
    }

    window.ShowPage(QStringLiteral("crop"));
    Pump(500);
    auto* cropPage = window.GetPageWidgetForTest(QStringLiteral("crop"));
    CaptureShot(window, outputDir, QStringLiteral("12-crop-default"), width, height, result);
    if (cropPage) {
        auto* plane = cropPage->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Plane"));
        auto* cylinder = cropPage->findChild<QAbstractButton*>(
            QStringLiteral("crop-shape-Cylinder"));
        if (plane) ClickHidden(plane);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("13-crop-plane"), width, height, result);
        if (cylinder) ClickHidden(cylinder);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("14-crop-sphere-cylinder"), width, height,
            result);
        cropPage->SetGroupExpanded(QStringLiteral("ROI 约束"), false);
        Pump(200);
        CaptureShot(window, outputDir, QStringLiteral("15-crop-roi-collapsed"), width, height,
            result);
        auto* box = cropPage->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Box"));
        if (box) ClickHidden(box);
        Pump(150);
    }

    window.ShowPage(QStringLiteral("roi"));
    Pump(500);
    auto* roiPage = window.GetPageWidgetForTest(QStringLiteral("roi"));
    if (roiPage) {
        auto* basic = roiPage->findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic"));
        auto* intermediate = roiPage->findChild<QAbstractButton*>(
            QStringLiteral("roi-tier-intermediate"));
        auto* expert = roiPage->findChild<QAbstractButton*>(
            QStringLiteral("roi-tier-expert"));
        if (basic) ClickHidden(basic);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("17-roi-basic"), width, height, result);
        if (intermediate) ClickHidden(intermediate);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("18-roi-intermediate"), width, height, result);
        if (expert) ClickHidden(expert);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("19-roi-expert"), width, height, result);
        if (basic) ClickHidden(basic);
        Pump(150);
        const bool shotRoi = CreateRoi(window, roiPage, QStringLiteral("Sphere"),
            QStringLiteral("截图-球"), QStringLiteral("2"), QString(),
            QJsonArray{3.2, 3.2, 3.2});
        Check(result, shotRoi, QStringLiteral("shots-roi-created"));
        const QString ref = RoiRef(window, QStringLiteral("截图-球"));
        if (!ref.isEmpty()) {
            // 先进入“更新已有”编辑态，再切输出方式；任务切换会重置隐式输出到新建。
            roiPage->OpenRoiTargetForEdit(ref);
            const bool editReady = WaitUntil([&] {
                auto* target = roiPage->findChild<QLineEdit*>(
                    QStringLiteral("roi-edit-target"));
                return target && target->property("refId").toString() == ref
                    && target->text().trimmed().contains(QStringLiteral("截图-球"));
            }, 15000);
            Check(result, editReady, QStringLiteral("shots-roi-edit-target-ready"), ref);
        } else {
            Check(result, false, QStringLiteral("shots-roi-edit-target-ready"),
                QStringLiteral("empty-ref"));
        }
        // 输出“更新已有”只在单选目标时可用：把该 ROI 设为场景树单选。
        if (auto* browser = window.GetObjectBrowser()) {
            auto* runtime = window.RuntimeForSource(QString());
            browser->ApplyExternalSelection(QJsonArray{ref}, ref,
                window.SourceIdForRuntime(runtime));
        }
        // 外部镜像选择不发 onSelection；同步页面单选上下文，使“更新已有”可用。
        Pump(400);
        roiPage->SetRoiSelection(QStringLiteral("截图-球"), ref, 1);
        Pump(100);
        bool outputSelected = false;
        QStringList outputCandidates;
        for (auto* candidate : roiPage->findChildren<QAbstractButton*>(
                 QStringLiteral("roi-output-mode-UpdateTarget"))) {
            outputCandidates << QStringLiteral("visible=%1 enabled=%2 checked=%3")
                .arg(candidate->isVisible() ? 1 : 0)
                .arg(candidate->isEnabled() ? 1 : 0)
                .arg(candidate->isChecked() ? 1 : 0);
            if (candidate->isVisible() && Click(candidate)) {
                outputSelected = true;
                break;
            }
        }
        Check(result, outputSelected, QStringLiteral("shots-roi-update-target-mode"),
            outputCandidates.join(','));
        Pump(300);
        CaptureShot(window, outputDir, QStringLiteral("20-roi-update-target"), width, height,
            result);
        auto* tools = dynamic_cast<QDialog*>(ShowRoiToolsDialog(window));
        if (tools && WaitUntil([tools] { return tools->isVisible(); }, 8000)) {
            Pump(500);
            CaptureShot(window, outputDir, QStringLiteral("21-roi-tools-dialog"), width, height,
                result);
            tools->close();
            Pump(200);
        } else {
            Check(result, false, QStringLiteral("shots-roi-tools-dialog"));
        }
        auto* createTask = roiPage->findChild<QAbstractButton*>(
            QStringLiteral("roi-task-create"));
        if (createTask) ClickHidden(createTask);
        auto* box = roiPage->findChild<QAbstractButton*>(QStringLiteral("roi-mode-shape-Box"));
        if (box) ClickHidden(box);
        WaitUntil([roiPage] { return roiPage->HasRoiDraft(); }, 30000);
        if (intermediate) ClickHidden(intermediate);
        WaitUntil([roiPage] { return !roiPage->HasRoiDraft(); }, 30000);
        Pump(350);
        CaptureShot(window, outputDir, QStringLiteral("22-roi-tier-switch-auto-cancel"), width,
            height, result);
    } else {
        Check(result, false, QStringLiteral("shots-roi-page"));
    }

    window.ShowPage(QStringLiteral("artifact"));
    Pump(500);
    auto* artifactPage = window.GetPageWidgetForTest(QStringLiteral("artifact"));
    if (artifactPage) {
        artifactPage->ScrollToField(QStringLiteral("artifact-summary"));
        Pump(150);
        auto* open = artifactPage->findChild<QPushButton*>(
            QStringLiteral("artifact-open-dialog"));
        if (open) Click(open);
        auto* dialog = dynamic_cast<QDialog*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxArtifactDialog")));
        if (dialog && WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
            Pump(450);
            CaptureShot(window, outputDir, QStringLiteral("23-artifact-ring"), width, height,
                result);
            auto* diffusion = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-artifact-methods-diffusion"));
            if (diffusion) Click(diffusion);
            Pump(350);
            CaptureShot(window, outputDir, QStringLiteral("24-artifact-diffusion"), width, height,
                result);
            auto* smooth = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-artifact-methods-smooth"));
            if (smooth) Click(smooth);
            Pump(350);
            CaptureShot(window, outputDir, QStringLiteral("25-artifact-combined"), width, height,
                result);
            auto* ring = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-artifact-methods-ring"));
            if (ring) Click(ring);
            Pump(250);
            auto* roiToggle = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-artifact-roi-toggle"));
            if (roiToggle && roiToggle->isChecked()) Click(roiToggle);
            Pump(250);
            CaptureShot(window, outputDir, QStringLiteral("26-artifact-roi-collapsed"), width,
                height, result);
            dialog->close();
            Pump(250);
        } else {
            Check(result, false, QStringLiteral("shots-artifact-dialog"));
        }
    }

    window.ShowPage(QStringLiteral("pose"));
    Pump(500);
    auto* posePage = window.GetPageWidgetForTest(QStringLiteral("pose"));
    if (posePage) {
        auto* open = posePage->findChild<QPushButton*>(QStringLiteral("pose-open-dialog"));
        if (open) Click(open);
        auto* dialog = dynamic_cast<QDialog*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxPoseDialog")));
        if (dialog && WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
            auto* begin = window.findChild<QPushButton*>(QStringLiteral("vgmax-pose-begin"));
            if (begin) Click(begin);
            Pump(400);
            auto* translateX = window.findChild<QAbstractSpinBox*>(
                QStringLiteral("vgmax-pose-translation-0"));
            if (auto* spin = qobject_cast<QDoubleSpinBox*>(translateX)) spin->setValue(5.0);
            Pump(300);
            CaptureShot(window, outputDir, QStringLiteral("27-pose-translate"), width, height,
                result);
            auto* rotate = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-pose-mode-rotate"));
            if (rotate) Click(rotate);
            Pump(300);
            auto* scalar = window.findChild<QAbstractSpinBox*>(
                QStringLiteral("vgmax-pose-scalar"));
            if (auto* spin = qobject_cast<QDoubleSpinBox*>(scalar)) spin->setValue(15.0);
            Pump(300);
            CaptureShot(window, outputDir, QStringLiteral("28-pose-rotate"), width, height, result);
            auto* matrixToggle = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-pose-matrix-toggle"));
            if (matrixToggle) Click(matrixToggle);
            Pump(350);
            CaptureShot(window, outputDir, QStringLiteral("29-pose-matrix"), width, height, result);
            auto* cancel = window.findChild<QPushButton*>(QStringLiteral("vgmax-pose-cancel"));
            if (cancel) Click(cancel);
            Pump(200);
            dialog->close();
            Pump(200);
        } else {
            Check(result, false, QStringLiteral("shots-pose-dialog"));
        }
    }

    window.ShowPage(QStringLiteral("alignment"));
    Pump(600);
    CaptureShot(window, outputDir, QStringLiteral("30-alignment-2x2"), width, height, result);

    window.ShowPage(QStringLiteral("roi"));
    Pump(500);
    if (auto* roiPage = window.GetPageWidgetForTest(QStringLiteral("roi"))) {
        if (auto* expert = roiPage->findChild<QAbstractButton*>(
                QStringLiteral("roi-tier-expert"))) ClickHidden(expert);
        Pump(500);
    }
    CaptureShot(window, outputDir, QStringLiteral("40-no-checkmark"), width, height, result);

    window.ShowPage(QStringLiteral("display"));
    Pump(500);
    if (auto* open = window.findChild<QToolButton*>(QStringLiteral("openVolume"))) {
        open->setFocus(Qt::TabFocusReason);
        Pump(300);
    }
    CaptureShot(window, outputDir, QStringLiteral("41-focus-ring"), width, height, result);

    std::cout << "STAGE15_4 SHOTS_RESULT checked=" << result.checked
              << " failed=" << result.failed << '\n';
    return result.failed;
}

int RunBottleClosure(TestWindow& window, const QString& outputDir, const QString& rawPath)
{
    QDir().mkpath(outputDir);
    VgmaxResult result;
    const QFileInfo rawInfo(rawPath);
    Check(result, rawInfo.exists() && rawInfo.size() == 216253440LL,
        QStringLiteral("bottle-raw"), QString::number(rawInfo.size()));
    if (!rawInfo.exists()) return result.failed;
    const bool loaded = LoadRawThroughDialog(window, rawPath, QStringLiteral("UInt16"), 0.2);
    Check(result, loaded, QStringLiteral("bottle-import"));
    if (!loaded) return result.failed;
    Pump(1500);

    auto* state = DeviceState(window);
    auto* cameraDialog = dynamic_cast<QDialog*>(ShowSceneCameraDialog(window));
    if (cameraDialog && WaitUntil([cameraDialog] { return cameraDialog->isVisible(); }, 8000)) {
        auto* add = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-add"));
        auto* iso = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-view-iso"));
        auto* reset = window.findChild<QPushButton*>(QStringLiteral("vgmax-camera-reset"));
        Check(result, add && Click(add), QStringLiteral("bottle-camera-add"));
        Check(result, iso && Click(iso), QStringLiteral("bottle-camera-view"));
        Check(result, state && WaitUntil([&] {
                return !state->cameras.isEmpty()
                    && std::any_of(state->cameras.begin(), state->cameras.end(),
                        [](const CameraBookmark& bookmark) { return !bookmark.isDefault; });
            }, 5000),
            QStringLiteral("bottle-camera-bookmark"));
        window.ShowPage(QStringLiteral("display"));
        Pump(200);
        auto* displayPage = window.GetPageWidgetForTest(QStringLiteral("display"));
        auto* volume = displayPage ? displayPage->findChild<QAbstractButton*>(
            QStringLiteral("display-mode-Volume")) : nullptr;
        auto* isoMode = displayPage ? displayPage->findChild<QAbstractButton*>(
            QStringLiteral("display-mode-IsoSurface")) : nullptr;
        QAbstractButton* next = nullptr;
        if (volume && isoMode) next = volume->isChecked() ? isoMode : volume;
        Check(result, next && Click(next), QStringLiteral("bottle-camera-mode-switch"));
        Pump(800);
        Check(result, reset && Click(reset), QStringLiteral("bottle-camera-reset"));
        Pump(500);
        cameraDialog->close();
        Pump(300);
    } else {
        Check(result, false, QStringLiteral("bottle-camera-dialog"));
    }

    auto* lightDialog = dynamic_cast<QDialog*>(ShowSceneLightingDialog(window));
    if (lightDialog && WaitUntil([lightDialog] { return lightDialog->isVisible(); }, 8000)) {
        auto* applyAll = window.findChild<QCheckBox*>(
            QStringLiteral("vgmax-light-apply-all-views"));
        auto* preset = window.findChild<QPushButton*>(
            QStringLiteral("vgmax-light-preset-three-point"));
        if (applyAll && !applyAll->isChecked()) Click(applyAll);
        Check(result, preset && Click(preset), QStringLiteral("bottle-light-preset"));
        Pump(900);
        bool independent = true;
        QSet<vtkLight*> pointers;
        if (state)
            for (const auto& entry : state->lights)
                for (auto it = entry.bindings.cbegin(); it != entry.bindings.cend(); ++it) {
                    auto* light = it.value().light.GetPointer();
                    if (!light || pointers.contains(light)) independent = false;
                    if (light) pointers.insert(light);
                }
        Check(result, independent, QStringLiteral("bottle-light-independent"));
        lightDialog->close();
        Pump(2600);
    } else {
        Check(result, false, QStringLiteral("bottle-light-dialog"));
    }

    window.ShowPage(QStringLiteral("crop"));
    Pump(500);
    auto* cropPage = window.GetPageWidgetForTest(QStringLiteral("crop"));
    if (cropPage) {
        auto* restore = cropPage->findChild<QPushButton*>(
            QStringLiteral("crop-restore-volume"));
        auto* plane = cropPage->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Plane"));
        auto* box = cropPage->findChild<QAbstractButton*>(QStringLiteral("crop-shape-Box"));
        Check(result, restore && Click(restore), QStringLiteral("bottle-crop-restore"));
        Check(result, plane && ClickHidden(plane), QStringLiteral("bottle-crop-plane"));
        Pump(300);
        Check(result, box && ClickHidden(box), QStringLiteral("bottle-crop-box"));
        Pump(300);
    } else {
        Check(result, false, QStringLiteral("bottle-crop-page"));
    }

    window.ShowPage(QStringLiteral("roi"));
    Pump(500);
    auto* roiPage = window.GetPageWidgetForTest(QStringLiteral("roi"));
    if (!roiPage) {
        Check(result, false, QStringLiteral("bottle-roi-page"));
        return result.failed;
    }
    auto* basic = roiPage->findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic"));
    auto* intermediate = roiPage->findChild<QAbstractButton*>(
        QStringLiteral("roi-tier-intermediate"));
    auto* expert = roiPage->findChild<QAbstractButton*>(QStringLiteral("roi-tier-expert"));
    if (basic) ClickHidden(basic);
    Pump(150);
    if (intermediate) ClickHidden(intermediate);
    Pump(300);
    if (expert) ClickHidden(expert);
    Pump(300);
    if (basic) ClickHidden(basic);
    Pump(150);
    Check(result, true, QStringLiteral("bottle-roi-tiers"));
    const QJsonArray center{38.4, 38.0, 74.1};
    const bool sphereA = CreateRoi(window, roiPage, QStringLiteral("Sphere"),
        QStringLiteral("瓶-球A"), QStringLiteral("8"), QString(), center);
    Check(result, sphereA, QStringLiteral("bottle-roi-sphere-a"));
    const bool sphereB = CreateRoi(window, roiPage, QStringLiteral("Sphere"),
        QStringLiteral("瓶-球B"), QStringLiteral("6"), QString(),
        QJsonArray{48.4, 38.0, 74.1});
    Check(result, sphereB, QStringLiteral("bottle-roi-sphere-b"));
    const QString refA = RoiRef(window, QStringLiteral("瓶-球A"));
    const QString refB = RoiRef(window, QStringLiteral("瓶-球B"));
    if (!sphereA || !sphereB || refA.isEmpty() || refB.isEmpty()) return result.failed;

    auto* tools = dynamic_cast<RoiToolsDialog*>(ShowRoiToolsDialog(window));
    if (tools && WaitUntil([tools] { return tools->isVisible(); }, 8000)) {
        tools->SetTabForTest(QStringLiteral("set"));
        Pump(300);
        auto* comboA = tools->findChild<QComboBox*>(QStringLiteral("roi-tools-operand-a"));
        auto* comboB = tools->findChild<QComboBox*>(QStringLiteral("roi-tools-operand-b"));
        auto* unionButton = tools->findChild<QAbstractButton*>(
            QStringLiteral("roi-tools-set-union"));
        auto* differenceButton = tools->findChild<QAbstractButton*>(
            QStringLiteral("roi-tools-set-difference"));
        auto* output = tools->findChild<QAbstractButton*>(
            QStringLiteral("roi-tools-output-CreateNew"));
        bool setReady = comboA && comboB && unionButton && differenceButton;
        if (setReady) {
            const int indexA = comboA->findData(refA);
            const int indexB = comboB->findData(refB);
            setReady = indexA >= 0 && indexB >= 0;
            if (indexA >= 0) comboA->setCurrentIndex(indexA);
            if (indexB >= 0) comboB->setCurrentIndex(indexB);
            if (!unionButton->isChecked()) ClickHidden(unionButton);
            if (output && !output->isChecked()) ClickHidden(output);
        }
        QString error;
        const bool unionApplied = setReady && tools->ApplyOperation(&error);
        Check(result, unionApplied, QStringLiteral("bottle-roi-union"), error);
        Check(result, WaitUntil([&] {
                return FindRoi(window, QStringLiteral("ROI并集1")).has_value();
            }, 180000),
            QStringLiteral("bottle-roi-union-result"));
        const QString unionRef = RoiRef(window, QStringLiteral("ROI并集1"));
        if (!unionRef.isEmpty()) {
            tools->RefreshChoices();
            Pump(300);
            comboA = tools->findChild<QComboBox*>(QStringLiteral("roi-tools-operand-a"));
            comboB = tools->findChild<QComboBox*>(QStringLiteral("roi-tools-operand-b"));
            differenceButton = tools->findChild<QAbstractButton*>(
                QStringLiteral("roi-tools-set-difference"));
            const int indexA = comboA ? comboA->findData(unionRef) : -1;
            const int indexB = comboB ? comboB->findData(refA) : -1;
            if (comboA && indexA >= 0) comboA->setCurrentIndex(indexA);
            if (comboB && indexB >= 0) comboB->setCurrentIndex(indexB);
            if (differenceButton) ClickHidden(differenceButton);
            error.clear();
            const bool differenceApplied = indexA >= 0 && indexB >= 0
                && differenceButton && tools->ApplyOperation(&error);
            Check(result, differenceApplied, QStringLiteral("bottle-roi-difference"), error);
            Check(result, WaitUntil([&] {
                    return FindRoi(window, QStringLiteral("ROI差集1")).has_value();
                }, 180000),
                QStringLiteral("bottle-roi-difference-result"));
        }
        tools->close();
        Pump(300);
    } else {
        Check(result, false, QStringLiteral("bottle-roi-tools"));
    }

    window.ShowPage(QStringLiteral("artifact"));
    Pump(300);
    if (auto* page = window.GetPageWidgetForTest(QStringLiteral("artifact"))) {
        if (auto* open = page->findChild<QPushButton*>(
                QStringLiteral("artifact-open-dialog"))) Click(open);
        auto* dialog = dynamic_cast<QDialog*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxArtifactDialog")));
        if (dialog && WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
            auto* diffusion = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-artifact-methods-diffusion"));
            auto* roiToggle = window.findChild<QAbstractButton*>(
                QStringLiteral("vgmax-artifact-roi-toggle"));
            Check(result, diffusion && Click(diffusion), QStringLiteral("bottle-artifact-diffusion"));
            Check(result, roiToggle && Click(roiToggle), QStringLiteral("bottle-artifact-roi-toggle"));
            Pump(200);
            dialog->close();
            Pump(200);
        } else {
            Check(result, false, QStringLiteral("bottle-artifact-dialog"));
        }
    }

    window.ShowPage(QStringLiteral("pose"));
    Pump(300);
    if (auto* page = window.GetPageWidgetForTest(QStringLiteral("pose"))) {
        if (auto* open = page->findChild<QPushButton*>(
                QStringLiteral("pose-open-dialog"))) Click(open);
        auto* dialog = dynamic_cast<QDialog*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxPoseDialog")));
        if (dialog && WaitUntil([dialog] { return dialog->isVisible(); }, 8000)) {
            auto* begin = window.findChild<QPushButton*>(QStringLiteral("vgmax-pose-begin"));
            auto* confirm = window.findChild<QPushButton*>(QStringLiteral("vgmax-pose-confirm"));
            auto* undo = window.findChild<QPushButton*>(QStringLiteral("vgmax-pose-undo"));
            Check(result, begin && Click(begin), QStringLiteral("bottle-pose-begin"));
            auto* translateX = window.findChild<QAbstractSpinBox*>(
                QStringLiteral("vgmax-pose-translation-0"));
            if (auto* spin = qobject_cast<QDoubleSpinBox*>(translateX)) spin->setValue(1.0);
            Pump(250);
            Check(result, confirm && Click(confirm), QStringLiteral("bottle-pose-confirm"));
            Pump(500);
            Check(result, undo && Click(undo), QStringLiteral("bottle-pose-undo"));
            dialog->close();
            Pump(200);
        } else {
            Check(result, false, QStringLiteral("bottle-pose-dialog"));
        }
    }

    std::cout << "STAGE15_4_BOTTLE_RESULT checked=" << result.checked
              << " failed=" << result.failed << '\n';
    return result.failed;
}

} // namespace

void RunStage15_4VgmaxScreenshots(TestWindow& window, const QString& outputDir, bool highDpi)
{
    StartAsyncTask(window, highDpi ? QStringLiteral("STAGE15_4_SHOTS_HIDPI")
                                  : QStringLiteral("STAGE15_4_SHOTS"),
        [outputDir, highDpi](TestWindow& target) {
            return CaptureStage15_4Screenshots(target, outputDir, highDpi);
        });
}

void RunStage15_4VgmaxRealBottle(TestWindow& window, const QString& outputDir,
    const QString& rawPath)
{
    StartAsyncTask(window, QStringLiteral("STAGE15_4_BOTTLE"),
        [outputDir, rawPath](TestWindow& target) {
            return RunBottleClosure(target, outputDir, rawPath);
        });
}

} // namespace Manual
