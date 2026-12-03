#include "RoiAnalyticDisplay.h"
#include "RoiAnalyticDomainBoundary.h"
#include "RoiSparseClipping.h"

#include <vtkAppendPolyData.h>
#include <vtkCellArray.h>
#include <vtkClipPolyData.h>
#include <vtkFeatureEdges.h>
#include <vtkImplicitFunction.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataNormals.h>
#include <vtkReverseSense.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace {
using Point = RoiSparse::Point;
using Matrix = RoiSparse::Matrix;

// 叶覆盖值：远大于任何几何尺度，min/max 组合后仍保持布尔语义。
// 不取 1e30：vtkClipPolyData 的边交点 t = da/(da-db) 在巨大哨兵下会灾难性
// 精度坍缩（两个 1e30 量级相减），有限大值仍能支配所有实际几何值。
constexpr double kLeafInside = 1e6;
constexpr double kLeafOutside = -1e6;
constexpr int kRingSegments = 96;
// 多布尔叶定义时盒面网格细分：只加密送入 vtkClipPolyData 的输入，保证与
// 其他叶子/数据域的交线不会因整面大三角（角点同号）被漏裁。
constexpr int kBoxFaceSubdivisions = 16;

bool GetShapeAnalytic(const RoiShape shape)
{
    switch (shape) {
    case RoiShape::Box:
    case RoiShape::HalfSpace:
    case RoiShape::Sphere:
    case RoiShape::Cylinder:
    case RoiShape::Cone:
    case RoiShape::Ellipsoid:
    case RoiShape::EllipticCylinder:
    case RoiShape::RoundedRectangle:
        return true;
    default:
        return false;
    }
}

// 局部单位长度对应的源空间长度下界：逆矩阵行长越大，世界尺度越小。
double GetLocalWorldScale(const Matrix& inverse)
{
    const double rows[3] = {
        std::hypot(inverse[0], inverse[1], inverse[2]),
        std::hypot(inverse[4], inverse[5], inverse[6]),
        std::hypot(inverse[8], inverse[9], inverse[10])};
    double maximum = 0;
    for (const double row : rows) {
        if (!std::isfinite(row) || row <= 0) return 0;
        maximum = std::max(maximum, row);
    }
    return maximum > 0 ? 1.0 / maximum : 0;
}

double GetPrimitiveValue(const RoiPrimitive& primitive, const Matrix& inverse,
    const RoiSparse::Domain& domain, const Point& point)
{
    (void)domain;
    switch (primitive.shape) {
    case RoiShape::Box:
    case RoiShape::Ellipsoid: {
        const auto local = RoiSparse::Map(inverse, point);
        if (!std::all_of(local.begin(), local.end(), [](double value) { return std::isfinite(value); }))
            return kLeafOutside;
        const double scale = GetLocalWorldScale(inverse);
        if (primitive.shape == RoiShape::Box) {
            const double magnitude = std::max({std::abs(local[0]), std::abs(local[1]), std::abs(local[2])});
            return (1.0 - magnitude) * scale;
        }
        const double magnitude = std::hypot(local[0], std::hypot(local[1], local[2]));
        return (1.0 - magnitude) * scale;
    }
    case RoiShape::EllipticCylinder: {
        const auto local = RoiSparse::Map(inverse, point);
        const double scale = GetLocalWorldScale(inverse);
        const double radial = 1.0 - std::hypot(local[0], local[1]);
        return std::min({radial, local[2] - primitive.depth[0], primitive.depth[1] - local[2]}) * scale;
    }
    case RoiShape::RoundedRectangle: {
        const auto local = RoiSparse::Map(inverse, point);
        const double scale = GetLocalWorldScale(inverse);
        const auto rounded = primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{});
        double value = std::min({rounded.halfSize[0] - std::abs(local[0]),
            rounded.halfSize[1] - std::abs(local[1]),
            local[2] - primitive.depth[0], primitive.depth[1] - local[2]});
        if (rounded.radius > 0) {
            const double x = std::max(0.0, std::abs(local[0]) - (rounded.halfSize[0] - rounded.radius));
            const double y = std::max(0.0, std::abs(local[1]) - (rounded.halfSize[1] - rounded.radius));
            value = std::min(value, rounded.radius - std::hypot(x, y));
        }
        return value * scale;
    }
    case RoiShape::Sphere: {
        const Point offset{point[0] - primitive.origin[0], point[1] - primitive.origin[1],
            point[2] - primitive.origin[2]};
        return primitive.radius - std::hypot(offset[0], std::hypot(offset[1], offset[2]));
    }
    case RoiShape::Cylinder:
    case RoiShape::Cone: {
        const auto axis = RoiSparse::Unit(primitive.normal);
        const Point offset{point[0] - primitive.origin[0], point[1] - primitive.origin[1],
            point[2] - primitive.origin[2]};
        const double axial = RoiSparse::Dot(offset, axis);
        const Point radialVector{offset[0] - axial * axis[0], offset[1] - axial * axis[1],
            offset[2] - axial * axis[2]};
        const double radial = std::hypot(radialVector[0], std::hypot(radialVector[1], radialVector[2]));
        const double radiusAt = primitive.shape == RoiShape::Cone
            ? primitive.radius * (0.5 - axial / primitive.height) : primitive.radius;
        return std::min(radiusAt - radial, primitive.height * 0.5 - std::abs(axial));
    }
    case RoiShape::HalfSpace: {
        const auto normal = RoiSparse::Unit(primitive.normal);
        return RoiSparse::Dot(normal, {point[0] - primitive.origin[0],
            point[1] - primitive.origin[1], point[2] - primitive.origin[2]});
    }
    default:
        return kLeafOutside;
    }
}

double GetDomainValue(const RoiSparse::Domain& domain, const Point& point)
{
    const auto index = RoiSparse::Map(domain.sourceToIndex, point);
    if (!std::all_of(index.begin(), index.end(), [](double value) { return std::isfinite(value); }))
        return kLeafOutside;
    double value = INFINITY;
    for (int axis = 0; axis < 3; ++axis) {
        value = std::min(value, index[axis] - domain.extent[axis * 2]);
        value = std::min(value, domain.extent[axis * 2 + 1] - index[axis]);
    }
    return value * GetLocalWorldScale(domain.sourceToIndex);
}

// 子节点局部域：解析定义按判定不允许出现，仍按包围盒保守求值避免静默扩大。
double GetConstraintValue(const RoiDomainConstraint& constraint, const Point& point)
{
    const auto index = RoiSparse::Map(constraint.sourceToIndex, point);
    double value = INFINITY;
    for (int axis = 0; axis < 3; ++axis) {
        value = std::min(value, index[axis] - constraint.extent[axis * 2]);
        value = std::min(value, constraint.extent[axis * 2 + 1] - index[axis]);
    }
    return value * GetLocalWorldScale(constraint.sourceToIndex);
}

