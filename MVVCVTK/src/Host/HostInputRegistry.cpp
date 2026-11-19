#include "Host/HostInputRegistry.h"

#include "Host/Internal/PartCaptureGuard.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/HostViewRuntimeRegistry.h"
#include "Interaction/AbstractViewContext.h"
#include "Interaction/InteractionControllerAccess.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

std::atomic<std::uint64_t> g_nextRegistryDomain{ 1 };

std::uint64_t GetNextRegistryDomain() noexcept
{
    std::uint64_t value = 0;
    while (value == 0) {
        value = g_nextRegistryDomain.fetch_add(
            1, std::memory_order_relaxed);
    }
    return value;
}

// Process-lifetime port-to-directory bridge: a HostInputRegistry instance owns
// exactly one PartCaptureGuardDirectory while the runtime only sees
// HostInputPort&. Storage lives for the process so a StopPending session can
// still resolve its directory during late teardown.
std::mutex& CaptureDirectoryMutex()
{
    static auto* mutex = new std::mutex;
    return *mutex;
}

std::map<const HostInputPort*, FeatureInternal::PartCaptureGuardDirectory*>&
CaptureDirectories()
{
    static auto* directories =
        new std::map<const HostInputPort*, FeatureInternal::PartCaptureGuardDirectory*>;
    return *directories;
}

bool RegisterCaptureDirectory(const HostInputPort& port,
    FeatureInternal::PartCaptureGuardDirectory* directory) noexcept
{
    try {
        const std::lock_guard<std::mutex> lock(CaptureDirectoryMutex());
        return CaptureDirectories().emplace(&port, directory).second;
    }
    catch (...) {
        return false;
    }
}

void UnregisterCaptureDirectory(const HostInputPort& port) noexcept
{
    try {
        const std::lock_guard<std::mutex> lock(CaptureDirectoryMutex());
        CaptureDirectories().erase(&port);
    }
    catch (...) {
        // noexcept teardown path: a lock failure leaves the entry in place.
    }
}

FeatureInternal::PartCaptureGuardDirectory* FindCaptureDirectory(
    const HostInputPort& port) noexcept
{
    if (FeatureInternal::Detail::CaptureDirectoryFailureForTest().load()) {
        return nullptr;
    }
    try {
        const std::lock_guard<std::mutex> lock(CaptureDirectoryMutex());
        const auto found = CaptureDirectories().find(&port);
        return found == CaptureDirectories().end() ? nullptr : found->second;
    }
    catch (...) {
        return nullptr;
    }
}

bool GetTargetMatched(
    const HostViewTargets& targets,
    const std::string& viewId,
    const HostRenderViewRole role)
{
    return std::find(
        targets.viewIds.begin(), targets.viewIds.end(), viewId)
            != targets.viewIds.end()
        || std::find(
            targets.viewRoles.begin(), targets.viewRoles.end(), role)
            != targets.viewRoles.end();
}

bool GetIsPointerPress(InteractionEventKind kind) noexcept
{
    return kind == InteractionEventKind::PrimaryPress
        || kind == InteractionEventKind::SecondaryPress
        || kind == InteractionEventKind::MiddlePress;
}

InteractionEventKind GetReleaseKind(InteractionEventKind kind) noexcept
{
    if(kind==InteractionEventKind::MiddlePress)return InteractionEventKind::MiddleRelease;
    return kind == InteractionEventKind::SecondaryPress
        ? InteractionEventKind::SecondaryRelease
        : InteractionEventKind::PrimaryRelease;
}

InteractionEventKind GetInteractionKind(HostInputKind kind) noexcept
{
    switch (kind) {
    case HostInputKind::WheelForward:
        return InteractionEventKind::WheelForward;
    case HostInputKind::WheelBackward:
        return InteractionEventKind::WheelBackward;
    case HostInputKind::PrimaryPress:
        return InteractionEventKind::PrimaryPress;
    case HostInputKind::PrimaryRelease:
        return InteractionEventKind::PrimaryRelease;
    case HostInputKind::SecondaryPress:
        return InteractionEventKind::SecondaryPress;
    case HostInputKind::SecondaryRelease:
        return InteractionEventKind::SecondaryRelease;
    case HostInputKind::MiddlePress:return InteractionEventKind::MiddlePress;
    case HostInputKind::MiddleRelease:return InteractionEventKind::MiddleRelease;
    case HostInputKind::PointerMove:
        return InteractionEventKind::PointerMove;
    case HostInputKind::KeyPress:
        return InteractionEventKind::KeyPress;
    case HostInputKind::KeyRelease:
        return InteractionEventKind::KeyRelease;
    case HostInputKind::TextInput:
        return InteractionEventKind::TextInput;
    case HostInputKind::Cancel:
        return InteractionEventKind::Cancel;
    case HostInputKind::None:
        return InteractionEventKind::None;
    }
    return InteractionEventKind::None;
}

void MergeResult(
    InteractionInternal::RouterInteractionResult& aggregate,
    const InteractionInternal::RouterInteractionResult& result) noexcept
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

InteractionInternal::RouterInteractionResult GetCallbackFailure(
    const InteractionEventKind kind) noexcept
{
    return {
        false,
        false,
        false,
        kind == InteractionEventKind::Cancel
            ? InteractionInternal::InteractionFailureReason::CleanupRejected
            : InteractionInternal::InteractionFailureReason::StateRejected };
}

InteractionInternal::RouterInteractionResult GetRouteFailure(
    const InteractionEventKind kind) noexcept
{
    auto result = GetCallbackFailure(kind);
    result.isHandled = true;
    result.isPropagationStopped = true;
    return result;
}

