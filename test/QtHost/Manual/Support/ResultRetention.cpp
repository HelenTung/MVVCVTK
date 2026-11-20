#include "ResultRetention.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "JsonInput.h"
#include <QByteArray>
#include <QJsonArray>
#include <algorithm>
namespace Manual {
namespace {
std::string GetKeepBinding(DataRevisionRef ref)
{
    return "manual.retained." + GetRefText(ref).toStdString();
}
QString GetScopeText(const DataEntityId& id)
{
    QByteArray bytes;
    for(const auto byte:id.bytes)bytes.append(static_cast<char>(byte));
    return QString::fromLatin1(bytes.toHex());
}
bool GetScopeId(const QString& text,DataEntityId& id)
{
    if(text.size()!=32)return false;
    const auto bytes=QByteArray::fromHex(text.toLatin1());
    if(bytes.size()!=16)return false;
    for(int index=0;index<16;++index)id.bytes[index]=static_cast<std::uint8_t>(bytes[index]);
    return GetDataEntityIdValid(id);
}
QJsonObject GetLifetimeJson(const DataInternal::DataLifetimeState& state)
{
    QJsonArray owned,blockers;
    for(const auto& ref:state.ownedRevisions)owned.append(GetRefText(ref));
    for(const auto& blocker:state.blockers)blockers.append(QJsonObject{
        {"revision",GetRefText(blocker.revision)},{"owner",QString::fromStdString(blocker.owner)}});
    return {{"scope",GetScopeText(state.scopeId)},{"status",static_cast<int>(state.status)},
        {"owned",owned},{"blockers",blockers}};
}
}
bool ResultRetention::AttachHost(const HostFeatureContext& context)
{
    if (m_data || !context.data) return false;
    m_data = context.data;
    m_releasing=std::make_shared<ReleaseQueue>();
    m_observer = m_data->AttachDataChange([queue=m_releasing](const DataChangeSet& change) {
        const std::lock_guard<std::mutex> lock(queue->mutex);
        for (const auto& id : change.retiredScopes)
            if (std::find(queue->scopes.begin(),queue->scopes.end(),id)==queue->scopes.end()) queue->scopes.push_back(id);
    });
    if (!m_observer) { m_data.reset(); return false; }
    return true;
}
bool ResultRetention::DetachHost()
{
    if (m_data && m_observer && !m_data->DetachDataChange(m_observer)) return false;
    m_observer=0; m_releasing.reset(); m_data.reset(); return true;
}
bool ResultRetention::OnHostTick()
{
    if (!m_data) return false;
    const auto data=m_data; const auto queue=m_releasing;
    std::vector<DataEntityId> pending;
    { const std::lock_guard<std::mutex> lock(queue->mutex); pending.swap(queue->scopes); }
    for (auto id=pending.begin(); id!=pending.end();)
        if (data->ReleaseData(*id).outcome==DataReleaseOutcome::Released) id=pending.erase(id); else ++id;
    { const std::lock_guard<std::mutex> lock(queue->mutex);
        for (const auto& id : pending)
            if (std::find(queue->scopes.begin(),queue->scopes.end(),id)==queue->scopes.end()) queue->scopes.push_back(id);
    }
    return true;
}
bool ResultRetention::GetRetained(DataRevisionRef ref) const
{
    if (!m_data) return false;
    const auto binding=m_data->GetDataBinding(m_data->GetDataGraph(),GetKeepBinding(ref));
    return binding && binding->target==ref;
}
DataCommitResult ResultRetention::SetRetained(DataRevisionRef ref, bool retained)
{
    if (!m_data) { DataCommitResult result; result.message="会话不可用"; return result; }
    const auto graph=m_data->GetDataGraph();
    if (!m_data->GetData(graph,ref)) { DataCommitResult result; result.message="所选结果已卸载，请重新选择"; return result; }
    const auto name=GetKeepBinding(ref);
    const auto binding=m_data->GetDataBinding(graph,name);
    DataTransaction transaction;
    transaction.bindings.push_back({name,binding?binding->revision:0,true,
        binding?binding->target:std::optional<DataRevisionRef>{},retained?std::optional<DataRevisionRef>{ref}:std::nullopt});
    return m_data->SetDataCommit(std::move(transaction));
}
DataCommitResult ResultRetention::UnloadResult(DataRevisionRef ref, bool releaseRetained)
{
    if (!m_data) return {};
    const auto graph=m_data->GetDataGraph();
    const auto value=m_data->GetData(graph,ref);
    if (!value || !value->provenance || value->provenance->producerId=="org.mvvcvtk.host"
        || value->lifetimePolicy!=DataLifetimePolicy::ExplicitRetirement
        || !GetDataEntityIdValid(value->lifetimeScope)) {
        DataCommitResult result; result.message="此结果由所属业务管理，请先清除或退出该业务"; return result;
    }
    const auto scope=FeatureInternal::GetLifetimeState(*m_data, value->lifetimeScope);
    DataTransaction transaction;
    transaction.retireScopes.push_back({scope.scopeId,scope.status,scope.ownedRevisions,true});
    // Retire and clear the selected retention binding in the same transaction.
    // A downstream blocker leaves both the revision and its retention intact.
    if(releaseRetained){
        const auto name=GetKeepBinding(ref);
        const auto binding=m_data->GetDataBinding(graph,name);
        if(binding && binding->target==ref)
            transaction.bindings.push_back({name,binding->revision,true,ref,std::nullopt});
    }
    return m_data->SetDataCommit(std::move(transaction));
}
DataCommitResult ResultRetention::RestoreBinding(const std::string& name, DataRevisionRef target)
{
    if(!m_data)return {};
    if (name.empty() || (!GetDataRevisionRefValid(target) && target != DataRevisionRef{})) {
        DataCommitResult result; result.message="恢复绑定参数无效"; return result;
    }
    const auto graph=m_data->GetDataGraph();
    const auto binding=m_data->GetDataBinding(graph,name);
    DataTransaction transaction;
    transaction.bindings.push_back({name,binding?binding->revision:0,true,
        binding?binding->target:std::optional<DataRevisionRef>{},
        GetDataRevisionRefValid(target) ? std::optional<DataRevisionRef>{target} : std::nullopt});
    return m_data->SetDataCommit(std::move(transaction));
}
QJsonObject ResultRetention::GetRevisionLifetime(DataRevisionRef ref) const
{
    if(!m_data)return {{"available",false},{"message","会话不可用"}};
    try {
        const auto graph=m_data->GetDataGraph();
        const auto value=m_data->GetData(graph,ref);
        QJsonObject result{{"available",true},{"exists",bool(value)},{"ref",GetRefText(ref)}};
        if(!value)return result;
        result["lifetimePolicy"]=static_cast<int>(value->lifetimePolicy);
        result["scope"]=GetScopeText(value->lifetimeScope);
        if(!GetDataEntityIdValid(value->lifetimeScope))return result;
        const auto lifetime=FeatureInternal::GetLifetimeState(*m_data, value->lifetimeScope);
        result["lifetime"]=GetLifetimeJson(lifetime);
        const auto owns=[&](const DataRevisionRef& candidate) {
            return std::find(lifetime.ownedRevisions.begin(),lifetime.ownedRevisions.end(),candidate)
                !=lifetime.ownedRevisions.end();
        };
        QJsonArray bindings;
        if(graph.view)for(const auto& binding:graph.view->GetDataBindings())
            if(binding.target && owns(*binding.target))
                bindings.append(QJsonObject{{"name",QString::fromStdString(binding.name)},
                    {"revision",QString::number(static_cast<qulonglong>(binding.revision))},{"target",GetRefText(*binding.target)}});
        result["bindings"]=bindings;
        QJsonArray derived;
        if(graph.view)for(const auto& source:lifetime.ownedRevisions)
            for(const auto& revision:graph.view->GetDerivedData(source))
                if(!owns(revision) && m_data->GetData(graph,revision)){
                    const auto text=GetRefText(revision);
                    if(!derived.contains(text))derived.append(text);
                }
        result["derived"]=derived;
        return result;
    }
    catch(...) {
        return {{"available",false},{"message","诊断查询失败"}};
    }
}
QJsonObject ResultRetention::GetScopeLifetime(const QString& scope) const
{
    if(!m_data)return {{"available",false},{"message","会话不可用"}};
    DataEntityId id;
    if(!GetScopeId(scope,id))return {{"available",false},{"message","作用域标识无效"}};
    try {
        return {{"available",true},{"scope",GetScopeText(id)},
            {"lifetime",GetLifetimeJson(FeatureInternal::GetLifetimeState(*m_data, id))}};
    }
    catch(...) {
        return {{"available",false},{"message","诊断查询失败"}};
    }
}
}