struct Evaluator final {
    const RoiDefinition& definition;
    const RoiSparse::Domain& domain;
    std::vector<Matrix> inverses;
    mutable std::vector<double> first;
    mutable std::vector<double> second;
    mutable std::vector<double> single;
    std::size_t leafOverride = SIZE_MAX;

    double Evaluate(const Point& point, double overrideValue, std::vector<double>& values) const
    {
        return Evaluate(point, overrideValue, leafOverride, values);
    }

    // 显式叶覆盖索引重载：多 SourceDomain 叶共享同一物理域面时，逐个叶翻转求值。
    double Evaluate(const Point& point, double overrideValue, std::size_t overrideIndex,
        std::vector<double>& values) const
    {
        const auto& nodes = definition.nodes;
        for (std::size_t index = 0; index < nodes.size(); ++index) {
            const auto& node = nodes[index];
            double value = 0;
            switch (node.kind) {
            case RoiNodeKind::Empty:
                value = kLeafOutside;
                break;
            case RoiNodeKind::SourceDomain:
                value = index == overrideIndex ? overrideValue : GetDomainValue(domain, point);
                break;
            case RoiNodeKind::Primitive:
                value = index == overrideIndex ? overrideValue
                    : GetPrimitiveValue(node.primitive, inverses[index], domain, point);
                break;
            case RoiNodeKind::Union:
                value = std::max(values[node.left], values[node.right]);
                break;
            case RoiNodeKind::Intersection:
                value = std::min(values[node.left], values[node.right]);
                break;
            case RoiNodeKind::Difference:
                value = std::min(values[node.left], -values[node.right]);
                break;
            }
            for (const auto& constraint : node.domainConstraints)
                value = std::min(value, GetConstraintValue(constraint, point));
            values[index] = value;
        }
        return values.empty() ? kLeafOutside : values.back();
    }

    // 叶 i 的可见边界：叶取真/取假翻转最终符号的位置才是该叶贡献的 CSG 边界。
    // 两值同号（如 Union 重叠区两侧都在内部、Difference 内部）时结果必须为负，
    // 否则会把内部隔墙当作外表保留；两值异号时取两侧距离的较小幅值，
    // 对 Union/Intersection/Difference 及任意嵌套组合都是对称的边界 SDF。
    double Context(const Point& point) const
    {
        if (leafOverride == SIZE_MAX) return Evaluate(point, 0, single);
        const double ePos = Evaluate(point, kLeafInside, first);
        const double eNeg = Evaluate(point, kLeafOutside, second);
        return std::min(std::max(ePos, eNeg), -std::min(ePos, eNeg));
    }

    // 多 SourceDomain 叶共享同一物理域面：取各叶翻转边界值的最大值，
    // 任一域叶翻转改变最终符号即保留；调用方仍只裁剪/追加一次物理域面。
    double ContextForLeaves(const Point& point, const std::vector<std::size_t>& leaves) const
    {
        double value = -INFINITY;
        for (const std::size_t leaf : leaves) {
            const double ePos = Evaluate(point, kLeafInside, leaf, first);
            const double eNeg = Evaluate(point, kLeafOutside, leaf, second);
            value = std::max(value, std::min(std::max(ePos, eNeg), -std::min(ePos, eNeg)));
        }
        return value;
    }

    // 全部正式叶子取原值时整个定义的符号（用于判断登记域整体内外）。
    double Plain(const Point& point) const { return Evaluate(point, 0, single); }
};

class CallbackFunction final : public vtkImplicitFunction {
public:
    static CallbackFunction* New();
    vtkTypeMacro(CallbackFunction, vtkImplicitFunction);
    std::function<double(const Point&)> evaluate;
    double EvaluateFunction(double x[3]) override
    {
        return evaluate ? evaluate(Point{x[0], x[1], x[2]}) : kLeafOutside;
    }
    void EvaluateGradient(double[3], double gradient[3]) override
    {
        gradient[0] = gradient[1] = gradient[2] = 0;
    }
};
vtkStandardNewMacro(CallbackFunction);

vtkSmartPointer<vtkPolyData> ClipSurface(vtkPolyData* input, const Evaluator& evaluator,
    const std::function<void()>& checkpoint, double epsilon = 0)
{
    if (!input || !input->GetPoints() || input->GetNumberOfPolys() == 0) return nullptr;
    vtkNew<CallbackFunction> function;
    const Evaluator* context = &evaluator;
    function->evaluate = [context, epsilon](const Point& point) {
        return context->Context(point) + epsilon;
    };
    vtkNew<vtkClipPolyData> clip;
    clip->SetInputData(input);
    clip->SetClipFunction(function);
    clip->SetValue(0);
    clip->InsideOutOff();
    clip->GenerateClipScalarsOff();
    clip->GenerateClippedOutputOff();
    RoiSparse::UpdateGeometry(clip, checkpoint);
    auto* output = clip->GetOutput();
    if (!output || output->GetNumberOfPolys() == 0) return nullptr;
    auto clean = vtkSmartPointer<vtkPolyData>::New();
    clean->SetPoints(output->GetPoints());
    clean->SetPolys(output->GetPolys());
    return clean;
}

