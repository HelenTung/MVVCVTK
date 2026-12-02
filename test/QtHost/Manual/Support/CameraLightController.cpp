// 测试用途：Stage-15.4 多机位/多灯真实 VTK 控制器实现。
#include "CameraLightController.h"
#include "VgmaxDialog.h"
#include <QUuid>
#include <QtGlobal>
#include <vtkCamera.h>
#include <vtkLight.h>
#include <vtkLightCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace Manual {
namespace {
constexpr double kPi = 3.14159265358979323846;
const QString kPrimaryView = QStringLiteral("primary-3d");

void SetVector(double target[3], double x, double y, double z)
{
    target[0] = x;
    target[1] = y;
    target[2] = z;
}

bool Normalize(double value[3])
{
    const double length = std::sqrt(value[0] * value[0] + value[1] * value[1]
        + value[2] * value[2]);
    if (!(length > 1e-12) || !std::isfinite(length)) return false;
    value[0] /= length;
    value[1] /= length;
    value[2] /= length;
    return true;
}

vtkLight* FirstRendererLight(vtkRenderer* renderer)
{
    auto* lights = renderer ? renderer->GetLights() : nullptr;
    if (!lights || lights->GetNumberOfItems() <= 0) return nullptr;
    lights->InitTraversal();
    return lights->GetNextItem();
}

void CaptureBorrowed(SceneLightBinding& binding, vtkLight* light)
{
    if (!light) return;
    binding.originalIntensity = light->GetIntensity();
    binding.originalSwitch = light->GetSwitch() != 0;
    binding.originalType = light->GetLightType();
    const double* diffuse = light->GetDiffuseColor();
    const double* specular = light->GetSpecularColor();
    for (int channel = 0; channel < 3; ++channel) {
        binding.originalDiffuse[channel] = diffuse ? diffuse[channel] : 1.0;
        binding.originalSpecular[channel] = specular ? specular[channel] : 1.0;
    }
}

bool SamePoint(const double lhs[3], const std::array<double, 3>& rhs)
{
    for (int axis = 0; axis < 3; ++axis)
        if (std::abs(lhs[axis] - rhs[axis]) > 1e-6) return false;
    return true;
}

double SafeValue(double value, double fallback)
{
    return std::isfinite(value) ? value : fallback;
}
}

void CameraLightController::MarkChanged()
{
    if (m_model) m_model->TouchRevision();
}

QStringList CameraLightController::AllViewIds()
{
    return {QStringLiteral("primary-3d"), QStringLiteral("slice-top-down"),
        QStringLiteral("slice-front-back"), QStringLiteral("slice-left-right")};
}

CameraLightController::~CameraLightController() = default;

void CameraLightController::SetModel(SceneDeviceModel* model)
{
    m_model = model;
}

void CameraLightController::SetRuntimeResolver(std::function<SessionRuntime*()> resolver)
{
    m_runtimeResolver = std::move(resolver);
}

void CameraLightController::SetRendererResolver(
    std::function<vtkRenderer*(const QString&)> resolver)
{
    m_rendererResolver = std::move(resolver);
}

void CameraLightController::SetPresentationRevisionResolver(
    std::function<quint64(const QString&)> resolver)
{
    m_revisionResolver = std::move(resolver);
}

void CameraLightController::ForgetRuntime(SessionRuntime* runtime)
{
    if (!runtime) return;
    m_forgottenRuntime = runtime;
    if (m_runtime == runtime) {
        m_runtime = nullptr;
        m_stopped = true;
        m_replayState = ReplayState::NoRenderer;
        m_lastPrimaryRenderer = nullptr;
        m_zoomBaseValid = false;
    }
}

SceneDeviceRuntimeState* CameraLightController::State() const
{
    if (!m_model || !m_runtime) return nullptr;
    return m_model->FindState(m_runtime);
}

bool CameraLightController::Poll()
{
    if (!m_model) return false;
    SessionRuntime* runtime = m_runtimeResolver ? m_runtimeResolver() : nullptr;
    // 运行时已销毁且解析器仍返回同一地址（关闭期 m_activeRuntime 未清）：拒绝解引用。
    if (runtime && runtime == m_forgottenRuntime) {
        m_runtime = nullptr;
        m_replayState = ReplayState::NoRenderer;
        return false;
    }
    if (runtime != m_forgottenRuntime) {
        m_forgottenRuntime = nullptr;
        m_stopped = false;
    }
    if (m_stopped) {
        m_replayState = ReplayState::NoRenderer;
        return false;
    }
    const bool runtimeChanged = runtime != m_runtime;
    if (runtimeChanged) {
        // 旧运行时的灯留在其自身 renderer 上；切回时沿用，销毁时由模型摘除。
        m_runtime = runtime;
        m_replayState = ReplayState::NoRenderer;
        m_lastPrimaryRenderer = nullptr;
        m_zoomBaseValid = false;
        m_zoomFactor = 1.0;
    }
    if (!m_runtime) {
        m_replayState = ReplayState::NoRenderer;
        return runtimeChanged;
    }
    auto* state = m_model->GetState(m_runtime);
    if (!state) return runtimeChanged;
    AttachTargetViews();
    // 首次 attach：默认机位记录当时相机，供用户一键回到初始视角。
    if (!state->defaultCameraCaptured && Renderer(kPrimaryView)) {
        for (auto& bookmark : state->cameras) {
            if (!bookmark.isDefault) continue;
            bookmark.pose = CapturePose();
            break;
        }
        state->defaultCameraCaptured = true;
    }
    UpdateCameraReplay(*state);
    return runtimeChanged;
}

