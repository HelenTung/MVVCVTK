#pragma once

#include "Host/HostFeature.h"
#include "Host/Types/HostViewTypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <thread>
#include <type_traits>

class HostInputPort;
class HostInputRegistry;

// Source-only capture transaction guard. The attach candidate is scoped to one
// HostFeature/attachment; the directory is owned by one HostInputRegistry
// instance so two Hosts with the same featureId/viewId do not share entries.
// The attach registry below is process-wide but its container access is
// synchronized per registry; entries are keyed by HostFeature pointer +
// attachmentId and record the registering owner thread, so independent Host
// owner threads neither collide nor read each other's entries. Get returns a
// non-owning pointer only to that owner thread; callers invoke the guard after
// the registry lock has been released. Unregister is key-scoped and idempotent
// so attachment teardown never affects another owner.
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

// Test-only injection point: the registry allocator throws while set, so the
// registration failure path can be exercised without a public test interface.
inline std::atomic<bool>& GuardRegistryAllocationFailureForTest() noexcept
{
    static std::atomic<bool> fail{ false };
    return fail;
}

// Test-only injection point: the Host-side capture directory lookup can be
// forced to fail so the post-AttachHost rollback path is reachable.
inline std::atomic<bool>& CaptureDirectoryFailureForTest() noexcept
{
    static std::atomic<bool> fail{ false };
    return fail;
}

template <typename T>
struct GuardRegistryAllocator final {
    using value_type = T;
    using is_always_equal = std::true_type;

    GuardRegistryAllocator() noexcept = default;
    template <typename U>
    GuardRegistryAllocator(const GuardRegistryAllocator<U>&) noexcept
    {
    }

    [[nodiscard]] T* allocate(const std::size_t count)
    {
        if (GuardRegistryAllocationFailureForTest().load(std::memory_order_relaxed))
            throw std::bad_alloc();
        return std::allocator<T>{}.allocate(count);
    }
    void deallocate(T* ptr, const std::size_t count) noexcept
    {
        std::allocator<T>{}.deallocate(ptr, count);
    }
    template <typename U>
    bool operator==(const GuardRegistryAllocator<U>&) const noexcept
    {
        return true;
    }
    template <typename U>
    bool operator!=(const GuardRegistryAllocator<U>&) const noexcept
    {
        return false;
    }
};

struct GuardEntry final {
    PartCaptureGuard* guard = nullptr;
    std::thread::id ownerThread;
};

struct GuardRegistryState final {
    std::mutex mutex;
    std::map<GuardAttachKey, GuardEntry, std::less<GuardAttachKey>,
        GuardRegistryAllocator<std::pair<const GuardAttachKey, GuardEntry>>> entries;
};

inline GuardRegistryState& GuardRegistry()
{
    static GuardRegistryState state;
    return state;
}

// Test-only entry count, used to prove failed attach/destruction leaves no entry.
inline std::size_t GuardRegistryEntryCountForTest() noexcept
{
    try {
        auto& state = GuardRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        return state.entries.size();
    }
    catch (...) {
        return 0;
    }
}
} // namespace Detail

inline bool RegisterAttachedPartCaptureGuard(const HostFeature* feature,
    const std::uint64_t attachmentId, PartCaptureGuard* guard) noexcept
{
    if (!feature || attachmentId == 0 || !guard) return false;
    try {
        auto& state = Detail::GuardRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        return state.entries.emplace(
            Detail::GuardAttachKey{feature, attachmentId},
            Detail::GuardEntry{guard, std::this_thread::get_id()}).second;
    }
    catch (...) {
        return false;
    }
}

inline void UnregisterAttachedPartCaptureGuard(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return;
    try {
        auto& state = Detail::GuardRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        state.entries.erase(Detail::GuardAttachKey{feature, attachmentId});
    }
    catch (...) {
        // noexcept teardown path: a lock failure leaves the entry in place;
        // no exception may escape.
    }
}

inline PartCaptureGuard* GetAttachedPartCaptureGuard(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return nullptr;
    try {
        auto& state = Detail::GuardRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        const auto found = state.entries.find(Detail::GuardAttachKey{feature, attachmentId});
        if (found == state.entries.end()) return nullptr;
        // The guard is non-owning and owner-thread only; a probe from another
        // Host owner thread fails closed instead of exposing it.
        if (found->second.ownerThread != std::this_thread::get_id()) return nullptr;
        return found->second.guard;
    }
    catch (...) {
        return nullptr;
    }
}

// Instance directory bridge. Each HostInputRegistry owns exactly one directory;
// the runtime only holds HostInputPort&, so the port overload resolves the
// owning registry instance without widening the public HostInputPort surface.
PartCaptureGuardDirectory* GetPartCaptureGuardDirectory(HostInputPort& port);
PartCaptureGuardDirectory* GetPartCaptureGuardDirectory(HostInputRegistry& registry);

} // namespace FeatureInternal