InteractionInternal::RouterInteractionResult ToRouterCallback(
    const InteractionResult& result,
    const InteractionEventKind kind) noexcept
{
    InteractionInternal::RouterInteractionResult routed;
    routed.isHandled=result.isHandled;
    routed.isPropagationStopped=result.isPropagationStopped;
    routed.isSucceeded=result.isSucceeded;
    routed.failureReason=result.isSucceeded
        ?InteractionInternal::InteractionFailureReason::None
        :(kind==InteractionEventKind::Cancel
            ?InteractionInternal::InteractionFailureReason::CleanupRejected
            :InteractionInternal::InteractionFailureReason::StateRejected);
    return routed;
}

ActionTriggerResult GetActionTriggerResult(const InteractionResult& result) noexcept
{
    if (!result.isHandled) {
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected, std::nullopt, 0);
    }
    return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
        result.isSucceeded
            ? std::optional<ActionFinalStatus>(ActionFinalStatus::Completed)
            : std::optional<ActionFinalStatus>(ActionFinalStatus::Failed),
        0);
}

ActionTriggerResult GetActionTriggerResult(
    const InteractionInternal::RouterInteractionResult& result) noexcept
{
    if (!result.isHandled) {
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected, std::nullopt, 0);
    }
    return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
        result.isSucceeded
            ? std::optional<ActionFinalStatus>(ActionFinalStatus::Completed)
            : std::optional<ActionFinalStatus>(ActionFinalStatus::Failed),
        0);
}

} // namespace

