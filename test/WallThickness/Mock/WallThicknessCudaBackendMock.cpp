#include "ThicknessCudaBackendApi.h"
#include <cstring>
#include <Windows.h>

// Test-only loader probes. Never linked into the product backend.
#ifndef MOCK_ABI_VERSION
#define MOCK_ABI_VERSION WALLCUDA_ABI_VERSION
#endif

namespace
{
void SetError(char *error, std::size_t capacity, const char *message)
{
    if (!error || !capacity) return;
    const auto length = std::strlen(message);
    const auto count = length < capacity - 1 ? length : capacity - 1;
    std::memcpy(error, message, count);
    error[count] = 0;
}
} // namespace

extern "C" __declspec(dllexport) std::uint32_t WallCudaAbiVersion()
{
    return MOCK_ABI_VERSION;
}

extern "C" __declspec(dllexport) int WallCudaCreate(const WallCudaInput *input, void **client,
    char *error, std::size_t errorCapacity, WallCudaCancelFn cancel, void* context)
{
    if (client) *client = nullptr;
#ifdef MOCK_INIT_FAILURE
    if (input && client && input->scalarType == 0 && input->values && input->valueBytes == sizeof(HANDLE))
    {
        HANDLE destroyed = nullptr;
        std::memcpy(&destroyed, input->values, sizeof(destroyed));
        *client = destroyed;
        return cancel && cancel(context) ? WallCudaCancelled : WallCudaOk;
    }
    SetError(error, errorCapacity, "mock CUDA initialization failure");
    return WallCudaUnavailable;
#else
    (void)error;
    (void)errorCapacity;
    return WallCudaUnavailable;
#endif
}

#ifndef MOCK_OMIT_MEASURE
extern "C" __declspec(dllexport) int WallCudaMeasure(void *, const WallCudaMeasurement *,
    std::size_t, const WallCudaParams *, WallCudaValue *, char *error, std::size_t errorCapacity)
{
    SetError(error, errorCapacity, "mock CUDA measurement is unavailable");
    return WallCudaRuntimeError;
}
#endif

extern "C" __declspec(dllexport) void WallCudaDestroy(void *client)
{
    if (client) SetEvent(static_cast<HANDLE>(client));
}
