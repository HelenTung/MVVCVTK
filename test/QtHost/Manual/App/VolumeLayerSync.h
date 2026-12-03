// 测试用途：按运行时协调“表面默认 / 体检查 / 手动”三态图层，统一显示页勾选与 Host 下发。
#pragma once
#include <QHash>
#include <QString>
#include <functional>
#include <memory>
class QObject;
namespace Manual {
class ModulePanel;
class PrototypePage;
class SessionRuntime;
enum class VolumeLayerMode { SurfaceDefault, VolumeInspect, Manual };
class VolumeLayerSync final {
public:
    struct Context final {
        // TestWindow：deferred singleShot 的宿主与代次守卫对象。
        QObject* owner = nullptr;
        std::function<PrototypePage*(SessionRuntime*)> displayPage;
        std::function<ModulePanel*(SessionRuntime*, const QString&)> module;
        // 显式重放表面默认：即使同一 mesh 也恢复本组图层勾选。
        std::function<void(SessionRuntime*)> replaySurfaceDefault;
    };
    explicit VolumeLayerSync(Context context);
    ~VolumeLayerSync();
    VolumeLayerSync(const VolumeLayerSync&) = delete;
    VolumeLayerSync& operator=(const VolumeLayerSync&) = delete;
    // 关闭/切运行时使已排队回调失效。
    void ResetDeferred();
    int GetDeferredPending() const { return m_deferredPending; }
    void OnSurfaceDefaultApplied(SessionRuntime* runtime);
    void OnCropPreviewActivated(SessionRuntime* runtime);
    void OnSurfaceIntent(SessionRuntime* runtime);
    void OnManualLayerToggle(SessionRuntime* runtime);
    void OnInputSourceChanged(SessionRuntime* runtime);
    // 下发失败时按 Host 实际状态回退复选框，不保留假勾选。
    void RevertContentCheck(SessionRuntime* runtime);
    void RevertSurfaceCheck(SessionRuntime* runtime);
    // 运行时仍由状态机登记（用于异步回调的存活校验）。
    bool HasRuntime(SessionRuntime* runtime) const { return m_states.contains(runtime); }
    void Forget(SessionRuntime* runtime);
private:
    struct LayerState final {
        VolumeLayerMode mode = VolumeLayerMode::VolumeInspect;
        bool surfaceAuto = false;
        // 每运行时单调代次：后续意图/重放使已排队的旧回调失效。
        quint64 generation = 0;
    };
    LayerState& StateFor(SessionRuntime* runtime);
    void DeferLayerApply(SessionRuntime* runtime, bool contentVisible, bool hasSurface,
        bool surfaceVisible);
    Context m_context;
    QHash<SessionRuntime*, LayerState> m_states;
    // 异步回调的寿命令牌：对象析构后置假，弱引用立即失效。
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    quint64 m_resetEpoch = 0;
    quint64 m_nextGeneration = 0;
    int m_deferredPending = 0;
};
}
