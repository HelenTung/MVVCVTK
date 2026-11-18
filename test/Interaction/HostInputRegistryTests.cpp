// 测试用途：验证输入处理器注册、查找、冲突处理和注销。
#include "HostInputRegistryTests.h"

#include "Host/Internal/PartCaptureGuard.h"
#include "Host/HostInputRegistry.h"
#include "Host/HostRoutes.h"
#include "Host/Types/HostRequestTypes.h"
#include "Host/Types/HostSessionTypes.h"
#include "Interaction/InteractionControllerAccess.h"
#include "Interaction/Internal/InteractionRoutingTypes.h"
#include "ViewContext.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <stdexcept>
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

bool HasAction(
    const InteractionController& controller,
    const std::string& actionId,
    const std::string& ownerId)
{
    const auto actions = controller.GetActions();
    return std::any_of(
        actions.begin(), actions.end(),
        [&](const InteractionActionInfo& info) {
            return info.actionId == actionId && info.ownerId == ownerId;
        });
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
                false };
        }
        if (event.eventKind == InteractionEventKind::PrimaryRelease) {
            ++releaseCount;
            return InteractionResult{
                true,
                true,
                releaseCount > 1 };
        }
        if (event.eventKind == InteractionEventKind::Cancel) {
            ++cancelCount;
            return InteractionResult{
                true,
                true,
                !isCancelFailing };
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
                false };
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
            return InteractionResult{ true, true, isPressSucceeded };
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

InteractionActionInfo MakeKeyActionInfo(
    const char* actionId, const char* ownerId, const char key)
{
    InteractionActionInfo info;
    info.actionId = actionId;
    info.ownerId = ownerId;
    info.isTriggerable = true;
    InteractionActionBinding binding;
    binding.bindingKey = std::string(actionId) + ".key";
    binding.defaultBinding = {
        InputTriggerKind::KeyPress, InputMouseButton::None, 0, 0,
        static_cast<std::uint32_t>(key) };
    binding.supportedTriggers = { InputTriggerKind::KeyPress };
    info.bindings.push_back(std::move(binding));
    return info;
}

InteractionEvent MakeKeyEvent(const char key)
{
    InteractionEvent event;
    event.eventKind = InteractionEventKind::KeyPress;
    event.key = static_cast<std::uint32_t>(key);
    return event;
}

HostInputBinding MakeTriggerBinding(
    const char* featureId, const char* actionId, const char key)
{
    HostInputBinding binding;
    binding.featureId = featureId;
    binding.targetViews.viewIds = { "primary" };
    binding.onInput = [](const InteractionEvent&) {
        return InteractionResult{};
    };
    binding.actions.push_back(MakeKeyActionInfo(actionId, featureId, key));
    return binding;
}