void CameraLightController::EnsureRuntime()
{
    Poll();
}

vtkRenderer* CameraLightController::Renderer(const QString& viewId) const
{
    return m_rendererResolver ? m_rendererResolver(viewId) : nullptr;
}

QStringList CameraLightController::TargetViews() const
{
    const auto* state = State();
    if (state && state->applyToAllViews) return AllViewIds();
    return {kPrimaryView};
}

bool CameraLightController::ApplyToAllViews() const
{
    const auto* state = State();
    return state && state->applyToAllViews;
}

void CameraLightController::SetApplyToAllViews(bool all)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return;
    if (state->applyToAllViews == all) return;
    state->applyToAllViews = all;
    AttachTargetViews();
    RenderAll();
    MarkChanged();
}

void CameraLightController::AttachTargetViews()
{
    auto* state = State();
    if (!state) return;
    const QStringList targets = TargetViews();
    for (const auto& viewId : targets) {
        vtkRenderer* renderer = Renderer(viewId);
        const auto it = state->renderers.find(viewId);
        vtkRenderer* current = it == state->renderers.end() ? nullptr : it.value().GetPointer();
        if (current == renderer && renderer) continue;
        if (it != state->renderers.end()) DetachView(viewId);
        if (renderer) AttachView(viewId, renderer);
    }
    const QStringList bound = state->renderers.keys();
    for (const auto& viewId : bound)
        if (!targets.contains(viewId)) DetachView(viewId);
}

void CameraLightController::AttachView(const QString& viewId, vtkRenderer* renderer)
{
    auto* state = State();
    if (!state || !renderer) return;
    state->renderers.insert(viewId, renderer);
    if (!state->ambientOriginal.contains(viewId)) {
        const double* ambient = renderer->GetAmbient();
        if (ambient) {
            state->ambientOriginal.insert(viewId,
                std::array<double, 3>{ambient[0], ambient[1], ambient[2]});
            // 首次接管不改变宿主环境光：模型色从当前 renderer 值起步。
            if (!state->ambientInitialized) {
                state->ambientColor = QColor::fromRgbF(qBound(0.0, ambient[0], 1.0),
                    qBound(0.0, ambient[1], 1.0), qBound(0.0, ambient[2], 1.0));
                state->ambientIntensity = 1.0;
                state->ambientInitialized = true;
            }
        } else {
            state->ambientOriginal.insert(viewId, std::array<double, 3>{1.0, 1.0, 1.0});
        }
    }
    // 默认头灯先绑定，保证借用的是 renderer 原有自动灯而不是后加的场景灯。
    for (auto& entry : state->lights)
        if (entry.isDefault) BindEntry(entry, viewId, renderer);
    for (auto& entry : state->lights)
        if (!entry.isDefault) BindEntry(entry, viewId, renderer);
    ApplyAmbient(*state, viewId, renderer);
    state->presentationRevisions.insert(viewId,
        m_revisionResolver ? m_revisionResolver(viewId) : 0);
    RenderRegion(renderer);
}

void CameraLightController::DetachView(const QString& viewId)
{
    auto* state = State();
    if (!state) return;
    for (auto& entry : state->lights) {
        const auto it = entry.bindings.find(viewId);
        if (it == entry.bindings.end()) continue;
        DetachSceneLightBinding(*it);
        entry.bindings.erase(it);
    }
    const auto renderer = state->renderers.take(viewId);
    const auto original = state->ambientOriginal.constFind(viewId);
    if (renderer && original != state->ambientOriginal.cend()) {
        renderer->SetAmbient((*original)[0], (*original)[1], (*original)[2]);
        RenderRegion(renderer);
    }
    state->ambientOriginal.remove(viewId);
    state->presentationRevisions.remove(viewId);
}

void CameraLightController::BindEntry(SceneLightEntry& entry, const QString& viewId,
    vtkRenderer* renderer)
{
    if (!renderer) return;
    auto existing = entry.bindings.find(viewId);
    if (existing != entry.bindings.end()) {
        if (existing->renderer.GetPointer() == renderer) {
            ApplyEntry(entry, viewId);
            return;
        }
        DetachSceneLightBinding(*existing);
        entry.bindings.erase(existing);
    }
    SceneLightBinding binding;
    binding.renderer = renderer;
    if (entry.isDefault && entry.kind == SceneLightKind::CameraHeadlight) {
        if (vtkLight* borrowed = FirstRendererLight(renderer)) {
            binding.light = borrowed;
            binding.owned = false;
            CaptureBorrowed(binding, borrowed);
        } else {
            auto light = vtkSmartPointer<vtkLight>::New();
            light->SetLightTypeToHeadlight();
            renderer->AddLight(light);
            binding.light = light;
            binding.owned = true;
        }
        binding.autoLightTouched = true;
        binding.autoLightOriginal = renderer->GetAutomaticLightCreation() != 0;
        renderer->SetAutomaticLightCreation(entry.isEnabled ? 1 : 0);
    } else {
        // 每个 renderer 独立实例；用户新增的随相机头灯也不与别的 renderer 共享。
        auto light = vtkSmartPointer<vtkLight>::New();
        light->SetLightTypeToSceneLight();
        light->SetPositional(false);
        renderer->AddLight(light);
        binding.light = light;
        binding.owned = true;
    }
    entry.bindings.insert(viewId, binding);
    ApplyEntry(entry, viewId);
}

