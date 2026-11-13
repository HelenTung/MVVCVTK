#pragma once
#include "Interaction/InputBindings.h"
#include "Interaction/ViewNavigation.h"
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

struct InteractionActionBinding final {
    std::string bindingKey;
    InputBinding defaultBinding;
    bool isEnabledByDefault=true;
    BindingScope scope;
    // 同一场景内的同级输入不能重叠；工具场景由所属模块激活。
    std::string scene;
    std::vector<InputTriggerKind> supportedTriggers;
};
struct InteractionActionInfo final {
    std::string actionId;
    std::string ownerId;
    std::vector<InteractionActionBinding> bindings;
    bool isCurrentToolCommand=false;
    bool isTriggerable=false;
};
struct ActionContext final {
    std::string viewId;
    InputArea area=InputArea::View;
    NavigationInput input;
};
enum class ActionTriggerStatus : std::uint8_t {
    Completed, Accepted, Unavailable, Invalid, Busy, Failed, // 1ca values; Phase 1 storage
    AcceptedFailed, AcceptedCancelled                        // Phase 1 factory-only values
};

// Phase 1 final shape. The legacy status remains the single stored truth until
// B4; GetAdmission/GetFinalStatus are the lossless read side.
enum class ActionAdmissionStatus : std::uint8_t { Accepted, Rejected };
enum class ActionFinalStatus : std::uint8_t { Completed, Failed, Cancelled };

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
struct ActionTriggerResult final {
    // B2 Phase 1 deprecated; removal in B4.
    ActionTriggerStatus status=ActionTriggerStatus::Unavailable;
    std::uint64_t requestId=0;

    ActionAdmissionStatus GetAdmission() const noexcept
    {
        return status==ActionTriggerStatus::Unavailable
            || status==ActionTriggerStatus::Invalid
            || status==ActionTriggerStatus::Busy
            || status==ActionTriggerStatus::Failed
            ? ActionAdmissionStatus::Rejected : ActionAdmissionStatus::Accepted;
    }
    std::optional<ActionFinalStatus> GetFinalStatus() const noexcept
    {
        switch(status) {
        case ActionTriggerStatus::Completed: return ActionFinalStatus::Completed;
        case ActionTriggerStatus::Accepted: return std::nullopt;
        case ActionTriggerStatus::AcceptedFailed: return ActionFinalStatus::Failed;
        case ActionTriggerStatus::AcceptedCancelled: return ActionFinalStatus::Cancelled;
        default: return std::nullopt;
        }
    }
};

inline ActionTriggerResult MakeActionTriggerResult(
    const ActionAdmissionStatus admission,
    const std::optional<ActionFinalStatus> finalStatus,
    const std::uint64_t requestId) noexcept
{
    ActionTriggerResult result;
    result.requestId=requestId;
    if(admission==ActionAdmissionStatus::Rejected) {
        result.status=ActionTriggerStatus::Unavailable;
        return result;
    }
    if(!finalStatus) result.status=ActionTriggerStatus::Accepted;
    else switch(*finalStatus) {
    case ActionFinalStatus::Completed: result.status=ActionTriggerStatus::Completed; break;
    case ActionFinalStatus::Failed: result.status=ActionTriggerStatus::AcceptedFailed; break;
    case ActionFinalStatus::Cancelled: result.status=ActionTriggerStatus::AcceptedCancelled; break;
    }
    return result;
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
struct NavigationSettings final { std::string viewId; NavigationOptions options; };
struct InteractionSettings final {
    std::vector<BindingChange> bindings;
    std::vector<NavigationSettings> navigation;
};
struct ApplicationAction final {
    InteractionActionInfo info;
    // owner thread 同步调用；异步动作返回 Accepted，沿用原业务完成链。
    std::function<ActionTriggerResult(const ActionContext&)> execute;
};
class InteractionControllerAccess;
// Session 统一配置句柄；调度和捕获规则不能继承重写。
class InteractionController final {
public:
    InteractionController();
    ~InteractionController();
    InteractionController(const InteractionController&)=delete;
    InteractionController& operator=(const InteractionController&)=delete;
    BindingUpdateResult ApplyBindings(const BindingPatch& patch);
    BindingUpdateResult ImportBindings(const IInputBindings& source,const BindingScope& scope={});
    std::vector<EffectiveBinding> GetBindings(const BindingScope& scope={}) const;
    std::vector<InteractionActionInfo> GetActions() const;
    std::shared_ptr<ViewNavigation> GetNavigation(const std::string& viewId);
    NavigationStatus SetNavigation(const std::string& viewId,std::shared_ptr<ViewNavigation> navigation);
    ActionTriggerResult Trigger(std::string_view actionId,const ActionContext& context);
    bool RegisterAction(ApplicationAction action);
    bool RemoveAction(std::string_view actionId);
    InteractionSettings GetSettings() const;
    BindingUpdateResult LoadSettings(const InteractionSettings& settings);
private:
    friend class InteractionControllerAccess;
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