// 单位盒六个面（局部 [-1,1]^3）按 (u,v) 网格细分。每个小四边形先在索引坐标中
// 按数据域六个轴向半空间精确裁剪（Sutherland–Hodgman，交点线性插值在仿射映射
// 下精确），再扇形三角化。只加密送入 vtkClipPolyData 的输入：跨域/布尔交线
// 不会因整面大三角的角点同号而被整面误剔；内部共面细分边由
// vtkFeatureEdges(60°) 过滤，线框仍只保留真实锐利棱与域切口。
vtkSmartPointer<vtkPolyData> BuildBoxSurface(const Matrix& localToSource,
    const RoiSparse::Domain& domain, int subdivisions, bool clipToDomain,
    const std::function<void()>& checkpoint)
{
    const auto& matrix = localToSource;
    const double determinant = matrix[0] * (matrix[5] * matrix[10] - matrix[6] * matrix[9])
        - matrix[1] * (matrix[4] * matrix[10] - matrix[6] * matrix[8])
        + matrix[2] * (matrix[4] * matrix[9] - matrix[5] * matrix[8]);
    // 镜像仿射会翻转环绕方向；与 side 的局部朝外方向一起决定是否反序。
    const bool mirrored = std::isfinite(determinant) && determinant < 0;
    const int steps = std::max(1, subdivisions);
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    vtkNew<vtkCellArray> faces;
    const auto appendPolygon = [&](const std::vector<Point>& polygon) {
        if (polygon.size() < 3) return;
        std::vector<Point> clean;
        clean.reserve(polygon.size());
        for (const auto& point : polygon) {
            if (!clean.empty()) {
                const auto delta = RoiSparse::Sub(clean.back(), point);
                if (RoiSparse::Dot(delta, delta) <= 1e-24) continue;
            }
            clean.push_back(point);
        }
        while (clean.size() > 1) {
            const auto delta = RoiSparse::Sub(clean.front(), clean.back());
            if (RoiSparse::Dot(delta, delta) > 1e-24) break;
            clean.pop_back();
        }
        if (clean.size() < 3) return;
        std::vector<vtkIdType> ids;
        ids.reserve(clean.size());
        for (const auto& point : clean) ids.push_back(points->InsertNextPoint(point.data()));
        for (std::size_t index = 1; index + 1 < ids.size(); ++index) {
            const auto first = RoiSparse::Sub(clean[index], clean[0]);
            const auto second = RoiSparse::Sub(clean[index + 1], clean[0]);
            const auto normal = RoiSparse::Cross(first, second);
            if (RoiSparse::Dot(normal, normal) <= 1e-24) continue;
            vtkIdType cell[]{ids[0], ids[index], ids[index + 1]};
            faces->InsertNextCell(3, cell);
        }
    };
    std::size_t work = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        for (int side = 0; side < 2; ++side) {
            const bool reverse = (side == 0) != mirrored;
            const double fixed = side == 0 ? -1.0 : 1.0;
            for (int i = 0; i < steps; ++i) {
                if (checkpoint && (++work & 255) == 0) checkpoint();
                const double u0 = -1.0 + 2.0 * i / steps;
                const double u1 = -1.0 + 2.0 * (i + 1) / steps;
                for (int j = 0; j < steps; ++j) {
                    const double v0 = -1.0 + 2.0 * j / steps;
                    const double v1 = -1.0 + 2.0 * (j + 1) / steps;
                    const std::array<std::array<double, 2>, 4> corners{
                        {{{u0, v0}}, {{u1, v0}}, {{u1, v1}}, {{u0, v1}}}};
                    std::vector<Point> polygon;
                    polygon.reserve(4);
                    for (const auto& corner : corners) {
                        Point local{};
                        local[axis] = fixed;
                        local[u] = corner[0];
                        local[v] = corner[1];
                        polygon.push_back(RoiSparse::Map(matrix, local));
                    }
                    if (reverse) std::reverse(polygon.begin(), polygon.end());
                    if (clipToDomain) {
                        std::vector<Point> indexed;
                        indexed.reserve(polygon.size());
                        for (const auto& point : polygon)
                            indexed.push_back(RoiSparse::Map(domain.sourceToIndex, point));
                        bool clippedOut = false;
                        for (int clipAxis = 0; clipAxis < 3 && !clippedOut; ++clipAxis) {
                            for (int clipSide = 0; clipSide < 2 && !clippedOut; ++clipSide) {
                                std::vector<Point> next;
                                next.reserve(indexed.size() + 2);
                                const auto value = [&](const Point& point) {
                                    return clipSide == 0
                                        ? point[clipAxis] - domain.extent[clipAxis * 2]
                                        : domain.extent[clipAxis * 2 + 1] - point[clipAxis];
                                };
                                for (std::size_t index = 0; index < indexed.size(); ++index) {
                                    const auto& a = indexed[index];
                                    const auto& b = indexed[(index + 1) % indexed.size()];
                                    const double da = value(a), db = value(b);
                                    if (da >= 0) next.push_back(a);
                                    if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
                                        const double t = da / (da - db);
                                        next.push_back({a[0] + (b[0] - a[0]) * t,
                                            a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t});
                                    }
                                }
                                indexed.swap(next);
                                if (indexed.empty()) clippedOut = true;
                            }
                        }
                        if (clippedOut) continue;
                        polygon.clear();
                        polygon.reserve(indexed.size());
                        for (const auto& point : indexed)
                            polygon.push_back(RoiSparse::Map(domain.indexToSource, point));
                    }
                    appendPolygon(polygon);
                }
            }
        }
    }
    auto result = vtkSmartPointer<vtkPolyData>::New();
    result->SetPoints(points);
    result->SetPolys(faces);
    return result;
}

// 域盒的 索引→源 仿射：局部 [-1,1]^3 映射到数据域六个轴向面。
Matrix GetDomainBoxMatrix(const RoiSparse::Domain& domain)
{
    Matrix matrix{};
    for (int row = 0; row < 3; ++row) {
        double center = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const double low = domain.extent[axis * 2], high = domain.extent[axis * 2 + 1];
            const double half = (high - low) * 0.5;
            matrix[row * 4 + axis] = domain.indexToSource[row * 4 + axis] * half;
            center += domain.indexToSource[row * 4 + axis] * (low + high) * 0.5;
        }
        matrix[row * 4 + 3] = center + domain.indexToSource[row * 4 + 3];
    }
    matrix[15] = 1;
    return matrix;
}

// 域盒的闭壳：局部 [-1,1]^3 立方体经 索引→源 仿射变换，网格顶点焊接。供“图元
// 完全包住数据域”等路径使用，使边界棱线只保留真实裁剪环，而不是每个 16×16
// 网格子四边形的四条边都被当成开放边。盒面细分仍保证其他叶子穿过面中部时可裁。
vtkSmartPointer<vtkPolyData> GetDomainSurface(const RoiSparse::Domain& domain)
{
    return RoiAnalyticDomainBoundary::BuildWeldedBoxSurface(GetDomainBoxMatrix(domain),
        kBoxFaceSubdivisions);
}

bool GetEnclosesDomain(const RoiPrimitive& primitive, const Matrix& inverse,
    const RoiSparse::Domain& domain)
{
    if (!domain.valid) return false;
    for (unsigned mask = 0; mask < 8; ++mask) {
        Point index{};
        for (int axis = 0; axis < 3; ++axis)
            index[axis] = domain.extent[axis * 2 + ((mask >> axis) & 1)];
        const auto point = RoiSparse::Map(domain.indexToSource, index);
        if (GetPrimitiveValue(primitive, inverse, domain, point) <= 0) return false;
    }
    return true;
}

// 平面精确域盖面的适用范围：图元零面必须全部是平面（Box 的 6 个面平面或半空间
// 平面）且没有节点局部域。此时数据域面上的布尔符号在平面排列的每个单元内恒定。
bool GetPlanarDomainBoundaryEligible(const RoiDefinition& definition)
{
    for (const auto& node : definition.nodes) {
        if (!node.domainConstraints.empty()) {
            return false;
        }
        if (node.kind != RoiNodeKind::Primitive) {
            continue;
        }
        if (node.primitive.shape != RoiShape::Box
            && node.primitive.shape != RoiShape::HalfSpace) {
            return false;
        }
    }
    return true;
}

