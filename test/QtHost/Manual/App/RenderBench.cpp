// 测试用途：整卷交互渲染基准；注入真实 Qt 鼠标事件驱动裁切/ROI 控件拖动。
#include "RenderBench.h"
#include "App/TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Host/CropHostFeature.h"
#include "Host/RoiEditingHostFeature.h"
#include "UiStallSampler.h"

#include <QApplication>
#include <QAbstractButton>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QTextStream>
#include <QThread>
#include <QVTKOpenGLNativeWidget.h>
#include <QWheelEvent>

#include <vtkActor.h>
#include <vtkActorCollection.h>
#include <vtkAlgorithm.h>
#include <vtkAlgorithmOutput.h>
#include <vtkCamera.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkGPUVolumeRayCastMapper.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkImageData.h>
#include <vtkPiecewiseFunction.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkRendererCollection.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <vector>

namespace Manual {
namespace {
std::uint64_t NowUs()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

void Pump(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

template <typename Predicate>
bool WaitUntil(Predicate predicate, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) return true;
        Pump(20);
    }
    return predicate();
}

struct ActionState final {
    bool isDone = false;
    QString status;
    QJsonObject result;
    qint64 elapsedMs = 0;
};

bool SendAction(ModulePanel* panel, const QString& action, const QJsonObject& params,
    ActionState& out, int timeoutMs)
{
    if (!panel) return false;
    const auto state = std::make_shared<ActionState>();
    const auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    try {
        panel->SendAction(action, params, [state, clock](const QString& status, const QJsonObject& result) {
            state->elapsedMs = clock->elapsed();
            state->isDone = true;
            state->status = status;
            state->result = result;
        });
    }
    catch (const std::exception& error) {
        out.status = QString::fromUtf8(error.what());
        return false;
    }
    const bool isSettled = WaitUntil([&state] { return state->isDone; }, timeoutMs);
    out = *state;
    return isSettled && (out.status == "Succeeded" || out.status == "PreviewReady"
        || out.status == "ParametersCopied" || out.status == "Published");
}

QWidget* FindViewWidget(TestWindow& window)
{
    return window.findChild<QVTKOpenGLNativeWidget*>("primary3D");
}

vtkRenderer* GetPrimaryRenderer(QWidget* viewWidget)
{
    auto* view = qobject_cast<QVTKOpenGLNativeWidget*>(viewWidget);
    if (!view || !view->renderWindow()) return nullptr;
    return view->renderWindow()->GetRenderers()
        ? view->renderWindow()->GetRenderers()->GetFirstRenderer() : nullptr;
}

// 世界坐标投影到 VTK 显示坐标（左下角原点，像素）。
std::optional<QPointF> ProjectWorld(vtkRenderer* renderer, const std::array<double, 3>& point)
{
    if (!renderer) return std::nullopt;
    renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
    renderer->WorldToDisplay();
    const auto* display = renderer->GetDisplayPoint();
    if (!display) return std::nullopt;
    return QPointF(display[0], display[1]);
}

// 显示坐标转为 Qt 局部坐标（左上角原点），按设备像素比换算。
QPoint ToWidgetPoint(QWidget* widget, const QPointF& display)
{
    auto* view = qobject_cast<QVTKOpenGLNativeWidget*>(widget);
    const int heightPx = view && view->renderWindow() ? view->renderWindow()->GetSize()[1] : widget->height();
    const double ratio = widget->devicePixelRatioF() > 0.0 ? widget->devicePixelRatioF() : 1.0;
    return QPoint(
        static_cast<int>(std::lround(display.x() / ratio)),
        static_cast<int>(std::lround((heightPx - 1.0 - display.y()) / ratio)));
}

void SendMouse(QWidget* widget, QEvent::Type type, const QPoint& local,
    Qt::MouseButtons buttons, Qt::MouseButton button,
    Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    const QPoint global = widget->mapToGlobal(local);
    QMouseEvent event(type, local, global, button, buttons, modifiers);
    QApplication::sendEvent(widget, &event);
}

void LogBench(const QString& scenario, const QString& stage,
    const QString& extra = QString())
{
    std::cout << "RT_BENCH scenario=" << scenario.toStdString()
              << " stage=" << stage.toStdString()
              << " t_us=" << NowUs();
    if (!extra.isEmpty()) std::cout << ' ' << extra.toStdString();
    std::cout << '\n';
}

// 拖动一次：按下后沿给定屏幕方向正弦移动，最后松开。
// 盒/平面控件把普通左键映射为 Select（只高亮），必须带 Shift 才是 Translate。
void DragOnce(QWidget* widget, const QPoint& start, int moveCount, const QPoint& direction,
    Qt::KeyboardModifiers modifiers, const std::function<void()>& onMidDrag = {})
{
    widget->setFocus(Qt::OtherFocusReason);
    SendMouse(widget, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton, modifiers);
    Pump(6);
    QPoint last = start;
    QElapsedTimer dragClock;
    dragClock.start();
    int sent = 0;
    for (int index = 1; index <= moveCount; ++index) {
        // 单个场景最多持续 120 s；整卷上慢帧只记录实际移动数，不阻塞后续场景。
        if (dragClock.elapsed() > 120000) break;
        const double phase = 2.0 * 3.14159265358979323846 * index
            / std::max(10, moveCount / 4);
        // 振荡叠加单调漂移：结束位置不回到起点，松手时几何与按下时不同，才会提交新节点。
        const double scale = 0.6 * std::sin(phase)
            + 0.4 * (static_cast<double>(index) / std::max(1, moveCount));
        const QPoint next(start.x() + static_cast<int>(std::lround(direction.x() * scale)),
            start.y() + static_cast<int>(std::lround(direction.y() * scale)));
        const std::uint64_t sendStartUs = NowUs();
        SendMouse(widget, QEvent::MouseMove, next, Qt::LeftButton, Qt::NoButton, modifiers);
        const std::uint64_t pumpStartUs = NowUs();
        last = next;
        ++sent;
        Pump(8);
        if (onMidDrag && index == std::max(1, moveCount / 2)) onMidDrag();
        std::cout << "RT_BENCH move i=" << index
                  << " send_us=" << (pumpStartUs - sendStartUs)
                  << " pump_us=" << (NowUs() - pumpStartUs) << '\n';
    }
    SendMouse(widget, QEvent::MouseButtonRelease, last, Qt::NoButton, Qt::LeftButton, modifiers);
    Pump(10);
    if (sent < moveCount) {
        std::cout << "RT_BENCH move-capped sent=" << sent
                  << " wall_ms=" << dragClock.elapsed() << '\n';
    }
}

std::array<double, 3> GetDataCenter(const ImageDescriptor& descriptor)
{
    std::array<double, 3> center{};
    for (int axis = 0; axis < 3; ++axis) {
        const double index = std::max(0, descriptor.dims[axis] - 1) * 0.5;
        center[axis] = descriptor.origin[axis];
        for (int row = 0; row < 3; ++row) {
            center[row] += descriptor.direction[row * 3 + axis] * index * descriptor.spacing[axis];
        }
    }
    return center;
}

std::array<double, 3> GetDataHalfExtent(const ImageDescriptor& descriptor)
{
    std::array<double, 3> half{};
    for (int axis = 0; axis < 3; ++axis) {
        half[axis] = std::max(1.0, static_cast<double>(descriptor.dims[axis] - 1)) * 0.5 * descriptor.spacing[axis];
    }
    return half;
}

struct FaceCandidate final {
    std::array<double, 3> center{};
    std::array<double, 3> normal{};
};

// 选择与视线接近垂直的面：面手柄只能沿法线移动，正对相机的面在屏幕上无法拖动。
std::vector<FaceCandidate> GetDraggableFaces(vtkRenderer* renderer,
    const std::array<double, 3>& center, const std::array<double, 3>& half)
{
    std::vector<FaceCandidate> faces;
    for (int axis = 0; axis < 3; ++axis) {
        for (int sign : {1, -1}) {
            FaceCandidate candidate;
            candidate.center = center;
            candidate.center[axis] += static_cast<double>(sign) * half[axis];
            candidate.normal = {0.0, 0.0, 0.0};
            candidate.normal[axis] = static_cast<double>(sign);
            faces.push_back(candidate);
        }
    }
    if (!renderer || !renderer->GetActiveCamera()) return faces;
    const auto* position = renderer->GetActiveCamera()->GetPosition();
    const auto* focal = renderer->GetActiveCamera()->GetFocalPoint();
    if (!position || !focal) return faces;
    std::array<double, 3> view{position[0] - focal[0], position[1] - focal[1],
        position[2] - focal[2]};
    const double length = std::hypot(view[0], std::hypot(view[1], view[2]));
    if (length < 1e-9) return faces;
    for (auto& value : view) value /= length;
    std::vector<FaceCandidate> kept;
    for (const auto& face : faces) {
        const double alignment = std::abs(face.normal[0] * view[0]
            + face.normal[1] * view[1] + face.normal[2] * view[2]);
        if (alignment <= 0.7) kept.push_back(face);
    }
    return kept.empty() ? faces : kept;
}

QJsonArray ToJsonArray(const std::array<double, 3>& values)
{
    return QJsonArray{values[0], values[1], values[2]};
}

QJsonArray IdentityMatrix()
{
    return QJsonArray{1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0};
}

QJsonArray BoxMatrix(const std::array<double, 3>& center, const std::array<double, 3>& half)
{
    return QJsonArray{half[0], 0.0, 0.0, center[0],
        0.0, half[1], 0.0, center[1],
        0.0, 0.0, half[2], center[2],
        0.0, 0.0, 0.0, 1.0};
}

struct BenchContext final {
    TestWindow& window;
    QWidget* view = nullptr;
    vtkRenderer* renderer = nullptr;
    QDir dir;
    QStringList lines;
    int moveCount = 100;
    int previewRepeats = 1;
    bool isFailed = false;
    std::shared_ptr<UiStallSampler> stallWatch;