class HostInputRegistry::Impl final
    : public std::enable_shared_from_this<HostInputRegistry::Impl>
{
public:
    enum class InputPhase {
        FeatureTool,
        HostExtension
    };

    struct Binding final {
        std::uint64_t id = 0;
        std::string featureId;
        HostViewTargets targets;
        HostCallback callback;
        std::function<std::optional<HostSemanticTarget>(const InteractionEvent&)> getTarget;
        std::function<InteractionResult(const InteractionEvent&,
            const HostSemanticTarget&)> onTargetInput;
        InputPhase phase = InputPhase::FeatureTool;
        std::vector<InteractionActionInfo> actions;
        std::function<InteractionResult(std::string_view,const InteractionEvent&,const std::optional<HostSemanticTarget>&)> onAction;
        std::function<void(const std::vector<EffectiveBinding>&)> onBindingsChanged;
        std::function<bool(std::string_view,const InteractionEvent&)> getIsActionAvailable;
        std::function<ActionTriggerResult(std::string_view,const ActionContext&)> onTrigger;
        std::function<bool(std::string_view)> getIsCaptureActive;
        std::function<bool(const ActionContext&)> pendingCancel;
    };

    struct InstalledRoute final {
        std::string viewId;
        std::weak_ptr<AbstractViewContext> context;
    };

    // One directory per registry instance. Entries are keyed by featureId and
    // remember the attachment that installed them, so a stale attachment cannot
    // read or remove another attachment's guard. The guard is a non-owning
    // pointer owned by the attached Feature; removal happens before the Feature
    // impl can be destroyed.
    class CaptureGuardDirectory final
        : public FeatureInternal::PartCaptureGuardDirectory
    {
    public:
        bool InstallPartCaptureGuard(std::string_view featureId,
            const std::uint64_t attachmentId,
            FeatureInternal::PartCaptureGuard* guard) noexcept override
        {
            if (featureId.empty() || attachmentId == 0 || !guard) return false;
            try {
                const std::lock_guard<std::mutex> lock(m_mutex);
                const auto found = m_entries.find(std::string(featureId));
                if (found != m_entries.end()) {
                    // Same attachment + same guard is an idempotent retry; any
                    // other second owner is rejected without replacing the
                    // first registration.
                    return found->second.attachmentId == attachmentId
                        && found->second.guard == guard;
                }
                m_entries.emplace(std::string(featureId),
                    Entry{ attachmentId, guard });
                return true;
            }
            catch (...) {
                return false;
            }
        }

        void RemovePartCaptureGuard(std::string_view featureId,
            const std::uint64_t attachmentId) noexcept override
        {
            if (featureId.empty() || attachmentId == 0) return;
            try {
                const std::lock_guard<std::mutex> lock(m_mutex);
                const auto found = m_entries.find(std::string(featureId));
                if (found != m_entries.end()
                    && found->second.attachmentId == attachmentId) {
                    m_entries.erase(found);
                }
            }
            catch (...) {
                // noexcept teardown path: a lock failure leaves the entry.
            }
        }

        FeatureInternal::PartCaptureGuard* GetPartCaptureGuard(
            std::string_view featureId) const noexcept override
        {
            if (featureId.empty()) return nullptr;
            try {
                const std::lock_guard<std::mutex> lock(m_mutex);
                const auto found = m_entries.find(std::string(featureId));
                return found == m_entries.end() ? nullptr : found->second.guard;
            }
            catch (...) {
                return nullptr;
            }
        }

        bool GetIsEmpty() const noexcept
        {
            try {
                const std::lock_guard<std::mutex> lock(m_mutex);
                return m_entries.empty();
            }
            catch (...) {
                return false;
            }
        }

    private:
        struct Entry final {
            std::uint64_t attachmentId = 0;
            FeatureInternal::PartCaptureGuard* guard = nullptr;
        };

        mutable std::mutex m_mutex;
        std::map<std::string, Entry> m_entries;
    };

    class InputPort final
        : public HostInputPort
        , public FeatureInternal::HostTriggerDispositionPort
        , public FeatureInternal::HostInputPendingCancelPort {
    public:
        explicit InputPort(Impl& owner) noexcept
            : m_owner(owner)
        {
        }

        bool AttachInput(HostInputBinding binding) override
        {
            return m_owner.AttachInput(std::move(binding));
        }

        bool SetInputOwner(std::string_view id,bool active,const std::vector<std::string>& viewIds) override {
            const auto directory=m_owner.m_directory.lock();if(!directory)return false;
            const auto found=std::find_if(m_owner.m_featureBindings.begin(),m_owner.m_featureBindings.end(),[&](const auto& b){return b->featureId==id;});
            if(found==m_owner.m_featureBindings.end())return false;
            const auto routes=directory->GetInputRoutes((*found)->targets);
            for(const auto& viewId:viewIds)if(std::none_of(routes.begin(),routes.end(),[&](const auto& r){return r.id==viewId;}))return false;
            bool ok=true;
            for(const auto& r:routes) {
                if(!viewIds.empty()&&std::find(viewIds.begin(),viewIds.end(),r.id)==viewIds.end())continue;
                const auto current=InteractionControllerAccess::GetOwner(*m_owner.controller,r.id);
                if(active||current==id)ok=InteractionControllerAccess::SetOwner(*m_owner.controller,r.id,active?std::string(id):std::string{})&&ok;
            }
            return ok;
        }
        std::vector<EffectiveBinding> GetInputBindings(const std::string& id) const override { return m_owner.controller->GetBindings(BindingScope::View(id)); }
        InteractionInternal::TriggerDispositionDelivery SetTriggerDisposition(
            const ActionContext& context,
            const InteractionInternal::ActionTriggerDisposition disposition) override
        {
            return InteractionControllerAccess::SetBoundaryDisposition(
                *m_owner.controller,context,disposition);
        }
        bool SetPendingCancelHandler(std::string_view id, std::function<bool(const ActionContext&)> handler) override
        {
            if (!m_owner.m_isStarted || m_owner.m_dispatchDepth || !handler) return false;
            const auto found=std::find_if(m_owner.m_featureBindings.begin(),m_owner.m_featureBindings.end(),
                [id](const auto& binding) {return binding->featureId==id;});
            if (found==m_owner.m_featureBindings.end()) return false;
            (*found)->pendingCancel = std::move(handler);
            return true;
        }
        bool DetachInput(std::string_view featureId) override
        {
            return m_owner.DetachInput(featureId);
        }

    private:
        Impl& m_owner;
    };

    class BindingCapture final : public IInteractionCapture {
    public:
        BindingCapture(
            std::weak_ptr<Impl> owner,
            std::shared_ptr<Binding> binding,
            std::string viewId,
            HostRenderViewRole role,
            InteractionEventKind releaseKind,
            std::optional<HostSemanticTarget> target, std::string actionId={})
            : m_owner(std::move(owner))
            , m_binding(std::move(binding))
            , m_viewId(std::move(viewId))
            , m_role(role)
            , m_releaseKind(releaseKind)
            , m_target(std::move(target))
            , m_actionId(std::move(actionId))
        {
        }

        InteractionCaptureKey GetKey() const noexcept override
        {
            const auto owner = m_owner.lock();
            return owner && m_binding
                ? InteractionCaptureKey{ owner->m_domain, m_binding->id }
                : InteractionCaptureKey{};
        }

        InteractionEventKind GetReleaseKind() const noexcept override
        {
            return m_releaseKind;
        }

        bool GetIsActive() const noexcept override {
            try {return m_binding&&(!m_binding->getIsCaptureActive||m_binding->getIsCaptureActive(m_actionId));} catch(...) {return true;}
        }
        bool GetCompletesOnRelease() const noexcept override { return m_binding&&!m_binding->getIsCaptureActive; }
        InteractionInternal::RouterInteractionResult Send(const InteractionEvent& event) override
        {
            const auto owner = m_owner.lock();
            auto routed=event;routed.actionId=m_actionId;
            return owner && m_binding
                ? owner->SendCaptured(
                    *m_binding, routed, m_viewId, m_role, m_target)
                : GetRouteFailure(event.eventKind);
        }

    private:
        std::weak_ptr<Impl> m_owner;
        std::shared_ptr<Binding> m_binding;
        std::string m_viewId;
        HostRenderViewRole m_role = HostRenderViewRole::Auxiliary;
        InteractionEventKind m_releaseKind =
            InteractionEventKind::PrimaryRelease;
        std::optional<HostSemanticTarget> m_target;
        std::string m_actionId;
    };

    explicit Impl(std::weak_ptr<IHostViewDirectory> directory)
        : m_directory(std::move(directory))
        , m_domain(GetNextRegistryDomain())
        , m_inputPort(*this)
    {
        // A failed registration is fail-closed: the runtime cannot resolve this
        // instance's directory and rejects Part capture guard installation.
        (void)RegisterCaptureDirectory(m_inputPort, &m_captureDirectory);
    }

    ~Impl()
    {
        UnregisterCaptureDirectory(m_inputPort);
    }

    std::shared_ptr<InteractionController> controller=std::make_shared<InteractionController>();
    bool Start(const HostViewTargets& allViews);
    HostInputPort& GetFeaturePort() noexcept { return m_inputPort; }
    bool AttachInput(HostInputBinding binding);
    bool DetachInput(std::string_view featureId);
    bool SetHostInput(HostViewTargets targets, HostCallback callback);
    bool ClearHostInput();
    HostInputResult SendInput(const HostInputEvent& event);
    bool Stop();
    InteractionDispatch Route(
        const InteractionEvent& event,
        const std::string& viewId,
        HostRenderViewRole role);

private:
    class DispatchGuard final {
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

    bool GetTargetsValid(const HostViewTargets& targets) const;
    bool CancelBinding(const std::shared_ptr<Binding>& binding);
    InteractionInternal::RouterInteractionResult SendCaptured(
        const Binding& binding,
        const InteractionEvent& event,
        const std::string& viewId,
        HostRenderViewRole role,
        const std::optional<HostSemanticTarget>& target);
    InteractionInternal::RouterInteractionResult SendBinding(
        const Binding& binding,
        const InteractionEvent& event,
        const std::string& viewId,
        HostRenderViewRole role,
        const std::optional<HostSemanticTarget>& target = {});

    std::weak_ptr<IHostViewDirectory> m_directory;
    const std::uint64_t m_domain;
    std::uint64_t m_nextBindingId = 1;
    InputPort m_inputPort;
    CaptureGuardDirectory m_captureDirectory;
    std::vector<std::shared_ptr<Binding>> m_featureBindings;
    // Owner ids whose AttachInput is in flight on the owner thread; synchronous
    // bindings-changed callbacks must not re-attach the same id.
    std::vector<std::string> m_inFlightFeatureIds;
    std::shared_ptr<Binding> m_hostBinding;
    std::vector<InstalledRoute> m_installedRoutes;
    std::size_t m_dispatchDepth = 0;
    bool m_isStarted = false;
};

bool HostInputRegistry::Impl::GetTargetsValid(
    const HostViewTargets& targets) const
{
    if (targets.viewIds.empty() && targets.viewRoles.empty()) {
        return false;
    }
    const auto directory = m_directory.lock();
    if (!directory) return false;
    const auto routes = directory->GetInputRoutes(targets);
    if (routes.empty()) return false;
    return std::all_of(
        targets.viewIds.begin(), targets.viewIds.end(),
        [&routes](const std::string& id) {
            return !id.empty()
                && std::find_if(
                    routes.begin(), routes.end(),
                    [&id](const HostInputRoute& route) {
                        return route.id == id;
                    }) != routes.end();
        });
}

bool HostInputRegistry::Impl::Start(const HostViewTargets& allViews)
{
    if (m_dispatchDepth != 0) return false;
    if (m_isStarted) return true;
    if (!m_installedRoutes.empty() || !GetTargetsValid(allViews)) {
        return false;
    }

    const auto directory = m_directory.lock();
    if (!directory) return false;
    const auto routes = directory->GetInputRoutes(allViews);
    const std::weak_ptr<Impl> weakOwner = shared_from_this();
    const std::vector<InteractionEventKind> eventKinds{
        InteractionEventKind::WheelForward,
        InteractionEventKind::WheelBackward,
        InteractionEventKind::PrimaryPress,
        InteractionEventKind::PrimaryRelease,
        InteractionEventKind::SecondaryPress,
        InteractionEventKind::SecondaryRelease,
        InteractionEventKind::MiddlePress,
        InteractionEventKind::MiddleRelease,
        InteractionEventKind::PointerMove,
        InteractionEventKind::KeyPress,
        InteractionEventKind::KeyRelease,
        InteractionEventKind::TextInput,
        InteractionEventKind::Cancel
    };

    std::vector<InteractionView> interactionViews;
    for(const auto& r:routes) {
        const bool slice=r.role==HostRenderViewRole::TopDownSlice||r.role==HostRenderViewRole::FrontBackSlice||r.role==HostRenderViewRole::LeftRightSlice;
        interactionViews.push_back({r.id,slice?InteractionViewClass::Slice:InteractionViewClass::ThreeD});
    }
    InteractionControllerAccess::Start(*controller,std::move(interactionViews),
        [weakOwner](const std::string& id){
            const auto p=weakOwner.lock();const auto d=p?p->m_directory.lock():nullptr;
            const auto r=d?d->GetViewRoute(HostViewTarget{id}):std::optional<HostViewRoute>{};
            const auto c=r?r->context.lock():nullptr;return c?c->GetNavigation():nullptr;
        },[weakOwner](const std::string& id,std::shared_ptr<ViewNavigation> n){
            const auto p=weakOwner.lock();const auto d=p?p->m_directory.lock():nullptr;
            const auto r=d?d->GetViewRoute(HostViewTarget{id}):std::optional<HostViewRoute>{};
            const auto c=r?r->context.lock():nullptr;return c?c->SetNavigation(std::move(n)):NavigationStatus::Unbound;
        });
    InteractionControllerAccess::SetCaptureCancel(*controller,[weakOwner](const ActionContext& context){
        const auto p=weakOwner.lock();const auto d=p?p->m_directory.lock():nullptr;
        const auto r=d?d->GetViewRoute(HostViewTarget{context.viewId}):std::optional<HostViewRoute>{};const auto view=r?r->context.lock():nullptr;
        const auto result=view?view->CancelCurrentCapture():InteractionResult{};
        return GetActionTriggerResult(result);
    });
    NavigationBindings::RegisterActions(*controller,[weakOwner](std::string_view id,const ActionContext& c){
        const auto p=weakOwner.lock();const auto d=p?p->m_directory.lock():nullptr;
        const auto r=d?d->GetViewRoute(HostViewTarget{c.viewId}):std::optional<HostViewRoute>{};const auto view=r?r->context.lock():nullptr;
        const auto status=view?view->TriggerNavigation(id,c.input):NavigationStatus::Unbound;
        return MakeActionTriggerResult(
            status==NavigationStatus::Applied
                ? ActionAdmissionStatus::Accepted : ActionAdmissionStatus::Rejected,
            status==NavigationStatus::Applied
                ? std::optional<ActionFinalStatus>(ActionFinalStatus::Completed) : std::nullopt,
            0);
    });
    InteractionControllerAccess::SetFallbackAction(*controller,[weakOwner](std::string_view id,const ActionContext& c){
        if(id!="interaction.cancel")return ActionTriggerResult{};
        const auto p=weakOwner.lock();const auto d=p?p->m_directory.lock():nullptr;
        const auto r=d?d->GetViewRoute(HostViewTarget{c.viewId}):std::optional<HostViewRoute>{};const auto view=r?r->context.lock():nullptr;
        if (!view) return ActionTriggerResult{};
        if (view->GetToolMode() != ToolMode::Navigation) {
            auto* fallback = dynamic_cast<InteractionInternal::ViewNavigationFallbackPort*>(view.get());
            const bool accepted = fallback ? fallback->RequestNavigationFallback() : view->SetToolMode(ToolMode::Navigation);
            return MakeActionTriggerResult(
                accepted ? ActionAdmissionStatus::Accepted : ActionAdmissionStatus::Rejected,
                view->GetToolMode()==ToolMode::Navigation
                    ? std::optional<ActionFinalStatus>(ActionFinalStatus::Completed) : std::nullopt,
                0);
        }
        if (c.area != InputArea::View || !InteractionControllerAccess::GetOwner(*p->controller,c.viewId).empty())
            return ActionTriggerResult{};
        const auto bindings = p->m_featureBindings;
        for (const auto& binding : bindings) {
            if (binding->pendingCancel && GetTargetMatched(binding->targets,c.viewId,r->role)
                && binding->pendingCancel(c))
                return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);
        }
        return ActionTriggerResult{};
    });
    InteractionControllerAccess::SetBindingsChanged(*controller,[weakOwner] {
        const auto owner=weakOwner.lock();if(!owner)return;
        const auto directory=owner->m_directory.lock();if(!directory)return;
        const auto bindings=owner->m_featureBindings;
        for(const auto& b:bindings)if(b->onBindingsChanged)for(const auto& r:directory->GetInputRoutes(b->targets)) {
            try { b->onBindingsChanged(owner->controller->GetBindings(BindingScope::View(r.id))); }catch(...) {}
        }
    });
    bool isInstalled = true;
    for (const auto& route : routes) {
        const auto context = route.context.lock();
        if (!context) {
            isInstalled = false;
            break;
        }
        const auto viewId = route.id;
        const auto role = route.role;
        (void)context->SetInteractionController(controller,viewId);
        if (!context->SetInputHandler(
                [weakOwner, viewId, role](const InteractionEvent& event) {
                    const auto owner = weakOwner.lock();
                    return owner
                        ? owner->Route(event, viewId, role)
                        : InteractionDispatch{
                            GetRouteFailure(event.eventKind), nullptr };
                },
                eventKinds)) {
            isInstalled = false;
            break;
        }
        m_installedRoutes.push_back({ route.id, context });
    }
    if (isInstalled && !m_installedRoutes.empty()) {
        m_isStarted = true;
        return true;
    }

    for (auto route = m_installedRoutes.rbegin();
        route != m_installedRoutes.rend();) {
        const auto context = route->context.lock();
        if (!context || context->ClearInputHandler()) {
            route = decltype(route)(m_installedRoutes.erase(
                std::next(route).base()));
        }
        else {
            ++route;
        }
    }
    return false;
}

