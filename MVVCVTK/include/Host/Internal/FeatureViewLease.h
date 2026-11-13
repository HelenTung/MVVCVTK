#pragma once

#include <atomic>
#include <thread>

// Source-only lease value; the public FeatureViewLease remains until B2/B4.
namespace HostInternal {

class FeatureViewLease final {
public:
    explicit FeatureViewLease(std::thread::id ownerThread) noexcept
        : m_ownerThread(ownerThread)
    {
    }

    bool GetIsActive() const noexcept { return m_isActive.load(); }
    bool GetIsOwnerThread() const noexcept { return m_ownerThread == std::this_thread::get_id(); }

    bool StopLease() noexcept
    {
        if (!GetIsOwnerThread()) return false;
        m_isActive = false;
        return true;
    }

private:
    std::thread::id m_ownerThread;
    std::atomic<bool> m_isActive{ true };
};

} // namespace HostInternal
