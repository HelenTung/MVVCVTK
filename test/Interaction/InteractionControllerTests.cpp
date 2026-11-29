#include "InteractionControllerTests.h"
#include "Host/HostInputRegistry.h"
#include "Host/HostCommandRouter.h"
#include "Host/HostRoutes.h"
#include "ViewContext.h"
#include "Interaction/InteractionControllerAccess.h"
#include "Interaction/NavigationAccess.h"
#include "Interaction/NavigationBindings.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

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
    InteractionInternal::ActionTriggerDisposition nestedDisposition=InteractionInternal::ActionTriggerDisposition::Unavailable;
    InteractionInternal::TriggerDispositionDelivery nestedDelivery=InteractionInternal::TriggerDispositionDelivery::Delivered;
    bool nestedMarked=true;
    ApplicationAction reentrantWriter;reentrantWriter.info.actionId="application.reentrantWriter";reentrantWriter.info.ownerId="application";
    reentrantWriter.execute=[c,&nestedDisposition,&nestedDelivery,&nestedMarked](const ActionContext& ctx){
        (void)InteractionControllerAccess::SetBoundaryDisposition(*c,ctx,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        nestedDisposition=InteractionControllerAccess::TriggerDetailed(*c,"application.reentrantWriter",ctx).disposition;
        ActionContext nestedContext;nestedContext.viewId="first";
        nestedDelivery=InteractionControllerAccess::SetBoundaryDisposition(*c,nestedContext,
            InteractionInternal::ActionTriggerDisposition::Failed);
        nestedMarked=InteractionControllerAccess::MarkTriggerFailed(*c,nestedContext);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(reentrantWriter)),"重入 writer 动作登记失败");
    const auto reentrantOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.reentrantWriter",context);
    check(nestedDisposition==InteractionInternal::ActionTriggerDisposition::Busy,"重入调用必须在 Busy 早退");
    check(nestedDelivery==InteractionInternal::TriggerDispositionDelivery::ContextRejected&&!nestedMarked,"嵌套上下文写入未被拒绝");
    check(reentrantOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Invalid,"嵌套调用清空外层 writer slot");
    check(c->RemoveAction("application.reentrantWriter"),"重入 writer 动作卸载失败");
    InteractionInternal::ActionTriggerDisposition nestedMarkDisposition=InteractionInternal::ActionTriggerDisposition::Unavailable;
    bool outerMarked=false;
    ApplicationAction reentrantMarker;reentrantMarker.info.actionId="application.reentrantMarker";reentrantMarker.info.ownerId="application";
    reentrantMarker.execute=[c,&nestedMarkDisposition,&outerMarked](const ActionContext& ctx){
        outerMarked=InteractionControllerAccess::MarkTriggerFailed(*c,ctx);
        nestedMarkDisposition=InteractionControllerAccess::TriggerDetailed(*c,"application.reentrantMarker",ctx).disposition;
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(reentrantMarker)),"重入 marker 动作登记失败");
    const auto reentrantMarkOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.reentrantMarker",context);
    check(outerMarked&&nestedMarkDisposition==InteractionInternal::ActionTriggerDisposition::Busy
        &&reentrantMarkOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,
        "嵌套调用清空外层失败标记");
    check(c->RemoveAction("application.reentrantMarker"),"重入 marker 动作卸载失败");
    ActionContext foreignContext;foreignContext.viewId="first";
    const auto rejectedDelivery=InteractionControllerAccess::SetBoundaryDisposition(*c,foreignContext,
        InteractionInternal::ActionTriggerDisposition::Invalid);
    check(rejectedDelivery==InteractionInternal::TriggerDispositionDelivery::ContextRejected,"非活跃 context writer 未被拒绝");
    InteractionInternal::TriggerDispositionDelivery wrongThreadDelivery=InteractionInternal::TriggerDispositionDelivery::Delivered;
    InteractionInternal::ActionTriggerDisposition wrongThreadDisposition=InteractionInternal::ActionTriggerDisposition::Completed;
    std::thread wrongThread([&]{
        wrongThreadDelivery=InteractionControllerAccess::SetBoundaryDisposition(*c,context,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        wrongThreadDisposition=InteractionControllerAccess::TriggerDetailed(*c,"interaction.confirm",context).disposition;
    });
    wrongThread.join();
    check(wrongThreadDelivery==InteractionInternal::TriggerDispositionDelivery::ContextRejected,"错误线程 writer 未被拒绝");
    check(wrongThreadDisposition==InteractionInternal::ActionTriggerDisposition::Unavailable,"错误线程触发必须拒绝");
    InteractionInternal::TriggerDispositionDelivery activeForeignDelivery=InteractionInternal::TriggerDispositionDelivery::Delivered;
    ApplicationAction activeForeignWriter;activeForeignWriter.info.actionId="application.activeForeignWriter";activeForeignWriter.info.ownerId="application";
    activeForeignWriter.execute=[c,&activeForeignDelivery](const ActionContext& ctx){
        (void)InteractionControllerAccess::SetBoundaryDisposition(*c,ctx,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        ActionContext foreign;foreign.viewId="first";
        activeForeignDelivery=InteractionControllerAccess::SetBoundaryDisposition(*c,foreign,
            InteractionInternal::ActionTriggerDisposition::Failed);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    };
    check(c->RegisterAction(std::move(activeForeignWriter)),"活跃外层 writer 动作登记失败");
    const auto activeForeignOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.activeForeignWriter",context);
    check(activeForeignDelivery==InteractionInternal::TriggerDispositionDelivery::ContextRejected
        &&activeForeignOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Invalid,
        "活跃外层期间错误 context 串扰了外层 slot");
    check(c->RemoveAction("application.activeForeignWriter"),"活跃外层 writer 动作卸载失败");
    check(InteractionControllerAccess::SetOwner(*c,"first","cancel.owner"),"cancel 哨兵 owner 设置失败");
    InteractionActionInfo cancelSentinel;cancelSentinel.actionId="interaction.cancel";cancelSentinel.ownerId="cancel.owner";cancelSentinel.isTriggerable=true;
    int cancelSentinelExecutions=0;
    check(InteractionControllerAccess::Register(*c,cancelSentinel,{"first"},
        [&](const ActionContext&){++cancelSentinelExecutions;
            return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);}),
        "cancel 哨兵动作登记失败");
    InteractionControllerAccess::SetCaptureCancel(*c,[](const ActionContext&)->ActionTriggerResult {
        throw std::runtime_error("cancel throw");
    });
    const auto cancelThrowOutcome=InteractionControllerAccess::TriggerDetailed(*c,"interaction.cancel",context);
    InteractionControllerAccess::SetCaptureCancel(*c,{});
    check(cancelThrowOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,"cancel 异常未强制 Failed");
    check(cancelSentinelExecutions==0,"cancel 异常后仍执行了 selected 动作");
    check(InteractionControllerAccess::SetOwner(*c,"first",{}),"cancel 哨兵 owner 复位失败");
    int fallbackNestedExecutions=0;
    ApplicationAction fallbackNested;fallbackNested.info.actionId="application.fallbackNested";fallbackNested.info.ownerId="application";
    fallbackNested.execute=[&](const ActionContext&){++fallbackNestedExecutions;
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);};
    check(c->RegisterAction(std::move(fallbackNested)),"fallback 嵌套动作登记失败");
    InteractionInternal::ActionTriggerOutcome fallbackNestedOutcome;
    InteractionControllerAccess::SetFallbackAction(*c,[c,&fallbackNestedOutcome](std::string_view,
        const ActionContext& ctx){
        (void)InteractionControllerAccess::SetBoundaryDisposition(*c,ctx,
            InteractionInternal::ActionTriggerDisposition::Invalid);
        fallbackNestedOutcome=InteractionControllerAccess::TriggerDetailed(*c,"application.fallbackNested",ctx);
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    });
    const auto fallbackSlotOutcome=InteractionControllerAccess::TriggerDetailed(*c,"interaction.unregistered.fallback",context);
    check(fallbackNestedOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Busy,"fallback 内重入未在 Busy 早退");
    check(fallbackNestedExecutions==0,"fallback 内重入执行了内层动作");
    check(fallbackSlotOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Invalid,"fallback 内重入清空外层 slot");
    bool fallbackMarked=false;
    InteractionInternal::ActionTriggerDisposition fallbackMarkNestedDisposition=InteractionInternal::ActionTriggerDisposition::Unavailable;
    InteractionControllerAccess::SetFallbackAction(*c,[c,&fallbackMarked,&fallbackMarkNestedDisposition](std::string_view,
        const ActionContext& ctx){
        fallbackMarked=InteractionControllerAccess::MarkTriggerFailed(*c,ctx);
        fallbackMarkNestedDisposition=InteractionControllerAccess::TriggerDetailed(*c,"application.fallbackNested",ctx).disposition;
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    });
    const auto fallbackMarkOutcome=InteractionControllerAccess::TriggerDetailed(*c,"interaction.unregistered.fallback",context);
    check(fallbackMarked&&fallbackMarkNestedDisposition==InteractionInternal::ActionTriggerDisposition::Busy
        &&fallbackMarkOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,
        "fallback 内重入清空外层失败标记");
    int fallbackReentryCount=0;
    InteractionInternal::ActionTriggerDisposition fallbackSelfDisposition=InteractionInternal::ActionTriggerDisposition::Unavailable;
    InteractionControllerAccess::SetFallbackAction(*c,[c,&fallbackReentryCount,&fallbackSelfDisposition](std::string_view id,
        const ActionContext& ctx){
        // 旧实现无调用守卫时这里会递归；上限保护让回归表现为断言失败而不是爆栈。
        if(++fallbackReentryCount>1) return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
        fallbackSelfDisposition=InteractionControllerAccess::TriggerDetailed(*c,id,ctx).disposition;
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
    });
    (void)InteractionControllerAccess::TriggerDetailed(*c,"interaction.unregistered.fallback",context);
    check(fallbackReentryCount==1&&fallbackSelfDisposition==InteractionInternal::ActionTriggerDisposition::Busy,
        "fallback 自身重入未在 Busy 早退");
    InteractionControllerAccess::SetFallbackAction(*c,{});
    check(c->RemoveAction("application.fallbackNested"),"fallback 嵌套动作卸载失败");
    InteractionController fallbackStopController;
    InteractionControllerAccess::Start(fallbackStopController,{{"stopView",InteractionViewClass::Slice}},{},{});
    ActionContext fallbackStopContext;fallbackStopContext.viewId="stopView";
    bool capturedStateAlive=false;
    {
        auto capturedState=std::make_shared<int>(11);
        InteractionControllerAccess::SetFallbackAction(fallbackStopController,
            [c=&fallbackStopController,capturedState,&capturedStateAlive](std::string_view,
                const ActionContext& ctx){
                InteractionControllerAccess::Stop(*c);
                capturedStateAlive=(*capturedState==11);
                if(capturedStateAlive)(void)InteractionControllerAccess::MarkTriggerFailed(*c,ctx);
                return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
            });
        capturedState.reset();
        const auto fallbackStopOutcome=InteractionControllerAccess::TriggerDetailed(
            fallbackStopController,"interaction.fallbackStop",fallbackStopContext);
        check(capturedStateAlive&&fallbackStopOutcome.disposition==InteractionInternal::ActionTriggerDisposition::Failed,
            "fallback 内 Stop 后捕获状态丢失或失败未投递");
        check(!InteractionControllerAccess::GetIsValid(fallbackStopController),"fallback 内 Stop 后控制器仍有效");
    }
    InteractionController importStopController;
    InteractionControllerAccess::Start(importStopController,{{"importView",InteractionViewClass::Slice}},{},{});
    struct StopOnOverrideBindings final : IInputBindings {
        InteractionController* controller=nullptr;
        mutable int calls=0;
        InputBindingOverride GetOverride(std::string_view,InputBinding&) const noexcept override {
            ++calls;
            InteractionControllerAccess::Stop(*controller);
            return InputBindingOverride::UseDefault;
        }
    } stopOnOverride;
    stopOnOverride.controller=&importStopController;
    const auto importStopResult=InteractionControllerAccess::ImportBindingsDetailed(
        importStopController,stopOnOverride,BindingScope::ViewArea());
    check(importStopResult.status==InteractionInternal::BindingStatus::Failed,
        "GetOverride 内 Stop 后导入未安全失败");
    check(stopOnOverride.calls==1,"GetOverride 内 Stop 后仍继续调用外部回调");
    check(!InteractionControllerAccess::GetIsValid(importStopController),"导入回调 Stop 后控制器仍有效");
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
    // 指针注册表所有权：移动构造/移动赋值/自移动/析构与 moved-from 安全返回。
    {
        const auto before=InteractionControllerAccess::GetRegisteredCount();
        {
            InteractionController source;
            check(InteractionControllerAccess::GetRegisteredCount()==before+1,"控制器构造未登记");
            check(InteractionControllerAccess::GetIsValid(source),"新控制器无效");
            InteractionController movedController(std::move(source));
            check(InteractionControllerAccess::GetRegisteredCount()==before+1,"控制器移动构造登记数错误");
            check(!InteractionControllerAccess::GetIsValid(source),"moved-from 控制器仍有效");
            check(source.GetActions().empty()&&source.GetBindings({}).empty()
                &&source.GetSettings().bindings.empty()
                &&!source.RemoveAction("interaction.cancel")
                &&!source.RegisterAction({})
                &&!source.ApplyBindings({}).GetIsSucceeded()
                &&source.Trigger("interaction.cancel",context).GetAdmission()==ActionAdmissionStatus::Rejected
                &&InteractionControllerAccess::SetBoundaryDisposition(source,context,
                    InteractionInternal::ActionTriggerDisposition::Invalid)
                    ==InteractionInternal::TriggerDispositionDelivery::ContextRejected
                &&!source.GetNavigation("missing")&&source.RemoveAction("interaction.cancel")==false
                &&source.LoadSettings({}).GetIsSucceeded()==false
                &&source.GetActions().empty(),
                "moved-from 控制器公开方法不安全");
            movedController=std::move(movedController);
            check(InteractionControllerAccess::GetRegisteredCount()==before+1
                &&InteractionControllerAccess::GetIsValid(movedController),"控制器自移动破坏登记");
            InteractionController target;
            target=std::move(movedController);
            check(InteractionControllerAccess::GetRegisteredCount()==before+1,"控制器移动赋值登记数错误");
            check(!InteractionControllerAccess::GetIsValid(movedController)
                &&InteractionControllerAccess::GetIsValid(target),"控制器移动赋值状态错误");
        }
        check(InteractionControllerAccess::GetRegisteredCount()==before,"控制器析构未注销");
    }
    {
        const auto before=NavigationAccess::GetRegisteredCount();
        {
            ViewNavigation source;
            check(NavigationAccess::GetRegisteredCount()==before+1,"导航构造未登记");
            ViewNavigation movedNavigation(std::move(source));
            check(NavigationAccess::GetRegisteredCount()==before+1,"导航移动构造登记数错误");
            check(source.SetOptions(NavigationOptions{})==NavigationStatus::Unbound
                &&!source.GetState()
                &&source.ZoomBy(2.0)==NavigationStatus::Unbound
                &&source.PanByPixels(1,1)==NavigationStatus::Unbound
                &&source.RotateBy(1,1,1)==NavigationStatus::Unbound
                &&source.ScrollSlices(1)==NavigationStatus::Unbound
                &&source.SetWindowLevel(1,1)==NavigationStatus::Unbound
                &&source.FitToView()==NavigationStatus::Unbound,
                "moved-from 导航公开方法不安全");
            movedNavigation=std::move(movedNavigation);
            check(NavigationAccess::GetRegisteredCount()==before+1,"导航自移动破坏登记");
            ViewNavigation target;
            target=std::move(movedNavigation);
            check(NavigationAccess::GetRegisteredCount()==before+1,"导航移动赋值登记数错误");
            check(movedNavigation.SetOptions(NavigationOptions{})==NavigationStatus::Unbound
                &&target.SetOptions(NavigationOptions{})==NavigationStatus::Applied,
                "导航移动赋值状态错误");
        }
        check(NavigationAccess::GetRegisteredCount()==before,"导航析构未注销");
    }
    return failures;
}
