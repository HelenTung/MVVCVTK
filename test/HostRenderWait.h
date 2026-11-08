// 测试专用：SendRender 的有界等待。
// 产品契约允许 Deferred（仍在绘制）和 Unchanged（本次没有 pending render），
// 测试不能把单次 SendRender 当作同步 Rendered。
#pragma once

#include "Host/VtkAppHostSession.h"

#include <chrono>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace TestHostRenderWait {

enum class Mode {
    // 调用点要求本帧必须真正绘制；Unchanged（没有 pending）立即诊断失败，不空转。
    RequireRendered,
    // 调用点只要求“没有待绘制工作”；Unchanged 是合法成功，但不当作已绘制。
    AllowUnchangedIfNoPending
};

struct Result final {
    bool ok = false;
    bool timedOut = false;
    HostRenderStatus status = HostRenderStatus::Failed;
    int attempts = 0;
    HostRenderResult last;
};

inline const char* StatusName(HostRenderStatus status)
{
    switch (status) {
    case HostRenderStatus::Unchanged: return "Unchanged";
    case HostRenderStatus::Rendered: return "Rendered";
    case HostRenderStatus::Deferred: return "Deferred";
    case HostRenderStatus::Failed: return "Failed";
    case HostRenderStatus::Stopped: return "Stopped";
    }
    return "Unknown";
}

// 有界上限按安静窗口 Host.Unload 15 跑的实测耗时收紧：当前观测 0.53–3.62 s
// （3.62 s 为并发构建下的上界，安静窗口应更低），取 5 s（约 1.4× 观测最大、
// 高于 p99）与 1 ms 退避；不再使用 20 s 长等。超时仍按失败处理，不吞断言。
inline Result Wait(
    VtkAppHostSession& session,
    const std::vector<std::string>& viewIds,
    const Mode mode,
    const std::chrono::milliseconds timeout = std::chrono::milliseconds(5000),
    const std::chrono::milliseconds retryDelay = std::chrono::milliseconds(1))
{
    Result result;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        (void)session.SendUpdates();
        HostRenderRequest request;
        request.viewIds = viewIds;
        request.desiredUpdateRate = 0.001;
        result.last = session.SendRender(request);
        ++result.attempts;
        result.status = result.last.status;
        if (result.status == HostRenderStatus::Rendered) {
            result.ok = true;
            return result;
        }
        if (result.status == HostRenderStatus::Unchanged) {
            result.ok = mode == Mode::AllowUnchangedIfNoPending;
            return result;
        }
        if (result.status == HostRenderStatus::Failed
            || result.status == HostRenderStatus::Stopped) {
            return result;
        }
        // Deferred：产品仍在绘制/提交，退避后继续泵送。
        std::this_thread::sleep_for(retryDelay);
    }
    result.timedOut = true;
    return result;
}

inline std::string Describe(const char* message, const Result& result)
{
    std::ostringstream detail;
    if (result.ok && result.status == HostRenderStatus::Rendered) {
        detail << message << " attempts=" << result.attempts;
        return detail.str();
    }
    if (result.ok && result.status == HostRenderStatus::Unchanged) {
        detail << message << " status=Unchanged attempts=" << result.attempts;
        return detail.str();
    }
    detail << message << " status=" << StatusName(result.status)
           << " (" << static_cast<int>(result.status) << ") attempts=" << result.attempts
           << " views=" << result.last.views.size();
    for (const auto& item : result.last.views)
        detail << " [view=" << item.viewId
               << " status=" << StatusName(item.status)
               << " (" << static_cast<int>(item.status) << ")"
               << " epoch=" << item.sceneEpoch << "]";
    if (result.timedOut) detail << " reason=timeout";
    return detail.str();
}

} // namespace TestHostRenderWait
