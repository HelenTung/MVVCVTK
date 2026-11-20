#pragma once

#include "Host/Internal/HostFrameControl.h"
#include "Host/Internal/HostStateSnapshot.h"
#include "Host/Internal/HostStopControl.h"
#include "Host/Internal/HostTimerConfig.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class VtkAppHostSession;

// Source-only access for host session integration.
namespace HostInternal {

class SharedUploadContext;

class HostSessionAccess {
public:
    virtual ~HostSessionAccess() = default;

    // 仅 Running/HostDriven/owner thread。提交更新并兑现回调，重入返回 Deferred。
    virtual UpdateResult UpdateFrame() = 0;
    // 仅绘制选中视图的最新提交。Rendered 表示 VTK 绘制结束。
    virtual RenderResult RenderFrame(const RenderRequest& request) = 0;
    virtual bool SetSessionTimer(const TimerConfig& config) = 0;
    virtual StopState GetSessionStopState() const noexcept = 0;
    virtual bool AttachUploadContext(const std::string& viewId,
        std::shared_ptr<SharedUploadContext> context) = 0;
    virtual std::optional<StateSnapshot> GetInternalSnapshot() const = 0;
    virtual std::optional<FrameSceneState> GetFrameScene(const HostViewTarget& target) const = 0;
    virtual std::vector<FrameSceneState> GetFrameScenes() const = 0;

    static HostSessionAccess* Get(VtkAppHostSession& session) noexcept;
    static const HostSessionAccess* Get(const VtkAppHostSession& session) noexcept;
    // owner thread 可重试 dispatcher 或 Stop 失败后滞留的会话。
    static bool DrainPendingStops() noexcept;
    static std::size_t GetPendingSessionStopCount() noexcept;
};

// 借用的会话实现指针，生命周期受会话约束。
HostSessionAccess* GetHostSessionAccess(VtkAppHostSession& session) noexcept;
const HostSessionAccess* GetHostSessionAccess(const VtkAppHostSession& session) noexcept;

UpdateResult UpdateFrame(VtkAppHostSession& session);
RenderResult RenderFrame(VtkAppHostSession& session, const RenderRequest& request);
std::optional<StateSnapshot> GetSessionSnapshot(const VtkAppHostSession& session);
std::optional<FrameSceneState> GetFrameScene(const VtkAppHostSession& session,
    const HostViewTarget& target);
std::vector<FrameSceneState> GetFrameScenes(const VtkAppHostSession& session);


} // namespace HostInternal
