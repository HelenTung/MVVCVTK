#pragma once

// 仅限仓内测试的白盒辅助头，不进入 SDK 头面、不安装、不由产品源码包含。
// SDK Feature 公开头只继承 HostFeatureEntry；其 SPI 宿主方法由 .cpp 内私有
// 适配器承接，测试通过 HostInternal 适配器注册表取回同一实例。
#include "Host/HostFeature.h"
#include "Host/HostFeatureEntry.h"
#include "Host/Internal/SdkFeatureAdapterRegistry.h"

#include <memory>

namespace HostTestSupport {

inline HostFeature* GetAdapter(const HostFeatureEntry& entry) noexcept
{
    return HostInternal::GetSdkFeatureAdapter(&entry);
}

template <class T>
inline HostFeature* GetAdapter(const std::shared_ptr<T>& entry) noexcept
{
    return entry ? HostInternal::GetSdkFeatureAdapter(entry.get()) : nullptr;
}

template <class T>
inline bool Attach(const T& entry, const HostFeatureContext& context)
{
    auto* const adapter = GetAdapter(entry);
    return adapter && adapter->AttachHost(context);
}

template <class T>
inline bool Detach(const T& entry)
{
    auto* const adapter = GetAdapter(entry);
    return adapter && adapter->DetachHost();
}

template <class T>
inline bool Tick(const T& entry)
{
    auto* const adapter = GetAdapter(entry);
    return adapter && adapter->OnHostTick();
}

template <class T>
inline FeatureDataContract GetDataContract(const T& entry)
{
    auto* const adapter = GetAdapter(entry);
    return adapter ? adapter->GetDataContract() : FeatureDataContract{};
}

} // namespace HostTestSupport
