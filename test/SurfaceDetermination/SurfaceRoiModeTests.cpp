// 测试用途：三类 ROI 语义（选区/局部起轮廓/样本 ROI 定阈值）的算法、直方图与配方契约。
#include "SurfaceDeterminationTestCases.h"
#include "SurfaceDeterminationTestSupport.h"
#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceContracts.h"
#include "SurfaceHistogramEstimator.h"

#include "Host/RoiReadTypes.h"

#include <vtkType.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace SurfaceTest;

constexpr std::size_t budget = 128U * 1024U * 1024U;

SurfaceAlgorithmResult Run(const VtkImageGridSnapshot& source,
    const SurfaceDeterminationStartParams& params,
    const SurfaceAlgorithmInputs& inputs = {})
{
    return SurfaceDeterminationAlgorithm::BuildSurface(
        source, params, budget, [] { return false; }, {}, inputs);
}

// 16^3、spacing=1、原点 0、方向单位阵的两灰度平面体：x<8 为 low，其余 high。
VtkImageGridSnapshot BuildTwoLevelVolume(const double low = 100.0, const double high = 900.0)
{
    return BuildSnapshot({ 16, 16, 16 }, { 1.0, 1.0, 1.0 }, { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0,
          0.0, 1.0, 0.0,
          0.0, 0.0, 1.0 },
        VTK_FLOAT,
        [low, high](const Point3& point) { return point[0] < 8.0 ? low : high; });
}

// ROI 外第三灰度：只有 ROI 内是两峰，用于证明局部直方图不混入外部总体。
VtkImageGridSnapshot BuildTwoLevelInsideRoi(const double outside = 5000.0)
{
    return BuildSnapshot({ 16, 16, 16 }, { 1.0, 1.0, 1.0 }, { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0,
          0.0, 1.0, 0.0,
          0.0, 0.0, 1.0 },
        VTK_FLOAT,
        [outside](const Point3& point) {
            if (point[0] < 2.0 || point[0] > 14.0 || point[1] < 2.0 || point[1] > 14.0
                || point[2] < 2.0 || point[2] > 14.0) return outside;
            return point[0] < 8.0 ? 100.0 : 900.0;
        });
}

// 测试夹具固定 spacing=1/原点 0/单位方向；索引即模型坐标。
SurfaceHistogramInput MakeHistogramInput(const VtkImageGridSnapshot& source)
{
    SurfaceHistogramInput input;
    int dims[3]{};
    source->image->GetDimensions(dims);
    input.dimensions = { dims[0], dims[1], dims[2] };
    auto* scalars = source->image->GetPointData()->GetScalars();
    input.values = scalars->GetVoidPointer(0);
    input.readScalar = [](const void* values, const std::size_t index) {
        return double(static_cast<const float*>(values)[index]);
    };
    input.allowParallel = false;
    input.extentMinimum = { 0, 0, 0 };
    input.origin = { 0.0, 0.0, 0.0 };
    input.indexToModel = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 };
    input.modelToIndex = input.indexToModel;
    return input;
}

std::size_t CountRoiVoxels(const RoiReadView& roi, const int dimensions)
{
    auto query = roi.GetQuery();
    if (query.error != RoiError::None || !query.query) return 0;
    std::size_t count = 0;
    for (int z = 0; z < dimensions; ++z)
        for (int y = 0; y < dimensions; ++y)
            for (int x = 0; x < dimensions; ++x)
                if (query.query->GetContains({ double(x), double(y), double(z) })) ++count;
    return count;
}

std::uint64_t SumHistogram(const SurfaceIsoEstimate& estimate)
{
    return std::accumulate(estimate.histogramCounts.begin(), estimate.histogramCounts.end(),
        std::uint64_t{ 0 });
}

bool GetPointsInside(const SurfaceAlgorithmResult& result, const std::array<double, 6>& bounds,
    const double tolerance)
{
    for (const auto& point : result.points) {
        for (std::size_t axis = 0; axis < 3; ++axis)
            if (!(point.positionModel[axis] >= bounds[axis * 2] - tolerance
                  && point.positionModel[axis] <= bounds[axis * 2 + 1] + tolerance))
                return false;
    }
    return true;
}