    void Note(const QString& text)
    {
        if (stallWatch) stallWatch->SetPaused(true);
        lines << text;
        QFile file(dir.filePath("bench.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file);
            stream.setCodec("UTF-8");
            stream << lines.join('\n') << '\n';
        }
        std::cout << "BENCH " << text.toStdString() << '\n';
        if (stallWatch) stallWatch->SetPaused(false);
    }

    void Screenshot(const QString& name)
    {
        if (stallWatch) stallWatch->SetPaused(true);
        QCoreApplication::processEvents();
        const auto path = dir.filePath(name + ".png");
        const bool isSaved = window.grab().save(path);
        if (stallWatch) stallWatch->SetPaused(false);
        Note(QString("SHOT %1 saved=%2").arg(name).arg(isSaved ? 1 : 0));
    }

    // 等待帧收口：连续 600 ms 没有新的更新/绘制且 pending 为空。
    void WaitIdle(int timeoutMs)
    {
        const auto pumpCount = [this] {
            return window.GetUpdateCount() + window.GetRenderCount();
        };
        std::uint64_t last = pumpCount();
        QElapsedTimer quiet;
        quiet.start();
        QElapsedTimer total;
        total.start();
        while (total.elapsed() < timeoutMs) {
            Pump(50);
            const auto now = pumpCount();
            if (now != last) {
                last = now;
                quiet.restart();
            }
            else if (quiet.elapsed() > 600) {
                return;
            }
        }
    }
};

struct DragCandidate final {
    QPoint point;
    QPoint direction{26, 0};
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
};

// 依次尝试若干候选命中点，直到一次拖动确实改变了业务几何。
bool RunDragWithCandidates(BenchContext& context, const QString& scenario,
    const std::vector<DragCandidate>& candidates, const std::function<bool()>& hasChanged)
{
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& start = candidates[index];
        LogBench(scenario, "drag-begin", QString("candidate=%1 x=%2 y=%3 dx=%4 dy=%5 shift=%6")
            .arg(index).arg(start.point.x()).arg(start.point.y())
            .arg(start.direction.x()).arg(start.direction.y())
            .arg((start.modifiers & Qt::ShiftModifier) ? 1 : 0));
        context.Screenshot(scenario + "-before");
        DragOnce(context.view, start.point, context.moveCount, start.direction, start.modifiers,
            [&context, scenario] { context.Screenshot(scenario + "-during"); });
        LogBench(scenario, "drag-end", QString("candidate=%1").arg(index));
        const bool isChanged = WaitUntil(hasChanged, 30000);
        context.WaitIdle(120000);
        if (isChanged) {
            LogBench(scenario, "changed", QString("candidate=%1").arg(index));
            context.Screenshot(scenario + "-after");
            return true;
        }
        LogBench(scenario, "missed", QString("candidate=%1").arg(index));
    }
    return false;
}

// 走页面按钮的预览路径：设置精确参数后点击“预览”，等到“生成裁剪结果”可用。
void RunPagePreview(BenchContext& context, const QString& shape)
{
    context.window.ShowPage("crop");
    Pump(400);
    const auto session = context.window.GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::nullopt;
    if (!descriptor) return;
    const auto center = GetDataCenter(*descriptor);
    const auto half = GetDataHalfExtent(*descriptor);
    const std::array<double, 3> size{
        std::max(2.0, half[0] * 0.6), std::max(2.0, half[1] * 0.6), std::max(2.0, half[2] * 0.6)};
    const double radius = std::max(2.0, std::min({size[0], size[1], size[2]}) * 0.5);
    const double height = std::max(2.0, size[2]);

    if (auto* button = context.window.findChild<QAbstractButton*>("crop-shape-" + shape)) {
        button->click();
        Pump(150);
    }
    const auto typeInto = [&context](const QString& id, const QString& text) {
        if (auto* edit = context.window.findChild<QLineEdit*>(id)) {
            edit->setFocus(Qt::OtherFocusReason);
            edit->setText(text);
            QMetaObject::invokeMethod(edit, "editingFinished");
        }
    };
    for (int axis = 0; axis < 3; ++axis) {
        typeInto(QString("crop-center-%1").arg(axis), QString::number(center[axis], 'g', 10));
        if (shape == "Box") typeInto(QString("crop-size-%1").arg(axis), QString::number(size[axis], 'g', 10));
        typeInto(QString("crop-angles-%1").arg(axis), "0");
    }
    if (shape == "Sphere" || shape == "Cylinder") typeInto("crop-radius", QString::number(radius, 'g', 10));
    if (shape == "Cylinder") typeInto("crop-height", QString::number(height, 'g', 10));
    Pump(150);

    const QString scenario = "preview-" + shape.toLower();
    // 页面在裁切文档就绪前禁用预览按钮；先等按钮可用，等价于用户在页面可用后
    // 才点第一次预览，测到的就是预览链本身而不是页面初始化。
    if (auto* preview = context.window.findChild<QPushButton*>("crop-preview");
        preview && !preview->isEnabled()) {
        const bool isEnabled = WaitUntil([&context] {
            auto* button = context.window.findChild<QPushButton*>("crop-preview");
            return button && button->isEnabled();
        }, 120000);
        context.Note(QString("PREVIEW READY enabled=%1").arg(isEnabled ? 1 : 0));
    }
    for (int repeat = 1; repeat <= context.previewRepeats; ++repeat) {
        auto* preview = context.window.findChild<QPushButton*>("crop-preview");
        if (!preview || !preview->isEnabled()) {
            context.Note(QString("PREVIEW CLICK SKIP shape=%1 repeat=%2 enabled=%3")
                .arg(shape).arg(repeat).arg(preview && preview->isEnabled() ? 1 : 0));
            return;
        }
        LogBench(scenario, "begin", QString("repeat=%1").arg(repeat));
        QElapsedTimer clock;
        clock.start();
        preview->click();
        const bool isReady = WaitUntil([&context] {
            auto* build = context.window.findChild<QPushButton*>("crop-build");
            return build && build->isEnabled();
        }, 600000);
        const qint64 elapsedMs = clock.elapsed();
        LogBench(scenario, "end", QString("preview_ms=%1 ready=%2").arg(elapsedMs).arg(isReady ? 1 : 0));
        context.Note(QString("PREVIEW %1 repeat=%2 ms=%3 ready=%4")
            .arg(shape).arg(repeat).arg(elapsedMs).arg(isReady ? 1 : 0));
        context.WaitIdle(120000);
    }
    context.Screenshot(scenario + "-after");
}

void RunCropScenario(BenchContext& context, const QString& shape)
{
    auto* cropPanel = context.window.GetModule("Crop");
    if (!cropPanel) {
        context.Note("MISSING module=Crop");
        context.isFailed = true;
        return;
    }
    context.window.ShowPage("crop");
    Pump(400);
    const auto session = context.window.GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::nullopt;
    if (!descriptor) {
        context.Note("MISSING input");
        context.isFailed = true;
        return;
    }
    const auto center = GetDataCenter(*descriptor);
    const auto half = GetDataHalfExtent(*descriptor);
    const std::array<double, 3> size{
        std::max(2.0, half[0] * 0.6),
        std::max(2.0, half[1] * 0.6),
        std::max(2.0, half[2] * 0.6)};
    const double radius = std::max(2.0, std::min({size[0], size[1], size[2]}) * 0.5);
    const double height = std::max(2.0, size[2]);

    ActionState action;
    if (!SendAction(cropPanel, "Start", QJsonObject{{"shape", shape}, {"removalMode", "KeepInside"}},
            action, 120000)) {
        context.Note(QString("CROP START FAILED shape=%1 status=%2").arg(shape, action.status));
        context.isFailed = true;
        return;
    }
    QJsonObject exact{
        {"parentNodeId", "Root"}, {"shape", shape}, {"removalMode", "KeepInside"},
        {"matrix", shape == "Box" ? BoxMatrix(center, {size[0] * 0.5, size[1] * 0.5, size[2] * 0.5})
                                  : IdentityMatrix()},
        {"center", ToJsonArray(center)}, {"axis", QJsonArray{0.0, 0.0, 1.0}},
        {"radius", radius}, {"height", height}};
    if (!SendAction(cropPanel, "AppendExact", exact, action, 600000)) {
        context.Note(QString("CROP APPEND FAILED shape=%1 status=%2").arg(shape, action.status));
        context.isFailed = true;
        return;
    }
    context.WaitIdle(600000);

    // 拖动是否真的写入历史，以模块观察到的 appliedHead 为准（GetTestFeature 可能不是模块使用的实例）。
    auto lastCheck = std::make_shared<QElapsedTimer>();
    lastCheck->start();
    cropPanel->Observe();
    const auto headBefore = cropPanel->GetObservedState()["appliedHead"].toString();
    const auto operationBefore = cropPanel->GetObservedState()["appliedOperation"].toObject();
    context.Note(QString("CROP OP BEFORE shape=%1 head=%2 %3").arg(shape)
        .arg(headBefore)
        .arg(QString::fromUtf8(QJsonDocument(operationBefore).toJson(QJsonDocument::Compact))));

    // 候选命中点：盒取与视线垂直的面（面手柄只能沿法线动），曲线取中心手柄。
    // 拖动方向取该法线在屏幕上的投影方向，保证位移落在手柄允许的自由度上。
    std::vector<DragCandidate> candidates;
    const auto dragModifiers = (shape == "Box" || shape == "Plane")
        ? Qt::KeyboardModifiers{Qt::ShiftModifier} : Qt::KeyboardModifiers{Qt::NoModifier};
    if (shape == "Box") {
        for (const auto& face : GetDraggableFaces(context.renderer, center, half)) {
            const auto faceDisplay = ProjectWorld(context.renderer, face.center);
            std::array<double, 3> probe = face.center;
            for (int axis = 0; axis < 3; ++axis) probe[axis] += face.normal[axis] * half[axis] * 0.1;
            const auto probeDisplay = ProjectWorld(context.renderer, probe);
            if (!faceDisplay || !probeDisplay) continue;
            QPointF screen{probeDisplay->x() - faceDisplay->x(), probeDisplay->y() - faceDisplay->y()};
            const double length = std::hypot(screen.x(), screen.y());
            if (length < 1e-6) continue;
            screen /= length;
            const QPoint direction(static_cast<int>(std::lround(screen.x() * 30.0)),
                static_cast<int>(std::lround(screen.y() * 30.0)));
            const QPoint point = ToWidgetPoint(context.view, *faceDisplay);
            candidates.push_back({point, direction, dragModifiers});
            candidates.push_back({point, -direction, dragModifiers});
        }
    }
    else {
        const auto display = ProjectWorld(context.renderer, center);
        if (display) {
            const QPoint point = ToWidgetPoint(context.view, *display);
            candidates.push_back({point, QPoint(26, 0), dragModifiers});
            candidates.push_back({point, QPoint(0, 26), dragModifiers});
            candidates.push_back({point + QPoint(18, 0), QPoint(26, 0), dragModifiers});
            candidates.push_back({point + QPoint(0, 18), QPoint(0, 26), dragModifiers});
        }
    }
    const auto scenario = "crop-" + shape.toLower();
    const auto hasChanged = [cropPanel, headBefore, lastCheck] {
        // 30 s 内每 300 ms 观察一次，避免在忙帧里反复驱动页面刷新。
        if (lastCheck->elapsed() < 300) return false;
        lastCheck->restart();
        cropPanel->Observe();
        return cropPanel->GetObservedState()["appliedHead"].toString() != headBefore;
    };
    if (!RunDragWithCandidates(context, scenario, candidates, hasChanged)) {
        context.Note(QString("CROP DRAG MISSED shape=%1").arg(shape));
        context.isFailed = true;
    }
    cropPanel->Observe();
    const auto operationAfter = cropPanel->GetObservedState()["appliedOperation"].toObject();
    context.Note(QString("CROP OP AFTER shape=%1 head=%2 %3").arg(shape)
        .arg(cropPanel->GetObservedState()["appliedHead"].toString())
        .arg(QString::fromUtf8(QJsonDocument(operationAfter).toJson(QJsonDocument::Compact))));
    context.Note(QString("CROP DONE shape=%1 appliedHead=%2")
        .arg(shape).arg(cropPanel->GetObservedState()["appliedHead"].toString()));
}

void RunRoiBoxScenario(BenchContext& context)
{
    // 裁切文档会占用 3D 视图输入；进入 ROI 前显式关闭，避免 Begin 被“已有交互来源”拒绝。
    if (auto* cropPanel = context.window.GetModule("Crop")) {
        ActionState close;
        SendAction(cropPanel, "CloseDocument", QJsonObject{}, close, 120000);
        context.WaitIdle(60000);
    }
    auto* roiPanel = context.window.GetModule("Roi");
    if (!roiPanel) {
        context.Note("MISSING module=Roi");
        context.isFailed = true;
        return;
    }
    context.window.ShowPage("roi");
    Pump(400);
    const auto session = context.window.GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::nullopt;
    if (!descriptor) {
        context.Note("MISSING input");
        context.isFailed = true;
        return;
    }
    const auto center = GetDataCenter(*descriptor);
    const auto half = GetDataHalfExtent(*descriptor);
    const std::array<double, 3> size{
        std::max(2.0, half[0] * 0.8), std::max(2.0, half[1] * 0.8), std::max(2.0, half[2] * 0.8)};

    ActionState action;
    QJsonObject begin{
        {"shape", "Box"}, {"centerMM", ToJsonArray(center)}, {"sizeMM", ToJsonArray(size)},
        {"name", "BenchBox"}, {"group", ""}, {"description", ""}, {"outputMode", "CreateNew"}};
    if (!SendAction(roiPanel, "Begin", begin, action, 120000)) {
        context.Note(QString("ROI BEGIN FAILED status=%1").arg(action.status));
        context.isFailed = true;
        return;
    }
    context.WaitIdle(120000);

    auto roiFeature = std::dynamic_pointer_cast<RoiEditingHostFeature>(
        context.window.GetTestFeature("roi-editing"));
    const auto logTool = [&context, &roiFeature](const char* stage) {
        if (!roiFeature) return;
        const auto state = roiFeature->GetState();
        if (!state.tool) {
            context.Note(QString("ROI TOOL %1 none").arg(stage));
            return;
        }
        const auto& p = *state.tool;
        context.Note(QString("ROI TOOL %1 center=%2,%3,%4 radius=%5 height=%6")
            .arg(stage)
            .arg(p.origin[0], 0, 'g', 10).arg(p.origin[1], 0, 'g', 10).arg(p.origin[2], 0, 'g', 10)
            .arg(p.radius, 0, 'g', 10).arg(p.height, 0, 'g', 10));
    };
    logTool("BEFORE");

    std::vector<DragCandidate> candidates;
    for (const auto& face : GetDraggableFaces(context.renderer, center,
            {size[0] * 0.5, size[1] * 0.5, size[2] * 0.5})) {
        const auto faceDisplay = ProjectWorld(context.renderer, face.center);
        std::array<double, 3> probe = face.center;
        for (int axis = 0; axis < 3; ++axis) probe[axis] += face.normal[axis] * size[axis] * 0.05;
        const auto probeDisplay = ProjectWorld(context.renderer, probe);
        if (!faceDisplay || !probeDisplay) continue;
        QPointF screen{probeDisplay->x() - faceDisplay->x(), probeDisplay->y() - faceDisplay->y()};
        const double length = std::hypot(screen.x(), screen.y());
        if (length < 1e-6) continue;
        screen /= length;
        const QPoint direction(static_cast<int>(std::lround(screen.x() * 30.0)),
            static_cast<int>(std::lround(screen.y() * 30.0)));
        const QPoint point = ToWidgetPoint(context.view, *faceDisplay);
        candidates.push_back({point, direction, Qt::ShiftModifier});
        candidates.push_back({point, -direction, Qt::ShiftModifier});
    }
    auto lastRoiCheck = std::make_shared<QElapsedTimer>();
    lastRoiCheck->start();
    roiPanel->Observe();
    const auto draftBefore = roiPanel->GetActionParameters("SetDraft");
    const auto hasChanged = [roiPanel, draftBefore, lastRoiCheck] {
        if (lastRoiCheck->elapsed() < 300) return false;
        lastRoiCheck->restart();
        roiPanel->Observe();
        const auto now = roiPanel->GetActionParameters("SetDraft");
        return now["centerMM"] != draftBefore["centerMM"]
            || now["radius"] != draftBefore["radius"]
            || now["boxToSource"] != draftBefore["boxToSource"];
    };
    if (!RunDragWithCandidates(context, "roi-box", candidates, hasChanged)) {
        context.Note("ROI DRAG MISSED shape=Box");
        context.isFailed = true;
    }
    logTool("AFTER");
    context.Note("ROI DONE shape=Box");
}

// ROI Sphere/Cylinder 在现有产品中没有可拖控件；用连续参数更新近似拖动帧率。
// 相机交互的场景：切换显示模式后，用指定鼠标键在 3D 视图内连续拖动。
// 每次真实 Render 的 Start/End 间隔由 RT_CAMERA 输出，覆盖 style/导航/泵触发的绘制。
void RunCameraScenario(BenchContext& context, const QString& mode, const QString& buttonName,
    Qt::MouseButton button)
{
    context.window.ShowPage("display");
    Pump(400);
    if (auto* viewPanel = context.window.GetModule("View")) {
        ActionState action;
        QJsonObject params{{"viewId", "primary-3d"}, {"mode", mode}};
        if (mode == "IsoSurface") {
            // 等值面需要有效的 iso 阈值；阈值落在灰度范围外会得到空网格，测不到真实网格代价。
            const auto session = context.window.GetSession();
            const auto descriptor = session ? session->GetImageDescriptor() : std::nullopt;
            if (descriptor && descriptor->scalarRange[1] > descriptor->scalarRange[0]) {
                params["iso"] = descriptor->scalarRange[0]
                    + 0.5 * (descriptor->scalarRange[1] - descriptor->scalarRange[0]);
            }
            params["opacity"] = 0.8;
        }
        const bool isOk = SendAction(viewPanel, "Set", params, action, 300000);
        context.Note(QString("CAMERA MODE %1 ok=%2 status=%3")
            .arg(mode).arg(isOk ? 1 : 0).arg(action.status));
    }
    context.WaitIdle(300000);
    const QString scenario = "camera-" + mode.toLower() + "-" + buttonName;
    context.Screenshot(scenario + "-before");

    auto* view = qobject_cast<QVTKOpenGLNativeWidget*>(context.view);
    vtkRenderWindow* renderWindow = view ? view->renderWindow() : nullptr;
    struct RenderWatch final {
        std::uint64_t startUs = 0;
    };
    auto watch = std::make_shared<RenderWatch>();
    auto callback = vtkSmartPointer<vtkCallbackCommand>::New();
    callback->SetClientData(watch.get());
    callback->SetCallback([](vtkObject*, unsigned long eventId, void* data, void*) {
        auto& state = *static_cast<RenderWatch*>(data);
        if (eventId == vtkCommand::StartEvent) {
            state.startUs = NowUs();
        }
        else if (eventId == vtkCommand::EndEvent && state.startUs != 0) {
            const auto endUs = NowUs();
            std::cout << "RT_CAMERA end_us=" << endUs
                      << " dur_us=" << (endUs - state.startUs) << '\n';
            state.startUs = 0;
        }
    });
    unsigned long startTag = 0;
    unsigned long endTag = 0;
    if (renderWindow) {
        startTag = renderWindow->AddObserver(vtkCommand::StartEvent, callback);
        endTag = renderWindow->AddObserver(vtkCommand::EndEvent, callback);
    }

    const QPoint center = context.view->rect().center();
    LogBench(scenario, "drag-begin", QString("moves=%1 center=%2,%3")
        .arg(context.moveCount).arg(center.x()).arg(center.y()));
    QElapsedTimer clock;
    clock.start();
    SendMouse(context.view, QEvent::MouseButtonPress, center, button, button);
    Pump(6);
    QPoint last = center;
    int sent = 0;
    for (int index = 1; index <= context.moveCount; ++index) {
        if (clock.elapsed() > 180000) break;
        const double angle = 2.0 * 3.14159265358979323846 * index / 20.0;
        const QPoint next(center.x() + static_cast<int>(std::lround(40.0 * std::cos(angle))),
            center.y() + static_cast<int>(std::lround(40.0 * std::sin(angle))));
        SendMouse(context.view, QEvent::MouseMove, next, button, Qt::NoButton);
        last = next;
        ++sent;
        Pump(8);
    }
    SendMouse(context.view, QEvent::MouseButtonRelease, last, Qt::NoButton, button);
    Pump(30);
    if (renderWindow) {
        if (startTag != 0) renderWindow->RemoveObserver(startTag);
        if (endTag != 0) renderWindow->RemoveObserver(endTag);
    }
    callback->SetClientData(nullptr);
    LogBench(scenario, "drag-end", QString("sent=%1").arg(sent));
    context.WaitIdle(300000);
    context.Screenshot(scenario + "-after");
    // 记录当前最大网格规模，用于判断渲染耗时是三角形成本还是采样/分辨率成本。
    if (context.renderer) {
        vtkIdType maxCells = -1;
        vtkIdType maxPoints = -1;
        auto* actors = context.renderer->GetActors();
        actors->InitTraversal();
        while (auto* actor = actors->GetNextActor()) {
            auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
            auto* data = mapper ? mapper->GetInput() : nullptr;
            if (data && data->GetNumberOfCells() > maxCells) {
                maxCells = data->GetNumberOfCells();
                maxPoints = data->GetNumberOfPoints();
            }
        }
        context.Note(QString("CAMERA MESH %1 max_cells=%2 max_points=%3")
            .arg(mode).arg(static_cast<qlonglong>(maxCells)).arg(static_cast<qlonglong>(maxPoints)));
    }
    context.Note(QString("CAMERA DONE mode=%1 button=%2 sent=%3")
        .arg(mode, buttonName).arg(sent));
}

// 连续操作：按约 60 Hz 注入事件，持续 seconds 秒；每 7 s 有 1 s 停顿，
// 每 2 s 变向一次，用于暴露长时间交互后的回切/内存/hover 问题。
void RunLongScenario(BenchContext& context, const QString& name, const QString& mode,
    Qt::MouseButton button, int seconds, bool isWheel, QWidget* view)
{
    if (!view) return;
    context.window.ShowPage("display");
    Pump(300);
    if (auto* viewPanel = context.window.GetModule("View")) {
        ActionState action;
        QJsonObject params{{"viewId", "primary-3d"}, {"mode", mode}};
        if (mode == "IsoSurface") {
            const auto session = context.window.GetSession();
            const auto descriptor = session ? session->GetImageDescriptor() : std::nullopt;
            if (descriptor && descriptor->scalarRange[1] > descriptor->scalarRange[0]) {
                params["iso"] = descriptor->scalarRange[0]
                    + 0.5 * (descriptor->scalarRange[1] - descriptor->scalarRange[0]);
            }
            params["opacity"] = 0.8;
        }
        SendAction(viewPanel, "Set", params, action, 300000);
    }
    context.WaitIdle(300000);
    context.Screenshot(name + "-before");

    auto* viewWidget = qobject_cast<QVTKOpenGLNativeWidget*>(view);
    vtkRenderWindow* renderWindow = viewWidget ? viewWidget->renderWindow() : nullptr;
    struct RenderWatch final {
        std::uint64_t startUs = 0;
    };
    auto watch = std::make_shared<RenderWatch>();
    auto callback = vtkSmartPointer<vtkCallbackCommand>::New();
    callback->SetClientData(watch.get());
    callback->SetCallback([](vtkObject*, unsigned long eventId, void* data, void*) {
        auto& state = *static_cast<RenderWatch*>(data);
        if (eventId == vtkCommand::StartEvent) {
            state.startUs = NowUs();
        }
        else if (eventId == vtkCommand::EndEvent && state.startUs != 0) {
            const auto endUs = NowUs();
            std::cout << "RT_CAMERA end_us=" << endUs
                      << " dur_us=" << (endUs - state.startUs) << '\n';
            state.startUs = 0;
        }
    });
    unsigned long startTag = 0;
    unsigned long endTag = 0;
    if (renderWindow) {
        startTag = renderWindow->AddObserver(vtkCommand::StartEvent, callback);
        endTag = renderWindow->AddObserver(vtkCommand::EndEvent, callback);
    }

    const QPoint center = view->rect().center();
    LogBench(name, "drag-begin", QString("seconds=%1 wheel=%2").arg(seconds).arg(isWheel ? 1 : 0));
    const bool isHover = button == Qt::NoButton;
    if (!isWheel && !isHover) {
        SendMouse(view, QEvent::MouseButtonPress, center, button, button);
        Pump(6);
    }
    QElapsedTimer clock;
    clock.start();
    qint64 nextTickMs = 0;
    int sent = 0;
    QPoint last = center;
    while (clock.elapsed() < seconds * 1000) {
        const qint64 elapsedMs = clock.elapsed();
        // 每 7 s 停 1 s：保持按键但不发移动，检验停顿后继续。
        if ((elapsedMs / 1000) % 7 == 6) {
            Pump(10);
            continue;
        }
        // 每 2 s 变向；沿椭圆往返，覆盖快速方向变化。
        const double direction = ((elapsedMs / 2000) % 2) ? -1.0 : 1.0;
        const double angle = direction * elapsedMs * 0.003;
        const QPoint next(center.x() + static_cast<int>(std::lround(70.0 * std::cos(angle))),
            center.y() + static_cast<int>(std::lround(45.0 * std::sin(angle))));
        if (isWheel) {
            const int delta = direction > 0 ? 120 : -120;
            QWheelEvent wheel(QPointF(next), QPointF(view->mapToGlobal(next)),
                QPoint(0, 0), QPoint(0, delta), button, Qt::NoModifier,
                Qt::ScrollUpdate, false);
            QApplication::sendEvent(view, &wheel);
        }
        else {
            SendMouse(view, QEvent::MouseMove, next,
                isHover ? Qt::NoButton : button, Qt::NoButton);
        }
        last = next;
        ++sent;
        nextTickMs += 16;
        while (clock.elapsed() < nextTickMs) Pump(1);
    }
    if (!isWheel && !isHover) {
        SendMouse(view, QEvent::MouseButtonRelease, last, Qt::NoButton, button);
    }
    if (isWheel) {
        // 滚轮手势跨事件保持，靠下一个非滚轮事件收口；模拟用户停止滚动后移动鼠标。
        SendMouse(view, QEvent::MouseMove, center, Qt::NoButton, Qt::NoButton);
    }
    Pump(30);
    if (renderWindow) {
        if (startTag != 0) renderWindow->RemoveObserver(startTag);
        if (endTag != 0) renderWindow->RemoveObserver(endTag);
    }
    callback->SetClientData(nullptr);
    LogBench(name, "drag-end", QString("sent=%1").arg(sent));
    context.WaitIdle(300000);
    context.Screenshot(name + "-after");
    context.Note(QString("LONG DONE %1 sent=%2").arg(name).arg(sent));
}

void RunRoiParameterBurst(BenchContext& context, const QString& shape)
{
    auto* roiPanel = context.window.GetModule("Roi");
    if (!roiPanel) return;
    // 上一场景可能留下未提交草稿；先取消，Begin 才不会被“已有草稿”拒绝。
    {
        ActionState cancel;
        SendAction(roiPanel, "Cancel", QJsonObject{}, cancel, 60000);
        context.WaitIdle(30000);
    }
    context.window.ShowPage("roi");
    Pump(400);
    const auto session = context.window.GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::nullopt;
    if (!descriptor) return;
    const auto center = GetDataCenter(*descriptor);
    const auto half = GetDataHalfExtent(*descriptor);
    const double radius = std::max(2.0, std::min({half[0], half[1], half[2]}) * 0.5);
    const double height = std::max(2.0, half[2]);
    const auto scenario = "roi-" + shape.toLower() + "-params";
    ActionState action;
    QJsonObject begin{
        {"shape", shape}, {"centerMM", ToJsonArray(center)}, {"radius", radius},
        {"axis", QJsonArray{0.0, 0.0, 1.0}}, {"height", height},
        {"name", "Bench" + shape}, {"group", ""}, {"description", ""}, {"outputMode", "CreateNew"}};
    if (!SendAction(roiPanel, "Begin", begin, action, 120000)) {
        context.Note(QString("ROI BEGIN FAILED shape=%1 status=%2").arg(shape, action.status));
        return;
    }
    context.WaitIdle(120000);
    context.Screenshot(scenario + "-before");
    LogBench(scenario, "drag-begin", QString("mode=parameter-burst moves=%1").arg(context.moveCount));
    for (int index = 1; index <= context.moveCount; ++index) {
        const double phase = 2.0 * 3.14159265358979323846 * index / 25.0;
        auto next = begin;
        next["radius"] = radius * (1.0 + 0.08 * std::sin(phase));
        next["height"] = height * (1.0 + 0.04 * std::cos(phase));
        auto* panel = roiPanel;
        try {
            panel->SendAction("SetDraft", next, {});
        }
        catch (...) {}
        Pump(8);
    }
    LogBench(scenario, "drag-end");
    context.WaitIdle(600000);
    context.Screenshot(scenario + "-after");
    context.Note(QString("ROI PARAM BURST DONE shape=%1").arg(shape));
}
}

