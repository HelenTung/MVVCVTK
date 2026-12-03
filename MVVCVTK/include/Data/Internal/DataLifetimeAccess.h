#pragma once

#include "Data/DataTransactionTypes.h"

#include <map>
#include <memory>
#include <mutex>
#include <vector>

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

// 修订不持有生命周期成员；按 self 引用登记的进程内注册表提供同一能力。
// 注册表为 header-inline 单实例，Feature 静态库因此不产生对 Host 实现的链接依赖；
// 条目只存 weak 能力，发布时登记、退休时移除，登记路径顺带清理过期条目。
class RevisionLifetime final {
public:
    // 修订退休/释放观察者：在通知调用线程同步执行，必须 noexcept；实现不得再次
    // 写入注册表（通知已在锁外回调）。用于仓内缓存按修订及时释放大对象。
    class ReleaseObserver {
    public:
        virtual ~ReleaseObserver() noexcept = default;
        virtual void OnRevisionRetired(const DataRevisionRef& revision) noexcept = 0;
    };

    static void AddReleaseObserver(const std::shared_ptr<ReleaseObserver>& observer) noexcept
    {
        if (!observer) return;
        try {
            const std::lock_guard<std::mutex> lock(GetRegistry().mutex);
            PurgeExpiredLocked(GetRegistry());
            GetRegistry().observers.push_back(observer);
        }
        catch (...) {
        }
    }

    // observer 必须是 Add 时传入的同一对象；静态缓存析构时注销，避免析构顺序问题。
    static void RemoveReleaseObserver(const ReleaseObserver* observer) noexcept
    {
        if (!observer) return;
        try {
            const std::lock_guard<std::mutex> lock(GetRegistry().mutex);
            auto& observers = GetRegistry().observers;
            for (auto entry = observers.begin(); entry != observers.end();) {
                const auto held = entry->lock();
                if (!held || held.get() == observer) entry = observers.erase(entry);
                else ++entry;
            }
        }
        catch (...) {
        }
    }

    static std::shared_ptr<DataLifetimeAccess> Get(const DataSnapshot& data) noexcept
    {
        if (!data) return nullptr;
        try {
            const std::lock_guard<std::mutex> lock(GetRegistry().mutex);
            const auto found = GetRegistry().entries.find(data->self);
            return found == GetRegistry().entries.end()
                ? nullptr : found->second.lock();
        }
        catch (...) {
            return nullptr;
        }
    }

    static void Set(const DataRevisionRef& revision,
        const std::shared_ptr<DataLifetimeAccess>& access) noexcept
    {
        // 无作用域的修订本来就没有生命周期能力；不登记可避免注册表随历史结果增长。
        if (!access) return;
        try {
            const std::lock_guard<std::mutex> lock(GetRegistry().mutex);
            PurgeExpiredLocked(GetRegistry());
            GetRegistry().entries[revision] = access;
        }
        catch (...) {
        }
    }

    // 作用域进入 Releasing：能力记录仍保留（旧读者可观察到未发布状态），
    // 只通知缓存类观察者及时释放该修订关联的大对象。Store 在全部自身锁外调用。
    static void NotifyRetiring(const DataRevisionRef& revision) noexcept
    {
        NotifyObservers(revision);
    }

    // 作用域释放后旧读者仍可能持有图快照；能力按引用移除，快照本身不受影响。
    static void Erase(const DataRevisionRef& revision) noexcept
    {
        try {
            const std::lock_guard<std::mutex> lock(GetRegistry().mutex);
            GetRegistry().entries.erase(revision);
        }
        catch (...) {
            return;
        }
        NotifyObservers(revision);
    }

private:
    struct Registry final {
        std::mutex mutex;
        std::map<DataRevisionRef, std::weak_ptr<DataLifetimeAccess>> entries;
        std::vector<std::weak_ptr<ReleaseObserver>> observers;
    };

    static Registry& GetRegistry() noexcept
    {
        static Registry registry;
        return registry;
    }

    // 先持注册表锁拷贝观察者、解锁后逐一回调，避免观察者读取注册表时自锁。
    static void NotifyObservers(const DataRevisionRef& revision) noexcept
    {
        std::vector<std::shared_ptr<ReleaseObserver>> observers;
        try {
            const std::lock_guard<std::mutex> lock(GetRegistry().mutex);
            observers.reserve(GetRegistry().observers.size());
            for (const auto& weak : GetRegistry().observers)
                if (auto observer = weak.lock()) observers.push_back(std::move(observer));
        }
        catch (...) {
            return;
        }
        for (const auto& observer : observers) observer->OnRevisionRetired(revision);
    }

    static void PurgeExpiredLocked(Registry& registry) noexcept
    {
        for (auto entry = registry.entries.begin(); entry != registry.entries.end();) {
            if (entry->second.expired()) entry = registry.entries.erase(entry);
            else ++entry;
        }
        for (auto entry = registry.observers.begin(); entry != registry.observers.end();) {
            if (entry->expired()) entry = registry.observers.erase(entry);
            else ++entry;
        }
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
