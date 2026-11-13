// 测试用途：验证输入处理器注册、查找、冲突处理和注销。
#include "HostInputRegistryTests.h"

#include "Host/Internal/PartCaptureGuard.h"
#include "Host/HostInputRegistry.h"
#include "Host/HostRoutes.h"
#include "Host/Types/HostRequestTypes.h"
#include "Host/Types/HostSessionTypes.h"
#include "ViewContext.h"

#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

class TestInputEndpoint final : public HostInputEndpoint {
public:
    HostInputResult SendInput(const HostInputEvent& event) override
    {
        return {
            event.kind != HostInputKind::None,
            true,
            true,
            HostErrorCode::None,
            {} };
    }
};

static_assert(std::is_enum_v<HostInputMode>);
static_assert(std::is_enum_v<HostInputKind>);
static_assert(std::is_base_of_v<HostInputEndpoint, TestInputEndpoint>);

void SetExpect(bool isExpected, const char* message, int& failureCount)
{
    if (!isExpected) {
        std::cerr << message << '\n';
        ++failureCount;
    }
}

InteractionEvent BuildEvent(InteractionEventKind kind)
{
    InteractionEvent event;
    event.eventKind = kind;
    return event;
}

HostViewTargets GetAllViews()
{
    HostViewTargets targets;
    targets.viewIds = { "primary", "slice" };
    return targets;
}

void StartPublicContractCase(int& failureCount)
{
    HostInputEvent event;
    event.viewId = "slice";
    event.kind = HostInputKind::PrimaryPress;
    event.x = 12;
    event.y = 24;

    HostRenderViewConfig view;
    view.inputMode = HostInputMode::HostInjected;

    TestInputEndpoint endpoint;
    const auto result = endpoint.SendInput(event);
    SetExpect(
        result.isSucceeded && result.isHandled
            && result.isDefaultSuppressed
            && result.errorCode == HostErrorCode::None
            && view.inputMode == HostInputMode::HostInjected,
        "Host input public contract should expose stable result fields.",
        failureCount);
}

void StartBindingAndPhaseCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto primary = std::make_shared<ViewContextStub>();
    auto slice = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, primary);
    views->CreateView("slice", HostRenderViewRole::FrontBackSlice, slice);
    HostInputRegistry registry(views->GetViewDirectory());
    SetExpect(
        registry.Start(GetAllViews()),
        "Registry should install all stable view callbacks.",
        failureCount);

    HostInputBinding invalid;
    invalid.featureId = "invalid";
    SetExpect(
        !registry.GetFeaturePort().AttachInput(std::move(invalid)),
        "Registry should reject an incomplete binding.",
        failureCount);

    std::vector<std::string> order;
    std::vector<InteractionEventKind> observedKinds;
    bool hasExactViewId = true;
    HostInputBinding primaryBinding;
    primaryBinding.featureId = "feature.primary";
    primaryBinding.targetViews.viewIds = { "primary" };
    primaryBinding.onInput = [&](const InteractionEvent& event) {
        order.push_back("feature");
        observedKinds.push_back(event.eventKind);
        hasExactViewId = hasExactViewId && event.viewId == "primary";
        return InteractionResult{};
    };
    SetExpect(
        registry.GetFeaturePort().AttachInput(std::move(primaryBinding)),
        "Registry should attach a feature binding.",
        failureCount);

    HostInputBinding duplicate;
    duplicate.featureId = "feature.primary";
    duplicate.targetViews.viewIds = { "primary" };
    duplicate.onInput = [](const InteractionEvent&) {
        return InteractionResult{};
    };
    SetExpect(
        !registry.GetFeaturePort().AttachInput(std::move(duplicate)),
        "Registry should reject a duplicate feature id.",
        failureCount);

    int sliceCount = 0;
    HostInputBinding sliceBinding;
    sliceBinding.featureId = "feature.slice";
    sliceBinding.targetViews.viewIds = { "slice" };
    sliceBinding.onInput = [&](const InteractionEvent& event) {
        ++sliceCount;
        hasExactViewId = hasExactViewId && event.viewId == "slice";
        return InteractionResult{};
    };
    SetExpect(
        registry.GetFeaturePort().AttachInput(std::move(sliceBinding)),
        "Registry should attach an independent target binding.",
        failureCount);

    HostViewTargets hostTargets;
    hostTargets.viewIds = { "primary", "slice" };
    int hostCount = 0;
    SetExpect(
        registry.SetHostInput(
            std::move(hostTargets),
            [&](const InteractionEvent& event,
                const std::string& viewId,
                HostRenderViewRole) {
                order.push_back("host");
                ++hostCount;
                hasExactViewId = hasExactViewId
                    && event.viewId == viewId;
                return InteractionResult{};
            }),
        "Registry should attach one HostExtension binding.",
        failureCount);

    const std::vector<InteractionEventKind> kinds{
        InteractionEventKind::WheelForward,
        InteractionEventKind::WheelBackward,
        InteractionEventKind::PrimaryPress,
        InteractionEventKind::PrimaryRelease,
        InteractionEventKind::SecondaryPress,
        InteractionEventKind::SecondaryRelease,
        InteractionEventKind::PointerMove,
        InteractionEventKind::KeyPress,
        InteractionEventKind::KeyRelease,
        InteractionEventKind::TextInput
    };
    for (const auto kind : kinds) {
        primary->OnInput(BuildEvent(kind));
    }
    slice->OnInput(BuildEvent(InteractionEventKind::KeyPress));

    bool isPhaseOrdered = order.size() == kinds.size() * 2 + 1;
    for (std::size_t index = 0;
        isPhaseOrdered && index < kinds.size(); ++index) {
        isPhaseOrdered = order[index * 2] == "feature"
            && order[index * 2 + 1] == "host";
    }
    SetExpect(
        isPhaseOrdered && hasExactViewId
            && observedKinds == kinds && hostCount == 11
            && sliceCount == 1,
        "Registry should route all input kinds by Feature then Host phase.",
        failureCount);

    SetExpect(
        registry.GetFeaturePort().DetachInput("feature.primary")
            && registry.GetFeaturePort().DetachInput("feature.slice")
            && registry.ClearHostInput()
            && registry.Stop(),
        "Registry bindings and stable callbacks should detach symmetrically.",
        failureCount);
}

void StartExceptionAndReentrancyCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, context);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    SetExpect(registry.Start(all),
        "Exception fixture should start registry.", failureCount);

    HostInputBinding throwing;
    throwing.featureId = "feature.throw";
    throwing.targetViews = all;
    throwing.onInput = [](const InteractionEvent&) -> InteractionResult {
        throw 1;
    };
    registry.GetFeaturePort().AttachInput(std::move(throwing));

    int nextCount = 0;
    HostInputBinding next;
    next.featureId = "feature.next";
    next.targetViews = all;
    next.onInput = [&](const InteractionEvent&) {
        ++nextCount;
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(next));
    const auto exceptionResult =
        context->OnInput(BuildEvent(InteractionEventKind::KeyPress));
    SetExpect(
        !exceptionResult.isSucceeded && nextCount == 1,
        "A throwing binding should report failure and allow the next binding.",
        failureCount);

    bool wasAttachAccepted = true;
    bool wasDetachAccepted = true;
    HostInputBinding reentrant;
    reentrant.featureId = "feature.reentrant";
    reentrant.targetViews = all;
    reentrant.onInput = [&](const InteractionEvent&) {
        HostInputBinding late;
        late.featureId = "feature.late";
        late.targetViews = all;
        late.onInput = [](const InteractionEvent&) {
            return InteractionResult{};
        };
        wasAttachAccepted =
            registry.GetFeaturePort().AttachInput(std::move(late));
        wasDetachAccepted =
            registry.GetFeaturePort().DetachInput("feature.reentrant");
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(reentrant));
    context->OnInput(BuildEvent(InteractionEventKind::KeyRelease));
    SetExpect(
        !wasAttachAccepted && !wasDetachAccepted,
        "Registry should reject structural changes from a callback stack.",
        failureCount);

    registry.GetFeaturePort().DetachInput("feature.throw");
    registry.GetFeaturePort().DetachInput("feature.next");
    registry.GetFeaturePort().DetachInput("feature.reentrant");
    SetExpect(registry.Stop(),
        "Exception fixture should stop cleanly.", failureCount);
}

void StartSemanticCaptureCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, context);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets targets;
    targets.viewIds = { "primary" };
    registry.Start(targets);
    HostSemanticTarget current;
    current.display = { "primary", "feature.semantic", "parts", { { 1, 2 }, 1 },
        { "feature.semantic", 3, 4 } };
    current.objectId = "part-a";
    current.sceneEpoch = 5;
    current.resultRevision = 6;
    int pickCount = 0;
    std::vector<HostSemanticTarget> captured;
    int cancelCount = 0;
    HostInputBinding binding;
    binding.featureId = "feature.semantic";
    binding.targetViews = targets;
    binding.getTarget = [&](const auto&) { ++pickCount; return std::optional<HostSemanticTarget>{ current }; };
    SetExpect(!registry.GetFeaturePort().AttachInput(binding),
        "Semantic resolver and input callback must be paired.", failureCount);
    binding.onTargetInput = [&](const auto& event, const auto& target) {
        captured.push_back(target);
        if (event.eventKind == InteractionEventKind::Cancel) ++cancelCount;
        return InteractionResult{ true, true };
    };
    registry.GetFeaturePort().AttachInput(std::move(binding));
    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    current.objectId = "part-b";
    ++current.resultRevision;
    context->OnInput(BuildEvent(InteractionEventKind::PointerMove));
    context->OnInput(BuildEvent(InteractionEventKind::PrimaryRelease));
    SetExpect(pickCount == 1 && captured.size() == 3
        && captured.back().objectId == "part-a" && captured.back().resultRevision == 6,
        "Captured semantic identity must stay frozen through Move and Release.", failureCount);
    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    SetExpect(registry.GetFeaturePort().DetachInput("feature.semantic") && cancelCount == 1
        && captured.back().objectId == "part-b", "Detach cancels the exact semantic preview.", failureCount);
    registry.Stop();
}

void StartCaptureAndDetachCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, context);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    registry.Start(all);

    int ownerMoveCount = 0;
    int fallbackMoveCount = 0;
    int releaseCount = 0;
    int cancelCount = 0;
    bool isCancelFailing = true;
    HostInputBinding owner;
    owner.featureId = "feature.owner";
    owner.targetViews = all;
    owner.onInput = [&](const InteractionEvent& event) {
        if (event.eventKind == InteractionEventKind::PrimaryPress) {
            return InteractionResult{ true, true };
        }
        if (event.eventKind == InteractionEventKind::PointerMove) {
            ++ownerMoveCount;
            return InteractionResult{
                false,
                false,
                false,
                InteractionFailureReason::StateRejected };
        }
        if (event.eventKind == InteractionEventKind::PrimaryRelease) {
            ++releaseCount;
            return InteractionResult{
                true,
                true,
                releaseCount > 1,
                releaseCount > 1
                    ? InteractionFailureReason::None
                    : InteractionFailureReason::CleanupRejected };
        }
        if (event.eventKind == InteractionEventKind::Cancel) {
            ++cancelCount;
            return InteractionResult{
                true,
                true,
                !isCancelFailing,
                isCancelFailing
                    ? InteractionFailureReason::CleanupRejected
                    : InteractionFailureReason::None };
        }
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(owner));

    HostInputBinding fallback;
    fallback.featureId = "feature.fallback";
    fallback.targetViews = all;
    fallback.onInput = [&](const InteractionEvent& event) {
        if (event.eventKind == InteractionEventKind::PointerMove) {
            ++fallbackMoveCount;
            return InteractionResult{ true, false };
        }
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(fallback));

    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    context->OnInput(BuildEvent(InteractionEventKind::PointerMove));
    const auto failedRelease =
        context->OnInput(BuildEvent(InteractionEventKind::PrimaryRelease));
    const auto retryRelease =
        context->OnInput(BuildEvent(InteractionEventKind::PrimaryRelease));
    context->OnInput(BuildEvent(InteractionEventKind::PointerMove));
    SetExpect(
        ownerMoveCount == 2 && fallbackMoveCount == 1
            && !failedRelease.isSucceeded && retryRelease.isSucceeded
            && releaseCount == 2,
        "Registry continuation should retain a failed release without fallback.",
        failureCount);

    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    const bool firstDetach =
        registry.GetFeaturePort().DetachInput("feature.owner");
    isCancelFailing = false;
    const bool retryDetach =
        registry.GetFeaturePort().DetachInput("feature.owner");
    SetExpect(
        !firstDetach && retryDetach && cancelCount == 2,
        "Detach should retry the exact Router-owned capture before removing a binding.",
        failureCount);

    registry.GetFeaturePort().DetachInput("feature.fallback");
    SetExpect(registry.Stop(),
        "Capture fixture should stop cleanly.", failureCount);
}

void StartAtomicPressCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, context);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    registry.Start(all);

    int followerMoveCount = 0;
    HostInputBinding failed;
    failed.featureId = "feature.failed";
    failed.targetViews = all;
    failed.onInput = [](const InteractionEvent& event) {
        if (event.eventKind == InteractionEventKind::PrimaryPress) {
            return InteractionResult{
                true,
                true,
                false,
                InteractionFailureReason::StateRejected };
        }
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(failed));
    HostInputBinding follower;
    follower.featureId = "feature.follower";
    follower.targetViews = all;
    follower.onInput = [&](const InteractionEvent& event) {
        if (event.eventKind == InteractionEventKind::PointerMove) {
            ++followerMoveCount;
        }
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(follower));

    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    context->OnInput(BuildEvent(InteractionEventKind::PointerMove));
    SetExpect(
        followerMoveCount == 1,
        "A handled but failed press should not leave an orphan capture.",
        failureCount);

    registry.GetFeaturePort().DetachInput("feature.failed");
    registry.GetFeaturePort().DetachInput("feature.follower");
    registry.Stop();
}

void StartStableCallbackLifecycleCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto primary = std::make_shared<ViewContextStub>();
    auto slice = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, primary);
    views->CreateView("slice", HostRenderViewRole::FrontBackSlice, slice);

    int oldCallbackCount = 0;
    slice->SetInputHandler(
        [&](const InteractionEvent&) {
            ++oldCallbackCount;
            return InteractionDispatch{
                InteractionResult{ true, false }, nullptr };
        },
        { InteractionEventKind::KeyPress });
    slice->SetInputSetFailCount(1);

    HostInputRegistry registry(views->GetViewDirectory());
    const bool firstStart = registry.Start(GetAllViews());
    slice->OnInput(BuildEvent(InteractionEventKind::KeyPress));
    SetExpect(
        !firstStart && oldCallbackCount == 1
            && primary->GetInputClearCount() == 1,
        "A partial Start failure should restore installed views and preserve the rejected view callback.",
        failureCount);

    SetExpect(
        registry.Start(GetAllViews()),
        "Registry Start should succeed after the transient install failure.",
        failureCount);
    primary->SetInputClearFailCount(1);
    const int sliceClearBefore = slice->GetInputClearCount();
    const bool firstStop = registry.Stop();
    const int sliceClearAfter = slice->GetInputClearCount();
    const bool retryStop = registry.Stop();
    SetExpect(
        !firstStop && retryStop
            && sliceClearAfter == sliceClearBefore + 1
            && slice->GetInputClearCount() == sliceClearAfter,
        "Registry Stop should retry only installed routes whose clear failed.",
        failureCount);
}

void StartEndpointMappingCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto native = std::make_shared<ViewContextStub>(false);
    auto injected = std::make_shared<ViewContextStub>(true);
    views->CreateView(
        "native", HostRenderViewRole::Primary3D, native,
        HostInputMode::NativeInteractor);
    views->CreateView(
        "injected", HostRenderViewRole::Composite3D, injected,
        HostInputMode::HostInjected);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "native", "injected" };
    registry.Start(all);

    std::vector<InteractionEventKind> observedKinds;
    InteractionEvent observed;
    HostInputBinding binding;
    binding.featureId = "feature.endpoint";
    binding.targetViews.viewIds = { "injected" };
    binding.onInput = [&](const InteractionEvent& event) {
        observed = event;
        observedKinds.push_back(event.eventKind);
        return InteractionResult{};
    };
    registry.GetFeaturePort().AttachInput(std::move(binding));

    const std::vector<std::pair<HostInputKind, InteractionEventKind>> kinds{
        { HostInputKind::WheelForward, InteractionEventKind::WheelForward },
        { HostInputKind::WheelBackward, InteractionEventKind::WheelBackward },
        { HostInputKind::PrimaryPress, InteractionEventKind::PrimaryPress },
        { HostInputKind::PrimaryRelease, InteractionEventKind::PrimaryRelease },
        { HostInputKind::SecondaryPress, InteractionEventKind::SecondaryPress },
        { HostInputKind::SecondaryRelease, InteractionEventKind::SecondaryRelease },
        { HostInputKind::PointerMove, InteractionEventKind::PointerMove },
        { HostInputKind::KeyPress, InteractionEventKind::KeyPress },
        { HostInputKind::KeyRelease, InteractionEventKind::KeyRelease },
        { HostInputKind::TextInput, InteractionEventKind::TextInput }
    };
    bool areMapped = true;
    for (const auto& kind : kinds) {
        HostInputEvent event;
        event.viewId = "injected";
        event.kind = kind.first;
        event.x = 41;
        event.y = 52;
        event.isShiftDown = true;
        event.isCtrlDown = true;
        event.isAltDown = true;
        event.keyCode = 'E';
        event.keySym = "Endpoint";
        const auto result = registry.SendInput(event);
        areMapped = areMapped && result.isSucceeded
            && !observedKinds.empty()
            && observedKinds.back() == kind.second
            && observed.viewId == event.viewId
            && observed.x == event.x && observed.y == event.y
            && observed.isShiftDown && observed.isCtrlDown
            && observed.isAltDown && observed.keyCode == event.keyCode
            && observed.keySym == event.keySym;
    }

    HostInputEvent invalid;
    const auto invalidResult = registry.SendInput(invalid);
    invalid.viewId = "missing";
    invalid.kind = HostInputKind::KeyPress;
    const auto missingResult = registry.SendInput(invalid);
    invalid.viewId = "native";
    const auto nativeResult = registry.SendInput(invalid);
    SetExpect(
        areMapped && observedKinds.size() == kinds.size()
            && !invalidResult.isSucceeded
            && invalidResult.errorCode == HostErrorCode::RequestRejected
            && !missingResult.isSucceeded
            && missingResult.errorCode == HostErrorCode::RequestRejected
            && !nativeResult.isSucceeded
            && nativeResult.errorCode == HostErrorCode::RequestRejected,
        "Endpoint should map all kinds and reject invalid or native routes.",
        failureCount);

    registry.GetFeaturePort().DetachInput("feature.endpoint");
    registry.Stop();
}

class RecordingPartCaptureGuard final
    : public FeatureInternal::PartCaptureGuard
{
public:
    void CommitProvisional(std::string_view viewId,
        const HostSemanticTarget&) noexcept override
    {
        ++commits;
        try { lastView = std::string(viewId); } catch (...) {}
    }
    void RollbackProvisional(std::string_view viewId,
        const HostSemanticTarget&) noexcept override
    {
        ++rollbacks;
        try { lastView = std::string(viewId); } catch (...) {}
    }
    int commits = 0;
    int rollbacks = 0;
    std::string lastView;
};

HostSemanticTarget BuildGuardTarget()
{
    HostSemanticTarget target;
    target.display = { "primary", "feature.semantic", "parts",
        { { 1, 2 }, 1 }, { "feature.semantic", 3, 4 } };
    target.objectId = "part-a";
    target.sceneEpoch = 5;
    target.resultRevision = 6;
    return target;
}

