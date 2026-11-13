#pragma once

#include "Data/DataGraphTypes.h"

#include <cstdint>

// Source-only load state; the public enum/struct remain until B3/B5.
namespace DataInternal {

enum class LoadStatus : std::uint8_t {
    None,
    Accepted,
    Preparing,
    Active,
    Failed,
    Cancelled
};

struct LoadState final {
    DataRevisionRef acceptedRevision;
    DataRevisionRef requestedRevision;
    LoadStatus status = LoadStatus::None;
    DataRevisionRef activeRevision;
    DataBindingRevision activeBindingRevision = 0;
};

} // namespace DataInternal
