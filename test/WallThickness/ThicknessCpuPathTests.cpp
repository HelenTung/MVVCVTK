#include "ThicknessCpuPath.h"
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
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
    }
    catch (const std::exception &exception)
    {
        std::cerr << "CPU path smoke test failed: " << exception.what() << '\n';
        return 1;
    }
    return 0;
}
