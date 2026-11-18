#include "FeatureSupport/WorkLimit.h"
#include "SurfaceSeedBuilder.h"
#include "SurfaceCpuSampling.h"

#include <vtkMarchingCubesTriangleCases.h>
#include <vtkType.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <map>
#include <tuple>
#include <type_traits>
#include <cstring>
#include <unordered_map>
#include <Windows.h>

#ifndef MVVCVTK_SURFACE_SEED_CACHE_BYTES
#define MVVCVTK_SURFACE_SEED_CACHE_BYTES 0
#endif

namespace
{
using Point = std::array<double, 3>;
constexpr int corners[8][3] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
                               {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
// 与锁定 VTK 9.4.2 MC case 表一致的边编号，10/11 的顺序不可套其他库。
constexpr int edges[12][2] = {{0, 1}, {1, 2}, {3, 2}, {0, 3}, {4, 5}, {5, 6},
                              {7, 6}, {4, 7}, {0, 4}, {1, 5}, {3, 7}, {2, 6}};

// H1 确定性：同一条体素边可被相邻单元以相反端点顺序访问；插值统一按
// 字典序较小的端点作为起点，使 fraction/位置与访问方向无关。
bool IsIndexLess(const Point &lhs, const Point &rhs)
{
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (lhs[axis] < rhs[axis]) return true;
        if (lhs[axis] > rhs[axis]) return false;
    }
    return false;
}

// 诊断开关：默认关闭，只有显式设置 MVVCVTK_SURFACE_DIAGNOSTICS=1 时才产生额外统计/输出。
bool GetDiagnosticsEnabled()
{
    char value[8]{};
    return GetEnvironmentVariableA("MVVCVTK_SURFACE_DIAGNOSTICS", value, sizeof(value)) == 1 &&
        value[0] == '1';
}

Point ToModel(const SurfaceSeedGrid &grid, const Point &index)
{
    Point point = grid.origin;
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            point[r] += grid.indexToModel[r * 3 + c] * index[c];
    return point;
}
Point ToIndex(const SurfaceSeedGrid &grid, const Point &point)
{
    Point index{};
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            index[r] += grid.modelToIndex[r * 3 + c] * (point[c] - grid.origin[c]);
    return index;
}
std::size_t GetIndex(const SurfaceSeedGrid &grid, const int x, const int y, const int z)
{
    return (static_cast<std::size_t>(z - grid.extent[4]) * grid.dimensions[1] + (y - grid.extent[2])) *
               grid.dimensions[0] +
           (x - grid.extent[0]);
}
std::optional<std::size_t> GetWorkingEstimate(const std::size_t pointCount,
                                            const std::size_t triangleCount,
                                            const std::size_t extraBytes = 0)
{
    // 同时覆盖 edge/clip 映射、组件、原/新网格、records 和发布载荷的保守估算。
    constexpr std::size_t perPoint = 8 * sizeof(Point) + 4 * sizeof(SurfacePointRecord) + 256;
    constexpr std::size_t perTriangle = 8 * sizeof(SurfaceSeedTriangle) + 256;
    constexpr std::size_t fixed = 64 * 1024;
    if (extraBytes > SIZE_MAX - fixed) return {};
    const auto base = fixed + extraBytes;
    if (pointCount > UINT32_MAX || pointCount > (SIZE_MAX - base) / perPoint ||
        triangleCount > (SIZE_MAX - base - pointCount * perPoint) / perTriangle) return {};
    // 固定窗口覆盖 seed/组件/法向/输出文件和排序工作区；逻辑文件字节不作为 RAM 计费。
    return base + std::min(pointCount*perPoint,std::size_t(192)*1024*1024)
        + std::min(triangleCount*perTriangle,std::size_t(96)*1024*1024);
}
bool GetBudget(const std::size_t pointCount, const std::size_t triangleCount, const WorkLimit budget,
               SurfaceExecutionStats &stats)
{
    (void)budget;
    const auto estimate = GetWorkingEstimate(pointCount, triangleCount);
    if (!estimate) return false;
    stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes, *estimate);
    // 后备数组的逻辑总量不是 RAM 工作区；索引/字节溢出仍在上面拒绝。
    // 目标工作集只影响可重建缓存，不拒绝可表示的完整结果。
    return true;
}

SurfaceSeedStatus ClipMesh(const std::vector<RoiPlane> &planes, const WorkLimit budget,
                           const std::function<bool()> &cancelled, PagedArray<Point> &points,
                           PagedArray<SurfaceSeedTriangle> &triangles, SurfaceExecutionStats &stats,
                           const MeshStorage::FlushPolicy flushPolicy)
{
    PagedMap<std::array<std::uint32_t,3>,std::uint32_t,PagedArrayHash<std::uint32_t,3>> intersections({},flushPolicy);
    PagedArray<SurfaceSeedTriangle> clipped;
    std::vector<std::uint32_t> polygon, next;
    polygon.reserve(10);
    next.reserve(10);
    for (std::size_t t = 0; t < triangles.size(); ++t)
    {
        if ((t & 255U) == 0 && cancelled && cancelled())
            return SurfaceSeedStatus::Cancelled;
        polygon.assign(triangles[t].vertices.begin(), triangles[t].vertices.end());
        for (unsigned plane = 0; plane < planes.size() && polygon.size() >= 3; ++plane)
        {
            const auto& clipping = planes[plane];
            const auto distance = [&](std::uint32_t id) {
                double value = 0;
                for (unsigned axis = 0; axis < 3; ++axis)
                    value += (points[id][axis] - clipping.origin[axis]) * clipping.normal[axis];
                return value;
            };
            next.clear();
            for (std::size_t i = 0; i < polygon.size(); ++i)
            {
                const auto a = polygon[i], b = polygon[(i + 1) % polygon.size()];
                const auto da = distance(a), db = distance(b);
                if (da >= 0)
                    next.push_back(a);
                if ((da < 0) == (db < 0) || da == 0 || db == 0)
                    continue;
                const auto low = std::min(a, b), high = std::max(a, b);
                const std::array<std::uint32_t,3> key{low,high,plane};
                auto found = intersections.Find(key);
                if (!found)
                {
                    if (!GetBudget(points.size() + 1, triangles.size() + clipped.size(), budget, stats))
                        return SurfaceSeedStatus::BudgetExceeded;
                    // canonical low/high 的端点和浮点表达式不变，复用当前边已算出的距离。
                    const double dLow = low==a?da:db, dHigh = high==b?db:da;
                    const double fraction = dLow / (dLow - dHigh);
                    Point point{};
                    for (unsigned c = 0; c < 3; ++c)
                        point[c] = points[low][c] + fraction * (points[high][c] - points[low][c]);
                    double residual = 0, normal2 = 0;
                    for (unsigned c = 0; c < 3; ++c) {
                        residual += (point[c] - clipping.origin[c]) * clipping.normal[c];
                        normal2 += clipping.normal[c] * clipping.normal[c];
                    }
                    if (!std::isfinite(normal2) || normal2 <= 0) return SurfaceSeedStatus::InvalidInput;
                    for (unsigned c = 0; c < 3; ++c)
                        point[c] -= residual * clipping.normal[c] / normal2;
                    const auto id = static_cast<std::uint32_t>(points.size());
                    points.push_back(point);
                    found = intersections.Insert(key, id);
                }
                next.push_back(*found);
            }
            polygon.swap(next);
        }
        for (std::size_t i = 1; i + 1 < polygon.size(); ++i)
        {
            if (polygon[0] == polygon[i] || polygon[i] == polygon[i + 1] || polygon[0] == polygon[i + 1])
                continue;
            if (!GetBudget(points.size(), triangles.size() + clipped.size() + 1, budget, stats))
                return SurfaceSeedStatus::BudgetExceeded;
            clipped.push_back({{polygon[0], polygon[i], polygon[i + 1]}});
        }
    }
    triangles = std::move(clipped);
    return triangles.empty() ? SurfaceSeedStatus::NoSurface : SurfaceSeedStatus::Succeeded;
}
std::uint64_t GetAvailablePhysicalBytes()
{
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    return GlobalMemoryStatusEx(&memory) ? memory.ullAvailPhys : 0;
}

