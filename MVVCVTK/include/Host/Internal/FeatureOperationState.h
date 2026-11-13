#pragma once

#include "Data/DataGraphTypes.h"
#include "Host/Types/HostViewTypes.h"

#include <cstdint>
#include <vector>

// Source-only copy of the operation observation types. The public types remain
// in place until the B2/B4 bridge removes them.
namespace HostInternal {

enum class FeatureRunStatus : std::uint8_t {
    Idle, Preparing, Running, Ready, Succeeded, Failed, Cancelled, Stopping
};

struct FeatureOperationState final {
    FeatureOperationId operation;
    std::uint64_t stateRevision = 0;
    FeatureRunStatus status = FeatureRunStatus::Idle;
    std::vector<DataInputRef> inputs;
    std::vector<DataRevisionRef> outputs;
    double progress = 0.0;
};

} // namespace HostInternal
