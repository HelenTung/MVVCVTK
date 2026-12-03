#include "Interaction/InteractionControllerAccess.h"
#include "Interaction/Internal/InteractionRoutingTypes.h"
#include "Interaction/InputBindingMatch.h"
#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace {
InteractionInternal::ActionTriggerDisposition MapPublicTriggerResult(
    const ActionTriggerResult& result) noexcept
{
    using InteractionInternal::ActionTriggerDisposition;
    if (result.admission == ActionAdmissionStatus::Rejected) {
        return ActionTriggerDisposition::Unavailable;
    }
    if (!result.finalStatus) return ActionTriggerDisposition::Accepted;
    switch (*result.finalStatus) {
    case ActionFinalStatus::Completed: return ActionTriggerDisposition::Completed;
    case ActionFinalStatus::Failed: return ActionTriggerDisposition::AcceptedFailed;
    case ActionFinalStatus::Cancelled: return ActionTriggerDisposition::AcceptedCancelled;
    }
    return ActionTriggerDisposition::Unavailable;
}
ActionTriggerResult ToPublicTriggerResult(
    const InteractionInternal::ActionTriggerOutcome& outcome) noexcept
{
    switch (outcome.disposition) {
    case InteractionInternal::ActionTriggerDisposition::Completed:
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            ActionFinalStatus::Completed, outcome.requestId);
    case InteractionInternal::ActionTriggerDisposition::Accepted:
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            std::nullopt, outcome.requestId);
    case InteractionInternal::ActionTriggerDisposition::AcceptedFailed:
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            ActionFinalStatus::Failed, outcome.requestId);
    case InteractionInternal::ActionTriggerDisposition::AcceptedCancelled:
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            ActionFinalStatus::Cancelled, outcome.requestId);
    default:
        return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,
            std::nullopt, outcome.requestId);
    }
}
bool SameScope(const BindingScope& a,const BindingScope& b) {
    return a.viewId==b.viewId&&a.viewClass==b.viewClass&&a.area==b.area;
}
std::string GetInternalBindingMessage(
    const InteractionInternal::BindingUpdateResult& result)
{
    using InteractionInternal::BindingStatus;
    if (result.status == BindingStatus::Applied) return {};
    if (!result.diagnostics.empty()) {
        const auto& diagnostic = result.diagnostics.front();
        if (!diagnostic.conflictingKey.empty()) {
            return "binding conflict: " + diagnostic.conflictingKey;
        }
        if (!diagnostic.bindingKey.empty()) return diagnostic.bindingKey;
    }
    switch (result.status) {
    case BindingStatus::Invalid: return "invalid binding";
    case BindingStatus::Conflict: return "binding conflict";
    case BindingStatus::Unsupported: return "unsupported binding";
    case BindingStatus::Busy: return "binding update busy";
    case BindingStatus::Failed: return "binding update failed";
    case BindingStatus::Applied: return {};
    }
    return {};
}
BindingUpdateResult ToPublicBindingResult(
    const InteractionInternal::BindingUpdateResult& result)
{
    return BindingUpdateResult{
        result.status == InteractionInternal::BindingStatus::Applied,
        GetInternalBindingMessage(result) };
}
bool Applies(const BindingScope& scope,const BindingScope& view) {
    return scope.area==view.area&&(scope.viewId.empty()||scope.viewId==view.viewId)
        &&(scope.viewClass==InteractionViewClass::Any||scope.viewClass==view.viewClass);
}
int Rank(const BindingScope& s) { return !s.viewId.empty()?3:s.viewClass!=InteractionViewClass::Any?2:1; }
bool IsSlice(VizMode m) { return m==VizMode::SliceTop_down||m==VizMode::SliceFront_back||m==VizMode::SliceLeft_right; }
}
// 文件内实现核心：内部 Access 头经指针注册表取得它，公开头不暴露友元。
class InteractionControllerCore {
public:
    struct Entry final {
        InteractionActionInfo info;
        std::vector<std::string> views;
        std::function<ActionTriggerResult(const ActionContext&)> execute;
        bool isApplication=false;
    };
    struct Cache final { BindingScope scope; std::vector<EffectiveBinding> values; };
    mutable std::vector<Cache> cache;
    const std::thread::id owner=std::this_thread::get_id();
    bool isValid=true;
    bool isTriggering=false;
    bool isApplying=false;
    bool isImporting=false;
    const ActionContext* m_activeContext=nullptr;
    std::optional<InteractionInternal::ActionTriggerDisposition> m_boundaryDisposition;
    bool m_currentTriggerFailed=false;
    std::function<void()> onBindingsChanged;
    std::function<ActionTriggerResult(std::string_view,const ActionContext&)> fallback;
    std::function<ActionTriggerResult(const ActionContext&)> cancelCapture;
    std::vector<InteractionView> views;
    std::vector<std::shared_ptr<Entry>> actions;
    std::vector<BindingChange> changes;
    std::map<std::string,std::string> owners;
    struct KeyOwner final {std::string viewId;bool isHandled=false;};
    std::map<std::uint32_t,KeyOwner> pressedKeys;
    std::function<std::shared_ptr<ViewNavigation>(const std::string&)> getNavigation;
    std::function<NavigationStatus(const std::string&,std::shared_ptr<ViewNavigation>)> setNavigation;
    bool Valid() const { return isValid&&owner==std::this_thread::get_id(); }
    struct CallScope final {
        InteractionControllerCore& impl;
        const ActionContext& context;
        // cancel/fallback/execute 三条回调路径共用本守卫：isTriggering 覆盖整个
        // 回调期，回调内同步重入 TriggerDetailed 必须在 Busy 早退，不得建立第二个
        // CallScope 清掉外层的 activeContext/marker/slot；正常与异常退出同样复位。
        CallScope(InteractionControllerCore& value,const ActionContext& current)
            : impl(value),context(current)
        {
            impl.isTriggering=true;
            impl.m_activeContext=&context;
            impl.m_boundaryDisposition.reset();
            impl.m_currentTriggerFailed=false;
        }
        ~CallScope()
        {
            impl.isTriggering=false;
            impl.m_activeContext=nullptr;
            impl.m_boundaryDisposition.reset();
            impl.m_currentTriggerFailed=false;
        }
        InteractionInternal::ActionTriggerOutcome Finish(
            const ActionTriggerResult& result) const noexcept
        {
            InteractionInternal::ActionTriggerOutcome outcome;
            outcome.requestId=result.requestId;
            if(impl.m_currentTriggerFailed) {
                outcome.disposition=InteractionInternal::ActionTriggerDisposition::Failed;
            } else if(impl.m_boundaryDisposition) {
                outcome.disposition=*impl.m_boundaryDisposition;
            } else {
                outcome.disposition=MapPublicTriggerResult(result);
            }
            return outcome;
        }
    };
    InteractionInternal::ActionTriggerOutcome TriggerDetailed(
        std::string_view id,const ActionContext& context);
    InteractionInternal::TriggerDispositionDelivery SetBoundaryDisposition(
        const ActionContext& context,
        InteractionInternal::ActionTriggerDisposition disposition) noexcept;
    bool MarkTriggerFailed(const ActionContext& context) noexcept;
    void NotifyBindingsChanged() {
        if(!onBindingsChanged)return;
        struct Guard {bool& flag;bool previous;~Guard(){flag=previous;}} guard{isApplying,isApplying};
        isApplying=true;onBindingsChanged();
    }
    bool ValidKeys(const InteractionActionInfo& info) const {
        std::set<std::string> keys;
        for(const auto& b:info.bindings) {
            if(b.bindingKey.empty()||!keys.insert(b.bindingKey).second||!InputBindingMatch::Valid(b.defaultBinding))return false;
            for(const auto& e:actions)for(const auto& existing:e->info.bindings)if(existing.bindingKey==b.bindingKey)return false;
        }
        return true;
    }
    BindingScope Scope(const std::string& id,InputArea area=InputArea::View) const {
        BindingScope scope;scope.viewId=id;scope.area=area;
        const auto found=std::find_if(views.begin(),views.end(),[&](const auto& v){return v.id==id;});
        if(found!=views.end()) scope.viewClass=found->viewClass;
        return scope;
    }
    EffectiveBinding Resolve(const std::shared_ptr<Entry>& e,const InteractionActionBinding& b,
        const BindingScope& scope,const std::vector<BindingChange>& source) const {
        EffectiveBinding value{b.bindingKey,e->info.actionId,e->info.ownerId,b.defaultBinding,
            BindingOrigin::Default,b.isEnabledByDefault,true,false};
        if(!Applies(b.scope,scope)||(!e->views.empty()&&std::find(e->views.begin(),e->views.end(),scope.viewId)==e->views.end())) value.isAvailable=false;
        value.viewId=scope.viewId;
        int rank=0;
        for(const auto& c:source) if(c.bindingKey==b.bindingKey&&Applies(c.scope,scope)&&Rank(c.scope)>rank) {
            rank=Rank(c.scope);value.origin=rank==3?BindingOrigin::View:rank==2?BindingOrigin::ViewClass:BindingOrigin::Session;
            value.isEnabled=c.choice==InputBindingOverride::Replace;
            if(value.isEnabled) value.binding=c.binding;
        }
        if(value.isEnabled&&!b.supportedTriggers.empty()&&std::find(b.supportedTriggers.begin(),b.supportedTriggers.end(),value.binding.trigger)==b.supportedTriggers.end()) {
            value.isEnabled=false;
        }
        return value;
    }
    std::vector<EffectiveBinding> Bindings(const BindingScope& scope,const std::vector<BindingChange>& source) const {
        std::vector<EffectiveBinding> out;
        std::vector<std::string> scenes;
        for(const auto& e:actions) for(const auto& b:e->info.bindings) {
            auto value=Resolve(e,b,scope,source);
            if(!value.isAvailable) continue;
            out.push_back(std::move(value));scenes.push_back(b.scene);
        }
        for(std::size_t i=0;i<out.size();++i) for(std::size_t j=i+1;j<out.size();++j) {
            if(out[i].isEnabled&&out[j].isEnabled&&scenes[i]==scenes[j]
                &&out[i].actionId!=out[j].actionId&&InputBindingMatch::Overlaps(out[i].binding,out[j].binding)) {
                out[i].hasConflict=true;out[j].hasConflict=true;
            }
        }
        for(const auto& c:source) if(Applies(c.scope,scope)&&std::none_of(out.begin(),out.end(),[&](const auto& b){return b.bindingKey==c.bindingKey;}))
            out.push_back({c.bindingKey,{},{},c.binding,Rank(c.scope)==3?BindingOrigin::View:Rank(c.scope)==2?BindingOrigin::ViewClass:BindingOrigin::Session,c.choice==InputBindingOverride::Replace,false,false});
        return out;
    }
    const std::vector<EffectiveBinding>& CurrentBindings(const BindingScope& scope) const {
        for(const auto& entry:cache)if(SameScope(entry.scope,scope))return entry.values;
        cache.push_back({scope,Bindings(scope,changes)});return cache.back().values;
    }
    InteractionInternal::BindingUpdateResult Check(
        const std::vector<BindingChange>& candidate) const {
        using InteractionInternal::BindingStatus;
        InteractionInternal::BindingUpdateResult result{BindingStatus::Applied,{}};
        for(const auto& c:candidate) {
            if(c.bindingKey.empty()||c.choice>InputBindingOverride::Disable||c.scope.area>InputArea::Application
                ||c.scope.viewClass>InteractionViewClass::ThreeD
                ||(c.choice==InputBindingOverride::Replace&&!InputBindingMatch::Valid(c.binding))) {
                result.status=BindingStatus::Invalid;result.diagnostics.push_back({c.bindingKey,{},{},result.status});continue;
            }
            for(const auto& e:actions) for(const auto& b:e->info.bindings) if(b.bindingKey==c.bindingKey
                &&c.choice==InputBindingOverride::Replace&&!b.supportedTriggers.empty()
                &&std::find(b.supportedTriggers.begin(),b.supportedTriggers.end(),c.binding.trigger)==b.supportedTriggers.end()) {
                result.status=BindingStatus::Unsupported;result.diagnostics.push_back({c.bindingKey,{},{},result.status});
            }
        }
        if(result.status!=BindingStatus::Applied) return result;
        auto testViews=views;
        if(testViews.empty()) testViews={{"",InteractionViewClass::Slice},{"",InteractionViewClass::ThreeD}};
        for(const auto& v:testViews) for(const auto area:{InputArea::View,InputArea::Text,InputArea::Modal,InputArea::Application}) {
            auto scope=Scope(v.id,area);scope.viewClass=v.viewClass;const auto values=Bindings(scope,candidate);
            for(const auto& b:values) if(b.hasConflict) {
                result.status=BindingStatus::Conflict;
                result.diagnostics.push_back({b.bindingKey,{},v.id,result.status});
            }
        }
        return result;
    }
    InteractionInternal::BindingUpdateResult ApplyBindingsDetailed(
        const BindingPatch& patch);
    InteractionInternal::BindingUpdateResult ImportBindingsDetailed(
        const IInputBindings& source,const BindingScope& scope);
    InteractionInternal::BindingUpdateResult LoadSettingsDetailed(
        const InteractionSettings& settings);
};

