#include "DefaultNavigationPolicy.h"

#include "Interaction/Internal/InteractionRoutingTypes.h"

#include <cstdint>
#include <memory>

namespace {

using InteractionInternal::RouterInteractionResult;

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

InteractionEventKind GetReleaseKind(
    InteractionEventKind pressKind) noexcept
{
    if(pressKind==InteractionEventKind::MiddlePress)return InteractionEventKind::MiddleRelease;
    return pressKind == InteractionEventKind::SecondaryPress
        ? InteractionEventKind::SecondaryRelease
        : InteractionEventKind::PrimaryRelease;
}

class NavigationCapture final : public IInteractionCapture
{
public:
    NavigationCapture(
        IInteractionHandler& handler,
        InteractionEventKind releaseKind) noexcept
        : m_handler(handler)
        , m_releaseKind(releaseKind)
    {
    }

    InteractionCaptureKey GetKey() const noexcept override
    {
        return {
            0,
            static_cast<std::uint64_t>(
                reinterpret_cast<std::uintptr_t>(&m_handler)) };
    }

    InteractionEventKind GetReleaseKind() const noexcept override
    {
        return m_releaseKind;
    }

    bool GetIsActive() const noexcept override { return m_handler.GetIsCaptureActive(); }
    InteractionResult Send(const InteractionEvent& event) override
    {
        return m_handler.Send(event);
    }

private:
    IInteractionHandler& m_handler;
    InteractionEventKind m_releaseKind;
};

RouterInteractionResult GetAllocationFailure() noexcept
{
    return {
        true,
        true,
        false,
        InteractionInternal::InteractionFailureReason::StateRejected };
}

} // namespace

DefaultNavigationPolicy::DefaultNavigationPolicy(
    InteractionStatePort* statePort,
    SliceInputPort* slicePort,
    ModelInputPort* modelPort,
    RenderUpdatePort* updatePort,
    vtkPropPicker* picker,
    vtkRenderer* renderer,
    const NavigationBindings* bindings)
    : m_bindings(bindings ? bindings : &m_defaultBindings)
    , m_viewer2D(
        statePort, slicePort, modelPort, updatePort, picker, renderer, m_bindings)
    , m_viewer3D(
        statePort, slicePort, modelPort, updatePort, picker, renderer, m_bindings)
{
}

InteractionResult DefaultNavigationPolicy::Send(
    const InteractionEvent& event)
{
    RouterInteractionResult aggregate;
    const auto from2D = InteractionInternal::ToRouterResult(
        m_viewer2D.Send(event));
    MergeResult(aggregate, from2D);
    if (event.eventKind != InteractionEventKind::Cancel
        && from2D.isHandled) {
        return InteractionInternal::ToPublicResult(aggregate);
    }

    const auto from3D = InteractionInternal::ToRouterResult(
        m_viewer3D.Send(event));
    MergeResult(aggregate, from3D);
    return InteractionInternal::ToPublicResult(aggregate);
}

InteractionDispatch DefaultNavigationPolicy::Route(
    const InteractionEvent& event)
{
    const bool isPress =
        event.eventKind == InteractionEventKind::PrimaryPress
        || event.eventKind == InteractionEventKind::SecondaryPress
        || event.eventKind == InteractionEventKind::MiddlePress;
    if (!isPress) {
        return { Send(event), nullptr };
    }

    std::unique_ptr<IInteractionCapture> capture;
    try {
        capture = std::make_unique<NavigationCapture>(
            m_viewer2D, GetReleaseKind(event.eventKind));
    }
    catch (...) {
        return {
            InteractionInternal::ToPublicResult(GetAllocationFailure()),
            nullptr };
    }

    RouterInteractionResult aggregate;
    const auto from2D = InteractionInternal::ToRouterResult(
        m_viewer2D.Send(event));
    MergeResult(aggregate, from2D);
    if (from2D.isHandled) {
        return {
            InteractionInternal::ToPublicResult(aggregate),
            from2D.isSucceeded ? std::move(capture) : nullptr };
    }

    try {
        capture = std::make_unique<NavigationCapture>(
            m_viewer3D, GetReleaseKind(event.eventKind));
    }
    catch (...) {
        return {
            InteractionInternal::ToPublicResult(GetAllocationFailure()),
            nullptr };
    }
    const auto from3D = InteractionInternal::ToRouterResult(
        m_viewer3D.Send(event));
    MergeResult(aggregate, from3D);
    return {
        InteractionInternal::ToPublicResult(aggregate),
        from3D.isHandled && from3D.isSucceeded
            ? std::move(capture) : nullptr };
}
