// 测试用途：表面/裁切预览图层状态机；只经既有 View/Surface 动作下发，不直接改 actor。
#include "VolumeLayerSync.h"
#include "Modules/ModulePanel.h"
#include "SessionRuntime.h"
#include "Support/PrototypePage.h"
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <memory>
#include <utility>
namespace Manual {
VolumeLayerSync::VolumeLayerSync(Context context) : m_context(std::move(context))
{
}
VolumeLayerSync::~VolumeLayerSync()
{
    // 先撤回调资格，再销毁成员；事件循环同线程，析构期间不会并发进入回调。
    *m_alive = false;
}
VolumeLayerSync::LayerState& VolumeLayerSync::StateFor(SessionRuntime* runtime)
{
    return m_states[runtime];
}
void VolumeLayerSync::ResetDeferred()
{
    // 纪元递增使已排队的旧回调全部失效；计数归零让等待方立即解除阻塞。
    ++m_resetEpoch;
    m_deferredPending = 0;
}
void VolumeLayerSync::OnSurfaceDefaultApplied(SessionRuntime* runtime)
{
    auto& state = StateFor(runtime);
    state.mode = VolumeLayerMode::SurfaceDefault;
    state.surfaceAuto = true;
    state.generation = ++m_nextGeneration;
}
void VolumeLayerSync::OnCropPreviewActivated(SessionRuntime* runtime)
{
    auto& state = StateFor(runtime);
    if (state.mode == VolumeLayerMode::Manual) {
        return;
    }
    // 体检查：恢复体内容；表面 3D 只在它是系统自动打开时才关闭。
    const bool closeSurface = state.surfaceAuto;
    state.mode = VolumeLayerMode::VolumeInspect;
    state.surfaceAuto = false;
    state.generation = ++m_nextGeneration;
    if (auto* display = m_context.displayPage ? m_context.displayPage(runtime) : nullptr) {
        display->SetCheckSilently(QStringLiteral("layer-content"), true);
        if (closeSurface) {
            display->SetCheckSilently(QStringLiteral("layer-surface-3d"), false);
        }
    }
    DeferLayerApply(runtime, true, closeSurface, false);
}
void VolumeLayerSync::OnSurfaceIntent(SessionRuntime* runtime)
{
    auto& state = StateFor(runtime);
    state.mode = VolumeLayerMode::SurfaceDefault;
    state.surfaceAuto = true;
    state.generation = ++m_nextGeneration;
    if (m_context.replaySurfaceDefault) {
        m_context.replaySurfaceDefault(runtime);
    }
}
void VolumeLayerSync::OnManualLayerToggle(SessionRuntime* runtime)
{
    auto& state = StateFor(runtime);
    state.mode = VolumeLayerMode::Manual;
    state.surfaceAuto = false;
    state.generation = ++m_nextGeneration;
}
void VolumeLayerSync::OnInputSourceChanged(SessionRuntime* runtime)
{
    auto& state = StateFor(runtime);
    if (state.mode == VolumeLayerMode::SurfaceDefault) {
        state.mode = VolumeLayerMode::VolumeInspect;
    }
    state.surfaceAuto = false;
    state.generation = ++m_nextGeneration;
}
void VolumeLayerSync::DeferLayerApply(SessionRuntime* runtime, bool contentVisible,
    bool hasSurface, bool surfaceVisible)
{
    if (!m_context.owner) {
        return;
    }
    ++m_deferredPending;
    const quint64 resetEpoch = m_resetEpoch;
    const quint64 stateGeneration = StateFor(runtime).generation;
    const std::weak_ptr<bool> alive = m_alive;
    const QPointer<QObject> owner(m_context.owner);
    QTimer::singleShot(0, m_context.owner,
        [this, alive, owner, runtime, contentVisible, hasSurface, surfaceVisible,
            resetEpoch, stateGeneration] {
            const auto guard = alive.lock();
            if (!guard || !*guard || !owner) {
                return;
            }
            // 纪元/代次不一致说明关闭或新意图已作废本回调；计数仍按同一纪元递减。
            if (resetEpoch == m_resetEpoch && m_deferredPending > 0) {
                --m_deferredPending;
            }
            const auto found = m_states.constFind(runtime);
            if (resetEpoch != m_resetEpoch || found == m_states.cend()
                || found->generation != stateGeneration) {
                return;
            }
            if (auto* view = m_context.module
                    ? m_context.module(runtime, QStringLiteral("View")) : nullptr) {
                view->SendAction(QStringLiteral("SetContentVisible"),
                    QJsonObject{{QStringLiteral("isVisible"), contentVisible}},
                    [this, alive, owner, runtime, resetEpoch,
                        stateGeneration](const QString& status, const QJsonObject&) {
                        const auto callbackGuard = alive.lock();
                        if (!callbackGuard || !*callbackGuard || !owner) {
                            return;
                        }
                        const auto current = m_states.constFind(runtime);
                        if (resetEpoch != m_resetEpoch || current == m_states.cend()
                            || current->generation != stateGeneration) {
                            return;
                        }
                        if (status == QStringLiteral("Succeeded")
                            || status == QStringLiteral("SucceededWithDisplayFailure")) {
                            return;
                        }
                        RevertContentCheck(runtime);
                    });
            }
            if (hasSurface) {
                if (auto* surface = m_context.module
                        ? m_context.module(runtime, QStringLiteral("Surface")) : nullptr) {
                    const auto selected = surface->GetObservedState()
                        .value(QStringLiteral("selectedGeneration")).toString();
                    surface->SendAction(QStringLiteral("Set3DVisible"),
                        QJsonObject{{QStringLiteral("isVisible"), true},
                            {QStringLiteral("layerVisible"), surfaceVisible},
                            {QStringLiteral("generation"), selected}},
                        [this, alive, owner, runtime, resetEpoch,
                            stateGeneration](const QString& status, const QJsonObject&) {
                            const auto callbackGuard = alive.lock();
                            if (!callbackGuard || !*callbackGuard || !owner) {
                                return;
                            }
                            const auto current = m_states.constFind(runtime);
                            if (resetEpoch != m_resetEpoch || current == m_states.cend()
                                || current->generation != stateGeneration) {
                                return;
                            }
                            if (status == QStringLiteral("Succeeded")
                                || status == QStringLiteral("SucceededWithDisplayFailure")) {
                                return;
                            }
                            RevertSurfaceCheck(runtime);
                        });
                }
            }
        });
}
void VolumeLayerSync::RevertContentCheck(SessionRuntime* runtime)
{
    auto* display = m_context.displayPage ? m_context.displayPage(runtime) : nullptr;
    if (!display) {
        return;
    }
    bool visible = false;
    if (auto* view = m_context.module
            ? m_context.module(runtime, QStringLiteral("View")) : nullptr) {
        auto session = view->GetSession();
        if (session) {
            if (const auto state = session->GetRenderViewState({"primary-3d"})) {
                visible = state->material.opacity > 0.0;
            }
        }
    }
    display->SetCheckSilently(QStringLiteral("layer-content"), visible);
}
void VolumeLayerSync::RevertSurfaceCheck(SessionRuntime* runtime)
{
    auto* display = m_context.displayPage ? m_context.displayPage(runtime) : nullptr;
    if (!display) {
        return;
    }
    bool visible = true;
    if (auto* surface = m_context.module
            ? m_context.module(runtime, QStringLiteral("Surface")) : nullptr) {
        surface->Observe(false);
        visible = surface->GetObservedState().value(QStringLiteral("is3DVisible")).toBool(visible);
    }
    display->SetCheckSilently(QStringLiteral("layer-surface-3d"), visible);
}
void VolumeLayerSync::Forget(SessionRuntime* runtime)
{
    m_states.remove(runtime);
}
}