// Box 叶的 6 个零面平面、HalfSpace 叶的 1 个零面平面；平面值 > 0 为图元内侧。
void AppendPlanarClipPlanes(const RoiPrimitive& primitive, const Matrix& inverse,
    std::vector<RoiAnalyticDomainBoundary::ClipPlane>& planes)
{
    if (primitive.shape == RoiShape::HalfSpace) {
        // 与 GetPrimitiveValue 的 Unit 退化行为一致：零法线按 +Z 处理。
        const auto normal = RoiSparse::Unit(primitive.normal);
        planes.push_back({normal, -RoiSparse::Dot(normal, primitive.origin)});
        return;
    }
    for (int axis = 0; axis < 3; ++axis) {
        const Point normal{inverse[axis * 4 + 0], inverse[axis * 4 + 1], inverse[axis * 4 + 2]};
        const double offset = inverse[axis * 4 + 3];
        planes.push_back({normal, offset - 1.0});
        planes.push_back({normal, offset + 1.0});
    }
}

// 壳片与域盖面的单元绕向已由 CSG 极性/构造保证朝外；这里只按原绕向计算点法向。
// Consistency/AutoOrient 会把被数据域裁剪出的开放壳片整体翻向内侧，必须关闭。
vtkSmartPointer<vtkPolyData> NormalizeOutwardSurface(vtkPolyData* input,
    const std::function<void()>& checkpoint)
{
    if (!input || !input->GetPoints() || input->GetNumberOfPolys() == 0) {
        return nullptr;
    }
    vtkNew<vtkPolyDataNormals> normals;
    normals->SetInputData(input);
    normals->SplittingOff();
    normals->ConsistencyOff();
    normals->AutoOrientNormalsOff();
    normals->ComputePointNormalsOn();
    normals->ComputeCellNormalsOff();
    normals->SetFeatureAngle(30.0);
    RoiSparse::UpdateGeometry(normals, checkpoint);
    auto* output = normals->GetOutput();
    if (!output || output->GetNumberOfPolys() == 0
        || !output->GetPointData()->GetNormals()) {
        return nullptr;
    }
    auto result = vtkSmartPointer<vtkPolyData>::New();
    result->ShallowCopy(output);
    return result;
}

// CSG 静态极性位：正极性叶沿用局部外向绕向，Difference 右支叶翻转。
constexpr unsigned kPosBit = 1u;
constexpr unsigned kNegBit = 2u;

unsigned FlipPolarity(const unsigned mask)
{
    return ((mask & kPosBit) ? kNegBit : 0u) | ((mask & kNegBit) ? kPosBit : 0u);
}

// 从根节点向下传播极性掩码；DAG 共享叶可同时含正负两种极性。
std::vector<unsigned> GetPolarityMasks(const RoiDefinition& definition)
{
    std::vector<unsigned> masks(definition.nodes.size(), 0u);
    if (definition.nodes.empty()) return masks;
    masks.back() = kPosBit;
    for (std::size_t index = definition.nodes.size(); index-- > 0;) {
        const unsigned mask = masks[index];
        if (mask == 0) continue;
        const auto& node = definition.nodes[index];
        if (node.kind == RoiNodeKind::Union || node.kind == RoiNodeKind::Intersection) {
            if (node.left < masks.size()) masks[node.left] |= mask;
            if (node.right < masks.size()) masks[node.right] |= mask;
        } else if (node.kind == RoiNodeKind::Difference) {
            if (node.left < masks.size()) masks[node.left] |= mask;
            if (node.right < masks.size()) masks[node.right] |= FlipPolarity(mask);
        }
    }
    return masks;
}

// 单元绕向法向（Newell）：三角形与裁剪多边形同一公式，退化面积返回零向量。
Point GetCellNormal(vtkPoints* points, const vtkIdType* ids, const vtkIdType count)
{
    Point normal{};
    for (vtkIdType corner = 0; corner < count; ++corner) {
        Point current{}, next{};
        points->GetPoint(ids[corner], current.data());
        points->GetPoint(ids[(corner + 1) % count], next.data());
        normal[0] += (current[1] - next[1]) * (current[2] + next[2]);
        normal[1] += (current[2] - next[2]) * (current[0] + next[0]);
        normal[2] += (current[0] - next[0]) * (current[1] + next[1]);
    }
    return normal;
}

// 相等回退：叶翻转不改变根值时，沿单元法向正负微步读取根值，外侧值小、内侧值大。
bool IsCellNormalInward(const Evaluator& evaluator, const Point& centroid, const Point& normal)
{
    const double length = std::sqrt(RoiSparse::Dot(normal, normal));
    if (!std::isfinite(length) || length <= 0) return false;
    const auto unit = RoiSparse::Scale(normal, 1.0 / length);
    const double step = std::max(1e-3 * std::sqrt(length), 1e-9);
    const double along = evaluator.Plain(RoiSparse::Add(centroid, RoiSparse::Scale(unit, step)));
    const double against = evaluator.Plain(RoiSparse::Sub(centroid, RoiSparse::Scale(unit, step)));
    return along > against;
}

// DAG 共享叶：同一叶同时出现在正负极性路径时，逐三角按叶翻转后的根值方向定向。
vtkSmartPointer<vtkPolyData> OrientSharedLeafSurface(vtkPolyData* input,
    const Evaluator& evaluator, const std::size_t leaf,
    const std::function<void()>& checkpoint)
{
    auto* points = input->GetPoints();
    vtkNew<vtkCellArray> polygons;
    auto* polys = input->GetPolys();
    polys->InitTraversal();
    vtkIdType count = 0;
    const vtkIdType* ids = nullptr;
    std::size_t work = 0;
    while (polys->GetNextCell(count, ids)) {
        if (checkpoint && (++work & 255) == 0) checkpoint();
        if (count < 3) continue;
        Point centroid{};
        for (vtkIdType corner = 0; corner < count; ++corner) {
            Point point{};
            points->GetPoint(ids[corner], point.data());
            for (int axis = 0; axis < 3; ++axis) centroid[axis] += point[axis];
        }
        for (double& value : centroid) value /= static_cast<double>(count);
        const auto normal = GetCellNormal(points, ids, count);
        const double positive = evaluator.Evaluate(centroid, kLeafInside, leaf, evaluator.first);
        const double negative = evaluator.Evaluate(centroid, kLeafOutside, leaf, evaluator.second);
        const bool reverse = positive < negative
            || (positive == negative && IsCellNormalInward(evaluator, centroid, normal));
        std::vector<vtkIdType> order(ids, ids + count);
        if (reverse) std::reverse(order.begin(), order.end());
        polygons->InsertNextCell(count, order.data());
    }
    auto result = vtkSmartPointer<vtkPolyData>::New();
    result->SetPoints(points);
    result->SetPolys(polygons);
    return result;
}

