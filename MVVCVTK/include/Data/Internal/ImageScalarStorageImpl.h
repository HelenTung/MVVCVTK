#pragma once

#include "Data/DataPayloads.h"

#include <array>
#include <optional>
#include <vector>

// Source-only state moved out of the public ImageScalarStorage in B2b. The
// public class keeps only its frozen owner/pointer/size and this opaque state.
namespace DataInternal {

struct ImageScalarStorageImpl final {
    struct ScalarRange final {
        ImageValueType valueType;
        std::vector<std::array<double, 2>> components;
    };

    // Only written by the bridge from actual scalars before publication; an
    // external declared range is never a trusted cache key.
    std::optional<ScalarRange> verifiedRange;
};

} // namespace DataInternal