void RunRenderBench(TestWindow& window, const QString& outputDir, int moveCount,
    int previewRepeats)
{
    const auto stallWatch = BeginUiStallWatch(&window);
    (void)stallWatch;
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, moveCount,
        std::max(1, previewRepeats), false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    if (!context.view) {
        std::cerr << "RT_BENCH failed: primary3D view not found" << '\n';
        return;
    }
    context.renderer = GetPrimaryRenderer(context.view);
    if (!context.renderer) {
        std::cerr << "RT_BENCH failed: primary3D renderer not found" << '\n';
        return;
    }
    context.Note(QString("START moves=%1 view=%2").arg(moveCount).arg(context.view->objectName()));

    // 统一把主三维视图切到体渲染，基准测的是体渲染路径（默认可能是等值面）。
    if (auto* viewPanel = window.GetModule("View")) {
        ActionState modeAction;
        const bool isOk = SendAction(viewPanel, "Set",
            QJsonObject{{"viewId", "primary-3d"}, {"mode", "Volume"}}, modeAction, 120000);
        context.Note(QString("MODE Volume ok=%1 status=%2").arg(isOk ? 1 : 0).arg(modeAction.status));
        context.WaitIdle(120000);
    }

    for (const auto* shape : {"Box", "Sphere", "Cylinder", "Plane"}) {
        RunCropScenario(context, shape);
    }
    for (const auto* shape : {"Box", "Sphere", "Cylinder", "Plane"}) {
        RunPagePreview(context, shape);
    }
    RunRoiBoxScenario(context);
    for (const auto* shape : {"Sphere", "Cylinder"}) {
        RunRoiParameterBurst(context, shape);
    }

    context.Note(QString("DONE failed=%1").arg(context.isFailed ? 1 : 0));
}

