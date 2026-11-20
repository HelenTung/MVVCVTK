#pragma once

#include "Data/DataPayloads.h"

namespace DataInternal {

class DataArrayStorageAccess final {
public:
    static std::shared_ptr<DataArrayStorage>& GetCurrent()
    {
        return DataArrayStorage::GetCurrent();
    }
};

} // namespace DataInternal