// V5 #5/#6/#11/#14: the registered onTrigger wrapper must terminate a route
// for a non-delivered boundary result, while the direct onAction path keeps its
// existing success semantics and never reaches the boundary writer.
void StartTriggerDispositionRouteCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>();
    views->CreateView("primary", HostRenderViewRole::Primary3D, context);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    SetExpect(registry.Start(all),
        "Trigger disposition fixture should start.", failureCount);
    auto controller = registry.GetController();
    int fallbackCount = 0;
    InteractionControllerAccess::SetFallbackAction(*controller,
        [&](std::string_view, const ActionContext&) {
            ++fallbackCount;
            return MakeActionTriggerResult(
                ActionAdmissionStatus::Rejected, std::nullopt, 0);
        });

    int noPortTriggers = 0;
    auto noPort = MakeTriggerBinding(
        "feature.noPort", "test.noPort", 'Q');
    noPort.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++noPortTriggers;
        throw InteractionInternal::TriggerDispositionDeliveryFailure{
            InteractionInternal::TriggerDispositionDelivery::NoPort };
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(noPort)),
        "NoPort binding should attach.", failureCount);
    const auto noPortRoute = context->OnInput(MakeKeyEvent('Q'));
    SetExpect(noPortTriggers == 1 && noPortRoute.isHandled
            && noPortRoute.isPropagationStopped
            && !noPortRoute.isSucceeded && fallbackCount == 0,
        "NoPort boundary must terminate the route with fallback execute=0.",
        failureCount);

    int directTriggers = 0;
    HostInputBinding direct;
    direct.featureId = "feature.direct";
    direct.targetViews = all;
    direct.onInput = [](const InteractionEvent&) {
        return InteractionResult{};
    };
    direct.actions.push_back(MakeKeyActionInfo(
        "test.direct", "feature.direct", 'E'));
    direct.onAction = [](std::string_view, const InteractionEvent&,
        const std::optional<HostSemanticTarget>&) {
        return InteractionResult{ true, true, true };
    };
    direct.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++directTriggers;
        throw InteractionInternal::TriggerDispositionDeliveryFailure{
            InteractionInternal::TriggerDispositionDelivery::NoPort };
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(direct)),
        "Direct action binding should attach.", failureCount);
    const auto directRoute = context->OnInput(MakeKeyEvent('E'));
    SetExpect(directRoute.isHandled && directRoute.isSucceeded
            && directTriggers == 0,
        "Direct onAction path must not be terminated by a missing disposition writer.",
        failureCount);

    int forwardTriggers = 0;
    auto forward = MakeTriggerBinding(
        "feature.forward", "test.forward", 'W');
    forward.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++forwardTriggers;
        throw InteractionInternal::TriggerDispositionDeliveryFailure{
            InteractionInternal::TriggerDispositionDelivery::ForwardFailed };
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(forward)),
        "ForwardFailed binding should attach.", failureCount);
    const auto forwardRoute = context->OnInput(MakeKeyEvent('W'));
    SetExpect(forwardTriggers == 1 && forwardRoute.isHandled
            && !forwardRoute.isSucceeded && fallbackCount == 0,
        "ForwardFailed boundary must terminate the route.", failureCount);

    int invalidTriggers = 0;
    auto invalid = MakeTriggerBinding(
        "feature.invalid", "test.invalid", 'I');
    invalid.onTrigger = [&](std::string_view,
        const ActionContext& context) -> ActionTriggerResult {
        ++invalidTriggers;
        (void)InteractionControllerAccess::SetBoundaryDisposition(
            *controller, context,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        return MakeActionTriggerResult(
            ActionAdmissionStatus::Rejected, std::nullopt, 0);
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(invalid)),
        "Delivered Invalid binding should attach.", failureCount);
    const auto invalidRoute = context->OnInput(MakeKeyEvent('I'));
    SetExpect(invalidTriggers == 1 && invalidRoute.isHandled
            && invalidRoute.isPropagationStopped
            && !invalidRoute.isSucceeded && fallbackCount == 0,
        "Delivered Invalid disposition must terminate the route with fallback execute=0.",
        failureCount);

    int deliveredFailedTriggers = 0;
    auto deliveredFailed = MakeTriggerBinding(
        "feature.deliveredFailed", "test.deliveredFailed", 'F');
    deliveredFailed.onTrigger = [&](std::string_view,
        const ActionContext& context) -> ActionTriggerResult {
        ++deliveredFailedTriggers;
        (void)InteractionControllerAccess::SetBoundaryDisposition(
            *controller, context,
            InteractionInternal::ActionTriggerDisposition::Failed);
        return MakeActionTriggerResult(
            ActionAdmissionStatus::Rejected, std::nullopt, 0);
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(deliveredFailed)),
        "Delivered Failed binding should attach.", failureCount);
    const auto deliveredFailedRoute = context->OnInput(MakeKeyEvent('F'));
    SetExpect(deliveredFailedTriggers == 1
            && deliveredFailedRoute.isHandled
            && deliveredFailedRoute.isPropagationStopped
            && !deliveredFailedRoute.isSucceeded && fallbackCount == 0,
        "Delivered Failed disposition must terminate the route with fallback execute=0.",
        failureCount);

    int rejectedTriggers = 0;
    auto rejected = MakeTriggerBinding(
        "feature.rejected", "test.rejected", 'R');
    rejected.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++rejectedTriggers;
        return MakeActionTriggerResult(
            ActionAdmissionStatus::Rejected, std::nullopt, 0);
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(rejected)),
        "Rejected binding should attach.", failureCount);
    const auto rejectedRoute = context->OnInput(MakeKeyEvent('R'));
    ActionContext rejectedContext;
    rejectedContext.viewId = "primary";
    const auto rejectedOutcome =
        InteractionControllerAccess::TriggerDetailed(
            *controller, "test.rejected", rejectedContext);
    SetExpect(rejectedTriggers == 2 && rejectedRoute.isSucceeded
            && rejectedOutcome.disposition
                == InteractionInternal::ActionTriggerDisposition::Unavailable
            && fallbackCount == 0,
        "Plain rejected trigger after failures must continue without slot pollution.",
        failureCount);

    // V5 #4: a throwing cancel capture must surface as Failed and terminate the
    // route without executing the selected interaction.cancel action.
    int cancelSentinelExecutions = 0;
    SetExpect(InteractionControllerAccess::SetOwner(*controller, "primary", "test.cancel"),
        "Cancel capture owner should be set.", failureCount);
    auto cancelSentinel = MakeKeyActionInfo("interaction.cancel", "test.cancel", 'C');
    cancelSentinel.bindings.front().bindingKey = "test.cancel.key";
    SetExpect(InteractionControllerAccess::Register(*controller, cancelSentinel,
            { "primary" },
            [&](const ActionContext&) -> ActionTriggerResult {
                ++cancelSentinelExecutions;
                return MakeActionTriggerResult(
                    ActionAdmissionStatus::Accepted, ActionFinalStatus::Completed, 0);
            }),
        "Cancel capture sentinel should register.", failureCount);
    InteractionControllerAccess::SetCaptureCancel(*controller,
        [](const ActionContext&) -> ActionTriggerResult {
            throw std::runtime_error("cancel throw");
        });
    const auto cancelThrowRoute = context->OnInput(MakeKeyEvent('C'));
    InteractionControllerAccess::SetCaptureCancel(*controller, {});
    SetExpect(cancelThrowRoute.isHandled && cancelThrowRoute.isPropagationStopped
            && !cancelThrowRoute.isSucceeded && cancelSentinelExecutions == 0
            && fallbackCount == 0,
        "A throwing cancel capture must fail the route without executing the selected action.",
        failureCount);

    int stopTriggers = 0;
    auto stop = MakeTriggerBinding("feature.stop", "test.stop", 'S');
    stop.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++stopTriggers;
        InteractionControllerAccess::Stop(*controller);
        throw InteractionInternal::TriggerDispositionDeliveryFailure{
            InteractionInternal::TriggerDispositionDelivery::ContextRejected };
    };
    SetExpect(registry.GetFeaturePort().AttachInput(std::move(stop)),
        "Stop/failure binding should attach.", failureCount);
    const auto stopRoute = context->OnInput(MakeKeyEvent('S'));
    SetExpect(stopTriggers == 1 && stopRoute.isHandled
            && stopRoute.isPropagationStopped && !stopRoute.isSucceeded
            && fallbackCount == 0
            && !InteractionControllerAccess::GetIsValid(*controller),
        "Stop inside execute must still mark the same call Failed and terminate the route.",
        failureCount);
    registry.Stop();
}