void CameraLightController::ApplyEntry(const SceneLightEntry& entry, const QString& viewId)
{
    auto it = entry.bindings.find(viewId);
    if (it == entry.bindings.end()) return;
    vtkLight* light = it->light.GetPointer();
    if (!light) return;
    switch (entry.kind) {
    case SceneLightKind::SceneDirectional:
        light->SetLightTypeToSceneLight();
        light->SetPositional(false);
        break;
    case SceneLightKind::CameraHeadlight:
        light->SetLightTypeToHeadlight();
        break;
    case SceneLightKind::SpatialPoint:
        light->SetLightTypeToSceneLight();
        light->SetPositional(true);
        light->SetConeAngle(180.0);
        break;
    }
    const QColor color = VgmaxDialog::AuditColor(entry.color);
    light->SetColor(color.redF(), color.greenF(), color.blueF());
    light->SetIntensity(qBound(0.0, entry.intensity, 2.0));
    light->SetSwitch(entry.isEnabled ? 1 : 0);
    if (entry.isDefault)
        it->renderer->SetAutomaticLightCreation(entry.isEnabled ? 1 : 0);
    if (entry.kind == SceneLightKind::CameraHeadlight) return;
    double center[3] = {0.0, 0.0, 0.0};
    const double radius = SceneCenter(it->renderer, center);
    const double distance = std::max(radius * 3.0 * std::max(entry.distanceFactor, 0.05), 1.0);
    const double azimuth = entry.azimuthDeg * kPi / 180.0;
    const double elevation = qBound(-89.0, entry.elevationDeg, 89.0) * kPi / 180.0;
    const double cosElevation = std::cos(elevation);
    light->SetPosition(center[0] + cosElevation * std::cos(azimuth) * distance,
        center[1] + cosElevation * std::sin(azimuth) * distance,
        center[2] + std::sin(elevation) * distance);
    light->SetFocalPoint(center);
}

void CameraLightController::ApplyEntryAcrossViews(const SceneLightEntry& entry)
{
    const QStringList views = entry.bindings.keys();
    for (const auto& viewId : views) ApplyEntry(entry, viewId);
}

void CameraLightController::ApplyAmbient(SceneDeviceRuntimeState& state, const QString& viewId,
    vtkRenderer* renderer)
{
    Q_UNUSED(viewId);
    if (!renderer) return;
    const QColor color = VgmaxDialog::AuditColor(state.ambientColor);
    const double intensity = qBound(0.0, state.ambientIntensity, 1.0);
    renderer->SetAmbient(color.redF() * intensity, color.greenF() * intensity,
        color.blueF() * intensity);
}

double CameraLightController::SceneCenter(vtkRenderer* renderer, double center[3]) const
{
    SetVector(center, 0.0, 0.0, 0.0);
    double radius = 1.0;
    if (!renderer) return radius;
    double bounds[6];
    renderer->ComputeVisiblePropBounds(bounds);
    if (bounds[0] <= bounds[1] && bounds[2] <= bounds[3] && bounds[4] <= bounds[5]) {
        for (int axis = 0; axis < 3; ++axis)
            center[axis] = (bounds[axis * 2] + bounds[axis * 2 + 1]) * 0.5;
        const double dx = bounds[1] - bounds[0];
        const double dy = bounds[3] - bounds[2];
        const double dz = bounds[5] - bounds[4];
        radius = 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz);
    } else if (auto* camera = renderer->GetActiveCamera()) {
        double focal[3] = {0.0, 0.0, 0.0};
        camera->GetFocalPoint(focal);
        for (int axis = 0; axis < 3; ++axis) center[axis] = focal[axis];
        radius = camera->GetDistance();
    }
    if (!(radius > 1e-9) || !std::isfinite(radius)) radius = 1.0;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(center[axis])) center[axis] = 0.0;
    return radius;
}

void CameraLightController::RenderRegion(vtkRenderer* renderer)
{
    if (!renderer) return;
    if (auto* window = renderer->GetRenderWindow()) window->Render();
}

void CameraLightController::RenderAll()
{
    auto* state = State();
    if (!state) return;
    for (auto it = state->renderers.cbegin(); it != state->renderers.cend(); ++it)
        RenderRegion(it.value().GetPointer());
}

void CameraLightController::Render()
{
    RenderAll();
}

// ---------------- 相机 ----------------

bool CameraLightController::IsParallelProjection() const
{
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    return camera && camera->GetParallelProjection() != 0;
}