class InteractionController::Impl final : public InteractionControllerCore {};

namespace {

// 函数内 static 单例避免跨 TU 静态析构顺序问题；移动在单锁内完成切换。
struct ControllerAccessRegistry final {
    std::mutex mutex;
    std::map<const InteractionController*, InteractionControllerCore*> entries;
};

ControllerAccessRegistry& GetControllerAccessRegistry() noexcept
{
    static ControllerAccessRegistry registry;
    return registry;
}

void RegisterControllerCore(
    const InteractionController* owner, InteractionControllerCore* core) noexcept
{
    if (!owner || !core) return;
    try {
        auto& registry = GetControllerAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        registry.entries.insert_or_assign(owner, core);
    }
    catch (...) {}
}

// 单锁切换：remove（移动赋值旧 this）→ from（moved-from owner）→ to。
void MoveControllerCore(
    const InteractionController* from, const InteractionController* to,
    InteractionControllerCore* core,
    const InteractionController* remove) noexcept
{
    try {
        auto& registry = GetControllerAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        if (remove) registry.entries.erase(remove);
        if (from) registry.entries.erase(from);
        if (to && core) registry.entries.insert_or_assign(to, core);
    }
    catch (...) {}
}

void UnregisterControllerCore(const InteractionController* owner) noexcept
{
    if (!owner) return;
    try {
        auto& registry = GetControllerAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        registry.entries.erase(owner);
    }
    catch (...) {}
}

InteractionControllerCore* FindControllerCore(
    const InteractionController& owner) noexcept
{
    try {
        auto& registry = GetControllerAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        const auto found = registry.entries.find(&owner);
        return found == registry.entries.end() ? nullptr : found->second;
    }
    catch (...) {
        return nullptr;
    }
}

std::size_t GetControllerAccessCount() noexcept
{
    try {
        auto& registry = GetControllerAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        return registry.entries.size();
    }
    catch (...) {
        return 0;
    }
}

} // namespace