void RunCameraBench(TestWindow& window, const QString& outputDir, int moveCount)
{
    const auto stallWatch = BeginUiStallWatch(&window);
    (void)stallWatch;
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, moveCount, 1, false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    if (!context.view) {
        std::cerr << "RT_CAMERA failed: primary3D view not found" << '\n';
        return;
    }
    context.renderer = GetPrimaryRenderer(context.view);
    if (!context.renderer) {
        std::cerr << "RT_CAMERA failed: primary3D renderer not found" << '\n';
        return;
    }
    context.Note(QString("CAMERA START moves=%1").arg(moveCount));
    struct Scenario final {
        const char* mode;
        const char* button;
        Qt::MouseButton mouseButton;
    };
    const Scenario scenarios[] = {
        {"IsoSurface", "left", Qt::LeftButton},
        {"IsoSurface", "right", Qt::RightButton},
        {"IsoSurface", "middle", Qt::MiddleButton},
        {"Volume", "left", Qt::LeftButton},
        {"Volume", "right", Qt::RightButton},
        {"Volume", "middle", Qt::MiddleButton},
    };
    for (const auto& scenario : scenarios) {
        RunCameraScenario(context, scenario.mode, scenario.button, scenario.mouseButton);
    }
    context.Note("CAMERA BENCH DONE");
}

