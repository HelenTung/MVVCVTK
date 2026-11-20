#pragma once

#include <cstdint>

class GapHostFeature;

namespace GapInternal {
struct HostDiagnostics final {
    bool isExitPending = false;
    std::uint64_t displayRequestedBatches = 0;
    std::uint64_t displayLoadedBatches = 0;
};

HostDiagnostics GetHostDiagnostics(const GapHostFeature& feature);
}