void CameraLightController::SetParallelProjection(bool parallel)
{
    EnsureRuntime();
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    camera->SetParallelProjection(parallel ? 1 : 0);
    if (parallel) {
        double center[3] = {0.0, 0.0, 0.0};
        camera->SetParallelScale(SceneCenter(renderer, center));
    }
    renderer->ResetCameraClippingRange();
    ResetZoomBase();
    m_zoomFactor = 1.0;
    RenderRegion(renderer);
}

void CameraLightController::SetViewAngle(double degrees)
{
    EnsureRuntime();
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    camera->SetViewAngle(qBound(1.0, SafeValue(degrees, 30.0), 179.0));
    RenderRegion(renderer);
}

double CameraLightController::ViewAngle() const
{
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    return camera ? camera->GetViewAngle() : 30.0;
}

void CameraLightController::ResetZoomBase()
{
    m_zoomBaseValid = false;
    m_zoomBaseDistance = 1.0;
    m_zoomBaseParallelScale = 1.0;
}

void CameraLightController::SetZoomFactor(double factor)
{
    EnsureRuntime();
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    const double target = qBound(0.05, SafeValue(factor, 1.0), 20.0);
    if (!m_zoomBaseValid) {
        m_zoomBaseDistance = std::max(camera->GetDistance(), 1e-6);
        m_zoomBaseParallelScale = std::max(camera->GetParallelScale(), 1e-6);
        m_zoomBaseValid = true;
    }
    m_zoomFactor = target;
    if (camera->GetParallelProjection()) {
        camera->SetParallelScale(m_zoomBaseParallelScale / target);
    } else {
        double focal[3] = {0.0, 0.0, 0.0};
        double position[3] = {0.0, 0.0, 1.0};
        camera->GetFocalPoint(focal);
        camera->GetPosition(position);
        double direction[3] = {position[0] - focal[0], position[1] - focal[1],
            position[2] - focal[2]};
        if (!Normalize(direction)) return;
        const double distance = std::max(m_zoomBaseDistance / target, 1e-6);
        camera->SetPosition(focal[0] + direction[0] * distance,
            focal[1] + direction[1] * distance, focal[2] + direction[2] * distance);
    }
    renderer->ResetCameraClippingRange();
    RenderRegion(renderer);
}

