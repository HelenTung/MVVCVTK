#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

class VtkAppHostSession;

namespace HostInternal {

enum class StopState : std::uint8_t {
    Stopped,
    Building,
    Running,
    StopRequested,
    Stopping,
    StopPending
};

StopState GetSessionStopState(const VtkAppHostSession& session) noexcept;

class StopControl final {
public:
    StopState GetState() const noexcept
    {
        return m_state.load(std::memory_order_acquire);
    }
    void SetState(const StopState state) noexcept
    {
        m_state.store(state, std::memory_order_release);
    }

    bool SendPendingStops() noexcept
    {
        if (GetState() != StopState::StopPending) return false;
        SetState(StopState::Stopping);
        return true;
    }

    std::size_t GetPendingStopCount() const noexcept
    {
        return m_pendingStops.load(std::memory_order_acquire);
    }
    void SetPendingStopCount(const std::size_t count) noexcept
    {
        m_pendingStops.store(count, std::memory_order_release);
    }

private:
    std::atomic<StopState> m_state{StopState::Stopped};
    std::atomic<std::size_t> m_pendingStops{0};
};

} // namespace HostInternal
