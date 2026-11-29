#pragma once

#include <cstdint>

// Source-only six-value admission that preserves the current queue detail while
// the public surface exposes only Accepted/Rejected + reason.
namespace HostInternal {

enum class ImageReadAdmission : std::uint8_t {
    Accepted,
    InvalidRequest,
    Busy,
    QueueFull,
    Stopping,
    Unavailable
};

} // namespace HostInternal
