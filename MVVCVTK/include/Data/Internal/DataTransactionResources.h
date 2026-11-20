#pragma once

#include "Data/DataGraphTypes.h"

#include "Data/Internal/DataLifetimeAccess.h"
#include <string>
#include <vector>

// Source-only transaction resource list. B4 removes the public draft field;
// features attach prepared resources through FeatureInternal::PreparedDataViewPort
// and the data manager hands them to the graph commit per output entity.
namespace DataInternal {

struct PreparedResource final {
    std::shared_ptr<const DataInternal::DataResourceLease> lease;
    std::string owner;
    DataInternal::DataResourceKind kind = DataInternal::DataResourceKind::RenderObject;
};

struct TransactionResources final {
    std::vector<PreparedResource> preparedResources;
};

} // namespace DataInternal
