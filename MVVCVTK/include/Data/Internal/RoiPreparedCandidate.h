#pragma once

#include "Data/RoiTypes.h"

#include <memory>
#include <string>

// Source-only opaque candidate. Only the internal Prepare operation creates it;
// the public RoiOperationResult never carries the capability.
class RoiPreparedCandidate final {
public:
    ~RoiPreparedCandidate();
    RoiPreparedCandidate(const RoiPreparedCandidate&) = delete;
    RoiPreparedCandidate& operator=(const RoiPreparedCandidate&) = delete;

private:
    RoiPreparedCandidate();
    friend class RoiPreparedCandidateFactory;
};

namespace FeatureInternal {

struct RoiPrepareResult final {
    RoiError error = RoiError::Unavailable;
    std::string message;
    std::shared_ptr<const RoiPreparedCandidate> candidate;
};

class RoiOperationPort {
public:
    virtual ~RoiOperationPort() = default;
    virtual RoiPrepareResult PrepareRoiOperation(
        const DataGraphSnapshot& graph, const RoiOperationRequest& request) const = 0;
    virtual RoiOperationResult CommitRoiOperation(
        const RoiOperationRequest& request,
        const std::shared_ptr<const RoiPreparedCandidate>& candidate) = 0;
};

} // namespace FeatureInternal
