#pragma once

#include "Data/DataGraphTypes.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Types/HostSessionTypes.h"

#include <cstdint>
#include <vector>

// Source-only full host snapshot for Host/App internals and white-box tests.
namespace HostInternal {

struct StateSnapshot final {
    DataLoadState load; // public value type until the B3 bridge moves it
    std::uint64_t sessionGeneration = 0;
    DataCommitId graphCommitId = 0;
    std::vector<HostSceneViewState> scenes; // public value type until the B3 bridge
    std::vector<FeatureOperationState> operations;
};

} // namespace HostInternal
