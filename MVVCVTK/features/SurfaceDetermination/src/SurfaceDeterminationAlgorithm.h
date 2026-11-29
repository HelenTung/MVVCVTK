#pragma once
#include "FeatureSupport/WorkLimit.h"
#include "PagedArray.h"
#include "SurfaceCudaTypes.h"

#include "Host/TrustedDataPort.h"
#include "Host/SurfaceDeterminationHostTypes.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

using SurfaceCancelCheck = std::function<bool()>;
using SurfaceProgressCallback =
    std::function<void(SurfaceDeterminationStage, double)>;
inline constexpr std::uint32_t surfaceAlgorithmRevision = 9;
namespace FeatureInternal {class SpatialMeshSource;}

// 点细化可由请求内 CPU worker 并发查询取消状态；调用方必须提供可并发调用的
// 只读检查。进度回调只在 BuildSurface 的调用线程执行。

struct SurfacePreparedGeometry;
struct SurfaceAlgorithmInputs final
{
    RoiReadSnapshot roi;
    // RoiMeanIso50 的两个样本 ROI；其余方法必须为空。
    RoiReadSnapshot backgroundSampleRoi;
    RoiReadSnapshot materialSampleRoi;
    std::shared_ptr<const SurfaceGenerationSnapshot> parent;
    std::shared_ptr<const SurfacePreparedGeometry> parentStorage;
    std::shared_ptr<const SurfaceMeshPayload> parentMesh;
    std::shared_ptr<const FeatureInternal::SpatialMeshSource> parentDisplay;
};

struct SurfaceAlgorithmResult final {
    std::shared_ptr<const SurfacePreparedGeometry> prepared;
    SurfaceExecutionStats execution;
    std::vector<SurfaceInterfaceRecord> interfaces;
    SurfaceResultStatus status = SurfaceResultStatus::Failed;
    SurfaceFailureReason failureReason =
        SurfaceFailureReason::InternalError;
    std::string message;
    DataRevisionRef sourceRevision;
    std::uint64_t parameterFingerprint = 0;
    std::uint32_t algorithmRevision = surfaceAlgorithmRevision;
    SurfaceDeterminationStartParams resolvedParams;
    PagedArray<std::uint8_t> triangleValidity;
    SurfaceDeterminationMethod method =
        SurfaceDeterminationMethod::GlobalAutomatic;
    double initialIsoValue = 0.0;
    std::optional<SurfaceIsoEstimate> isoEstimate;
    std::size_t requiredBytes = 0;
    PagedArray<SurfacePointRecord> points;
    PagedArray<std::uint32_t> triangleIndices;
    PagedArray<SurfaceSelectionPiece> selection;
    // 只有 SelectionOnly + analysisRoi 生成选片；LocalSurface 的 ROI 是起轮廓域。
    bool hasSelection = false;
    double selectedAreaMM2 = 0, selectionToleranceMM = 0;
    PagedArray<SurfaceObjectRecord> objects;
    std::uint64_t acceptedPointCount = 0;
    std::uint64_t lowContrastPointCount = 0;
    std::uint64_t rejectedPointCount = 0;
    std::uint64_t truncatedPointCount = 0;
    std::uint32_t nonManifoldObjectCount = 0;
    // 仓内审计使用，不进入 generation/API/SPI。
    std::size_t seedClassificationCacheBytes = 0;
    std::uint64_t seedClassifiedNodeCount = 0;
    std::uint64_t seedUniformCellCount = 0;
    std::size_t seedCacheBudgetFallbackCount = 0;
    // P2 路径标识（内部审计，不进入 generation/API/SPI）：只记录本次实际走的分支。
    bool seedDenseEdgeActive = false;
    std::size_t seedDenseEdgeBytes = 0;
    unsigned seedRequestedBlockDepth = 0, seedEffectiveBlockDepth = 0;
    bool topologyEdgeKeysPacked = false, componentOrderPacked = false;
    std::size_t cudaBatchCapacity = 0, cudaSlotCount = 0, cudaBatchMaxPoints = 0;
    bool cudaStartAttempted = false, cudaStartActive = false;
    std::size_t cudaHostCreditBytes = 0, cudaDeviceLimitBytes = 0;
    std::size_t cudaPointCount = 0;
    std::size_t cudaDeviceBytes = 0;
    std::size_t cudaHostBufferBytes = 0;
    std::size_t cudaBatchCount = 0;
    unsigned cudaFinalizeThreads = 1;
    std::size_t cudaFinalizeWorkspaceBound = 0;
    bool cudaProfilingRequested = false;
    double cudaStartMs = 0, cudaIndexMs = 0, cudaSubmitMs = 0, cudaCollectMs = 0;
    double cudaFinalizeMs = 0, cudaCloseMs = 0, cpuSamplingMs = 0;
    // GPU 分支的 wall 时间，包含后处理排空；故障时也包含该分支的 CPU 余段回退。
    double cudaPipelineMs = 0;
    std::size_t adaptiveCpuPrefixPoints = 0, adaptiveGpuPilotPoints = 0;
    bool adaptiveKeptGpu = false, adaptiveEstimateAvailable = false;
    double adaptiveCpuPrefixMs = 0, adaptiveGpuPilotMs = 0, adaptiveStartupMs = 0;
    double adaptiveCpuEstimateMs = 0, adaptiveGpuEstimateMs = 0;
    unsigned adaptiveCpuPrefixThreads = 0;
    // hit 表示查得成本记录；是否实际避免初始化由 skippedStartup 独立说明。
    bool adaptiveCalibrationHit = false, adaptiveSkippedStartup = false;
    std::size_t adaptiveCalibrationBytes = 0;
    SurfaceCudaProfile cudaProfile;
    unsigned cpuThreadCount = 0;
    unsigned availablePhysicalCores = 0;
    unsigned availableLogicalThreads = 0;
    unsigned plannedCpuThreads = 1;
    unsigned componentCpuThreads = 1;
    std::uint64_t componentCpuPointCount = 0;
    std::size_t componentWorkspaceBound = 0, componentBudgetFallbackCount = 0;
    double componentParallelMs = 0;
    double componentsMs = 0;
    double componentSelectionMs = 0, largestPointSamplingMs = 0;
    std::uint64_t componentCandidateCount = 0, componentSelectionPointVisits = 0;
    std::size_t largestPointCount = 0, largestTriangleCount = 0;
    double meshPreparationMs = 0;
    double pointSamplingMs = 0;
    double outputMs = 0;
};

