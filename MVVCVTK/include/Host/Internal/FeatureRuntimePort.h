#pragma once

#include "Host/HostFeature.h"
#include "Host/Internal/FeatureDataTransition.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Interaction/Internal/InteractionRoutingTypes.h"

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
#include <utility>
#include <vector>

// Source-only two-direction ports plus the attach-scoped registration bridge.
// Neither direction is added to the installed HostFeature/FeatureHostControl
// virtual surface. The operation-state registry is process-wide but its
// container access is synchronized per registry; entries are keyed by
// HostFeature pointer + attachmentId and record the registering owner thread,
// so independent Host owner threads neither collide nor read each other's
// entries. Get returns a non-owning pointer only to that owner thread; callers
// invoke the provider after the registry lock has been released. Unregister is
// key-scoped and idempotent so attachment teardown never affects another owner.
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

class HostTriggerDispositionPort {
public:
    virtual ~HostTriggerDispositionPort() = default;
    virtual InteractionInternal::TriggerDispositionDelivery SetTriggerDisposition(
        const ActionContext&,
        InteractionInternal::ActionTriggerDisposition) = 0;
};

HostTriggerDispositionPort* GetHostTriggerDispositionPort(FeatureHostControl& host);

// The control is bound to one attachment; the input port stores its handler
// with that attachment's binding in the owning runtime.
class HostPendingCancelPort {
public:
    virtual ~HostPendingCancelPort() = default;
    virtual bool SetPendingCancelHandler(std::function<bool(const ActionContext&)>) = 0;
};

class HostInputPendingCancelPort {
public:
    virtual ~HostInputPendingCancelPort() = default;
    virtual bool SetPendingCancelHandler(std::string_view, std::function<bool(const ActionContext&)>) = 0;
};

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

// Test-only injection point: the registry allocator throws while set, so the
// registration failure path can be exercised without a public test interface.
inline std::atomic<bool>& OperationRegistryAllocationFailureForTest() noexcept
{
    static std::atomic<bool> fail{ false };
    return fail;
}

template <typename T>
struct OperationRegistryAllocator final {
    using value_type = T;
    using is_always_equal = std::true_type;

    OperationRegistryAllocator() noexcept = default;
    template <typename U>
    OperationRegistryAllocator(const OperationRegistryAllocator<U>&) noexcept
    {
    }

    [[nodiscard]] T* allocate(const std::size_t count)
    {
        if (OperationRegistryAllocationFailureForTest().load(std::memory_order_relaxed))
            throw std::bad_alloc();
        return std::allocator<T>{}.allocate(count);
    }
    void deallocate(T* ptr, const std::size_t count) noexcept
    {
        std::allocator<T>{}.deallocate(ptr, count);
    }
    template <typename U>
    bool operator==(const OperationRegistryAllocator<U>&) const noexcept
    {
        return true;
    }
    template <typename U>
    bool operator!=(const OperationRegistryAllocator<U>&) const noexcept
    {
        return false;
    }
};

struct OperationStateEntry final {
    OperationStateProvider* provider = nullptr;
    std::thread::id ownerThread;
};

struct OperationRegistryState final {
    std::mutex mutex;
    std::map<AttachKey, OperationStateEntry, std::less<AttachKey>,
        OperationRegistryAllocator<std::pair<const AttachKey, OperationStateEntry>>> entries;
};

inline OperationRegistryState& OperationRegistry()
{
    static OperationRegistryState state;
    return state;
}

// Test-only entry count, used to prove failed attach/destruction leaves no entry.
inline std::size_t OperationRegistryEntryCountForTest() noexcept
{
    try {
        auto& state = OperationRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        return state.entries.size();
    }
    catch (...) {
        return 0;
    }
}
} // namespace Detail

inline bool RegisterOperationStateProvider(const HostFeature* feature,
    const std::uint64_t attachmentId, OperationStateProvider* provider) noexcept
{
    if (!feature || attachmentId == 0 || !provider) return false;
    try {
        auto& state = Detail::OperationRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        return state.entries.emplace(
            Detail::AttachKey{feature, attachmentId},
            Detail::OperationStateEntry{provider, std::this_thread::get_id()}).second;
    }
    catch (...) {
        return false;
    }
}

inline void UnregisterOperationStateProvider(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return;
    try {
        auto& state = Detail::OperationRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        state.entries.erase(Detail::AttachKey{feature, attachmentId});
    }
    catch (...) {
        // noexcept teardown path: a lock failure leaves the entry in place;
        // no exception may escape.
    }
}

// White-box accessor for in-tree tests: returns the owner-thread registration's
// states without requiring the attachment id. Production reads stay keyed by
// the exact attachment through GetOperationStateProvider.
inline std::vector<HostInternal::FeatureOperationState> GetOperationStates(
    const HostFeature* feature) noexcept
{
    OperationStateProvider* provider = nullptr;
    if (!feature) return {};
    try {
        auto& state = Detail::OperationRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        const auto owner = std::this_thread::get_id();
        for (const auto& entry : state.entries) {
            if (entry.first.feature != feature || entry.second.ownerThread != owner)
                continue;
            provider = entry.second.provider;
            break;
        }
    }
    catch (...) {
        return {};
    }
    try {
        return provider
            ? provider->GetOperationStates()
            : std::vector<HostInternal::FeatureOperationState>{};
    }
    catch (...) {
        return {};
    }
}

inline OperationStateProvider* GetOperationStateProvider(const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature || attachmentId == 0) return nullptr;
    try {
        auto& state = Detail::OperationRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        const auto found = state.entries.find(Detail::AttachKey{feature, attachmentId});
        if (found == state.entries.end()) return nullptr;
        // The provider is non-owning and owner-thread only; a probe from another
        // Host owner thread fails closed instead of exposing it.
        if (found->second.ownerThread != std::this_thread::get_id()) return nullptr;
        return found->second.provider;
    }
    catch (...) {
        return nullptr;
    }
}

// Another registration for this feature means it may already be mounted under
// a different attachment; failed-attach cleanup must not tear that mount down.
// The current attempt's own (feature, attachmentId) is excluded so a post-attach
// failure still unloads the fresh B instead of preserving a half-mount.
inline bool HasOtherOperationStateProviderForFeature(
    const HostFeature* feature,
    const std::uint64_t attachmentId) noexcept
{
    if (!feature) return false;
    try {
        auto& state = Detail::OperationRegistry();
        const std::lock_guard<std::mutex> lock(state.mutex);
        for (const auto& entry : state.entries) {
            if (entry.first.feature == feature
                && entry.first.attachmentId != attachmentId) return true;
        }
        return false;
    }
    catch (...) {
        return false;
    }
}

} // namespace FeatureInternal
