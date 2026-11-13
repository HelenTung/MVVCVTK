#pragma once
#include <cstdint>
#include <cstring>

// Private host/device compatibility for the exact WallThickness math.
// CUDA builds keep the original annotations; MSVC CPU builds compile the same
// integer/interval code without CUDA language support.
#ifdef __CUDACC__
#define WALL_DEVICE __device__
#define WALL_NOINLINE __noinline__
#else
#define WALL_DEVICE
#define WALL_NOINLINE
#endif

WALL_DEVICE inline std::uint64_t WallDoubleBits(double value)
{
#ifdef __CUDA_ARCH__
    return static_cast<std::uint64_t>(__double_as_longlong(value));
#else
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
#endif
}
