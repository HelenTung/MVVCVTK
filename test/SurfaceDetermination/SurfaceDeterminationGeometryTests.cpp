// 测试用途：用合成球体和圆柱验证表面指标、分量选择、作用范围和坐标方向。
#include "SurfaceDeterminationTestCases.h"

#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceDeterminationTestSupport.h"
#include "SurfaceGeometryStorage.h"

#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkType.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace {

using namespace SurfaceTest;

SurfaceAlgorithmResult Build(
    const VtkImageGridSnapshot& source,
    const SurfaceDeterminationStartParams& params, RoiReadSnapshot roi = {})
{
    return SurfaceDeterminationAlgorithm::BuildSurface(
        source,
        params,
        128U * 1024U * 1024U,
        [] { return false; },
        {}, {std::move(roi)});
}


double GetPlaneMeanError(
    const SurfaceAlgorithmResult& result,
    const double boundary)
{
    double error = 0.0;
    std::size_t count = 0;
    for (const SurfacePointRecord& point : result.points) {
        if (!GetPointAccepted(point)) continue;
        error += std::abs(point.positionModel[0] - boundary);
        ++count;
    }
    return count == 0
        ? std::numeric_limits<double>::infinity()
        : error / static_cast<double>(count);
}

struct MeshAudit final {
    bool hasValidIndices = true;
    bool hasDegenerateTriangle = false;
    std::uint64_t boundaryEdgeCount = 0;
    std::uint64_t nonManifoldEdgeCount = 0;
    bool isOrientationValid = true;
};

MeshAudit GetMeshAudit(const SurfaceAlgorithmResult& result)
{
    struct EdgeUse final {
        std::uint32_t count = 0;
        int direction = 0;
    };
    std::unordered_map<std::uint64_t, EdgeUse> edges;
    MeshAudit audit;
    if (result.triangleIndices.size() % 3U != 0U) {
        audit.hasValidIndices = false;
        return audit;
    }
    for (std::size_t index = 0;
        index < result.triangleIndices.size(); index += 3) {
        const std::array<std::uint32_t, 3> ids{
            result.triangleIndices[index],
            result.triangleIndices[index + 1],
            result.triangleIndices[index + 2]
        };
        if (ids[0] >= result.points.size()
            || ids[1] >= result.points.size()
            || ids[2] >= result.points.size()) {
            audit.hasValidIndices = false;
            continue;
        }
        const auto& first = result.points[ids[0]].positionModel;
        const auto& second = result.points[ids[1]].positionModel;
        const auto& third = result.points[ids[2]].positionModel;
        const std::array<double, 3> left{
            second[0] - first[0],
            second[1] - first[1],
            second[2] - first[2]
        };
        const std::array<double, 3> right{
            third[0] - first[0],
            third[1] - first[1],
            third[2] - first[2]
        };
        const std::array<double, 3> cross{
            left[1] * right[2] - left[2] * right[1],
            left[2] * right[0] - left[0] * right[2],
            left[0] * right[1] - left[1] * right[0]
        };
        const double area2 = std::sqrt(
            cross[0] * cross[0]
            + cross[1] * cross[1]
            + cross[2] * cross[2]);
        if (!(area2 > 1.0e-12)) audit.hasDegenerateTriangle = true;
        for (std::size_t edgeIndex = 0; edgeIndex < 3; ++edgeIndex) {
            const std::uint32_t from = ids[edgeIndex];
            const std::uint32_t to = ids[(edgeIndex + 1) % 3];
            const std::uint32_t minimum = std::min(from, to);
            const std::uint32_t maximum = std::max(from, to);
            const std::uint64_t key =
                (static_cast<std::uint64_t>(minimum) << 32U) | maximum;
            auto& use = edges[key];
            ++use.count;
            use.direction += from < to ? 1 : -1;
        }
    }
    for (const auto& item : edges) {
        if (item.second.count == 1) ++audit.boundaryEdgeCount;
        if (item.second.count > 2) ++audit.nonManifoldEdgeCount;
        if (item.second.count == 2 && item.second.direction != 0) {
            audit.isOrientationValid = false;
        }
    }
    return audit;
}