void CameraLightController::ApplyStandardView(StandardView view)
{
    EnsureRuntime();
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    double center[3] = {0.0, 0.0, 0.0};
    const double radius = SceneCenter(renderer, center);
    const double distance = std::max(radius * 2.8, 1.0);
    double direction[3] = {0.0, -1.0, 0.0};
    double up[3] = {0.0, 0.0, 1.0};
    switch (view) {
    case ViewFront: SetVector(direction, 0.0, -1.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewBack: SetVector(direction, 0.0, 1.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewLeft: SetVector(direction, -1.0, 0.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewRight: SetVector(direction, 1.0, 0.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewTop: SetVector(direction, 0.0, 0.0, 1.0); SetVector(up, 0.0, 1.0, 0.0); break;
    case ViewBottom: SetVector(direction, 0.0, 0.0, -1.0); SetVector(up, 0.0, 1.0, 0.0); break;
    case ViewIsometric: SetVector(direction, 1.0, -1.0, 1.0); SetVector(up, 0.0, 0.0, 1.0); break;
    default: break;
    }
    Normalize(direction);
    camera->SetFocalPoint(center);
    camera->SetPosition(center[0] + direction[0] * distance,
        center[1] + direction[1] * distance, center[2] + direction[2] * distance);
    camera->SetViewUp(up);
    camera->OrthogonalizeViewUp();
    if (camera->GetParallelProjection()) camera->SetParallelScale(radius);
    renderer->ResetCameraClippingRange();
    ResetZoomBase();
    m_zoomFactor = 1.0;
    RenderRegion(renderer);
}

void CameraLightController::ResetCamera()
{
    EnsureRuntime();
    auto* renderer = Renderer(kPrimaryView);
    if (!renderer) return;
    renderer->ResetCamera();
    renderer->ResetCameraClippingRange();
    ResetZoomBase();
    m_zoomFactor = 1.0;
    if (auto* state = State()) {
        state->activeCameraId.clear();
        state->suppressReplay = true;
        state->hasAppliedPose = false;
        for (auto& bookmark : state->cameras) bookmark.isActive = false;
    }
    m_replayState = ReplayState::Attached;
    RenderRegion(renderer);
    MarkChanged();
}

void CameraLightController::SetCameraVectors(const double position[3],
    const double focalPoint[3], const double viewUp[3])
{
    EnsureRuntime();
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera || !position || !focalPoint || !viewUp) return;
    camera->SetPosition(position[0], position[1], position[2]);
    camera->SetFocalPoint(focalPoint[0], focalPoint[1], focalPoint[2]);
    camera->SetViewUp(viewUp[0], viewUp[1], viewUp[2]);
    renderer->ResetCameraClippingRange();
    ResetZoomBase();
    RenderRegion(renderer);
}

bool CameraLightController::GetCameraVectors(double position[3], double focalPoint[3],
    double viewUp[3]) const
{
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return false;
    if (position) camera->GetPosition(position);
    if (focalPoint) camera->GetFocalPoint(focalPoint);
    if (viewUp) camera->GetViewUp(viewUp);
    return true;
}

HostCameraState CameraLightController::CapturePose() const
{
    HostCameraState pose;
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return pose;
    double position[3] = {0.0, 0.0, 1.0};
    double focal[3] = {0.0, 0.0, 0.0};
    double up[3] = {0.0, 1.0, 0.0};
    double clipping[2] = {0.1, 1000.0};
    camera->GetPosition(position);
    camera->GetFocalPoint(focal);
    camera->GetViewUp(up);
    camera->GetClippingRange(clipping);
    pose.position = {position[0], position[1], position[2]};
    pose.focalPoint = {focal[0], focal[1], focal[2]};
    pose.viewUp = {up[0], up[1], up[2]};
    pose.clippingRange = {clipping[0], clipping[1]};
    pose.parallelScale = camera->GetParallelScale();
    pose.viewAngle = camera->GetViewAngle();
    pose.isParallel = camera->GetParallelProjection() != 0;
    return pose;
}

void CameraLightController::ApplyPose(const HostCameraState& pose)
{
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    camera->SetPosition(SafeValue(pose.position[0], 0.0), SafeValue(pose.position[1], 0.0),
        SafeValue(pose.position[2], 1.0));
    camera->SetFocalPoint(SafeValue(pose.focalPoint[0], 0.0),
        SafeValue(pose.focalPoint[1], 0.0), SafeValue(pose.focalPoint[2], 0.0));
    camera->SetViewUp(SafeValue(pose.viewUp[0], 0.0), SafeValue(pose.viewUp[1], 1.0),
        SafeValue(pose.viewUp[2], 0.0));
    camera->SetParallelProjection(pose.isParallel ? 1 : 0);
    camera->SetParallelScale(pose.parallelScale > 1e-9 ? pose.parallelScale : 1.0);
    camera->SetViewAngle(qBound(1.0, SafeValue(pose.viewAngle, 30.0), 179.0));
    // 不复用旧场景的裁剪范围：切换数据/模式后由当前 bounds 重新推导。
    renderer->ResetCameraClippingRange();
    ResetZoomBase();
    m_zoomFactor = 1.0;
    RenderRegion(renderer);
}

void CameraLightController::MarkActiveCamera(SceneDeviceRuntimeState& state,
    const QString& id, bool applied)
{
    state.activeCameraId = applied ? id : QString();
    for (auto& bookmark : state.cameras) bookmark.isActive = applied && bookmark.id == id;
    if (applied) state.suppressReplay = false;
}

void CameraLightController::ApplyBookmark(const QString& id)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return;
    for (auto& bookmark : state->cameras) {
        if (bookmark.id != id) continue;
        ApplyPose(bookmark.pose);
        MarkActiveCamera(*state, id, true);
        state->selectedCameraId = id;
        state->hasAppliedPose = true;
        state->lastAppliedPose = bookmark.pose;
        m_replayState = ReplayState::BookmarkActive;
        MarkChanged();
        return;
    }
}

bool CameraLightController::UpdateBookmark(const QString& id)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return false;
    auto* renderer = Renderer(kPrimaryView);
    if (!renderer || !renderer->GetActiveCamera()) return false;
    for (auto& bookmark : state->cameras) {
        if (bookmark.id != id) continue;
        bookmark.pose = CapturePose();
        MarkActiveCamera(*state, id, true);
        state->selectedCameraId = id;
        state->hasAppliedPose = true;
        state->lastAppliedPose = bookmark.pose;
        m_replayState = ReplayState::BookmarkActive;
        MarkChanged();
        return true;
    }
    return false;
}

QString CameraLightController::AddBookmark(const QString& name)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return {};
    int serial = 1;
    for (const auto& bookmark : state->cameras)
        if (!bookmark.isDefault) ++serial;
    const QString id = QStringLiteral("camera:")
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
    CameraBookmark bookmark;
    bookmark.id = id;
    bookmark.name = name.trimmed().isEmpty()
        ? QStringLiteral("相机 %1").arg(serial) : name.trimmed();
    bookmark.pose = CapturePose();
    state->cameras.append(bookmark);
    MarkChanged();
    ApplyBookmark(id);
    return id;
}

bool CameraLightController::RenameBookmark(const QString& id, const QString& name)
{
    auto* state = State();
    if (!state || name.trimmed().isEmpty()) return false;
    for (auto& bookmark : state->cameras) {
        if (bookmark.id != id) continue;
        bookmark.name = name.trimmed();
        MarkChanged();
        return true;
    }
    return false;
}

bool CameraLightController::DeleteBookmark(const QString& id)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return false;
    for (int index = 0; index < state->cameras.size(); ++index) {
        if (state->cameras.at(index).id != id) continue;
        if (state->cameras.at(index).isDefault) return false;
        state->cameras.removeAt(index);
        if (state->selectedCameraId == id)
            state->selectedCameraId = state->cameras.isEmpty()
                ? QString() : state->cameras.first().id;
        if (state->activeCameraId == id) {
            state->activeCameraId.clear();
            state->suppressReplay = false;
            state->hasAppliedPose = false;
            m_replayState = ReplayState::Attached;
        }
        MarkChanged();
        return true;
    }
    return false;
}

