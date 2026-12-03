#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace HostInternal {

enum class UpdateStatus : std::uint8_t { Completed, Deferred, Failed, Stopped };
enum class RenderStatus : std::uint8_t { Unchanged, Rendered, Deferred, Failed, Stopped };

struct UpdateResult final {
    UpdateStatus status = UpdateStatus::Failed;
    std::uint64_t sceneEpoch = 0;
    std::vector<std::string> renderViewIds;
};

struct ViewRenderResult final {
    std::string viewId;
    RenderStatus status = RenderStatus::Failed;
    std::uint64_t sceneEpoch = 0;
    std::uint64_t durationUs = 0;
};

struct RenderResult final {
    RenderStatus status = RenderStatus::Failed;
    std::vector<ViewRenderResult> views;
};

// VTK 时间预算率由宿主管理。
struct RenderRequest final {
    // 精确 ID 集合；空集合不绘制，未知或重复 ID 整批拒绝。
    std::vector<std::string> viewIds;
    double desiredUpdateRate = 30.0;
};

} // namespace HostInternal