// 稠密边表：按 (y,x,axis) 的相对索引直接定位，代际标记等价于逐层清空。// 键、插入顺序与 PagedMap 完全一致，因此点编号与结果逐位不变；只在预算与可用内存允许时启用。
class DenseEdgeLayers final {
public:
    static constexpr std::size_t axisCount = 4;
    static std::size_t GetBytes(std::size_t width, std::size_t height) noexcept {
        if (!width || !height || height > SIZE_MAX / axisCount / width) return 0;
        const auto entries = width * height * axisCount;
        // 每项两层共 16 B（stamp+id 各 4 B，两份层表）。
        if (entries > SIZE_MAX / 16U) return 0;
        return entries * 16U;
    }
    bool Reset(const std::size_t width, const std::size_t height, const std::size_t byteLimit)
    {
        const auto bytes = GetBytes(width, height);
        if (!bytes || bytes > byteLimit) return false;
        const auto entries = width * height * axisCount;
        try {
            for (auto& layer : m_layers) {
                layer.stamps.assign(entries, 0);
                layer.ids.assign(entries, 0);
                layer.generation = 1;
            }
        } catch (const std::bad_alloc&) {
            Release();
            return false;
        }
        m_entries = entries;
        return true;
    }
    void Release() noexcept
    {
        for (auto& layer : m_layers) {
            std::vector<std::uint32_t>().swap(layer.stamps);
            std::vector<std::uint32_t>().swap(layer.ids);
            layer.generation = 1;
        }
        m_entries = 0;
    }
    bool IsActive() const noexcept { return m_entries != 0; }
    std::size_t GetBytes() const noexcept
    {
        return m_entries * 2U * sizeof(std::uint32_t) * 2U;
    }
    void NextGeneration(const std::size_t layer) noexcept
    {
        auto& current = m_layers[layer];
        if (++current.generation == 0) {
            std::fill(current.stamps.begin(), current.stamps.end(), 0);
            current.generation = 1;
        }
    }
    // 0=未命中、1=命中、-1=越界（调用方必须按错误处理，不能当成新边继续）。
    int Find(const std::size_t layer, const std::uint64_t key, std::uint32_t& id) const noexcept
    {
        if (key >= m_entries) return -1;
        const auto& current = m_layers[layer];
        if (current.stamps[key] != current.generation) return 0;
        id = current.ids[key];
        return 1;
    }
    // 1=插入成功、0=已存在、-1=越界。
    int Insert(const std::size_t layer, const std::uint64_t key, const std::uint32_t id) noexcept
    {
        if (key >= m_entries) return -1;
        auto& current = m_layers[layer];
        if (current.stamps[key] == current.generation) return 0;
        current.stamps[key] = current.generation;
        current.ids[key] = id;
        return 1;
    }
private:
    struct Layer final {
        std::vector<std::uint32_t> stamps;
        std::vector<std::uint32_t> ids;
        std::uint32_t generation = 1;
    };
    std::array<Layer, 2> m_layers;
    std::size_t m_entries = 0;
};

