#include "InteractionRouter.h"

#include "Interaction/Internal/InteractionRoutingTypes.h"

namespace {

using InteractionInternal::RouterInteractionResult;

class DispatchGuard final
{
public:
    explicit DispatchGuard(std::size_t& depth) noexcept
        : m_depth(depth)
    {
        ++m_depth;
    }

    ~DispatchGuard()
    {
        --m_depth;
    }

private:
    std::size_t& m_depth;
};

bool GetIsPointerEvent(InteractionEventKind eventKind) noexcept
{
    switch (eventKind) {
    case InteractionEventKind::PrimaryPress:
    case InteractionEventKind::PrimaryRelease:
    case InteractionEventKind::SecondaryPress:
    case InteractionEventKind::SecondaryRelease:
    case InteractionEventKind::MiddlePress:
    case InteractionEventKind::MiddleRelease:
    case InteractionEventKind::PointerMove:
        return true;
    default:
        return false;
    }
}

bool GetIsPointerPress(InteractionEventKind eventKind) noexcept
{
    return eventKind == InteractionEventKind::PrimaryPress
        || eventKind == InteractionEventKind::SecondaryPress
        || eventKind == InteractionEventKind::MiddlePress;
}

RouterInteractionResult GetReentrantFailure() noexcept
{
    return {
        true,
        true,
        false,
        InteractionInternal::InteractionFailureReason::StateRejected };
}

void MergeResult(
    RouterInteractionResult& aggregate,
    const RouterInteractionResult& result) noexcept
{
    aggregate.isHandled = aggregate.isHandled || result.isHandled;
    aggregate.isPropagationStopped =
        aggregate.isPropagationStopped || result.isPropagationStopped;
    if (!result.isSucceeded) {
        aggregate.isSucceeded = false;
        if (aggregate.failureReason
                == InteractionInternal::InteractionFailureReason::None) {
            aggregate.failureReason = result.failureReason;
        }
    }
}

} // namespace

bool InteractionRouter::AttachHandler(
    std::unique_ptr<IInteractionHandler> handler)
{
    if (!handler || m_capture || m_dispatchDepth != 0) {
        return false;
    }
    try {
        m_handlers.push_back(std::move(handler));
        return true;
    }
    catch (...) {
        return false;
    }
}

bool InteractionRouter::ClearHandlers()
{
    if (m_capture || m_dispatchDepth != 0) {
        return false;
    }
    m_handlers.clear();
    return true;
}

InteractionResult InteractionRouter::CancelCapture(
    const InteractionCaptureKey& key,
    const InteractionEvent& eve)
{
    if (m_dispatchDepth != 0) {
        return InteractionInternal::ToPublicResult(GetReentrantFailure());
    }
    if (!m_capture || m_capture->GetKey() != key) {
        return {};
    }

    DispatchGuard guard(m_dispatchDepth);
    auto cancel = eve;
    cancel.eventKind = InteractionEventKind::Cancel;
    auto result = InteractionInternal::ToRouterResult(m_capture->Send(cancel));
    if (result.isSucceeded) {
        m_capture.reset();
        m_captureHandler = nullptr;
    }
    return InteractionInternal::ToPublicResult(result);
}

InteractionResult InteractionRouter::SendCancel(const InteractionEvent& eve)
{
    if (m_dispatchDepth != 0) {
        return InteractionInternal::ToPublicResult(GetReentrantFailure());
    }

    DispatchGuard guard(m_dispatchDepth);
    auto cancel = eve;
    cancel.eventKind = InteractionEventKind::Cancel;
    RouterInteractionResult aggregate;

    IInteractionHandler* capturedHandler = nullptr;
    if (m_capture) {
        capturedHandler = m_captureHandler;
        const auto captured = InteractionInternal::ToRouterResult(
            m_capture->Send(cancel));
        MergeResult(aggregate, captured);
        if (!captured.isSucceeded) {
            return InteractionInternal::ToPublicResult(aggregate);
        }
        m_capture.reset();
        m_captureHandler = nullptr;
    }

    for (const auto& handler : m_handlers) {
        if (!handler || handler.get() == capturedHandler) continue;
        const auto routed = handler->Route(cancel);
        MergeResult(aggregate,
            InteractionInternal::ToRouterResult(routed.result));
    }
    return InteractionInternal::ToPublicResult(aggregate);
}

