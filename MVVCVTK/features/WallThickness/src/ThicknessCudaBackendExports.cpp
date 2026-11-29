#include "ThicknessCudaBackendApi.h"
#include "ThicknessCudaPath.h"
#include <algorithm>
#include <cstring>
#include <exception>
#include <new>
#include <vector>

namespace
{
struct UploadCancelled {};
void SetError(char *error, std::size_t capacity, const char *message) noexcept
{
    if (!error || !capacity) return;
    if (!message) message = "";
    const auto length = std::min(capacity - 1, std::strlen(message));
    std::memcpy(error, message, length);
    error[length] = 0;
}

ThicknessCudaPath::ScalarType ToScalarType(int value) noexcept
{
    if (value < 0 || value > static_cast<int>(ThicknessCudaPath::ScalarType::Float64))
        return ThicknessCudaPath::ScalarType::Unknown;
    return static_cast<ThicknessCudaPath::ScalarType>(value);
}

ThicknessCudaPath::Input ToInput(const WallCudaInput &source)
{
    ThicknessCudaPath::Input input;
    for (unsigned i = 0; i < 6; ++i) input.extent[i] = source.extent[i];
    for (unsigned i = 0; i < 3; ++i) input.blocks[i] = source.blocks[i];
    input.threshold = source.threshold;
    input.scalarType = ToScalarType(source.scalarType);
    input.values = source.values;
    input.valueBytes = source.valueBytes;
    input.mask = source.mask;
    input.maskBytes = source.maskBytes;
    input.signs = source.signs;
    input.signCount = source.signCount;
    input.offsets = source.offsets;
    input.offsetCount = source.offsetCount;
    input.children = source.children;
    input.childBytes = source.childBytes;
    return input;
}

ThicknessCudaPath::Params ToParams(const WallCudaParams &source)
{
    ThicknessCudaPath::Params params;
    for (unsigned i = 0; i < 3; ++i) params.spacing[i] = source.spacing[i];
    for (unsigned i = 0; i < 9; ++i) params.direction[i] = source.direction[i];
    params.epsilon = source.epsilon;
    params.maxDistance = source.maxDistance;
    params.maxBoundaryError = source.maxBoundaryError;
    params.tolerance = source.tolerance;
    params.directionCount = source.directionCount;
    params.coneCos = source.coneCos;
    params.coneSin = source.coneSin;
    for (unsigned i = 0; i < 17; ++i)
    {
        params.phiCos[i] = source.phiCos[i];
        params.phiSin[i] = source.phiSin[i];
    }
    params.sourceLocal = source.sourceLocal != 0;
    return params;
}
} // namespace

extern "C" __declspec(dllexport) std::uint32_t WallCudaAbiVersion()
{
    return WALLCUDA_ABI_VERSION;
}

extern "C" __declspec(dllexport) int WallCudaCreate(const WallCudaInput *input, void **client,
    char *error, std::size_t errorCapacity, WallCudaCancelFn cancelled, void *context)
{
    SetError(error, errorCapacity, "");
    if (!input || !client)
    {
        SetError(error, errorCapacity, "invalid WallCudaCreate arguments");
        return WallCudaInvalidArgument;
    }
    *client = nullptr;
    try
    {
        auto created = ThicknessCudaPath::Create(ToInput(*input), [=] {
            if (cancelled && cancelled(context)) throw UploadCancelled{};
        });
        if (!created)
        {
            SetError(error, errorCapacity, "CUDA wall backend returned no client");
            return WallCudaUnavailable;
        }
        *client = created.release();
        return WallCudaOk;
    }
    catch (const UploadCancelled &)
    {
        return WallCudaCancelled;
    }
    catch (const std::bad_alloc &)
    {
        SetError(error, errorCapacity, "CUDA wall backend allocation failed");
        return WallCudaUnavailable;
    }
    catch (const std::exception &exception)
    {
        SetError(error, errorCapacity, exception.what());
        return WallCudaUnavailable;
    }
    catch (...)
    {
        SetError(error, errorCapacity, "CUDA wall backend creation failed");
        return WallCudaUnavailable;
    }
}

extern "C" __declspec(dllexport) int WallCudaMeasure(void *client,
    const WallCudaMeasurement *requests, std::size_t count, const WallCudaParams *params,
    WallCudaValue *values, char *error, std::size_t errorCapacity)
{
    SetError(error, errorCapacity, "");
    if (!client || !params || (!requests && count) || (!values && count))
    {
        SetError(error, errorCapacity, "invalid WallCudaMeasure arguments");
        return WallCudaInvalidArgument;
    }
    try
    {
        std::vector<ThicknessCudaPath::Measurement> input(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            input[i].source[0] = requests[i].source[0];
            input[i].source[1] = requests[i].source[1];
            input[i].source[2] = requests[i].source[2];
        }
        const auto result = static_cast<ThicknessCudaPath::Client *>(client)->Measure(
            input, ToParams(*params), [] {});
        if (result.size() != count)
        {
            SetError(error, errorCapacity, "CUDA wall backend output size mismatch");
            return WallCudaRuntimeError;
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            values[i].thickness = result[i].thickness;
            values[i].valid = result[i].valid ? 1 : 0;
        }
        return WallCudaOk;
    }
    catch (const std::bad_alloc &)
    {
        SetError(error, errorCapacity, "CUDA wall backend measurement allocation failed");
        return WallCudaRuntimeError;
    }
    catch (const std::exception &exception)
    {
        SetError(error, errorCapacity, exception.what());
        return WallCudaRuntimeError;
    }
    catch (...)
    {
        SetError(error, errorCapacity, "CUDA wall backend measurement failed");
        return WallCudaRuntimeError;
    }
}

extern "C" __declspec(dllexport) void WallCudaDestroy(void *client)
{
    delete static_cast<ThicknessCudaPath::Client *>(client);
}
