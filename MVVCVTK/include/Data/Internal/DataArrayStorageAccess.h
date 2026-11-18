#pragma once

#include "Data/DataPayloads.h"

#include <memory>
#include <utility>

// Source-only thread-local storage channel. B2 switches allocator construction
// to explicit storage and removes GetCurrent from the public surface.
namespace DataInternal {

inline std::shared_ptr<DataArrayStorage>& CurrentDataArrayStorage() noexcept
{
    thread_local std::shared_ptr<DataArrayStorage> storage;
    return storage;
}

inline void SetCurrentDataArrayStorage(std::shared_ptr<DataArrayStorage> storage) noexcept
{
    CurrentDataArrayStorage() = std::move(storage);
}

} // namespace DataInternal
