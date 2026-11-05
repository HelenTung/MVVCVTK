#pragma once

#include "Data/DataGraphTypes.h"

#include <cstdint>
#include <string>

// ROI 来源是只读派生信息，不进入 RoiMetadata/RoiRequest 等既有持久结构。
enum class RoiSourceKind : std::uint8_t {
    Unknown = 0,
    Manual = 1,
    Crop = 2,
    Surface = 3,
    Part = 4,
    Alignment = 5,
    Gap = 6
};

struct RoiSourceInfo final {
    RoiSourceKind kind = RoiSourceKind::Unknown;
    // ROI definition.source；未知或缺失时保持默认 0。
    DataRevisionRef sourceRevision{};
    // 数据图 provenance 原文，仅作证据；未知时为空。
    std::string producerId;
    std::string operationId;
};
