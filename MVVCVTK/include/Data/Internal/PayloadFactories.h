#pragma once

#include "Data/DataPayloads.h"

#include <memory>

// Source-only factory surface used by in-tree builders. Concrete factories are
// moved here in B2; B1 only reserves the internal interface.
namespace DataInternal {

class PayloadFactory {
public:
    virtual ~PayloadFactory() = default;
    virtual std::shared_ptr<const IDataPayload> Create() const = 0;
};

} // namespace DataInternal