bool HostInputRegistry::Impl::AttachInput(HostInputBinding binding)
{
    if (!m_isStarted || m_dispatchDepth != 0
        || binding.featureId.empty()
        || (!binding.onInput && !binding.onTargetInput && !binding.onAction)
        || static_cast<bool>(binding.getTarget) != static_cast<bool>(binding.onTargetInput)
        || !GetTargetsValid(binding.targetViews)) {
        return false;
    }
    const auto duplicate = std::find_if(
        m_featureBindings.begin(), m_featureBindings.end(),
        [&binding](const auto& current) {
            return current && current->featureId == binding.featureId;
        });
    if (duplicate != m_featureBindings.end()) return false;

    // Keep this attempt's owner id for exception rollback: the binding may have
    // installed controller actions before a later step throws.
    const std::string featureId = binding.featureId;
    std::shared_ptr<Binding> value;
    try {
        // Reentry guard: the feature-level and controller-level bindings-changed
        // callbacks run synchronously before this attempt publishes. A nested
        // attach with the same owner id would publish first and then be erased by
        // this attempt's id-based rollback, leaving a split binding. Reject it
        // while this attempt is in flight and release the slot on every exit so a
        // later same-id retry still works.
        if (std::find(m_inFlightFeatureIds.begin(), m_inFlightFeatureIds.end(),
                featureId) != m_inFlightFeatureIds.end()) {
            return false;
        }
        struct InFlightGuard final {
            std::vector<std::string>& ids;
            const std::string id;
            ~InFlightGuard()
            {
                const auto found = std::find(ids.begin(), ids.end(), id);
                if (found != ids.end()) ids.erase(found);
            }
        } inFlight{ m_inFlightFeatureIds, featureId };
        (void)inFlight;
        m_inFlightFeatureIds.push_back(featureId);
        value = std::make_shared<Binding>();
        value->id = m_nextBindingId++;
        value->featureId = std::move(binding.featureId);
        value->targets = std::move(binding.targetViews);
        value->phase = InputPhase::FeatureTool;
        value->getTarget = std::move(binding.getTarget);
        value->onTargetInput = std::move(binding.onTargetInput);
        value->actions=std::move(binding.actions);value->onAction=std::move(binding.onAction);
        value->onBindingsChanged=std::move(binding.onBindingsChanged);
        value->getIsActionAvailable=std::move(binding.getIsActionAvailable);value->onTrigger=std::move(binding.onTrigger);value->getIsCaptureActive=std::move(binding.getIsCaptureActive);
        value->callback = [callback = std::move(binding.onInput)](
            const InteractionEvent& event,
            const std::string&,
            HostRenderViewRole) {
            return callback ? callback(event) : InteractionResult{};
        };
        std::vector<std::string> ids;
        if(const auto d=m_directory.lock())for(const auto& r:d->GetInputRoutes(value->targets))ids.push_back(r.id);
        const auto weak=weak_from_this();
        std::weak_ptr<InteractionController> weakController=controller;
        for(auto info:value->actions) {
            info.ownerId=value->featureId;const auto id=info.actionId;
            if(!InteractionControllerAccess::Register(*controller,std::move(info),ids,[weak,value,id,weakController](const ActionContext& c){
                const auto owner=weak.lock();if(!owner)return ActionTriggerResult{};
                if(value->onTrigger) {
                    try {
                        return value->onTrigger(id,c);
                    }
                    catch(const InteractionInternal::TriggerDispositionDeliveryFailure&) {
                        if(const auto ctrl=weakController.lock())
                            (void)InteractionControllerAccess::MarkTriggerFailed(*ctrl,c);
                        return ActionTriggerResult{};
                    }
                }
                InteractionEvent e;e.viewId=c.viewId;e.area=c.area;e.actionId=id;
                const auto result=owner->SendBinding(*value,e,c.viewId,HostRenderViewRole::Auxiliary);
                return GetActionTriggerResult(result);
            })) {InteractionControllerAccess::RemoveOwner(*controller,value->featureId);return false;}
        }
        if(value->onBindingsChanged)for(const auto& id:ids)value->onBindingsChanged(controller->GetBindings(BindingScope::View(id)));
        m_featureBindings.push_back(value);
        InteractionControllerAccess::NotifyBindingsChanged(*controller);
        return true;
    }
    catch (...) {
        // Publish is atomic: if the post-insert notification throws, remove the
        // exact entry inserted by this attempt before revoking its actions. The
        // in-flight guard rejected same-id nested attaches, so RemoveOwner only
        // revokes actions registered by this attempt; existing bindings stay
        // untouched and a same-id retry can succeed.
        if (value) {
            const auto inserted = std::find(
                m_featureBindings.begin(), m_featureBindings.end(), value);
            if (inserted != m_featureBindings.end()) {
                m_featureBindings.erase(inserted);
            }
        }
        try {
            InteractionControllerAccess::RemoveOwner(*controller, featureId);
        }
        catch (...) {
        }
        return false;
    }
}

