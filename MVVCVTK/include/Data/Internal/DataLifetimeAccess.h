#pragma once

#include "Data/DataGraphTypes.h"

#include <cstdint>
#include <memory>

class TrustedDataPort;

// Source-only lifetime/dereference surface. The public types are aliased here
// during B1 and move physically into this header in B2/B3.
namespace DataInternal {

using DataLifetimeAccess = ::DataLifetimeAccess;
using DataResourceLease = ::DataResourceLease;
using DataLifetimeState = ::DataLifetimeState;
using DataPreparedResource = ::DataPreparedResource;

enum class ReleaseOutcome : std::uint8_t {
    Released,
    StillInUse,
    NotFound,
    Rejected
};

} // namespace DataInternal

namespace FeatureInternal {

class DataLifetimePort;

// Source-only capability lookup; declared here (already staged for features)
// so FeatureResultScopes does not need the Host internal accessor header.
DataLifetimePort* GetDataLifetimePort(TrustedDataPort& data);

class DataLifetimePort {
public:
    virtual ~DataLifetimePort() = default;
    virtual std::weak_ptr<DataInternal::DataLifetimeAccess> GetLifetimeAccess(
        const DataEntityId& scopeId) const = 0;
    virtual DataInternal::ReleaseOutcome Release(const DataEntityId& scopeId) = 0;
};

} // namespace FeatureInternal
