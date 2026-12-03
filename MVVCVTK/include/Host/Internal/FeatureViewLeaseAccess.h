#pragma once

#include "Host/HostFeature.h"
#include "Host/Internal/FeatureViewLease.h"

#include <memory>
#include <string_view>

// Source-only acquisition port; implementation is wired in B2.
namespace FeatureInternal {

class ViewLeasePort {
public:
    virtual ~ViewLeasePort() = default;
    virtual std::weak_ptr<const HostInternal::FeatureViewLease> GetLease(
        std::string_view viewId) const = 0;
};

ViewLeasePort* GetViewLeasePort(const HostFeatureContext& context);

} // namespace FeatureInternal