QString CameraLightController::ActiveCameraId() const
{
    const auto* state = State();
    return state ? state->activeCameraId : QString();
}

QString CameraLightController::SelectedCameraId() const
{
    const auto* state = State();
    return state ? state->selectedCameraId : QString();
}

void CameraLightController::SelectCamera(const QString& id)
{
    auto* state = State();
    if (state) state->selectedCameraId = id;
}

const QVector<CameraBookmark>* CameraLightController::Cameras() const
{
    const auto* state = State();
    return state ? &state->cameras : nullptr;
}

bool CameraLightController::CameraDiffersFromApplied(const SceneDeviceRuntimeState& state) const
{
    if (!state.hasAppliedPose) return true;
    auto* renderer = Renderer(kPrimaryView);
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return false;
    double position[3] = {0.0, 0.0, 0.0};
    double focal[3] = {0.0, 0.0, 0.0};
    double up[3] = {0.0, 0.0, 0.0};
    camera->GetPosition(position);
    camera->GetFocalPoint(focal);
    camera->GetViewUp(up);
    if (!SamePoint(position, state.lastAppliedPose.position)) return true;
    if (!SamePoint(focal, state.lastAppliedPose.focalPoint)) return true;
    if (!SamePoint(up, state.lastAppliedPose.viewUp)) return true;
    if (camera->GetParallelProjection() != (state.lastAppliedPose.isParallel ? 1 : 0))
        return true;
    if (std::abs(camera->GetParallelScale() - state.lastAppliedPose.parallelScale) > 1e-6)
        return true;
    if (std::abs(camera->GetViewAngle() - state.lastAppliedPose.viewAngle) > 1e-6)
        return true;
    return false;
}

void CameraLightController::UpdateCameraReplay(SceneDeviceRuntimeState& state)
{
    auto* renderer = Renderer(kPrimaryView);
    if (!renderer) {
        m_replayState = ReplayState::NoRenderer;
        return;
    }
    // AttachTargetViews 已把新 renderer 写回 state；这里用控制器侧上一帧指针判断换绑。
    const bool rendererChanged = m_lastPrimaryRenderer.GetPointer() != renderer;
    m_lastPrimaryRenderer = renderer;
    const quint64 revision = m_revisionResolver ? m_revisionResolver(kPrimaryView) : 0;
    const bool revisionChanged =
        state.presentationRevisions.value(kPrimaryView, 0) != revision;
    state.presentationRevisions.insert(kPrimaryView, revision);
    CameraBookmark* active = nullptr;
    for (auto& bookmark : state.cameras)
        if (!state.activeCameraId.isEmpty() && bookmark.id == state.activeCameraId) {
            active = &bookmark;
            break;
        }
    if (!active || state.suppressReplay) {
        m_replayState = ReplayState::Attached;
        return;
    }
    if (rendererChanged || revisionChanged) {
        // 模式/数据切换会重置相机；仅当相机确实偏离已应用机位时才回放，
        // 避免普通呈现变化覆盖用户当前视角。
        const bool reapply = rendererChanged || CameraDiffersFromApplied(state);
        if (reapply) {
            m_replayState = ReplayState::ReplayPending;
            ApplyPose(active->pose);
            state.hasAppliedPose = true;
            state.lastAppliedPose = active->pose;
        }
    }
    m_replayState = ReplayState::BookmarkActive;
}

// ---------------- 灯光 ----------------

const QVector<SceneLightEntry>* CameraLightController::Lights() const
{
    const auto* state = State();
    return state ? &state->lights : nullptr;
}

const SceneLightEntry* CameraLightController::FindLight(const QString& id) const
{
    const auto* state = State();
    if (!state) return nullptr;
    for (const auto& entry : state->lights)
        if (entry.id == id) return &entry;
    return nullptr;
}

QString CameraLightController::SelectedLightId() const
{
    const auto* state = State();
    return state ? state->selectedLightId : QString();
}

void CameraLightController::SelectLight(const QString& id)
{
    auto* state = State();
    if (state) state->selectedLightId = id;
}

void CameraLightController::EnsureLights()
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return;
    AttachTargetViews();
    RenderAll();
}

bool CameraLightController::IsLightEnabled(const QString& id) const
{
    const auto* entry = FindLight(id);
    return entry && entry->isEnabled;
}

void CameraLightController::SetLightEnabled(const QString& id, bool enabled)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return;
    for (auto& entry : state->lights) {
        if (entry.id != id) continue;
        entry.isEnabled = enabled;
        ApplyEntryAcrossViews(entry);
        RenderAll();
        MarkChanged();
        return;
    }
}

void CameraLightController::SetLightIntensity(const QString& id, double intensity)
{
    EnsureRuntime();
    auto* state = State();
    if (!state || !std::isfinite(intensity)) return;
    for (auto& entry : state->lights) {
        if (entry.id != id) continue;
        entry.intensity = qBound(0.0, intensity, 2.0);
        ApplyEntryAcrossViews(entry);
        RenderAll();
        MarkChanged();
        return;
    }
}

