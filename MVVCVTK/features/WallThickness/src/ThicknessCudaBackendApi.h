#pragma once
#include <cstddef>
#include <cstdint>

// Private C ABI between the WallThickness host and the optional CUDA backend
// DLL. No STL/C++ types cross the boundary.
#define WALLCUDA_ABI_VERSION 3U

enum WallCudaStatus : int
{
    WallCudaOk = 0,
    WallCudaUnavailable = 1,
    WallCudaRuntimeError = 2,
    WallCudaInvalidArgument = 3,
    WallCudaCancelled = 4
};

struct WallCudaInput
{
    int extent[6]{};
    std::size_t blocks[3]{};
    double threshold = 0;
    int scalarType = 0;
    const void *values = nullptr;
    std::size_t valueBytes = 0;
    const std::uint8_t *mask = nullptr;
    std::size_t maskBytes = 0;
    const std::int8_t *signs = nullptr;
    std::size_t signCount = 0;
    const std::uint32_t *offsets = nullptr;
    std::size_t offsetCount = 0;
    const void *children = nullptr;
    std::size_t childBytes = 0;
};

struct WallCudaMeasurement
{
    double source[3]{};
};

struct WallCudaParams
{
    double spacing[3]{};
    double direction[9]{};
    double epsilon = 0;
    double maxDistance = 0;
    double maxBoundaryError = 0;
    double tolerance = 1e-9;
    std::uint32_t directionCount = 9;
    double coneCos = 1;
    double coneSin = 0;
    double phiCos[17]{};
    double phiSin[17]{};
    int sourceLocal = 1;
};

struct WallCudaValue
{
    double thickness = 0;
    int valid = 0;
};

using WallCudaAbiVersionFn = std::uint32_t (*)();
using WallCudaCancelFn = int (*)(void*);
using WallCudaCreateFn = int (*)(const WallCudaInput*, void**, char*, std::size_t,
                                  WallCudaCancelFn, void*);
using WallCudaMeasureFn = int (*)(void*, const WallCudaMeasurement*, std::size_t,
                                  const WallCudaParams*, WallCudaValue*, char*, std::size_t);
using WallCudaDestroyFn = void (*)(void*);
