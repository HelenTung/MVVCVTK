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

// Router-internal event classification. Timer/ViewInteraction/Exit still travel
// on the public enum in Phase 1 (deprecated values), but the router and its
// internal handlers branch on this internal kind.
inline std::optional<RouterEventKind> GetRouterEventKind(
    const InteractionEventKind kind) noexcept
{
    switch (kind) {
    case InteractionEventKind::Timer:
        return RouterEventKind::Timer;
    case InteractionEventKind::ViewInteraction:
        return RouterEventKind::ViewInteraction;
    case InteractionEventKind::Exit:
        return RouterEventKind::Exit;
    default:
        return std::nullopt;
    }
}

inline InteractionEventKind GetInteractionEventKind(
    const RouterEventKind kind) noexcept
{
    switch (kind) {
    case RouterEventKind::Timer:
        return InteractionEventKind::Timer;
    case RouterEventKind::ViewInteraction:
        return InteractionEventKind::ViewInteraction;
    case RouterEventKind::Exit:
        return InteractionEventKind::Exit;
    }
    return InteractionEventKind::None;
}

inline InteractionFailureReason ToRouterFailureReason(
    const ::InteractionFailureReason reason) noexcept
{
    switch (reason) {
    case ::InteractionFailureReason::None:
        return InteractionFailureReason::None;
    case ::InteractionFailureReason::StateRejected:
        return InteractionFailureReason::StateRejected;
    case ::InteractionFailureReason::RenderRejected:
        return InteractionFailureReason::RenderRejected;
    case ::InteractionFailureReason::CleanupRejected:
        return InteractionFailureReason::CleanupRejected;
    }
    return InteractionFailureReason::StateRejected;
}

inline RouterInteractionResult ToRouterResult(
    const ::InteractionResult& result) noexcept
{
    RouterInteractionResult routed;
    routed.isHandled = result.isHandled;
    routed.isPropagationStopped = result.isPropagationStopped;
    routed.isSucceeded = result.isSucceeded;
    routed.failureReason = result.isSucceeded
        ? InteractionFailureReason::None
        : ToRouterFailureReason(result.failureReason);
    return routed;
}

// Public callback surface: only the three booleans. The internal failure reason
// never crosses back to the public result.
inline ::InteractionResult ToPublicResult(
    const RouterInteractionResult& routed) noexcept
{
    ::InteractionResult result;
    result.isHandled = routed.isHandled;
    result.isPropagationStopped = routed.isPropagationStopped;
    result.isSucceeded = routed.isSucceeded;
    result.failureReason = ::InteractionFailureReason::None;
    return result;
}

} // namespace InteractionInternal
