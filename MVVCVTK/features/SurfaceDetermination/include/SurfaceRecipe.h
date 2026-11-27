#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

enum class SurfaceDeterminationMethod : std::uint8_t
{
    // 全局自动表面测定：先饱和原始节点再定位；未来高级计算方法需显式登记。
    GlobalAutomatic = 7,
    // 样本 ROI 定阈值：背景/材料样本 ROI 的体素均值定 ISO，等价 VGStudio MAX
    // “Automatic with ROIs”；历史 7 不变，供既有 static_assert 与配方文本兼容。
    RoiMeanIso50 = 8
};

// analysisRoi 的用途：SelectionOnly 保持既有“完整表面上的选片”语义；
// LocalSurface 将 ROI 作为局部起轮廓域（等价 VGStudio MAX Advanced ->
// Starting contour = ROI），表面提取只覆盖 ROI + 搜索距离邻域。
enum class SurfaceRoiMode : std::uint8_t
{
    SelectionOnly = 0,
    LocalSurface = 1
};

enum class SurfaceTaskPurpose : std::uint8_t
{
    Preview = 1,
    Determine
};

enum class SurfaceComponentSelection : std::uint8_t
{
    Largest,
    Seeded,
    All
};

enum class SurfacePointFlags : std::uint32_t
{
    None = 0,
    LowContrast = 1U << 0,
    MultipleCrossings = 1U << 1,
    InvalidSupport = 1U << 2,
    ProfileClipped = 1U << 3,
    ExcessiveOffset = 1U << 4,
    FitRejected = 1U << 5,
    TriangleFlipRisk = 1U << 6,
    SeedRetained = 1U << 7,
    Unresolved = 1U << 8,
    MaterialJunction = 1U << 9,
    SharpCorner = 1U << 10,
    OverrideBoundary = 1U << 11,
    PlateauUnstable = 1U << 12,
    DirectionMismatch = 1U << 13,
    RoiBoundary = 1U << 14
};

constexpr SurfacePointFlags operator|(const SurfacePointFlags left, const SurfacePointFlags right) noexcept
{
    return static_cast<SurfacePointFlags>(static_cast<std::uint32_t>(left) |
                                          static_cast<std::uint32_t>(right));
}

constexpr SurfacePointFlags operator&(const SurfacePointFlags left, const SurfacePointFlags right) noexcept
{
    return static_cast<SurfacePointFlags>(static_cast<std::uint32_t>(left) &
                                          static_cast<std::uint32_t>(right));
}

inline SurfacePointFlags &operator|=(SurfacePointFlags &left, const SurfacePointFlags right) noexcept
{
    left = left | right;
    return left;
}

constexpr bool GetSurfaceFlag(const SurfacePointFlags value, const SurfacePointFlags flag) noexcept
{
    return (value & flag) != SurfacePointFlags::None;
}

enum class SurfaceMetricValidity : std::uint8_t
{
    Valid,
    OpenSurface,
    NonManifold,
    Truncated,
    UnitUnknown,
    InsufficientQuality
};

struct SurfacePointRecord final
{
    std::array<double, 3> seedPositionModel{};
    std::array<double, 3> seedNormalModel{};
    std::array<double, 3> positionModel{};
    std::array<float, 3> normalModel{};
    float localThreshold = 0.0F;
    float contrast = 0.0F;
    float gradientMagnitude = 0.0F;
    float fitResidual = 0.0F;
    float offsetFromSeed = 0.0F;
    float validSupportRatio = 0.0F;
    // 只表示局部定位稳定性估计，不等于完整计量不确定度。
    float estimatedLocalizationSigma = 0.0F;
    std::uint32_t crossingCount = 0;
    std::uint32_t objectIndex = 0;
    std::uint32_t interfaceIndex = 0;
    // 0 为全局配方，n+1 对应 regionOverrides[n]。
    std::uint32_t overrideIndex = 0;
    float transitionWidthModel = 0.0F;
    float pairedSeparationModel = 0.0F;
    SurfacePointFlags flags = SurfacePointFlags::None;
};

// 体积的计算口径：Signed 为闭合网格的带符号体积；Voxel 为开放/截断对象的体素计数体积。
enum class SurfaceVolumeMethod : std::uint8_t
{
    None,
    Signed,
    Voxel
};

