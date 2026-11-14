#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Source-only frame status/result storage; public result types are removed in B5.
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

// Source-only render request; desiredUpdateRate is host policy (30.0 per the
// user L3 D-20 decision) and never enters a public header.
struct RenderRequest final {
    std::vector<std::string> viewIds;
    double desiredUpdateRate = 30.0;
};

} // namespace HostInternal
