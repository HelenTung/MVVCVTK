#pragma once

#include "Data/Internal/DataLoadState.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Types/HostSessionTypes.h"

#include <cstdint>
#include <vector>

// Source-only full host snapshot for Host/App internals and white-box tests.
// B3 Phase 1: the load state is internal; scene/operation values keep their
// public Phase 1 types until B5 removes the deprecated public snapshot.
namespace HostInternal {

struct StateSnapshot final {
    DataInternal::LoadState load;
    std::uint64_t sessionGeneration = 0;
    DataCommitId graphCommitId = 0;
    std::vector<HostSceneViewState> scenes; // public Phase 1 value type
    std::vector<HostInternal::FeatureOperationState> operations;
};

} // namespace HostInternal