void TestRoiMeanThreshold(Checks& checks)
{
    const auto source = BuildTwoLevelVolume();
    SurfaceAlgorithmInputs inputs;
    inputs.backgroundSampleRoi = BuildRoi(source, { 2.5, 6.5, 2.5, 14.5, 2.5, 14.5 });
    inputs.materialSampleRoi = BuildRoi(source, { 9.5, 13.5, 2.5, 14.5, 2.5, 14.5 });
    auto params = GetParams(SurfaceDeterminationMethod::RoiMeanIso50);
    params.targetViews = {};
    // 显式初值必须被样本均值覆盖：RoiMeanIso50 的阈值只来自两个样本 ROI。
    params.initialIsoValue = 300.0;
    params.backgroundSampleRoi = inputs.backgroundSampleRoi->GetRevision();
    params.materialSampleRoi = inputs.materialSampleRoi->GetRevision();
    const auto result = Run(source, params, inputs);
    checks.Get(result.status == SurfaceResultStatus::Succeeded,
        "RoiMeanIso50 estimates a threshold from two sample ROIs");
    checks.Get(result.initialIsoValue == 500.0,
        "RoiMeanIso50 uses the exact midpoint of the sample means (100/900 -> 500)");
    checks.Get(result.isoEstimate && result.isoEstimate->backgroundValue == 100.0
        && result.isoEstimate->materialValue == 900.0,
        "RoiMeanIso50 publishes the exact sample means");
    const auto backgroundCount = CountRoiVoxels(*inputs.backgroundSampleRoi, 16);
    const auto materialCount = CountRoiVoxels(*inputs.materialSampleRoi, 16);
    checks.Get(backgroundCount > 0 && materialCount > 0
        && result.isoEstimate
        && result.isoEstimate->sampleCount == backgroundCount + materialCount,
        "RoiMeanIso50 sample count is the ROI-contained voxel count of both samples");
    checks.Get(result.isoEstimate && SumHistogram(*result.isoEstimate)
        == result.isoEstimate->sampleCount,
        "RoiMeanIso50 histogram only contains the two sample ROIs");
    checks.Get(result.isoEstimate && result.isoEstimate->histogramEdges.front() == 100.0
        && result.isoEstimate->histogramEdges.back() == 900.0,
        "RoiMeanIso50 histogram range is the sample distribution range");
    // 平面体应给出数值稳定的界面点；阈值正确时点位于 x=7.5。
    if (!result.points.empty()) {
        bool nearPlane = true;
        for (const auto& point : result.points)
            nearPlane = nearPlane && std::abs(point.positionModel[0] - 7.5) < 1e-9;
        checks.Get(nearPlane, "RoiMeanIso50 extracts the plane implied by the sample means");
    }
}

