#pragma once

#include <cstddef>
#include <cstdint>

// Source-only stop state machine storage. The existing public session keeps its
// current behavior until the Phase 1 bridge wires this control in B3.
namespace HostInternal {

enum class StopState : std::uint8_t {
    Stopped,
    Building,
    Running,
    StopRequested,
    Stopping,
    StopPending
};

class StopControl final {
public:
    StopState GetState() const noexcept { return m_state; }
    void SetState(const StopState state) noexcept { m_state = state; }

    bool SendPendingStops() noexcept
    {
        if (m_state != StopState::StopPending) return false;
        m_state = StopState::Stopping;
        return true;
    }

    std::size_t GetPendingStopCount() const noexcept { return m_pendingStops; }
    void SetPendingStopCount(const std::size_t count) noexcept { m_pendingStops = count; }

private:
    StopState m_state = StopState::Stopped;
    std::size_t m_pendingStops = 0;
};

} // namespace HostInternal
