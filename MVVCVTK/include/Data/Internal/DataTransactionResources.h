#pragma once

#include "Data/DataGraphTypes.h"

#include <string>
#include <vector>

// Source-only transaction resource list. B2 moves the commit path to this type;
// the public DataRevisionDraft::preparedResources field stays as the Phase 1
// boundary projection until B4.
namespace DataInternal {

struct PreparedResource final {
    std::shared_ptr<const DataResourceLease> lease;
    std::string owner;
    DataResourceKind kind = DataResourceKind::RenderObject;
};

struct TransactionResources final {
    std::vector<PreparedResource> preparedResources;
};

inline PreparedResource ToInternal(const ::DataPreparedResource& resource)
{
    return { resource.lease, resource.owner, resource.kind };
}

inline ::DataPreparedResource ToPublic(const PreparedResource& resource)
{
    return { resource.lease, resource.owner, resource.kind };
}

} // namespace DataInternal
