#pragma once

#include "Host/HostFeature.h"
#include "Host/HostFeatureEntry.h"

#include <cstddef>
#include <map>
#include <mutex>

// 仅限仓内使用的 SDK Feature 适配器注册表。
// SDK Feature 的公开头只继承 HostFeatureEntry；其 .cpp 内的私有 Impl 同时实现
// SPI HostFeature。宿主会话只拿到 HostFeatureEntry，通过本注册表解析 SPI 适配器。
// 注册表使用 header-inline 单例，避免 Feature 静态库对 Host 实现产生链接依赖；
// Impl 构造时登记、析构前先注销再销毁适配器。
namespace HostInternal {

namespace SdkFeatureAdapterDetail {

inline std::mutex& GetMutex() noexcept
{
    static std::mutex mutex;
    return mutex;
}

inline std::map<const HostFeatureEntry*, HostFeature*>& GetEntries() noexcept
{
    static std::map<const HostFeatureEntry*, HostFeature*> entries;
    return entries;
}

} // namespace SdkFeatureAdapterDetail

inline bool RegisterSdkFeatureAdapter(
    const HostFeatureEntry* entry, HostFeature* adapter) noexcept
{
    if (!entry || !adapter) return false;
    try {
        const std::lock_guard<std::mutex> lock(SdkFeatureAdapterDetail::GetMutex());
        SdkFeatureAdapterDetail::GetEntries().insert_or_assign(entry, adapter);
        return true;
    }
    catch (...) {
        return false;
    }
}

inline void UnregisterSdkFeatureAdapter(const HostFeatureEntry* entry) noexcept
{
    if (!entry) return;
    try {
        const std::lock_guard<std::mutex> lock(SdkFeatureAdapterDetail::GetMutex());
        SdkFeatureAdapterDetail::GetEntries().erase(entry);
    }
    catch (...) {
    }
}

inline HostFeature* GetSdkFeatureAdapter(const HostFeatureEntry* entry) noexcept
{
    if (!entry) return nullptr;
    try {
        const std::lock_guard<std::mutex> lock(SdkFeatureAdapterDetail::GetMutex());
        const auto found = SdkFeatureAdapterDetail::GetEntries().find(entry);
        return found == SdkFeatureAdapterDetail::GetEntries().end() ? nullptr : found->second;
    }
    catch (...) {
        return nullptr;
    }
}

inline std::size_t GetSdkFeatureAdapterCount() noexcept
{
    try {
        const std::lock_guard<std::mutex> lock(SdkFeatureAdapterDetail::GetMutex());
        return SdkFeatureAdapterDetail::GetEntries().size();
    }
    catch (...) {
        return 0;
    }
}

} // namespace HostInternal