class SurfaceDeterminationAlgorithm final {
public:
  static SurfaceFailureReason GetInputFailure(const VtkImageGridSnapshot &source,
                                              const SurfaceDeterminationStartParams &params,
                                              const SurfaceAlgorithmInputs &inputs);
  static SurfaceAlgorithmResult BuildSurface(const VtkImageGridSnapshot &source,
                                             const SurfaceDeterminationStartParams &params,
                                             WorkLimit maxWorkingBytes,
                                             const SurfaceCancelCheck &getCancelled,
                                             const SurfaceProgressCallback &onProgress,
                                             const SurfaceAlgorithmInputs &inputs = {},
                                             // 0=按系统可用物理内存决定组件顺序是否驻留排序；
                                             // 单元测试可传很小的值强制文件后备路径，两条路径结果逐位一致。
                                             std::uint64_t availableBytesForComponentOrder = 0,
                                             // 0=按系统可用物理内存与工作上限决定种子稠密边表；
                                             // 单元测试可传很小的值强制原 PagedMap 路径，结果逐位一致。
                                             std::uint64_t denseEdgesAvailableBytes = 0,
                                             // 内部刷盘策略；默认 Sync 与既有行为一致，
                                             // 仅 Surface worker 的显式验证模式传 UnlockOnly。
                                             MeshStorage::FlushPolicy flushPolicy =
                                                 MeshStorage::FlushPolicy::Sync);
  static SurfacePointDiagnostic GetPointDiagnostic(const VtkImageGridSnapshot &source,
                                                       const SurfaceDeterminationStartParams &resolved,
                                                       const SurfacePointRecord &point,
                                                       const SurfaceAlgorithmInputs &inputs = {});
};
