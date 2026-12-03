#pragma once

#include "Data/RoiTypes.h"

#include <memory>
#include <string>

class TrustedDataPort;
struct DataGraphSnapshot;

// Source-only opaque candidate. Only the internal Prepare operation creates it;
// the public RoiOperationResult never carries the capability. The payload type
// is intentionally not declared here, so a Feature cannot rebuild a candidate
// from a public RoiOperationResult or from its own state.
// Polymorphic payload root: commit downcasts to the payload type owned by the
// same data-layer implementation, so a candidate cannot cross implementations.
struct RoiPreparedPayload {
    virtual ~RoiPreparedPayload() = default;
};

class RoiPreparedCandidate final {
public:
    ~RoiPreparedCandidate();
    RoiPreparedCandidate(const RoiPreparedCandidate&) = delete;
    RoiPreparedCandidate& operator=(const RoiPreparedCandidate&) = delete;

private:
    RoiPreparedCandidate();
    std::shared_ptr<const RoiPreparedPayload> m_payload;
    friend class RoiPreparedCandidateFactory;
};

// Data-layer capability factory. Create accepts only the opaque prepared
// payload produced by the same prepare implementation; GetPayload is used by
// the commit implementation and never returns a public result type.
class RoiPreparedCandidateFactory final {
public:
    static std::shared_ptr<RoiPreparedCandidate> Create(
        std::shared_ptr<const RoiPreparedPayload> payload);
    static std::shared_ptr<const RoiPreparedPayload> GetPayload(
        const RoiPreparedCandidate& candidate);
};

// Commit-time metadata projection. The preparation fixes geometry and
// algorithm parameters; display metadata may still change while the worker is
// running. Applying the current request metadata to the prepared result keeps
// that behavior without rebuilding the candidate. The split suffix mirrors the
// Feature's deferred metadata update.
inline void ApplyPreparedMetadata(RoiOperationResult& prepared,
    const RoiOperationRequest& request)
{
    if (request.metadata.name.empty()) return;
    const auto* components = std::get_if<RoiComponentParams>(&request.params);
    for (auto& roi : prepared.rois) {
        auto metadata = request.metadata;
        if (components && components->operation == RoiComponentOperation::Split
            && !roi.definition.nodes.empty()
            && !roi.definition.nodes.front().primitive.labels.empty()) {
            const auto suffix = std::string(" / ") + std::to_string(
                roi.definition.nodes.front().primitive.labels.front());
            if (metadata.name.size() + suffix.size() > 256) {
                auto end = 256 - suffix.size();
                while (end && (static_cast<unsigned char>(metadata.name[end]) & 0xc0) == 0x80) {
                    --end;
                }
                metadata.name.resize(end);
            }
            metadata.name += suffix;
        }
        roi.metadata = std::move(metadata);
    }
}

namespace FeatureInternal {

// Source-only parameter/geometry binding for an opaque prepared candidate.
// Replaces the removed public RoiOperationResult::preparedSignature.
std::string ComputeRoiPreparedSignature(
    const RoiOperationRequest& request, const RoiOperationResult& result);

struct RoiPrepareResult final {
    RoiError error = RoiError::Unavailable;
    std::string message;
    // Phase 1 public projection of the same preparation. It backs the existing
    // UI/draft state and is never used to reconstruct the candidate.
    RoiOperationResult prepared;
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

// Source-only port lookup. The concrete TrustedDataPort implementation owns the
// prepare/commit capability; a port without it returns null and callers fail
// closed with RoiError::Unavailable. Defined in the core data layer so this
// header does not pull the VTK-bearing TrustedDataPort closure into data-only
// consumers.
RoiOperationPort* GetRoiOperationPort(TrustedDataPort& port);

} // namespace FeatureInternal
