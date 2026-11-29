#pragma once

#include "Host/Internal/HostTimerConfig.h"

class VtkAppHostSession;

namespace HostInternal {

bool SetSessionTimer(VtkAppHostSession& session, const TimerConfig& config);

} // namespace HostInternal
