// 测试用途：Stage-15.4 多机位/多灯真实 VTK 控制器；按 renderer 各持独立灯实例。
#pragma once
#include "SceneDeviceModel.h"
#include <QColor>
#include <QString>
#include <QStringList>
#include <functional>
#include <vtkSmartPointer.h>

class vtkRenderer;

namespace Manual {
class SessionRuntime;

// 只操作当前活动运行时的 vtkCamera / vtkLight；不写 Host 视图状态、不新增协议。
class CameraLightController final {
public:
    enum StandardView {
        ViewFront,
        ViewBack,
        ViewLeft,
        ViewRight,
        ViewTop,
        ViewBottom,
        ViewIsometric,
    };

    // 显式相机回放状态机：NoRenderer -> Attached <-> BookmarkActive -> ReplayPending。
    enum class ReplayState {
        NoRenderer,
        Attached,
        BookmarkActive,
        ReplayPending,
    };

    static QStringList AllViewIds();

    CameraLightController() = default;
    ~CameraLightController();

    void SetModel(SceneDeviceModel* model);
    SceneDeviceModel* Model() const { return m_model; }
    void SetRuntimeResolver(std::function<SessionRuntime*()> resolver);
    void SetRendererResolver(std::function<vtkRenderer*(const QString&)> resolver);
    void SetPresentationRevisionResolver(std::function<quint64(const QString&)> resolver);
    // 运行时销毁前由模型回调：松开可能悬空的运行时指针。
    void ForgetRuntime(SessionRuntime* runtime);

    SessionRuntime* Runtime() const { return m_runtime; }
    SceneDeviceRuntimeState* State() const;
    // 每次外部动作或 250ms 轻量轮询调用：识别运行时/渲染器/呈现修订变化并按需重放。
    bool Poll();
    void EnsureRuntime();

    vtkRenderer* Renderer(const QString& viewId = QStringLiteral("primary-3d")) const;
    QStringList TargetViews() const;
    bool ApplyToAllViews() const;
    void SetApplyToAllViews(bool all);

    // ---- 相机 ----
    ReplayState CameraReplayState() const { return m_replayState; }
    bool IsParallelProjection() const;
    void SetParallelProjection(bool parallel);
    void SetViewAngle(double degrees);
    double ViewAngle() const;
    bool HasZoomBase() const { return m_zoomBaseValid; }
    void SetZoomFactor(double factor);
    double ZoomFactor() const { return m_zoomFactor; }
    void ApplyStandardView(StandardView view);
    void ResetCamera();
    void SetCameraVectors(const double position[3], const double focalPoint[3],
        const double viewUp[3]);
    bool GetCameraVectors(double position[3], double focalPoint[3], double viewUp[3]) const;
    void ApplyBookmark(const QString& id);
    bool UpdateBookmark(const QString& id);
    QString AddBookmark(const QString& name);
    bool RenameBookmark(const QString& id, const QString& name);
    bool DeleteBookmark(const QString& id);
    QString ActiveCameraId() const;
    QString SelectedCameraId() const;
    void SelectCamera(const QString& id);
    const QVector<CameraBookmark>* Cameras() const;

    // ---- 灯光 ----
    const QVector<SceneLightEntry>* Lights() const;
    const SceneLightEntry* FindLight(const QString& id) const;
    QString SelectedLightId() const;
    void SelectLight(const QString& id);
    void EnsureLights();
    bool IsLightEnabled(const QString& id) const;
    void SetLightEnabled(const QString& id, bool enabled);
    void SetLightIntensity(const QString& id, double intensity);
    void SetLightColor(const QString& id, const QColor& color);
    void SetLightKind(const QString& id, SceneLightKind kind);
    void SetLightDirection(const QString& id, double azimuthDeg, double elevationDeg);
    void SetLightName(const QString& id, const QString& name);
    QString AddLight(const QString& name);
    bool DeleteLight(const QString& id);
    void ApplyPreset(const QString& preset);
    QColor AmbientColor() const;
    double AmbientIntensity() const;
    void SetAmbientColor(const QColor& color);
    void SetAmbientIntensity(double intensity);
    void Render();
    // 测试收口/弹窗收口：移除本控制器创建的场景灯并把借用灯恢复为接管前状态。
    void RestoreDefaultLights();
    void DetachAllLights();

private:
    void AttachTargetViews();
    void AttachView(const QString& viewId, vtkRenderer* renderer);
    void DetachView(const QString& viewId);
    void BindEntry(SceneLightEntry& entry, const QString& viewId, vtkRenderer* renderer);
    void ApplyEntry(const SceneLightEntry& entry, const QString& viewId);
    void ApplyEntryAcrossViews(const SceneLightEntry& entry);
    void ApplyAmbient(SceneDeviceRuntimeState& state, const QString& viewId,
        vtkRenderer* renderer);
    void UpdateCameraReplay(SceneDeviceRuntimeState& state);
    HostCameraState CapturePose() const;
    void ApplyPose(const HostCameraState& pose);
    void ResetZoomBase();
    bool CameraDiffersFromApplied(const SceneDeviceRuntimeState& state) const;
    void MarkActiveCamera(SceneDeviceRuntimeState& state, const QString& id, bool applied);
    void RenderRegion(vtkRenderer* renderer);
    void RenderAll();
    double SceneCenter(vtkRenderer* renderer, double center[3]) const;
    // 场景设备树投影只消费模型字段；任何用户可见写操作后同步递增模型修订号。
    void MarkChanged();

    SceneDeviceModel* m_model = nullptr;
    std::function<SessionRuntime*()> m_runtimeResolver;
    std::function<vtkRenderer*(const QString&)> m_rendererResolver;
    std::function<quint64(const QString&)> m_revisionResolver;
    SessionRuntime* m_runtime = nullptr;
    // 运行时销毁后即使解析器仍返回同一地址也拒绝解引用，直到解析出另一运行时。
    SessionRuntime* m_forgottenRuntime = nullptr;
    bool m_stopped = false;
    vtkSmartPointer<vtkRenderer> m_lastPrimaryRenderer;
    ReplayState m_replayState = ReplayState::NoRenderer;
    double m_zoomFactor = 1.0;
    double m_zoomBaseDistance = 1.0;
    double m_zoomBaseParallelScale = 1.0;
    bool m_zoomBaseValid = false;
};
}
