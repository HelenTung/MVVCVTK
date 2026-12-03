#include "CropRoiBridge.h"

#include <mutex>
#include <unordered_map>
#include <utility>

namespace Manual {
namespace {
struct Entry final {
    CropRoiBridge::ListFn list;
    CropRoiBridge::MaterializeFn materialize;
};
std::mutex& GetMutex()
{
    static std::mutex mutex;
    return mutex;
}
std::unordered_map<const VtkAppHostSession*, Entry>& GetEntries()
{
    static std::unordered_map<const VtkAppHostSession*, Entry> entries;
    return entries;
}
}

bool CropRoiBridge::GetIsCropToken(const QString& value)
{
    // 正式修订文本是 32 位十六进制实体:generation，不会以 "crop:" 开头。
    return value.startsWith(QStringLiteral("crop:"));
}

void CropRoiBridge::Install(VtkAppHostSession& session, ListFn list, MaterializeFn materialize)
{
    const std::lock_guard<std::mutex> lock(GetMutex());
    GetEntries()[&session] = Entry{std::move(list), std::move(materialize)};
}

void CropRoiBridge::Remove(VtkAppHostSession& session)
{
    const std::lock_guard<std::mutex> lock(GetMutex());
    GetEntries().erase(&session);
}

std::vector<CropRoiChoice> CropRoiBridge::List(VtkAppHostSession& session, const DataRevisionRef& source)
{
    ListFn list;
    {
        const std::lock_guard<std::mutex> lock(GetMutex());
        const auto found = GetEntries().find(&session);
        if (found == GetEntries().end() || !found->second.list) return {};
        list = found->second.list;
    }
    // 回调只读裁切宿主状态；不持锁调用，避免宿主回调重入本桥。
    return list(source);
}

std::optional<DataRevisionRef> CropRoiBridge::Materialize(
    VtkAppHostSession& session, const QString& id, const DataRevisionRef& source)
{
    if (!GetIsCropToken(id)) return {};
    MaterializeFn materialize;
    {
        const std::lock_guard<std::mutex> lock(GetMutex());
        const auto found = GetEntries().find(&session);
        if (found == GetEntries().end() || !found->second.materialize) return {};
        materialize = found->second.materialize;
    }
    return materialize(id, source);
}
}
