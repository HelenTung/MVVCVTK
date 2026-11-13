#pragma once

#include <array>
#include <memory>
#include <mutex>

// Source-only mutable ROI index state moved out of SurfaceMeshPayload in B2b.
// The opaque index keeps the feature-private RoiMeshIndex type out of this
// header; RoiOperations casts it back within its own translation unit.
namespace DataInternal {

struct SurfaceMeshPayloadImpl final {
    mutable std::mutex roiIndexMutex;
    mutable std::array<double, 16> roiIndexTransform{};
    mutable std::shared_ptr<const void> roiIndex;
};

} // namespace DataInternal
