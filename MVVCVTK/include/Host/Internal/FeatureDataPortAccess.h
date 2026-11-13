#pragma once

#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/TrustedDataPort.h"

// Source-only accessors for the data lifetime port; no public virtual methods
// are added to TrustedDataPort.
namespace FeatureInternal {

DataLifetimePort* GetDataLifetimePort(TrustedDataPort& data);

} // namespace FeatureInternal
