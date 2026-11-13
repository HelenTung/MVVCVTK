#pragma once

#include "Data/DataGraphTypes.h"

#include <cstdint>
#include <string>

// Source-only host frame identity; never installed or exposed through HostAPI.
namespace HostInternal {

struct FrameTracking final {
    std::string viewId;
    DataRevisionRef dataRevision;
    DataBindingRevision bindingRevision = 0;
    std::uint64_t sceneEpoch = 0;
    std::uint64_t renderedEpoch = 0;
};

} // namespace HostInternal