// V5 #10: per-Host controllers own their disposition slot and fallback; a
// foreign context write is rejected without touching either controller.
void StartTriggerDispositionHostIsolationCase(int& failureCount)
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
        "Host isolation fixture should start both registries.", failureCount);
    auto controllerA = registryA.GetController();
    auto controllerB = registryB.GetController();
    int fallbackA = 0;
    int fallbackB = 0;
    InteractionControllerAccess::SetFallbackAction(*controllerA,
        [&](std::string_view, const ActionContext&) {
            ++fallbackA;
            return MakeActionTriggerResult(
                ActionAdmissionStatus::Rejected, std::nullopt, 0);
        });
    InteractionControllerAccess::SetFallbackAction(*controllerB,
        [&](std::string_view, const ActionContext&) {
            ++fallbackB;
            return MakeActionTriggerResult(
                ActionAdmissionStatus::Rejected, std::nullopt, 0);
        });

    int failuresA = 0;
    auto failing = MakeTriggerBinding("feature.a", "test.a.fail", 'Q');
    failing.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++failuresA;
        throw InteractionInternal::TriggerDispositionDeliveryFailure{
            InteractionInternal::TriggerDispositionDelivery::NoPort };
    };
    SetExpect(registryA.GetFeaturePort().AttachInput(std::move(failing)),
        "Isolation failure binding should attach.", failureCount);
    int successesA = 0;
    auto successA = MakeTriggerBinding(
        "feature.a.success", "test.a.success", 'Z');
    successA.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++successesA;
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            ActionFinalStatus::Completed, 0);
    };
    SetExpect(registryA.GetFeaturePort().AttachInput(std::move(successA)),
        "Isolation success binding should attach.", failureCount);
    int successesB = 0;
    auto successB = MakeTriggerBinding(
        "feature.b", "test.b.success", 'Q');
    successB.onTrigger = [&](std::string_view,
        const ActionContext&) -> ActionTriggerResult {
        ++successesB;
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            ActionFinalStatus::Completed, 0);
    };
    SetExpect(registryB.GetFeaturePort().AttachInput(std::move(successB)),
        "Second Host binding should attach.", failureCount);

    const auto routeA = contextA->OnInput(MakeKeyEvent('Q'));
    const auto routeB = contextB->OnInput(MakeKeyEvent('Q'));
    ActionContext foreign;
    foreign.viewId = "primary";
    const auto foreignDelivery =
        InteractionControllerAccess::SetBoundaryDisposition(*controllerA,
            foreign, InteractionInternal::ActionTriggerDisposition::Failed);
    const auto routeASuccess = contextA->OnInput(MakeKeyEvent('Z'));
    ActionContext successContext;
    successContext.viewId = "primary";
    const auto outcomeB = InteractionControllerAccess::TriggerDetailed(
        *controllerB, "test.b.success", successContext);
    SetExpect(failuresA == 1 && !routeA.isSucceeded
            && routeB.isSucceeded && successesB == 2
            && foreignDelivery
                == InteractionInternal::TriggerDispositionDelivery::ContextRejected
            && successesA == 1 && routeASuccess.isSucceeded
            && outcomeB.disposition
                == InteractionInternal::ActionTriggerDisposition::Completed
            && fallbackA == 0 && fallbackB == 0,
        "Two Hosts keep trigger disposition and fallback isolated per controller.",
        failureCount);
    registryA.Stop();
    registryB.Stop();
}

