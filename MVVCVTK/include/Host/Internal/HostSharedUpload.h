#pragma once

#include "Host/Internal/SharedUploadContext.h"

#include <memory>
#include <string>

class VtkAppHostSession;

namespace HostInternal {

// 注入入口：必须在 VtkAppHostSession::BuildSession 之前调用。
// viewId：公共稳定视图标识，取值必须是 HostRenderViewConfig::id（与
// HostViewTarget::viewId 一致），不得使用测试 UI 名。provider 必须与目标视图的
// GL 上下文处于同一 share group；多 3D 视图需各自 Attach，或由宿主显式把它们的
// 上下文放入同一 share group 后共享同一 provider。
// - BuildSession 之后调用返回 false；
// - 同一 viewId 重复调用返回 false（会话成功 Stop 后允许重新注入）；
// - 会话成功 Stop 或构建回滚完成后清空 provider，重试需重新 Attach；
// - 失败不改变会话现状（核心保持当前主线程上传路径）。
bool AttachUploadContext(
    VtkAppHostSession& session,
    const std::string& viewId,
    std::shared_ptr<SharedUploadContext> context);

} // namespace HostInternal
