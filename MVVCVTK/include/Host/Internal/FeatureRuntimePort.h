#pragma once

#include "Host/HostFeature.h"
#include "Host/Internal/FeatureDataTransition.h"
#include "Host/Internal/FeatureOperationState.h"

#include <cstdint>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

// Source-only two-direction ports plus the attach-scoped registration bridge.
// Neither direction is added to the installed HostFeature/FeatureHostControl
// virtual surface. Access is owner-thread only.
namespace FeatureInternal {

class HostDataTransitionPort {
public:
    virtual ~HostDataTransitionPort() = default;
    virtual HostInternal::FeatureDataTransitionState StartDataTransition(
        HostInternal::FeatureDataTransitionRequest) = 0;
    virtual HostInternal::FeatureDataTransitionState SetDataTransition(std::uint64_t) = 0;
    virtual HostInternal::FeatureDataTransitionState StopDataTransition(std::uint64_t) = 0;
};

HostDataTransitionPort* GetHostDataTransitionPort(FeatureHostControl& host);

class OperationStateProvider {
public:
    virtual ~OperationStateProvider() = default;
    virtual std::vector<HostInternal::FeatureOperationState> GetOperationStates() const = 0;
};

namespace Detail {
struct AttachKey final {
    const HostFeature* feature = nullptr;
    std::uint64_t attachmentId = 0;
    bool operator<(const AttachKey& other) const noexcept
    {
        return feature < other.feature
            || (feature == other.feature && attachmentId < other.attachmentId);
    }
};
inline std::map<AttachKey, OperationStateProvider*>& OperationRegistry()
{
    static std::map<AttachKey, OperationStateProvider*> registry;
    return registry;
}
} // namespace Detail

inline bool RegisterOperationStateProvider(const HostFeature* feature,
    const std::uint64_t attachmentId, OperationStateProvider* provider) noexcept
{
    if (!feature || attachmentId == 0 || !provider) return false;
    auto& registry = Detail::OperationRegistry();
    const Detail::AttachKey key{feature, attachmentId};
    if (registry.find(key) != registry.end()) return false;
    registry.emplace(key, provider);
    return true;
}

inline void UnregisterOperationStateProvider(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return;
    Detail::OperationRegistry().erase(Detail::AttachKey{feature, attachmentId});
}

inline OperationStateProvider* GetOperationStateProvider(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return nullptr;
    auto& registry = Detail::OperationRegistry();
    const auto found = registry.find(Detail::AttachKey{feature, attachmentId});
    return found == registry.end() ? nullptr : found->second;
}

} // namespace FeatureInternal