void RunColdPreview(TestWindow& window, const QString& outputDir, const QString& shape)
{
    const auto stallWatch = BeginUiStallWatch(&window);
    (void)stallWatch;
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, 0, 1, false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    if (!context.view) return;
    context.renderer = GetPrimaryRenderer(context.view);
    context.window.ShowPage("crop");
    Pump(500);
    // 与页面一致：先把主三维视图切到体渲染。
    if (auto* viewPanel = window.GetModule("View")) {
        ActionState modeAction;
        SendAction(viewPanel, "Set", QJsonObject{{"viewId", "primary-3d"}, {"mode", "Volume"}},
            modeAction, 120000);
        context.WaitIdle(120000);
    }
    RunPagePreview(context, shape);
    context.Note(QString("COLD PREVIEW DONE shape=%1").arg(shape));
}

void RunVolumeShot(TestWindow& window, const QString& outputDir)
{
    const auto stallWatch = BeginUiStallWatch(&window);
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, 0, 1, false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    if (!context.view) return;
    context.renderer = GetPrimaryRenderer(context.view);
    const auto viewPanel = window.GetModule("View");
    if (!viewPanel) return;
    // 体渲染黑屏排查：先记录数据值域，再记录切换后视图实际使用的传递函数节点。
    if (const auto input = window.GetSession()->GetImageDescriptor())
        context.Note(QString("VOLUME RANGE min=%1 max=%2")
            .arg(QString::number(input->scalarRange[0], 'g', 8),
                QString::number(input->scalarRange[1], 'g', 8)));
    // 体渲染模式切换后等待静止帧真正收口，截图只反映静止画质。
    ActionState modeAction;
    SendAction(viewPanel, "Set", QJsonObject{{"viewId", "primary-3d"}, {"mode", "Volume"}},
        modeAction, 120000);
    context.Note(QString("VOLUME MODE status=%1 ms=%2 message=%3").arg(modeAction.status).arg(modeAction.elapsedMs)
        .arg(modeAction.result.value("message").toString()));
    context.WaitIdle(600000);
    if (const auto view = window.GetSession()->GetRenderViewState({"primary-3d"})) {
        QStringList opacities;
        for (const auto& node : view->volumeTransferFunction.opacityNodes)
            opacities << QString("%1:%2")
                .arg(QString::number(node.scalar, 'g', 5), QString::number(node.opacity, 'g', 3));
        context.Note("VOLUME TF opacity=" + opacities.join(","));
    }

    // 画质取证：体渲染实际生效的采样参数（世界单位）与静止/交互帧耗时。
    vtkVolume* volumeProp = nullptr;
    if (context.renderer) {
        auto* props = context.renderer->GetViewProps();
        props->InitTraversal();
        while (auto* prop = props->GetNextProp()) {
            if (auto* candidate = vtkVolume::SafeDownCast(prop)) {
                volumeProp = candidate;
                break;
            }
        }
    }
    auto* volumeMapper = volumeProp
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volumeProp->GetMapper()) : nullptr;
    const auto noteProbe = [&context, volumeProp, volumeMapper](const QString& phase) {
        if (!volumeMapper) {
            context.Note("VOLUME PROBE phase=" + phase + " mapper=missing");
            return;
        }
        auto* input = vtkImageData::SafeDownCast(volumeMapper->GetInput());
        double spacing[3] = {0.0, 0.0, 0.0};
        if (!input) {
            if (auto* connection = volumeMapper->GetInputConnection(0, 0)) {
                input = vtkImageData::SafeDownCast(connection->GetProducer()
                    ? connection->GetProducer()->GetOutputDataObject(0) : nullptr);
            }
        }
        if (input) input->GetSpacing(spacing);
        auto* property = volumeProp ? volumeProp->GetProperty() : nullptr;
        context.Note(QString(
            "VOLUME PROBE phase=%1 sample=%2 auto=%3 image=%4 minImage=%5 maxImage=%6 opacityUnit=%7 spacing=%8,%9,%10")
            .arg(phase)
            .arg(QString::number(volumeMapper->GetSampleDistance(), 'g', 9))
            .arg(volumeMapper->GetAutoAdjustSampleDistances())
            .arg(QString::number(volumeMapper->GetImageSampleDistance(), 'g', 9))
            .arg(QString::number(volumeMapper->GetMinimumImageSampleDistance(), 'g', 9))
            .arg(QString::number(volumeMapper->GetMaximumImageSampleDistance(), 'g', 9))
            .arg(QString::number(property ? property->GetScalarOpacityUnitDistance() : 0.0, 'g', 9))
            .arg(QString::number(spacing[0], 'g', 9),
                QString::number(spacing[1], 'g', 9),
                QString::number(spacing[2], 'g', 9)));
    };
    noteProbe("still");
    auto* renderView = qobject_cast<QVTKOpenGLNativeWidget*>(context.view);
    if (renderView && renderView->renderWindow()) {
        const auto startUs = NowUs();
        renderView->renderWindow()->Render();
        context.Note(QString("VOLUME STILL_FRAME dur_us=%1").arg(NowUs() - startUs));
    }
    context.Screenshot("volume-still");

    // 交互帧：小幅旋转，逐帧读取生效参数，记录最小/最大采样距离与图像采样距离。
    if (renderView && renderView->renderWindow()) {
        auto* renderWindow = renderView->renderWindow();
        struct InteractionProbe final {
            std::uint64_t frames = 0;
            double minSample = 0.0;
            double maxSample = 0.0;
            double minImage = 0.0;
            double maxImage = 0.0;
            int autoAdjust = -1;
            vtkGPUVolumeRayCastMapper* mapper = nullptr;
        };
        auto probe = std::make_shared<InteractionProbe>();
        probe->mapper = volumeMapper;
        auto callback = vtkSmartPointer<vtkCallbackCommand>::New();
        callback->SetClientData(probe.get());
        callback->SetCallback([](vtkObject*, unsigned long eventId, void* data, void*) {
            if (eventId != vtkCommand::StartEvent) return;
            auto& state = *static_cast<InteractionProbe*>(data);
            auto* mapper = state.mapper;
            if (!mapper) return;
            const double sample = mapper->GetSampleDistance();
            const double image = mapper->GetImageSampleDistance();
            if (state.frames == 0) {
                state.minSample = state.maxSample = sample;
                state.minImage = state.maxImage = image;
            }
            else {
                state.minSample = std::min(state.minSample, sample);
                state.maxSample = std::max(state.maxSample, sample);
                state.minImage = std::min(state.minImage, image);
                state.maxImage = std::max(state.maxImage, image);
            }
            state.autoAdjust = mapper->GetAutoAdjustSampleDistances();
            ++state.frames;
        });
        const auto tag = volumeMapper
            ? renderWindow->AddObserver(vtkCommand::StartEvent, callback) : 0UL;
        const QPoint center = context.view->rect().center();
        SendMouse(context.view, QEvent::MouseButtonPress, center, Qt::LeftButton, Qt::LeftButton);
        Pump(6);
        QPoint last = center;
        for (int index = 1; index <= 12; ++index) {
            const double angle = 2.0 * 3.14159265358979323846 * index / 12.0;
            const QPoint next(center.x() + static_cast<int>(std::lround(30.0 * std::cos(angle))),
                center.y() + static_cast<int>(std::lround(30.0 * std::sin(angle))));
            SendMouse(context.view, QEvent::MouseMove, next, Qt::LeftButton, Qt::NoButton);
            last = next;
            Pump(8);
        }
        SendMouse(context.view, QEvent::MouseButtonRelease, last, Qt::NoButton, Qt::LeftButton);
        Pump(30);
        if (tag != 0) renderWindow->RemoveObserver(tag);
        callback->SetClientData(nullptr);
        noteProbe("after-interaction");
        if (probe->frames > 0) {
            context.Note(QString(
                "VOLUME INTERACTION frames=%1 sample=%2..%3 image=%4..%5 auto=%6")
                .arg(probe->frames)
                .arg(QString::number(probe->minSample, 'g', 9),
                    QString::number(probe->maxSample, 'g', 9),
                    QString::number(probe->minImage, 'g', 9),
                    QString::number(probe->maxImage, 'g', 9))
                .arg(probe->autoAdjust));
        }
        context.WaitIdle(600000);
        context.Screenshot("volume-after-interaction");
    }
    context.Note("VOLUME SHOT DONE");
}

