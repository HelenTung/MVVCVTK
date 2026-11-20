#pragma once

#include "Host/Types/HostViewTypes.h"

namespace HostInternal {

struct TimerConfig final {
    bool isTimerEnabled = false;
    HostViewTarget targetView{ "", false, HostRenderViewRole::Primary3D };
    double desiredUpdateRate = 30.0;
};

} // namespace HostInternal