bool HostInputRegistry::Impl::CancelBinding(
    const std::shared_ptr<Binding>& binding)
{
    if (!binding) return true;
    const auto directory = m_directory.lock();
    if (!directory) return false;
    const InteractionCaptureKey key{ m_domain, binding->id };
    bool isCancelled = true;
    for (const auto& route : directory->GetInputRoutes(binding->targets)) {
        const auto context = route.context.lock();
        if (context && !context->CancelInput(key).isSucceeded) {
            isCancelled = false;
        }
    }
    return isCancelled;
}

bool HostInputRegistry::Impl::DetachInput(
    const std::string_view featureId)
{
    if (featureId.empty() || m_dispatchDepth != 0) return false;
    const auto found = std::find_if(
        m_featureBindings.begin(), m_featureBindings.end(),
        [featureId](const auto& current) {
            return current && current->featureId == featureId;
        });
    if (found == m_featureBindings.end()) return true;
    if (!CancelBinding(*found)) return false;
    InteractionControllerAccess::RemoveOwner(*controller,featureId);
    m_featureBindings.erase(found);
    InteractionControllerAccess::NotifyBindingsChanged(*controller);
    return true;
}

bool HostInputRegistry::Impl::SetHostInput(
    HostViewTargets targets,
    HostCallback callback)
{
    if (!m_isStarted || m_dispatchDepth != 0 || !callback
        || !GetTargetsValid(targets)) {
        return false;
    }

    std::shared_ptr<Binding> next;
    try {
        next = std::make_shared<Binding>();
        next->id = m_nextBindingId++;
        next->featureId = "HostExtension";
        next->targets = std::move(targets);
        next->callback = std::move(callback);
        next->phase = InputPhase::HostExtension;
    }
    catch (...) {
        return false;
    }
    if (m_hostBinding && !CancelBinding(m_hostBinding)) {
        return false;
    }
    m_hostBinding = std::move(next);
    return true;
}

