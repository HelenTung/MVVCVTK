// 测试用途：Stage-15.4 场景设备前端模型（相机机位/灯光），按运行时隔离，不写 Host 状态。
#pragma once
#include "Host/Types/HostSessionTypes.h"
#include <QColor>
#include <QHash>
#include <QString>
#include <QVector>
#include <array>
#include <functional>
#include <memory>
#include <vtkLight.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>

namespace Manual {
class SessionRuntime;

struct CameraBookmark final {
    QString id;
    QString name;
    HostCameraState pose;
    bool isDefault = false;
    bool isActive = false;
};

enum class SceneLightKind {
    SceneDirectional,
    CameraHeadlight,
    SpatialPoint,
};

// 每盏灯在每个目标渲染器上各持有一份独立 vtkLight；绝不把同一实例挂到多个 renderer。
struct SceneLightBinding final {
    vtkSmartPointer<vtkRenderer> renderer;
    vtkSmartPointer<vtkLight> light;
    // true = 本控制器 AddLight 创建；false = 借用 renderer 原有自动灯（默认头灯）。
    bool owned = false;
    // 默认头灯关闭时临时关闭自动补灯；离开时恢复原值，避免“删不掉”的错觉。
    bool autoLightTouched = false;
    bool autoLightOriginal = true;
    double originalIntensity = 1.0;
    double originalDiffuse[3] = {1.0, 1.0, 1.0};
    double originalSpecular[3] = {1.0, 1.0, 1.0};
    bool originalSwitch = true;
    int originalType = VTK_LIGHT_TYPE_HEADLIGHT;
};

struct SceneLightEntry final {
    QString id;
    QString name;
    SceneLightKind kind = SceneLightKind::SceneDirectional;
    bool isEnabled = true;
    double intensity = 0.3;
    QColor color = QColor(255, 255, 255);
    double azimuthDeg = 45.0;
    double elevationDeg = 35.0;
    double distanceFactor = 1.0;
    bool isDefault = false;
    // 内建暗房灯组（主灯/补光/轮廓光）标记；用户新增灯为 false。
    bool isRigPreset = false;
    // key = viewId；同一灯在不同视图的 vtkLight 实例彼此独立。
    QHash<QString, SceneLightBinding> bindings;
};

struct SceneDeviceRuntimeState final {
    bool defaultsCreated = false;
    bool defaultCameraCaptured = false;
    QVector<CameraBookmark> cameras;
    QVector<SceneLightEntry> lights;
    QString selectedCameraId;
    // 最近一次由用户显式应用/更新的机位；复位后清空，回放不再覆盖。
    QString activeCameraId;
    QString selectedLightId;
    // 用户显式“复位”后置真，直到再次应用/更新/新增机位。
    bool suppressReplay = false;
    bool hasAppliedPose = false;
    HostCameraState lastAppliedPose;
    bool applyToAllViews = false;
    QHash<QString, vtkSmartPointer<vtkRenderer>> renderers;
    QHash<QString, quint64> presentationRevisions;
    QHash<QString, std::array<double, 3>> ambientOriginal;
    bool ambientInitialized = false;
    QColor ambientColor = QColor(255, 255, 255);
    double ambientIntensity = 1.0;
};

// 单一 TestWindow 持有本模型；按 SessionRuntime* 隔离机位/灯组/选中态。
class SceneDeviceModel final {
public:
    SceneDeviceModel();
    ~SceneDeviceModel();
    SceneDeviceModel(const SceneDeviceModel&) = delete;
    SceneDeviceModel& operator=(const SceneDeviceModel&) = delete;

    // 当前进程内最后构造且仍存活的模型；WireSceneDevices 在窗口构建期绑定一次。
    static SceneDeviceModel* Active();
    // 场景设备前端状态（相机列表/激活态/灯光启停等）的单调修订号。
    // TestWindow::RefreshObjects 用它判断目录之外的场景设备投影是否变化。
    quint64 Revision() const noexcept { return m_revision; }
    void TouchRevision() noexcept { ++m_revision; }

    // 运行时销毁前由 TestWindow::DestroyRuntimePages 调用：摘灯、恢复借用灯/环境光、
    // 清空该会话的机位、灯光、选中态与渲染器引用。
    void RemoveRuntime(SessionRuntime* runtime);
    void SetRuntimeRemovedHandler(std::function<void(SessionRuntime*)> handler);

    // 按运行时取状态；首次访问补默认机位/默认暗房灯组数据（不碰 VTK）。
    SceneDeviceRuntimeState* GetState(SessionRuntime* runtime);
    SceneDeviceRuntimeState* FindState(SessionRuntime* runtime);
    const SceneDeviceRuntimeState* FindState(SessionRuntime* runtime) const;
    void EnsureDefaults(SessionRuntime* runtime);

    // 兼容旧入口：相机/灯光条目列表。
    QVector<CameraBookmark>& GetCameras(SessionRuntime* runtime);
    QVector<SceneLightEntry>& GetLights(SessionRuntime* runtime);

    // 按 id 查找（当前激活会话由调用方传入）。
    CameraBookmark* FindCamera(SessionRuntime* runtime, const QString& id);
    const CameraBookmark* FindCamera(SessionRuntime* runtime, const QString& id) const;
    SceneLightEntry* FindLight(SessionRuntime* runtime, const QString& id);
    const SceneLightEntry* FindLight(SessionRuntime* runtime, const QString& id) const;

private:
    QHash<SessionRuntime*, std::shared_ptr<SceneDeviceRuntimeState>> m_states;
    std::function<void(SessionRuntime*)> m_onRuntimeRemoved;
    quint64 m_revision = 0;
};

// 从原 renderer 安全摘灯：自有灯 RemoveLight；借用灯恢复接管前参数；恢复自动补灯开关。
// 控制器换渲染器/切换作用域与 RemoveRuntime 共用同一收口。
void DetachSceneLightBinding(SceneLightBinding& binding);
}