// 负极性整体反转：保留点与单元数组，点法向由后续 NormalizeOutwardSurface 重算。
vtkSmartPointer<vtkPolyData> ReverseSurfaceCells(vtkPolyData* input,
    const std::function<void()>& checkpoint)
{
    vtkNew<vtkReverseSense> reverse;
    reverse->SetInputData(input);
    reverse->ReverseCellsOn();
    reverse->ReverseNormalsOff();
    RoiSparse::UpdateGeometry(reverse, checkpoint);
    auto* output = reverse->GetOutput();
    if (!output || output->GetNumberOfPolys() == 0) return nullptr;
    auto result = vtkSmartPointer<vtkPolyData>::New();
    result->SetPoints(output->GetPoints());
    result->SetPolys(output->GetPolys());
    return result;
}

// 纯解析极性定向：正极性保持构造绕向；负极性整体反转；DAG 共享叶逐三角判定。
// 域盖面来自域盒朝向，kPosBit 保持；含负极性且不可整体反转时逐三角按场值校验。
vtkSmartPointer<vtkPolyData> OrientSurfaceOutward(vtkSmartPointer<vtkPolyData> piece,
    const unsigned mask, const Evaluator& evaluator, const std::size_t leaf,
    const bool allowFullReverse, const std::function<void()>& checkpoint)
{
    if (!piece || piece->GetNumberOfPolys() == 0) return nullptr;
    const bool positive = (mask & kPosBit) != 0;
    const bool negative = (mask & kNegBit) != 0;
    if (negative && (positive || !allowFullReverse)) {
        return OrientSharedLeafSurface(piece, evaluator, leaf, checkpoint);
    }
    if (negative) return ReverseSurfaceCells(piece, checkpoint);
    return piece;
}

// 半空间自身没有闭合面：在平面上构造 域盒∩平面 的凸多边形，再按其余约束裁剪。
std::vector<Point> BuildHalfSpacePolygon(const RoiPrimitive& primitive,
    const RoiSparse::Domain& domain)
{
    const auto normal = RoiSparse::Unit(primitive.normal);
    auto center = RoiSparse::Map(domain.indexToSource, {
        (domain.extent[0] + domain.extent[1]) * 0.5,
        (domain.extent[2] + domain.extent[3]) * 0.5,
        (domain.extent[4] + domain.extent[5]) * 0.5});
    const double offset = RoiSparse::Dot(normal, {center[0] - primitive.origin[0],
        center[1] - primitive.origin[1], center[2] - primitive.origin[2]});
    center = RoiSparse::Sub(center, RoiSparse::Scale(normal, offset));
    Point u{}, v{};
    RoiSparse::Basis(normal, u, v);
    Point low{INFINITY, INFINITY, INFINITY}, high{-INFINITY, -INFINITY, -INFINITY};
    for (unsigned mask = 0; mask < 8; ++mask) {
        Point index{};
        for (int axis = 0; axis < 3; ++axis) index[axis] = domain.extent[axis * 2 + ((mask >> axis) & 1)];
        const auto point = RoiSparse::Map(domain.indexToSource, index);
        for (int axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], point[axis]);
            high[axis] = std::max(high[axis], point[axis]);
        }
    }
    const double size = 2.0 * std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]}) + 1.0;
    std::vector<Point> polygon{
        {center[0] - u[0] * size - v[0] * size, center[1] - u[1] * size - v[1] * size, center[2] - u[2] * size - v[2] * size},
        {center[0] + u[0] * size - v[0] * size, center[1] + u[1] * size - v[1] * size, center[2] + u[2] * size - v[2] * size},
        {center[0] + u[0] * size + v[0] * size, center[1] + u[1] * size + v[1] * size, center[2] + u[2] * size + v[2] * size},
        {center[0] - u[0] * size + v[0] * size, center[1] - u[1] * size + v[1] * size, center[2] - u[2] * size + v[2] * size}};
    // 域盒 6 个半空间裁剪：先索引坐标，再退回源坐标插值。
    for (int axis = 0; axis < 3; ++axis) for (int side = 0; side < 2; ++side) {
        std::vector<Point> next;
        next.reserve(polygon.size() + 2);
        const auto value = [&](const Point& point) {
            const auto index = RoiSparse::Map(domain.sourceToIndex, point);
            return side == 0 ? index[axis] - domain.extent[axis * 2]
                             : domain.extent[axis * 2 + 1] - index[axis];
        };
        for (std::size_t index = 0; index < polygon.size(); ++index) {
            const auto& a = polygon[index];
            const auto& b = polygon[(index + 1) % polygon.size()];
            const double da = value(a), db = value(b);
            if (da >= 0) next.push_back(a);
            if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
                const double t = da / (da - db);
                next.push_back({a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t});
            }
        }
        polygon.swap(next);
        if (polygon.empty()) return {};
    }
    return polygon;
}

// 连续标量的多边形裁剪（Sutherland–Hodgman，交叉点按线性插值）。
std::vector<Point> ClipPolygonByValue(const std::vector<Point>& polygon,
    const std::function<double(const Point&)>& value)
{
    if (polygon.size() < 3) return {};
    std::vector<Point> next;
    next.reserve(polygon.size() + 2);
    for (std::size_t index = 0; index < polygon.size(); ++index) {
        const auto& a = polygon[index];
        const auto& b = polygon[(index + 1) % polygon.size()];
        const double da = value(a), db = value(b);
        if (da >= 0) next.push_back(a);
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
            const double t = da / (da - db);
            next.push_back({a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t});
        }
    }
    return next.size() >= 3 ? next : std::vector<Point>{};
}

