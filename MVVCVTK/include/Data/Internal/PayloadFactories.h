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
// implementation as the VTK path.
namespace DataInternal {

class ImageGridPayloadFactory final {
public:
    static std::shared_ptr<const ImageGrid3DPayload> CreateMaskSnapshot(
        const ImageGrid3DPayload& source, std::vector<std::uint8_t>&& validityMask)
    {
        auto mask = std::make_shared<const std::vector<std::uint8_t>>(
            std::move(validityMask));
        return std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
            source.m_geometry, source.m_valueType, source.m_componentCount,
            source.m_values, std::move(mask), source.m_scalarRange,
            source.m_metadata, ImageGrid3DPayload::SnapshotUse{}));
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
        auto storage = ImageScalarBytes(new ImageScalarStorage(
            owner, owner->data(), owner->size() * sizeof(float)));
        auto result = std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
            source.m_geometry, ImageValueType::Float32, 1, std::move(storage),
            source.m_validityMask, scalarRange, std::move(metadata),
            ImageGrid3DPayload::SnapshotUse{}));
        return result->GetValid() ? result : nullptr;
    }
    static std::shared_ptr<const ImageGrid3DPayload> CreateGeometrySnapshot(
        const ImageGrid3DPayload& source, GridGeometry3D geometry)
    {
        try {
            return std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
                std::move(geometry), source.m_valueType, source.m_componentCount,
                source.m_values, source.m_validityMask, source.m_scalarRange,
                source.m_metadata, ImageGrid3DPayload::SnapshotUse{}));
        }
        catch (...) {
            return {};
        }
    }
    static std::shared_ptr<const ImageGrid3DPayload> CreateMaskSnapshot(
        const ImageGrid3DPayload& source, DataBytes validityMask)
    {
        try {
            return std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
                source.m_geometry, source.m_valueType, source.m_componentCount,
                source.m_values, GetDataBytesSnapshot(validityMask),
                source.m_scalarRange, source.m_metadata,
                ImageGrid3DPayload::SnapshotUse{}));
        }
        catch (...) {
            return {};
        }
    }
};

} // namespace DataInternal
