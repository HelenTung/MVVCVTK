// 测试用途：场景设备模型实现；运行时销毁时摘灯并清理条目，避免悬空 runtime/renderer。
#include "SceneDeviceModel.h"
#include "App/SessionRuntime.h"
#include <utility>

namespace Manual {
namespace {
QVector<SceneDeviceModel*>& ModelRegistry()
{
    static QVector<SceneDeviceModel*> models;
    return models;
}

CameraBookmark MakeCamera(const QString& id, const QString& name, bool isDefault)
{
    CameraBookmark bookmark;
    bookmark.id = id;
    bookmark.name = name;
    bookmark.isDefault = isDefault;
    return bookmark;
}

SceneLightEntry MakeLight(const QString& id, const QString& name, SceneLightKind kind,
    double intensity, const QColor& color, double azimuth, double elevation, bool isDefault)
{
    SceneLightEntry entry;
    entry.id = id;
    entry.name = name;
    entry.kind = kind;
    entry.intensity = intensity;
    entry.color = color;
    entry.azimuthDeg = azimuth;
    entry.elevationDeg = elevation;
    entry.isDefault = isDefault;
    entry.isRigPreset = true;
    return entry;
}
}

SceneDeviceModel::SceneDeviceModel()
{
    ModelRegistry().append(this);
}

SceneDeviceModel::~SceneDeviceModel()
{
    ModelRegistry().removeOne(this);
    // 正常关闭路径已由 RemoveRuntime 清空；此处只兜底重绑/销毁期残留。
    for (auto& state : m_states) {
        if (!state) continue;
        for (auto& entry : state->lights)
            for (auto& binding : entry.bindings) DetachSceneLightBinding(binding);
        for (auto it = state->renderers.cbegin(); it != state->renderers.cend(); ++it) {
            auto* renderer = it.value().GetPointer();
            if (!renderer) continue;
            const auto original = state->ambientOriginal.constFind(it.key());
            if (original != state->ambientOriginal.cend())
                renderer->SetAmbient((*original)[0], (*original)[1], (*original)[2]);
        }
        state->cameras.clear();
        state->lights.clear();
    }
    m_states.clear();
}

SceneDeviceModel* SceneDeviceModel::Active()
{
    const auto& models = ModelRegistry();
    return models.isEmpty() ? nullptr : models.last();
}

void SceneDeviceModel::SetRuntimeRemovedHandler(std::function<void(SessionRuntime*)> handler)
{
    m_onRuntimeRemoved = std::move(handler);
}

void SceneDeviceModel::RemoveRuntime(SessionRuntime* runtime)
{
    if (!runtime) return;
    const auto it = m_states.find(runtime);
    if (it == m_states.end()) return;
    // 先通知控制器/弹窗松开运行时指针，再销毁状态本身。
    if (m_onRuntimeRemoved) m_onRuntimeRemoved(runtime);
    const auto state = it.value();
    m_states.erase(it);
    if (!state) return;
    for (auto& entry : state->lights)
        for (auto& binding : entry.bindings) DetachSceneLightBinding(binding);
    for (auto view = state->renderers.cbegin(); view != state->renderers.cend(); ++view) {
        auto* renderer = view.value().GetPointer();
        if (!renderer) continue;
        const auto original = state->ambientOriginal.constFind(view.key());
        if (original != state->ambientOriginal.cend())
            renderer->SetAmbient((*original)[0], (*original)[1], (*original)[2]);
    }
    state->lights.clear();
    state->cameras.clear();
    state->selectedCameraId.clear();
    state->selectedLightId.clear();
    state->renderers.clear();
    state->presentationRevisions.clear();
    state->ambientOriginal.clear();
    state->defaultsCreated = false;
    state->defaultCameraCaptured = false;
    TouchRevision();
}

void SceneDeviceModel::EnsureDefaults(SessionRuntime* runtime)
{
    if (!runtime) return;
    auto state = FindState(runtime);
    if (!state || state->defaultsCreated) return;
    state->defaultsCreated = true;
    if (state->cameras.isEmpty()) {
        state->cameras.append(MakeCamera(QStringLiteral("camera:default"),
            QStringLiteral("默认相机"), true));
    }
    if (state->selectedCameraId.isEmpty())
        state->selectedCameraId = state->cameras.first().id;
    if (state->lights.isEmpty()) {
        // 受保护默认头灯 + 内建三点暗房灯组；用户灯之后追加，都可单独删除（头灯除外）。
        auto head = MakeLight(QStringLiteral("light:head"), QStringLiteral("默认头灯"),
            SceneLightKind::CameraHeadlight, 0.55, QColor(255, 255, 255), 0.0, 0.0, true);
        state->lights.append(head);
        state->lights.append(MakeLight(QStringLiteral("light:key"), QStringLiteral("主灯"),
            SceneLightKind::SceneDirectional, 0.30, QColor(255, 244, 230), 45.0, 35.0, false));
        state->lights.append(MakeLight(QStringLiteral("light:fill"), QStringLiteral("补光"),
            SceneLightKind::SceneDirectional, 0.12, QColor(198, 214, 255), 180.0, 15.0, false));
        state->lights.append(MakeLight(QStringLiteral("light:rim"), QStringLiteral("轮廓光"),
            SceneLightKind::SceneDirectional, 0.15, QColor(255, 255, 255), 270.0, 60.0, false));
    }
    if (state->selectedLightId.isEmpty())
        state->selectedLightId = QStringLiteral("light:key");
    TouchRevision();
}

SceneDeviceRuntimeState* SceneDeviceModel::GetState(SessionRuntime* runtime)
{
    if (!runtime) return nullptr;
    auto it = m_states.find(runtime);
    if (it == m_states.end()) {
        it = m_states.insert(runtime, std::make_shared<SceneDeviceRuntimeState>());
    }
    EnsureDefaults(runtime);
    return it.value().get();
}

SceneDeviceRuntimeState* SceneDeviceModel::FindState(SessionRuntime* runtime)
{
    if (!runtime) return nullptr;
    const auto it = m_states.find(runtime);
    return it == m_states.end() ? nullptr : it.value().get();
}

const SceneDeviceRuntimeState* SceneDeviceModel::FindState(SessionRuntime* runtime) const
{
    if (!runtime) return nullptr;
    const auto it = m_states.find(runtime);
    return it == m_states.end() ? nullptr : it.value().get();
}

QVector<CameraBookmark>& SceneDeviceModel::GetCameras(SessionRuntime* runtime)
{
    static QVector<CameraBookmark> empty;
    auto* state = GetState(runtime);
    return state ? state->cameras : empty;
}

QVector<SceneLightEntry>& SceneDeviceModel::GetLights(SessionRuntime* runtime)
{
    static QVector<SceneLightEntry> empty;
    auto* state = GetState(runtime);
    return state ? state->lights : empty;
}

CameraBookmark* SceneDeviceModel::FindCamera(SessionRuntime* runtime, const QString& id)
{
    auto* state = FindState(runtime);
    if (!state) return nullptr;
    for (auto& bookmark : state->cameras)
        if (bookmark.id == id) return &bookmark;
    return nullptr;
}

const CameraBookmark* SceneDeviceModel::FindCamera(SessionRuntime* runtime, const QString& id) const
{
    const auto* state = FindState(runtime);
    if (!state) return nullptr;
    for (const auto& bookmark : state->cameras)
        if (bookmark.id == id) return &bookmark;
    return nullptr;
}

SceneLightEntry* SceneDeviceModel::FindLight(SessionRuntime* runtime, const QString& id)
{
    auto* state = FindState(runtime);
    if (!state) return nullptr;
    for (auto& entry : state->lights)
        if (entry.id == id) return &entry;
    return nullptr;
}

const SceneLightEntry* SceneDeviceModel::FindLight(SessionRuntime* runtime, const QString& id) const
{
    const auto* state = FindState(runtime);
    if (!state) return nullptr;
    for (const auto& entry : state->lights)
        if (entry.id == id) return &entry;
    return nullptr;
}

void DetachSceneLightBinding(SceneLightBinding& binding)
{
    auto* renderer = binding.renderer.GetPointer();
    auto* light = binding.light.GetPointer();
    if (renderer && light) {
        if (binding.owned) {
            renderer->RemoveLight(light);
        } else {
            // 借用的是宿主自动灯：只恢复参数，不删除宿主对象。
            light->SetIntensity(binding.originalIntensity);
            light->SetDiffuseColor(binding.originalDiffuse[0], binding.originalDiffuse[1],
                binding.originalDiffuse[2]);
            light->SetSpecularColor(binding.originalSpecular[0], binding.originalSpecular[1],
                binding.originalSpecular[2]);
            light->SetSwitch(binding.originalSwitch ? 1 : 0);
            if (binding.originalType == VTK_LIGHT_TYPE_HEADLIGHT)
                light->SetLightTypeToHeadlight();
            else if (binding.originalType == VTK_LIGHT_TYPE_CAMERA_LIGHT)
                light->SetLightTypeToCameraLight();
            else
                light->SetLightTypeToSceneLight();
        }
        if (binding.autoLightTouched)
            renderer->SetAutomaticLightCreation(binding.autoLightOriginal ? 1 : 0);
    }
    binding = SceneLightBinding{};
}
}