struct SurfaceObjectRecord final
{
    std::uint32_t objectIndex = 0;
    std::uint32_t interfaceIndex = 0;
    std::uint64_t firstPoint = 0;
    std::uint64_t pointCount = 0;
    std::uint64_t firstTriangle = 0;
    std::uint64_t triangleCount = 0;
    std::array<double, 6> boundsModel{};
    double validAreaRatio = 0.0;
    bool isClosed = false;
    bool isManifold = false;
    bool isTruncated = false;
    bool isOrientationValid = false;
    SurfaceMetricValidity areaValidity = SurfaceMetricValidity::InsufficientQuality;
    SurfaceMetricValidity volumeValidity = SurfaceMetricValidity::InsufficientQuality;
    // areaModelUnit2 保持既有口径：完整有效支撑三角形的面积；totalAreaModelUnit2 为整对象三角网面积。
    std::optional<double> areaModelUnit2;
    std::optional<double> totalAreaModelUnit2;
    // volumeModelUnit3 为对外发布的体积；voxelVolumeModelUnit3 保留体素法结果供口径对照。
    std::optional<double> volumeModelUnit3;
    std::optional<double> voxelVolumeModelUnit3;
    SurfaceVolumeMethod volumeMethod = SurfaceVolumeMethod::None;
};

struct SurfaceIsoEstimate final
{
    double isoValue = 0.0;
    double backgroundValue = 0.0;
    double materialValue = 0.0;
    std::uint64_t sampleCount = 0;
    std::uint64_t excludedSampleCount = 0;
    double separationRatio = 0.0;
    // 原估计样本的最近中心分桶；首尾桶为半宽，不使用最终网格点重建分布。
    std::array<std::uint64_t,512> histogramCounts{};
    std::array<double,513> histogramEdges{};
    std::array<int,3> histogramSampleSteps{1,1,1};
};

struct SurfaceMaterialPair final
{
    std::uint32_t materialA = 0;
    std::uint32_t materialB = 0;
};

struct SurfaceRecipe
{
    SurfaceDeterminationMethod method = SurfaceDeterminationMethod::GlobalAutomatic;
    SurfaceComponentSelection componentSelection = SurfaceComponentSelection::All;
    std::optional<double> initialIsoValue;
    // 有显式阈值时缺省取正式源灰度范围；阈值也省略时估计背景/材料峰。
    std::optional<std::array<double, 2>> materialRange;
    std::optional<std::array<double, 3>> seedModelPoint;
    std::uint64_t minimumObjectVoxels = 0;
    double seedFraction = 0.5;
    double sharpCornerAngleDeg = 75.0;
    // 默认保持历史语义；仅 LocalSurface 把 analysisRoi 用作起轮廓域。
    SurfaceRoiMode surfaceRoiMode = SurfaceRoiMode::SelectionOnly;
    // 模型单位长度（mm）；LocalSurface 下把起轮廓/局部邻域限制在
    // analysisRoi + 该距离内。std::nullopt 表示沿用既有 4 体素 halo
    // （4 * max(spacing)）；显式 0.0 表示严格紧贴 ROI 边界。
    std::optional<double> searchDistanceMm;
};

struct SurfacePointDiagnostic final
{
    bool isAvailable = false;
    SurfacePointRecord point;
    std::string message;
};

struct SurfaceInterfaceRecord final
{
    SurfaceMaterialPair materials;
    // 身份按标签排序；法向仍严格为上面的 materialA -> materialB。
    std::string canonicalId;
    std::uint64_t firstPoint = 0;
    std::uint64_t pointCount = 0;
    std::uint64_t firstTriangle = 0;
    std::uint64_t triangleCount = 0;
};

struct SurfaceExecutionStats final
{
    std::uint64_t scannedCellCount = 0;
    std::uint64_t skippedCellCount = 0;
    std::uint64_t blockCount = 0;
    std::uint64_t sampledProfileCount = 0;
    std::uint64_t sampledValueCount = 0;
    std::size_t estimatedWorkingBytes = 0;
    std::size_t retainedBytes = 0;
    std::array<int, 6> processedExtent{};
    double seedMs = 0.0;
    double refinementMs = 0.0;
    double publicationPreparationMs = 0.0;
};

struct SurfaceRecipeReadResult final
{
    std::optional<SurfaceRecipe> recipe;
    std::string errorMessage;
};

// 纯内存业务编解码；不读写文件，不依赖 Host 或应用对象。
class SurfaceRecipeCodec final
{
  public:
    static std::string BuildText(const SurfaceRecipe &recipe);
    static SurfaceRecipeReadResult GetRecipe(std::string_view text);
    static std::string GetError(const SurfaceRecipe &recipe);
};
