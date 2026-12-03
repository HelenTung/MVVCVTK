#pragma once

#include <cstddef>

class MetrologyAlignmentHostFeature;

namespace MetrologyInternal {
// Conservative render-cache accounting for the in-tree audit.
std::size_t GetSceneWorkingBytes(const MetrologyAlignmentHostFeature& feature);
}