void TestRoiMeanRejections(Checks& checks)
{
    const auto source = BuildTwoLevelVolume();
    SurfaceAlgorithmInputs inputs;
    inputs.backgroundSampleRoi = BuildRoi(source, { 2.5, 6.5, 2.5, 14.5, 2.5, 14.5 });
    inputs.materialSampleRoi = BuildRoi(source, { 9.5, 13.5, 2.5, 14.5, 2.5, 14.5 });
    auto params = GetParams(SurfaceDeterminationMethod::RoiMeanIso50);
    params.targetViews = {};
    params.backgroundSampleRoi = inputs.backgroundSampleRoi->GetRevision();
    params.materialSampleRoi = inputs.materialSampleRoi->GetRevision();

    auto missing = params;
    missing.materialSampleRoi.reset();
    auto missingInputs = inputs;
    missingInputs.materialSampleRoi.reset();
    checks.Get(Run(source, missing, missingInputs).failureReason == SurfaceFailureReason::InvalidRoi,
        "RoiMeanIso50 rejects a missing material sample ROI instead of falling back");

    // 请求引用与冻结快照必须是同一修订；相等几何的不同修订也不行。
    SurfaceAlgorithmInputs mismatchedInputs;
    mismatchedInputs.backgroundSampleRoi = inputs.backgroundSampleRoi;
    mismatchedInputs.materialSampleRoi = BuildRoi(source, { 9.5, 13.5, 2.5, 14.5, 2.5, 14.5 });
    auto mismatched = params;
    mismatched.materialSampleRoi = inputs.materialSampleRoi->GetRevision();
    checks.Get(Run(source, mismatched, mismatchedInputs).failureReason
        == SurfaceFailureReason::InvalidRoi,
        "a sample ROI snapshot from another revision is rejected");

    SurfaceAlgorithmInputs sameInputs;
    sameInputs.backgroundSampleRoi = inputs.backgroundSampleRoi;
    sameInputs.materialSampleRoi = inputs.backgroundSampleRoi;
    auto same = params;
    same.materialSampleRoi = same.backgroundSampleRoi;
    checks.Get(Run(source, same, sameInputs).failureReason == SurfaceFailureReason::InvalidRoi,
        "identical sample ROIs are rejected");

    // 倒置样本：背景 ROI 取高灰度、材料 ROI 取低灰度，必须显式失败。
    SurfaceAlgorithmInputs invertedInputs;
    invertedInputs.backgroundSampleRoi = BuildRoi(source, { 9.5, 13.5, 2.5, 14.5, 2.5, 14.5 });
    invertedInputs.materialSampleRoi = BuildRoi(source, { 2.5, 6.5, 2.5, 14.5, 2.5, 14.5 });
    auto inverted = params;
    inverted.backgroundSampleRoi = invertedInputs.backgroundSampleRoi->GetRevision();
    inverted.materialSampleRoi = invertedInputs.materialSampleRoi->GetRevision();
    checks.Get(Run(source, inverted, invertedInputs).failureReason
        == SurfaceFailureReason::ThresholdUnreliable,
        "inverted sample means are rejected as an unreliable threshold");

    // 空样本区域：ROI 完全在源域外。
    SurfaceAlgorithmInputs emptyInputs;
    emptyInputs.backgroundSampleRoi = BuildRoi(source, { 40.0, 50.0, 40.0, 50.0, 40.0, 50.0 });
    emptyInputs.materialSampleRoi = BuildRoi(source, { 9.5, 13.5, 2.5, 14.5, 2.5, 14.5 });
    auto empty = params;
    empty.backgroundSampleRoi = emptyInputs.backgroundSampleRoi->GetRevision();
    empty.materialSampleRoi = emptyInputs.materialSampleRoi->GetRevision();
    checks.Get(Run(source, empty, emptyInputs).failureReason == SurfaceFailureReason::InvalidRoi,
        "a sample ROI outside the source grid is rejected");

    // 指纹：相同几何但不同样本修订必须产生不同指纹。
    const auto first = Run(source, params, inputs);
    SurfaceAlgorithmInputs otherInputs = inputs;
    otherInputs.materialSampleRoi = BuildRoi(source, { 9.5, 13.5, 2.5, 14.5, 2.5, 14.5 });
    auto other = params;
    other.materialSampleRoi = otherInputs.materialSampleRoi->GetRevision();
    const auto second = Run(source, other, otherInputs);
    checks.Get(first.status == SurfaceResultStatus::Succeeded
        && second.status == SurfaceResultStatus::Succeeded
        && first.parameterFingerprint != second.parameterFingerprint,
        "sample ROI identity participates in the parameter fingerprint");
}

