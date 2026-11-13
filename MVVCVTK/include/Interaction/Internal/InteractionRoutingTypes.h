#pragma once

#include <cstdint>

// Source-only router event/failure types; public input kinds keep only real
// input events and the three boolean result.
namespace InteractionInternal {

enum class RouterEventKind : std::uint8_t {
    Timer,
    ViewInteraction,
    Exit
};

enum class InteractionFailureReason : std::uint8_t {
    None,
    StateRejected,
    RenderRejected,
    CleanupRejected
};

struct RouterInteractionResult final {
    bool isHandled = false;
    bool isPropagationStopped = false;
    bool isSucceeded = true;
    InteractionFailureReason failureReason = InteractionFailureReason::None;
};

} // namespace InteractionInternal
