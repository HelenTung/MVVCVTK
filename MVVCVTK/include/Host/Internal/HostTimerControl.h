#pragma once

#include "Host/Internal/HostTimerConfig.h"

class VtkAppHostSession;

// Source-only timer entry; the implementation is wired when the public
// AttachTimer moves internal in B3/B5.
namespace HostInternal {

bool AttachTimer(VtkAppHostSession& session, const TimerConfig& config);

} // namespace HostInternal
