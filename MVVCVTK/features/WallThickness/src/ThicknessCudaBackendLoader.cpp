#include "ThicknessCudaBackendLoader.h"
#include "ThicknessCudaBackendApi.h"
#include <algorithm>
#include <cstring>
#include <exception>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(_WIN32) && MVVCVTK_WALL_CUDA_ENABLED
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ThicknessCudaBackendLoader
{
namespace
{
#if defined(_WIN32) && MVVCVTK_WALL_CUDA_ENABLED
void SetError(char *error, std::size_t capacity, const char *message) noexcept
{
    if (!error || !capacity) return;
    if (!message) message = "";
    const auto length = std::min(capacity - 1, std::strlen(message));
    std::memcpy(error, message, length);
    error[length] = 0;
}

std::wstring GetHostDirectory()
{
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!length || length >= buffer.size())
        return {};
    buffer.resize(length);
    const auto slash = buffer.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : buffer.substr(0, slash + 1);
}

WallCudaInput ToApiInput(const ThicknessCudaPath::Input &input)
{
    WallCudaInput result;
    for (unsigned i = 0; i < 6; ++i) result.extent[i] = input.extent[i];
    for (unsigned i = 0; i < 3; ++i) result.blocks[i] = input.blocks[i];
    result.threshold = input.threshold;
    result.scalarType = static_cast<int>(input.scalarType);
    result.values = input.values;
    result.valueBytes = input.valueBytes;
    result.mask = input.mask;
    result.maskBytes = input.maskBytes;
    result.signs = input.signs;
    result.signCount = input.signCount;
    result.offsets = input.offsets;
    result.offsetCount = input.offsetCount;
    result.children = input.children;
    result.childBytes = input.childBytes;
    return result;
}

WallCudaParams ToApiParams(const ThicknessCudaPath::Params &params)
{
    WallCudaParams result;
    for (unsigned i = 0; i < 3; ++i) result.spacing[i] = params.spacing[i];
    for (unsigned i = 0; i < 9; ++i) result.direction[i] = params.direction[i];
    result.epsilon = params.epsilon;
    result.maxDistance = params.maxDistance;
    result.maxBoundaryError = params.maxBoundaryError;
    result.tolerance = params.tolerance;
    result.directionCount = params.directionCount;
    result.coneCos = params.coneCos;
    result.coneSin = params.coneSin;
    for (unsigned i = 0; i < 17; ++i)
    {
        result.phiCos[i] = params.phiCos[i];
        result.phiSin[i] = params.phiSin[i];
    }
    result.sourceLocal = params.sourceLocal ? 1 : 0;
    return result;
}

struct ModuleDeleter
{
    void operator()(HMODULE module) const noexcept { FreeLibrary(module); }
};
using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleDeleter>;
using ClientHandle = std::unique_ptr<void, WallCudaDestroyFn>;

class BackendClient final : public ThicknessCudaPath::Client
{
    Module m_module;
    ClientHandle m_client;
    WallCudaMeasureFn m_measure;

public:
    BackendClient(Module&& module, ClientHandle&& client, WallCudaMeasureFn measure) noexcept
        : m_module(std::move(module)), m_client(std::move(client)), m_measure(measure) {}
    std::vector<ThicknessCudaPath::Value> Measure(
        const std::vector<ThicknessCudaPath::Measurement> &requests,
        const ThicknessCudaPath::Params &params,
        const std::function<void()> &check) override
    {
        std::vector<ThicknessCudaPath::Value> values;
        values.reserve(requests.size());
        constexpr std::size_t kBatch = 4096 * 9;
        for (std::size_t begin = 0; begin < requests.size(); begin += kBatch)
        {
            check();
            const auto end = std::min(requests.size(), begin + kBatch);
            std::vector<WallCudaMeasurement> input(end - begin);
            for (std::size_t i = begin; i < end; ++i)
                for (unsigned axis = 0; axis < 3; ++axis)
                    input[i - begin].source[axis] = requests[i].source[axis];
            std::vector<WallCudaValue> output(input.size());
            const auto apiParams = ToApiParams(params);
            std::vector<char> error(1024, 0);
            const auto status = m_measure(m_client.get(), input.data(), input.size(), &apiParams,
                output.data(), error.data(), error.size());
            check();
            if (status == WallCudaInvalidArgument)
                throw std::runtime_error(error.data());
            if (status != WallCudaOk)
                throw GpuFailure(error.data());
            for (const auto &value : output)
                values.push_back({value.thickness, value.valid != 0});
        }
        return values;
    }
};
#endif
} // namespace

std::unique_ptr<ThicknessCudaPath::Client> Create(const ThicknessCudaPath::Input &input,
    std::string &reason, const std::function<void()> &check)
{
#if defined(_WIN32) && MVVCVTK_WALL_CUDA_ENABLED
    reason.clear();
    const auto directory = GetHostDirectory();
    if (directory.empty())
    {
        reason = "host executable directory is unavailable";
        return {};
    }
    const auto path = directory + L"WallThicknessCudaBackend.dll";
    Module module(LoadLibraryExW(path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
    if (!module)
    {
        reason = "WallThicknessCudaBackend.dll could not be loaded";
        return {};
    }
    const auto abi = reinterpret_cast<WallCudaAbiVersionFn>(GetProcAddress(module.get(), "WallCudaAbiVersion"));
    const auto create = reinterpret_cast<WallCudaCreateFn>(GetProcAddress(module.get(), "WallCudaCreate"));
    const auto measure = reinterpret_cast<WallCudaMeasureFn>(GetProcAddress(module.get(), "WallCudaMeasure"));
    const auto destroy = reinterpret_cast<WallCudaDestroyFn>(GetProcAddress(module.get(), "WallCudaDestroy"));
    if (!abi || !create || !measure || !destroy)
    {
        reason = "WallThicknessCudaBackend.dll is missing required exports";
        return {};
    }
    if (abi() != WALLCUDA_ABI_VERSION)
    {
        reason = "WallThicknessCudaBackend.dll ABI version mismatch";
        return {};
    }
    const auto apiInput = ToApiInput(input);
    void *client = nullptr;
    std::vector<char> error(1024, 0);
    struct Cancellation
    {
        const std::function<void()> &check;
        std::exception_ptr failure;
    } cancellation{check, {}};
    const auto cancelled = [](void *context) noexcept -> int {
        auto &state = *static_cast<Cancellation*>(context);
        try {
            if (state.check) state.check();
            return 0;
        } catch (...) {
            state.failure = std::current_exception();
            return 1;
        }
    };
    const auto status = create(&apiInput, &client, error.data(), error.size(), cancelled, &cancellation);
    ClientHandle ownedClient(client, destroy);
    if (cancellation.failure) std::rethrow_exception(cancellation.failure);
    if (status != WallCudaOk || !ownedClient)
    {
        reason = error.data();
        if (reason.empty()) reason = "CUDA wall backend initialization failed";
        return {};
    }
    return std::make_unique<BackendClient>(std::move(module), std::move(ownedClient), measure);
#else
    (void)input;
    (void)check;
#if defined(_WIN32)
    reason = "CUDA wall backend is disabled in this build";
#else
    reason = "CUDA wall backend is only available on Windows";
#endif
    return {};
#endif
}
} // namespace ThicknessCudaBackendLoader
