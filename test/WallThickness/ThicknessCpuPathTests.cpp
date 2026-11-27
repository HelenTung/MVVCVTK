#include "ThicknessCpuPath.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
constexpr double pi = 3.14159265358979323846;

ThicknessCudaPath::Input MakeUniformInput()
{
    ThicknessCudaPath::Input input;
    input.extent = {0, 1, 0, 1, 0, 1};
    input.blocks = {1, 1, 1};
    input.threshold = 0;
    input.scalarType = ThicknessCudaPath::ScalarType::Float64;
    static const std::array<double, 8> values = {1, 1, 1, 1, 1, 1, 1, 1};
    input.values = values.data();
    input.valueBytes = values.size() * sizeof(double);
    return input;
}

// z 向板层：8³ 体素，z=2/3 为材料；源点位于 z=1/2 灰度过渡带内。
struct SlabFixture
{
    std::array<double, 512> values{};
    ThicknessCudaPath::Input input;

    SlabFixture()
    {
        for (std::size_t z = 0; z < 8; ++z)
            for (std::size_t y = 0; y < 8; ++y)
                for (std::size_t x = 0; x < 8; ++x)
                    values[x + 8 * (y + 8 * z)] = (z == 2 || z == 3) ? 1.0 : 0.0;
        input.extent = {0, 7, 0, 7, 0, 7};
        input.blocks = {1, 1, 1};
        input.threshold = 0.5;
        input.scalarType = ThicknessCudaPath::ScalarType::Float64;
        input.values = values.data();
        input.valueBytes = values.size() * sizeof(double);
    }
};

ThicknessCudaPath::Params MakeParams()
{
    ThicknessCudaPath::Params params;
    params.spacing = {1, 1, 1};
    params.direction = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    params.epsilon = 1e-8;
    params.maxDistance = 10;
    params.maxBoundaryError = 0.5;
    params.tolerance = 1e-9;
    params.directionCount = 9;
    params.coneCos = std::cos(30 * pi / 180);
    params.coneSin = std::sin(30 * pi / 180);
    for (unsigned di = 1; di < params.directionCount; ++di)
    {
        const double phi = 2 * pi * (di - 1) / (params.directionCount - 1);
        params.phiCos[di] = std::cos(phi);
        params.phiSin[di] = std::sin(phi);
    }
    params.sourceLocal = true;
    return params;
}

std::vector<ThicknessCudaPath::Measurement> MakeRequests()
{
    std::vector<ThicknessCudaPath::Measurement> requests;
    const std::array<double, 4> heights{1.2, 1.4, 1.6, 1.8};
    for (double z : heights)
        for (double y = 1.5; y <= 6.5; y += 1)
            for (double x = 1.5; x <= 6.5; x += 1)
                requests.push_back({{x, y, z}});
    return requests;
}

bool SameValues(const std::vector<ThicknessCudaPath::Value> &left,
                const std::vector<ThicknessCudaPath::Value> &right)
{
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (left[i].valid != right[i].valid ||
            std::memcmp(&left[i].thickness, &right[i].thickness, sizeof(double)) != 0)
            return false;
    return true;
}
} // namespace

int main()
{
    try
    {
        ThicknessCudaPath::Input invalid;
        auto rejected = false;
        try
        {
            auto client = ThicknessCpuPath::Create(invalid);
            (void)client;
        }
        catch (const std::invalid_argument &)
        {
            rejected = true;
        }
        if (!rejected)
        {
            std::cerr << "CPU path accepted an unknown scalar type\n";
            return 1;
        }

        const auto input = MakeUniformInput();
        auto client = ThicknessCpuPath::Create(input);
        ThicknessCudaPath::Params params;
        params.spacing = {1, 1, 1};
        params.direction = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        params.maxDistance = 2;
        params.maxBoundaryError = 0;
        params.epsilon = 1e-9;
        params.tolerance = 1e-9;
        params.directionCount = 1;
        std::vector<ThicknessCudaPath::Measurement> requests(1);
        requests[0].source = {0.5, 0.5, 0.5};
        const auto values = client->Measure(requests, params, [] {});
        if (values.size() != requests.size())
        {
            std::cerr << "CPU path returned an invalid result count\n";
            return 1;
        }

        SlabFixture slab;
        const auto slabParams = MakeParams();
        const auto slabRequests = MakeRequests();
        auto single = ThicknessCpuPath::Create(slab.input, 1);
        auto parallel = ThicknessCpuPath::Create(slab.input, 8);
        const auto singleValues = single->Measure(slabRequests, slabParams, [] {});
        const auto parallelValues = parallel->Measure(slabRequests, slabParams, [] {});
        const auto validCount = std::count_if(singleValues.begin(), singleValues.end(),
            [](const auto &value) { return value.valid; });
        if (validCount == 0)
        {
            std::cerr << "CPU slab fixture produced no valid measurements\n";
            return 1;
        }
        if (!SameValues(singleValues, parallelValues))
        {
            std::cerr << "CPU worker count changed measurement bits\n";
            return 1;
        }

        // 取消：任一工作线程 check() 抛错后必须整体同步退出，线程池仍可复用。
        auto cancelling = ThicknessCpuPath::Create(slab.input, 8);
        std::atomic<int> checks{0};
        auto cancelled = false;
        try
        {
            (void)cancelling->Measure(slabRequests, slabParams, [&] {
                if (++checks == 5)
                    throw std::runtime_error("cancelled");
            });
        }
        catch (const std::runtime_error &)
        {
            cancelled = true;
        }
        if (!cancelled)
        {
            std::cerr << "CPU parallel measurement ignored a throwing check\n";
            return 1;
        }
        const auto recovered = cancelling->Measure(slabRequests, slabParams, [] {});
        if (!SameValues(recovered, singleValues))
        {
            std::cerr << "CPU thread pool did not recover after cancellation\n";
            return 1;
        }
        std::cout << "CPU path worker parity: requests=" << slabRequests.size()
                  << " valid=" << validCount << '\n';
    }
    catch (const std::exception &exception)
    {
        std::cerr << "CPU path smoke test failed: " << exception.what() << '\n';
        return 1;
    }
    return 0;
}