// 特征环/母线（局部坐标）：静态几何，不随相机变化。
std::vector<std::vector<Point>> GetCharacteristicCurves(const RoiPrimitive& primitive,
    const Matrix& matrix)
{
    std::vector<std::vector<Point>> curves;
    const auto ring = [&](double z, Point scale) {
        std::vector<Point> curve;
        curve.reserve(kRingSegments + 1);
        for (int index = 0; index <= kRingSegments; ++index) {
            const double angle = 6.2831853071795864769 * index / kRingSegments;
            const Point local{scale[0] * std::cos(angle), scale[1] * std::sin(angle), z};
            curve.push_back(RoiSparse::Map(matrix, local));
        }
        curves.push_back(std::move(curve));
    };
    switch (primitive.shape) {
    case RoiShape::Sphere:
    case RoiShape::Ellipsoid: {
        for (int axis = 0; axis < 3; ++axis) {
            Point scale{1, 1, 1};
            const auto axes = axis == 0 ? std::pair<int, int>{1, 2}
                : axis == 1 ? std::pair<int, int>{0, 2} : std::pair<int, int>{0, 1};
            std::vector<Point> curve;
            curve.reserve(kRingSegments + 1);
            for (int index = 0; index <= kRingSegments; ++index) {
                const double angle = 6.2831853071795864769 * index / kRingSegments;
                Point local{};
                local[axes.first] = scale[axes.first] * std::cos(angle);
                local[axes.second] = scale[axes.second] * std::sin(angle);
                curve.push_back(RoiSparse::Map(matrix, local));
            }
            curves.push_back(std::move(curve));
        }
        break;
    }
    case RoiShape::Cylinder:
    case RoiShape::Cone: {
        const double low = primitive.shape == RoiShape::Cone ? -primitive.height * 0.5 : -primitive.height * 0.5;
        const double high = primitive.height * 0.5;
        ring(low, {1, 1, 1});
        if (primitive.shape == RoiShape::Cylinder) {
            ring(high, {1, 1, 1});
            for (double angle : {0.0, 3.14159265358979323846}) {
                curves.push_back({RoiSparse::Map(matrix, {std::cos(angle), std::sin(angle), low}),
                    RoiSparse::Map(matrix, {std::cos(angle), std::sin(angle), high})});
            }
        } else {
            const Point apex = RoiSparse::Map(matrix, {0, 0, high});
            for (double angle : {0.0, 3.14159265358979323846}) {
                curves.push_back({RoiSparse::Map(matrix, {std::cos(angle), std::sin(angle), low}), apex});
            }
        }
        break;
    }
    case RoiShape::EllipticCylinder: {
        ring(primitive.depth[0], {1, 1, 1});
        ring(primitive.depth[1], {1, 1, 1});
        break;
    }
    case RoiShape::RoundedRectangle: {
        const auto contour = RoiSparse::GetRoundedContour(primitive);
        for (double depth : primitive.depth) {
            std::vector<Point> curve;
            curve.reserve(contour.contours.front().size() + 1);
            for (const auto& point : contour.contours.front())
                curve.push_back(RoiSparse::Map(matrix, {point[0], point[1], depth}));
            if (!curve.empty()) curve.push_back(curve.front());
            curves.push_back(std::move(curve));
        }
        break;
    }
    default:
        break;
    }
    return curves;
}

// 按连续标量裁剪折线：保留 value>0 的连通段；闭环由调用方在末尾重复首点。
std::vector<std::vector<Point>> ClipPolyline(const std::vector<Point>& points,
    const std::function<double(const Point&)>& value)
{
    std::vector<std::vector<Point>> result;
    if (points.size() < 2) return result;
    std::vector<Point> current;
    for (std::size_t index = 0; index + 1 < points.size(); ++index) {
        const Point& a = points[index];
        const Point& b = points[index + 1];
        const double da = value(a), db = value(b);
        const bool aInside = da >= 0, bInside = db >= 0;
        if (aInside && bInside) {
            if (current.empty()) current.push_back(a);
            current.push_back(b);
            continue;
        }
        if (aInside != bInside) {
            const double t = da / (da - db);
            const Point crossing{a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
                a[2] + (b[2] - a[2]) * t};
            if (current.empty()) current.push_back(a);
            current.push_back(crossing);
        }
        if (!current.empty()) {
            result.push_back(std::move(current));
            current = {};
        }
    }
    if (!current.empty()) result.push_back(std::move(current));
    return result;
}

struct PolylineBuilder final {
    vtkNew<vtkPoints> points;
    vtkNew<vtkCellArray> lines;
    std::size_t segments = 0;
    PolylineBuilder() { points->SetDataTypeToDouble(); }
    void Add(const std::vector<Point>& polyline)
    {
        if (polyline.size() < 2) return;
        std::vector<vtkIdType> ids;
        ids.reserve(polyline.size());
        for (const auto& point : polyline) ids.push_back(points->InsertNextPoint(point.data()));
        for (std::size_t index = 0; index + 1 < ids.size(); ++index) {
            vtkIdType pair[]{ids[index], ids[index + 1]};
            lines->InsertNextCell(2, pair);
            ++segments;
        }
    }
    vtkSmartPointer<vtkPolyData> Finish() const
    {
        auto result = vtkSmartPointer<vtkPolyData>::New();
        result->SetPoints(points);
        result->SetLines(lines);
        return result;
    }
};
}

