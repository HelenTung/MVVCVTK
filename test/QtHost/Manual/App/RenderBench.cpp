// 测试用途：整卷交互渲染基准；注入真实 Qt 鼠标事件驱动裁切/ROI 控件拖动。
#include "RenderBench.h"
#include "App/TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Host/CropHostFeature.h"
#include "Host/RoiEditingHostFeature.h"

#include <QApplication>
#include <QAbstractButton>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QTextStream>
#include <QThread>
#include <QVTKOpenGLNativeWidget.h>

#include <vtkCamera.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkRendererCollection.h>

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
};

bool SendAction(ModulePanel* panel, const QString& action, const QJsonObject& params,
    ActionState& out, int timeoutMs)
{
    if (!panel) return false;
    const auto state = std::make_shared<ActionState>();
    try {
        panel->SendAction(action, params, [state](const QString& status, const QJsonObject& result) {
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
    Qt::MouseButtons buttons, Qt::MouseButton button)
{
    const QPoint global = widget->mapToGlobal(local);
    QMouseEvent event(type, local, global, button, buttons, Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}

void LogBench(const QString& scenario, const QString& stage,
    const QString& extra = QString())
{
    std::cout << "RT_BENCH scenario=" << scenario.toStdString()
              << " stage=" << stage.toStdString()
              << " t_us=" << NowUs();
    if (!extra.isEmpty()) std::cout << ' ' << extra.toStdString();
    std::cout << std::endl;
}

// 拖动一次：按下后按正弦轨迹移动（始终留在控件附近），最后松开。
void DragOnce(QWidget* widget, const QPoint& start, int moveCount, int amplitude,
    bool isVertical)
{
    widget->setFocus(Qt::OtherFocusReason);
    SendMouse(widget, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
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
        const int offset = static_cast<int>(std::lround(amplitude * std::sin(phase)));
        const QPoint next = isVertical ? QPoint(start.x() + offset, start.y())
                                       : QPoint(start.x(), start.y() + offset);
        const std::uint64_t sendStartUs = NowUs();
        SendMouse(widget, QEvent::MouseMove, next, Qt::LeftButton, Qt::NoButton);
        const std::uint64_t pumpStartUs = NowUs();
        last = next;
        ++sent;
        Pump(8);
        std::cout << "RT_BENCH move i=" << index
                  << " send_us=" << (pumpStartUs - sendStartUs)
                  << " pump_us=" << (NowUs() - pumpStartUs) << std::endl;
    }
    SendMouse(widget, QEvent::MouseButtonRelease, last, Qt::NoButton, Qt::LeftButton);
    Pump(10);
    if (sent < moveCount) {
        std::cout << "RT_BENCH move-capped sent=" << sent
                  << " wall_ms=" << dragClock.elapsed() << std::endl;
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

// 选择与视线接近垂直的面：面手柄只能沿法线移动，正对相机的面在屏幕上无法拖动。
std::vector<std::array<double, 3>> GetDraggableFaceCenters(vtkRenderer* renderer,
    const std::array<double, 3>& center, const std::array<double, 3>& half)
{
    std::vector<std::array<double, 3>> faces;
    for (int axis = 0; axis < 3; ++axis) {
        for (int sign : {1, -1}) {
            auto face = center;
            face[axis] += static_cast<double>(sign) * half[axis];
            faces.push_back(face);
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
    std::vector<std::array<double, 3>> kept;
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(view[axis]) > 0.7) continue;
        for (int sign : {1, -1}) {
            auto face = center;
            face[axis] += static_cast<double>(sign) * half[axis];
            kept.push_back(face);
        }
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
    bool isFailed = false;

    void Note(const QString& text)
    {
        lines << text;
        QFile file(dir.filePath("bench.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file);
            stream.setCodec("UTF-8");
            stream << lines.join('\n') << '\n';
        }
        std::cout << "BENCH " << text.toStdString() << std::endl;
    }

    void Screenshot(const QString& name)
    {
        QCoreApplication::processEvents();
        const auto path = dir.filePath(name + ".png");
        const bool isSaved = window.grab().save(path);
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
    bool isVertical = false;
};

// 依次尝试若干候选命中点，直到一次拖动确实改变了业务几何。
bool RunDragWithCandidates(BenchContext& context, const QString& scenario,
    const std::vector<DragCandidate>& candidates, const std::function<bool()>& hasChanged)
{
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& start = candidates[index];
        LogBench(scenario, "drag-begin", QString("candidate=%1 x=%2 y=%3 vertical=%4")
            .arg(index).arg(start.point.x()).arg(start.point.y())
            .arg(start.isVertical ? 1 : 0));
        context.Screenshot(scenario + "-before");
        DragOnce(context.view, start.point, context.moveCount, 26, start.isVertical);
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

    auto* preview = context.window.findChild<QPushButton*>("crop-preview");
    if (!preview || !preview->isEnabled()) {
        context.Note(QString("PREVIEW CLICK SKIP shape=%1 enabled=%2")
            .arg(shape).arg(preview && preview->isEnabled() ? 1 : 0));
        return;
    }
    const QString scenario = "preview-" + shape.toLower();
    LogBench(scenario, "begin");
    QElapsedTimer clock;
    clock.start();
    preview->click();
    const bool isReady = WaitUntil([&context] {
        auto* build = context.window.findChild<QPushButton*>("crop-build");
        return build && build->isEnabled();
    }, 600000);
    const qint64 elapsedMs = clock.elapsed();
    LogBench(scenario, "end", QString("preview_ms=%1 ready=%2").arg(elapsedMs).arg(isReady ? 1 : 0));
    context.Note(QString("PREVIEW %1 ms=%2 ready=%3").arg(shape).arg(elapsedMs).arg(isReady ? 1 : 0));
    context.WaitIdle(120000);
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

    auto cropFeature = std::dynamic_pointer_cast<CropHostFeature>(
        context.window.GetTestFeature("crop"));
    const auto headBefore = cropFeature ? cropFeature->GetHistory().appliedHead : 0;
    const auto revisionBefore = cropFeature ? cropFeature->GetHistory().stateRevision : 0;

    // 候选命中点：盒取与视线垂直的面（面手柄只能沿法线动），曲线取中心手柄。
    std::vector<std::array<double, 3>> worldCandidates;
    std::vector<bool> verticalFlags;
    if (shape == "Box") {
        for (const auto& face : GetDraggableFaceCenters(context.renderer, center, half)) {
            worldCandidates.push_back(face);
            const auto faceDisplay = ProjectWorld(context.renderer, face);
            const auto centerDisplay = ProjectWorld(context.renderer, center);
            bool isVertical = false;
            if (faceDisplay && centerDisplay) {
                isVertical = std::abs(faceDisplay->x() - centerDisplay->x())
                    < std::abs(faceDisplay->y() - centerDisplay->y());
            }
            verticalFlags.push_back(isVertical);
        }
    }
    else {
        worldCandidates.push_back(center);
        verticalFlags.push_back(false);
        for (int axis = 0; axis < 3; ++axis) {
            auto offset = center;
            offset[axis] += half[axis] * 0.25;
            worldCandidates.push_back(offset);
            verticalFlags.push_back(axis == 1);
        }
    }
    std::vector<DragCandidate> candidates;
    for (std::size_t index = 0; index < worldCandidates.size(); ++index) {
        const auto display = ProjectWorld(context.renderer, worldCandidates[index]);
        if (!display) continue;
        const QPoint point = ToWidgetPoint(context.view, *display);
        candidates.push_back({point, verticalFlags[index]});
        candidates.push_back({point, !verticalFlags[index]});
        candidates.push_back({point + QPoint(18, 0), verticalFlags[index]});
        candidates.push_back({point + QPoint(0, 18), verticalFlags[index]});
    }
    const auto scenario = "crop-" + shape.toLower();
    const auto hasChanged = [cropFeature, headBefore, revisionBefore] {
        if (!cropFeature) return false;
        const auto history = cropFeature->GetHistory();
        return history.appliedHead != headBefore || history.stateRevision != revisionBefore;
    };
    if (!RunDragWithCandidates(context, scenario, candidates, hasChanged)) {
        context.Note(QString("CROP DRAG MISSED shape=%1").arg(shape));
        context.isFailed = true;
    }
    context.Note(QString("CROP DONE shape=%1 appliedHead=%2")
        .arg(shape).arg(cropFeature ? static_cast<qulonglong>(cropFeature->GetHistory().appliedHead) : 0));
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
    const auto stateBefore = roiFeature ? roiFeature->GetState() : RoiEditingState{};

    std::vector<DragCandidate> candidates;
    for (const auto& face : GetDraggableFaceCenters(context.renderer, center,
            {size[0] * 0.5, size[1] * 0.5, size[2] * 0.5})) {
        const auto faceDisplay = ProjectWorld(context.renderer, face);
        const auto centerDisplay = ProjectWorld(context.renderer, center);
        if (!faceDisplay) continue;
        bool isVertical = false;
        if (centerDisplay) {
            isVertical = std::abs(faceDisplay->x() - centerDisplay->x())
                < std::abs(faceDisplay->y() - centerDisplay->y());
        }
        const QPoint point = ToWidgetPoint(context.view, *faceDisplay);
        candidates.push_back({point, isVertical});
        candidates.push_back({point, !isVertical});
        candidates.push_back({point + QPoint(20, 0), isVertical});
        candidates.push_back({point + QPoint(0, 20), isVertical});
    }
    const auto hasChanged = [roiFeature, stateBefore] {
        if (!roiFeature) return false;
        const auto state = roiFeature->GetState();
        if (!state.tool || !stateBefore.tool) return false;
        return state.tool->localToSource != stateBefore.tool->localToSource;
    };
    if (!RunDragWithCandidates(context, "roi-box", candidates, hasChanged)) {
        context.Note("ROI DRAG MISSED shape=Box");
        context.isFailed = true;
    }
    context.Note("ROI DONE shape=Box");
}

// ROI Sphere/Cylinder 在现有产品中没有可拖控件；用连续参数更新近似拖动帧率。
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

void RunRenderBench(TestWindow& window, const QString& outputDir, int moveCount)
{
    BenchContext context{window, FindViewWidget(window), nullptr, QDir(outputDir), {}, moveCount, false};
    QDir().mkpath(outputDir);
    if (!context.view) {
        std::cerr << "RT_BENCH failed: primary3D view not found" << std::endl;
        return;
    }
    context.renderer = GetPrimaryRenderer(context.view);
    if (!context.renderer) {
        std::cerr << "RT_BENCH failed: primary3D renderer not found" << std::endl;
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
}
