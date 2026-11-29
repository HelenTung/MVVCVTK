#pragma once
#include "SurfaceRecipe.h"

#include <cmath>
#include <cstdint>

// 私有的面积/体积质量门控规则：与对象写出使用同一实现，内部测试可直接覆盖
// hasQuality=false 等分支；不进入 SDK 头集，也不改变任何结构布局。
struct SurfaceTopologyGate final
{
    std::uint64_t boundaryEdgeCount = 0;
    std::uint64_t nonManifoldEdgeCount = 0;
    std::uint64_t degenerateTriangleCount = 0;
    bool isOrientationValid = true;
    double signedVolume = 0.0;
};

inline SurfaceMetricValidity GetVolumeValidityRule(
    const SurfaceTopologyGate& topology,
    const bool isTruncated,
    const bool hasQuality)
{
    if (topology.nonManifoldEdgeCount != 0) {
        return SurfaceMetricValidity::NonManifold;
    }
    if (isTruncated) return SurfaceMetricValidity::Truncated;
    if (topology.boundaryEdgeCount != 0) {
        return SurfaceMetricValidity::OpenSurface;
    }
    if (!topology.isOrientationValid
        || topology.degenerateTriangleCount != 0) {
        return SurfaceMetricValidity::NonManifold;
    }
    if (!hasQuality || !std::isfinite(topology.signedVolume)) return SurfaceMetricValidity::InsufficientQuality;
    return SurfaceMetricValidity::Valid;
}
