#pragma once

#include <string_view>

// SDK 公开的 Feature 身份基类：只暴露稳定 id，不携带任何 SPI 端口、
// 可信数据契约或宿主实现类型。宿主会话按此类型挂接/摘除 Feature；
// 外部 SPI 插件可从它派生完整 HostFeature，SDK Feature 由内部适配器承接。
class HostFeatureEntry {
public:
    virtual ~HostFeatureEntry() noexcept = default;

    virtual std::string_view GetFeatureId() const noexcept = 0;
};