namespace RoiAnalyticDisplay {

bool GetIsAnalytic(const RoiDefinition& definition)
{
    if (definition.nodes.empty()) return false;
    for (const auto& node : definition.nodes) {
        switch (node.kind) {
        case RoiNodeKind::SourceDomain:
        case RoiNodeKind::Union:
        case RoiNodeKind::Intersection:
        case RoiNodeKind::Difference:
            continue;
        case RoiNodeKind::Primitive:
            break;
        default:
            return false;
        }
        const auto& primitive = node.primitive;
        if (!GetShapeAnalytic(primitive.shape)) return false;
        if (primitive.mask || primitive.voxels || !primitive.labels.empty()) return false;
        if (!node.domainConstraints.empty()) return false;
    }
    return definition.nodes.back().kind != RoiNodeKind::Empty;
}

Mesh Build(const RoiDefinition& definition, const RoiSparse::Domain& domain,
    const std::function<void()>& checkpoint)
{
    if (!GetIsAnalytic(definition) || !domain.valid) throw RoiError::InvalidGeometry;
    const auto check = [&] { if (checkpoint) checkpoint(); };
    Evaluator evaluator{definition, domain};
    evaluator.inverses.assign(definition.nodes.size(), roiIdentityMatrix);
    evaluator.first.resize(definition.nodes.size());
    evaluator.second.resize(definition.nodes.size());
    evaluator.single.resize(definition.nodes.size());
    const auto polarity = GetPolarityMasks(definition);
    for (std::size_t index = 0; index < definition.nodes.size(); ++index) {
        const auto& node = definition.nodes[index];
        if (node.kind != RoiNodeKind::Primitive) continue;
        const auto shape = node.primitive.shape;
        if (shape != RoiShape::Box && shape != RoiShape::Ellipsoid
            && shape != RoiShape::EllipticCylinder && shape != RoiShape::RoundedRectangle)
            continue;
        vtkNew<vtkMatrix4x4> matrix;
        matrix->DeepCopy(node.primitive.localToSource.data());
        const double determinant = matrix->Determinant();
        if (!std::isfinite(determinant) || determinant == 0) return {};
        matrix->Invert();
        if (!std::isfinite(matrix->GetElement(0, 0))) return {};
        std::copy_n(matrix->GetData(), 16, evaluator.inverses[index].begin());
    }
    vtkNew<vtkAppendPolyData> shell;
    std::size_t shellPieces = 0;
    // 多布尔叶时盒面需要细分：其他叶子的曲面可能在整面大三角内部穿过而
    // 四角同号，粗网格会被 vtkClipPolyData 整面误剔。
    std::size_t primitiveCount = 0;
    for (const auto& node : definition.nodes)
        if (node.kind == RoiNodeKind::Primitive) ++primitiveCount;
    const bool densifyBoxFaces = primitiveCount > 1;
    // 收集全部 SourceDomain 叶：它们共享同一物理数据域面，只裁剪/追加一次。
    std::vector<std::size_t> domainIndices;
    for (std::size_t index = 0; index < definition.nodes.size(); ++index) {
        if (definition.nodes[index].kind == RoiNodeKind::SourceDomain) {
            domainIndices.push_back(index);
        }
    }
    vtkSmartPointer<vtkPolyData> domainSurface;
    const auto appendDomain = [&](vtkPolyData* clipped) {
        if (clipped && clipped->GetNumberOfPolys() > 0) {
            shell->AddInputData(clipped);
            ++shellPieces;
        }
    };
    for (std::size_t index = 0; index < definition.nodes.size(); ++index) {
        const auto& node = definition.nodes[index];
        if (node.kind != RoiNodeKind::Primitive) continue;
        check();
        const auto& primitive = node.primitive;
        const auto& inverse = evaluator.inverses[index];
        vtkSmartPointer<vtkPolyData> surface;
        if (primitive.shape == RoiShape::HalfSpace) {
            auto polygon = BuildHalfSpacePolygon(primitive, domain);
            evaluator.leafOverride = index;
            polygon = ClipPolygonByValue(polygon, [&](const Point& point) { return evaluator.Context(point); });
            evaluator.leafOverride = SIZE_MAX;
            if (polygon.size() >= 3) {
                // 外法向：半空间内部为正侧，外法向为 -normal。
                const auto normal = RoiSparse::Unit(primitive.normal);
                Point polygonNormal{};
                for (std::size_t corner = 0; corner < polygon.size(); ++corner) {
                    const auto& a = polygon[corner];
                    const auto& b = polygon[(corner + 1) % polygon.size()];
                    polygonNormal[0] += (a[1] - b[1]) * (a[2] + b[2]);
                    polygonNormal[1] += (a[2] - b[2]) * (a[0] + b[0]);
                    polygonNormal[2] += (a[0] - b[0]) * (a[1] + b[1]);
                }
                if (RoiSparse::Dot(polygonNormal, normal) > 0)
                    std::reverse(polygon.begin(), polygon.end());
                vtkNew<vtkPoints> points;
                points->SetDataTypeToDouble();
                vtkNew<vtkCellArray> faces;
                std::vector<vtkIdType> ids;
                ids.reserve(polygon.size());
                for (const auto& point : polygon) ids.push_back(points->InsertNextPoint(point.data()));
                faces->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
                surface = vtkSmartPointer<vtkPolyData>::New();
                surface->SetPoints(points);
                surface->SetPolys(faces);
            }
        } else if (primitive.shape == RoiShape::Box) {
            // 盒面按数据域六个轴向平面精确裁剪后再送入通用布尔裁剪：
            // 旋转 OBB 与域盒互不含角点时（P0 场景）整面 8 顶点同号，
            // vtkClipPolyData 会把整面剔空；精确多边形裁剪后壳/2D 切片不再丢。
            surface = BuildBoxSurface(primitive.localToSource, domain,
                densifyBoxFaces ? kBoxFaceSubdivisions : 1, true, checkpoint);
            // 16×16 网格子四边形原本各有独立顶点；不焊接时每条内部网格边都会被
            // vtkFeatureEdges 当成开放边界棱线。这里只合并舍入级重合顶点。
            surface = RoiAnalyticDomainBoundary::WeldSurface(surface, checkpoint);
        } else {
            surface = RoiSparse::Surface(primitive, checkpoint, false, 128);
        }
        check();
        vtkSmartPointer<vtkPolyData> clipped;
        if (surface && surface->GetNumberOfPolys() > 0) {
            evaluator.leafOverride = index;
            // 盒面切口恰好落在数据域 SDF 零面上，微小正量避免浮点舍入整面丢弃。
            clipped = ClipSurface(surface, evaluator, checkpoint,
                primitive.shape == RoiShape::Box ? 1e-6 : 0);
            evaluator.leafOverride = SIZE_MAX;
        }
        if (clipped && clipped->GetNumberOfPolys() > 0) {
            clipped = OrientSurfaceOutward(clipped, polarity[index], evaluator, index, true,
                checkpoint);
        }
        if (clipped && clipped->GetNumberOfPolys() > 0) {
            appendDomain(clipped);
        } else if (domainIndices.empty()
            && GetEnclosesDomain(primitive, inverse, domain)) {
            // 图元完全包住数据域：ROI 边界就是数据域边界（再被其余图元裁剪）。
            // 域盒面恰好落在源域 SDF 的零面上，裁剪值加微小正量避免整面被舍入丢弃。
            if (!domainSurface) domainSurface = GetDomainSurface(domain);
            evaluator.leafOverride = index;
            auto clippedDomain = ClipSurface(domainSurface, evaluator, checkpoint, 1e-6);
            evaluator.leafOverride = SIZE_MAX;
            // 域盖面来自域盒外向绕向：正极性保持，含负极性时逐三角校验，避免整体反转。
            clippedDomain = OrientSurfaceOutward(clippedDomain, polarity[index], evaluator, index,
                false, checkpoint);
            appendDomain(clippedDomain);
        }
    }
    // 数据域边界盖面：盒体部分穿出数据域时，域边界在盒内的部分是 ROI 的真实
    // 边界；不补盖面会让壳体在穿出处开放（实心三角块与残缺棱线）。
    vtkSmartPointer<vtkPolyData> domainCap;
    if (!domainIndices.empty()) {
        check();
        std::function<double(const Point&)> domainContext;
        if (domainIndices.size() == 1) {
            evaluator.leafOverride = domainIndices.front();
            domainContext = [&evaluator](const Point& point) {
                return evaluator.Context(point);
            };
        } else {
            domainContext = [&evaluator, &domainIndices](const Point& point) {
                return evaluator.ContextForLeaves(point, domainIndices);
            };
        }
        bool planar = GetPlanarDomainBoundaryEligible(definition);
        if (planar) {
            std::vector<RoiAnalyticDomainBoundary::ClipPlane> planes;
            for (std::size_t index = 0; index < definition.nodes.size(); ++index) {
                const auto& node = definition.nodes[index];
                if (node.kind != RoiNodeKind::Primitive) {
                    continue;
                }
                AppendPlanarClipPlanes(node.primitive, evaluator.inverses[index], planes);
            }
            const auto planarSurface = RoiAnalyticDomainBoundary::BuildPlanarBoxBoundary(
                GetDomainBoxMatrix(domain), planes, domainContext, 1e-6, checkpoint);
            // nullptr 只在平面排列单元超限时出现；空 PolyData 表示 ROI 不含域边界。
            if (planarSurface) {
                if (planarSurface->GetNumberOfPolys() > 0) {
                    domainCap = planarSurface;
                }
            } else {
                planar = false;
            }
        }
        if (!planar) {
            // 曲面图元（球/圆柱等）的零面不是平面：退回焊接域盒面的通用裁剪。
            if (!domainSurface) {
                domainSurface = GetDomainSurface(domain);
            }
            vtkNew<CallbackFunction> function;
            function->evaluate = [&domainContext](const Point& point) {
                return domainContext(point) + 1e-6;
            };
            RoiAnalyticDomainBoundary::AppendClippedDomainBoundary(domainSurface, function,
                checkpoint, [&domainCap](vtkPolyData* clipped) {
                    domainCap = vtkSmartPointer<vtkPolyData>::New();
                    domainCap->ShallowCopy(clipped);
                });
        }
        evaluator.leafOverride = SIZE_MAX;
        check();
    }
    if (domainIndices.empty() && shellPieces == 0) {
        // 图元全部落在域外或全部包住域时，数据域边界本身可能是唯一可见边界
        // （例如仅 SourceDomain 的整卷区域，或远大于数据域的裁切盒）。
        Point centerIndex{};
        for (int axis = 0; axis < 3; ++axis)
            centerIndex[axis] = (domain.extent[axis * 2] + domain.extent[axis * 2 + 1]) * 0.5;
        if (evaluator.Plain(RoiSparse::Map(domain.indexToSource, centerIndex)) > 0) {
            if (!domainSurface) domainSurface = GetDomainSurface(domain);
            auto clippedDomain = ClipSurface(domainSurface, evaluator, checkpoint, 1e-6);
            appendDomain(clippedDomain);
        }
    }
    check();
    Mesh mesh;
    if (shellPieces == 0 && !domainCap) {
        return mesh;
    }
    vtkSmartPointer<vtkPolyData> normalized;
    if (shellPieces > 0) {
        RoiSparse::UpdateGeometry(shell, checkpoint);
        auto* appended = shell->GetOutput();
        if (!appended || appended->GetNumberOfPolys() == 0) {
            return mesh;
        }
        // 壳片绕向已按 CSG 极性定向；只算点法向，不做 Consistency/AutoOrient。
        normalized = NormalizeOutwardSurface(appended, checkpoint);
        if (!normalized) {
            return mesh;
        }
    }
    // 域盖面按构造环绕单独计算点法向（不做自动定向），再与图元壳合并；
    // 两侧都带点法向，合并后仍可直接供 RoiShellActor 与特征边提取使用。
    auto capNormalized = NormalizeOutwardSurface(domainCap, checkpoint);
    if (normalized && capNormalized) {
        vtkNew<vtkAppendPolyData> combine;
        combine->AddInputData(normalized);
        combine->AddInputData(capNormalized);
        RoiSparse::UpdateGeometry(combine, checkpoint);
        auto* output = combine->GetOutput();
        if (!output || output->GetNumberOfPolys() == 0
            || !output->GetPointData()->GetNormals()) {
            return mesh;
        }
        mesh.surface = vtkSmartPointer<vtkPolyData>::New();
        mesh.surface->ShallowCopy(output);
    } else if (normalized) {
        mesh.surface = normalized;
    } else if (capNormalized) {
        mesh.surface = capNormalized;
    } else {
        return mesh;
    }
    mesh.triangles = static_cast<std::size_t>(mesh.surface->GetNumberOfPolys());

    // 结构棱线：壳体的边界（裁剪环/域切口）与尖锐折痕（≥60°）。
    PolylineBuilder edges;
    {
        vtkNew<vtkFeatureEdges> feature;
        feature->SetInputData(mesh.surface);
        feature->BoundaryEdgesOn();
        feature->NonManifoldEdgesOn();
        feature->ManifoldEdgesOff();
        feature->FeatureEdgesOn();
        feature->SetFeatureAngle(60.0);
        feature->ColoringOff();
        RoiSparse::UpdateGeometry(feature, checkpoint);
        auto* output = feature->GetOutput();
        if (output && output->GetNumberOfLines()) {
            std::vector<Point> current;
            auto* lines = output->GetLines();
            vtkIdType count = 0;
            const vtkIdType* ids = nullptr;
            lines->InitTraversal();
            while (lines->GetNextCell(count, ids)) {
                check();
                for (vtkIdType i = 0; i < count; ++i) {
                    Point point{};
                    output->GetPoint(ids[i], point.data());
                    current.push_back(point);
                }
                edges.Add(current);
                current.clear();
            }
        }
    }
    // 特征环/母线：按其余约束裁剪后并入同一线框。
    for (std::size_t index = 0; index < definition.nodes.size(); ++index) {
        const auto& node = definition.nodes[index];
        if (node.kind != RoiNodeKind::Primitive) continue;
        if (node.primitive.shape == RoiShape::Box || node.primitive.shape == RoiShape::HalfSpace) continue;
        check();
        const auto& matrix = node.primitive.shape == RoiShape::Sphere
            || node.primitive.shape == RoiShape::Cylinder || node.primitive.shape == RoiShape::Cone
            || node.primitive.shape == RoiShape::Ellipsoid
            ? RoiSparse::PrimitiveMatrix(node.primitive)
            : node.primitive.localToSource;
        const auto curves = GetCharacteristicCurves(node.primitive, matrix);
        evaluator.leafOverride = index;
        for (const auto& curve : curves)
            for (const auto& piece : ClipPolyline(curve,
                [&](const Point& point) { return evaluator.Context(point); }))
                edges.Add(piece);
        evaluator.leafOverride = SIZE_MAX;
    }
    mesh.edges = edges.Finish();
    mesh.edgeSegments = edges.segments;
    check();
    return mesh;
}

} // namespace RoiAnalyticDisplay
