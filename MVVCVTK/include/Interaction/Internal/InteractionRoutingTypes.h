#pragma once

#include "Interaction/InteractionTypes.h"

#include <cstdint>
#include <exception>
#include <optional>

// Source-only router event/failure types; public input kinds keep only real
// input events and the three boolean result.
namespace InteractionInternal {

enum class RouterEventKind : std::uint8_t {
    Timer,
    ViewInteraction,
    Exit
};

struct RouterEvent final {
    InteractionEvent event;
    std::optional<RouterEventKind> routerKind;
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

    RouterInteractionResult() = default;
    RouterInteractionResult(const bool handled, const bool propagationStopped) noexcept
        : isHandled(handled)
        , isPropagationStopped(propagationStopped)
        , isSucceeded(true)
    {
    }
    RouterInteractionResult(
        const bool handled,
        const bool propagationStopped,
        const bool succeeded,
        const InteractionFailureReason reason = InteractionFailureReason::None) noexcept
        : isHandled(handled)
        , isPropagationStopped(propagationStopped)
        , isSucceeded(succeeded)
        , failureReason(reason)
    {
    }
    RouterInteractionResult(const ::InteractionResult& result) noexcept
        : isHandled(result.isHandled)
        , isPropagationStopped(result.isPropagationStopped)
        , isSucceeded(result.isSucceeded)
        , failureReason(result.isSucceeded
            ? InteractionFailureReason::None
            : InteractionFailureReason::StateRejected)
    {
    }
};

enum class ActionTriggerDisposition : std::uint8_t {
    Completed,
    Accepted,
    Unavailable,
    Invalid,
    Busy,
    Failed,
    AcceptedFailed,
    AcceptedCancelled
};

struct ActionTriggerOutcome final {
    ActionTriggerDisposition disposition = ActionTriggerDisposition::Unavailable;
    std::uint64_t requestId = 0;
};

class ViewNavigationFallbackPort {
public:
    virtual ~ViewNavigationFallbackPort() = default;
    virtual bool RequestNavigationFallback() = 0;
};

enum class TriggerDispositionDelivery : std::uint8_t {
    Delivered,
    NoPort,
    ForwardFailed,
    ContextRejected
};

class TriggerDispositionDeliveryFailure final : public std::exception {
public:
    explicit TriggerDispositionDeliveryFailure(
        const TriggerDispositionDelivery delivery) noexcept
        : m_delivery(delivery)
    {
    }
    const char* what() const noexcept override
    {
        return "interaction trigger disposition delivery failed";
    }
    TriggerDispositionDelivery GetDelivery() const noexcept
    {
        return m_delivery;
    }
private:
    TriggerDispositionDelivery m_delivery;
};

// Public callback surface: only the three booleans. The internal failure reason
// never crosses back to the public result.
inline ::InteractionResult ToPublicResult(
    const RouterInteractionResult& routed) noexcept
{
    ::InteractionResult result;
    result.isHandled = routed.isHandled;
    result.isPropagationStopped = routed.isPropagationStopped;
    result.isSucceeded = routed.isSucceeded;
    return result;
}

} // namespace InteractionInternal