template <bool HasMask, class ScalarReader>
SurfaceSeedStatus BuildSeedMesh(
    const SurfaceSeedGrid &grid, const double iso,
    const RoiReadSnapshot &roi, const double haloModel, const std::uint32_t blockDepth,
    const WorkLimit budget, const std::function<bool()> &cancelled, PagedArray<Point> &points,
    PagedArray<SurfaceSeedTriangle> &triangles, SurfaceExecutionStats &stats,
    const ScalarReader &readScalar, const std::uint64_t denseEdgesAvailableBytes,
    const MeshStorage::FlushPolicy flushPolicy)
{
    const auto started = std::chrono::steady_clock::now();
    const bool diagnostics = GetDiagnosticsEnabled();
    std::atomic<std::uint64_t> diagCreated{0}, diagReversed{0}, diagDedup{0};
    if ((!grid.scalarValues && (!grid.values || !grid.readScalar)) ||
        !blockDepth || !points.empty() || !triangles.empty())
        return SurfaceSeedStatus::InvalidInput;
    if (!GetBudget(0, 0, budget, stats))
        return SurfaceSeedStatus::BudgetExceeded;
    std::vector<RoiPlane> planes;
    if (roi) {
        auto clip = roi->GetClipPlanes();
        if (clip.error != RoiError::None) return SurfaceSeedStatus::InvalidInput;
        planes = std::move(clip.planes);
    }
    std::array<int, 6> range = grid.extent;
    if (roi)
    {
        const auto roiBounds = roi->GetBounds();
        std::array<double, 6> bounds{DBL_MAX, -DBL_MAX, DBL_MAX, -DBL_MAX, DBL_MAX, -DBL_MAX};
        for (unsigned i = 0; i < 8; ++i)
        {
            const auto index =
                ToIndex(grid, {roiBounds[(i & 1) ? 1 : 0], roiBounds[(i & 2) ? 3 : 2], roiBounds[(i & 4) ? 5 : 4]});
            for (unsigned a = 0; a < 3; ++a)
            {
                bounds[a * 2] = std::min(bounds[a * 2], index[a]);
                bounds[a * 2 + 1] = std::max(bounds[a * 2 + 1], index[a]);
            }
        }
        for (unsigned a = 0; a < 3; ++a)
        {
            const double norm = std::hypot(grid.modelToIndex[a * 3], grid.modelToIndex[a * 3 + 1],
                                           grid.modelToIndex[a * 3 + 2]);
            const double halo = std::ceil(norm * haloModel) + 2;
            const auto low = std::max(double(grid.extent[a * 2]), std::floor(bounds[a * 2] - halo));
            const auto high = std::min(double(grid.extent[a * 2 + 1]), std::ceil(bounds[a * 2 + 1] + halo));
            if (!std::isfinite(low) || !std::isfinite(high) || low >= high)
                return SurfaceSeedStatus::NoSurface;
            range[a * 2] = static_cast<int>(low);
            range[a * 2 + 1] = static_cast<int>(high);
        }
    }
    stats.processedExtent = range;
    const auto nodeWidth = std::size_t(std::int64_t(range[1]) - range[0] + 1);
    const auto nodeHeight = std::size_t(std::int64_t(range[3]) - range[2] + 1);
    const auto planeNodes = nodeWidth * nodeHeight;
    std::array<std::vector<unsigned char>, 2> nodeTags;   // 回退：两层滚动缓存
    std::vector<unsigned char> blockTags;                 // 批量：一个 block 的 depth+1 个平面
    std::vector<unsigned char> carryPlane;                // 块边界平面，避免重复分类
    std::size_t cacheBytes = 0;
    char setting[8]{};
    const bool disabled = GetEnvironmentVariableA("MVVCVTK_SURFACE_SEED_CACHE", setting, sizeof(setting)) == 1 &&
                          setting[0] == '0';
    const auto cacheLimit = std::min<std::size_t>(MVVCVTK_SURFACE_SEED_CACHE_BYTES,
                                                 grid.classificationCacheLimit);
    // 批量路径：一次线程池调用算完 blockDepth+1 个平面；放不下时回退两层滚动缓存。
    // 按缓存预算自适应块深：块缓冲 blockDepth+1 层 + 边界平面 1 层，共 blockDepth+2 层。
    // 用户目标 min(seedBlockDepth, budget/planeBytes-1)；现有布局多一个边界平面，
    // 因此取 planesFit-2，保证 totalBytes <= cacheLimit 后再分配。
    const std::size_t planeBytes = planeNodes; // 每节点 1 字节 tag
    const auto planesFit = planeBytes ? cacheLimit / planeBytes : 0;
    const auto adaptiveDepth = planesFit > 2 ? planesFit - 2 : 0;
    // 块循环必须以正步长推进；预算为 0 时退化为 1 层块，仍由下面的 totalBytes 检查决定是否批量。
    const auto effectiveBlockDepth = static_cast<std::uint32_t>(
        std::max<std::size_t>(1, std::min<std::size_t>(blockDepth, adaptiveDepth)));
    if (grid.audit) {
        grid.audit->requestedBlockDepth = blockDepth;
        grid.audit->effectiveBlockDepth = effectiveBlockDepth;
    }
    const std::size_t blockPlanes = std::size_t(effectiveBlockDepth) + 1;
    // 常驻 = 块缓冲(blockPlanes) + 边界平面(1)；资格、限额、估算与审计都按总数计。
    const bool batchSizeValid = effectiveBlockDepth >= 1 && planeNodes && blockPlanes < SIZE_MAX &&
        blockPlanes + 1 <= SIZE_MAX / planeNodes;
    const auto totalPlanes = blockPlanes + 1;
    const auto totalBytes = batchSizeValid ? totalPlanes * planeNodes : 0;
    bool batchAttempted = false;
    if (grid.scalarValues && !disabled && batchSizeValid && totalBytes <= cacheLimit) {
        const auto estimate = GetWorkingEstimate(0, 0, totalBytes);
        if (estimate && *estimate <= budget) {
            batchAttempted = true;
            try {
                // 与滚动缓存一致：两次可选分配检查点，失败即放弃缓存并回退原读取窗口。
                if (grid.cacheAllocationCheckpoint) grid.cacheAllocationCheckpoint(blockPlanes * planeNodes);
                blockTags.resize(blockPlanes * planeNodes);
                if (grid.cacheAllocationCheckpoint) grid.cacheAllocationCheckpoint(planeNodes);
                carryPlane.resize(planeNodes);
                cacheBytes = totalBytes;
                stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes, *estimate);
                if (grid.audit) grid.audit->classificationCacheBytes = totalBytes;
            } catch (const std::bad_alloc &) {
                std::vector<unsigned char>().swap(blockTags);
                std::vector<unsigned char>().swap(carryPlane);
                cacheBytes = 0;
            } catch (const std::length_error &) {
                // 极端尺寸的 resize 可能抛 length_error；与 bad_alloc 同样放弃缓存、回退原读取窗口。
                std::vector<unsigned char>().swap(blockTags);
                std::vector<unsigned char>().swap(carryPlane);
                cacheBytes = 0;
            }
        }
    }
    if (!batchAttempted && grid.scalarValues && !disabled && nodeWidth <= SIZE_MAX / nodeHeight &&
        planeNodes <= cacheLimit / 2) {
        const auto bytes = planeNodes * 2;
        const auto estimate = GetWorkingEstimate(0, 0, bytes);
        if (estimate && *estimate <= budget) {
            try {
                if (grid.cacheAllocationCheckpoint) grid.cacheAllocationCheckpoint(bytes / 2);
                nodeTags[0].resize(bytes / 2);
                stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes,
                                                      *GetWorkingEstimate(0, 0, bytes / 2));
                if (grid.cacheAllocationCheckpoint) grid.cacheAllocationCheckpoint(bytes / 2);
                nodeTags[1].resize(bytes / 2);
                cacheBytes = bytes;
                stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes, *estimate);
                if (grid.audit) grid.audit->classificationCacheBytes = bytes;
            } catch (const std::bad_alloc &) {
                std::vector<unsigned char>().swap(nodeTags[0]);
                std::vector<unsigned char>().swap(nodeTags[1]);
            } catch (const std::length_error &) {
                std::vector<unsigned char>().swap(nodeTags[0]);
                std::vector<unsigned char>().swap(nodeTags[1]);
            }
        }
    }
    const auto releaseCache = [&] {
        // 批量块缓冲正在被当前 block 使用，运行中不释放；结束时统一释放。
        if (blockTags.empty()) {
            std::vector<unsigned char>().swap(nodeTags[0]);
            std::vector<unsigned char>().swap(nodeTags[1]);
            cacheBytes = 0;
        }
    };
    // 稠密边表：扫描前一次性选择路径（运行中不切换，保证已有 edge→pointId 映射不丢失）。
    // 常驻字节同时受可用物理内存（1/8）与调用方工作上限约束。
    DenseEdgeLayers denseEdges;
    {
        const auto available = denseEdgesAvailableBytes ? denseEdgesAvailableBytes
                                                        : GetAvailablePhysicalBytes();
        // 与现有工作量估算同一口径：扣掉已分配的标签缓存后，剩余工作上限再限制边表。
        const auto remaining = budget - cacheBytes;
        const auto limit = remaining.GetBound(std::min<std::size_t>(
            std::size_t(256) * 1024U * 1024U,
            available ? static_cast<std::size_t>(available / 8U) : std::size_t(0)));
        (void)denseEdges.Reset(nodeWidth, nodeHeight, limit);
    }
    const std::size_t edgeTableBytes = denseEdges.IsActive() ? denseEdges.GetBytes() : 0;
    if (grid.audit) {
        grid.audit->denseEdgeActive = denseEdges.IsActive();
        grid.audit->denseEdgeBytes = edgeTableBytes;
    }
    if (edgeTableBytes) {
        const auto estimate = GetWorkingEstimate(0, 0, cacheBytes + edgeTableBytes);
        if (estimate) stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes, *estimate);
    }
    // 分类计划在 BuildMesh 外层取一次；按块批量与滚动回退都沿用它。
    const auto cpuPlan = SurfaceCpu::GetCpuSamplingPlan();
    bool releaseBatchAfterBlock = false;
    const auto meshBudget = [&](std::size_t pointCount, std::size_t triangleCount) {
        if (cacheBytes) {
            const auto estimate = GetWorkingEstimate(pointCount, triangleCount, cacheBytes + edgeTableBytes);
            if (estimate && (DataArrayStorage::GetCurrent() || *estimate <= budget)) {
                stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes, *estimate);
                return true;
            }
            // 批量块缓冲正被当前 block 使用：本块扫描完后释放，下一块起恢复原读取窗口。
            if (!blockTags.empty()) {
                releaseBatchAfterBlock = true;
                return GetBudget(pointCount, triangleCount, budget, stats);
            }
            // 可选缓存不能使原本可完成的网格因预算被拒绝；下一格恢复原读取窗口。
            releaseCache();
            if (grid.audit) ++grid.audit->budgetFallbackCount;
        }
        const auto estimate = GetWorkingEstimate(pointCount, triangleCount, edgeTableBytes);
        if (estimate) stats.estimatedWorkingBytes = std::max(stats.estimatedWorkingBytes, *estimate);
        return GetBudget(pointCount, triangleCount, budget, stats);
    };
    const auto fillTags = [&](std::size_t layer, int z) {
        std::size_t checked = 0, offset = 0;
        for (std::int64_t y = range[2]; y <= range[3]; ++y) {
            if (cancelled && cancelled()) return false;
            for (std::int64_t x = range[0]; x <= range[1]; ++x, ++offset) {
                if ((checked++ & 1023U) == 0 && cancelled && cancelled()) return false;
                const auto index = GetIndex(grid, static_cast<int>(x), static_cast<int>(y), z);
                const auto value = readScalar(index);
                const bool invalid = (HasMask && !grid.validity[index]) || !std::isfinite(value);
                nodeTags[layer][offset] = static_cast<unsigned char>((value >= iso ? 1U : 0U) |
                                                                     (invalid ? 2U : 0U));
                if (grid.audit) ++grid.audit->classifiedNodeCount;
            }
        }
        return true;
    };
    // D1：Float32 分类快路径。原语义是 value=double(f)，存在 materialRange 且 f 有限时
    // 先 clamp(value, lo, hi)，再与 double iso 比较。只有 lo < iso < hi 时才启用快路径：
    // 此时 clamp 不可能改变“>= iso”的真值（低于 lo 钳到 lo<iso，高于 hi 钳到 hi>iso，
    // 区间内不变）。比较用“不小于 iso 的最小 float” isoCeil：对任意 float f（含 ±Inf），
    // (double)f >= iso 与 f >= isoCeil 完全等价，NaN 同为 false；iso 本身不降精度。
    // 快路径只省每节点重复的 GetIndex 乘加、double 转换、isfinite/clamp 与行内指针重算；
    // 不改变标签、不改变插值 reader，也不改变 MC 扫描。
    const bool classifyFloatFast = grid.scalarType == VTK_FLOAT && grid.scalarValues != nullptr &&
        std::isfinite(iso) &&
        std::abs(iso) <= static_cast<double>(std::numeric_limits<float>::max()) &&
        (!grid.materialRange ||
         ((*grid.materialRange)[0] < iso && iso < (*grid.materialRange)[1]));
    const float *classifyFloatValues = classifyFloatFast
        ? static_cast<const float *>(grid.scalarValues) : nullptr;
    float classifyIsoCeil = 0.0F;
    if (classifyFloatFast) {
        classifyIsoCeil = static_cast<float>(iso);
        // 最近舍入可能落到 iso 下方，此时上取一个 float 才是最小 >= iso 的 float。
        if (!(static_cast<double>(classifyIsoCeil) >= iso))
            classifyIsoCeil = std::nextafterf(classifyIsoCeil,
                std::numeric_limits<float>::infinity());
    }
    // 批量分类：一次线程池调用算完 [block, end] 的 depth+1 个平面（end 为块末平面序号）。
    // skipFirst=true 时第一平面沿用上一块保存的边界平面，每个节点只分类一次。
    const auto fillBlockTags = [&](const std::int64_t block, const std::int64_t end,
                                   const bool skipFirst) {
        const auto planeOffset = skipFirst ? std::size_t(1) : std::size_t(0);
        const auto planeCount = std::size_t(end - block) + 1 - planeOffset;
        const auto totalNodes = planeCount * planeNodes;
        // fillRange 使用块缓冲下标；skipFirst 时从第二平面开始写。
        const auto baseIndex = planeOffset * planeNodes;
        const auto fillRange = [&](std::size_t begin, std::size_t finish, std::uint64_t& classified) {
            auto index = baseIndex + begin;
            const auto finishIndex = baseIndex + finish;
            while (index < finishIndex) {
                if (cancelled && cancelled()) return false;
                const auto plane = index / planeNodes;
                const auto planeStart = plane * planeNodes;
                const auto planeEnd = std::min<std::size_t>(planeStart + planeNodes, finishIndex);
                const auto row = (index - planeStart) / nodeWidth;
                const auto rowStart = planeStart + row * nodeWidth;
                const auto rowEnd = std::min<std::size_t>(rowStart + nodeWidth, planeEnd);
                const auto y = range[2] + static_cast<std::int64_t>(row);
                const auto z = static_cast<int>(block + static_cast<std::int64_t>(plane));
                const auto rowFirst = index;
                const auto rowCount = rowEnd - rowFirst;
                if (classifyFloatFast) {
                    // 行首只算一次 GetIndex；x 在源数组内连续，逐节点用指针偏移。
                    const auto x0 = range[0] + static_cast<std::int64_t>(rowFirst - rowStart);
                    const auto rowBase = GetIndex(grid, static_cast<int>(x0), static_cast<int>(y), z);
                    const float *source = classifyFloatValues + rowBase;
                    unsigned char *target = blockTags.data() + rowFirst;
                    // 每 1024 个节点检查一次取消；内层块不再带逐节点分支，
                    // 便于编译器对连续的 float 比较/标签写入做向量化。
                    for (std::size_t offset = 0; offset < rowCount;) {
                        if (cancelled && cancelled()) return false;
                        const auto chunk = std::min<std::size_t>(1024, rowCount - offset);
                        if constexpr (HasMask) {
                            const unsigned char *mask = grid.validity + rowBase + offset;
                            for (std::size_t index = 0; index < chunk; ++index) {
                                const auto value = source[offset + index];
                                target[offset + index] = static_cast<unsigned char>(
                                    (value >= classifyIsoCeil ? 1U : 0U) |
                                    ((!std::isfinite(value) || !mask[index]) ? 2U : 0U));
                            }
                        } else {
                            for (std::size_t index = 0; index < chunk; ++index) {
                                const auto value = source[offset + index];
                                target[offset + index] = static_cast<unsigned char>(
                                    (value >= classifyIsoCeil ? 1U : 0U) |
                                    (!std::isfinite(value) ? 2U : 0U));
                            }
                        }
                        offset += chunk;
                    }
                    classified += rowCount;
                    index = rowEnd;
                    continue;
                }
                std::size_t checked = 0;
                for (auto node = rowFirst; node < rowEnd; ++node) {
                    if ((checked++ & 1023U) == 0 && cancelled && cancelled()) return false;
                    const auto x = range[0] + static_cast<std::int64_t>(node - rowStart);
                    const auto nodeIndex = GetIndex(grid, static_cast<int>(x), static_cast<int>(y), z);
                    const auto value = readScalar(nodeIndex);
                    const bool invalid = (HasMask && !grid.validity[nodeIndex]) || !std::isfinite(value);
                    blockTags[node] = static_cast<unsigned char>((value >= iso ? 1U : 0U) |
                                                                 (invalid ? 2U : 0U));
                    ++classified;
                }
                index = rowEnd;
            }
            return true;
        };
        constexpr std::size_t maxBlocks = sizeof(KAFFINITY) * CHAR_BIT / 2;
        std::array<std::uint64_t, maxBlocks> blockCounts{};
        std::atomic<std::size_t> nextBlock{0};
        std::atomic<bool> failed{false};
        unsigned usedThreads = 1;
        if (cpuPlan.threadLimit > 1) {
            try {
                usedThreads = SurfaceCpu::RunPooledPointSampling(totalNodes, cpuPlan.threadLimit, cancelled,
                    [&](std::size_t begin, std::size_t finish) {
                        if (failed.load()) return;
                        const auto slot = nextBlock.fetch_add(1);
                        if (slot >= blockCounts.size() || !fillRange(begin, finish, blockCounts[slot]))
                            failed.store(true);
                    });
            } catch (const SurfaceCpu::SurfaceCancelled&) {
                return false;
            }
        } else {
            if (!fillRange(0, totalNodes, blockCounts[0])) return false;
        }
        if (failed.load()) return false;
        if (grid.audit) {
            grid.audit->maxClassificationThreadsUsed = std::max(
                grid.audit->maxClassificationThreadsUsed, static_cast<std::uint32_t>(usedThreads));
            std::uint64_t classified = 0;
            for (std::size_t blockIndex = 0; blockIndex < maxBlocks; ++blockIndex)
                classified += blockCounts[blockIndex];
            grid.audit->classifiedNodeCount += classified;
        }
        return true;
    };
    const auto countUniformCells = [&](std::size_t count) {
        while (count) {
            const auto offset = stats.scannedCellCount & 1023U;
            if (!offset) {
                ++stats.scannedCellCount;
                --count;
                if (cancelled && cancelled()) return false;
            } else {
                const auto step = std::min<std::size_t>(count, 1024U - offset);
                stats.scannedCellCount += step;
                count -= step;
            }
        }
        return true;
    };
    {
        // 两层只做查找/插入，输出仍按原单元/MC 边顺序创建。
        std::array<PagedMap<std::uint64_t,std::uint32_t>,2> edgeLayers{
            PagedMap<std::uint64_t,std::uint32_t>({},flushPolicy),
            PagedMap<std::uint64_t,std::uint32_t>({},flushPolicy)};
        const auto *cases = vtkMarchingCubesTriangleCases::GetCases();
        // 临时计时探针（仅本地定位，不合入）。
        double totalFillMs = 0, totalScanMs = 0;
        std::uint64_t batchBlocks = 0;
        // F1：块级并行扫描。每块使用局部标签/edge map/输出，按块序用全局 edge→vertex
        // 重映射合并；边界重复顶点在合并时复用先出现块的 ID，保持串行创建顺序。
        struct ParallelEdgeKey final {
            std::int64_t z = 0;
            std::uint64_t key = 0;
            bool operator==(const ParallelEdgeKey &other) const noexcept {
                return z == other.z && key == other.key;
            }
        };
        struct ParallelEdgeKeyHash final {
            std::size_t operator()(const ParallelEdgeKey &value) const noexcept {
                return std::hash<std::int64_t>{}(value.z) ^
                    (std::hash<std::uint64_t>{}(value.key) << 1);
            }
        };
        struct ParallelBlockResult final {
            bool isOk = false;
            std::vector<Point> points;
            std::vector<SurfaceSeedTriangle> triangles;
            std::vector<ParallelEdgeKey> pointKeys;
            std::uint64_t scanned = 0, skipped = 0, uniform = 0;
        };
        const auto runParallelBlockScan = [&]() -> bool {
            const auto blockCount = std::size_t(
                (range[5] - range[4] + std::int64_t(effectiveBlockDepth) - 1) /
                std::int64_t(effectiveBlockDepth));
            // 仅无缓存、无预算回退压力且块数足够大的路径走并行；其余保持原串行语义。
            if (blockCount < 8) return false;
            std::vector<ParallelBlockResult> results(blockCount);
            std::atomic<bool> failed{false};
            const auto countUniformParallel = [&](ParallelBlockResult &result, std::size_t count) {
                while (count) {
                    const auto offset = result.scanned & 1023U;
                    if (!offset) {
                        ++result.scanned;
                        --count;
                        if (cancelled && cancelled()) return false;
                    } else {
                        const auto step = std::min<std::size_t>(count, 1024U - offset);
                        result.scanned += step;
                        count -= step;
                    }
                }
                return true;
            };
            const auto scanParallelBlock = [&](ParallelBlockResult &result,
                                               const std::int64_t block, const std::int64_t end) {
                const auto planeCount = std::size_t(end - block) + 1;
                std::vector<unsigned char> tags(planeCount * planeNodes);
                for (std::size_t plane = 0; plane < planeCount; ++plane) {
                    const auto z = block + static_cast<std::int64_t>(plane);
                    for (std::int64_t y = range[2]; y <= range[3]; ++y) {
                        for (std::int64_t x = range[0]; x <= range[1]; ++x) {
                            if (cancelled && cancelled()) return false;
                            const auto index = GetIndex(grid, static_cast<int>(x),
                                static_cast<int>(y), static_cast<int>(z));
                            const auto value = readScalar(index);
                            const bool invalid = (HasMask && !grid.validity[index]) ||
                                !std::isfinite(value);
                            tags[plane * planeNodes +
                                 std::size_t(y - range[2]) * nodeWidth +
                                 std::size_t(x - range[0])] =
                                static_cast<unsigned char>((value >= iso ? 1U : 0U) |
                                    (invalid ? 2U : 0U));
                        }
                    }
                }
                std::unordered_map<ParallelEdgeKey, std::uint32_t, ParallelEdgeKeyHash> edgeMap;
                for (std::int64_t zz = block; zz < end; ++zz) {
                    const auto *lowerTags = tags.data() +
                        std::size_t(zz - block) * planeNodes;
                    const auto *upperTags = lowerTags + planeNodes;
                    for (std::int64_t yy = range[2]; yy < range[3]; ++yy) {
                        if (cancelled && cancelled()) return false;
                        std::array<double, 8> scalar{};
                        unsigned invalidCorners = 0, code = 0;
                        bool scalarReady = false;
                        for (std::int64_t xx = range[0]; xx < range[1]; ++xx) {
                            const bool shifted = xx != range[0];
                            const auto x = std::size_t(xx - range[0]);
                            const auto y = std::size_t(yy - range[2]);
                            const auto base = y * nodeWidth + x;
                            constexpr auto runCells = sizeof(std::uint64_t);
                            if (std::uint64_t(range[1] - xx) >= runCells) {
                                const auto *a = lowerTags + base;
                                const auto *b = a + nodeWidth;
                                const auto *c = upperTags + base;
                                const auto *d = c + nodeWidth;
                                const auto tag = a[0];
                                bool uniform = tag <= 1;
                                const auto pattern = tag ? UINT64_C(0x0101010101010101) : UINT64_C(0);
                                for (const auto *row : {a,b,c,d}) {
                                    std::uint64_t word = 0;
                                    std::memcpy(&word, row, sizeof(word));
                                    uniform = uniform && word == pattern && row[runCells] == tag;
                                }
                                if (uniform) {
                                    const auto before = result.scanned;
                                    if (!countUniformParallel(result, runCells)) return false;
                                    if (grid.audit)
                                        result.uniform += result.scanned - before;
                                    code = tag ? 255U : 0U;
                                    invalidCorners = 0;
                                    scalarReady = false;
                                    xx += runCells - 1;
                                    continue;
                                }
                            }
                            if ((result.scanned++ & 1023U) == 0 && cancelled && cancelled())
                                return false;
                            if (shifted) {
                                invalidCorners = ((invalidCorners & 0x22U) >> 1) |
                                                 ((invalidCorners & 0x44U) << 1);
                                code = ((code & 0x22U) >> 1) | ((code & 0x44U) << 1);
                            } else { invalidCorners = 0; code = 0; }
                            for (unsigned corner = 0; corner < 8; ++corner) {
                                if (shifted && (corner == 0 || corner == 3 || corner == 4 || corner == 7))
                                    continue;
                                const auto tag = (corners[corner][2] ? upperTags : lowerTags)[
                                    base + corners[corner][1] * nodeWidth + corners[corner][0]];
                                if (tag & 2U) invalidCorners |= 1U << corner;
                                if (tag & 1U) code |= 1U << corner;
                            }
                            if (invalidCorners || cases[code].edges[0] < 0) {
                                scalarReady = false;
                                if (invalidCorners) ++result.skipped;
                                continue;
                            }
                            const bool reuse = scalarReady && shifted;
                            if (reuse) {
                                scalar[0]=scalar[1];scalar[3]=scalar[2];
                                scalar[4]=scalar[5];scalar[7]=scalar[6];
                            }
                            for (unsigned corner = 0; corner < 8; ++corner) {
                                if (reuse && (corner == 0 || corner == 3 || corner == 4 || corner == 7))
                                    continue;
                                scalar[corner] = readScalar(GetIndex(grid,
                                    static_cast<int>(xx) + corners[corner][0],
                                    static_cast<int>(yy) + corners[corner][1],
                                    static_cast<int>(zz) + corners[corner][2]));
                            }
                            scalarReady = true;
                            const auto *entries = cases[code].edges;
                            if (entries[0] < 0) continue;
                            std::array<std::uint32_t, 12> cellIds;
                            cellIds.fill(UINT32_MAX);
                            for (unsigned t = 0; t < 15 && entries[t] >= 0; t += 3) {
                                SurfaceSeedTriangle triangle;
                                for (unsigned v = 0; v < 3; ++v) {
                                    const auto edgeId = entries[t + v];
                                    if (cellIds[edgeId] != UINT32_MAX) {
                                        triangle.vertices[v] = cellIds[edgeId];
                                        continue;
                                    }
                                    const int a = edges[edgeId][0], b = edges[edgeId][1];
                                    Point indexA{double(xx + corners[a][0]), double(yy + corners[a][1]),
                                                 double(zz + corners[a][2])};
                                    Point indexB{double(xx + corners[b][0]), double(yy + corners[b][1]),
                                                 double(zz + corners[b][2])};
                                    // H1：按端点字典序规范化插值方向，避免共享边的首次访问方向改变末位。
                                    const bool swapEnds = IsIndexLess(indexB, indexA);
                                    const Point &indexLo = swapEnds ? indexB : indexA;
                                    const Point &indexHi = swapEnds ? indexA : indexB;
                                    const double scalarLo = swapEnds ? scalar[b] : scalar[a];
                                    const double scalarHi = swapEnds ? scalar[a] : scalar[b];
                                    double fraction = (iso - scalarLo) / (scalarHi - scalarLo);
                                    fraction = std::clamp(fraction, 0.0, 1.0);
                                    std::array<std::int64_t, 3> edgeOrigin{};
                                    unsigned axis = 0;
                                    for (unsigned d = 0; d < 3; ++d) {
                                        edgeOrigin[d] = static_cast<std::int64_t>(
                                            std::min(indexA[d], indexB[d]));
                                        if (indexA[d] != indexB[d]) axis = d;
                                    }
                                    if (fraction == 0 || fraction == 1) {
                                        const auto &corner = fraction == 0 ? indexLo : indexHi;
                                        for (unsigned d = 0; d < 3; ++d)
                                            edgeOrigin[d] = static_cast<std::int64_t>(corner[d]);
                                        axis = 3;
                                    }
                                    const auto edgeX = std::uint64_t(edgeOrigin[0] - range[0]);
                                    const auto edgeY = std::uint64_t(edgeOrigin[1] - range[2]);
                                    const auto key = (edgeY * std::uint64_t(nodeWidth) + edgeX) * 4U + axis;
                                    const ParallelEdgeKey edgeKey{edgeOrigin[2], key};
                                    const auto found = edgeMap.find(edgeKey);
                                    std::uint32_t foundId = 0;
                                    if (found != edgeMap.end()) {
                                        foundId = found->second;
                                        if (diagnostics) ++diagDedup;
                                    } else {
                                        if (diagnostics) {
                                            ++diagCreated;
                                            if (swapEnds) ++diagReversed;
                                        }
                                        Point index{};
                                        for (unsigned d = 0; d < 3; ++d)
                                            index[d] = indexLo[d] + fraction * (indexHi[d] - indexLo[d]);
                                        const auto point = ToModel(grid, index);
                                        if (!std::all_of(point.begin(), point.end(),
                                                         [](double value) { return std::isfinite(value); }))
                                            return false;
                                        foundId = static_cast<std::uint32_t>(result.points.size());
                                        result.points.push_back(point);
                                        result.pointKeys.push_back(edgeKey);
                                        edgeMap.emplace(edgeKey, foundId);
                                    }
                                    cellIds[edgeId] = triangle.vertices[v] = foundId;
                                }
                                if (triangle.vertices[0] != triangle.vertices[1] &&
                                    triangle.vertices[1] != triangle.vertices[2] &&
                                    triangle.vertices[0] != triangle.vertices[2])
                                    result.triangles.push_back(triangle);
                            }
                        }
                    }
                }
                return true;
            };
            const auto job = [&](std::size_t begin, std::size_t finish, unsigned) {
                for (auto index = begin; index < finish; ++index) {
                    if (failed.load()) return;
                    if (cancelled && cancelled()) { failed.store(true); return; }
                    const auto block = range[4] + static_cast<std::int64_t>(index) *
                        std::int64_t(effectiveBlockDepth);
                    const auto end = std::min<std::int64_t>(range[5],
                        block + std::int64_t(effectiveBlockDepth));
                    if (!scanParallelBlock(results[index], block, end)) {
                        failed.store(true);
                        return;
                    }
                    results[index].isOk = true;
                }
            };
            unsigned usedThreads = 1;
            try {
                usedThreads = SurfaceCpu::RunPooledTasks(blockCount, cpuPlan.threadLimit,
                    cancelled, job);
            } catch (...) {
                return false;
            }
            if (failed.load()) return false;
            std::size_t totalPoints = 0, totalTriangles = 0;
            for (const auto &result : results) {
                if (!result.isOk) return false;
                totalPoints += result.points.size();
                totalTriangles += result.triangles.size();
            }
            if (!meshBudget(totalPoints, totalTriangles)) return false;
            std::unordered_map<ParallelEdgeKey, std::uint32_t, ParallelEdgeKeyHash> globalEdgeMap;
            for (auto &result : results) {
                std::vector<std::uint32_t> localToGlobal(result.points.size());
                for (std::size_t i = 0; i < result.points.size(); ++i) {
                    const auto found = globalEdgeMap.find(result.pointKeys[i]);
                    if (found != globalEdgeMap.end()) {
                        localToGlobal[i] = found->second;
                        continue;
                    }
                    const auto id = static_cast<std::uint32_t>(points.size());
                    points.push_back(result.points[i]);
                    globalEdgeMap.emplace(result.pointKeys[i], id);
                    localToGlobal[i] = id;
                }
                for (const auto &triangle : result.triangles) {
                    SurfaceSeedTriangle output = triangle;
                    for (auto &vertex : output.vertices)
                        vertex = localToGlobal[vertex];
                    triangles.push_back(output);
                }
                stats.scannedCellCount += result.scanned;
                stats.skippedCellCount += result.skipped;
                ++stats.blockCount;
                if (grid.audit) grid.audit->uniformCellCount += result.uniform;
            }
            stats.processedExtent = range;
            if (grid.audit) {
                grid.audit->classifiedNodeCount =
                    static_cast<std::uint64_t>(range[5] - range[4] + 1) * planeNodes;
                grid.audit->maxClassificationThreadsUsed = std::max(
                    grid.audit->maxClassificationThreadsUsed,
                    static_cast<std::uint32_t>(usedThreads));
            }
            return true;
        };
        bool parallelScanDone = false;
        if (cpuPlan.threadLimit > 1 && cacheBytes == 0) {
            parallelScanDone = runParallelBlockScan();
        }
        if (!parallelScanDone) {
        for (std::int64_t block = range[4]; block < range[5]; block += effectiveBlockDepth)
        {
            ++stats.blockCount;
            const auto end = std::min<std::int64_t>(range[5], block + effectiveBlockDepth);
            const auto fillStart = std::chrono::steady_clock::now();
            // 批量路径：本 block 的 depth+1 个平面一次算完；块边界平面沿用上一块的分类结果。
            if (!blockTags.empty()) {
                const bool skipFirst = block > range[4];
                if (skipFirst) std::memcpy(blockTags.data(), carryPlane.data(), planeNodes);
                if (!fillBlockTags(block, end, skipFirst))
                    return SurfaceSeedStatus::Cancelled;
                ++batchBlocks;
            }
            const auto scanStart = std::chrono::steady_clock::now();
            totalFillMs += std::chrono::duration<double, std::milli>(scanStart - fillStart).count();
            for (std::int64_t zz = block; zz < end; ++zz)
            {
                const auto lowerLayer=std::size_t(zz-range[4])&1U;
                const auto upperLayer=lowerLayer^1U;
                if (denseEdges.IsActive()) denseEdges.NextGeneration(upperLayer);
                else edgeLayers[upperLayer].clear();
                const unsigned char *lowerTags=nullptr,*upperTags=nullptr;
                if (!blockTags.empty()) {
                    const auto plane=std::size_t(zz-block);
                    lowerTags=blockTags.data()+plane*planeNodes;
                    upperTags=lowerTags+planeNodes;
                } else if (cacheBytes) {
                    if (zz == range[4] && !fillTags(lowerLayer, static_cast<int>(zz)))
                        return SurfaceSeedStatus::Cancelled;
                    if (!fillTags(upperLayer, static_cast<int>(zz + 1)))
                        return SurfaceSeedStatus::Cancelled;
                    lowerTags=nodeTags[lowerLayer].data();
                    upperTags=nodeTags[upperLayer].data();
                }
                for (std::int64_t yy = range[2]; yy < range[3]; ++yy)
                {
                    if (cancelled && cancelled())
                        return SurfaceSeedStatus::Cancelled;
                    std::array<double,8> scalar{};
                    unsigned invalidCorners = 0, code = 0;
                    bool scalarReady = false;
                    for (std::int64_t xx = range[0]; xx < range[1]; ++xx)
                    {
                        const bool shifted = xx != range[0];
                        if (lowerTags && cacheBytes) {
                            const auto x = std::size_t(xx - range[0]);
                            const auto y = std::size_t(yy - range[2]);
                            const auto base = y * nodeWidth + x;
                            // 每个 64 位 word 覆盖八节点；第九节点保证八个 cell 的右边界也同侧。
                            constexpr auto runCells = sizeof(std::uint64_t);
                            if (std::uint64_t(range[1] - xx) >= runCells) {
                                const auto *a = lowerTags + base;
                                const auto *b = a + nodeWidth;
                                const auto *c = upperTags + base;
                                const auto *d = c + nodeWidth;
                                const auto tag = a[0];
                                bool uniform = tag <= 1;
                                const auto pattern = tag ? UINT64_C(0x0101010101010101) : UINT64_C(0);
                                for (const auto *row : {a,b,c,d}) {
                                    std::uint64_t word = 0;
                                    std::memcpy(&word, row, sizeof(word));
                                    uniform = uniform && word == pattern && row[runCells] == tag;
                                }
                                if (uniform) {
                                    const auto before = stats.scannedCellCount;
                                    if (!countUniformCells(runCells)) return SurfaceSeedStatus::Cancelled;
                                    if (grid.audit) grid.audit->uniformCellCount += stats.scannedCellCount - before;
                                    code = tag ? 255U : 0U;
                                    invalidCorners = 0;
                                    scalarReady = false;
                                    xx += runCells - 1;
                                    continue;
                                }
                            }
                            if ((stats.scannedCellCount++ & 1023U) == 0 && cancelled && cancelled())
                                return SurfaceSeedStatus::Cancelled;
                            if (shifted) {
                                invalidCorners = ((invalidCorners & 0x22U) >> 1) |
                                                 ((invalidCorners & 0x44U) << 1);
                                code = ((code & 0x22U) >> 1) | ((code & 0x44U) << 1);
                            } else { invalidCorners = 0; code = 0; }
                            for (unsigned corner = 0; corner < 8; ++corner) {
                                if (shifted && (corner == 0 || corner == 3 || corner == 4 || corner == 7)) continue;
                                const auto tag = (corners[corner][2] ? upperTags : lowerTags)[
                                    base + corners[corner][1] * nodeWidth + corners[corner][0]];
                                if (tag & 2U) invalidCorners |= 1U << corner;
                                if (tag & 1U) code |= 1U << corner;
                            }
                            if (invalidCorners || cases[code].edges[0] < 0) {
                                scalarReady = false;
                                if (invalidCorners) ++stats.skippedCellCount;
                                continue;
                            }
                            const bool reuse = scalarReady && shifted;
                            if (reuse) {
                                scalar[0]=scalar[1];scalar[3]=scalar[2];scalar[4]=scalar[5];scalar[7]=scalar[6];
                            }
                            for (unsigned corner = 0; corner < 8; ++corner) {
                                if (reuse && (corner == 0 || corner == 3 || corner == 4 || corner == 7)) continue;
                                scalar[corner] = readScalar(GetIndex(grid, static_cast<int>(xx) + corners[corner][0],
                                    static_cast<int>(yy) + corners[corner][1], static_cast<int>(zz) + corners[corner][2]));
                            }
                            scalarReady = true;
                        } else {
                            if ((stats.scannedCellCount++ & 1023U) == 0 && cancelled && cancelled())
                                return SurfaceSeedStatus::Cancelled;
                            const bool reuse = scalarReady && shifted;
                            if (reuse) {
                                scalar[0]=scalar[1];scalar[3]=scalar[2];scalar[4]=scalar[5];scalar[7]=scalar[6];
                                invalidCorners=((invalidCorners&0x22U)>>1)|((invalidCorners&0x44U)<<1);
                                code=((code&0x22U)>>1)|((code&0x44U)<<1);
                            } else { invalidCorners = 0; code = 0; }
                            for (unsigned corner = 0; corner < 8; ++corner) {
                                if (reuse && (corner == 0 || corner == 3 || corner == 4 || corner == 7)) continue;
                                const auto index = GetIndex(grid, static_cast<int>(xx) + corners[corner][0],
                                    static_cast<int>(yy) + corners[corner][1], static_cast<int>(zz) + corners[corner][2]);
                                scalar[corner] = readScalar(index);
                                if ((HasMask && !grid.validity[index]) || !std::isfinite(scalar[corner]))
                                    invalidCorners |= 1U << corner;
                                if (scalar[corner] >= iso) code |= 1U << corner;
                            }
                            scalarReady = true;
                        }
                        if (invalidCorners)
                        {
                            ++stats.skippedCellCount;
                            continue;
                        }
                        const auto *entries = cases[code].edges;
                        if (entries[0] < 0) continue;
                        std::array<std::uint32_t, 12> cellIds;
                        cellIds.fill(UINT32_MAX);
                        for (unsigned t = 0; t < 15 && entries[t] >= 0; t += 3)
                        {
                            SurfaceSeedTriangle triangle;
                            for (unsigned v = 0; v < 3; ++v)
                            {
                                const auto edgeId = entries[t + v];
                                if (cellIds[edgeId] != UINT32_MAX) {
                                    triangle.vertices[v] = cellIds[edgeId];
                                    continue;
                                }
                                const int a = edges[edgeId][0], b = edges[edgeId][1];
                                Point indexA{double(xx + corners[a][0]), double(yy + corners[a][1]),
                                             double(zz + corners[a][2])};
                                Point indexB{double(xx + corners[b][0]), double(yy + corners[b][1]),
                                             double(zz + corners[b][2])};
                                // H1：按端点字典序规范化插值方向；与并行块路径同一规则。
                                const bool swapEnds = IsIndexLess(indexB, indexA);
                                const Point &indexLo = swapEnds ? indexB : indexA;
                                const Point &indexHi = swapEnds ? indexA : indexB;
                                const double scalarLo = swapEnds ? scalar[b] : scalar[a];
                                const double scalarHi = swapEnds ? scalar[a] : scalar[b];
                                double fraction =
                                    (iso - scalarLo) / (scalarHi - scalarLo);
                                fraction = std::clamp(fraction, 0.0, 1.0);
                                std::array<std::int64_t, 3> edgeOrigin{};
                                unsigned axis = 0;
                                for (unsigned d = 0; d < 3; ++d)
                                {
                                    edgeOrigin[d] = static_cast<std::int64_t>(std::min(indexA[d], indexB[d]));
                                    if (indexA[d] != indexB[d])
                                        axis = d;
                                }
                                if (fraction == 0 || fraction == 1)
                                {
                                    const auto &corner = fraction == 0 ? indexLo : indexHi;
                                    for (unsigned d = 0; d < 3; ++d)
                                        edgeOrigin[d] = static_cast<std::int64_t>(corner[d]);
                                    axis = 3;
                                }
                                // 与稠密标签缓存同一坐标系（range 相对）；范围越界必须是错误而不是新边。
                                const auto edgeX = std::uint64_t(edgeOrigin[0] - range[0]);
                                const auto edgeY = std::uint64_t(edgeOrigin[1] - range[2]);
                                const auto key = (edgeY * std::uint64_t(nodeWidth) + edgeX) * 4U + axis;
                                const auto layerIndex = std::size_t(edgeOrigin[2] == zz ? lowerLayer : upperLayer);
                                std::uint32_t foundId = 0;
                                bool foundHit = false;
                                if (denseEdges.IsActive()) {
                                    const int hit = denseEdges.Find(layerIndex, key, foundId);
                                    if (hit < 0) return SurfaceSeedStatus::InvalidInput;
                                    foundHit = hit > 0;
                                } else {
                                    const auto found = edgeLayers[layerIndex].Find(key);
                                    if (found) { foundId = *found; foundHit = true; }
                                }
                                if (diagnostics && foundHit) ++diagDedup;
                                if (!foundHit)
                                {
                                    if (diagnostics) {
                                        ++diagCreated;
                                        if (swapEnds) ++diagReversed;
                                    }
                                    if (!meshBudget(points.size() + 1, triangles.size() + 1))
                                        return SurfaceSeedStatus::BudgetExceeded;
                                    Point index{};
                                    for (unsigned d = 0; d < 3; ++d)
                                        index[d] = indexLo[d] + fraction * (indexHi[d] - indexLo[d]);
                                    const auto point = ToModel(grid, index);
                                    if (!std::all_of(point.begin(), point.end(),
                                                     [](double x) { return std::isfinite(x); }))
                                        return SurfaceSeedStatus::InvalidInput;
                                    const auto id = static_cast<std::uint32_t>(points.size());
                                    points.push_back(point);
                                    if (denseEdges.IsActive()) {
                                        if (denseEdges.Insert(layerIndex, key, id) < 0)
                                            return SurfaceSeedStatus::InvalidInput;
                                    } else {
                                        edgeLayers[layerIndex].Insert(key, id);
                                    }
                                    foundId = id;
                                }
                                cellIds[edgeId] = triangle.vertices[v] = foundId;
                            }
                            if (triangle.vertices[0] != triangle.vertices[1] &&
                                triangle.vertices[1] != triangle.vertices[2] &&
                                triangle.vertices[0] != triangle.vertices[2])
                            {
                                if (!meshBudget(points.size(), triangles.size() + 1))
                                    return SurfaceSeedStatus::BudgetExceeded;
                                triangles.push_back(triangle);
                            }
                        }
                    }
                }
                // 上表面边/等阈值端点留到下一层，其余缓存在复用时清除。
            }
            totalScanMs += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - scanStart).count();
            if (!blockTags.empty())
                std::memcpy(carryPlane.data(),
                    blockTags.data() + std::size_t(end - block) * planeNodes, planeNodes);
            if (releaseBatchAfterBlock) {
                std::vector<unsigned char>().swap(blockTags);
                std::vector<unsigned char>().swap(carryPlane);
                cacheBytes = 0;
                releaseBatchAfterBlock = false;
                if (grid.audit) ++grid.audit->budgetFallbackCount;
            }
        }
        }
        // 临时计时探针（仅本地定位，不合入）。
        std::fprintf(stdout,
            "SEED_SPLIT fillTagsMs=%.1f scanMs=%.1f blocks=%llu batchBlocks=%llu requestedBlockDepth=%u effectiveBlockDepth=%u "
            "threads=%u cacheMB=%.1f classified=%llu uniformCells=%llu budgetFallback=%llu\n",
            totalFillMs, totalScanMs, (unsigned long long)stats.blockCount,
            (unsigned long long)batchBlocks, (unsigned)blockDepth, (unsigned)effectiveBlockDepth,
            (unsigned)(grid.audit ? grid.audit->maxClassificationThreadsUsed : 0),
            (double)cacheBytes / 1048576.0,
            (unsigned long long)(grid.audit ? grid.audit->classifiedNodeCount : 0),
            (unsigned long long)(grid.audit ? grid.audit->uniformCellCount : 0),
            (unsigned long long)(grid.audit ? grid.audit->budgetFallbackCount : 0));
        std::fflush(stdout);
        if (diagnostics) {
            std::uint64_t hash = 1469598103934665603ULL;
            std::size_t hashCount = 0;
            for (std::size_t index = 0; index < points.size(); ++index) {
                const auto &point = points[index];
                for (const double value : point) {
                    std::uint64_t bits = 0;
                    std::memcpy(&bits, &value, sizeof(bits));
                    hash = (hash ^ bits) * 1099511628211ULL;
                }
                ++hashCount;
            }
            std::fprintf(stderr,
                "SEED_DIAG points=%zu hash=%016llx created=%llu reversed=%llu dedup=%llu "
                "denseEdge=%d blockDepth=%u\n",
                hashCount, (unsigned long long)hash,
                (unsigned long long)diagCreated.load(),
                (unsigned long long)diagReversed.load(),
                (unsigned long long)diagDedup.load(),
                denseEdges.IsActive() ? 1 : 0, (unsigned)effectiveBlockDepth);
            std::fflush(stderr);
        }
        std::vector<unsigned char>().swap(blockTags);
        std::vector<unsigned char>().swap(carryPlane);
    }
    releaseCache();
    if (roi)
    {
        const auto status = ClipMesh(planes, budget, cancelled, points, triangles, stats, flushPolicy);
        if (status != SurfaceSeedStatus::Succeeded)
            return status;
    }
    // 删除未被最终 ROI 三角形引用的 seed 顶点，索引按首次生成顺序稳定压缩。
    PagedArray<std::uint32_t> remap(points.size(), UINT32_MAX);
    for (const auto &triangle : triangles)
        for (auto id : triangle.vertices)
            remap[id] = 0;
    std::size_t used = 0;
    for (std::size_t i = 0; i < points.size(); ++i)
        if (remap[i] != UINT32_MAX)
        {
            remap[i] = static_cast<std::uint32_t>(used);
            points[used++] = points[i];
        }
    points.resize(used);
    for (auto &triangle : triangles)
        for (auto &id : triangle.vertices)
            id = remap[id];
    stats.seedMs +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return triangles.empty() ? SurfaceSeedStatus::NoSurface : SurfaceSeedStatus::Succeeded;
}
} // namespace

