#pragma once

#include "Data/DataPayloads.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Source-only payload factories. The public payload methods are Phase 1
// boundary wrappers; in-tree builders use this factory as the internal truth.
namespace DataInternal {

class ImageGridPayloadFactory final {
public:
    static std::shared_ptr<const ImageGrid3DPayload> CreateMaskSnapshot(
        const ImageGrid3DPayload& source, std::vector<std::uint8_t>&& validityMask);
    static std::shared_ptr<const ImageGrid3DPayload> CreateFloatSnapshot(
        const ImageGrid3DPayload& source, std::unique_ptr<std::vector<float>> values,
        std::array<double, 2> scalarRange, ImageMetadata metadata);
    static std::shared_ptr<const ImageGrid3DPayload> CreateGeometrySnapshot(
        const ImageGrid3DPayload& source, GridGeometry3D geometry);
    static std::shared_ptr<const ImageGrid3DPayload> CreateMaskSnapshot(
        const ImageGrid3DPayload& source, DataBytes validityMask);
};

} // namespace DataInternal