void TestLocalSurfaceExtent(Checks& checks)
{
    const auto source = BuildSphere();
    auto params = GetParams();
    params.targetViews = {};
    const auto full = Run(source, params);
    checks.Get(full.status == SurfaceResultStatus::Succeeded && !full.points.empty(),
        "full surface baseline succeeds");

    SurfaceAlgorithmInputs inputs;
    inputs.roi = BuildRoi(source, { 12.0, 24.0, 12.0, 24.0, 12.0, 24.0 });
    auto local = params;
    local.analysisRoi = inputs.roi->GetRevision();
    local.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    local.searchDistanceMm = 0.0;
    const auto tight = Run(source, local, inputs);
    checks.Get(tight.status == SurfaceResultStatus::Succeeded && !tight.points.empty(),
        "LocalSurface extracts a nonzero patch inside the ROI");
    checks.Get(tight.points.size() < full.points.size(),
        "LocalSurface point count is strictly smaller than the full surface");
    checks.Get(GetPointsInside(tight, { 12.0, 24.0, 12.0, 24.0, 12.0, 24.0 }, 1e-9),
        "LocalSurface with zero search distance stays inside the ROI planes");
    checks.Get(!tight.hasSelection && tight.selection.empty() && tight.selectedAreaMM2 == 0,
        "LocalSurface does not emit a SelectionOnly fragment mesh");
    checks.Get(std::any_of(tight.points.begin(), tight.points.end(), [](const auto& point) {
        return GetSurfaceFlag(point.flags, SurfacePointFlags::RoiBoundary);
    }), "LocalSurface marks the open ROI boundary with RoiBoundary");
    checks.Get(std::none_of(full.points.begin(), full.points.end(), [](const auto& point) {
        return GetSurfaceFlag(point.flags, SurfacePointFlags::RoiBoundary);
    }), "SelectionOnly/full surfaces keep the historical non-ROI-boundary flags");

    auto wider = local;
    wider.searchDistanceMm = 3.0;
    const auto expanded = Run(source, wider, inputs);
    checks.Get(expanded.status == SurfaceResultStatus::Succeeded && !expanded.points.empty(),
        "LocalSurface accepts a finite search distance");
    checks.Get(expanded.points.size() > tight.points.size(),
        "search distance grows the local patch monotonically");
    checks.Get(GetPointsInside(expanded, { 9.0, 27.0, 9.0, 27.0, 9.0, 27.0 }, 1e-9),
        "search distance expands the clip region exactly by the requested distance");
    const bool localExtentSmaller = tight.execution.processedExtent[1] - tight.execution.processedExtent[0]
        < full.execution.processedExtent[1] - full.execution.processedExtent[0];
    checks.Get(localExtentSmaller,
        "LocalSurface scans only the ROI + search distance + halo index range");
    checks.Get(tight.parameterFingerprint != expanded.parameterFingerprint,
        "search distance participates in the parameter fingerprint");

    // 未填 searchDistanceMM 时采用既有 4 体素 halo（spacing=1 → 4），显式 0.0 才紧贴 ROI。
    auto defaulted = local;
    defaulted.searchDistanceMm.reset();
    const auto fallback = Run(source, defaulted, inputs);
    checks.Get(fallback.status == SurfaceResultStatus::Succeeded && !fallback.points.empty(),
        "LocalSurface without search distance uses the default search distance");
    checks.Get(fallback.points.size() > tight.points.size(),
        "default search distance is strictly wider than an explicit zero distance");
    checks.Get(GetPointsInside(fallback, { 8.0, 28.0, 8.0, 28.0, 8.0, 28.0 }, 1e-9),
        "default search distance clips at ROI plus four voxels");
    checks.Get(!GetPointsInside(fallback, { 12.0, 24.0, 12.0, 24.0, 12.0, 24.0 }, 1e-9),
        "default search distance extends beyond the ROI planes");
    checks.Get(fallback.points.size() < full.points.size(),
        "default search distance still yields a strictly local patch");
    checks.Get(fallback.parameterFingerprint != tight.parameterFingerprint,
        "default search distance changes the parameter fingerprint");

    // 缺 analysisRoi 的 LocalSurface 必须显式拒绝，不得退化为整卷。
    auto missing = local;
    missing.analysisRoi.reset();
    checks.Get(Run(source, missing, {}).failureReason == SurfaceFailureReason::InvalidRoi,
        "LocalSurface without analysis ROI is rejected");
}