void RunViewShot(TestWindow& window, const QString& outputDir)
{
    // 画质取证：不切模式，按页面当前默认显示截取 3D 默认视角与推近视图。
    const auto stallWatch = BeginUiStallWatch(&window);
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, 0, 1, false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    if (!context.view) {
        std::cerr << "VIEW_SHOT failed: primary3D view not found" << '\n';
        return;
    }
    context.renderer = GetPrimaryRenderer(context.view);
    // 等自动默认值生效（最多 60s）：以切片视图已应用窗宽脱离“全范围回退”为标志。
    if (const auto input = window.GetSession()->GetImageDescriptor()) {
        const double fullWidth = input->scalarRange[1] - input->scalarRange[0];
        const auto started = std::chrono::steady_clock::now();
        while (fullWidth > 0.0
            && std::chrono::steady_clock::now() - started
                < std::chrono::seconds(60)) {
            const auto slice = window.GetSession()->GetRenderViewState(
                {"slice-top-down"});
            if (slice
                && std::abs(slice->windowLevel.windowWidth - fullWidth)
                    > fullWidth * 1e-3) {
                break;
            }
            Pump(200);
        }
    }
    context.WaitIdle(120000);
    if (const auto state = window.GetSession()->GetRenderViewState({"primary-3d"})) {
        context.Note(QString("VIEW STATE iso=%1 ww=%2 wc=%3 mode=%4")
            .arg(QString::number(state->isoThreshold, 'g', 9),
                 QString::number(state->windowLevel.windowWidth, 'g', 9),
                 QString::number(state->windowLevel.windowCenter, 'g', 9))
            .arg(static_cast<int>(state->viewMode)));
    }
    if (const auto slice = window.GetSession()->GetRenderViewState({"slice-top-down"})) {
        context.Note(QString("SLICE STATE ww=%1 wc=%2")
            .arg(QString::number(slice->windowLevel.windowWidth, 'g', 9),
                 QString::number(slice->windowLevel.windowCenter, 'g', 9)));
    }
    if (context.renderer && context.renderer->GetActiveCamera()) {
        auto* camera = context.renderer->GetActiveCamera();
        context.Note(QString("VIEW CAMERA pos=%1,%2,%3 focal=%4,%5,%6 dist=%7 scale=%8")
            .arg(QString::number(camera->GetPosition()[0], 'g', 9),
                 QString::number(camera->GetPosition()[1], 'g', 9),
                 QString::number(camera->GetPosition()[2], 'g', 9),
                 QString::number(camera->GetFocalPoint()[0], 'g', 9),
                 QString::number(camera->GetFocalPoint()[1], 'g', 9),
                 QString::number(camera->GetFocalPoint()[2], 'g', 9),
                 QString::number(camera->GetDistance(), 'g', 9),
                 QString::number(camera->GetParallelScale(), 'g', 9)));
    }
    context.Screenshot("view-default");
    auto* renderView = qobject_cast<QVTKOpenGLNativeWidget*>(context.view);
    auto* camera = context.renderer ? context.renderer->GetActiveCamera() : nullptr;
    if (renderView && renderView->renderWindow() && camera) {
        // 推近到默认视距的 1/3：保留焦点（体中心），用于近距离细节取证。
        const double distance = camera->GetDistance();
        if (std::isfinite(distance) && distance > 0.0) {
            camera->SetDistance(distance / 3.0);
            context.renderer->ResetCameraClippingRange();
            renderView->renderWindow()->Render();
            context.Note(QString("VIEW SHOT closeup distance=%1")
                .arg(QString::number(camera->GetDistance(), 'g', 9)));
            context.WaitIdle(120000);
            context.Screenshot("view-closeup");
        }
    }
    context.Note("VIEW SHOT DONE");
}