void TestSphereMetrics(Checks& checks)
{
    constexpr double radius = 8.0;
    const auto result = Build(BuildSphere(), GetParams());
    checks.Get(
        result.status == SurfaceResultStatus::Succeeded,
        "sphere surface succeeds");
    checks.Get(result.objects.size() == 1, "sphere has one object");
    if (result.objects.empty()) return;
    const SurfaceObjectRecord& object = result.objects.front();
    checks.Get(object.isClosed, "sphere has no boundary edges");
    checks.Get(object.isManifold, "sphere is manifold");
    checks.Get(object.isOrientationValid, "sphere orientation is valid");
    checks.Get(!object.isTruncated, "centered sphere is not truncated");
    checks.Get(
        object.areaValidity == SurfaceMetricValidity::Valid
            && object.areaModelUnit2.has_value(),
        "sphere area is valid");
    checks.Get(
        object.volumeValidity == SurfaceMetricValidity::Valid
            && object.volumeModelUnit3.has_value(),
        "sphere volume is valid");
    const double expectedArea = 4.0 * 3.14159265358979323846
        * radius * radius;
    const double expectedVolume = 4.0 / 3.0 * 3.14159265358979323846
        * radius * radius * radius;
    checks.Get(
        object.areaModelUnit2
            && std::abs(*object.areaModelUnit2 - expectedArea)
                / expectedArea <= 0.05,
        "sphere area agrees with the analytic value within 5 percent");
    checks.Get(
        object.volumeModelUnit3
            && std::abs(*object.volumeModelUnit3 - expectedVolume)
                / expectedVolume <= 0.05,
        "sphere volume agrees with the analytic value within 5 percent");
    checks.Get(
        object.voxelVolumeModelUnit3 && object.volumeModelUnit3
            && std::abs(*object.voxelVolumeModelUnit3 - *object.volumeModelUnit3)
                / std::max(*object.volumeModelUnit3, 1e-12) <= 0.15,
        "sphere voxel volume agrees with signed volume within 15 percent");
    const auto cropped = BuildSnapshot(
        {32, 32, 32}, {1, 1, 1}, {0, 0, 0}, {1, 0, 0, 0, 1, 0, 0, 0, 1}, VTK_FLOAT,
        [radius](const Point3& p) {
            return GetSmoothInside(std::hypot(p[0] - 15.5, p[1] - 15.5, p[2] - 15.5) - radius);
        },
        [](const Point3& p) { return p[0] <= 16.0; });
    const auto croppedResult = Build(cropped, GetParams());
    checks.Get(croppedResult.status == SurfaceResultStatus::Succeeded && !croppedResult.objects.empty(),
        "cropped validity produces a surface");
    if (!croppedResult.objects.empty()) {
        const auto& croppedObject = croppedResult.objects.front();
        checks.Get(croppedObject.isTruncated, "crop boundary is marked truncated");
        checks.Get(croppedObject.totalAreaModelUnit2 && *croppedObject.totalAreaModelUnit2 > 0,
            "cropped object has a nonzero total area");
        checks.Get(croppedObject.volumeModelUnit3 && *croppedObject.volumeModelUnit3 > 0
                && croppedObject.volumeMethod == SurfaceVolumeMethod::Voxel,
            "cropped object reports a nonzero voxel volume");
        checks.Get(croppedObject.volumeValidity != SurfaceMetricValidity::Valid,
            "cropped volume is not certified as a closed volume");
    }
    std::vector<double> radialErrors;
    radialErrors.reserve(result.points.size());
    for (const SurfacePointRecord& point : result.points) {
        if (!GetPointAccepted(point)) continue;
        const double dx = point.positionModel[0] - 15.5;
        const double dy = point.positionModel[1] - 15.5;
        const double dz = point.positionModel[2] - 15.5;
        radialErrors.push_back(std::abs(
            std::sqrt(dx * dx + dy * dy + dz * dz) - radius));
    }
    std::sort(radialErrors.begin(), radialErrors.end());
    const double radialMean = radialErrors.empty()
        ? std::numeric_limits<double>::infinity()
        : std::accumulate(radialErrors.begin(), radialErrors.end(), 0.0)
            / static_cast<double>(radialErrors.size());
    const double radialP95 = radialErrors.empty()
        ? std::numeric_limits<double>::infinity()
        : radialErrors[std::min(
            radialErrors.size() - 1,
            static_cast<std::size_t>(0.95 * radialErrors.size()))];
    checks.Get(
        radialMean <= 0.15 && radialP95 <= 0.30,
        "sphere point distance meets mean/P95 subvoxel limits");
    checks.Get(
        result.acceptedPointCount == radialErrors.size()
            && result.acceptedPointCount + result.rejectedPointCount
                == result.points.size()
            && result.truncatedPointCount == 0,
        "sphere quality counters agree with independently accepted points");
    const MeshAudit audit = GetMeshAudit(result);
    checks.Get(
        audit.hasValidIndices
            && !audit.hasDegenerateTriangle
            && audit.boundaryEdgeCount == 0
            && audit.nonManifoldEdgeCount == 0
            && audit.isOrientationValid,
        "independent sphere mesh audit confirms closed oriented topology");
    const double diameterX = object.boundsModel[1] - object.boundsModel[0];
    const double diameterY = object.boundsModel[3] - object.boundsModel[2];
    const double diameterZ = object.boundsModel[5] - object.boundsModel[4];
    checks.Get(
        std::abs(diameterX - 2.0 * radius) <= 0.20
            && std::abs(diameterY - 2.0 * radius) <= 0.20
            && std::abs(diameterZ - 2.0 * radius) <= 0.20,
        "sphere diameter bias is at most 0.20 voxel");
}