SurfaceSeedStatus SurfaceSeedBuilder::BuildMesh(
    const SurfaceSeedGrid &grid, const double iso, const RoiReadSnapshot &roi,
    const double haloModel, const std::uint32_t blockDepth, const WorkLimit budget,
    const std::function<bool()> &cancelled, PagedArray<Point> &points,
    PagedArray<SurfaceSeedTriangle> &triangles, SurfaceExecutionStats &stats,
    const std::uint64_t denseEdgesAvailableBytes,
    const MeshStorage::FlushPolicy flushPolicy)
{
    if (grid.audit) *grid.audit = {};
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (grid.dimensions[axis] < 2 ||
            std::int64_t(grid.extent[2 * axis + 1]) - grid.extent[2 * axis] + 1 != grid.dimensions[axis])
            return SurfaceSeedStatus::InvalidInput;
    }
    const auto nx = std::uint64_t(grid.dimensions[0]), ny = std::uint64_t(grid.dimensions[1]);
    if (nx > UINT64_MAX / 4U / ny || nx * ny > SIZE_MAX / std::size_t(grid.dimensions[2]))
        return SurfaceSeedStatus::InvalidInput;

    const auto build = [&](const auto *values) {
        const auto selected = [&](auto hasRange, auto hasMask) {
        const auto read = [&](const std::size_t index) {
            const double value = static_cast<double>(values[index]);
            // 与原 reader 一样，NaN/Inf 保留为缺失支持，饱和只发生在源节点。
            if constexpr (decltype(hasRange)::value)
                return std::isfinite(value)
                       ? std::clamp(value, (*grid.materialRange)[0], (*grid.materialRange)[1]) : value;
            else return value;
        };
        return BuildSeedMesh<decltype(hasMask)::value>(grid, iso, roi, haloModel, blockDepth, budget, cancelled,
                             points, triangles, stats, read, denseEdgesAvailableBytes, flushPolicy);
        };
        if (grid.materialRange) {
            if (grid.validity) return selected(std::true_type{}, std::true_type{});
            return selected(std::true_type{}, std::false_type{});
        }
        if (grid.validity) return selected(std::false_type{}, std::true_type{});
        return selected(std::false_type{}, std::false_type{});
    };
    if (grid.scalarValues) {
        switch (grid.scalarType) {
        case VTK_CHAR: return build(static_cast<const char *>(grid.scalarValues));
        case VTK_SIGNED_CHAR: return build(static_cast<const signed char *>(grid.scalarValues));
        case VTK_UNSIGNED_CHAR: return build(static_cast<const unsigned char *>(grid.scalarValues));
        case VTK_SHORT: return build(static_cast<const short *>(grid.scalarValues));
        case VTK_UNSIGNED_SHORT: return build(static_cast<const unsigned short *>(grid.scalarValues));
        case VTK_INT: return build(static_cast<const int *>(grid.scalarValues));
        case VTK_UNSIGNED_INT: return build(static_cast<const unsigned int *>(grid.scalarValues));
        case VTK_LONG: return build(static_cast<const long *>(grid.scalarValues));
        case VTK_UNSIGNED_LONG: return build(static_cast<const unsigned long *>(grid.scalarValues));
        case VTK_LONG_LONG: return build(static_cast<const long long *>(grid.scalarValues));
        case VTK_UNSIGNED_LONG_LONG: return build(static_cast<const unsigned long long *>(grid.scalarValues));
        case VTK_FLOAT: return build(static_cast<const float *>(grid.scalarValues));
        case VTK_DOUBLE: return build(static_cast<const double *>(grid.scalarValues));
        default: return SurfaceSeedStatus::InvalidInput;
        }
    }
    const auto read = [&](std::size_t index) { return grid.readScalar(grid.values, index); };
    if (grid.validity)
        return BuildSeedMesh<true>(grid, iso, roi, haloModel, blockDepth, budget, cancelled,
                                  points, triangles, stats, read, denseEdgesAvailableBytes, flushPolicy);
    return BuildSeedMesh<false>(grid, iso, roi, haloModel, blockDepth, budget, cancelled,
                               points, triangles, stats, read, denseEdgesAvailableBytes, flushPolicy);
}