// 传递函数 Auto/手动语义取证：先切体渲染记录自动节点，再手动把最低节点移到
// 噪声带内，随后按实际输入参数重载同一数据、按显式测试参数换一份数据。
void RunTransferProbe(TestWindow& window, const QString& outputDir,
    const QString& samePath, const QJsonArray& sameDimensions,
    const QJsonArray& sameSpacing, const QString& altPath,
    const QJsonArray& altDimensions, const QJsonArray& altSpacing)
{
    const auto stallWatch = BeginUiStallWatch(&window);
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, 0, 1, false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    const auto viewPanel = window.GetModule("View");
    if (!viewPanel) return;

    const auto describe = [&window, &context](const QString& phase) {
        const auto state = window.GetSession()
            ? window.GetSession()->GetRenderViewState({"primary-3d"})
            : std::optional<HostRenderViewState>{};
        if (!state) {
            context.Note("TRANSFER " + phase + " state=missing");
            return std::optional<HostRenderViewState>{};
        }
        QStringList nodes;
        for (const auto& node : state->volumeTransferFunction.opacityNodes) {
            nodes << QString("%1:%2")
                .arg(QString::number(node.scalar, 'g', 8),
                    QString::number(node.opacity, 'g', 4));
        }
        context.Note(QString("TRANSFER %1 nodes=%2")
            .arg(phase, nodes.join(",")));
        return state;
    };

    ActionState modeAction;
    SendAction(viewPanel, "Set",
        QJsonObject{{"viewId", "primary-3d"}, {"mode", "Volume"}},
        modeAction, 120000);
    context.WaitIdle(120000);
    const auto autoState = describe("auto");

    if (!autoState || autoState->volumeTransferFunction.opacityNodes.size() < 2) {
        context.Note("TRANSFER manual-sent skipped=no-nodes");
        context.Note("TRANSFER PROBE DONE");
        return;
    }
    QJsonArray colorNodes;
    for (const auto& node : autoState->volumeTransferFunction.colorNodes) {
        colorNodes.append(QJsonArray{node.scalar, node.r, node.g, node.b});
    }
    QJsonArray opacityNodes;
    const auto& observed = autoState->volumeTransferFunction.opacityNodes;
    const double manualScalar = observed[0].scalar
        + 0.5 * (observed[1].scalar - observed[0].scalar);
    for (std::size_t index = 0; index < observed.size(); ++index) {
        const double scalar = index == 0 ? manualScalar : observed[index].scalar;
        const double opacity = index == 0 ? 0.0 : observed[index].opacity;
        opacityNodes.append(QJsonArray{scalar, opacity});
    }
    ActionState manualAction;
    const bool isManualSent = SendAction(viewPanel, "Set",
        QJsonObject{
            {"viewId", "primary-3d"},
            {"transfer", QJsonObject{{"colorNodes", colorNodes},
                {"opacityNodes", opacityNodes}}}},
        manualAction, 120000);
    context.Note(QString("TRANSFER manual-sent ok=%1 status=%2 target=%3")
        .arg(isManualSent ? 1 : 0).arg(manualAction.status)
        .arg(QString::number(manualScalar, 'g', 8)));
    context.WaitIdle(120000);
    describe("manual");

    // 视图“重置”：窗宽窗位回 Auto 的同时，传递函数恢复为按当前数据计算的默认节点。
    ActionState resetAction;
    const bool isResetSent = SendAction(viewPanel, "Reset",
        QJsonObject{{"viewId", "primary-3d"}}, resetAction, 120000);
    context.Note(QString("TRANSFER view-reset ok=%1 status=%2")
        .arg(isResetSent ? 1 : 0).arg(resetAction.status));
    context.WaitIdle(120000);
    describe("after-view-reset");

    // 再改一次，验证同一数据重载不覆盖用户修改。
    SendAction(viewPanel, "Set",
        QJsonObject{
            {"viewId", "primary-3d"},
            {"transfer", QJsonObject{{"colorNodes", colorNodes},
                {"opacityNodes", opacityNodes}}}},
        manualAction, 120000);
    context.WaitIdle(120000);
    describe("manual-again");

    // 同一数据重新加载：使用启动本进程时的实际输入参数，模拟晚到的默认值重提。
    if (samePath.isEmpty()) {
        context.Note("TRANSFER reload-same skipped=no-input");
    }
    else {
        context.Note("TRANSFER reload-same path=" + samePath);
        window.OpenRaw(samePath, sameDimensions, sameSpacing);
        Pump(3000);
        context.WaitIdle(300000);
        describe("reload-same");
    }

    // 换数据：使用显式测试参数；未提供时不臆造数据。
    if (altPath.isEmpty()) {
        context.Note("TRANSFER data-change skipped=no-alt");
    }
    else {
        context.Note("TRANSFER data-change path=" + altPath);
        window.OpenRaw(altPath, altDimensions, altSpacing);
        Pump(3000);
        context.WaitIdle(300000);
        describe("data-change");
    }
    // 梯度不透明度节点化：下发任意节点序列，读回 VTK 梯度不透明度函数的节点数。
    context.renderer = GetPrimaryRenderer(context.view);
    {
        ActionState gradientAction;
        const QJsonArray gradientNodes{
            QJsonArray{ 100.0, 0.0 },
            QJsonArray{ 300.0, 0.5 },
            QJsonArray{ 600.0, 1.0 }
        };
        const bool isGradientSent = SendAction(viewPanel, "Set",
            QJsonObject{{"viewId", "primary-3d"},
                {"gradientOpacity", gradientNodes}},
            gradientAction, 120000);
        context.WaitIdle(120000);
        vtkVolume* volumeProp = nullptr;
        if (context.renderer) {
            auto* props = context.renderer->GetViewProps();
            props->InitTraversal();
            while (auto* prop = props->GetNextProp()) {
                if (auto* candidate = vtkVolume::SafeDownCast(prop)) {
                    volumeProp = candidate;
                    break;
                }
            }
        }
        auto* property = volumeProp ? volumeProp->GetProperty() : nullptr;
        auto* gradient = property ? property->GetGradientOpacity() : nullptr;
        QString gradientInfo = "missing";
        if (gradient) {
            double range[2] = {0.0, 0.0};
            gradient->GetRange(range);
            gradientInfo = QString("size=%1 range=%2..%3")
                .arg(gradient->GetSize())
                .arg(QString::number(range[0], 'g', 8),
                    QString::number(range[1], 'g', 8));
        }
        context.Note(QString("TRANSFER gradient-nodes ok=%1 status=%2 -> %3")
            .arg(isGradientSent ? 1 : 0).arg(gradientAction.status)
            .arg(gradientInfo));
        // 视图重置后梯度不透明度回到默认：再读一次节点数。
        ActionState gradientResetAction;
        const bool isGradientReset = SendAction(viewPanel, "Reset",
            QJsonObject{{"viewId", "primary-3d"}},
            gradientResetAction, 120000);
        context.WaitIdle(120000);
        auto* resetGradient = property ? property->GetGradientOpacity() : nullptr;
        QString resetInfo = "missing";
        if (resetGradient) {
            double range[2] = {0.0, 0.0};
            resetGradient->GetRange(range);
            resetInfo = QString("size=%1 range=%2..%3")
                .arg(resetGradient->GetSize())
                .arg(QString::number(range[0], 'g', 8),
                    QString::number(range[1], 'g', 8));
        }
        context.Note(QString("TRANSFER gradient-after-reset ok=%1 status=%2 -> %3")
            .arg(isGradientReset ? 1 : 0).arg(gradientResetAction.status)
            .arg(resetInfo));
    }

    // 竞态：换源载入后、提交前用户再改节点，提交不得覆盖这次新编辑。
    if (!samePath.isEmpty()) {        context.Note("TRANSFER race-load path=" + samePath);
        window.OpenRaw(samePath, sameDimensions, sameSpacing);
        Pump(300);
        ActionState raceAction;
        const bool isRaceSent = SendAction(viewPanel, "Set",
            QJsonObject{
                {"viewId", "primary-3d"},
                {"transfer", QJsonObject{{"colorNodes", colorNodes},
                    {"opacityNodes", opacityNodes}}}},
            raceAction, 120000);
        context.Note(QString("TRANSFER race-manual-sent ok=%1 status=%2")
            .arg(isRaceSent ? 1 : 0).arg(raceAction.status));
        Pump(3000);
        context.WaitIdle(300000);
        describe("race-new-source-with-edit");
    }
    context.Note("TRANSFER PROBE DONE");
}

void RunLongBench(TestWindow& window, const QString& outputDir, int dragSeconds, int wheelSeconds)
{
    const auto stallWatch = BeginUiStallWatch(&window);
    (void)stallWatch;
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, 0, 1, false};
    context.stallWatch = stallWatch;
    QDir().mkpath(outputDir);
    if (!context.view) {
        std::cerr << "RT_LONG failed: primary3D view not found" << '\n';
        return;
    }
    context.renderer = GetPrimaryRenderer(context.view);
    if (!context.renderer) {
        std::cerr << "RT_LONG failed: primary3D renderer not found" << '\n';
        return;
    }
    QWidget* slice = window.findChild<QVTKOpenGLNativeWidget*>("slice-top-down");
    context.Note(QString("LONG START drag_s=%1 wheel_s=%2").arg(dragSeconds).arg(wheelSeconds));
    for (const auto* mode : {"IsoSurface", "Volume"}) {
        const QString prefix = QString("long-") + QString(mode).toLower();
        RunLongScenario(context, prefix + "-rotate", mode, Qt::LeftButton, dragSeconds, false, context.view);
        RunLongScenario(context, prefix + "-pan", mode, Qt::MiddleButton, dragSeconds, false, context.view);
        RunLongScenario(context, prefix + "-wheel", mode, Qt::NoButton, wheelSeconds, true, context.view);
    }
    // 悬停不按键：检查 hover/拾取/坐标显示/十字线是否在整卷上持续触发重算。
    RunLongScenario(context, "long-hover-3d", "Volume", Qt::NoButton, dragSeconds, false, context.view);
    RunLongScenario(context, "long-hover-slice", "Volume", Qt::NoButton, dragSeconds, false, slice);
    context.Note("LONG BENCH DONE");
}