void StartPartCaptureGuardDirectoryCase(int& failureCount)
{
    auto viewsA = std::make_shared<HostRouteStub>();
    auto contextA = std::make_shared<ViewContextStub>();
    viewsA->CreateView("primary", HostRenderViewRole::Primary3D, contextA);
    HostInputRegistry registryA(viewsA->GetViewDirectory());
    auto viewsB = std::make_shared<HostRouteStub>();
    auto contextB = std::make_shared<ViewContextStub>();
    viewsB->CreateView("primary", HostRenderViewRole::Primary3D, contextB);
    HostInputRegistry registryB(viewsB->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    SetExpect(registryA.Start(all) && registryB.Start(all),
        "Capture guard fixture should start both registries.", failureCount);

    auto* directoryA =
        FeatureInternal::GetPartCaptureGuardDirectory(registryA.GetFeaturePort());
    auto* directoryB =
        FeatureInternal::GetPartCaptureGuardDirectory(registryB.GetFeaturePort());
    SetExpect(directoryA && directoryB && directoryA != directoryB,
        "Each HostInputRegistry owns an independent capture guard directory.",
        failureCount);
    if (!directoryA || !directoryB) {
        registryA.Stop();
        registryB.Stop();
        return;
    }

    RecordingPartCaptureGuard guardA;
    RecordingPartCaptureGuard guardB;
    SetExpect(
        !directoryA->InstallPartCaptureGuard("", 11, &guardA)
            && !directoryA->InstallPartCaptureGuard("feature.semantic", 0, &guardA)
            && !directoryA->InstallPartCaptureGuard("feature.semantic", 11, nullptr)
            && !directoryA->GetPartCaptureGuard("feature.semantic"),
        "Capture guard directory rejects incomplete ownership.",
        failureCount);
    SetExpect(
        directoryA->InstallPartCaptureGuard("feature.semantic", 11, &guardA)
            && directoryA->GetPartCaptureGuard("feature.semantic") == &guardA
            && directoryB->GetPartCaptureGuard("feature.semantic") == nullptr,
        "Capture guard install is visible only in its own registry.",
        failureCount);
    SetExpect(
        directoryA->InstallPartCaptureGuard("feature.semantic", 11, &guardA)
            && !directoryA->InstallPartCaptureGuard("feature.semantic", 12, &guardB)
            && !directoryA->InstallPartCaptureGuard("feature.semantic", 11, &guardB)
            && directoryA->GetPartCaptureGuard("feature.semantic") == &guardA,
        "Capture guard directory rejects a second owner for one feature id.",
        failureCount);
    directoryA->RemovePartCaptureGuard("feature.semantic", 12);
    SetExpect(directoryA->GetPartCaptureGuard("feature.semantic") == &guardA,
        "A stale attachment cannot remove another attachment's guard.",
        failureCount);
    directoryA->RemovePartCaptureGuard("feature.semantic", 11);
    SetExpect(directoryA->GetPartCaptureGuard("feature.semantic") == nullptr
            && directoryA ==
                FeatureInternal::GetPartCaptureGuardDirectory(registryA.GetFeaturePort()),
        "Capture guard removal clears only the owning attachment.",
        failureCount);

    // Routing: the registry commits an accepted takeover and rolls back every
    // rejected or failed one on the owning instance only.
    RecordingPartCaptureGuard routeA;
    RecordingPartCaptureGuard routeB;
    directoryA->InstallPartCaptureGuard("feature.semantic", 21, &routeA);
    directoryB->InstallPartCaptureGuard("feature.semantic", 22, &routeB);
    std::optional<HostSemanticTarget> nextTarget{ BuildGuardTarget() };
    bool isHandled = true;
    bool isSucceeded = true;
    int dispatchCount = 0;
    const auto makeBinding = [&] {
        HostInputBinding binding;
        binding.featureId = "feature.semantic";
        binding.targetViews = all;
        binding.getTarget = [&](const InteractionEvent&) { return nextTarget; };
        binding.onTargetInput = [&](const InteractionEvent&, const HostSemanticTarget&) {
            ++dispatchCount;
            return InteractionResult{ isHandled, true, isSucceeded };
        };
        return binding;
    };
    SetExpect(
        registryA.GetFeaturePort().AttachInput(makeBinding())
            && registryB.GetFeaturePort().AttachInput(makeBinding()),
        "Capture guard route fixture should attach both bindings.", failureCount);

    contextA->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    SetExpect(routeA.commits == 1 && routeA.rollbacks == 0
            && routeA.lastView == "primary"
            && routeB.commits == 0 && routeB.rollbacks == 0,
        "An accepted takeover commits only its own registry's guard.",
        failureCount);
    contextA->OnInput(BuildEvent(InteractionEventKind::PrimaryRelease));

    isSucceeded = false;
    contextA->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    SetExpect(routeA.commits == 1 && routeA.rollbacks == 1
            && routeB.rollbacks == 0,
        "A handled but failed takeover rolls its guard back.", failureCount);

    isSucceeded = true;
    isHandled = true;
    auto invalid = *nextTarget;
    invalid.display.viewId = "other";
    nextTarget = invalid;
    const int dispatchBeforeInvalid = dispatchCount;
    contextA->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    SetExpect(routeA.rollbacks == 2 && dispatchCount == dispatchBeforeInvalid,
        "A registry-rejected target is rolled back without dispatch.", failureCount);

    nextTarget.reset();
    contextA->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    SetExpect(routeA.rollbacks == 2,
        "A press without a target does not touch the capture guard.", failureCount);

    nextTarget = BuildGuardTarget();
    contextB->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    SetExpect(routeB.commits == 1 && routeB.rollbacks == 0
            && routeA.commits == 1 && routeA.rollbacks == 2,
        "A second Host routes its capture to its own registry instance.",
        failureCount);
    contextB->OnInput(BuildEvent(InteractionEventKind::PrimaryRelease));

    registryA.GetFeaturePort().DetachInput("feature.semantic");
    registryB.GetFeaturePort().DetachInput("feature.semantic");
    registryA.Stop();
    registryB.Stop();
}

// A handled but failed press whose widget still owns an active capture is a
// retained gesture: the provisional target must be committed, not rolled back,
// and Release/Cancel must still reach the same captured handler.
void StartFailedPressCaptureRetainCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, context);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    SetExpect(registry.Start(all),
        "Failed-press capture fixture should start.", failureCount);
    auto* directory =
        FeatureInternal::GetPartCaptureGuardDirectory(registry.GetFeaturePort());
    SetExpect(directory != nullptr,
        "Failed-press capture fixture should expose its guard directory.",
        failureCount);
    if (!directory) {
        registry.Stop();
        return;
    }
    RecordingPartCaptureGuard guard;
    SetExpect(directory->InstallPartCaptureGuard("feature.retain", 31, &guard),
        "Failed-press guard install failed.", failureCount);

    bool isCaptureActive = false;
    bool isPressSucceeded = false;
    int pressCount = 0;
    int moveCount = 0;
    int releaseCount = 0;
    int cancelCount = 0;
    HostSemanticTarget retainTarget = BuildGuardTarget();
    retainTarget.display.featureId = "feature.retain";
    HostInputBinding binding;
    binding.featureId = "feature.retain";
    binding.targetViews = all;
    binding.getTarget = [retainTarget](const InteractionEvent&) {
        return std::optional<HostSemanticTarget>{ retainTarget };
    };
    binding.getIsCaptureActive = [&](std::string_view) {
        return isCaptureActive;
    };
    binding.onTargetInput = [&](const InteractionEvent& event,
        const HostSemanticTarget&) {
        if (event.eventKind == InteractionEventKind::PrimaryPress) {
            ++pressCount;
            isCaptureActive = true;
            return InteractionResult{ true, true, isPressSucceeded,
                isPressSucceeded ? InteractionFailureReason::None
                                 : InteractionFailureReason::StateRejected };
        }
        if (event.eventKind == InteractionEventKind::PointerMove) {
            ++moveCount;
            return InteractionResult{ true, true };
        }
        if (event.eventKind == InteractionEventKind::PrimaryRelease) {
            ++releaseCount;
            isCaptureActive = false;
            return InteractionResult{ true, true };
        }
        if (event.eventKind == InteractionEventKind::Cancel) {
            ++cancelCount;
            isCaptureActive = false;
            return InteractionResult{ true, true };
        }
        return InteractionResult{};
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(binding)),
        "Failed-press capture binding should attach.", failureCount);

    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    const bool isPressRetained =
        pressCount == 1 && guard.commits == 1 && guard.rollbacks == 0;
    context->OnInput(BuildEvent(InteractionEventKind::PointerMove));
    context->OnInput(BuildEvent(InteractionEventKind::PrimaryRelease));
    SetExpect(isPressRetained && moveCount == 1 && releaseCount == 1
            && !isCaptureActive && guard.commits == 1 && guard.rollbacks == 0,
        "A failed press with an active capture was rolled back or lost its Release.",
        failureCount);

    isPressSucceeded = false;
    context->OnInput(BuildEvent(InteractionEventKind::PrimaryPress));
    const bool isCancelRetained =
        pressCount == 2 && guard.commits == 2 && guard.rollbacks == 0;
    SetExpect(registry.GetFeaturePort().DetachInput("feature.retain")
            && isCancelRetained && cancelCount == 1
            && !isCaptureActive && guard.commits == 2 && guard.rollbacks == 0,
        "A failed capture did not settle through Cancel.", failureCount);

    registry.Stop();
}

} // namespace

int HostInputRegistrySuite::GetFailCount() const
{
    int failureCount = 0;
    StartPublicContractCase(failureCount);
    StartBindingAndPhaseCase(failureCount);
    StartExceptionAndReentrancyCase(failureCount);
    StartCaptureAndDetachCase(failureCount);
    StartFailedPressCaptureRetainCase(failureCount);
    StartSemanticCaptureCase(failureCount);
    StartAtomicPressCase(failureCount);
    StartStableCallbackLifecycleCase(failureCount);
    StartEndpointMappingCase(failureCount);
    StartPartCaptureGuardDirectoryCase(failureCount);
    return failureCount;
}
