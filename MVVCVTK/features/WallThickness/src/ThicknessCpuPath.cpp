#include "ThicknessCpuPath.h"
#include "ThicknessRayMath.h"
#include <algorithm>
#include <stdexcept>
#include <vector>

namespace ThicknessCpuPath
{
namespace
{
class Implementation final : public ThicknessCudaPath::Client
{
    ThicknessFieldView::Field m_field;
    static constexpr std::size_t MeasurementBatch = 4096 * 9;

public:
    explicit Implementation(const ThicknessCudaPath::Input &input)
        : m_field(ThicknessFieldView::Field::FromInput(input))
    {
        if (m_field.scalarType == ThicknessFieldView::ScalarType::Unknown)
            throw std::invalid_argument("Invalid CPU wall scalar type.");
    }

    std::vector<ThicknessCudaPath::Value> Measure(
        const std::vector<ThicknessCudaPath::Measurement> &requests,
        const ThicknessCudaPath::Params &params,
        const std::function<void()> &check) override
    {
        if (!params.directionCount || params.directionCount > 17)
            throw std::runtime_error("Invalid CPU wall direction count.");
        std::vector<ThicknessCudaPath::Value> results(requests.size());
        std::vector<ThicknessRayMath::RayValue> rays(params.directionCount);
        for (std::size_t begin = 0; begin < requests.size(); begin += MeasurementBatch)
        {
            const auto end = std::min(requests.size(), begin + MeasurementBatch);
            for (std::size_t index = begin; index < end; ++index)
            {
                check();
                const auto prepared = ThicknessRayMath::Prepare(m_field, requests[index].source, params);
                if (!prepared.valid)
                    continue;
                for (unsigned di = 0; di < params.directionCount; ++di)
                {
                    check();
                    rays[di] = ThicknessRayMath::MeasureRay(m_field, requests[index].source, prepared, di, params);
                }
                results[index] = ThicknessRayMath::FinishValue(prepared, rays.data(), 1, params);
            }
        }
        return results;
    }
};
} // namespace

std::unique_ptr<ThicknessCudaPath::Client> Create(const ThicknessCudaPath::Input &input)
{
    return std::make_unique<Implementation>(input);
}
} // namespace ThicknessCpuPath