void TestLocalSurfaceHistogram(Checks& checks)
{
    const auto source = BuildTwoLevelInsideRoi();
    const auto roi = BuildRoi(source, { 2.0, 14.0, 2.0, 14.0, 2.0, 14.0 });
    const auto input = MakeHistogramInput(source);
    auto localInput = input;
    localInput.roi = roi.get();
    std::optional<SurfaceIsoEstimate> localEstimate;
    std::string message;
    const auto failure = SurfaceHistogramEstimator::BuildRoiEstimate(
        localInput, [] { return false; }, localEstimate, message);
    checks.Get(failure == SurfaceFailureReason::None && localEstimate,
        "analysis ROI histogram estimation succeeds on a local bimodal region");
    // 细桶峰位存在浮点舍入，按 1e-6 灰度容差比较。
    checks.Get(localEstimate && std::abs(localEstimate->backgroundValue - 100.0) < 1e-6
        && std::abs(localEstimate->materialValue - 900.0) < 1e-6,
        "analysis ROI histogram ignores the high-value population outside the ROI");
    checks.Get(localEstimate
        && localEstimate->sampleCount == CountRoiVoxels(*roi, 16)
        && SumHistogram(*localEstimate) == localEstimate->sampleCount,
        "analysis ROI histogram counts exactly the ROI-contained voxels");
    std::optional<SurfaceIsoEstimate> globalEstimate;
    checks.Get(SurfaceHistogramEstimator::BuildEstimate(input, [] { return false; },
        globalEstimate, message) == SurfaceFailureReason::None && globalEstimate
        && globalEstimate->materialValue > 4000.0,
        "the full-volume estimator still includes the outside population for contrast");

    auto params = GetParams();
    params.targetViews = {};
    params.initialIsoValue.reset();
    params.materialRange.reset();
    SurfaceAlgorithmInputs inputs;
    inputs.roi = roi;
    params.analysisRoi = roi->GetRevision();
    params.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    params.searchDistanceMm = 0.0;
    const auto result = Run(source, params, inputs);
    checks.Get(result.status == SurfaceResultStatus::Succeeded && result.isoEstimate
        && std::abs(result.isoEstimate->backgroundValue - 100.0) < 1e-6
        && std::abs(result.isoEstimate->materialValue - 900.0) < 1e-6,
        "LocalSurface automatic threshold is estimated from ROI voxels only");
    checks.Get(GetPointsInside(result, { 2.0, 14.0, 2.0, 14.0, 2.0, 14.0 }, 1e-9),
        "LocalSurface automatic threshold extracts only the local interface");
}

void TestLocalSurfaceOpenComponentFiltering(Checks& checks)
{
    const auto source = BuildSphere();
    SurfaceAlgorithmInputs inputs;
    inputs.roi = BuildRoi(source, { 12.0, 24.0, 12.0, 24.0, 12.0, 24.0 });
    checks.Get(bool(inputs.roi), "LocalSurface open-component ROI fixture builds");
    if (!inputs.roi) return;
    auto params = GetParams();
    params.targetViews = {};
    params.analysisRoi = inputs.roi->GetRevision();
    params.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    params.searchDistanceMm = 0.0;
    // 截图默认“最小封闭部分/体素=100”：局部片是开放表面，没有可信体积，
    // 不能被闭合组件的体积门槛误过滤为空。
    params.minimumObjectVoxels = 100;
    for (const auto selection : { SurfaceComponentSelection::All,
             SurfaceComponentSelection::Largest }) {
        auto local = params;
        local.componentSelection = selection;
        const auto result = Run(source, local, inputs);
        checks.Get(result.status == SurfaceResultStatus::Succeeded && !result.points.empty(),
            selection == SurfaceComponentSelection::All
                ? "LocalSurface keeps open components under the closed-voxel filter (All)"
                : "LocalSurface keeps the open patch under the closed-voxel filter (Largest)");
        checks.Get(GetPointsInside(result, { 12.0, 24.0, 12.0, 24.0, 12.0, 24.0 }, 1e-9),
            "LocalSurface open patch stays inside the ROI despite the voxel threshold");
        checks.Get(std::any_of(result.points.begin(), result.points.end(), [](const auto& point) {
            return GetSurfaceFlag(point.flags, SurfacePointFlags::RoiBoundary);
        }), "LocalSurface open patch still marks the ROI boundary");
    }
}