void CameraLightController::SetLightColor(const QString& id, const QColor& color)
{
    EnsureRuntime();
    auto* state = State();
    if (!state || !color.isValid()) return;
    for (auto& entry : state->lights) {
        if (entry.id != id) continue;
        entry.color = color;
        ApplyEntryAcrossViews(entry);
        RenderAll();
        MarkChanged();
        return;
    }
}

void CameraLightController::SetLightKind(const QString& id, SceneLightKind kind)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return;
    for (auto& entry : state->lights) {
        if (entry.id != id) continue;
        entry.kind = kind;
        ApplyEntryAcrossViews(entry);
        RenderAll();
        MarkChanged();
        return;
    }
}

void CameraLightController::SetLightDirection(const QString& id, double azimuthDeg,
    double elevationDeg)
{
    EnsureRuntime();
    auto* state = State();
    if (!state || !std::isfinite(azimuthDeg) || !std::isfinite(elevationDeg)) return;
    double azimuth = std::fmod(azimuthDeg, 360.0);
    if (azimuth < 0.0) azimuth += 360.0;
    const double elevation = qBound(-89.0, elevationDeg, 89.0);
    bool keyAdjusted = false;
    for (auto& entry : state->lights) {
        if (entry.id != id) continue;
        entry.azimuthDeg = azimuth;
        entry.elevationDeg = elevation;
        ApplyEntryAcrossViews(entry);
        keyAdjusted = entry.isRigPreset && entry.id == QStringLiteral("light:key");
        break;
    }
    if (!keyAdjusted) {
        RenderAll();
        return;
    }
    // 内建三点灯组保持相对方位：主灯转动时补光/轮廓光随动，语义与旧灯组一致。
    const auto moveLinked = [&](const QString& linkedId, double offsetDeg, double linkedElevation) {
        for (auto& entry : state->lights) {
            if (entry.id != linkedId || !entry.isRigPreset) continue;
            double linkedAzimuth = std::fmod(azimuth + offsetDeg, 360.0);
            if (linkedAzimuth < 0.0) linkedAzimuth += 360.0;
            entry.azimuthDeg = linkedAzimuth;
            entry.elevationDeg = linkedElevation;
            ApplyEntryAcrossViews(entry);
            return;
        }
    };
    moveLinked(QStringLiteral("light:fill"), 135.0, 15.0);
    moveLinked(QStringLiteral("light:rim"), 225.0, 60.0);
    RenderAll();
}

void CameraLightController::SetLightName(const QString& id, const QString& name)
{
    auto* state = State();
    if (!state || name.trimmed().isEmpty()) return;
    for (auto& entry : state->lights) {
        if (entry.id != id) continue;
        entry.name = name.trimmed();
        MarkChanged();
        return;
    }
}

QString CameraLightController::AddLight(const QString& name)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return {};
    int serial = 1;
    for (const auto& entry : state->lights)
        if (!entry.isDefault && !entry.isRigPreset) ++serial;
    SceneLightEntry entry;
    entry.id = QStringLiteral("light:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.name = name.trimmed().isEmpty()
        ? QStringLiteral("灯光 %1").arg(serial) : name.trimmed();
    entry.kind = SceneLightKind::SceneDirectional;
    entry.intensity = 0.3;
    entry.color = QColor(255, 255, 255);
    entry.azimuthDeg = 45.0;
    entry.elevationDeg = 35.0;
    state->lights.append(entry);
    state->selectedLightId = entry.id;
    auto& added = state->lights.last();
    const QStringList views = TargetViews();
    for (const auto& viewId : views) {
        const auto it = state->renderers.find(viewId);
        if (it != state->renderers.end()) BindEntry(added, viewId, it.value().GetPointer());
    }
    RenderAll();
    MarkChanged();
    return added.id;
}

bool CameraLightController::DeleteLight(const QString& id)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return false;
    for (int index = 0; index < state->lights.size(); ++index) {
        auto& entry = state->lights[index];
        if (entry.id != id) continue;
        if (entry.isDefault) return false;
        const QStringList views = entry.bindings.keys();
        for (const auto& viewId : views) {
            auto binding = entry.bindings.find(viewId);
            if (binding == entry.bindings.end()) continue;
            DetachSceneLightBinding(*binding);
            entry.bindings.erase(binding);
        }
        state->lights.removeAt(index);
        if (state->selectedLightId == id)
            state->selectedLightId = state->lights.isEmpty()
                ? QString() : state->lights.first().id;
        RenderAll();
        MarkChanged();
        return true;
    }
    return false;
}

