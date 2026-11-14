#pragma once

#include "Data/DataGraphTypes.h"
#include "Data/Internal/DataTransactionResources.h"

#include <map>
#include <memory>

// Host 私有组合根；公开 Feature 只取得 TrustedDataPort，不取得 Store identity。
class DataGraphStore final {
public:
    DataGraphStore();
    ~DataGraphStore();

    DataGraphStore(const DataGraphStore&) = delete;
    DataGraphStore& operator=(const DataGraphStore&) = delete;
    DataGraphStore(DataGraphStore&&) = delete;
    DataGraphStore& operator=(DataGraphStore&&) = delete;

    DataGraphSnapshot GetDataGraph() const;
    DataSnapshot GetData(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const;
    DataQueryResult GetDataQuery(
        const DataGraphSnapshot& graph,
        const DataQuery& query) const;
    std::optional<DataBinding> GetDataBinding(
        const DataGraphSnapshot& graph,
        std::string_view name) const;
    ProjectDataSnapshot GetProjectData() const;

    // B3 Phase 1 deprecated; removal in B5.
    DataLifetimeState GetDataLifetime(const DataEntityId& scopeId) const;
    DataLifetimeState SetDataRelease(const DataEntityId& scopeId);
    // Source-only internal access for FeatureInternal::DataLifetimePort.
    std::weak_ptr<DataLifetimeAccess> GetLifetimeAccess(
        const DataEntityId& scopeId) const;
    DataReleaseResult ReleaseData(const DataEntityId& scopeId);
    std::unique_ptr<DataChangeBatch> StartDataChanges();

    DataEntityId CreateDataEntityId();
    bool SetDataType(DataTypeDescriptor descriptor);
    // 私有透传：纯值 Store 不包含 SPI/VTK；回执上下文仅借用于本次调用。
    // preparedResources 按输出 entityId 提供内部预备资源；不进入公开事务类型。
    DataCommitResult SetDataCommit(DataTransaction transaction,
        void* receiptContext = nullptr,
        void (*receiveCommitted)(void*, const DataCommitResult&) noexcept = nullptr,
        const std::map<DataEntityId, DataInternal::TransactionResources>* preparedResources = nullptr);

    DataObserverId AttachDataChange(DataChangeCallback callback);
    bool DetachDataChange(DataObserverId observerId);

private:
    class Impl;
    std::shared_ptr<Impl> m_impl;
};
