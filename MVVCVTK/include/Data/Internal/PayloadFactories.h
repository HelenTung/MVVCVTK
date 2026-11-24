#pragma once

#include "Data/DataPayloads.h"

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

// Source-only payload factories. Definitions stay inline in this non-installed
// header so pure-value targets (no VtkDataBridge.cpp/Host link) share the same
// implementation as the VTK path. 构造走 SPI 公开受信入口，不依赖友元。
namespace DataInternal {

class ImageGridPayloadFactory final {
public:
    static std::shared_ptr<const ImageGrid3DPayload> CreateMaskSnapshot(
        const ImageGrid3DPayload& source, std::vector<std::uint8_t>&& validityMask)
    {
        auto mask = std::make_shared<const std::vector<std::uint8_t>>(
            std::move(validityMask));
        return ImageGrid3DPayload::CreateFromFrozen(
            source.GetGeometry(), source.GetValueType(), source.GetComponentCount(),
            source.GetValues(), std::move(mask), source.GetScalarRange(),
            source.GetMetadata());
    }
    static std::shared_ptr<const ImageGrid3DPayload> CreateFloatSnapshot(
        const ImageGrid3DPayload& source, std::unique_ptr<std::vector<float>> values,
        std::array<double, 2> scalarRange, ImageMetadata metadata)
    {
        if (!values
            || values->size() > std::numeric_limits<std::size_t>::max() / sizeof(float)) {
            return {};
        }
        auto owner = std::shared_ptr<std::vector<float>>(std::move(values));
        auto storage = ImageScalarStorage::Create(
            owner, owner->data(), owner->size() * sizeof(float));
        auto result = ImageGrid3DPayload::CreateFromFrozen(
            source.GetGeometry(), ImageValueType::Float32, 1, std::move(storage),
            source.GetValidityMask(), scalarRange, std::move(metadata));
        return result && result->GetValid() ? result : nullptr;
    }
    static std::shared_ptr<const ImageGrid3DPayload> CreateGeometrySnapshot(
        const ImageGrid3DPayload& source, GridGeometry3D geometry)
    {
        try {
            return ImageGrid3DPayload::CreateFromFrozen(
                std::move(geometry), source.GetValueType(), source.GetComponentCount(),
                source.GetValues(), source.GetValidityMask(), source.GetScalarRange(),
                source.GetMetadata());
        }
        catch (...) {
            return {};
        }
    }
    static std::shared_ptr<const ImageGrid3DPayload> CreateMaskSnapshot(
        const ImageGrid3DPayload& source, DataBytes validityMask)
    {
        try {
            return ImageGrid3DPayload::CreateFromFrozen(
                source.GetGeometry(), source.GetValueType(), source.GetComponentCount(),
                source.GetValues(), GetDataBytesSnapshot(validityMask),
                source.GetScalarRange(), source.GetMetadata());
        }
        catch (...) {
            return {};
        }
    }
};

} // namespace DataInternal
