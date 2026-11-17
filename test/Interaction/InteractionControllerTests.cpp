#include "InteractionControllerTests.h"
#include "Host/HostInputRegistry.h"
#include "Host/HostCommandRouter.h"
#include "Host/HostRoutes.h"
#include "ViewContext.h"
#include "Interaction/InteractionControllerAccess.h"
#include "Interaction/NavigationBindings.h"
#include <iostream>
#include <stdexcept>

int InteractionControllerSuite::GetFailCount() const {
    int failures=0;const auto check=[&](bool ok,const char* text){if(!ok){++failures;std::cerr<<text<<'\n';}};
    auto views=std::make_shared<HostRouteStub>();
    auto first=std::make_shared<ViewContextStub>();auto second=std::make_shared<ViewContextStub>();
    views->CreateView("first",HostRenderViewRole::FrontBackSlice,first);
    views->CreateView("second",HostRenderViewRole::FrontBackSlice,second);
    HostInputRegistry registry(views->GetViewDirectory());
    HostViewTargets all;all.viewIds={"first","second"};check(registry.Start(all),"统一输入注册失败");
    const auto c=registry.GetController();
    BindingPatch patch;
    InputBinding zoom{InputTriggerKind::WheelForward,InputMouseButton::None,2,5};
    patch.Replace(std::string(NavigationBindingKeys::ZoomWheelForward),zoom,BindingScope::Slices());
    check(InteractionControllerAccess::ApplyBindingsDetailed(*c,patch).status==InteractionInternal::BindingStatus::Conflict,"单独抢占 Ctrl 滚轮必须报告冲突");
    patch.Replace(std::string(NavigationBindingKeys::SliceForward),{InputTriggerKind::WheelForward,InputMouseButton::None,0,2},BindingScope::Slices());
    check(c->ApplyBindings(patch).GetIsSucceeded(),"批量让键应同时生效");
    BindingPatch perView;perView.Disable(std::string(NavigationBindingKeys::ZoomWheelForward),BindingScope::View("first"));
    check(c->ApplyBindings(perView).GetIsSucceeded(),"视图禁用失败");
    InteractionEvent wheel;wheel.viewId="first";wheel.vizMode=VizMode::SliceFront_back;wheel.eventKind=InteractionEventKind::WheelForward;wheel.isCtrlDown=true;
    check(!InteractionControllerAccess::Matches(*c,NavigationBindingKeys::ZoomWheelForward,wheel),"Disable 不得恢复下层默认");
    wheel.viewId="second";check(InteractionControllerAccess::Matches(*c,NavigationBindingKeys::ZoomWheelForward,wheel),"视图覆盖不应串窗口");
    perView.changes.clear();perView.UseDefault(std::string(NavigationBindingKeys::ZoomWheelForward),BindingScope::View("first"));
    check(c->ApplyBindings(perView).GetIsSucceeded(),"恢复继承失败");
    wheel.viewId="first";check(InteractionControllerAccess::Matches(*c,NavigationBindingKeys::ZoomWheelForward,wheel),"UseDefault 应继承切片层");
    BindingPatch invalidDefault; BindingScope invalidScope; invalidScope.area=static_cast<InputArea>(255);
    invalidDefault.UseDefault(std::string(NavigationBindingKeys::ZoomWheelForward),invalidScope);
    check(InteractionControllerAccess::ApplyBindingsDetailed(*c,invalidDefault).status==InteractionInternal::BindingStatus::Invalid,"UseDefault 也必须校验作用域");
    InteractionEvent physical;physical.viewId="first";physical.eventKind=InteractionEventKind::KeyPress;physical.key='E';
    (void)InteractionControllerAccess::PrepareKeyEvent(*c,physical);InteractionControllerAccess::SetKeyHandled(*c,physical,true);
    physical.eventKind=InteractionEventKind::TextInput;
    check(InteractionControllerAccess::PrepareKeyEvent(*c,physical),"已处理按键的 TextInput 应被消费");
    physical.viewId="second";physical.eventKind=InteractionEventKind::KeyRelease;
    check(InteractionControllerAccess::PrepareKeyEvent(*c,physical),"焦点换视图后的 release 应清理原物理键");
    physical.eventKind=InteractionEventKind::KeyPress;physical.isAutoRepeat=false;
    (void)InteractionControllerAccess::PrepareKeyEvent(*c,physical);check(!physical.isAutoRepeat,"释放后重新按下不能误判为 repeat");
    InteractionControllerAccess::ClearKeys(*c,"second");
    BindingPatch future;future.Disable("future.commit.key");check(c->ApplyBindings(future).GetIsSucceeded(),"未装配模块配置应可保留");
    const auto saved=c->GetSettings();check(!saved.bindings.empty(),"设置应保存可枚举的值");
    int count=0;std::string target;
    ApplicationAction app;app.info.actionId="application.exportData";app.info.ownerId="application";
    app.info.bindings.push_back({"application.exportData.key",{InputTriggerKind::KeyPress,InputMouseButton::None,2,5,'E'},true,{},"",{InputTriggerKind::KeyPress}});
    app.execute=[&](const ActionContext& context){++count;target=context.viewId;return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,std::nullopt,42);};
    check(c->RegisterAction(std::move(app)),"应用动作登记失败");
    InteractionEvent key;key.eventKind=InteractionEventKind::KeyPress;key.key='E';key.isCtrlDown=true;
    const auto result=second->OnInput(key);check(result.isHandled&&count==1&&target=="second","快捷键必须使用实际 viewId");
    key.isAutoRepeat=true;(void)second->OnInput(key);check(count==1,"一次性操作不应接受自动重复");
    ActionContext context;context.viewId="first";
    const auto trigger=c->Trigger("application.exportData",context);
    check(trigger.GetAdmission()==ActionAdmissionStatus::Accepted&&!trigger.GetFinalStatus()&&trigger.requestId==42&&count==2,"Trigger 必须保留异步接纳语义");
    BindingPatch disable;disable.Disable("application.exportData.key");check(c->ApplyBindings(disable).GetIsSucceeded(),"禁用应用快捷键失败");
    key.isAutoRepeat=false;(void)second->OnInput(key);check(count==2,"禁用后旧键不得执行");
    check(c->Trigger("application.exportData",context).GetAdmission()==ActionAdmissionStatus::Accepted&&count==3,"禁用快捷键不应禁用按钮");
    check(c->Trigger("interaction.confirm",context).GetAdmission()==ActionAdmissionStatus::Rejected,"无当前工具不能猜测确认对象");
    ApplicationAction duplicate;duplicate.info.actionId="application.duplicate";duplicate.info.ownerId="application";
    duplicate.info.bindings.push_back({"application.exportData.key",{InputTriggerKind::KeyPress,InputMouseButton::None,0,7,'D'}});
    duplicate.execute=[](const ActionContext&){return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);};
    check(!c->RegisterAction(std::move(duplicate)),"同一 bindingKey 不得跨动作重复登记");
    ApplicationAction conflicting;conflicting.info.actionId="application.another";conflicting.info.ownerId="application";
    conflicting.info.bindings.push_back({"application.another.key",{InputTriggerKind::KeyPress,InputMouseButton::None,2,5,'e'},true,{},"",{InputTriggerKind::KeyPress}});
    conflicting.execute=[](const ActionContext&){return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);};
    check(c->RegisterAction(std::move(conflicting)),"动态动作冲突不应阻止装配");
    BindingPatch restore;restore.UseDefault("application.exportData.key");
    check(InteractionControllerAccess::ApplyBindingsDetailed(*c,restore).status==InteractionInternal::BindingStatus::Conflict,"键码大小写归一后也必须参与冲突检查");
    check(c->RemoveAction("application.another"),"动态动作卸载失败");
    check(c->RemoveAction("application.exportData"),"应用动作卸载失败");
    ApplicationAction cancelledAction;cancelledAction.info.actionId="application.cancelled";cancelledAction.info.ownerId="application";
    cancelledAction.info.isTriggerable=true;
    cancelledAction.info.bindings.push_back({"application.cancelled.key",{InputTriggerKind::KeyPress,InputMouseButton::None,0,0,'Z'},true,{},"",{InputTriggerKind::KeyPress}});
    cancelledAction.execute=[](const ActionContext&){return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Cancelled,23);};
    check(c->RegisterAction(std::move(cancelledAction)),"取消动作登记失败");
    const auto cancelledTrigger=c->Trigger("application.cancelled",context);
    check(cancelledTrigger.GetAdmission()==ActionAdmissionStatus::Accepted
        && cancelledTrigger.GetFinalStatus()==ActionFinalStatus::Cancelled
        && cancelledTrigger.requestId==23,"取消终态真实路由失败");
    check(c->RemoveAction("application.cancelled"),"取消动作卸载失败");
    ApplicationAction invalidWriter;invalidWriter.info.actionId="application.invalidWriter";invalidWriter.info.ownerId="application";
    invalidWriter.execute=[c](const ActionContext& ctx){
        (void)InteractionControllerAccess::SetBoundaryDisposition(*c,ctx,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(invalidWriter)),"writer 动作登记失败");
    const auto writerOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.invalidWriter",context);
    check(writerOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Invalid,"writer Invalid 未写入同次 outcome");
    check(c->RemoveAction("application.invalidWriter"),"writer 动作卸载失败");
    ApplicationAction failedWriter;failedWriter.info.actionId="application.failedWriter";failedWriter.info.ownerId="application";
    failedWriter.execute=[c](const ActionContext& ctx){
        (void)InteractionControllerAccess::SetBoundaryDisposition(*c,ctx,
            InteractionInternal::ActionTriggerDisposition::Failed);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(failedWriter)),"Failed writer 动作登记失败");
    const auto failedWriterOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.failedWriter",context);
    check(failedWriterOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,"writer Failed 未写入同次 outcome");
    check(c->RemoveAction("application.failedWriter"),"Failed writer 动作卸载失败");
    ApplicationAction throwingWriter;throwingWriter.info.actionId="application.throwingWriter";throwingWriter.info.ownerId="application";
    throwingWriter.execute=[c](const ActionContext& ctx)->ActionTriggerResult {
        (void)InteractionControllerAccess::SetBoundaryDisposition(*c,ctx,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        throw std::runtime_error("writer then throw");
    };
    check(c->RegisterAction(std::move(throwingWriter)),"异常 writer 动作登记失败");
    const auto throwingOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.throwingWriter",context);
    check(throwingOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,"异常未优先于先前 writer 的 Failed");
    check(c->RemoveAction("application.throwingWriter"),"异常 writer 动作卸载失败");
    ApplicationAction reentrantWriter;reentrantWriter.info.actionId="application.reentrantWriter";reentrantWriter.info.ownerId="application";
    reentrantWriter.execute=[c](const ActionContext& ctx){
        const auto nested=InteractionControllerAccess::TriggerDetailed(*c,"application.reentrantWriter",ctx);
        (void)InteractionControllerAccess::MarkTriggerFailed(*c,ctx);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(reentrantWriter)),"重入 writer 动作登记失败");
    const auto reentrantOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.reentrantWriter",context);
    check(reentrantOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,"重入 Busy 后外层 Mark 未强制 Failed");
    check(c->RemoveAction("application.reentrantWriter"),"重入 writer 动作卸载失败");
    ActionContext foreignContext;foreignContext.viewId="first";
    const auto rejectedDelivery=InteractionControllerAccess::SetBoundaryDisposition(*c,foreignContext,
        InteractionInternal::ActionTriggerDisposition::Invalid);
    check(rejectedDelivery==InteractionInternal::TriggerDispositionDelivery::ContextRejected,"非活跃 context writer 未被拒绝");
    InteractionControllerAccess::SetCaptureCancel(*c,[](const ActionContext&)->ActionTriggerResult {
        throw std::runtime_error("cancel throw");
    });
    const auto cancelThrowOutcome=InteractionControllerAccess::TriggerDetailed(*c,"interaction.cancel",context);
    InteractionControllerAccess::SetCaptureCancel(*c,{});
    check(cancelThrowOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,"cancel 异常未强制 Failed");
    ApplicationAction stopMark;stopMark.info.actionId="application.stopMark";stopMark.info.ownerId="application";
    stopMark.execute=[c](const ActionContext& ctx){
        InteractionControllerAccess::Stop(*c);
        (void)InteractionControllerAccess::MarkTriggerFailed(*c,ctx);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(stopMark)),"Stop/Mark 动作登记失败");
    const auto stopOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.stopMark",context);
    check(stopOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,"Stop 后 MarkTriggerFailed 未强制 Failed");
    check(registry.Stop(),"输入停止失败");
    check(InteractionControllerAccess::ApplyBindingsDetailed(*c,{}).status==InteractionInternal::BindingStatus::Failed&&c->Trigger("application.exportData",context).GetAdmission()==ActionAdmissionStatus::Rejected,"旧控制器在停止后必须失效");
    const auto mappedAccepted=MakeActionTriggerResult(ActionAdmissionStatus::Accepted,std::nullopt,17);
    check(mappedAccepted.GetAdmission()==ActionAdmissionStatus::Accepted&&!mappedAccepted.GetFinalStatus()&&mappedAccepted.requestId==17,"异步接纳映射失败");
    const auto mappedFailed=MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Failed,18);
    check(mappedFailed.GetFinalStatus()==ActionFinalStatus::Failed,"已接管失败映射失败");
    const auto mappedCancelled=MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Cancelled,19);
    check(mappedCancelled.GetFinalStatus()==ActionFinalStatus::Cancelled,"已接管取消映射失败");
    const auto mappedRejected=MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,20);
    check(mappedRejected.GetAdmission()==ActionAdmissionStatus::Rejected&&!mappedRejected.GetFinalStatus(),"拒绝映射失败");
    BindingUpdateResult finalBinding{false,"invalid binding"};
    check(!finalBinding.GetIsSucceeded()&&!finalBinding.GetMessage().empty(),"绑定失败访问器失败");
    finalBinding={true,{}};
    check(finalBinding.GetIsSucceeded()&&finalBinding.GetMessage().empty(),"绑定成功访问器失败");
    return failures;
}
