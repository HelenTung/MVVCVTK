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
enum class ActionAdmissionStatus : std::uint8_t { Accepted, Rejected };
enum class ActionFinalStatus : std::uint8_t { Completed, Failed, Cancelled };

struct ActionTriggerResult final {
    ActionAdmissionStatus admission = ActionAdmissionStatus::Rejected;
    std::optional<ActionFinalStatus> finalStatus;
    std::uint64_t requestId=0;

    ActionAdmissionStatus GetAdmission() const noexcept
    {
        return admission;
    }
    std::optional<ActionFinalStatus> GetFinalStatus() const noexcept
    {
        return finalStatus;
    }
};

inline ActionTriggerResult MakeActionTriggerResult(
    const ActionAdmissionStatus admission,
    const std::optional<ActionFinalStatus> finalStatus,
    const std::uint64_t requestId) noexcept
{
    ActionTriggerResult result;
    result.admission=admission;
    result.requestId=requestId;
    if(admission==ActionAdmissionStatus::Rejected) {
        result.finalStatus.reset();
        return result;
    }
    result.finalStatus=finalStatus;
    return result;
}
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
// Session 统一配置句柄；调度和捕获规则不能继承重写。
class InteractionController final {
public:
    InteractionController();
    ~InteractionController();
    InteractionController(const InteractionController&)=delete;
    InteractionController& operator=(const InteractionController&)=delete;
    InteractionController(InteractionController&&) noexcept;
    InteractionController& operator=(InteractionController&&) noexcept;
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
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
