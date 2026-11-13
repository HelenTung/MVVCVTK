#pragma once

#include "Host/Types/HostViewTypes.h"

// Source-only timer policy. desiredUpdateRate is a host-internal default (30.0
// per the user L3 D-20 decision) and is never exposed through a public header.
namespace HostInternal {

struct TimerConfig final {
    bool isTimerEnabled = false;
    HostViewTarget targetView;
    double desiredUpdateRate = 30.0;
};

} // namespace HostInternal
