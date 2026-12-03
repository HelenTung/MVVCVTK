#pragma once

#include "Algorithms/CropGeometry.h"
#include "Host/TrustedDataPort.h"
#include "OrthogonalCropTypes.h"
#include "Render/Contracts/RenderEffect.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

using CropPointFloat3Array = std::array<float, 3>;

// widget 生产、bridge 消费的瞬时交互轴；它与 shader revision、异步导出状态相互独立。
enum class CropInteractionPhase {
    // 当前没有任何交互发生。
    Idle,
    // 已进入可交互区域，但尚未开始真正拖拽。
    Hover,
    // 正在拖拽；bridge 记录最新 world 几何，但阻止 shader 提交和导出。
    Dragging,
    // 一次拖拽刚结束；bridge 消费当前几何，导出也重新允许。
    Released
};

// Host 在 owner thread 从同一图快照捕获的不可拆分快照；正式 ref、binding 与 typed view 一起换代。
struct CropInputSnapshot final {
    DataGraphSnapshot graph;
    std::optional<DataBinding> binding;
    DataSnapshot data;
    CropBoundsDouble6Array inputModelBounds = {};
    VtkImageGridSnapshot image;
    VtkSurfaceMeshSnapshot mesh;
};

struct CropBuildParams final {
    CropDocumentId documentId = 0;
    CropNodeId nodeId = 0;
    CropRequestId requestId = 0;
    DataRevisionRef sourceRevision;
    std::vector<CropOpItem> operations;
    std::size_t nodeCount = 0;
    std::size_t availableRamBytes = 0;
    double meshTolerance = 0.05;
    std::size_t maxCells = 0;
    std::uint32_t maxDepth = 64;
};

// Canonical double predicates are authoritative; rgbaValues is their derived GPU encoding.
struct CropPredicateTable final {
    std::uint32_t schemaVersion = 1;
    std::vector<CropGeometry> geometry;
    std::vector<float> rgbaValues;
    std::size_t operationCount = 0;
};

struct CropShaderPayload final {
    std::uint64_t revision = 0;
    RenderInputStamp sourceStamp;
    std::size_t nodeCount = 0;
    std::shared_ptr<const CropPredicateTable> predicateTable;
    CropNodeId nodeId = 0;
};