void RunUpgradeTeardownTiming(TestWindow& window, const QString& outputDir, const QString& mode,
    const QString& bRaw, const QJsonArray& bDims, const QJsonArray& bSpacing, const QString& bType)
{
    QDir().mkpath(outputDir);
    QFile log(QDir(outputDir).filePath("upgrade-teardown-timing.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    QTextStream out(&log);
    out.setCodec("UTF-8");
    const auto note = [&](const QString& text) {
        out << QDateTime::currentDateTime().toString("HH:mm:ss.zzz") << ' ' << text << '\n';
        out.flush();
        std::cout << text.toStdString() << '\n';
    };
    const auto qualityName = [](HostVolumeQuality quality) {
        switch (quality) {
        case HostVolumeQuality::Auto: return QStringLiteral("Auto");
        case HostVolumeQuality::Low: return QStringLiteral("Low");
        case HostVolumeQuality::High: return QStringLiteral("High");
        case HostVolumeQuality::XHigh: return QStringLiteral("XHigh");
        case HostVolumeQuality::Ultra: return QStringLiteral("Ultra");
        }
        return QStringLiteral("?");
    };
    const auto refText = [](const DataRevisionRef& ref) {
        QString hex;
        for (const auto byte : ref.entityId.bytes)
            hex += QString("%1").arg(static_cast<int>(byte), 2, 16, QChar('0'));
        return hex + ":" + QString::number(ref.generation);
    };
    const auto session = window.GetSession();
    const auto viewState = [&] {
        return session ? session->GetRenderViewState({ "primary-3d" })
                       : std::optional<HostRenderViewState>{};
    };
    const auto stateLine = [&](const QString& tag, const std::optional<HostRenderViewState>& state) {
        note(QString("%1 applied=%2 dataRev=%3 bindingRev=%4")
            .arg(tag)
            .arg(state ? qualityName(state->volumeQuality) : QStringLiteral("none"))
            .arg(state ? refText(state->dataRevision) : QStringLiteral("-"))
            .arg(state ? QString::number(state->bindingRevision) : QStringLiteral("-")));
    };
    QElapsedTimer total;
    total.start();
    const auto pid = QCoreApplication::applicationPid();
    note(QString("START pid=%1 mode=%2 dir=%3").arg(pid).arg(mode, outputDir));
    if (!WaitUntil([&] { return window.GetIsReady(); }, 120000)) {
        note("FAIL not-ready");
        return;
    }
    auto* viewPanel = window.GetModule("View");
    if (!viewPanel) {
        note("FAIL view-panel-missing");
        return;
    }
    if (!window.HasActiveData()) {
        note("FAIL no-data");
        return;
    }
    const auto renderBaseline = window.GetRenderCount();
    const auto updateBaseline = window.GetUpdateCount();
    note(QString("BASELINE render=%1 update=%2").arg(renderBaseline).arg(updateBaseline));
    stateLine("BASELINE_STATE", viewState());

    // 真实体渲染 + High：触发 Plan3 首帧预览。
    ActionState setAction;
    const bool setOk = SendAction(viewPanel, "Set",
        QJsonObject{ { "viewId", "primary-3d" }, { "mode", "Volume" }, { "qualityVolume", "High" } },
        setAction, 120000);
    note(QString("SET status=%1 ms=%2 ok=%3").arg(setAction.status).arg(setAction.elapsedMs).arg(setOk ? 1 : 0));
    if (!setOk) return;

    // 等 render 前取 update 基线；若 render 已在 SendAction 内发生，直接以当前
    // updateCount 作为提交观测（避免第二次等待永远等不到新 update 的误红）。
    const auto renderAfterAction = window.GetRenderCount();
    const auto updateBeforeRender = window.GetUpdateCount();
    const bool isRenderDuringAction = renderAfterAction > renderBaseline;
    if (isRenderDuringAction) {
        note(QString("FIRST_FRAME branch=render-during-action render=%1 render_delta=%2 update=%3 update_delta_since_set=%4")
            .arg(renderAfterAction).arg(renderAfterAction - renderBaseline)
            .arg(updateBeforeRender).arg(updateBeforeRender - updateBaseline));
    }
    else {
        if (!WaitUntil([&] { return window.GetRenderCount() > renderBaseline; }, 120000)) {
            note("FAIL first-render-timeout");
            return;
        }
        const auto updateAtRenderObserved = window.GetUpdateCount();
        note(QString("FIRST_FRAME branch=render-after-action render=%1 render_delta=%2 update=%3 update_delta_since_set=%4")
            .arg(window.GetRenderCount()).arg(window.GetRenderCount() - renderBaseline)
            .arg(updateAtRenderObserved).arg(updateAtRenderObserved - updateBeforeRender));
    }
    stateLine("FIRST_FRAME_STATE", viewState());

    // 渲染后 pump 自己排队的一次 owner update：必须观察到 updateCount 真实增长。
    // render 已出 != 渲染后排队 update 已处理；两个分支统一等待，render-during-action
    // 也不例外。口径：事件顺序代理，不是产品内部 Preparing 的观测。
    const bool isCommitConfirmed = WaitUntil(
        [&] { return window.GetUpdateCount() > updateBeforeRender; }, 30000);
    const auto updateAfterCommit = window.GetUpdateCount();
    const auto windowScope = isCommitConfirmed
        ? QStringLiteral("commit-confirmed-event-order")
        : QStringLiteral("commit-unconfirmed");
    if (isCommitConfirmed) {
        note(QString("UPGRADE_COMMIT_ORDER branch=%1 update=%2 update_delta_since_set=%3 WINDOW=event-order-proxy")
            .arg(isRenderDuringAction ? QStringLiteral("render-during-action") : QStringLiteral("post-render-update"))
            .arg(updateAfterCommit).arg(updateAfterCommit - updateBaseline));
    }
    else {
        // 未确认提交：不按“已到升级窗口”继续；保留 close 但 scope 单列。
        note(QString("INCONCLUSIVE commit-unconfirmed branch=%1 render=%2 update=%3 update_delta_since_set=%4 WINDOW=commit-unconfirmed")
            .arg(isRenderDuringAction ? QStringLiteral("render-during-action") : QStringLiteral("post-render-update"))
            .arg(window.GetRenderCount()).arg(updateAfterCommit).arg(updateAfterCommit - updateBaseline));
    }
    stateLine(QStringLiteral("COMMIT_OBSERVATION_STATE window_scope=%1").arg(windowScope), viewState());

    QElapsedTimer switchClock;
    if (mode == QStringLiteral("switch-close")) {
        if (bRaw.isEmpty()) {
            note("FAIL switch-close-without-b-raw");
            return;
        }
        const auto loadBefore = session ? session->GetStateSnapshot() : std::nullopt;
        note(QString("SWITCH_BEFORE load_status=%1 requested=%2 accepted=%3 active=%4 activeBinding=%5")
            .arg(loadBefore ? static_cast<int>(loadBefore->load.status) : -1)
            .arg(loadBefore ? refText(loadBefore->load.requestedRevision) : QStringLiteral("missing"))
            .arg(loadBefore ? refText(loadBefore->load.acceptedRevision) : QStringLiteral("missing"))
            .arg(loadBefore ? refText(loadBefore->load.activeRevision) : QStringLiteral("missing"))
            .arg(loadBefore ? QString::number(loadBefore->load.activeBindingRevision) : QStringLiteral("missing")));
        switchClock.start();
        window.OpenRaw(bRaw, bDims, bSpacing, QJsonArray{}, QJsonArray{}, bType);
        // 必须等 Host 实际接纳/激活 B Load（DataLoadState::Active 且修订相对切换前变化）；
        // OpenRaw 返回只代表请求已发，不代表 Host 接纳。有界 120 s，超时仍 close 但按实际 scope 记录。
        const auto isSwitchAccepted = [&] {
            const auto snapshot = session ? session->GetStateSnapshot() : std::nullopt;
            if (!snapshot) return false;
            if (snapshot->load.status != DataLoadStatus::Active) return false;
            if (!loadBefore) return true;
            return !(snapshot->load.activeRevision == loadBefore->load.activeRevision)
                || !(snapshot->load.requestedRevision == loadBefore->load.requestedRevision)
                || !(snapshot->load.acceptedRevision == loadBefore->load.acceptedRevision)
                || snapshot->load.status != loadBefore->load.status;
        };
        const bool switchAccepted = WaitUntil(isSwitchAccepted, 120000);
        const auto loadAfter = session ? session->GetStateSnapshot() : std::nullopt;
        const auto switchScope = switchAccepted
            ? QStringLiteral("switch-accepted-then-close")
            : QStringLiteral("switch-not-accepted-then-close");
        note(QString("SWITCH_REQUEST raw=%1 switch_ms=%2 switch_accepted=%3 load_status_before=%4 load_status_after=%5 accepted=%6 active=%7 graph_commit=%8 session_gen=%9 scope=%10 window_scope=%11")
            .arg(bRaw).arg(switchClock.elapsed()).arg(switchAccepted ? 1 : 0)
            .arg(loadBefore ? static_cast<int>(loadBefore->load.status) : -1)
            .arg(loadAfter ? static_cast<int>(loadAfter->load.status) : -1)
            .arg(loadAfter ? refText(loadAfter->load.acceptedRevision) : QStringLiteral("missing"))
            .arg(loadAfter ? refText(loadAfter->load.activeRevision) : QStringLiteral("missing"))
            .arg(loadAfter ? QString::number(loadAfter->graphCommitId) : QStringLiteral("missing"))
            .arg(loadAfter ? QString::number(loadAfter->sessionGeneration) : QStringLiteral("missing"))
            .arg(switchScope).arg(windowScope));
    }
    QElapsedTimer closeClock;
    closeClock.start();
    window.close();
    note(QString("CLOSE_REQUEST close_ms=%1 window_scope=%2").arg(closeClock.elapsed()).arg(windowScope));
    if (session) {
        const bool stopped = WaitUntil([&] { return session->GetIsStopped(); }, 5000);
        note(QString("STOP stopped=%1 stopState=%2 close_ms=%3")
            .arg(stopped ? 1 : 0).arg(static_cast<int>(session->GetStopState())).arg(closeClock.elapsed()));
    }
    note(QString("END total_ms=%1 pid=%2").arg(total.elapsed()).arg(pid));
    QCoreApplication::quit();
}
}