void TestNonPlanarRoiLocalSurfaceRejection(Checks& checks)
{
    const auto source = BuildSphere();
    auto params = GetParams();
    params.targetViews = {};
    params.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    params.searchDistanceMm = 0.0;

    // 球/掩码 ROI 没有凸平面表示：必须显式拒绝，绝不能退化为整卷表面。
    const auto sphereInputs = BuildSphereRoi(source, { 16.0, 16.0, 16.0 }, 8.0);
    checks.Get(bool(sphereInputs), "sphere ROI fixture builds");
    if (!sphereInputs) return;
    auto sphere = params;
    sphere.analysisRoi = sphereInputs->GetRevision();
    const auto sphereResult = Run(source, sphere, SurfaceAlgorithmInputs{ sphereInputs });
    checks.Get(sphereResult.status == SurfaceResultStatus::Failed
        && sphereResult.failureReason == SurfaceFailureReason::UnsupportedRoi
        && sphereResult.points.empty() && sphereResult.triangleIndices.empty(),
        "LocalSurface rejects a non-plane (sphere) ROI without emitting any full-domain surface");

    const auto maskInputs = BuildMaskRoi(source, [](const Point3& point) {
        return point[0] >= 12.0 && point[0] <= 24.0
            && point[1] >= 12.0 && point[1] <= 24.0 && point[2] >= 12.0 && point[2] <= 24.0;
    });
    checks.Get(bool(maskInputs), "mask ROI fixture builds");
    if (!maskInputs) return;
    auto mask = params;
    mask.analysisRoi = maskInputs->GetRevision();
    const auto maskResult = Run(source, mask, SurfaceAlgorithmInputs{ maskInputs });
    checks.Get(maskResult.status == SurfaceResultStatus::Failed
        && maskResult.failureReason == SurfaceFailureReason::UnsupportedRoi
        && maskResult.points.empty() && maskResult.triangleIndices.empty(),
        "LocalSurface rejects a mask ROI instead of silently outputting the full volume");

    // 同一掩码 ROI 在 SelectionOnly 下必须得到真实选片，而不是空选或整面。
    auto selected = GetParams();
    selected.targetViews = {};
    selected.analysisRoi = maskInputs->GetRevision();
    const auto selectionResult = Run(source, selected, SurfaceAlgorithmInputs{ maskInputs });
    checks.Get(selectionResult.status == SurfaceResultStatus::Succeeded
        && selectionResult.hasSelection && !selectionResult.selection.empty()
        && selectionResult.selectedAreaMM2 > 0.0,
        "SelectionOnly still selects real fragments on a mask ROI");
    // 离散掩码裁剪（RoiEvaluator::GetTriangleChunks 非平面路径）以“节点在掩码内的
    // 单位单元”为单位输出：单元是以整数节点为中心、半宽 0.5 体素的盒子，单元面
    // 恰好落在离散舍入分界（如 24.5）时会按 floor(index+0.5) 舍入到外侧节点。
    // 因此不能要求每个顶点 GetContains 为真；这里验证每个片段的质心仍在掩码内，
    // 且顶点不超出掩码包围盒外扩半个体素的离散上界。
    double spacing[3]{};
    source->image->GetSpacing(spacing);
    const double margin = 0.5 * std::max({ spacing[0], spacing[1], spacing[2] }) + 1e-6;
    bool centroidsInside = true, verticesWithinDiscreteBounds = true;
    for (const auto& piece : selectionResult.selection) {
        const auto& a = piece.points[0];
        const auto& b = piece.points[1];
        const auto& c = piece.points[2];
        const Point3 centroid{ (a[0] + b[0] + c[0]) / 3.0,
            (a[1] + b[1] + c[1]) / 3.0, (a[2] + b[2] + c[2]) / 3.0 };
        centroidsInside = centroidsInside && maskInputs->GetContains(centroid);
        for (const auto& point : piece.points)
            for (std::size_t axis = 0; axis < 3; ++axis)
                verticesWithinDiscreteBounds = verticesWithinDiscreteBounds
                    && point[axis] >= 12.0 - margin && point[axis] <= 24.0 + margin;
    }
    checks.Get(centroidsInside,
        "SelectionOnly mask fragment centroids stay inside the mask ROI");
    checks.Get(verticesWithinDiscreteBounds,
        "SelectionOnly mask fragment vertices stay within the half-voxel discrete ROI bound");
    auto full = GetParams();
    full.targetViews = {};
    const auto baseline = Run(source, full);
    checks.Get(baseline.status == SurfaceResultStatus::Succeeded
        && selectionResult.points.size() == baseline.points.size(),
        "SelectionOnly keeps the complete parent surface for any ROI kind");
}

