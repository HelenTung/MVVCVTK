#pragma once
#include "FeatureSupport/WorkLimit.h"
#include "PagedArray.h"

#include "SurfaceRecipe.h"
#include "Host/RoiReadTypes.h"
#include "Data/DataPayloads.h"
#include <functional>
#include <vector>

struct SurfaceSeedTriangle final
{
    std::array<std::uint32_t, 3> vertices{};
};

// 仓内审计信息，不进入公开 generation/API/SPI。
struct SurfaceSeedAudit final {
    std::size_t classificationCacheBytes = 0;
    std::uint64_t classifiedNodeCount = 0;
    std::uint64_t uniformCellCount = 0;
    std::size_t budgetFallbackCount = 0;
    // 本次 BuildMesh 实际用过的最大分类线程数（内部审计，仅测试侧读取）。
    std::uint32_t maxClassificationThreadsUsed = 0;
    // P2 路径标识（内部审计）：稠密边表是否启用/占用字节、请求与生效块深。
    bool denseEdgeActive = false;
    std::size_t denseEdgeBytes = 0;
    std::uint32_t requestedBlockDepth = 0;
    std::uint32_t effectiveBlockDepth = 0;
};

struct SurfaceSeedGrid final
{
    std::array<int, 6> extent{};
    std::array<int, 3> dimensions{};
    std::array<double, 3> origin{};
    std::array<double, 9> indexToModel{}, modelToIndex{};
    const void *values = nullptr;
    double (*readScalar)(const void *, std::size_t) = nullptr;
    const unsigned char *validity = nullptr;
    // 借用请求内不可变的源节点；缺省仍可使用回调 reader。
    const void *scalarValues = nullptr;
    int scalarType = 0;
    const std::array<double, 2> *materialRange = nullptr;
    // 可选 ROI 域覆盖：LocalSurface 传入外扩搜索距离后的平面/包围盒；
    // 缺省空指针表示沿用 roi->GetClipPlanes()/GetBounds()（历史行为）。
    const std::vector<RoiPlane> *roiClipPlanes = nullptr;
    const std::array<double, 6> *roiBounds = nullptr;
    // 请求只能缩小私有配置上限；0 保留原标量扫描，用于回退和数值对照。
    std::size_t classificationCacheLimit = SIZE_MAX;
    SurfaceSeedAudit *audit = nullptr;
    // 仓内故障测试可在可选缓存分配前抛 bad_alloc；缺省不产生额外行为。
    void (*cacheAllocationCheckpoint)(std::size_t) = nullptr;
};

enum class SurfaceSeedStatus
{
    Succeeded,
    Cancelled,
    InvalidInput,
    NoSurface,
    BudgetExceeded
};

class SurfaceSeedBuilder final
{
  public:
    static SurfaceSeedStatus BuildMesh(const SurfaceSeedGrid &grid, double iso,
                                       const RoiReadSnapshot &roi, double haloModel,
                                       std::uint32_t blockDepth, WorkLimit budgetBytes,
                                       const std::function<bool()> &cancelled,
                                       PagedArray<std::array<double, 3>> &points,
                                       PagedArray<SurfaceSeedTriangle> &triangles,
                                       SurfaceExecutionStats &statistics,
                                       // 0=按系统可用物理内存；单元测试传很小的值强制 PagedMap 路径。
                                       std::uint64_t denseEdgesAvailableBytes = 0,
                                       // 内部刷盘策略；默认 Sync 与既有行为一致。
                                       MeshStorage::FlushPolicy flushPolicy =
                                           MeshStorage::FlushPolicy::Sync);
};
