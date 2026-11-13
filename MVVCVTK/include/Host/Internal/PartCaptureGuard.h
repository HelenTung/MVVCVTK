#pragma once

#include "Host/HostFeature.h"
#include "Host/Types/HostViewTypes.h"

#include <cstdint>
#include <map>
#include <string_view>

class HostInputRegistry;

// Source-only capture transaction guard. The attach candidate is scoped to one
// HostFeature/attachment; the directory is owned by one HostInputRegistry
// instance so two Hosts with the same featureId/viewId do not share entries.
namespace FeatureInternal {

class PartCaptureGuard {
public:
    virtual ~PartCaptureGuard() = default;
    virtual void CommitProvisional(std::string_view viewId,
        const HostSemanticTarget& target) noexcept = 0;
    virtual void RollbackProvisional(std::string_view viewId,
        const HostSemanticTarget& target) noexcept = 0;
};

class PartCaptureGuardDirectory {
public:
    virtual ~PartCaptureGuardDirectory() = default;
    virtual bool InstallPartCaptureGuard(std::string_view featureId,
        std::uint64_t attachmentId, PartCaptureGuard* guard) noexcept = 0;
    virtual void RemovePartCaptureGuard(std::string_view featureId,
        std::uint64_t attachmentId) noexcept = 0;
    virtual PartCaptureGuard* GetPartCaptureGuard(std::string_view featureId) const noexcept = 0;
};

namespace Detail {
struct GuardAttachKey final {
    const HostFeature* feature = nullptr;
    std::uint64_t attachmentId = 0;
    bool operator<(const GuardAttachKey& other) const noexcept
    {
        return feature < other.feature
            || (feature == other.feature && attachmentId < other.attachmentId);
    }
};
inline std::map<GuardAttachKey, PartCaptureGuard*>& GuardRegistry()
{
    static std::map<GuardAttachKey, PartCaptureGuard*> registry;
    return registry;
}
} // namespace Detail

inline bool RegisterAttachedPartCaptureGuard(const HostFeature* feature,
    const std::uint64_t attachmentId, PartCaptureGuard* guard) noexcept
{
    if (!feature || attachmentId == 0 || !guard) return false;
    auto& registry = Detail::GuardRegistry();
    const Detail::GuardAttachKey key{feature, attachmentId};
    if (registry.find(key) != registry.end()) return false;
    registry.emplace(key, guard);
    return true;
}

inline void UnregisterAttachedPartCaptureGuard(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return;
    Detail::GuardRegistry().erase(Detail::GuardAttachKey{feature, attachmentId});
}

inline PartCaptureGuard* GetAttachedPartCaptureGuard(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return nullptr;
    auto& registry = Detail::GuardRegistry();
    const auto found = registry.find(Detail::GuardAttachKey{feature, attachmentId});
    return found == registry.end() ? nullptr : found->second;
}

PartCaptureGuardDirectory* GetPartCaptureGuardDirectory(HostInputRegistry& registry);

} // namespace FeatureInternal
