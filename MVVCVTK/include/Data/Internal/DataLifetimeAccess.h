#pragma once

#include "Data/DataTransactionTypes.h"

#include <memory>

namespace DataInternal {

struct DataLifetimeState final {
    DataEntityId scopeId;
    DataLifetimeStatus status = DataLifetimeStatus::Unknown;
    std::vector<DataRevisionRef> ownedRevisions;
    std::vector<DataLifetimeBlocker> blockers;
};

enum class DataResourceKind : std::uint8_t { Reader, RenderObject };

class DataResourceLease {
public:
    virtual ~DataResourceLease() noexcept = default;
};

class DataLifetimeAccess {
public:
    virtual ~DataLifetimeAccess() noexcept = default;
    virtual bool GetIsPublished() const = 0;
    // 取得后由实际资源 owner 持有；退役后不得再取得新租约。
    virtual std::shared_ptr<const DataResourceLease> StartResourceUse(
        const DataRevisionRef& revision, std::string owner,
        DataResourceKind kind = DataResourceKind::Reader) = 0;
};

// The revision keeps a weak capability even when a view aliases its owner.
class RevisionLifetime final {
public:
    static std::shared_ptr<DataLifetimeAccess> Get(const DataSnapshot& data) noexcept
    {
        return data ? data->m_lifetimeAccess.lock() : nullptr;
    }

    static void Set(DataRevision& data, const std::shared_ptr<DataLifetimeAccess>& access) noexcept
    {
        data.m_lifetimeAccess = access;
    }
};

} // namespace DataInternal

namespace FeatureInternal {

class DataLifetimePort {
public:
    virtual ~DataLifetimePort() = default;
    virtual DataInternal::DataLifetimeState GetLifetimeState(const DataEntityId& scopeId) const = 0;
    virtual std::weak_ptr<DataInternal::DataLifetimeAccess> GetLifetimeAccess(
        const DataEntityId& scopeId) const = 0;
};


} // namespace FeatureInternal
