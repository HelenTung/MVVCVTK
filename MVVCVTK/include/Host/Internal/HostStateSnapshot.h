#pragma once

#include "Data/Internal/DataLoadState.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/HostFrameTracking.h"

#include <cstdint>
#include <vector>

// Source-only full host snapshot for Host/App internals and white-box tests.
namespace HostInternal {

struct StateSnapshot final {
    DataInternal::LoadState load;
    std::uint64_t sessionGeneration = 0;
    DataCommitId graphCommitId = 0;
    std::vector<FrameSceneState> scenes;
    std::vector<HostInternal::FeatureOperationState> operations;
};

} // namespace HostInternal
