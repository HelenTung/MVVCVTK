#include "RoiAnalyticDomainBoundary.h"
#include "RoiSparseClipping.h"

#include <vtkCellArray.h>
#include <vtkCleanPolyData.h>
#include <vtkClipPolyData.h>
#include <vtkImplicitFunction.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace {

using Point = RoiSparse::Point;
using Matrix = RoiSparse::Matrix;

// 平面排列单元上限：超过时退回通用裁剪，避免布尔叶很多时单元数二次增长。
constexpr std::size_t kMaxPlanarCells = 4096;
// 与 RoiAnalyticDisplay 的三角化阈值一致：面积为零的退化三角不进入显示几何。
constexpr double kAreaEpsilon = 1e-24;

double GetPlaneValue(const RoiAnalyticDomainBoundary::ClipPlane& plane, const Point& point)
{
    return plane.normal[0] * point[0] + plane.normal[1] * point[1]
        + plane.normal[2] * point[2] + plane.offset;
}

bool PlaneCrossesPolygon(const std::vector<Point>& polygon,
    const RoiAnalyticDomainBoundary::ClipPlane& plane)
{
    bool positive = false;
    bool negative = false;
    for (const auto& point : polygon) {
        const double value = GetPlaneValue(plane, point);
        positive = positive || value > 0.0;
        negative = negative || value < 0.0;
    }
    return positive && negative;
}

// 凸多边形按平面切分：交点线性插值，两侧都保留落在平面上的顶点。
void SplitPolygon(const std::vector<Point>& polygon,
    const RoiAnalyticDomainBoundary::ClipPlane& plane,
    std::vector<Point>& positive, std::vector<Point>& negative)
{
    positive.clear();
    negative.clear();
    positive.reserve(polygon.size() + 2);
    negative.reserve(polygon.size() + 2);
    for (std::size_t index = 0; index < polygon.size(); ++index) {
        const auto& a = polygon[index];
        const auto& b = polygon[(index + 1) % polygon.size()];
        const double valueA = GetPlaneValue(plane, a);
        const double valueB = GetPlaneValue(plane, b);
        if (valueA >= 0.0) {
            positive.push_back(a);
        }
        if (valueA <= 0.0) {
            negative.push_back(a);
        }
        if ((valueA < 0.0 && valueB > 0.0) || (valueA > 0.0 && valueB < 0.0)) {
            const double t = valueA / (valueA - valueB);
            const Point crossing{a[0] + (b[0] - a[0]) * t,
                a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
            positive.push_back(crossing);
            negative.push_back(crossing);
        }
    }
}

double GetWeldTolerance(vtkPolyData* surface)
{
    double bounds[6]{};
    surface->GetBounds(bounds);
    const double diagonal = std::hypot(bounds[1] - bounds[0],
        std::hypot(bounds[3] - bounds[2], bounds[5] - bounds[4]));
    double magnitude = 0.0;
    for (const double value : bounds) {
        magnitude = std::max(magnitude, std::abs(value));
    }
    return diagonal * 1e-9 + magnitude * 1e-12;
}

double GetDeterminant(const Matrix& matrix)
{
    return matrix[0] * (matrix[5] * matrix[10] - matrix[6] * matrix[9])
        - matrix[1] * (matrix[4] * matrix[10] - matrix[6] * matrix[8])
        + matrix[2] * (matrix[4] * matrix[9] - matrix[5] * matrix[8]);
}

} // namespace