bool HostInputRegistry::Impl::ClearHostInput()
{
    if (m_dispatchDepth != 0) return false;
    if (!m_hostBinding) return true;
    if (!CancelBinding(m_hostBinding)) return false;
    m_hostBinding.reset();
    return true;
}

InteractionInternal::RouterInteractionResult HostInputRegistry::Impl::SendBinding(
    const Binding& binding,
    const InteractionEvent& event,
    const std::string& viewId,
    const HostRenderViewRole role,
    const std::optional<HostSemanticTarget>& target)
{
    if (!binding.callback&&!binding.onAction) return {};
    try {
        if(binding.onAction&&!event.actionId.empty())
            return ToRouterCallback(binding.onAction(event.actionId,event,target),event.eventKind);
        if(binding.onAction&&event.eventKind==InteractionEventKind::Cancel)
            return ToRouterCallback(binding.onAction({},event,target),event.eventKind);
        if (target && binding.onTargetInput)
            return ToRouterCallback(binding.onTargetInput(event, *target),event.eventKind);
        return ToRouterCallback(binding.callback(event, viewId, role),event.eventKind);
    }
    catch (...) {
        std::cerr << "[Host] Input callback failed: "
                  << binding.featureId << '\n';
        return GetCallbackFailure(event.eventKind);
    }
}

InteractionInternal::RouterInteractionResult HostInputRegistry::Impl::SendCaptured(
    const Binding& binding,
    const InteractionEvent& event,
    const std::string& viewId,
    const HostRenderViewRole role,
    const std::optional<HostSemanticTarget>& target)
{
    if (m_dispatchDepth != 0) {
        return GetRouteFailure(event.eventKind);
    }
    DispatchGuard guard(m_dispatchDepth);
    auto routedEvent = event;
    routedEvent.viewId = viewId;
    return SendBinding(binding, routedEvent, viewId, role, target);
}