void TestRecipeRoiRoundTrip(Checks& checks)
{
    SurfaceRecipe recipe;
    recipe.method = SurfaceDeterminationMethod::RoiMeanIso50;
    recipe.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    recipe.searchDistanceMm = 1.25;
    const auto text = SurfaceRecipeCodec::BuildText(recipe);
    const auto parsed = SurfaceRecipeCodec::GetRecipe(text);
    checks.Get(parsed.recipe && parsed.recipe->method == SurfaceDeterminationMethod::RoiMeanIso50
        && parsed.recipe->surfaceRoiMode == SurfaceRoiMode::LocalSurface
        && parsed.recipe->searchDistanceMm
        && *parsed.recipe->searchDistanceMm == 1.25
        && SurfaceRecipeCodec::BuildText(*parsed.recipe) == text,
        "recipe text round trips ROI usage, search distance and RoiMeanIso50");

    // 历史版本 4 文本（无 roiUsage 后缀）必须解析为 SelectionOnly 默认语义。
    const auto legacy = SurfaceRecipeCodec::GetRecipe("surface-recipe 4\n7 2 0 0 0 0 0.5 75\n");
    checks.Get(legacy.recipe
        && legacy.recipe->method == SurfaceDeterminationMethod::GlobalAutomatic
        && legacy.recipe->surfaceRoiMode == SurfaceRoiMode::SelectionOnly
        && !legacy.recipe->searchDistanceMm,
        "historical version 4 recipe text keeps SelectionOnly defaults");

    SurfaceRecipe invalid;
    invalid.searchDistanceMm = -1.0;
    checks.Get(!SurfaceRecipeCodec::GetError(invalid).empty(),
        "negative search distance is rejected by the recipe contract");
    invalid.searchDistanceMm = std::numeric_limits<double>::quiet_NaN();
    checks.Get(!SurfaceRecipeCodec::GetError(invalid).empty(),
        "non-finite search distance is rejected by the recipe contract");
    checks.Get(!SurfaceRecipeCodec::GetRecipe(text + "extra").recipe,
        "trailing data after the ROI suffix is rejected");
}

void TestContractRoiInputs(Checks& checks)
{
    const auto source = BuildSphere();
    const auto background = BuildRoi(source, { 10.5, 14.5, 10.5, 14.5, 10.5, 14.5 });
    const auto material = BuildRoi(source, { 17.5, 21.5, 17.5, 21.5, 17.5, 21.5 });
    auto params = GetParams();
    params.targetViews = {};
    params.backgroundSampleRoi = background->GetRevision();
    params.materialSampleRoi = material->GetRevision();
    checks.Get(!SurfaceContract::GetInputValid(params),
        "sample ROIs outside RoiMeanIso50 are rejected instead of being ignored");
    params.method = SurfaceDeterminationMethod::RoiMeanIso50;
    checks.Get(SurfaceContract::GetInputValid(params),
        "distinct sample ROI revisions admit RoiMeanIso50");
    params.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    checks.Get(!SurfaceContract::GetInputValid(params),
        "LocalSurface requires an analysis ROI");
    params.analysisRoi = BuildRoi(source, { 12.0, 20.0, 12.0, 20.0, 12.0, 20.0 })->GetRevision();
    checks.Get(SurfaceContract::GetInputValid(params),
        "LocalSurface with an analysis ROI is admissible");
    params.materialSampleRoi = params.backgroundSampleRoi;
    checks.Get(!SurfaceContract::GetInputValid(params),
        "identical sample ROI revisions are not admissible");
    params.materialSampleRoi = material->GetRevision();
    params.searchDistanceMm = -2.0;
    checks.Get(!SurfaceContract::GetInputValid(params),
        "negative search distance is not admissible");
    params.searchDistanceMm.reset();

    SurfacePointRecord point;
    point.normalModel = { 1.0, 0.0, 0.0 };
    point.validSupportRatio = 1.0F;
    checks.Get(SurfaceContract::GetPointValid(point, SurfaceDeterminationMethod::RoiMeanIso50),
        "RoiMeanIso50 points follow the same measurement validity rules");
    auto flagged = point;
    flagged.flags = SurfacePointFlags::RoiBoundary;
    checks.Get(!SurfaceContract::GetPointValid(flagged, SurfaceDeterminationMethod::RoiMeanIso50),
        "ROI boundary points are not measurement valid");
    checks.Get(SurfaceContract::GetPointValid(point, SurfaceDeterminationMethod::GlobalAutomatic),
        "GlobalAutomatic validity is unchanged");
}

} // namespace

int GetSurfaceRoiModeFailCount()
{
    Checks checks;
    TestRoiMeanThreshold(checks);
    TestRoiMeanRejections(checks);
    TestLocalSurfaceExtent(checks);
    TestLocalSurfaceOpenComponentFiltering(checks);
    TestNonPlanarRoiLocalSurfaceRejection(checks);
    TestLocalSurfaceHistogram(checks);
    TestRecipeRoiRoundTrip(checks);
    TestContractRoiInputs(checks);
    return checks.failureCount;
}
