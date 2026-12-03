#pragma once

#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/TrustedDataPort.h"

namespace FeatureInternal {

inline const DataLifetimePort* GetDataLifetimePort(const TrustedDataPort& data)
{
    return dynamic_cast<const DataLifetimePort*>(&data);
}

inline DataInternal::DataLifetimeState GetLifetimeState(
    const TrustedDataPort& data, const DataEntityId& scopeId)
{
    const auto* port = GetDataLifetimePort(data);
    return port ? port->GetLifetimeState(scopeId) : DataInternal::DataLifetimeState{};
}

} // namespace FeatureInternal