void TestLargeSpherePartialVolume(Checks& checks)
{
    constexpr double radius = 40.0;
    constexpr double centre = 63.5;
    const auto source = BuildSnapshot(
        { 128, 128, 128 }, { 1, 1, 1 }, { 0, 0, 0 },
        { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, VTK_FLOAT,
        [radius, centre](const Point3& point) {
            const double dx = point[0] - centre;
            const double dy = point[1] - centre;
            const double dz = point[2] - centre;
            return GetSmoothInside(std::sqrt(dx * dx + dy * dy + dz * dz) - radius);
        });
    const auto result = Build(source, GetParams());
    checks.Get(result.status == SurfaceResultStatus::Succeeded && result.objects.size() == 1,
        "128^3 sphere produces one closed surface");
    if (result.objects.empty()) return;
    const auto& object = result.objects.front();
    checks.Get(object.isClosed && object.volumeValidity == SurfaceMetricValidity::Valid
            && object.volumeModelUnit3 && object.voxelVolumeModelUnit3,
        "128^3 sphere publishes signed and voxel volumes");
    if (!object.volumeModelUnit3 || !object.voxelVolumeModelUnit3) return;
    constexpr double pi = 3.14159265358979323846;
    const double analytic = 4.0 / 3.0 * pi * radius * radius * radius;
    const double signedRelative = std::abs(*object.volumeModelUnit3 - analytic) / analytic;
    const double voxelRelative = std::abs(*object.voxelVolumeModelUnit3 - *object.volumeModelUnit3)
        / *object.volumeModelUnit3;
    std::cout << "LARGE_SPHERE_VOLUME analytic=" << analytic
              << " signed=" << *object.volumeModelUnit3
              << " voxel=" << *object.voxelVolumeModelUnit3
              << " signedRel=" << signedRelative
              << " voxelRel=" << voxelRelative << std::endl;
    checks.Get(voxelRelative <= 0.005,
        "128^3 sphere voxel volume agrees with signed volume within 0.5 percent");
}

void TestCylinderDiameter(Checks& checks)
{
    constexpr Point3 center{ 19.5, 19.5, 19.5 };
    constexpr double radius = 7.0;
    constexpr double halfLength = 10.0;
    const auto cylinder = BuildSnapshot(
        { 40, 40, 40 },
        { 1.0, 1.0, 1.0 },
        { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0,
          0.0, 1.0, 0.0,
          0.0, 0.0, 1.0 },
        VTK_FLOAT,
        [center, radius, halfLength](const Point3& point) {
            const double dx = point[0] - center[0];
            const double dy = point[1] - center[1];
            const double radial = std::sqrt(dx * dx + dy * dy) - radius;
            const double axial = std::abs(point[2] - center[2]) - halfLength;
            return GetSmoothInside(std::max(radial, axial));
        });
    const auto result = Build(cylinder, GetParams());
    checks.Get(
        result.status == SurfaceResultStatus::Succeeded
            && result.objects.size() == 1,
        "cylinder surface succeeds");
    if (result.objects.empty()) return;
    const auto& object = result.objects.front();
    const double diameterX = object.boundsModel[1] - object.boundsModel[0];
    const double diameterY = object.boundsModel[3] - object.boundsModel[2];
    checks.Get(
        std::abs(diameterX - 2.0 * radius) <= 0.20
            && std::abs(diameterY - 2.0 * radius) <= 0.20,
        "cylinder diameter bias is at most 0.20 voxel");
}

void TestComponentSelection(Checks& checks)
{
    constexpr Point3 largeCenter{ 10.0, 15.5, 15.5 };
    constexpr Point3 smallCenter{ 25.0, 15.5, 15.5 };
    const auto twoObjects = BuildSnapshot(
        { 36, 32, 32 },
        { 1.0, 1.0, 1.0 },
        { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0,
          0.0, 1.0, 0.0,
          0.0, 0.0, 1.0 },
        VTK_FLOAT,
        [largeCenter, smallCenter](const Point3& point) {
            const auto distance = [&point](
                const Point3& center, const double radius) {
                const double dx = point[0] - center[0];
                const double dy = point[1] - center[1];
                const double dz = point[2] - center[2];
                return std::sqrt(dx * dx + dy * dy + dz * dz) - radius;
            };
            return GetSmoothInside(std::min(
                distance(largeCenter, 5.0),
                distance(smallCenter, 3.0)));
        });

    auto allParams = GetParams();
    allParams.componentSelection = SurfaceComponentSelection::All;
    const auto all = Build(twoObjects, allParams);
    checks.Get(all.objects.size() == 2, "All selects both separated objects");

    auto largestParams = GetParams();
    largestParams.componentSelection = SurfaceComponentSelection::Largest;
    const auto largest = Build(twoObjects, largestParams);
    checks.Get(largest.objects.size() == 1, "Largest selects one object");
    if (!largest.objects.empty()) {
        const double centerX = 0.5 * (
            largest.objects[0].boundsModel[0]
            + largest.objects[0].boundsModel[1]);
        checks.Get(
            std::abs(centerX - largeCenter[0]) < 0.5,
            "Largest selects the larger sphere");
    }

    auto seededParams = GetParams();
    seededParams.componentSelection = SurfaceComponentSelection::Seeded;
    seededParams.seedModelPoint = smallCenter;
    const auto seeded = Build(twoObjects, seededParams);
    checks.Get(seeded.objects.size() == 1, "Seeded selects one object");
    if (!seeded.objects.empty()) {
        const double centerX = 0.5 * (
            seeded.objects[0].boundsModel[0]
            + seeded.objects[0].boundsModel[1]);
        checks.Get(
            std::abs(centerX - smallCenter[0]) < 0.5,
            "Seeded selects the nearest sphere");
    }
}

void TestRoiAndInvalidGeometry(Checks& checks)
{
    auto roiParams = GetParams();
    const auto source=BuildSphere();
    const auto roi=BuildRoi(source,{0,15.5,0,31,0,31});
    roiParams.analysisRoi=roi->GetRevision();
    const auto truncated = Build(source, roiParams, roi);
    checks.Get(
        truncated.status == SurfaceResultStatus::Succeeded
            && !truncated.objects.empty(),
        "ROI produces a partial surface");
    const auto full=Build(source,GetParams());
    checks.Get(truncated.points.size()==full.points.size() && truncated.triangleIndices==full.triangleIndices,
        "ROI retains the complete measured parent surface");
    checks.Get(truncated.selectedAreaMM2>0 && !truncated.selection.empty(),"ROI produces actual selected surface pieces");
    bool selectedInside=true;
    for(const auto& piece:truncated.selection)for(const auto& p:piece.points)
        selectedInside=selectedInside && p[0]>=-1e-8 && p[0]<=15.5+1e-8;
    checks.Get(selectedInside,"selected surface pieces stay in the ROI without caps");
    if(!truncated.objects.empty() && !full.objects.empty())
        checks.Get(truncated.objects.front().volumeModelUnit3==full.objects.front().volumeModelUnit3,
            "ROI selection does not change complete-parent volume");
    auto outsideParams=GetParams();
    const auto outsideRoi=BuildRoi(source,{100,110,100,110,100,110});
    outsideParams.analysisRoi=outsideRoi->GetRevision();
    const auto outside=Build(source,outsideParams,outsideRoi);
    checks.Get(outside.status==SurfaceResultStatus::Succeeded && outside.selection.empty()
        && outside.triangleIndices==full.triangleIndices,"empty ROI selection remains empty with complete parent support");

    const auto singular = BuildSnapshot(
        { 8, 8, 8 },
        { 1.0, 1.0, 1.0 },
        { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0,
          0.0, 0.0, 0.0,
          0.0, 0.0, 1.0 },
        VTK_FLOAT,
        [](const Point3& point) { return point[0] < 3.5 ? 1000.0 : 0.0; });
    const auto singularResult = Build(singular, GetParams());
    checks.Get(
        singularResult.failureReason
            == SurfaceFailureReason::InvalidGeometry,
        "non-invertible direction is rejected");
}

void TestDirectionExtentAndDeterminism(Checks& checks)
{
    constexpr double angle = 0.35;
    const std::array<double, 9> direction{
        std::cos(angle), -std::sin(angle), 0.0,
        std::sin(angle), std::cos(angle), 0.0,
        0.0, 0.0, 1.0
    };
    constexpr double boundary = 5.25;
    const auto rotated = BuildPlane(
        VTK_FLOAT,
        boundary,
        { 0.7, 1.3, 2.0 },
        direction);
    auto params = GetParams();
    const auto first = Build(rotated, params);
    const auto second = Build(rotated, params);
    checks.Get(
        first.status == SurfaceResultStatus::Succeeded,
        "rotated non-equidistant geometry succeeds");
    checks.Get(
        GetPlaneMeanError(first, boundary) <= 0.15,
        "rotated geometry uses model-space gradients");
    checks.Get(
        first.parameterFingerprint == second.parameterFingerprint
            && first.points.size() == second.points.size()
            && first.triangleIndices == second.triangleIndices,
        "repeated builds preserve identity and topology order");
    bool coordinatesEqual = first.points.size() == second.points.size();
    for (std::size_t index = 0;
        coordinatesEqual && index < first.points.size(); ++index) {
        coordinatesEqual = first.points[index].positionModel
            == second.points[index].positionModel;
    }
    checks.Get(coordinatesEqual, "repeated builds preserve point coordinates");

    auto changedParams = params;
    changedParams.seedFraction = .6;
    const auto changed = Build(rotated, changedParams);
    checks.Get(
        changed.status == SurfaceResultStatus::Succeeded
            && changed.parameterFingerprint != first.parameterFingerprint,
        "resolved parameter changes produce a new fingerprint");
    auto changedMethod = params;
    changedMethod.method = static_cast<SurfaceDeterminationMethod>(0);
    const auto changedMethodResult = Build(rotated, changedMethod);
    checks.Get(
        changedMethodResult.status == SurfaceResultStatus::Failed,
        "retired method has no algorithm dispatch");

    const auto nonzeroExtent = BuildSnapshot(
        { 16, 12, 10 },
        { 1.0, 1.0, 1.0 },
        { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0,
          0.0, 1.0, 0.0,
          0.0, 0.0, 1.0 },
        VTK_FLOAT,
        [](const Point3& point) {
            return GetSmoothInside(point[0] - 10.35);
        },
        {},
        1,
        { 3, -2, 4 });
    const auto extentResult = Build(nonzeroExtent, GetParams());
    checks.Get(
        extentResult.status == SurfaceResultStatus::Succeeded,
        "nonzero VTK extent is supported");
}

template <class Value>
bool SameArray(const MeshReadArray<Value>& left, const MeshReadArray<Value>& right)
{
    if (left.size() != right.size()) return false;
    for (std::size_t offset = 0; offset < left.size();) {
        const auto first = left.GetChunk(offset, 8192);
        const auto second = right.GetChunk(offset, 8192);
        if (first.error != MeshReadError::None || second.error != MeshReadError::None
            || first.values.size() != second.values.size()) return false;
        if (!first.values.empty()
            && std::memcmp(first.values.data(), second.values.data(),
                first.values.size() * sizeof(Value)) != 0) return false;
        offset = first.nextOffset;
    }
    return true;
}

bool SameFields(const std::vector<MeshField>& left, const std::vector<MeshField>& right)
{
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].name != right[index].name
            || left[index].componentCount != right[index].componentCount
            || left[index].activeRoles != right[index].activeRoles
            || !SameArray(left[index].values, right[index].values)) return false;
    }
    return true;
}

