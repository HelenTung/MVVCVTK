#pragma once

#include <cstdint>
#include <memory>

class GapHostFeature;
namespace FeatureInternal { class ReadTaskQueue; }

namespace GapInternal {
struct HostDiagnostics final {
    bool isExitPending = false;
    std::uint64_t displayRequestedBatches = 0;
    std::uint64_t displayLoadedBatches = 0;
    std::weak_ptr<FeatureInternal::ReadTaskQueue> readQueue;
    bool isClosing = false;
};

HostDiagnostics GetHostDiagnostics(const GapHostFeature& feature);
}