// B5: the post-publish bindings notification may throw; the inserted binding
// must be rolled back exactly, other owners must stay live, and the same
// feature id must retry.
void StartAttachNotifyRollbackCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>(true);
    views->CreateView(
        "primary", HostRenderViewRole::Primary3D, context,
        HostInputMode::HostInjected);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    SetExpect(registry.Start(all),
        "Notify rollback fixture should start.", failureCount);
    auto controller = registry.GetController();

    int keepInputs = 0;
    HostInputBinding keep;
    keep.featureId = "feature.notify.keep";
    keep.targetViews = all;
    keep.onInput = [&](const InteractionEvent&) {
        ++keepInputs;
        return InteractionResult{};
    };
    InteractionActionInfo keepAction;
    keepAction.actionId = "keep.action";
    keep.actions.push_back(keepAction);
    SetExpect(registry.GetFeaturePort().AttachInput(keep),
        "Existing binding should attach.", failureCount);
    const bool isKeepActionLive =
        HasAction(*controller, "keep.action", "feature.notify.keep");

    HostInputEvent probe;
    probe.viewId = "primary";
    probe.kind = HostInputKind::PrimaryPress;
    probe.x = 12;
    probe.y = 34;
    const int keepBefore = keepInputs;
    const bool isKeepRouteLive =
        registry.SendInput(probe).isSucceeded && keepInputs == keepBefore + 1;

    HostInputBinding notify;
    notify.featureId = "feature.notify.throw";
    notify.targetViews = all;
    notify.onInput = [](const InteractionEvent&) { return InteractionResult{}; };
    InteractionActionInfo failAction;
    failAction.actionId = "fail.action";
    notify.actions.push_back(failAction);

    int notifyThrows = 0;
    InteractionControllerAccess::SetBindingsChanged(*controller, [&] {
        ++notifyThrows;
        throw std::runtime_error("notify bindings");
    });
    const bool isRejected = !registry.GetFeaturePort().AttachInput(notify);
    InteractionControllerAccess::SetBindingsChanged(*controller, {});

    const bool isRollbackExact =
        isRejected && notifyThrows == 1
        && HasAction(*controller, "keep.action", "feature.notify.keep")
        && !HasAction(*controller, "fail.action", "feature.notify.throw");
    const int keepAfter = keepInputs;
    const bool isKeepStillRouted =
        registry.SendInput(probe).isSucceeded && keepInputs == keepAfter + 1;

    const bool isRetried = registry.GetFeaturePort().AttachInput(notify);
    const bool isRetryActionLive =
        isRetried
        && HasAction(*controller, "fail.action", "feature.notify.throw")
        && HasAction(*controller, "keep.action", "feature.notify.keep");

    const bool isKeepDetached =
        registry.GetFeaturePort().DetachInput("feature.notify.keep");
    const bool isRetryDetached =
        registry.GetFeaturePort().DetachInput("feature.notify.throw");
    const bool isDetachedClean =
        isKeepDetached && isRetryDetached
        && !HasAction(*controller, "keep.action", "feature.notify.keep")
        && !HasAction(*controller, "fail.action", "feature.notify.throw");
    SetExpect(isKeepActionLive && isKeepRouteLive && isRollbackExact
            && isKeepStillRouted && isRetryActionLive && isDetachedClean,
        "A throwing bindings notification must keep other owners alive and allow same-id retry.",
        failureCount);
    registry.Stop();
}

