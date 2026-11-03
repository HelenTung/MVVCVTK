#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

// 表面拓扑用的无向边键：点编号为 32 位，键为 (min<<32)|max，占 63 位；
// 打包值再左移一位放方向，最高位必须保持为空（点编号 < 2^31 时成立）。
// 超过该上界时调用方必须退回原 16 字节键+方向路径，不能静默碰撞。
namespace SurfaceEdgeKey {
constexpr std::size_t PackedPointLimit = std::size_t{1} << 31U;
constexpr bool UsesPacked(std::size_t pointCount) noexcept { return pointCount < PackedPointLimit; }
constexpr std::uint64_t Key(std::uint32_t a, std::uint32_t b) noexcept
{
    const std::uint32_t minimum = std::min(a, b);
    const std::uint32_t maximum = std::max(a, b);
    return (static_cast<std::uint64_t>(minimum) << 32U) | static_cast<std::uint64_t>(maximum);
}
constexpr std::uint64_t Pack(std::uint32_t from, std::uint32_t to) noexcept
{
    return (Key(from, to) << 1U) | (from < to ? 0U : 1U);
}
constexpr std::uint64_t UnpackKey(std::uint64_t packed) noexcept { return packed >> 1U; }
constexpr int UnpackDirection(std::uint64_t packed) noexcept { return (packed & 1U) ? -1 : 1; }
}
