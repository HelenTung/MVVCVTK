#pragma once

#include "Data/DataGraphTypes.h"

#include <functional>
#include <memory>
#include <utility>

namespace DataInternal {
class DataLifetimeAccess;
class RevisionLifetime;
}

using DataObserverId = std::uint64_t;

// 作用域只约束可撤销数据的读取和资源持有，不包含具体 Feature 业务。
enum class DataLifetimeStatus : std::uint8_t {
    Unknown, Published, Releasing, Released
};

struct DataLifetimeBlocker final {
    DataRevisionRef revision;
    std::string owner;
};

class DataChangeBatch {
public:
    // 仅 owner thread 使用；最外层析构在完整业务状态交换后派发通知。
    virtual ~DataChangeBatch() noexcept = default;
};

class IDataPayload {
public:
    virtual ~IDataPayload() noexcept = default;

    virtual DataTypeId GetDataType() const = 0;
    // Store 在提交锁外调用；返回值不得与原对象共享可写业务状态。
    virtual std::shared_ptr<const IDataPayload> CreateSnapshot() const = 0;
    // 列出可被调用方单独持有的共享 allocation；内嵌值由 payload 自身覆盖。
    virtual std::vector<std::shared_ptr<const void>> GetDataResources() const
    {
        return {};
    }
};

// OwnerRetirement 由临时输入/Feature 关闭退役；ExplicitRetirement 保留到用户卸载。
enum class DataLifetimePolicy : std::uint8_t { OwnerRetirement, ExplicitRetirement };

struct DataRevision final {
    DataRevision() = default;
    DataRevision(DataRevisionRef ref, DataTypeId dataType,
        std::vector<DataInputRef> dataInputs, std::shared_ptr<const IDataPayload> dataPayload,
        std::optional<DataProvenance> dataProvenance = {}, DataEntityId scope = {},
        DataLifetimePolicy policy = DataLifetimePolicy::OwnerRetirement)
        : self(ref)
        , type(std::move(dataType))
        , inputs(std::move(dataInputs))
        , payload(std::move(dataPayload))
        , provenance(std::move(dataProvenance))
        , lifetimeScope(scope)
        , lifetimePolicy(policy)
    {
    }

    DataRevisionRef self;
    DataTypeId type;
    std::vector<DataInputRef> inputs;
    std::shared_ptr<const IDataPayload> payload;
    std::optional<DataProvenance> provenance;
    DataEntityId lifetimeScope;
    DataLifetimePolicy lifetimePolicy = DataLifetimePolicy::OwnerRetirement;

private:
    friend class DataInternal::RevisionLifetime;
    std::weak_ptr<DataInternal::DataLifetimeAccess> m_lifetimeAccess;
};

using DataSnapshot = std::shared_ptr<const DataRevision>;

struct DataTypeDescriptor final {
    DataTypeId id;
    std::vector<DataFacetId> facets;
    std::function<bool(const IDataPayload&, std::string&)> validate;
};

enum class DataExpectationKind : std::uint8_t {
    EntityHead,
    Binding
};

enum class DataExpectationUse : std::uint8_t {
    Required,
    Activation
};

struct DataExpectation final {
    DataExpectationKind kind = DataExpectationKind::EntityHead;
    DataExpectationUse use = DataExpectationUse::Required;
    DataEntityId entityId;
    DataGeneration expectedGeneration = 0;
    std::string binding;
    DataBindingRevision expectedBindingRevision = 0;
    bool isTargetChecked = false;
    std::optional<DataRevisionRef> expectedTarget;
};

struct DataRevisionDraft final {
    DataEntityId entityId;
    DataGeneration expectedGeneration = 0;
    DataTypeId type;
    std::vector<DataInputRef> inputs;
    std::shared_ptr<const IDataPayload> payload;
    std::optional<DataProvenance> provenance;
    // 同一事务内以新身份创建；已发布或退役的作用域均不能追加输出。
    std::optional<DataEntityId> lifetimeScope;
    DataLifetimePolicy lifetimePolicy = DataLifetimePolicy::OwnerRetirement;
};

struct DataLifetimeRetirement final {
    DataEntityId scopeId;
    DataLifetimeStatus expectedStatus = DataLifetimeStatus::Published;
    std::vector<DataRevisionRef> expectedRevisions;
    // View 过渡已准备好：渲染对象可进入延迟清理；Reader/下游依赖仍严格阻塞。
    // 此标记不等于释放完成；RenderObject 租约全部结束前状态保持 Releasing。
    bool isResourceTransition = false;
};

struct DataBindingUpdate final {
    std::string binding;
    DataBindingRevision expectedRevision = 0;
    bool isTargetChecked = false;
    std::optional<DataRevisionRef> expectedTarget;
    std::optional<DataRevisionRef> target;
};

enum class DataPublishPolicy : std::uint8_t {
    RequireCurrentInputs,
    AllowHistoricalResult
};

struct DataTransaction final {
    DataPublishPolicy policy = DataPublishPolicy::RequireCurrentInputs;
    std::vector<DataExpectation> expectations;
    std::vector<DataRevisionDraft> outputs;
    std::vector<DataBindingUpdate> bindings;
    std::vector<DataLifetimeRetirement> retireScopes;
};

enum class DataCommitStatus : std::uint8_t {
    Rejected,
    Succeeded,
    SucceededHistorical
};

enum class DataCommitFailure : std::uint8_t {
    None,
    InvalidTransaction,
    TypeNotRegistered,
    PayloadInvalid,
    MissingInput,
    CycleDetected,
    ExpectationFailed,
    Overflow,
    OutOfMemory,
    ResultInUse,
    ResultRetired
};

struct DataBindingChange final {
    std::string binding;
    std::optional<DataRevisionRef> previous;
    DataBinding current;
};

struct DataChangeSet final {
    DataCommitId commitId = 0;
    std::vector<DataRevisionRef> published;
    std::vector<DataBindingChange> bindings;
    std::vector<DataEntityId> retiredScopes;
    std::vector<DataEntityId> releasedScopes;
};

using DataChangeCallback = std::function<void(const DataChangeSet&)>;

class DataGraphView;
struct DataGraphSnapshot final {
    DataCommitId commitId = 0;
    std::shared_ptr<const DataGraphView> view;
};

struct DataCommitResult final {
    DataCommitStatus status = DataCommitStatus::Rejected;
    DataCommitFailure failureReason = DataCommitFailure::InvalidTransaction;
    DataCommitId commitId = 0;
    bool isActivated = false;
    std::vector<DataSnapshot> published;
    std::vector<DataBinding> bindings;
    std::string message;
    DataGraphSnapshot graph;
    std::vector<DataLifetimeBlocker> blockers;
};

struct DataQueryResult final {
    DataCommitId commitId = 0;
    std::vector<DataSnapshot> data;
};

class DataGraphView {
public:
    virtual ~DataGraphView() noexcept = default;

    virtual DataSnapshot GetData(const DataRevisionRef& ref) const = 0;
    virtual std::optional<DataBinding> GetDataBinding(
        std::string_view name) const = 0;
    virtual std::vector<DataBinding> GetDataBindings() const = 0;
    virtual DataQueryResult GetDataQuery(const DataQuery& query) const = 0;
    virtual std::vector<DataRevisionRef> GetDerivedData(
        const DataRevisionRef& source) const = 0;
    virtual std::vector<DataFacetId> GetDataFacets(
        const DataTypeId& type) const = 0;
    virtual DataRelationStatus GetDataRelation(
        const DataRevisionRef& data,
        std::string_view inputRole,
        std::string_view binding) const = 0;
};