// B5: the feature-level onBindingsChanged callback runs before this attempt is
// published. A nested same-id attach must be rejected while the outer attempt is
// in flight; otherwise the outer rollback's id-based RemoveOwner would erase the
// nested actions and leave a split binding behind.
void StartAttachReentryGuardCase(int& failureCount)
{
    auto views = std::make_shared<HostRouteStub>();
    auto context = std::make_shared<ViewContextStub>(true);
    views->CreateView(
        "primary", HostRenderViewRole::Primary3D, context,
        HostInputMode::HostInjected);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;
    all.viewIds = { "primary" };
    SetExpect(registry.Start(all),
        "Reentry guard fixture should start.", failureCount);
    auto controller = registry.GetController();

    HostInputBinding keep;
    keep.featureId = "feature.reentry.keep";
    keep.targetViews = all;
    keep.onInput = [](const InteractionEvent&) { return InteractionResult{}; };
    InteractionActionInfo keepAction;
    keepAction.actionId = "reentry.keep.action";
    keep.actions.push_back(keepAction);
    SetExpect(registry.GetFeaturePort().AttachInput(keep),
        "Reentry guard keeper should attach.", failureCount);

    HostInputBinding nested;
    nested.featureId = "feature.reentry.outer";
    nested.targetViews = all;
    nested.onInput = [](const InteractionEvent&) { return InteractionResult{}; };
    InteractionActionInfo innerAction;
    innerAction.actionId = "reentry.inner.action";
    nested.actions.push_back(innerAction);

    HostInputBinding outer;
    outer.featureId = "feature.reentry.outer";
    outer.targetViews = all;
    outer.onInput = [](const InteractionEvent&) { return InteractionResult{}; };
    InteractionActionInfo outerAction;
    outerAction.actionId = "reentry.outer.action";
    outer.actions.push_back(outerAction);

    int reentryAttempts = 0;
    bool isNestedRejected = false;
    outer.onBindingsChanged = [&](const std::vector<EffectiveBinding>&) {
        ++reentryAttempts;
        isNestedRejected =
            !registry.GetFeaturePort().AttachInput(nested);
        throw std::runtime_error("reentry callback");
    };
    const bool isOuterRejected =
        !registry.GetFeaturePort().AttachInput(outer);
    outer.onBindingsChanged = {};

    const bool isReentryClean =
        isOuterRejected && reentryAttempts == 1 && isNestedRejected
        && HasAction(*controller, "reentry.keep.action", "feature.reentry.keep")
        && !HasAction(*controller, "reentry.outer.action", "feature.reentry.outer")
        && !HasAction(*controller, "reentry.inner.action", "feature.reentry.outer");

    const bool isRetried = registry.GetFeaturePort().AttachInput(outer);
    const bool isRetryActionLive =
        isRetried
        && HasAction(*controller, "reentry.outer.action", "feature.reentry.outer")
        && !HasAction(*controller, "reentry.inner.action", "feature.reentry.outer")
        && HasAction(*controller, "reentry.keep.action", "feature.reentry.keep");

    const bool isKeepDetached =
        registry.GetFeaturePort().DetachInput("feature.reentry.keep");
    const bool isRetryDetached =
        registry.GetFeaturePort().DetachInput("feature.reentry.outer");
    const bool isDetachedClean =
        isKeepDetached && isRetryDetached
        && !HasAction(*controller, "reentry.keep.action", "feature.reentry.keep")
        && !HasAction(*controller, "reentry.outer.action", "feature.reentry.outer");
    SetExpect(isReentryClean && isRetryActionLive && isDetachedClean,
        "A nested same-id attach must be rejected without erasing other owners and allow retry.",
        failureCount);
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
    StartTriggerDispositionRouteCase(failureCount);
    StartTriggerDispositionHostIsolationCase(failureCount);
    StartAttachNotifyRollbackCase(failureCount);
    StartAttachReentryGuardCase(failureCount);
    return failureCount;
}