InteractionDispatch HostInputRegistry::Impl::Route(
    const InteractionEvent& event,
    const std::string& viewId,
    const HostRenderViewRole role)
{
    if(m_dispatchDepth!=0)return {GetRouteFailure(event.eventKind),nullptr};
    if(event.eventKind==InteractionEventKind::Cancel) {
        DispatchGuard guard(m_dispatchDepth);InteractionInternal::RouterInteractionResult aggregate;
        for(const auto& b:m_featureBindings)if(GetTargetMatched(b->targets,viewId,role))MergeResult(aggregate,SendBinding(*b,event,viewId,role));
        return {aggregate,nullptr};
    }

    std::vector<std::shared_ptr<Binding>> candidates;
    try {
        candidates.reserve(
            m_featureBindings.size() + (m_hostBinding ? 1 : 0));
        for (const auto& binding : m_featureBindings) {
            if (binding
                && GetTargetMatched(binding->targets, viewId, role)) {
                candidates.push_back(binding);
            }
        }
        if (m_hostBinding
            && GetTargetMatched(m_hostBinding->targets, viewId, role)) {
            candidates.push_back(m_hostBinding);
        }
    }
    catch (...) {
        return { GetRouteFailure(event.eventKind), nullptr };
    }

    DispatchGuard guard(m_dispatchDepth);
    auto routedEvent = event;
    routedEvent.viewId = viewId;
    InteractionInternal::RouterInteractionResult aggregate;
    const bool isPress = GetIsPointerPress(event.eventKind);
    const auto matchedActions=InteractionControllerAccess::GetMatchedActions(*controller,routedEvent);
    const auto currentOwner=InteractionControllerAccess::GetOwner(*controller,viewId);
    if(!currentOwner.empty())std::stable_sort(candidates.begin(),candidates.end(),[&](const auto& a,const auto& b){return a->featureId==currentOwner&&b->featureId!=currentOwner;});
    const std::weak_ptr<Impl> weakOwner = shared_from_this();
    // The registry owns the takeover decision: a capture created by getTarget
    // is committed once the Feature accepts the press and rolled back on every
    // rejected or failed takeover, so a rejected pick never blocks the next
    // gesture on the same view until Detach.
    const auto notifyCapture = [this, &viewId](const Binding& binding,
        const HostSemanticTarget& target, const bool isCommitted) noexcept {
        auto* guard = m_captureDirectory.GetPartCaptureGuard(binding.featureId);
        if (!guard) return;
        if (isCommitted) guard->CommitProvisional(viewId, target);
        else guard->RollbackProvisional(viewId, target);
    };
    for (const auto& binding : candidates) {
        auto actionEvent=routedEvent;
        if(binding->onAction) {
            for(const auto& a:binding->actions) if(std::find(matchedActions.begin(),matchedActions.end(),a.actionId)!=matchedActions.end()
                &&(!a.isCurrentToolCommand||binding->featureId==currentOwner)
                &&(!binding->getIsActionAvailable||binding->getIsActionAvailable(a.actionId,routedEvent))) {
                if(!actionEvent.actionId.empty())return {GetRouteFailure(event.eventKind),nullptr};
                actionEvent.actionId=a.actionId;
            }
            if(actionEvent.actionId.empty())continue;
        }
        std::unique_ptr<IInteractionCapture> capture;
        std::optional<HostSemanticTarget> target;
        if (isPress) {
            try {
                if (binding->getTarget) {
                    target = binding->getTarget(routedEvent);
                    if (target && (target->display.viewId != viewId
                        || target->display.featureId != binding->featureId
                        || target->objectId.empty() || target->sceneEpoch == 0)) {
                        notifyCapture(*binding, *target, false);
                        MergeResult(aggregate, GetRouteFailure(event.eventKind));
                        return { aggregate, nullptr };
                    }
                }
                capture = std::make_unique<BindingCapture>(
                    weakOwner,
                    binding,
                    viewId,
                    role,
                    GetReleaseKind(event.eventKind), target,actionEvent.actionId);
            }
            catch (...) {
                if (target) notifyCapture(*binding, *target, false);
                MergeResult(aggregate, GetRouteFailure(event.eventKind));
                return { aggregate, nullptr };
            }
        }

        const auto current = SendBinding(
            *binding, actionEvent, viewId, role, target);
        MergeResult(aggregate, current);
        if (isPress) {
            // One decision drives both the provisional guard and the retained
            // capture: a failed press whose widget still owns an active capture
            // must be committed and retained so Release/Cancel can finish it.
            const bool needsCleanup=current.isHandled&&!current.isSucceeded
                &&binding->getIsCaptureActive&&binding->getIsCaptureActive(actionEvent.actionId);
            const bool retain=current.isHandled&&(current.isSucceeded||needsCleanup);
            if (target) notifyCapture(*binding, *target, retain);
            if (current.isHandled) {
                return {aggregate,retain?std::move(capture):nullptr,needsCleanup};
            }
        }
        if (aggregate.isPropagationStopped) {
            return { aggregate, nullptr };
        }
    }
    for(const auto& id:matchedActions) {
        if(id.substr(0,11)=="navigation.")continue;
        ActionContext context;context.viewId=viewId;context.area=event.area;
        context.input.displayPosition=event.displayPosition.value_or(std::array<double,2>{static_cast<double>(event.x),static_cast<double>(event.y)});
        context.input.hasPointer=event.eventKind==InteractionEventKind::PrimaryPress||event.eventKind==InteractionEventKind::SecondaryPress||event.eventKind==InteractionEventKind::MiddlePress||event.eventKind==InteractionEventKind::WheelForward||event.eventKind==InteractionEventKind::WheelBackward;
        context.input.isWheel=event.eventKind==InteractionEventKind::WheelForward||event.eventKind==InteractionEventKind::WheelBackward;
        context.input.wheelDelta=event.wheelDelta.value_or(event.eventKind==InteractionEventKind::WheelBackward?-1.0:1.0);
        context.input.wheelUnit=event.wheelUnit;context.input.phase=event.phase;context.input.displayScale=event.displayScale;
        const auto outcome=InteractionControllerAccess::TriggerDetailed(*controller,id,context);
        switch(outcome.disposition) {
        case InteractionInternal::ActionTriggerDisposition::Completed:
        case InteractionInternal::ActionTriggerDisposition::Accepted:
            return {{true,true,true},nullptr};
        case InteractionInternal::ActionTriggerDisposition::Busy:
        case InteractionInternal::ActionTriggerDisposition::Unavailable:
            continue;
        default:
            return {GetRouteFailure(event.eventKind),nullptr};
        }
    }
    return { aggregate, nullptr };
}

