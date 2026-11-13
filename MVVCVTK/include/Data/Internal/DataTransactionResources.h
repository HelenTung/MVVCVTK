#pragma once

#include "Data/DataGraphTypes.h"

#include <vector>

// Source-only transaction resource list; DataTransaction keeps its public field
// during B1 and exchanges it for this type in B2.
namespace DataInternal {

struct TransactionResources final {
    std::vector<::DataPreparedResource> preparedResources;
};

} // namespace DataInternal
