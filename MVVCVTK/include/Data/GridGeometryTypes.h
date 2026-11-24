#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

// SDK 统一空间长度为 mm，direction 无量纲；origin 对应连续索引 0，非 extent 起点。
// 无已确认长度单位的数据不能作为物理几何发布；输入方须先换算 spacing/origin。
struct GridGeometry3D final {
    std::array<int, 6> extent = { 0, -1, 0, -1, 0, -1 };
    std::array<int, 3> dimensions = { 0, 0, 0 };
    std::array<double, 3> spacing = { 1.0, 1.0, 1.0 };
    std::array<double, 3> origin = { 0.0, 0.0, 0.0 };
    std::array<double, 9> direction = {
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0
    };
    std::string coordinateFrame = "RAS";
};

inline std::optional<std::size_t> GetGridVoxelCount(
    const GridGeometry3D& geometry) noexcept
{
    std::size_t count = 1;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto minIndex = static_cast<std::int64_t>(
            geometry.extent[axis * 2]);
        const auto maxIndex = static_cast<std::int64_t>(
            geometry.extent[axis * 2 + 1]);
        const auto extentSize = maxIndex - minIndex + 1;
        if (geometry.dimensions[axis] <= 0
            || extentSize != geometry.dimensions[axis]
            || count > std::numeric_limits<std::size_t>::max()
                / static_cast<std::size_t>(geometry.dimensions[axis])) {
            return std::nullopt;
        }
        count *= static_cast<std::size_t>(geometry.dimensions[axis]);
    }
    return count;
}

inline bool GetGridGeometryValid(
    const GridGeometry3D& geometry) noexcept
{
    if (!GetGridVoxelCount(geometry)
        || geometry.coordinateFrame.empty()) {
        return false;
    }
    const auto isFinite = [](const double value) {
        return std::isfinite(value);
    };
    return std::all_of(
            geometry.spacing.begin(), geometry.spacing.end(),
            [isFinite](const double value) {
                return isFinite(value) && value > 0.0;
            })
        && std::all_of(
            geometry.origin.begin(), geometry.origin.end(), isFinite)
        && std::all_of(
            geometry.direction.begin(), geometry.direction.end(), isFinite);
}