InteractionResult InteractionRouter::Dispatch(const InteractionEvent& eve,
    RouterDispatchMode mode)
{
    if (m_dispatchDepth != 0) {
        return InteractionInternal::ToPublicResult(GetReentrantFailure());
    }
    DispatchGuard guard(m_dispatchDepth);

    // Timer/ViewInteraction/Exit are router-internal kinds; they never own or
    // feed a pointer capture. Real input kinds stay on the public event enum in
    // Phase 1 and are classified as nullopt here.
    const bool isInputEvent =
        !InteractionInternal::GetRouterEventKind(eve.eventKind).has_value();
    if(m_capture&&!m_capture->GetIsActive()){m_capture.reset();m_captureHandler=nullptr;}
    if(isInputEvent&&m_capture&&GetIsPointerPress(eve.eventKind))return {true,true,true};
    if (isInputEvent && m_capture && (GetIsPointerEvent(eve.eventKind)||m_capture->GetReleaseKind()==InteractionEventKind::None
        &&(eve.eventKind==InteractionEventKind::WheelForward||eve.eventKind==InteractionEventKind::WheelBackward))) {
        const auto releaseKind = m_capture->GetReleaseKind();
        const auto result = InteractionInternal::ToRouterResult(
            m_capture->Send(eve));
        if (!m_capture->GetIsActive() || ((eve.eventKind == releaseKind||releaseKind==InteractionEventKind::None&&eve.phase==InputPhase::End) && result.isSucceeded && m_capture->GetCompletesOnRelease())) {
            m_capture.reset();
            m_captureHandler = nullptr;
        }
        return InteractionInternal::ToPublicResult(result);
    }

    // FirstMatch 的“命中”由 isHandled 决定并立即停止；Broadcast 始终遍历完整列表。
    // 两种模式都 OR 聚合传播停止状态，因此任一路径提出的停止请求都会保留到调用方。
    RouterInteractionResult aggregated;

    for (const auto& handler : m_handlers) {
        if (!handler) {
            continue;
        }

        auto routed = handler->Route(eve);
        const auto result = InteractionInternal::ToRouterResult(routed.result);

        // 传播停止状态做 OR 聚合，与 FirstMatch 的 isHandled 截断条件相互独立。
        if (result.isPropagationStopped) {
            aggregated.isPropagationStopped = true;
        }
        if (!result.isSucceeded) {
            aggregated.isSucceeded = false;
            if (aggregated.failureReason
                    == InteractionInternal::InteractionFailureReason::None) {
                aggregated.failureReason = result.failureReason;
            }
        }

        if (mode == RouterDispatchMode::FirstMatch && result.isHandled) {
            aggregated.isHandled = true;
            if ((GetIsPointerPress(eve.eventKind)||eve.phase==InputPhase::Begin)
                && (result.isSucceeded||routed.needsCaptureCleanup) && routed.capture && routed.capture->GetIsActive()) {
                m_capture = std::move(routed.capture);
                m_captureHandler = handler.get();
            }
            return InteractionInternal::ToPublicResult(aggregated);
        }

        if (result.isHandled) {
            aggregated.isHandled = true;
        }
    }

    return InteractionInternal::ToPublicResult(aggregated);
}

InteractionResult InteractionRouter::CancelCurrentCapture(const InteractionEvent& event) {
    if(!m_capture)return {};
    return CancelCapture(m_capture->GetKey(),event);
}
