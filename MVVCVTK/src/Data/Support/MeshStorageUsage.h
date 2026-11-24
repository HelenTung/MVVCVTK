#pragma once

#include "Data/DataPayloads.h"

#include <cstddef>
#include <limits>

// 仓内驻留核算：SPI 只读源不再暴露驻留字节。只有确实知道后备存储的仓内源
// 实现本接口；未知源按逻辑元素字节保守估计，避免把文件后备报成常驻。
namespace FeatureInternal {

template<class Value> class ResidentBytesSource : public MeshValueSource<Value> {
public:
    virtual std::size_t GetResidentBytes() const noexcept = 0;
};

template<class Value> std::size_t GetResidentBytes(
    const MeshReadArray<Value>& array) noexcept
{
    const auto source = array.GetValueSource();
    if (const auto* resident = dynamic_cast<const ResidentBytesSource<Value>*>(source.get()))
        return resident->GetResidentBytes();
    const auto count = array.GetCount();
    return count > (std::numeric_limits<std::size_t>::max)() / sizeof(Value)
        ? (std::numeric_limits<std::size_t>::max)()
        : count * sizeof(Value);
}

} // namespace FeatureInternal