void CameraLightController::ApplyPreset(const QString& preset)
{
    EnsureRuntime();
    auto* state = State();
    if (!state) return;
    // 只写当前灯列表参数；缺失的内建灯按需补回，不创建 Host 状态。
    const auto tuneById = [&](const QString& id, const QString& name, bool enabled,
                              double intensity, const QColor& color, double azimuth,
                              double elevation) {
        SceneLightEntry* entry = nullptr;
        for (auto& candidate : state->lights)
            if (candidate.id == id) {
                entry = &candidate;
                break;
            }
        if (!entry) {
            SceneLightEntry fresh;
            fresh.id = id;
            fresh.name = name;
            fresh.kind = SceneLightKind::SceneDirectional;
            fresh.isRigPreset = true;
            state->lights.append(fresh);
            entry = &state->lights.last();
        }
        entry->isEnabled = enabled;
        entry->intensity = intensity;
        entry->color = color;
        entry->azimuthDeg = azimuth;
        entry->elevationDeg = elevation;
        entry->kind = SceneLightKind::SceneDirectional;
        if (entry->bindings.isEmpty()) {
            // 预设补回被删除的内建灯时，同步补上与当前作用域 renderer 的绑定。
            const QStringList views = TargetViews();
            for (const auto& viewId : views) {
                const auto it = state->renderers.find(viewId);
                if (it != state->renderers.end())
                    BindEntry(*entry, viewId, it.value().GetPointer());
            }
        } else {
            const QStringList views = entry->bindings.keys();
            for (const auto& viewId : views) ApplyEntry(*entry, viewId);
        }
    };
    const auto setEnabledById = [&](const QString& id, bool enabled) {
        for (auto& entry : state->lights) {
            if (entry.id != id) continue;
            entry.isEnabled = enabled;
            ApplyEntryAcrossViews(entry);
            return;
        }
    };
    if (preset == QLatin1String("three-point")) {
        tuneById(QStringLiteral("light:key"), QStringLiteral("主灯"), true, 0.30,
            QColor(255, 244, 230), 45.0, 35.0);
        tuneById(QStringLiteral("light:fill"), QStringLiteral("补光"), true, 0.12,
            QColor(198, 214, 255), 180.0, 15.0);
        tuneById(QStringLiteral("light:rim"), QStringLiteral("轮廓光"), true, 0.15,
            QColor(255, 255, 255), 270.0, 60.0);
    } else if (preset == QLatin1String("top")) {
        tuneById(QStringLiteral("light:key"), QStringLiteral("主灯"), true, 0.45,
            QColor(255, 255, 255), 0.0, 89.0);
        setEnabledById(QStringLiteral("light:fill"), false);
        setEnabledById(QStringLiteral("light:rim"), false);
    } else if (preset == QLatin1String("soft")) {
        tuneById(QStringLiteral("light:key"), QStringLiteral("主灯"), true, 0.18,
            QColor(255, 236, 214), 45.0, 30.0);
        tuneById(QStringLiteral("light:fill"), QStringLiteral("补光"), true, 0.10,
            QColor(214, 226, 255), 215.0, 10.0);
        setEnabledById(QStringLiteral("light:rim"), false);
    }
    RenderAll();
    MarkChanged();
}

QColor CameraLightController::AmbientColor() const
{
    const auto* state = State();
    return state ? state->ambientColor : QColor(255, 255, 255);
}

double CameraLightController::AmbientIntensity() const
{
    const auto* state = State();
    return state ? state->ambientIntensity : 1.0;
}

void CameraLightController::SetAmbientColor(const QColor& color)
{
    EnsureRuntime();
    auto* state = State();
    if (!state || !color.isValid()) return;
    state->ambientColor = color;
    for (auto it = state->renderers.cbegin(); it != state->renderers.cend(); ++it)
        ApplyAmbient(*state, it.key(), it.value().GetPointer());
    RenderAll();
}

void CameraLightController::SetAmbientIntensity(double intensity)
{
    EnsureRuntime();
    auto* state = State();
    if (!state || !std::isfinite(intensity)) return;
    state->ambientIntensity = qBound(0.0, intensity, 1.0);
    for (auto it = state->renderers.cbegin(); it != state->renderers.cend(); ++it)
        ApplyAmbient(*state, it.key(), it.value().GetPointer());
    RenderAll();
}

void CameraLightController::DetachAllLights()
{
    auto* state = State();
    if (!state) return;
    for (auto& entry : state->lights) {
        const QStringList views = entry.bindings.keys();
        for (const auto& viewId : views) {
            auto binding = entry.bindings.find(viewId);
            if (binding == entry.bindings.end()) continue;
            DetachSceneLightBinding(*binding);
            entry.bindings.erase(binding);
        }
    }
    QVector<vtkSmartPointer<vtkRenderer>> renderers;
    for (auto it = state->renderers.cbegin(); it != state->renderers.cend(); ++it) {
        auto* renderer = it.value().GetPointer();
        if (!renderer) continue;
        const auto original = state->ambientOriginal.constFind(it.key());
        if (original != state->ambientOriginal.cend())
            renderer->SetAmbient((*original)[0], (*original)[1], (*original)[2]);
        renderers.append(it.value());
    }
    state->renderers.clear();
    state->presentationRevisions.clear();
    state->ambientOriginal.clear();
    for (auto& renderer : renderers) RenderRegion(renderer.GetPointer());
    m_lastPrimaryRenderer = nullptr;
    m_zoomBaseValid = false;
    m_zoomFactor = 1.0;
    m_replayState = ReplayState::Attached;
}

void CameraLightController::RestoreDefaultLights()
{
    DetachAllLights();
}
}
