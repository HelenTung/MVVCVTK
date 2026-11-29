#pragma once
#include "Interaction/InteractionController.h"
#include "Interaction/InteractionTypes.h"
#include "Interaction/Internal/BindingDiagnostics.h"
#include "Interaction/Internal/InteractionRoutingTypes.h"
#include <cstddef>

struct InteractionView final {
    std::string id;
    InteractionViewClass viewClass=InteractionViewClass::Any;
};
class InteractionControllerAccess final {
public:
    static void Start(InteractionController&,std::vector<InteractionView>,
        std::function<std::shared_ptr<ViewNavigation>(const std::string&)>,
        std::function<NavigationStatus(const std::string&,std::shared_ptr<ViewNavigation>)>);
    static void Stop(InteractionController&);
    static bool GetIsValid(const InteractionController&);
    static bool PrepareKeyEvent(InteractionController&,InteractionEvent&);
    static void SetKeyHandled(InteractionController&,const InteractionEvent&,bool);
    static void ClearKeys(InteractionController&,const std::string&);
    static void SetFallbackAction(InteractionController&,std::function<ActionTriggerResult(std::string_view,const ActionContext&)>);
    static void SetCaptureCancel(InteractionController&,std::function<ActionTriggerResult(const ActionContext&)>);
    static void SetBindingsChanged(InteractionController&,std::function<void()>);
    static bool Register(InteractionController&,InteractionActionInfo,
        std::vector<std::string> viewIds,std::function<ActionTriggerResult(const ActionContext&)>);
    static void RemoveOwner(InteractionController&,std::string_view ownerId);
    static void SetViewClass(InteractionController&,const std::string&,InteractionViewClass);
    static void NotifyBindingsChanged(InteractionController&);
    static bool SetOwner(InteractionController&,const std::string& viewId,std::string ownerId);
    static std::string GetOwner(const InteractionController&,const std::string& viewId);
    static InteractionInternal::ActionTriggerOutcome TriggerDetailed(
        InteractionController&,std::string_view,const ActionContext&);
    static InteractionInternal::BindingUpdateResult ApplyBindingsDetailed(
        InteractionController&,const BindingPatch&);
    static InteractionInternal::BindingUpdateResult ImportBindingsDetailed(
        InteractionController&,const IInputBindings&,const BindingScope&);
    static InteractionInternal::BindingUpdateResult LoadSettingsDetailed(
        InteractionController&,const InteractionSettings&);
    static InteractionInternal::TriggerDispositionDelivery SetBoundaryDisposition(
        InteractionController&,const ActionContext&,
        InteractionInternal::ActionTriggerDisposition);
    static bool MarkTriggerFailed(
        InteractionController&,const ActionContext&);
    static bool Matches(const InteractionController&,std::string_view key,const InteractionEvent&);
    static std::vector<std::string> GetMatchedActions(const InteractionController&,const InteractionEvent&);
    static bool GetCancelMatched(const InteractionController&,const InteractionEvent&);
    // 仅供单测观察注册一致性；不是运行时契约。
    static std::size_t GetRegisteredCount() noexcept;
};