namespace RoiAnalyticDomainBoundary {

vtkSmartPointer<vtkPolyData> BuildWeldedBoxSurface(const Matrix& boxToSource, int subdivisions)
{
    const int steps = std::max(1, subdivisions);
    const double determinant = GetDeterminant(boxToSource);
    const bool mirrored = std::isfinite(determinant) && determinant < 0.0;
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    std::map<std::array<int, 3>, vtkIdType> pointIds;
    const auto insertPoint = [&](const Point& local) {
        const std::array<int, 3> key{
            static_cast<int>(std::lround(local[0] * steps)),
            static_cast<int>(std::lround(local[1] * steps)),
            static_cast<int>(std::lround(local[2] * steps))};
        const auto found = pointIds.find(key);
        if (found != pointIds.end()) {
            return found->second;
        }
        const auto id = points->InsertNextPoint(RoiSparse::Map(boxToSource, local).data());
        pointIds.emplace(key, id);
        return id;
    };
    vtkNew<vtkCellArray> faces;
    const std::array<std::array<double, 2>, 4> corners{{
        {{-1.0, -1.0}}, {{1.0, -1.0}}, {{1.0, 1.0}}, {{-1.0, 1.0}}}};
    for (int axis = 0; axis < 3; ++axis) {
        const int u = (axis + 1) % 3;
        const int v = (axis + 2) % 3;
        for (int side = 0; side < 2; ++side) {
            const double fixed = side == 0 ? -1.0 : 1.0;
            const bool reverse = (side == 0) != mirrored;
            for (int i = 0; i < steps; ++i) {
                const double u0 = -1.0 + 2.0 * i / steps;
                const double u1 = -1.0 + 2.0 * (i + 1) / steps;
                for (int j = 0; j < steps; ++j) {
                    const double v0 = -1.0 + 2.0 * j / steps;
                    const double v1 = -1.0 + 2.0 * (j + 1) / steps;
                    const std::array<std::array<double, 2>, 4> cell{{
                        {{u0, v0}}, {{u1, v0}}, {{u1, v1}}, {{u0, v1}}}};
                    std::array<vtkIdType, 4> ids{};
                    for (int corner = 0; corner < 4; ++corner) {
                        Point local{};
                        local[axis] = fixed;
                        local[u] = cell[corner][0];
                        local[v] = cell[corner][1];
                        ids[corner] = insertPoint(local);
                    }
                    if (reverse) {
                        std::swap(ids[1], ids[3]);
                    }
                    const vtkIdType first[3]{ids[0], ids[1], ids[2]};
                    const vtkIdType second[3]{ids[0], ids[2], ids[3]};
                    faces->InsertNextCell(3, first);
                    faces->InsertNextCell(3, second);
                }
            }
        }
    }
    auto result = vtkSmartPointer<vtkPolyData>::New();
    result->SetPoints(points);
    result->SetPolys(faces);
    return result;
}

vtkSmartPointer<vtkPolyData> BuildPlanarBoxBoundary(const Matrix& boxToSource,
    const std::vector<ClipPlane>& planes,
    const std::function<double(const Point&)>& clipValue, double epsilon,
    const std::function<void()>& checkpoint)
{
    if (!clipValue) {
        return nullptr;
    }
    const double determinant = GetDeterminant(boxToSource);
    const bool mirrored = std::isfinite(determinant) && determinant < 0.0;
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    vtkNew<vtkCellArray> faces;
    const std::array<std::array<double, 2>, 4> corners{{
        {{-1.0, -1.0}}, {{1.0, -1.0}}, {{1.0, 1.0}}, {{-1.0, 1.0}}}};
    for (int axis = 0; axis < 3; ++axis) {
        const int u = (axis + 1) % 3;
        const int v = (axis + 2) % 3;
        for (int side = 0; side < 2; ++side) {
            if (checkpoint) {
                checkpoint();
            }
            const double fixed = side == 0 ? -1.0 : 1.0;
            std::vector<Point> face;
            face.reserve(4);
            for (const auto& corner : corners) {
                Point local{};
                local[axis] = fixed;
                local[u] = corner[0];
                local[v] = corner[1];
                face.push_back(RoiSparse::Map(boxToSource, local));
            }
            if ((side == 0) != mirrored) {
                std::reverse(face.begin(), face.end());
            }
            std::vector<std::vector<Point>> cells;
            cells.push_back(std::move(face));
            for (const auto& plane : planes) {
                if (checkpoint) {
                    checkpoint();
                }
                std::vector<std::vector<Point>> next;
                next.reserve(cells.size());
                for (const auto& cell : cells) {
                    std::vector<Point> positive;
                    std::vector<Point> negative;
                    if (PlaneCrossesPolygon(cell, plane)) {
                        SplitPolygon(cell, plane, positive, negative);
                    } else {
                        positive = cell;
                    }
                    if (positive.size() >= 3) {
                        next.push_back(std::move(positive));
                    }
                    if (negative.size() >= 3) {
                        next.push_back(std::move(negative));
                    }
                }
                cells = std::move(next);
                if (cells.empty()) {
                    break;
                }
                if (cells.size() > kMaxPlanarCells) {
                    return nullptr;
                }
            }
            for (const auto& cell : cells) {
                if (checkpoint) {
                    checkpoint();
                }
                Point center{};
                for (const auto& point : cell) {
                    center[0] += point[0];
                    center[1] += point[1];
                    center[2] += point[2];
                }
                const double scale = 1.0 / static_cast<double>(cell.size());
                center[0] *= scale;
                center[1] *= scale;
                center[2] *= scale;
                if (clipValue(center) + epsilon <= 0.0) {
                    continue;
                }
                std::vector<vtkIdType> ids;
                ids.reserve(cell.size());
                for (const auto& point : cell) {
                    ids.push_back(points->InsertNextPoint(point.data()));
                }
                for (std::size_t index = 1; index + 1 < ids.size(); ++index) {
                    const auto first = RoiSparse::Sub(cell[index], cell[0]);
                    const auto second = RoiSparse::Sub(cell[index + 1], cell[0]);
                    const auto normal = RoiSparse::Cross(first, second);
                    if (RoiSparse::Dot(normal, normal) <= kAreaEpsilon) {
                        continue;
                    }
                    const vtkIdType triangle[3]{ids[0], ids[index], ids[index + 1]};
                    faces->InsertNextCell(3, triangle);
                }
            }
        }
    }
    auto surface = vtkSmartPointer<vtkPolyData>::New();
    surface->SetPoints(points);
    surface->SetPolys(faces);
    if (surface->GetNumberOfPolys() == 0) {
        return surface;
    }
    return WeldSurface(surface, checkpoint);
}

bool AppendClippedDomainBoundary(vtkPolyData* surface, vtkImplicitFunction* clipFunction,
    const std::function<void()>& checkpoint, const std::function<void(vtkPolyData*)>& append)
{
    if (!surface || !clipFunction || !append) {
        return false;
    }
    if (!surface->GetPoints() || surface->GetNumberOfPolys() == 0) {
        return false;
    }
    vtkNew<vtkClipPolyData> clip;
    clip->SetInputData(surface);
    clip->SetClipFunction(clipFunction);
    clip->SetValue(0.0);
    clip->InsideOutOff();
    clip->GenerateClipScalarsOff();
    clip->GenerateClippedOutputOff();
    RoiSparse::UpdateGeometry(clip, checkpoint);
    auto* output = clip->GetOutput();
    if (!output || output->GetNumberOfPolys() == 0) {
        return false;
    }
    auto welded = WeldSurface(output, checkpoint);
    if (!welded || welded->GetNumberOfPolys() == 0) {
        return false;
    }
    append(welded);
    return true;
}

vtkSmartPointer<vtkPolyData> WeldSurface(vtkPolyData* surface,
    const std::function<void()>& checkpoint)
{
    if (!surface || !surface->GetPoints() || surface->GetNumberOfPoints() == 0) {
        return nullptr;
    }
    vtkNew<vtkCleanPolyData> clean;
    clean->SetInputData(surface);
    clean->SetToleranceIsAbsolute(true);
    clean->SetAbsoluteTolerance(GetWeldTolerance(surface));
    clean->PointMergingOn();
    RoiSparse::UpdateGeometry(clean, checkpoint);
    auto* output = clean->GetOutput();
    if (!output || output->GetNumberOfPoints() == 0) {
        return nullptr;
    }
    auto result = vtkSmartPointer<vtkPolyData>::New();
    result->ShallowCopy(output);
    return result;
}

} // namespace RoiAnalyticDomainBoundary