HostInputResult HostInputRegistry::Impl::SendInput(
    const HostInputEvent& event)
{
    if (!m_isStarted) {
        return {
            false,
            false,
            false,
            HostErrorCode::SessionNotReady,
            "Host input registry is not running." };
    }
    const auto kind = GetInteractionKind(event.kind);
    if (event.viewId.empty() || kind == InteractionEventKind::None) {
        return {
            false,
            false,
            false,
            HostErrorCode::RequestRejected,
            "Host input event has an invalid view or kind." };
    }

    const auto directory = m_directory.lock();
    if (!directory) {
        return {
            false,
            false,
            false,
            HostErrorCode::SessionNotReady,
            "Host input view directory is not available." };
    }
    HostViewTargets targets;
    targets.viewIds = { event.viewId };
    const auto routes = directory->GetInputRoutes(targets);
    if (routes.size() != 1 || routes.front().id != event.viewId) {
        return {
            false,
            false,
            false,
            HostErrorCode::RequestRejected,
            "Host input view was not found." };
    }
    if (routes.front().inputMode != HostInputMode::HostInjected&&kind!=InteractionEventKind::Cancel) {
        return {
            false,
            false,
            false,
            HostErrorCode::RequestRejected,
            "Host input view uses native interactor input." };
    }
    const auto context = routes.front().context.lock();
    if (!context) {
        return {
            false,
            false,
            false,
            HostErrorCode::SessionNotReady,
            "Host input view context is not available." };
    }

    InteractionEvent routed;
    routed.viewId = event.viewId;
    routed.eventKind = kind;
    routed.x = event.x;
    routed.y = event.y;
    routed.isShiftDown = event.isShiftDown;
    routed.isCtrlDown = event.isCtrlDown;
    routed.isAltDown = event.isAltDown;
    routed.keyCode = event.keyCode;
    routed.keySym = event.keySym;
    routed.key=event.key;routed.isAutoRepeat=event.isAutoRepeat;routed.area=event.area;
    routed.displayPosition=event.displayPosition;routed.displayScale=event.displayScale;
    routed.wheelDelta=event.wheelDelta;routed.wheelUnit=event.wheelUnit;routed.phase=event.phase;
    try {
        const auto result = context->SendInput(routed);
        return {
            result.isSucceeded,
            result.isHandled,
            result.isPropagationStopped,
            result.isSucceeded ? HostErrorCode::None
                : HostErrorCode::OperationFailed,
            result.isSucceeded ? std::string{}
                : "Host input handler rejected the operation." };
    }
    catch (...) {
        return {
            false,
            false,
            true,
            HostErrorCode::OperationFailed,
            "Host input dispatch raised an exception." };
    }
}

bool HostInputRegistry::Impl::Stop()
{
    if (m_dispatchDepth != 0 || !m_featureBindings.empty()
        || m_hostBinding) {
        return false;
    }

    bool isStopped = true;
    auto route = m_installedRoutes.begin();
    while (route != m_installedRoutes.end()) {
        const auto context = route->context.lock();
        if (!context || context->ClearInputHandler()) {
            route = m_installedRoutes.erase(route);
        }
        else {
            isStopped = false;
            ++route;
        }
    }
    if (m_installedRoutes.empty()) {
        m_isStarted = false;
        InteractionControllerAccess::Stop(*controller);
    }
    return isStopped && m_installedRoutes.empty();
}

HostInputRegistry::HostInputRegistry(
    std::weak_ptr<IHostViewDirectory> directory)
    : m_impl(std::make_shared<Impl>(std::move(directory)))
{
}

HostInputRegistry::~HostInputRegistry()
{
    if (m_impl && !m_impl->Stop()) {
        std::cerr
            << "[Host] Input registry destroyed before owner-thread cleanup.\n";
    }
}

bool HostInputRegistry::Start(HostViewTargets allViews)
{
    return m_impl && m_impl->Start(allViews);
}

HostInputPort& HostInputRegistry::GetFeaturePort()
{
    return m_impl->GetFeaturePort();
}

bool HostInputRegistry::SetHostInput(
    HostViewTargets targets,
    HostCallback onInput)
{
    return m_impl
        && m_impl->SetHostInput(std::move(targets), std::move(onInput));
}

bool HostInputRegistry::ClearHostInput()
{
    return m_impl && m_impl->ClearHostInput();
}

HostInputResult HostInputRegistry::SendInput(const HostInputEvent& event)
{
    return m_impl
        ? m_impl->SendInput(event)
        : HostInputResult{
            false,
            false,
            false,
            HostErrorCode::SessionNotReady,
            "Host input registry is not available." };
}

bool HostInputRegistry::Stop()
{
    return m_impl && m_impl->Stop();
}

std::shared_ptr<InteractionController> HostInputRegistry::GetController() const {return m_impl?m_impl->controller:nullptr;}

FeatureInternal::PartCaptureGuardDirectory*
FeatureInternal::GetPartCaptureGuardDirectory(HostInputPort& port)
{
    return FindCaptureDirectory(port);
}

FeatureInternal::PartCaptureGuardDirectory*
FeatureInternal::GetPartCaptureGuardDirectory(HostInputRegistry& registry)
{
    return GetPartCaptureGuardDirectory(registry.GetFeaturePort());
}