InteractionInternal::BindingUpdateResult
InteractionControllerCore::ApplyBindingsDetailed(const BindingPatch& patch)
{
    using InteractionInternal::BindingStatus;
    if(!Valid()) return {BindingStatus::Failed,{}};
    if(isTriggering||isApplying||isImporting) return {BindingStatus::Busy,{}};
    struct Guard {bool& flag;Guard(bool& v):flag(v){flag=true;}~Guard(){flag=false;}} guard(isApplying);
    auto candidate=changes;
    for(const auto& c:patch.changes) {
        if(c.bindingKey.empty()||c.choice>InputBindingOverride::Disable
            ||c.scope.area>InputArea::Application||c.scope.viewClass>InteractionViewClass::ThreeD)
            return {BindingStatus::Invalid,{{c.bindingKey,{},{},BindingStatus::Invalid}}};
        candidate.erase(std::remove_if(candidate.begin(),candidate.end(),[&](const auto& p){return p.bindingKey==c.bindingKey&&SameScope(p.scope,c.scope);}),candidate.end());
        if(c.choice!=InputBindingOverride::UseDefault) candidate.push_back(c);
    }
    auto result=Check(candidate);
    if(result.status==BindingStatus::Applied) {
        changes=std::move(candidate);cache.clear();
        if(onBindingsChanged)onBindingsChanged();
    }
    return result;
}
InteractionInternal::BindingUpdateResult
InteractionControllerCore::ImportBindingsDetailed(
    const IInputBindings& source,const BindingScope& scope)
{
    using InteractionInternal::BindingStatus;
    if(!Valid()||isImporting||isApplying||isTriggering)return {BindingStatus::Busy,{}};
    BindingPatch patch;
    {
        struct Guard {bool& flag;Guard(bool& v):flag(v){flag=true;}~Guard(){flag=false;}} guard(isImporting);
        // GetOverride 是外部同步回调，可能调用 Stop 清空 actions；先取 bindingKey
        // 值快照再逐项读取，避免迭代活跃容器时出现悬垂引用/迭代器。
        std::vector<std::string> bindingKeys;
        for(const auto& a:actions)for(const auto& b:a->info.bindings) bindingKeys.push_back(b.bindingKey);
        for(const auto& bindingKey:bindingKeys) {
            InputBinding value;
            const auto choice=source.GetOverride(bindingKey,value);
            // 回调可能已停止本控制器；停止后不再继续调用外部回调，也不提交候选。
            if(!Valid()) return {BindingStatus::Failed,{}};
            patch.changes.push_back({bindingKey,choice,value,scope});
        }
    }
    return ApplyBindingsDetailed(patch);
}
InteractionInternal::BindingUpdateResult
InteractionControllerCore::LoadSettingsDetailed(const InteractionSettings& settings)
{
    using InteractionInternal::BindingStatus;
    if(!Valid()||isTriggering||isApplying||isImporting) return {BindingStatus::Failed,{}};
    struct Guard {bool& flag;Guard(bool& v):flag(v){flag=true;}~Guard(){flag=false;}} guard(isApplying);
    auto result=Check(settings.bindings);if(result.status!=BindingStatus::Applied) return result;
    std::vector<std::pair<std::shared_ptr<ViewNavigation>,NavigationOptions>> previous;
    for(const auto& entry:settings.navigation) {
        ViewNavigation check;if(check.SetOptions(entry.options)!=NavigationStatus::Applied) return {BindingStatus::Invalid,{}};
        const auto found=std::find_if(views.begin(),views.end(),[&](const auto& v){return v.id==entry.viewId;});
        if(found==views.end()||!getNavigation) return {BindingStatus::Invalid,{}};
        const auto n=getNavigation(entry.viewId);if(!n) return {BindingStatus::Invalid,{}};
        previous.emplace_back(n,n->GetOptions());
    }
    for(std::size_t i=0;i<previous.size();++i) if(previous[i].first->SetOptions(settings.navigation[i].options)!=NavigationStatus::Applied) {
        for(std::size_t j=0;j<i;++j) (void)previous[j].first->SetOptions(previous[j].second);
        return {BindingStatus::Busy,{}};
    }
    changes=settings.bindings;cache.clear();if(onBindingsChanged)onBindingsChanged();return result;
}
InteractionInternal::ActionTriggerOutcome InteractionControllerCore::TriggerDetailed(
    const std::string_view id,const ActionContext& context)
{
    using InteractionInternal::ActionTriggerDisposition;
    InteractionInternal::ActionTriggerOutcome outcome;
    if(!Valid()) return outcome;
    if(context.viewId.empty()
        && (id.substr(0,11)=="navigation."||id.substr(0,12)=="interaction.")) {
        outcome.disposition=ActionTriggerDisposition::Invalid;
        return outcome;
    }
    if(!context.viewId.empty()
        && std::none_of(views.begin(),views.end(),[&](const auto& v){return v.id==context.viewId;})) {
        outcome.disposition=ActionTriggerDisposition::Invalid;
        return outcome;
    }
    if(isTriggering||isApplying||isImporting) {
        outcome.disposition=ActionTriggerDisposition::Busy;
        return outcome;
    }
    if(id=="interaction.cancel"&&cancelCapture) {
        const auto cancel=cancelCapture;
        try {
            CallScope scope(*this,context);
            outcome=scope.Finish(cancel(context));
        }
        catch(...) {
            outcome=InteractionInternal::ActionTriggerOutcome{};
            outcome.disposition=ActionTriggerDisposition::Failed;
            return outcome;
        }
        if(outcome.disposition!=ActionTriggerDisposition::Unavailable||!Valid()) {
            return outcome;
        }
    }
    const auto ownerIt=owners.find(context.viewId);
    const std::string owner=ownerIt==owners.end()?std::string{}:ownerIt->second;
    const bool isGeneric=id.substr(0,12)=="interaction.";
    std::shared_ptr<Entry> selected;
    for(const auto& e:actions) if(e->info.actionId==id&&e->execute&&e->info.isTriggerable
        &&(!isGeneric||e->info.ownerId==owner)
        &&(!e->info.isCurrentToolCommand||e->info.ownerId==owner)
        &&(e->views.empty()||std::find(e->views.begin(),e->views.end(),context.viewId)!=e->views.end())) {
        if(selected) {
            outcome.disposition=ActionTriggerDisposition::Invalid;
            return outcome;
        }
        selected=e;
    }
    if(!selected) {
        if(isGeneric&&fallback) {
            // Stop 会清空成员 fallback；本地副本让正在执行的有状态闭包及其捕获
            // 资源存活到本次调用返回。
            const auto fb=fallback;
            try {
                CallScope scope(*this,context);
                outcome=scope.Finish(fb(id,context));
            }
            catch(...) {
                outcome=InteractionInternal::ActionTriggerOutcome{};
                outcome.disposition=ActionTriggerDisposition::Failed;
            }
        }
        return outcome;
    }
    try {
        CallScope scope(*this,context);
        outcome=scope.Finish(selected->execute(context));
    }
    catch(...) {
        outcome=InteractionInternal::ActionTriggerOutcome{};
        outcome.disposition=ActionTriggerDisposition::Failed;
        return outcome;
    }
    return outcome;
}
InteractionInternal::TriggerDispositionDelivery
InteractionControllerCore::SetBoundaryDisposition(
    const ActionContext& context,
    const InteractionInternal::ActionTriggerDisposition disposition) noexcept
{
    if(!Valid()) return InteractionInternal::TriggerDispositionDelivery::ContextRejected;
    if(m_activeContext!=&context) return InteractionInternal::TriggerDispositionDelivery::ContextRejected;
    m_boundaryDisposition=disposition;
    return InteractionInternal::TriggerDispositionDelivery::Delivered;
}
bool InteractionControllerCore::MarkTriggerFailed(
    const ActionContext& context) noexcept
{
    if(m_activeContext!=&context) return false;
    m_currentTriggerFailed=true;
    return true;
}
InteractionController::InteractionController():m_impl(std::make_unique<Impl>()) {
    RegisterControllerCore(this, m_impl.get());
    const std::pair<const char*,InputBinding> commands[]{
        {"interaction.confirm",{InputTriggerKind::KeyPress,InputMouseButton::None,0,7,13}},
        {"interaction.cancel",{InputTriggerKind::KeyPress,InputMouseButton::None,0,7,27}},
        {"interaction.undo",{InputTriggerKind::KeyPress,InputMouseButton::None,2,5,'Z'}},
        {"interaction.redo",{InputTriggerKind::KeyPress,InputMouseButton::None,2,5,'Y'}}};
    for(const auto& c:commands) {
        InteractionActionInfo info;info.actionId=c.first;info.ownerId="interaction";info.isTriggerable=true;
        info.bindings.push_back({std::string(c.first)+".key",c.second,true,{},"editing",{InputTriggerKind::KeyPress}});
        m_impl->actions.push_back(std::make_shared<Impl::Entry>(Impl::Entry{std::move(info),{},{},false}));
    }
}
InteractionController::~InteractionController() {
    UnregisterControllerCore(this);
}
InteractionController::InteractionController(
    InteractionController&& other) noexcept
    : m_impl(std::move(other.m_impl))
{
    MoveControllerCore(&other, this, m_impl.get(), nullptr);
}
InteractionController& InteractionController::operator=(
    InteractionController&& other) noexcept
{
    if (this == &other) return *this;
    m_impl = std::move(other.m_impl);
    // 同一把锁内清旧 this、清 moved-from，并登记新映射，消除短暂空窗。
    MoveControllerCore(&other, this, m_impl.get(), this);
    return *this;
}
BindingUpdateResult InteractionController::ApplyBindings(const BindingPatch& patch) {
    if(!m_impl) return {};
    return ToPublicBindingResult(m_impl->ApplyBindingsDetailed(patch));
}
BindingUpdateResult InteractionController::ImportBindings(const IInputBindings& source,const BindingScope& scope) {
    if(!m_impl) return {};
    return ToPublicBindingResult(m_impl->ImportBindingsDetailed(source,scope));
}
std::vector<EffectiveBinding> InteractionController::GetBindings(const BindingScope& scope) const {
    if(!m_impl) return {};
    if(!m_impl->Valid()) return {};
    if(!scope.viewId.empty()||scope.viewClass!=InteractionViewClass::Any)return m_impl->Bindings(scope.viewId.empty()?scope:m_impl->Scope(scope.viewId,scope.area),m_impl->changes);
    std::vector<EffectiveBinding> out;
    for(const auto viewClass:{InteractionViewClass::Any,InteractionViewClass::Slice,InteractionViewClass::ThreeD}) {
        auto query=scope;query.viewClass=viewClass;
        for(auto value:m_impl->Bindings(query,m_impl->changes))if(std::none_of(out.begin(),out.end(),[&](const auto& b){return b.bindingKey==value.bindingKey;}))out.push_back(std::move(value));
    }
    return out;
}
std::vector<InteractionActionInfo> InteractionController::GetActions() const {
    if(!m_impl) return {};
    std::vector<InteractionActionInfo> out;if(!m_impl->Valid()) return out;
    for(const auto& e:m_impl->actions) out.push_back(e->info);return out;
}
std::shared_ptr<ViewNavigation> InteractionController::GetNavigation(const std::string& id) {
    if(!m_impl) return {};
    if(id.empty()||std::none_of(m_impl->views.begin(),m_impl->views.end(),[&](const auto& v){return v.id==id;}))return {};
    return m_impl->Valid()&&m_impl->getNavigation?m_impl->getNavigation(id):nullptr;
}
NavigationStatus InteractionController::SetNavigation(const std::string& id,std::shared_ptr<ViewNavigation> n) {
    if(!m_impl) return NavigationStatus::Unbound;
    if(id.empty()||std::none_of(m_impl->views.begin(),m_impl->views.end(),[&](const auto& v){return v.id==id;}))return NavigationStatus::Invalid;
    return m_impl->Valid()&&m_impl->setNavigation?m_impl->setNavigation(id,std::move(n)):NavigationStatus::Unbound;
}
ActionTriggerResult InteractionController::Trigger(std::string_view id,const ActionContext& context) {
    if(!m_impl) return {};
    return ToPublicTriggerResult(m_impl->TriggerDetailed(id,context));
}
bool InteractionController::RegisterAction(ApplicationAction a) {
    if(!m_impl) return false;
    if(!m_impl->Valid()||m_impl->isTriggering||m_impl->isApplying||m_impl->isImporting||!a.execute||a.info.actionId.empty()||a.info.ownerId.empty()) return false;
    if(std::any_of(m_impl->actions.begin(),m_impl->actions.end(),[&](const auto& e){return e->info.actionId==a.info.actionId&&e->info.ownerId==a.info.ownerId;})) return false;
    if(!m_impl->ValidKeys(a.info))return false;
    a.info.isTriggerable=true;
    for(auto& b:a.info.bindings) {
        if(b.bindingKey.empty()||!InputBindingMatch::Valid(b.defaultBinding)||b.defaultBinding.trigger==InputTriggerKind::Drag||b.defaultBinding.trigger==InputTriggerKind::Modifiers)return false;
        b.supportedTriggers={InputTriggerKind::KeyPress,InputTriggerKind::PointerPress,InputTriggerKind::WheelForward,InputTriggerKind::WheelBackward};
    }
    m_impl->actions.push_back(std::make_shared<Impl::Entry>(Impl::Entry{std::move(a.info),{},std::move(a.execute),true}));m_impl->cache.clear();m_impl->NotifyBindingsChanged();return true;
}
bool InteractionController::RemoveAction(std::string_view id) {
    if(!m_impl) return false;
    if(!m_impl->Valid()||m_impl->isTriggering||m_impl->isApplying||m_impl->isImporting) return false;
    m_impl->actions.erase(std::remove_if(m_impl->actions.begin(),m_impl->actions.end(),[&](const auto& e){return e->isApplication&&e->info.actionId==id;}),m_impl->actions.end());m_impl->cache.clear();m_impl->NotifyBindingsChanged();return true;
}
InteractionSettings InteractionController::GetSettings() const {
    if(!m_impl) return {};
    InteractionSettings out;if(!m_impl->Valid()) return out;out.bindings=m_impl->changes;
    if(m_impl->getNavigation) for(const auto& v:m_impl->views) if(const auto n=m_impl->getNavigation(v.id)) out.navigation.push_back({v.id,n->GetOptions()});
    return out;
}
BindingUpdateResult InteractionController::LoadSettings(const InteractionSettings& settings) {
    if(!m_impl) return {};
    return ToPublicBindingResult(m_impl->LoadSettingsDetailed(settings));
}
void InteractionControllerAccess::Start(InteractionController& c,std::vector<InteractionView> views,
    std::function<std::shared_ptr<ViewNavigation>(const std::string&)> get,
    std::function<NavigationStatus(const std::string&,std::shared_ptr<ViewNavigation>)> set) {
    auto* core=FindControllerCore(c);if(!core)return;
    core->cache.clear();core->isValid=true;core->views=std::move(views);core->getNavigation=std::move(get);core->setNavigation=std::move(set);
}
bool InteractionControllerAccess::PrepareKeyEvent(InteractionController& c,InteractionEvent& event) {
    auto* core=FindControllerCore(c);if(!core||!core->Valid())return false;
    const auto key=InputBindingMatch::GetKey(event);if(!key)return false;
    if(event.eventKind==InteractionEventKind::KeyPress) {
        if(!core->pressedKeys.emplace(key,InteractionControllerCore::KeyOwner{event.viewId,false}).second)event.isAutoRepeat=true;
    } else if(event.eventKind==InteractionEventKind::KeyRelease) {
        const auto found=core->pressedKeys.find(key);if(found==core->pressedKeys.end())return false;
        const bool handled=found->second.isHandled;core->pressedKeys.erase(found);return handled;
    }
    if(event.eventKind==InteractionEventKind::TextInput) {
        const auto found=core->pressedKeys.find(key);return found!=core->pressedKeys.end()&&found->second.isHandled;
    }
    return false;
}
void InteractionControllerAccess::SetKeyHandled(InteractionController& c,const InteractionEvent& event,bool handled) {
    auto* core=FindControllerCore(c);if(!core)return;
    if(event.eventKind!=InteractionEventKind::KeyPress)return;
    const auto found=core->pressedKeys.find(InputBindingMatch::GetKey(event));
    if(found!=core->pressedKeys.end())found->second.isHandled=found->second.isHandled||handled;
}
void InteractionControllerAccess::ClearKeys(InteractionController& c,const std::string& viewId) {
    auto* core=FindControllerCore(c);if(!core)return;
    for(auto it=core->pressedKeys.begin();it!=core->pressedKeys.end();)if(it->second.viewId==viewId)it=core->pressedKeys.erase(it);else ++it;
}
void InteractionControllerAccess::SetFallbackAction(InteractionController& c,std::function<ActionTriggerResult(std::string_view,const ActionContext&)> callback){auto* core=FindControllerCore(c);if(core)core->fallback=std::move(callback);}
void InteractionControllerAccess::SetCaptureCancel(InteractionController& c,std::function<ActionTriggerResult(const ActionContext&)> callback){auto* core=FindControllerCore(c);if(core)core->cancelCapture=std::move(callback);}
void InteractionControllerAccess::SetBindingsChanged(InteractionController& c,std::function<void()> callback){auto* core=FindControllerCore(c);if(core)core->onBindingsChanged=std::move(callback);}
bool InteractionControllerAccess::GetIsValid(const InteractionController& c){auto* core=FindControllerCore(c);return core&&core->Valid();}
void InteractionControllerAccess::Stop(InteractionController& c) {
    auto* core=FindControllerCore(c);if(!core)return;
    core->cache.clear();core->isValid=false;core->fallback={};core->cancelCapture={};core->onBindingsChanged={};core->getNavigation={};core->setNavigation={};core->actions.clear();core->owners.clear();core->pressedKeys.clear();
}
bool InteractionControllerAccess::Register(InteractionController& c,InteractionActionInfo info,std::vector<std::string> ids,
    std::function<ActionTriggerResult(const ActionContext&)> execute) {
    auto* core=FindControllerCore(c);if(!core)return false;
    if(!core->Valid()||info.actionId.empty()||info.ownerId.empty()) return false;
    for(const auto& e:core->actions) if(e->info.actionId==info.actionId&&e->info.ownerId==info.ownerId) return false;
    if(!core->ValidKeys(info))return false;
    core->actions.push_back(std::make_shared<InteractionControllerCore::Entry>(InteractionControllerCore::Entry{std::move(info),std::move(ids),std::move(execute),false}));core->cache.clear();return true;
}
void InteractionControllerAccess::RemoveOwner(InteractionController& c,std::string_view id) {
    auto* core=FindControllerCore(c);if(!core)return;
    core->actions.erase(std::remove_if(core->actions.begin(),core->actions.end(),[&](const auto& e){return e->info.ownerId==id;}),core->actions.end());
    core->cache.clear();for(auto& p:core->owners) if(p.second==id) p.second.clear();
}
void InteractionControllerAccess::NotifyBindingsChanged(InteractionController& c){auto* core=FindControllerCore(c);if(core&&core->Valid()&&core->onBindingsChanged)core->onBindingsChanged();}
void InteractionControllerAccess::SetViewClass(InteractionController& c,const std::string& id,InteractionViewClass kind) {
    auto* core=FindControllerCore(c);if(!core||!core->Valid())return;
    for(auto& view:core->views)if(view.id==id&&view.viewClass!=kind){view.viewClass=kind;core->cache.clear();NotifyBindingsChanged(c);return;}
}
bool InteractionControllerAccess::SetOwner(InteractionController& c,const std::string& view,std::string owner) {
    auto* core=FindControllerCore(c);if(!core)return false;
    if(!core->Valid()||std::none_of(core->views.begin(),core->views.end(),[&](const auto& v){return v.id==view;})) return false;
    core->owners[view]=std::move(owner);return true;
}
std::string InteractionControllerAccess::GetOwner(const InteractionController& c,const std::string& view) {
    auto* core=FindControllerCore(c);if(!core)return {};
    const auto found=core->owners.find(view);return found==core->owners.end()?std::string{}:found->second;
}
InteractionInternal::ActionTriggerOutcome InteractionControllerAccess::TriggerDetailed(
    InteractionController& c,std::string_view id,const ActionContext& context)
{
    auto* core=FindControllerCore(c);if(!core)return {};
    return core->TriggerDetailed(id,context);
}
InteractionInternal::BindingUpdateResult InteractionControllerAccess::ApplyBindingsDetailed(
    InteractionController& c,const BindingPatch& patch)
{
    auto* core=FindControllerCore(c);if(!core)return {InteractionInternal::BindingStatus::Failed,{}};
    return core->ApplyBindingsDetailed(patch);
}
InteractionInternal::BindingUpdateResult InteractionControllerAccess::ImportBindingsDetailed(
    InteractionController& c,const IInputBindings& source,const BindingScope& scope)
{
    auto* core=FindControllerCore(c);if(!core)return {InteractionInternal::BindingStatus::Failed,{}};
    return core->ImportBindingsDetailed(source,scope);
}
InteractionInternal::BindingUpdateResult InteractionControllerAccess::LoadSettingsDetailed(
    InteractionController& c,const InteractionSettings& settings)
{
    auto* core=FindControllerCore(c);if(!core)return {InteractionInternal::BindingStatus::Failed,{}};
    return core->LoadSettingsDetailed(settings);
}
InteractionInternal::TriggerDispositionDelivery
InteractionControllerAccess::SetBoundaryDisposition(
    InteractionController& c,const ActionContext& context,
    const InteractionInternal::ActionTriggerDisposition disposition)
{
    auto* core=FindControllerCore(c);if(!core)return InteractionInternal::TriggerDispositionDelivery::ContextRejected;
    return core->SetBoundaryDisposition(context,disposition);
}
bool InteractionControllerAccess::MarkTriggerFailed(
    InteractionController& c,const ActionContext& context)
{
    auto* core=FindControllerCore(c);if(!core)return false;
    return core->MarkTriggerFailed(context);
}
bool InteractionControllerAccess::Matches(const InteractionController& c,std::string_view key,const InteractionEvent& event) {
    auto* core=FindControllerCore(c);if(!core||!core->Valid()) return false;
    auto scope=core->Scope(event.viewId,event.area);
    if(scope.viewClass==InteractionViewClass::Any) scope.viewClass=IsSlice(event.vizMode)?InteractionViewClass::Slice:InteractionViewClass::ThreeD;
    const auto& values=core->CurrentBindings(scope);
    const auto owner=GetOwner(c,event.viewId);
    for(const auto& e:core->actions) for(const auto& b:e->info.bindings) if(b.bindingKey==key) {
        if(e->info.isCurrentToolCommand&&e->info.ownerId!=owner) return false;
        if(!b.scene.empty()&&b.scene!="editing"&&b.scene!="navigation"&&b.scene!="modelTransform"&&b.scene!="plane"&&b.scene.substr(0,7)!="target:"&&b.scene.substr(0,7)!="widget:"&&b.scene!=owner) return false;
        if(b.scene=="modelTransform"&&event.toolMode!=ToolMode::ModelTransform) return false;
        if(b.scene=="navigation"&&event.toolMode==ToolMode::ModelTransform) return false;
        for(const auto& v:values) if(v.bindingKey==key) return v.isAvailable&&v.isEnabled&&!v.hasConflict&&InputBindingMatch::Matches(v.binding,event);
    }
    return false;
}
std::vector<std::string> InteractionControllerAccess::GetMatchedActions(const InteractionController& c,const InteractionEvent& e) {
    std::vector<std::string> out;
    auto* core=FindControllerCore(c);if(!core)return out;
    for(const auto& a:core->actions) for(const auto& b:a->info.bindings) if(Matches(c,b.bindingKey,e)
        &&std::find(out.begin(),out.end(),a->info.actionId)==out.end()) out.push_back(a->info.actionId);
    return out;
}
bool InteractionControllerAccess::GetCancelMatched(const InteractionController& c,const InteractionEvent& e) {
    const auto actions=GetMatchedActions(c,e);return std::find(actions.begin(),actions.end(),"interaction.cancel")!=actions.end();
}
std::size_t InteractionControllerAccess::GetRegisteredCount() noexcept {
    return GetControllerAccessCount();
}