void TestPreparedGeometryPathsAgree(Checks& checks)
{
    auto result = Build(BuildPlane(), GetParams());
    checks.Get(result.status == SurfaceResultStatus::Succeeded,
        "prepared geometry source succeeds");
    if (result.status != SurfaceResultStatus::Succeeded) return;
    const SurfaceCancelCheck none = [] { return false; };
    // 预算 0 强制惰性路径；无预算走融合物化路径，两条路径必须逐位一致。
    const auto lazy = PrepareSurfaceGeometry(result, "RAS", true, none, {}, WorkLimit(0));
    const auto materialized = PrepareSurfaceGeometry(result, "RAS", true, none, {}, WorkLimit());
    checks.Get(lazy && lazy->mesh, "lazy prepared geometry is available");
    checks.Get(materialized && materialized->mesh,
        "materialized prepared geometry is available");
    if (!lazy || !lazy->mesh || !materialized || !materialized->mesh) return;
    checks.Get(SameArray(lazy->mesh->GetPointValues(), materialized->mesh->GetPointValues()),
        "prepared point coordinates are bit-identical");
    checks.Get(SameArray(lazy->mesh->GetTriangleIndices(), materialized->mesh->GetTriangleIndices()),
        "prepared triangle indices are bit-identical");
    checks.Get(SameFields(lazy->mesh->GetPointFields(), materialized->mesh->GetPointFields()),
        "prepared point fields are bit-identical");
    checks.Get(SameFields(lazy->mesh->GetCellFields(), materialized->mesh->GetCellFields()),
        "prepared cell fields are bit-identical");
}
// 组件顺序的两条路径（内存基数排序 / 文件后备归并）必须逐位一致。
void TestComponentOrderFallbackMatches(Checks& checks)
{
    constexpr double radius = 18.0;
    const auto source = BuildSnapshot(
        { 64, 64, 64 }, { 1, 1, 1 }, { 0, 0, 0 },
        { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, VTK_FLOAT,
        [radius](const Point3& point) {
            const double dx = point[0] - 31.5;
            const double dy = point[1] - 31.5;
            const double dz = point[2] - 31.5;
            return GetSmoothInside(std::sqrt(dx * dx + dy * dy + dz * dz) - radius);
        });
    const auto memory = Build(source, GetParams());
    // 阈值 1 字节强制文件后备路径；两条路径的全序相同，结果逐位一致。
    const auto file = SurfaceDeterminationAlgorithm::BuildSurface(
        source, GetParams(), 128U * 1024U * 1024U, [] { return false; }, {}, {}, 1U);
    bool same = memory.status == SurfaceResultStatus::Succeeded
        && file.status == memory.status
        && memory.points.size() == file.points.size()
        && memory.triangleIndices.size() == file.triangleIndices.size()
        && memory.objects.size() == file.objects.size();
    for (std::size_t i = 0; same && i < memory.triangleIndices.size(); ++i)
        same = memory.triangleIndices[i] == file.triangleIndices[i];
    for (std::size_t i = 0; same && i < memory.points.size(); ++i) {
        const auto& left = memory.points[i];
        const auto& right = file.points[i];
        same = std::memcmp(left.positionModel.data(), right.positionModel.data(),
                   sizeof(left.positionModel)) == 0
            && std::memcmp(left.normalModel.data(), right.normalModel.data(),
                   sizeof(left.normalModel)) == 0
            && left.flags == right.flags && left.objectIndex == right.objectIndex
            && left.interfaceIndex == right.interfaceIndex;
    }
    for (std::size_t i = 0; same && i < memory.objects.size(); ++i) {
        const auto& left = memory.objects[i];
        const auto& right = file.objects[i];
        same = left.firstPoint == right.firstPoint && left.pointCount == right.pointCount
            && left.firstTriangle == right.firstTriangle
            && left.triangleCount == right.triangleCount
            && left.volumeValidity == right.volumeValidity
            && left.volumeModelUnit3 == right.volumeModelUnit3
            && left.voxelVolumeModelUnit3 == right.voxelVolumeModelUnit3;
    }
    checks.Get(same,
        "component order memory and file fallback paths publish identical surfaces");
    std::cout << "COMPONENT_ORDER_TIMING memoryMs=" << memory.componentsMs
              << " fileMs=" << file.componentsMs << std::endl;
}

// 种子稠密边表与原 PagedMap 路径必须逐位一致（默认、强制稠密、强制文件后备三条）。
void TestSeedEdgeTableFallbackMatches(Checks& checks)
{
    constexpr double radius = 18.0;
    const auto source = BuildSnapshot(
        { 64, 64, 64 }, { 1, 1, 1 }, { 0, 0, 0 },
        { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, VTK_FLOAT,
        [radius](const Point3& point) {
            const double dx = point[0] - 31.5;
            const double dy = point[1] - 31.5;
            const double dz = point[2] - 31.5;
            return GetSmoothInside(std::sqrt(dx * dx + dy * dy + dz * dz) - radius);
        });
    const auto build = [&](std::uint64_t denseBytes) {
        return SurfaceDeterminationAlgorithm::BuildSurface(
            source, GetParams(), 128U * 1024U * 1024U, [] { return false; }, {}, {}, 0, denseBytes);
    };
    const auto dense = build(1U << 30);
    const auto paged = build(1U);
    bool same = dense.status == SurfaceResultStatus::Succeeded
        && paged.status == dense.status
        && dense.points.size() == paged.points.size()
        && dense.triangleIndices.size() == paged.triangleIndices.size()
        && dense.objects.size() == paged.objects.size();
    for (std::size_t i = 0; same && i < dense.triangleIndices.size(); ++i)
        same = dense.triangleIndices[i] == paged.triangleIndices[i];
    for (std::size_t i = 0; same && i < dense.points.size(); ++i) {
        const auto& left = dense.points[i];
        const auto& right = paged.points[i];
        same = std::memcmp(left.positionModel.data(), right.positionModel.data(),
                   sizeof(left.positionModel)) == 0
            && std::memcmp(left.normalModel.data(), right.normalModel.data(),
                   sizeof(left.normalModel)) == 0
            && left.flags == right.flags && left.objectIndex == right.objectIndex;
    }
    checks.Get(same,
        "seed dense edge table and paged map paths publish identical surfaces");
    std::cout << "SEED_EDGE_TIMING denseMs=" << dense.execution.seedMs
              << " pagedMs=" << paged.execution.seedMs << std::endl;
}

// DEF-3H-13：诊断类标志（锐边/材料交界）不应使闭合对象失去体积认证；
// 体积必须按全体三角形完整累加，面积比例低于 50% 仍为 InsufficientQuality，截断仍为 Truncated。
void TestDiagnosticFlagVolumeValidity(Checks& checks)
{
    constexpr double halfExtent = 10.0;
    const auto box = BuildSnapshot(
        { 32, 32, 32 }, { 1, 1, 1 }, { 0, 0, 0 },
        { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, VTK_FLOAT,
        [halfExtent](const Point3& point) {
            const auto distance = std::max({
                std::abs(point[0] - 15.5),
                std::abs(point[1] - 15.5),
                std::abs(point[2] - 15.5) }) - halfExtent;
            return GetSmoothInside(distance);
        });
    const auto result = Build(box, GetParams());
    checks.Get(result.status == SurfaceResultStatus::Succeeded && result.objects.size() == 1,
        "closed sharp-edged box produces one object");
    if (result.objects.empty()) return;
    const auto& object = result.objects.front();
    std::size_t sharpCorners = 0;
    for (const auto& point : result.points)
        if ((static_cast<std::uint32_t>(point.flags)
                & static_cast<std::uint32_t>(SurfacePointFlags::SharpCorner)) != 0) ++sharpCorners;
    checks.Get(sharpCorners > 0, "sharp-edged fixture actually carries SharpCorner diagnostics");
    checks.Get(object.isClosed && object.isManifold && object.isOrientationValid && !object.isTruncated,
        "sharp-edged box is closed, manifold, oriented and untruncated");
    checks.Get(object.validAreaRatio >= 0.5,
        "sharp-corner diagnostics keep at least half of the measured area valid");
    checks.Get(object.volumeValidity == SurfaceMetricValidity::Valid
            && object.volumeMethod == SurfaceVolumeMethod::Signed,
        "closed box with tolerated diagnostics keeps certified signed volume");
    double signedSum = 0.0;
    for (std::size_t triangle = 0; triangle < object.triangleCount; ++triangle) {
        const auto& a = result.points[result.triangleIndices[(object.firstTriangle + triangle) * 3]].positionModel;
        const auto& b = result.points[result.triangleIndices[(object.firstTriangle + triangle) * 3 + 1]].positionModel;
        const auto& c = result.points[result.triangleIndices[(object.firstTriangle + triangle) * 3 + 2]].positionModel;
        signedSum += (a[0] * (b[1] * c[2] - b[2] * c[1])
            + a[1] * (b[2] * c[0] - b[0] * c[2])
            + a[2] * (b[0] * c[1] - b[1] * c[0])) / 6.0;
    }
    checks.Get(object.volumeModelUnit3
            && std::abs(*object.volumeModelUnit3 - std::abs(signedSum))
                <= 1e-9 * std::max(1.0, std::abs(signedSum)),
        "certified volume accumulates every triangle instead of a flagged prefix");
    checks.Get(object.voxelVolumeModelUnit3 && object.volumeModelUnit3
            && std::abs(*object.voxelVolumeModelUnit3 - *object.volumeModelUnit3)
                <= 0.15 * std::max(*object.volumeModelUnit3, 1e-12),
        "signed and voxel volumes agree for the untruncated box");

    // 有效面积 < 50% 的闭合对象在当前材料流程中不可构造：非容忍标志要么来自有效域/数据
    // 边界（同点即置 isTruncated，GetVolumeValidity 先返回 Truncated），要么来自退化三角形
    // （先返回 NonManifold）；SharpCorner/MaterialJunction 已按本口径放行。因此端到端固定
    // “≥50% 认证”（上方断言）和“截断优先”（下方断言）两个可观察分支，hasQuality=false
    // 分支由 ContractTests 对 SurfaceValidityRules 共享规则直接覆盖，逐标志拒绝由表驱动覆盖。

    // 有效域裁切仍优先报告 Truncated，不被面积/体积口径放宽掩盖。
    const auto croppedBox = BuildSnapshot(
        { 32, 32, 32 }, { 1, 1, 1 }, { 0, 0, 0 },
        { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, VTK_FLOAT,
        [halfExtent](const Point3& point) {
            const auto distance = std::max({
                std::abs(point[0] - 15.5),
                std::abs(point[1] - 15.5),
                std::abs(point[2] - 15.5) }) - halfExtent;
            return GetSmoothInside(distance);
        },
        [](const Point3& point) { return point[0] <= 15.5; });
    const auto truncated = Build(croppedBox, GetParams());
    checks.Get(truncated.status == SurfaceResultStatus::Succeeded && !truncated.objects.empty(),
        "cropped-validity box produces a surface");
    if (!truncated.objects.empty()) {
        const auto& truncatedObject = truncated.objects.front();
        checks.Get(truncatedObject.isTruncated
                && truncatedObject.volumeValidity == SurfaceMetricValidity::Truncated
                && truncatedObject.volumeMethod != SurfaceVolumeMethod::Signed,
            "truncated box keeps the Truncated volume verdict");
    }
}

// DEF-3H-07：Largest 以三角形数为主键，开放截断主体必须胜过闭合小碎片；
// All 仍按原体积优先键发布，minimumObjectVoxels 仍只过滤闭合组件。
void TestLargestPrefersOpenMainBody(Checks& checks)
{
    constexpr Point3 sphereCenter{ 6.0, 6.0, 6.0 };
    const auto source = BuildSnapshot(
        { 32, 32, 32 }, { 1, 1, 1 }, { 0, 0, 0 },
        { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, VTK_FLOAT,
        [sphereCenter](const Point3& point) {
            const double dx = point[0] - sphereCenter[0];
            const double dy = point[1] - sphereCenter[1];
            const double dz = point[2] - sphereCenter[2];
            const auto sphere = std::sqrt(dx * dx + dy * dy + dz * dz) - 3.0;
            // 厚 2.4 体素的平面片跨越整个体积边界：开放大组件与闭合小球彼此分离。
            const auto sheet = std::abs(point[2] - 22.5) - 1.2;
            return GetSmoothInside(std::min(sphere, sheet));
        });
    auto allParams = GetParams();
    allParams.componentSelection = SurfaceComponentSelection::All;
    const auto all = Build(source, allParams);
    checks.Get(all.objects.size() >= 2 && all.objects.front().isClosed,
        "open sheets and closed sphere form separate components");
    if (all.objects.size() >= 2) {
        checks.Get(!all.objects[1].isClosed,
            "All publishes the closed volume-first component before open sheets");
        checks.Get(all.objects.front().triangleCount < all.objects[1].triangleCount,
            "open main body has more triangles than the closed fragment");
        checks.Get(all.objects[1].volumeValidity != SurfaceMetricValidity::Valid,
            "open sheet is never certified as a closed volume");
    }
    auto largestParams = GetParams();
    largestParams.componentSelection = SurfaceComponentSelection::Largest;
    const auto largest = Build(source, largestParams);
    checks.Get(largest.objects.size() == 1, "Largest selects exactly one component");
    if (!largest.objects.empty() && all.objects.size() >= 2) {
        checks.Get(!largest.objects[0].isClosed
                && largest.objects[0].triangleCount == all.objects[1].triangleCount,
            "Largest keeps the open main body instead of the closed fragment");
    }
    // minimumObjectVoxels 只过滤闭合小碎片；开放主体不受该阈值影响。
    largestParams.minimumObjectVoxels = 1000000;
    const auto filtered = Build(source, largestParams);
    checks.Get(filtered.objects.size() == 1 && !filtered.objects[0].isClosed,
        "minimum object voxels filters only the closed fragment");
}

} // namespace

int GetSurfaceGeometryFailCount()
{
    Checks checks;
    TestSphereMetrics(checks);
    TestLargeSpherePartialVolume(checks);
    TestCylinderDiameter(checks);
    TestComponentSelection(checks);
    TestLargestPrefersOpenMainBody(checks);
    TestDiagnosticFlagVolumeValidity(checks);
    TestRoiAndInvalidGeometry(checks);
    TestDirectionExtentAndDeterminism(checks);
    TestPreparedGeometryPathsAgree(checks);
    TestComponentOrderFallbackMatches(checks);
    TestSeedEdgeTableFallbackMatches(checks);
    return checks.failureCount;
}
