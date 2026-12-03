#pragma once
#include "ThicknessCudaPath.h"
#include "ThicknessPositivePath.h"
#include "ThicknessCudaCompat.h"
#include "ThicknessCudaExactSign.h"

namespace ThicknessFieldView
{
using ScalarType = ThicknessCudaPath::ScalarType;

// Host/device view over the private WallThickness input buffers. The CUDA
// backend replaces the pointers with device allocations after FromInput; the
// CPU backend keeps the host pointers. Both paths use the same accessors.
struct Field
{
    struct Region {std::array<int,6> extent{};int sign=0;};
    std::array<int,6> extent{};
    std::array<std::size_t,3> blocks{};
    std::array<std::size_t,3> strides{};
    double threshold = 0;
    ScalarType scalarType = ScalarType::Unknown;
    const std::uint8_t *values = nullptr, *mask = nullptr;
    const std::int8_t *signs = nullptr, *children = nullptr;
    const std::uint32_t *offsets = nullptr;

    static Field FromInput(const ThicknessCudaPath::Input &input)
    {
        Field field;
        field.extent = input.extent;
        field.blocks = input.blocks;
        field.threshold = input.threshold;
        field.scalarType = input.scalarType;
        field.values = static_cast<const std::uint8_t *>(input.values);
        field.mask = input.mask;
        field.signs = input.signs;
        field.offsets = input.offsets;
        field.children = static_cast<const std::int8_t *>(input.children);
        field.strides[0] = 1;
        field.strides[1] = std::size_t(std::int64_t(input.extent[1]) - input.extent[0] + 1);
        field.strides[2] = field.strides[1] * std::size_t(std::int64_t(input.extent[3]) - input.extent[2] + 1);
        return field;
    }

    WALL_DEVICE void check() const {}
    WALL_DEVICE bool node(const std::array<std::int64_t,3> &index, double &value) const
    {
        std::size_t offset = 0;
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            if (index[axis] < extent[2 * axis] || index[axis] > extent[2 * axis + 1]) return false;
            offset += std::size_t(index[axis] - extent[2 * axis]) * strides[axis];
        }
        return Read(offset, value);
    }
    WALL_DEVICE bool nodes(const std::array<std::int64_t,3> &cell, std::array<double,8> &valuesOut) const
    {
        std::size_t base = 0;
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            if (cell[axis] < extent[2 * axis] || cell[axis] >= extent[2 * axis + 1]) return false;
            base += std::size_t(cell[axis] - extent[2 * axis]) * strides[axis];
        }
        for (unsigned corner = 0; corner < 8; ++corner)
        {
            const auto offset = base + ((corner & 1U) ? strides[0] : 0) +
                ((corner & 2U) ? strides[1] : 0) + ((corner & 4U) ? strides[2] : 0);
            if (!Read(offset, valuesOut[corner])) return false;
        }
        return true;
    }
    WALL_DEVICE bool Read(std::size_t offset, double &value) const
    {
        if (mask && !mask[offset]) return false;
        switch (scalarType)
        {
        case ScalarType::Int8: value = reinterpret_cast<const std::int8_t *>(values)[offset]; break;
        case ScalarType::UInt8: value = values[offset]; break;
        case ScalarType::Int16: value = reinterpret_cast<const std::int16_t *>(values)[offset]; break;
        case ScalarType::UInt16: value = reinterpret_cast<const std::uint16_t *>(values)[offset]; break;
        case ScalarType::Int32: value = reinterpret_cast<const std::int32_t *>(values)[offset]; break;
        case ScalarType::UInt32: value = reinterpret_cast<const std::uint32_t *>(values)[offset]; break;
        case ScalarType::Float32: value = reinterpret_cast<const float *>(values)[offset]; break;
        case ScalarType::Float64: value = reinterpret_cast<const double *>(values)[offset]; break;
        default: return false;
        }
        return ThicknessMaterialField::IsFinite(value);
    }
    WALL_DEVICE Region GetUniformRegion(const std::array<std::int64_t,3> &cell) const
    {
        Region region;
        if (!signs) return region;
        std::size_t offset = 0, stride = 1;
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            if (cell[axis] < extent[2 * axis] || cell[axis] >= extent[2 * axis + 1]) return region;
            const auto block = std::size_t(cell[axis] - extent[2 * axis]) / 8;
            offset += block * stride;
            stride *= blocks[axis];
            const auto low = std::int64_t(extent[2 * axis]) + 8 * std::int64_t(block);
            region.extent[2 * axis] = int(low);
            region.extent[2 * axis + 1] = int(ThicknessMaterialField::Minimum(
                low + 8, std::int64_t(extent[2 * axis + 1])));
        }
        region.sign = signs[offset];
        if (region.sign || !children) return region;
        const auto child = offsets[offset];
        if (child == 0xffffffffU) return region;
        std::array<unsigned,3> keys{};
        for (unsigned level = 0, size = 4; level < 3; ++level, size /= 2)
        {
            unsigned key = 0;
            for (unsigned axis = 0; axis < 3; ++axis)
            {
                const auto half = unsigned(cell[axis] - region.extent[2 * axis]) / size;
                key |= half << axis;
                region.extent[2 * axis] += int(half * size);
                region.extent[2 * axis + 1] = ThicknessMaterialField::Minimum(
                    region.extent[2 * axis] + int(size), region.extent[2 * axis + 1]);
            }
            keys[level] = key;
            const auto node = level == 0 ? keys[0] : level == 1 ? 8 + keys[0] * 8 + keys[1]
                : 72 + keys[0] * 64 + keys[1] * 8 + keys[2];
            region.sign = children[std::size_t(child) * 584 + node];
            if (region.sign) break;
        }
        return region;
    }
    WALL_DEVICE int GetMaterialAt(const std::array<double,3> &point) const
    {
        using namespace ThicknessMaterialField;
        std::array<std::int64_t,3> cell{};
        std::array<Interval,3> local{};
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            if (!IsFinite(point[axis]) || point[axis] < extent[2 * axis] ||
                point[axis] > extent[2 * axis + 1]) return -2;
            cell[axis] = Minimum<std::int64_t>(
                std::int64_t(Floor(point[axis])), extent[2 * axis + 1] - 1);
            local[axis] = Interval(point[axis]) - Interval(double(cell[axis]));
        }
        Interval bounded(-threshold);
        for (unsigned corner = 0; corner < 8; ++corner)
        {
            auto index = cell;
            for (unsigned axis = 0; axis < 3; ++axis)
                index[axis] += (corner >> axis) & 1U;
            double value = 0;
            if (!node(index, value)) return -2;
            Interval weight(1);
            for (unsigned axis = 0; axis < 3; ++axis)
                weight = weight * (((corner >> axis) & 1U) ? local[axis] : Interval(1) - local[axis]);
            bounded += Interval(value) * weight;
        }
        const int sign = GetSign(bounded);
        if (sign) return sign > 0 ? 1 : 0;
        return ThicknessCudaExactSign::GetSign(*this, point, cell);
    }
};
} // namespace ThicknessFieldView
