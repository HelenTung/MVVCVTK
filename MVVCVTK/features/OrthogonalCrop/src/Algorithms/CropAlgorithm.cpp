#include "PagedArray.h"
#include "Algorithms/CropAlgorithm.h"
#include "Algorithms/CropMeshAlgorithm.h"

#include "Data/DataPayloads.h"
#include "Data/Internal/PayloadFactories.h"

#include <vtkClipPolyData.h>
#include <vtkCleanPolyData.h>
#include <vtkCellArray.h>
#include <vtkIdList.h>
#include <vtkPoints.h>
#include <vtkTriangleFilter.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkImageData.h>
#include <vtkMath.h>
#include <vtkMatrix4x4.h>
#include <vtkMatrix3x3.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkSMPTools.h>
#include <vtkType.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <string>
#include <unordered_set>
#include <utility>

namespace {
constexpr std::size_t kTexelSize = 4;
constexpr float kBoxTolerance = 1.0e-6f;
constexpr double kMatrixTolerance = 1.0e-12;
constexpr std::size_t kRamMargin = 16ULL * 1024ULL * 1024ULL;

bool GetFinite(const double value)
{
    return vtkMath::IsFinite(value);
}

bool GetBoundsValid(const CropBoundsDouble6Array& bounds)
{
    return std::all_of(bounds.begin(), bounds.end(), GetFinite)
        && bounds[0] < bounds[1]
        && bounds[2] < bounds[3]
        && bounds[4] < bounds[5];
}

bool GetMaskValid(
    vtkImageData* image,
    vtkImageData* validityMask)
{
    if (!validityMask) {
        return true;
    }
    if (!image
        || validityMask->GetScalarType()
            != VTK_UNSIGNED_CHAR
        || validityMask->GetNumberOfScalarComponents() != 1
        || !validityMask->GetScalarPointer()) {
        return false;
    }

    int imageExtent[6] = {};
    int maskExtent[6] = {};
    image->GetExtent(imageExtent);
    validityMask->GetExtent(maskExtent);
    for (int index = 0; index < 6; ++index) {
        if (imageExtent[index] != maskExtent[index]) {
            return false;
        }
    }
    for (int axis = 0; axis < 3; ++axis) {
        if (image->GetOrigin()[axis]
                != validityMask->GetOrigin()[axis]
            || image->GetSpacing()[axis]
                != validityMask->GetSpacing()[axis]) {
            return false;
        }
    }
    const auto* imageDirection =
        image->GetDirectionMatrix();
    const auto* maskDirection =
        validityMask->GetDirectionMatrix();
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            if (imageDirection->GetElement(row, column)
                != maskDirection->GetElement(row, column)) {
                return false;
            }
        }
    }
    return true;
}

CropTableResult BuildTableFailure(
    const CropOpItem* operation,
    const char* message)
{
    CropTableResult result;
    result.failureReason = CropFailure::BadInput;
    result.failureOperationIndex = operation ? operation->operationIndex : 0;
    result.message = message;
    return result;
}

bool BuildGeometryRows(const CropGeometry& geometry, float* values)
{
    const auto& operation=geometry.GetOperation();
    const auto set=[&](int index,double value) {
        if (!std::isfinite(value)||std::abs(value)>std::numeric_limits<float>::max())return false;
        values[index]=static_cast<float>(value);
        return value==0 || values[index]!=0;
    };
    if(operation.geometryType==CropShape::Box) {
        const auto& inverse=geometry.GetBoxInverse();
        for(int i=0;i<16;++i)if(!set(i,inverse[i]))return false;
    } else if(operation.geometryType==CropShape::Plane) {
        for(int i=0;i<3;++i)
            if(!set(i,operation.planeCenterInInputModel[i])||!set(4+i,operation.planeNormalInInputModel[i]))return false;
    } else {
        for(int i=0;i<3;++i)if(!set(i,operation.centerInInputModel[i]))return false;
        if(!set(3,operation.radius)||!std::isfinite(values[3]*values[3])||values[3]*values[3]<=0)return false;
        if(operation.geometryType==CropShape::Cylinder) {
            for(int i=0;i<3;++i)if(!set(4+i,operation.axisInInputModel[i]))return false;
            if(!set(7,operation.height*0.5))return false;
        }
    }
    return true;
}

CropMaterializationCandidate BuildResultFailure(
    const CropBuildParams& params,
    const CropFailure failureReason,
    const std::string& message,
    const std::uint64_t failureOperationIndex = 0)
{
    CropMaterializationCandidate result;
    result.failureReason = failureReason;
    result.failureOperationIndex = failureOperationIndex;
    result.sourceRevision = params.sourceRevision;
    result.nodeCount = std::min(params.nodeCount, params.operations.size());
    result.operations.assign(
        params.operations.begin(),
        params.operations.begin() + result.nodeCount);
    result.message = message;
    return result;
}

CropMaterializationCandidate BuildResultBase(const CropBuildParams& params)
{
    CropMaterializationCandidate result;
    result.sourceRevision = params.sourceRevision;
    result.nodeCount = params.nodeCount;
    result.operations.reserve(params.operations.size());
    for (const auto& operation:params.operations) result.operations.push_back(CropGeometry::Build(operation)->GetOperation());
    return result;
}

// predicate table 已经是 history 的不可变编译产物；Plan 只在一次物化开始时
// 验证其结构，体素热循环直接执行，避免每点重复检查表长、tag 和 nodeCount。
class CropPredicatePlan final {
public:
    CropPredicatePlan(
        const CropPredicateTable& predicateTable,
        const std::size_t nodeCount)
        : m_values(predicateTable.rgbaValues.data())
        , m_nodeCount(nodeCount)
    {
        m_isValid=predicateTable.schemaVersion==1 && predicateTable.geometry.size()==predicateTable.operationCount
            && predicateTable.operationCount<=std::numeric_limits<std::size_t>::max()/kItemSize
            && predicateTable.rgbaValues.size()==predicateTable.operationCount*kItemSize
            && nodeCount<=predicateTable.operationCount;
        for(std::size_t index=0;m_isValid&&index<nodeCount;++index) {
            const auto& geometry=predicateTable.geometry[index];
            std::array<float,kItemSize> expected{};
            expected[0]=static_cast<float>(geometry.GetOperation().geometryType);
            expected[1]=geometry.GetOperation().removalMode==CropRemovalMode::KeepInside?0.0f:1.0f;
            m_isValid=BuildGeometryRows(geometry,expected.data()+4)
                &&std::equal(expected.begin(),expected.end(),predicateTable.rgbaValues.begin()+index*kItemSize);
        }
    }

    bool GetValid() const
    {
        return m_isValid;
    }

    bool GetPointKept(
        const CropPointFloat3Array& inputModelPoint) const
    {
        if (!m_isValid
            || !std::all_of(
                inputModelPoint.begin(),
                inputModelPoint.end(),
                [](const float value) {
                    return vtkMath::IsFinite(
                        static_cast<double>(value));
                })) {
            return false;
        }
        return GetPointKeptUnchecked(
            inputModelPoint);
    }

    bool GetPointKeptUnchecked(
        const CropPointFloat3Array& inputModelPoint) const
    {
        for (std::size_t index = 0;
            index < m_nodeCount;
            ++index) {
            const auto* values =
                m_values + index * kItemSize;
            bool isInside = false;
            if (values[0] == 0.0f) {
                std::array<float, 3> boxPoint = {};
                for (int row = 0; row < 3; ++row) {
                    const auto* matrixRow =
                        values + kTexelSize + row * 4;
                    boxPoint[row] =
                        matrixRow[0]
                            * inputModelPoint[0]
                        + matrixRow[1]
                            * inputModelPoint[1]
                        + matrixRow[2]
                            * inputModelPoint[2]
                        + matrixRow[3];
                }
                isInside =
                    std::abs(boxPoint[0])
                        <= 1.0f + kBoxTolerance
                    && std::abs(boxPoint[1])
                        <= 1.0f + kBoxTolerance
                    && std::abs(boxPoint[2])
                        <= 1.0f + kBoxTolerance;
            }
            else if(values[0]==1.0f) {
                const auto* center =
                    values + kTexelSize;
                const auto* normal =
                    values + kTexelSize * 2;
                const float signedDistance =
                    (inputModelPoint[0] - center[0])
                        * normal[0]
                    + (inputModelPoint[1] - center[1])
                        * normal[1]
                    + (inputModelPoint[2] - center[2])
                        * normal[2];
                isInside = signedDistance > 0.0f;
            } else {
                std::array<float,3> d{inputModelPoint[0]-values[4],inputModelPoint[1]-values[5],inputModelPoint[2]-values[6]};
                bool cap=true;
                if(values[0]==2.0f) {
                    const float t=d[0]*values[8]+d[1]*values[9]+d[2]*values[10];
                    cap=std::abs(t)<=values[11];
                    for(int axis=0;axis<3;++axis)d[axis]-=t*values[8+axis];
                }
                isInside=cap && d[0]*d[0]+d[1]*d[1]+d[2]*d[2]<=values[7]*values[7];
            }

            const bool isKept =
                values[1] == 0.0f
                ? isInside : !isInside;
            if (!isKept) {
                return false;
            }
        }
        return true;
    }

private:
    static constexpr std::size_t kItemSize =
        CropAlgorithm::GetTexelCount()
        * kTexelSize;

    const float* m_values = nullptr;
    std::size_t m_nodeCount = 0;
    bool m_isValid = false;
};

bool GetPayloadValid(
    const CropBuildParams& params,
    const CropShaderPayload& payload)
{
    const bool hasPlan = payload.predicateTable
        && CropPredicatePlan(
            *payload.predicateTable,
            payload.nodeCount).GetValid();
    if (!hasPlan || params.operations.size()!=payload.nodeCount) return false;
    for(std::size_t index=0;index<params.operations.size();++index) {
        const auto canonical=CropGeometry::Build(params.operations[index]);
        if(!canonical||!CropGeometry::GetOperationsSame(canonical->GetOperation(),payload.predicateTable->geometry[index].GetOperation()))return false;
        std::array<float,20> expected{};
        expected[0]=static_cast<float>(canonical->GetOperation().geometryType);
        expected[1]=canonical->GetOperation().removalMode==CropRemovalMode::KeepInside?0.0f:1.0f;
        if(!BuildGeometryRows(*canonical,expected.data()+4)
            ||!std::equal(expected.begin(),expected.end(),payload.predicateTable->rgbaValues.begin()+index*20))return false;
    }
    return GetDataRevisionRefValid(params.sourceRevision)
        && params.operations.size() == params.nodeCount
        && params.nodeCount != 0
        && payload.revision != 0
        && payload.sourceStamp.dataRevision == params.sourceRevision
        && payload.nodeCount == params.nodeCount
        && hasPlan;
}

bool GetRamValid(
    vtkImageData* image,
    const CropBuildParams& params,
    const CropShaderPayload& payload,
    const std::size_t fallbackAvailableRamBytes,
    const ImageGrid3DPayload* sourcePayload)
{
    const std::size_t availableRamBytes = params.availableRamBytes != 0
        ? params.availableRamBytes
        : fallbackAvailableRamBytes;
    if (availableRamBytes == 0) {
        return true;
    }

    const vtkIdType pointCount = sourcePayload
        ? static_cast<vtkIdType>(GetGridVoxelCount(sourcePayload->GetGeometry()).value_or(0))
        : image?image->GetNumberOfPoints():0;
    if (pointCount < 0) {
        return false;
    }
    // One formal result mask plus its isolated trusted VTK bridge copy. Root scalars are shared.
    if (static_cast<std::uint64_t>(pointCount) > std::numeric_limits<std::size_t>::max() / 2) return false;
    const std::size_t maskBytes = static_cast<std::size_t>(pointCount) * 2;
    int dimensions[3] = {};
    if(sourcePayload)std::copy(sourcePayload->GetGeometry().dimensions.begin(),sourcePayload->GetGeometry().dimensions.end(),dimensions);
    else image->GetDimensions(dimensions);
    const std::size_t sliceBytes = static_cast<std::size_t>(std::max(0, dimensions[2])) * sizeof(std::size_t);
    const std::size_t tableBytes = payload.predicateTable
        ? payload.predicateTable->rgbaValues.size() * sizeof(float)
            + payload.predicateTable->geometry.size()*sizeof(CropGeometry)
        : 0;
    if (maskBytes
            > std::numeric_limits<std::size_t>::max()
                - tableBytes
        || maskBytes + tableBytes
            > std::numeric_limits<std::size_t>::max() - kRamMargin) {
        return false;
    }
    const auto fixedBytes = maskBytes + tableBytes + kRamMargin;
    return sliceBytes <= std::numeric_limits<std::size_t>::max() - fixedBytes
        && fixedBytes + sliceBytes <= availableRamBytes;
}

// ---- 裁切 mask 扫描：保守包围盒与逐行区间 -------------------------------
//
// 原实现逐个 648M 体素调用 CropGeometry 的跨翻译单元谓词函数。这里保留
// 相同的双精度判定公式（逐句一致，保证 mask 逐体素不变），但把公式内联到
// 本翻译单元，并先用保守包围盒/单调区间跳过整片、整行明显保留或明显移除
// 的体素，只对边界带逐体素判定。

// 索引空间包围盒额外扩大的体素数，吸收模型/索引双向映射的浮点舍入。
constexpr vtkIdType kCropIndexMargin = 2;

struct CropScanPredicate final {
    CropShape shape = CropShape::Box;
    CropRemovalMode removalMode = CropRemovalMode::KeepInside;
    CropMatrixDouble16Array boxInverse{};
    std::array<double, 3> boxRowNorm{};
    std::array<double, 3> center{};
    std::array<double, 3> axis{};
    double radius = 0.0;
    double halfHeight = 0.0;
    bool hasModelAabb = false;
    std::array<double, 3> modelMin{};
    std::array<double, 3> modelMax{};
    bool hasIndexAabb = false;
    vtkIdType indexMin[3] = { 0, 0, 0 };
    vtkIdType indexMax[3] = { -1, -1, -1 };
};

inline double GetScanDot(
    const CropVectorDouble3Array& a,
    const CropVectorDouble3Array& b) noexcept
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline CropVectorDouble3Array GetScanOffset(
    const CropVectorDouble3Array& point,
    const std::array<double, 3>& center) noexcept
{
    return { point[0] - center[0], point[1] - center[1], point[2] - center[2] };
}

// 与 CropGeometry::GetSignedDistance 逐句一致；只在裁切 worker 内使用。
inline double GetScanDistance(
    const CropScanPredicate& predicate,
    const CropVectorDouble3Array& point) noexcept
{
    switch (predicate.shape) {
    case CropShape::Box: {
        double distance = -std::numeric_limits<double>::infinity();
        for (int row = 0; row < 3; ++row) {
            const auto q = predicate.boxInverse[row * 4] * point[0]
                + predicate.boxInverse[row * 4 + 1] * point[1]
                + predicate.boxInverse[row * 4 + 2] * point[2]
                + predicate.boxInverse[row * 4 + 3];
            distance = std::max(distance,
                (std::abs(q) - (1.0 + 1.0e-6)) / predicate.boxRowNorm[row]);
        }
        return distance;
    }
    case CropShape::Plane:
        return -GetScanDot(GetScanOffset(point, predicate.center), predicate.axis);
    case CropShape::Sphere: {
        const auto offset = GetScanOffset(point, predicate.center);
        return std::hypot(offset[0], offset[1], offset[2]) - predicate.radius;
    }
    case CropShape::Cylinder: {
        const auto offset = GetScanOffset(point, predicate.center);
        const auto axial = GetScanDot(offset, predicate.axis);
        const auto radial = std::hypot(
            offset[0] - axial * predicate.axis[0],
            offset[1] - axial * predicate.axis[1],
            offset[2] - axial * predicate.axis[2]) - predicate.radius;
        const auto cap = std::abs(axial) - predicate.halfHeight;
        return std::hypot(std::max(radial, 0.0), std::max(cap, 0.0))
            + std::min(std::max(radial, cap), 0.0);
    }
    default:
        return std::numeric_limits<double>::quiet_NaN();
    }
}

// 与 CropGeometry::GetKept 一致：非有限点/距离按移除处理。
inline bool GetScanKept(
    const CropScanPredicate& predicate,
    const CropVectorDouble3Array& point) noexcept
{
    if (!std::isfinite(point[0]) || !std::isfinite(point[1])
        || !std::isfinite(point[2])) {
        return false;
    }
    const auto distance = GetScanDistance(predicate, point);
    if (!std::isfinite(distance)) return false;
    const bool inside = predicate.shape == CropShape::Plane
        ? distance < 0.0 : distance <= 0.0;
    return predicate.removalMode == CropRemovalMode::KeepInside ? inside : !inside;
}

// 与扫描循环相同的模型点公式：先取 extent 起点，再按偏移量相加。
inline void GetScanRowPoint(
    const std::array<double, 12>& indexToModel,
    const int extent0,
    const double indexJ,
    const double indexK,
    const vtkIdType xOffset,
    CropVectorDouble3Array& point) noexcept
{
    const double indexI = static_cast<double>(extent0)
        + static_cast<double>(xOffset);
    for (int row = 0; row < 3; ++row) {
        const auto* matrixRow = indexToModel.data() + row * 4;
        point[row] = matrixRow[0] * indexI
            + matrixRow[1] * indexJ + matrixRow[2] * indexK + matrixRow[3];
    }
}

void BuildScanPredicates(
    const CropPredicateTable& table,
    const std::size_t nodeCount,
    std::vector<CropScanPredicate>& predicates)
{
    predicates.clear();
    predicates.reserve(nodeCount);
    for (std::size_t index = 0; index < nodeCount; ++index) {
        const auto& operation = table.geometry[index].GetOperation();
        CropScanPredicate predicate;
        predicate.shape = operation.geometryType;
        predicate.removalMode = operation.removalMode;
        switch (predicate.shape) {
        case CropShape::Box:
            predicate.boxInverse = table.geometry[index].GetBoxInverse();
            for (int row = 0; row < 3; ++row) {
                predicate.boxRowNorm[row] = std::hypot(
                    predicate.boxInverse[row * 4],
                    predicate.boxInverse[row * 4 + 1],
                    predicate.boxInverse[row * 4 + 2]);
            }
            break;
        case CropShape::Plane:
            predicate.center = operation.planeCenterInInputModel;
            predicate.axis = operation.planeNormalInInputModel;
            break;
        case CropShape::Sphere:
            predicate.center = operation.centerInInputModel;
            predicate.radius = operation.radius;
            break;
        case CropShape::Cylinder:
            predicate.center = operation.centerInInputModel;
            predicate.axis = operation.axisInInputModel;
            predicate.radius = operation.radius;
            predicate.halfHeight = operation.height * 0.5;
            break;
        default:
            break;
        }
        predicates.push_back(predicate);
    }
}

// 保留区（KeepInside）的模型空间保守包围盒。RemoveInside 的保留区是形状
// 外部，设为无限；平面本身是半空间，也没有有限包围盒。
void BuildScanModelAabb(CropScanPredicate& predicate)
{
    predicate.hasModelAabb = false;
    if (predicate.removalMode != CropRemovalMode::KeepInside
        || predicate.shape == CropShape::Plane) {
        return;
    }
    std::array<double, 3> minimum{};
    std::array<double, 3> maximum{};
    if (predicate.shape == CropShape::Box) {
        vtkNew<vtkMatrix4x4> boxToModel;
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 4; ++column) {
                boxToModel->SetElement(
                    row, column, predicate.boxInverse[row * 4 + column]);
            }
        }
        const auto determinant = boxToModel->Determinant();
        if (!std::isfinite(determinant) || determinant == 0) return;
        boxToModel->Invert();
        constexpr double boxLimit = 1.0 + 1.0e-6;
        minimum.fill(std::numeric_limits<double>::infinity());
        maximum.fill(-std::numeric_limits<double>::infinity());
        for (int corner = 0; corner < 8; ++corner) {
            const double q[4] = {
                (corner & 1) != 0 ? boxLimit : -boxLimit,
                (corner & 2) != 0 ? boxLimit : -boxLimit,
                (corner & 4) != 0 ? boxLimit : -boxLimit,
                1.0
            };
            double point[4] = {};
            boxToModel->MultiplyPoint(q, point);
            for (int axis = 0; axis < 3; ++axis) {
                if (!std::isfinite(point[axis])) return;
                minimum[axis] = std::min(minimum[axis], point[axis]);
                maximum[axis] = std::max(maximum[axis], point[axis]);
            }
        }
    }
    else if (predicate.shape == CropShape::Sphere) {
        for (int axis = 0; axis < 3; ++axis) {
            minimum[axis] = predicate.center[axis] - predicate.radius;
            maximum[axis] = predicate.center[axis] + predicate.radius;
        }
    }
    else {
        for (int axis = 0; axis < 3; ++axis) {
            const double along = std::abs(predicate.axis[axis]);
            const double perpendicular = std::sqrt(std::max(
                0.0, 1.0 - predicate.axis[axis] * predicate.axis[axis]));
            const double extend = along * predicate.halfHeight
                + perpendicular * predicate.radius;
            minimum[axis] = predicate.center[axis] - extend;
            maximum[axis] = predicate.center[axis] + extend;
        }
    }
    double scale = 1.0;
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis])) {
            return;
        }
        scale = std::max(scale, std::max(
            std::abs(minimum[axis]), std::abs(maximum[axis])));
    }
    const double modelMargin = 1.0e-9 * scale;
    for (int axis = 0; axis < 3; ++axis) {
        predicate.modelMin[axis] = minimum[axis] - modelMargin;
        predicate.modelMax[axis] = maximum[axis] + modelMargin;
    }
    predicate.hasModelAabb = true;
}

// 把模型空间包围盒映射回索引空间，得到可整片/整行跳过的保守范围。
void BuildScanIndexAabb(
    CropScanPredicate& predicate,
    const std::array<double, 12>& indexToModel,
    const int extent[6])
{
    predicate.hasIndexAabb = false;
    if (!predicate.hasModelAabb) return;
    vtkNew<vtkMatrix4x4> modelToIndex;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 4; ++column) {
            modelToIndex->SetElement(
                row, column, indexToModel[row * 4 + column]);
        }
    }
    const auto determinant = modelToIndex->Determinant();
    if (!std::isfinite(determinant) || determinant == 0) return;
    modelToIndex->Invert();
    std::array<double, 3> minimum = {
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity()
    };
    std::array<double, 3> maximum = {
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity()
    };
    for (int corner = 0; corner < 8; ++corner) {
        const double point[4] = {
            (corner & 1) != 0 ? predicate.modelMax[0] : predicate.modelMin[0],
            (corner & 2) != 0 ? predicate.modelMax[1] : predicate.modelMin[1],
            (corner & 4) != 0 ? predicate.modelMax[2] : predicate.modelMin[2],
            1.0
        };
        double indexPoint[4] = {};
        modelToIndex->MultiplyPoint(point, indexPoint);
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(indexPoint[axis])) return;
            minimum[axis] = std::min(minimum[axis], indexPoint[axis]);
            maximum[axis] = std::max(maximum[axis], indexPoint[axis]);
        }
    }
    for (int axis = 0; axis < 3; ++axis) {
        const double low = std::floor(minimum[axis]) - kCropIndexMargin;
        const double high = std::ceil(maximum[axis]) + kCropIndexMargin;
        const auto lowIndex = static_cast<vtkIdType>(std::max(
            low, static_cast<double>(extent[axis * 2])));
        const auto highIndex = static_cast<vtkIdType>(std::min(
            high, static_cast<double>(extent[axis * 2 + 1])));
        predicate.indexMin[axis] = lowIndex;
        predicate.indexMax[axis] = highIndex;
    }
    predicate.hasIndexAabb = true;
}

// 行内 x 方向的闭区间；begin > end 表示空。
struct CropRowSpan final {
    vtkIdType begin = 0;
    vtkIdType end = -1;
};

// 一行内保留集合的分段表示。凸形状求交/求补后段数很少，固定容量避免逐行分配。
constexpr int kCropRowSpanCapacity = 4;

struct CropRowSpans final {
    std::array<CropRowSpan, kCropRowSpanCapacity> spans{};
    int count = 0;
};

inline bool AddCropRowSpan(
    CropRowSpans& spans,
    const vtkIdType begin,
    const vtkIdType end)
{
    if (begin > end) return true;
    if (spans.count >= kCropRowSpanCapacity) return false;
    spans.spans[spans.count++] = { begin, end };
    return true;
}

bool IntersectCropRowSpans(
    CropRowSpans& spans,
    const vtkIdType begin,
    const vtkIdType end)
{
    CropRowSpans result;
    if (begin <= end) {
        for (int index = 0; index < spans.count; ++index) {
            const auto low = std::max(spans.spans[index].begin, begin);
            const auto high = std::min(spans.spans[index].end, end);
            if (!AddCropRowSpan(result, low, high)) return false;
        }
    }
    spans = result;
    return true;
}

bool SubtractCropRowSpans(
    CropRowSpans& spans,
    const vtkIdType begin,
    const vtkIdType end)
{
    if (begin > end) return true;
    CropRowSpans result;
    for (int index = 0; index < spans.count; ++index) {
        const auto low = spans.spans[index].begin;
        const auto high = spans.spans[index].end;
        if (end < low || begin > high) {
            if (!AddCropRowSpan(result, low, high)) return false;
            continue;
        }
        if (begin > low && !AddCropRowSpan(result, low, begin - 1)) return false;
        if (end < high && !AddCropRowSpan(result, end + 1, high)) return false;
    }
    spans = result;
    return true;
}

// 几何内部判定（不含 removalMode）。间隔判定用它，保留集合再由 removalMode 求交/求补。
inline bool GetScanInside(
    const CropScanPredicate& predicate,
    const CropVectorDouble3Array& point) noexcept
{
    if (!std::isfinite(point[0]) || !std::isfinite(point[1])
        || !std::isfinite(point[2])) {
        return false;
    }
    const auto distance = GetScanDistance(predicate, point);
    if (!std::isfinite(distance)) return false;
    return predicate.shape == CropShape::Plane
        ? distance < 0.0 : distance <= 0.0;
}

// 解析求出的行内内部区间（连续坐标）；hasSolution=false 表示需要逐体素兜底。
struct CropRowInterval final {
    bool hasSolution = true;
    bool isEmpty = false;
    double low = 0.0;
    double high = 0.0;
};

// 解析区间与行/窗口的保守间隙（体素）。超过它才敢断言“整行在形状外”，
// 贴边的行交逐体素兜底，保证与逐体素判定一致。
constexpr double kCropIntervalGap = 4.0;

// Box/Sphere/Cylinder 的内部集合沿一条直线是单个区间，先用解析解给出候选，
// 再由精确谓词在候选两侧收紧到整数体素边界。
CropRowInterval GetAnalyticRowInterval(
    const CropScanPredicate& predicate,
    const CropVectorDouble3Array& first,
    const CropVectorDouble3Array& last,
    const vtkIdType xLast)
{
    CropRowInterval interval;
    if (xLast <= 0) {
        interval.isEmpty = !GetScanInside(predicate, first);
        return interval;
    }
    const double reciprocal = 1.0 / static_cast<double>(xLast);
    std::array<double, 3> direction{};
    for (int axis = 0; axis < 3; ++axis) {
        direction[axis] = (last[axis] - first[axis]) * reciprocal;
    }
    // 返回 0 已解、1 明确为空、2 需要逐体素兜底、3 行内二次项退化；
    // 解写入 low/high。
    const auto solveQuadratic = [&](const double a, const double b,
                                    const double c, const double radius,
                                    double& low, double& high) {
        if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c)) {
            return 2;
        }
        if (a <= 0.0) return 3;
        const double discriminant = b * b - 4.0 * a * c;
        if (!std::isfinite(discriminant)) return 2;
        if (discriminant >= 0.0) {
            const double root = std::sqrt(discriminant);
            const double firstRoot = (-b - root) / (2.0 * a);
            const double secondRoot = (-b + root) / (2.0 * a);
            low = std::min(firstRoot, secondRoot);
            high = std::max(firstRoot, secondRoot);
            return std::isfinite(low) && std::isfinite(high) ? 0 : 2;
        }
        // 无实根：直线到球心/圆柱轴的最小距离离表面足够远才判定整行在外。
        const double vertex = c - b * b / (4.0 * a);
        const double gap = (std::sqrt(std::max(0.0, vertex)) - radius)
            / std::sqrt(a);
        return gap > kCropIntervalGap ? 1 : 2;
    };
    const auto intersectStrict = [&interval](const double low, const double high) {
        if (high < interval.low || low > interval.high) {
            const double gap = std::max(interval.low - high, low - interval.high);
            if (gap > kCropIntervalGap) interval.isEmpty = true;
            else interval.hasSolution = false;
            return false;
        }
        interval.low = std::max(interval.low, low);
        interval.high = std::min(interval.high, high);
        return true;
    };
    interval.low = -std::numeric_limits<double>::infinity();
    interval.high = std::numeric_limits<double>::infinity();
    if (predicate.shape == CropShape::Box) {
        constexpr double limit = 1.0 + 1.0e-6;
        for (int row = 0; row < 3; ++row) {
            const auto* matrixRow = predicate.boxInverse.data() + row * 4;
            const auto firstQ = matrixRow[0] * first[0]
                + matrixRow[1] * first[1] + matrixRow[2] * first[2]
                + matrixRow[3];
            const auto lastQ = matrixRow[0] * last[0]
                + matrixRow[1] * last[1] + matrixRow[2] * last[2]
                + matrixRow[3];
            const auto slope = (lastQ - firstQ) * reciprocal;
            if (!std::isfinite(firstQ) || !std::isfinite(slope)) {
                interval.hasSolution = false;
                return interval;
            }
            if (slope == 0.0) {
                if (std::abs(firstQ) > limit) {
                    if (std::abs(firstQ) - limit > 1.0e-6) interval.isEmpty = true;
                    else interval.hasSolution = false;
                    return interval;
                }
                continue;
            }
            const auto low = (-limit - firstQ) / slope;
            const auto high = (limit - firstQ) / slope;
            if (!std::isfinite(low) || !std::isfinite(high)) {
                interval.hasSolution = false;
                return interval;
            }
            if (!intersectStrict(std::min(low, high), std::max(low, high))) {
                return interval;
            }
        }
        return interval;
    }
    if (predicate.shape == CropShape::Sphere) {
        std::array<double, 3> offset{};
        double a = 0.0, b = 0.0, c = -predicate.radius * predicate.radius;
        for (int axis = 0; axis < 3; ++axis) {
            offset[axis] = first[axis] - predicate.center[axis];
            a += direction[axis] * direction[axis];
            b += 2.0 * direction[axis] * offset[axis];
            c += offset[axis] * offset[axis];
        }
        double low = 0.0, high = 0.0;
        const auto status = solveQuadratic(
            a, b, c, predicate.radius, low, high);
        if (status == 1) interval.isEmpty = true;
        else if (status == 2) interval.hasSolution = false;
        else if (status == 3) {
            // 行在模型空间不移动：整行同一判定。
            interval.isEmpty = !GetScanInside(predicate, first);
        }
        else intersectStrict(low, high);
        return interval;
    }
    // Cylinder：径向二次区间与轴向线性区间的交集。
    std::array<double, 3> radialDirection{};
    std::array<double, 3> radialOffset{};
    const auto directionAxial =
        direction[0] * predicate.axis[0] + direction[1] * predicate.axis[1]
        + direction[2] * predicate.axis[2];
    std::array<double, 3> offset{};
    for (int axis = 0; axis < 3; ++axis) {
        offset[axis] = first[axis] - predicate.center[axis];
    }
    const auto firstAxial = offset[0] * predicate.axis[0]
        + offset[1] * predicate.axis[1] + offset[2] * predicate.axis[2];
    if (!std::isfinite(firstAxial) || !std::isfinite(directionAxial)) {
        interval.hasSolution = false;
        return interval;
    }
    for (int axis = 0; axis < 3; ++axis) {
        radialDirection[axis] = direction[axis]
            - directionAxial * predicate.axis[axis];
        radialOffset[axis] = offset[axis]
            - firstAxial * predicate.axis[axis];
    }
    double a = 0.0, b = 0.0, c = -predicate.radius * predicate.radius;
    for (int axis = 0; axis < 3; ++axis) {
        a += radialDirection[axis] * radialDirection[axis];
        b += 2.0 * radialDirection[axis] * radialOffset[axis];
        c += radialOffset[axis] * radialOffset[axis];
    }
    double low = 0.0, high = 0.0;
    const auto status = solveQuadratic(
        a, b, c, predicate.radius, low, high);
    if (status == 1) {
        interval.isEmpty = true;
        return interval;
    }
    if (status == 2) {
        interval.hasSolution = false;
        return interval;
    }
    if (status == 3) {
        // 径向距离在行内不变：按精确径向距离决定整行径向条件。
        const double radialAtFirst = std::hypot(
            radialOffset[0], radialOffset[1], radialOffset[2])
            - predicate.radius;
        if (radialAtFirst > 1.0e-6) {
            interval.isEmpty = true;
            return interval;
        }
        if (radialAtFirst > 0.0) {
            interval.hasSolution = false;
            return interval;
        }
    }
    else if (!intersectStrict(low, high)) return interval;
    const auto axialSlope = directionAxial;
    if (axialSlope == 0.0) {
        if (std::abs(firstAxial) > predicate.halfHeight) {
            if (std::abs(firstAxial) - predicate.halfHeight > 1.0e-6) {
                interval.isEmpty = true;
            }
            else {
                interval.hasSolution = false;
            }
            return interval;
        }
        return interval;
    }
    const auto firstBound = (-predicate.halfHeight - firstAxial) / axialSlope;
    const auto secondBound = (predicate.halfHeight - firstAxial) / axialSlope;
    if (!std::isfinite(firstBound) || !std::isfinite(secondBound)) {
        interval.hasSolution = false;
        return interval;
    }
    intersectStrict(std::min(firstBound, secondBound),
        std::max(firstBound, secondBound));
    return interval;
}

// 把解析候选收紧为精确谓词决定的整数区间；失败时交回逐体素兜底。
bool GetExactRowInsideSpan(
    const CropScanPredicate& predicate,
    const std::array<double, 12>& indexToModel,
    const int extent[6],
    const double indexJ,
    const vtkIdType zIndex,
    const vtkIdType xLast,
    const CropRowInterval& interval,
    vtkIdType& begin,
    vtkIdType& end)
{
    begin = 0;
    end = -1;
    if (interval.isEmpty) return true;
    const auto isInside = [&](const vtkIdType x) {
        CropVectorDouble3Array point;
        GetScanRowPoint(indexToModel, extent[0], indexJ,
            static_cast<double>(zIndex), x, point);
        return GetScanInside(predicate, point);
    };
    const double low = std::max(interval.low, -2.0);
    const double high = std::min(interval.high,
        static_cast<double>(xLast) + 2.0);
    if (high < -1.0 || low > static_cast<double>(xLast) + 1.0) {
        return true;
    }
    vtkIdType lo = static_cast<vtkIdType>(std::floor(low)) - 2;
    vtkIdType hi = static_cast<vtkIdType>(std::ceil(high)) + 2;
    lo = std::max<vtkIdType>(0, std::min(lo, xLast));
    hi = std::max<vtkIdType>(0, std::min(hi, xLast));
    vtkIdType middle = lo + (hi - lo) / 2;
    const auto candidate = (low + high) * 0.5;
    if (candidate > static_cast<double>(lo)
        && candidate < static_cast<double>(hi)) {
        middle = static_cast<vtkIdType>(candidate);
    }
    if (!isInside(middle)) {
        bool hasInside = false;
        for (vtkIdType x = lo; x <= hi; ++x) {
            if (isInside(x)) {
                middle = x;
                hasInside = true;
                break;
            }
        }
        if (!hasInside) return false;
    }
    vtkIdType left = middle;
    if (isInside(lo)) {
        left = lo;
        int guard = 0;
        while (left > 0 && isInside(left - 1) && guard++ < 8) --left;
        if (left > 0 && isInside(left - 1)) return false;
    }
    else {
        vtkIdType outside = lo;
        vtkIdType inside = middle;
        while (inside - outside > 1) {
            const auto probe = outside + (inside - outside) / 2;
            if (isInside(probe)) inside = probe;
            else outside = probe;
        }
        left = inside;
    }
    vtkIdType right = middle;
    if (isInside(hi)) {
        right = hi;
        int guard = 0;
        while (right < xLast && isInside(right + 1) && guard++ < 8) ++right;
        if (right < xLast && isInside(right + 1)) return false;
    }
    else {
        vtkIdType inside = middle;
        vtkIdType outside = hi;
        while (outside - inside > 1) {
            const auto probe = inside + (outside - inside) / 2;
            if (isInside(probe)) inside = probe;
            else outside = probe;
        }
        right = inside;
    }
    begin = left;
    end = right;
    return true;
}

// 平面的内部集合沿 x 单调：端点同侧时整行同结果，异侧时二分精确定位。
bool GetPlaneRowInsideSpan(
    const CropScanPredicate& predicate,
    const std::array<double, 12>& indexToModel,
    const int extent0,
    const double indexJ,
    const vtkIdType zIndex,
    const vtkIdType xLast,
    const CropVectorDouble3Array& firstPoint,
    const CropVectorDouble3Array& lastPoint,
    vtkIdType& begin,
    vtkIdType& end)
{
    begin = 0;
    end = -1;
    if (!std::isfinite(firstPoint[0]) || !std::isfinite(firstPoint[1])
        || !std::isfinite(firstPoint[2]) || !std::isfinite(lastPoint[0])
        || !std::isfinite(lastPoint[1]) || !std::isfinite(lastPoint[2])) {
        return false;
    }
    const bool firstInside = GetScanInside(predicate, firstPoint);
    const bool lastInside = GetScanInside(predicate, lastPoint);
    if (firstInside && lastInside) {
        end = xLast;
        return true;
    }
    if (!firstInside && !lastInside) return true;
    const auto isInside = [&](const vtkIdType x) {
        CropVectorDouble3Array point;
        GetScanRowPoint(indexToModel, extent0, indexJ,
            static_cast<double>(zIndex), x, point);
        return GetScanInside(predicate, point);
    };
    if (firstInside) {
        vtkIdType low = 0;
        vtkIdType high = xLast;
        while (high - low > 1) {
            const auto middle = low + (high - low) / 2;
            if (isInside(middle)) low = middle;
            else high = middle;
        }
        end = low;
    }
    else {
        vtkIdType low = 0;
        vtkIdType high = xLast;
        while (high - low > 1) {
            const auto middle = low + (high - low) / 2;
            if (isInside(middle)) high = middle;
            else low = middle;
        }
        begin = high;
        end = xLast;
    }
    return true;
}

// 计算一行内所有谓词交集后的保留分段；返回 false 表示需要逐体素兜底。
bool GetScanRowSpans(
    const std::vector<CropScanPredicate>& predicates,
    const std::array<double, 12>& indexToModel,
    const int extent[6],
    const double indexJ,
    const vtkIdType zIndex,
    const vtkIdType xLast,
    const CropVectorDouble3Array& firstPoint,
    const CropVectorDouble3Array& lastPoint,
    CropRowSpans& spans)
{
    spans.count = 1;
    spans.spans[0] = { 0, xLast };
    for (const auto& predicate : predicates) {
        vtkIdType begin = 0;
        vtkIdType end = -1;
        if (predicate.shape == CropShape::Plane) {
            if (!GetPlaneRowInsideSpan(predicate, indexToModel, extent[0],
                    indexJ, zIndex, xLast, firstPoint, lastPoint,
                    begin, end)) {
                return false;
            }
        }
        else {
            const auto interval = GetAnalyticRowInterval(
                predicate, firstPoint, lastPoint, xLast);
            if (!interval.hasSolution) return false;
            if (!GetExactRowInsideSpan(predicate, indexToModel, extent,
                    indexJ, zIndex, xLast, interval, begin, end)) {
                return false;
            }
        }
        if (predicate.removalMode == CropRemovalMode::KeepInside) {
            if (!IntersectCropRowSpans(spans, begin, end)) return false;
        }
        else if (!SubtractCropRowSpans(spans, begin, end)) {
            return false;
        }
        if (spans.count == 0) break;
    }
    return true;
}

// 整段填充保留体素；移除体素保持 mask 的初始 0，不再逐个体写。
inline void FillCropRowRange(
    unsigned char* outputRow,
    const unsigned char* inputRow,
    const vtkIdType inputStep,
    const vtkIdType outputStep,
    const vtkIdType begin,
    const vtkIdType end,
    std::size_t& keptCount)
{
    const auto length = end - begin + 1;
    if (!inputRow) {
        if (outputStep == 1) {
            std::memset(outputRow + begin, 255,
                static_cast<std::size_t>(length));
        }
        else {
            for (vtkIdType x = begin; x <= end; ++x) {
                outputRow[x * outputStep] = 255;
            }
        }
        keptCount += static_cast<std::size_t>(length);
        return;
    }
    for (vtkIdType x = begin; x <= end; ++x) {
        const bool isKept = inputRow[x * inputStep] != 0;
        outputRow[x * outputStep] = isKept ? 255 : 0;
        keptCount += isKept ? 1 : 0;
    }
}

// worker 内显式启用 VTK 的 STDThread 后端。VTK 默认后端是 Sequential，
// 而整卷确认段的 mask 扫描按 z 片/行切分、各体素只写自己的字节。
void EnsureCropSmpBackend()
{
    static const bool isReady = [] {
        return vtkSMPTools::SetBackend("STDThread");
    }();
    static_cast<void>(isReady);
}

bool ScanCropImageMask(
    const std::vector<CropScanPredicate>& predicates,
    const std::array<double, 12>& indexToModel,
    const int extent[6],
    const vtkIdType xCount,
    const vtkIdType yCount,
    const vtkIdType zCount,
    const unsigned char* inputMask,
    const vtkIdType inputInc[3],
    unsigned char* outputMask,
    const vtkIdType outputInc[3],
    std::size_t* keptBySlice,
    const std::function<bool()>& getStopped)
{
    const vtkIdType xLast = xCount - 1;
    std::atomic<bool> isStopped{ false };
    vtkSMPTools::For(
        vtkIdType{ 0 },
        zCount,
        [&](const vtkIdType first, const vtkIdType last) {
            for (vtkIdType zOffset = first; zOffset < last; ++zOffset) {
                const vtkIdType zIndex = static_cast<vtkIdType>(extent[4]) + zOffset;
                std::size_t sliceCount = 0;
                bool isSliceRemoved = false;
                for (const auto& predicate : predicates) {
                    if (predicate.hasIndexAabb
                        && (zIndex < predicate.indexMin[2]
                            || zIndex > predicate.indexMax[2])) {
                        isSliceRemoved = true;
                        break;
                    }
                }
                if (isSliceRemoved) {
                    // mask 向量按 0 初始化，移除体素无需再写。
                    keptBySlice[static_cast<std::size_t>(zOffset)] = 0;
                    continue;
                }
                const auto* inputSlice = inputMask
                    ? inputMask + zOffset * inputInc[2] : nullptr;
                auto* outputSlice = outputMask + zOffset * outputInc[2];
                for (vtkIdType yOffset = 0; yOffset < yCount; ++yOffset) {
                    if (isStopped.load(std::memory_order_relaxed)
                        || (yOffset % 64 == 0 && getStopped())) {
                        isStopped.store(true, std::memory_order_relaxed);
                        return;
                    }
                    const double indexJ = static_cast<double>(extent[2])
                        + static_cast<double>(yOffset);
                    const vtkIdType yIndex = static_cast<vtkIdType>(extent[2]) + yOffset;
                    bool isRowRemoved = false;
                    for (const auto& predicate : predicates) {
                        if (predicate.hasIndexAabb
                            && (yIndex < predicate.indexMin[1]
                                || yIndex > predicate.indexMax[1]
                                || zIndex < predicate.indexMin[2]
                                || zIndex > predicate.indexMax[2])) {
                            isRowRemoved = true;
                            break;
                        }
                    }
                    if (isRowRemoved) continue;
                    CropVectorDouble3Array firstPoint;
                    CropVectorDouble3Array lastPoint;
                    GetScanRowPoint(indexToModel, extent[0], indexJ,
                        static_cast<double>(zIndex), 0, firstPoint);
                    GetScanRowPoint(indexToModel, extent[0], indexJ,
                        static_cast<double>(zIndex), xLast, lastPoint);
                    const auto* inputRow = inputSlice
                        ? inputSlice + yOffset * inputInc[1] : nullptr;
                    auto* outputRow = outputSlice + yOffset * outputInc[1];
                    CropRowSpans spans;
                    if (!GetScanRowSpans(predicates, indexToModel, extent,
                            indexJ, zIndex, xLast, firstPoint, lastPoint, spans)) {
                        // 解析区间与精确谓词不一致时整行退回逐体素，保证结果一致。
                        for (vtkIdType x = 0; x < xCount; ++x) {
                            if ((x & 4095) == 0 && getStopped()) {
                                isStopped.store(true, std::memory_order_relaxed);
                                return;
                            }
                            CropVectorDouble3Array point;
                            GetScanRowPoint(indexToModel, extent[0], indexJ,
                                static_cast<double>(zIndex), x, point);
                            bool isKept = !inputRow
                                || inputRow[x * inputInc[0]] != 0;
                            if (isKept) {
                                for (const auto& predicate : predicates) {
                                    if (!GetScanKept(predicate, point)) {
                                        isKept = false;
                                        break;
                                    }
                                }
                            }
                            outputRow[x * outputInc[0]] = isKept ? 255 : 0;
                            sliceCount += isKept ? 1 : 0;
                        }
                        continue;
                    }
                    for (int spanIndex = 0; spanIndex < spans.count; ++spanIndex) {
                        FillCropRowRange(outputRow, inputRow,
                            inputInc[0], outputInc[0],
                            spans.spans[spanIndex].begin,
                            spans.spans[spanIndex].end, sliceCount);
                    }
                }
                keptBySlice[static_cast<std::size_t>(zOffset)] = sliceCount;
            }
        });
    return !isStopped.load(std::memory_order_relaxed);
}

}


CropMatrixDouble16Array CropAlgorithm::GetIdentityMatrix()
{
    return {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    };
}

CropMatrixDouble16Array CropAlgorithm::GetBoxMatrix(
    const CropBoundsDouble6Array& inputModelBounds)
{
    const double centerX = (inputModelBounds[0] + inputModelBounds[1]) * 0.5;
    const double centerY = (inputModelBounds[2] + inputModelBounds[3]) * 0.5;
    const double centerZ = (inputModelBounds[4] + inputModelBounds[5]) * 0.5;
    const double halfX = (inputModelBounds[1] - inputModelBounds[0]) * 0.5;
    const double halfY = (inputModelBounds[3] - inputModelBounds[2]) * 0.5;
    const double halfZ = (inputModelBounds[5] - inputModelBounds[4]) * 0.5;
    return {
        halfX, 0.0, 0.0, centerX,
        0.0, halfY, 0.0, centerY,
        0.0, 0.0, halfZ, centerZ,
        0.0, 0.0, 0.0, 1.0
    };
}

CropTableResult CropAlgorithm::BuildPredicateTable(
    const std::vector<CropOpItem>& operations,
    const std::size_t nodeCount)
{
    if (nodeCount > operations.size()) {
        return BuildTableFailure(nullptr, "Crop nodeCount exceeds operation count.");
    }
    constexpr std::size_t itemSize =
        GetTexelCount() * kTexelSize;
    if (operations.size()
        > std::numeric_limits<std::size_t>::max()
            / itemSize) {
        return BuildTableFailure(
            nullptr,
            "Crop predicate table size overflows.");
    }

    auto predicateTable = std::make_shared<CropPredicateTable>();
    predicateTable->operationCount = operations.size();
    predicateTable->geometry.reserve(operations.size());
    predicateTable->rgbaValues.assign(
        operations.size() * itemSize,
        0.0f);

    std::unordered_set<std::uint64_t> operationIndices;
    for (std::size_t index = 0; index < operations.size(); ++index) {
        const auto& operation = operations[index];
        if (operation.operationIndex == 0
            || !operationIndices.insert(operation.operationIndex).second) {
            return BuildTableFailure(
                &operation,
                "Crop operation index must be non-zero and unique.");
        }

        auto* itemValues = predicateTable->rgbaValues.data()
            + index * GetTexelCount() * kTexelSize;
        const auto geometry=CropGeometry::Build(operation);
        if(!geometry)return BuildTableFailure(&operation,"Crop geometry or recipe version is invalid.");
        predicateTable->geometry.push_back(*geometry);
        itemValues[0]=static_cast<float>(operation.geometryType);
        if(!BuildGeometryRows(*geometry,itemValues+kTexelSize)) {
            auto failure=BuildTableFailure(&operation,"Crop geometry cannot be represented by the preview table.");
            failure.failureReason=CropFailure::PrecisionNotMet;return failure;
        }

        switch (operation.removalMode) {
        case CropRemovalMode::KeepInside:
            itemValues[1] = 0.0f;
            break;
        case CropRemovalMode::RemoveInside:
            itemValues[1] = 1.0f;
            break;
        default:
            return BuildTableFailure(
                &operation,
                "Crop removal mode is unsupported.");
        }
    }

    CropTableResult result;
    result.isSucceeded = true;
    result.predicateTable = std::move(predicateTable);
    return result;
}

bool CropAlgorithm::GetTableValid(const CropPredicateTable& table,std::size_t nodeCount)
{
    return CropPredicatePlan(table,nodeCount).GetValid();
}

bool CropAlgorithm::GetPointKept(
    const CropPredicateTable& predicateTable,
    const std::size_t nodeCount,
    const CropPointFloat3Array& inputModelPoint)
{
    return CropPredicatePlan(
        predicateTable,
        nodeCount).GetPointKept(
            inputModelPoint);
}

bool CropAlgorithm::GetInputValid(const CropInputSnapshot& input)
{
    if (!input.graph.view || !input.data
        || !GetDataRevisionRefValid(input.data->self)
        || !std::all_of(input.inputModelBounds.begin(),input.inputModelBounds.end(),GetFinite)
        || input.inputModelBounds[0]>input.inputModelBounds[1]
        || input.inputModelBounds[2]>input.inputModelBounds[3]
        || input.inputModelBounds[4]>input.inputModelBounds[5]
        || (input.binding
            && (!input.binding->target
                || *input.binding->target != input.data->self))) {
        return false;
    }
    const auto facets = input.graph.view->GetDataFacets(input.data->type);
    const auto hasFacet = [&facets](const DataFacetId& facet) {
        return std::find(facets.begin(), facets.end(), facet)
            != facets.end();
    };
    const bool isImage = hasFacet(DataFacets::scalarGrid3D);
    const bool isMesh = hasFacet(DataFacets::surfaceMesh);
    if (isImage == isMesh) return false;
    if (isImage) {
        return input.image && input.image->data
            && input.image->data->self == input.data->self
            && !input.mesh
            && GetMaskValid(
                input.image->image, input.image->validityMask);
    }
    return input.mesh && input.mesh->data
        && input.mesh->data->self == input.data->self
        && input.mesh->mesh && !input.image;
}

bool CropAlgorithm::GetInputSame(
    const CropInputSnapshot& left,
    const CropInputSnapshot& right)
{
    return left.data && right.data
        && left.data->self == right.data->self
        && left.inputModelBounds == right.inputModelBounds
        && static_cast<bool>(left.image) == static_cast<bool>(right.image)
        && static_cast<bool>(left.mesh) == static_cast<bool>(right.mesh);
}

CropMaterializationCandidate CropAlgorithm::GetResult(
    vtkImageData* image,
    vtkImageData* validityMask,
    const CropBuildParams& params,
    const CropShaderPayload& payload,
    const std::size_t fallbackAvailableRamBytes,
    const std::function<bool()>& getStopRequested,
    const ImageGrid3DPayload* sourcePayload)
{
    std::atomic<bool> isCancelled{ false };
    const auto getStopped = [&]() noexcept {
        if (isCancelled.load(std::memory_order_relaxed)) return true;
        try {
            if (!getStopRequested || !getStopRequested()) return false;
        }
        catch (...) {
            // SMP 工作体不传播未知回调异常；失败作为取消并丢弃完整候选。
        }
        isCancelled.store(true, std::memory_order_relaxed);
        return true;
    };
    const auto getCancelled = [&] {
        auto result = BuildResultFailure(params, CropFailure::Cancelled,
            "The crop build was cancelled before publication.");
        result.isCancelled = true;
        return result;
    };
    if (getStopped()) return getCancelled();
    if (!image || !image->GetPointData() || !image->GetPointData()->GetScalars()) {
        return BuildResultFailure(
            params,
            CropFailure::NoImage,
            "Crop result build requires image scalars.");
    }
    if ((sourcePayload?!sourcePayload->GetValid():!GetMaskValid(image,validityMask))
        || !GetPayloadValid(params, payload)) {
        return BuildResultFailure(
            params,
            CropFailure::BadInput,
            "Crop image build parameters are invalid.");
    }

    int extent[6] = {};
    if(sourcePayload)std::copy(sourcePayload->GetGeometry().extent.begin(),sourcePayload->GetGeometry().extent.end(),extent);
    else image->GetExtent(extent);
    const vtkIdType xCount =
        static_cast<vtkIdType>(extent[1])
        - static_cast<vtkIdType>(extent[0]) + 1;
    const vtkIdType yCount =
        static_cast<vtkIdType>(extent[3])
        - static_cast<vtkIdType>(extent[2]) + 1;
    const vtkIdType zCount =
        static_cast<vtkIdType>(extent[5])
        - static_cast<vtkIdType>(extent[4]) + 1;
    if (xCount <= 0
        || yCount <= 0
        || zCount <= 0
        || (!sourcePayload&&image->GetNumberOfPoints()<=0)) {
        return BuildResultFailure(
            params,
            CropFailure::EmptyResult,
            "Crop image build has an empty extent.");
    }

    std::array<double, 12> indexToModel = {};
    const auto* indexMatrix =
        image->GetIndexToPhysicalMatrix();
    if (!sourcePayload&&!indexMatrix) {
        return BuildResultFailure(
            params,
            CropFailure::BadInput,
            "Crop image index transform is unavailable.");
    }
    for (int row = 0; row < 3; ++row) {
        for (int column = 0;
            column < 4;
            ++column) {
            const double value=sourcePayload
                ? column==3?sourcePayload->GetGeometry().origin[row]
                    :sourcePayload->GetGeometry().direction[row*3+column]*sourcePayload->GetGeometry().spacing[column]
                :indexMatrix->GetElement(row,column);
            if (!vtkMath::IsFinite(value)) {
                return BuildResultFailure(
                    params,
                    CropFailure::BadInput,
                    "Crop image index transform must be finite.");
            }
            indexToModel[
                static_cast<std::size_t>(
                    row * 4 + column)] =
                value;
        }
    }
    const double linear[9]={indexToModel[0],indexToModel[1],indexToModel[2],
        indexToModel[4],indexToModel[5],indexToModel[6],indexToModel[8],indexToModel[9],indexToModel[10]};
    const double determinant=vtkMatrix3x3::Determinant(linear);
    if(!std::isfinite(determinant)||determinant==0 || (!sourcePayload&&(indexMatrix->GetElement(3,0)!=0
        ||indexMatrix->GetElement(3,1)!=0||indexMatrix->GetElement(3,2)!=0||indexMatrix->GetElement(3,3)!=1)))
        return BuildResultFailure(params,CropFailure::BadInput,"Crop image lattice must be an invertible affine transform.");
    for (int cornerIndex = 0;
        cornerIndex < 8;
        ++cornerIndex) {
        const int i = extent[
            (cornerIndex & 1) != 0 ? 1 : 0];
        const int j = extent[
            (cornerIndex & 2) != 0 ? 3 : 2];
        const int k = extent[
            (cornerIndex & 4) != 0 ? 5 : 4];
        double point[3] = {};
        for(int row=0;row<3;++row)point[row]=indexToModel[row*4]*i+indexToModel[row*4+1]*j
            +indexToModel[row*4+2]*k+indexToModel[row*4+3];
        for (const double value : point) {
            if (!vtkMath::IsFinite(value)
                || std::abs(value)
                    > static_cast<double>(
                        std::numeric_limits<float>::max())) {
                return BuildResultFailure(
                    params,
                    CropFailure::BadInput,
                    "Crop image coordinates exceed predicate precision.");
            }
        }
    }

    if (!GetRamValid(
            image,
            params,
            payload,
            fallbackAvailableRamBytes,sourcePayload)) {
        return BuildResultFailure(
            params,
            CropFailure::LowRam,
            "Crop image build exceeds available RAM.");
    }

    if (getStopped()) return getCancelled();
    auto outputImage = vtkSmartPointer<vtkImageData>::New();
    // scalar 真源不可变；新快照只创建 VTK 外壳并共享 scalar storage，
    // 真实裁切域由独立 mask 表达，避免复制整卷 float 数据。
    outputImage->ShallowCopy(image);
    if(sourcePayload) {
        const auto& geometry=sourcePayload->GetGeometry();
        outputImage->SetExtent(geometry.extent[0],geometry.extent[1],geometry.extent[2],geometry.extent[3],geometry.extent[4],geometry.extent[5]);outputImage->SetOrigin(geometry.origin.data());
        outputImage->SetSpacing(geometry.spacing.data());outputImage->SetDirectionMatrix(geometry.direction.data());
    }
    const auto pointCount=sourcePayload?GetGridVoxelCount(sourcePayload->GetGeometry()).value_or(0)
        :static_cast<std::size_t>(image->GetNumberOfPoints());
    std::vector<std::uint8_t> maskValues(pointCount);

    const auto* inputMask=sourcePayload
        ? sourcePayload->GetValidityMask()?sourcePayload->GetValidityMask()->data():nullptr
        :validityMask?static_cast<const unsigned char*>(validityMask->GetScalarPointer(extent[0],extent[2],extent[4])):nullptr;
    auto* outputMask = maskValues.data();
    if ((!sourcePayload && validityMask && !inputMask)
        || !outputMask) {
        return BuildResultFailure(
            params,
            CropFailure::MaskFailed,
            "Crop image mask storage is unavailable.");
    }

    vtkIdType inputInc[3] = { 1, 0, 0 };
    vtkIdType outputInc[3] = { 1, 0, 0 };
    if(sourcePayload){inputInc[1]=xCount;inputInc[2]=xCount*yCount;}
    else if(validityMask)validityMask->GetIncrements(inputInc);
    outputInc[1] = xCount;
    outputInc[2] = xCount * yCount;

    std::vector<std::size_t> keptBySlice(
        static_cast<std::size_t>(zCount),
        0);
    std::vector<CropScanPredicate> scanPredicates;
    BuildScanPredicates(
        *payload.predicateTable, payload.nodeCount, scanPredicates);
    for (auto& predicate : scanPredicates) {
        BuildScanModelAabb(predicate);
        BuildScanIndexAabb(predicate, indexToModel, extent);
    }
    EnsureCropSmpBackend();
    const bool isScanFinished = ScanCropImageMask(
        scanPredicates, indexToModel, extent,
        xCount, yCount, zCount,
        inputMask, inputInc, outputMask, outputInc,
        keptBySlice.data(), getStopped);
    if (!isScanFinished || getStopped()) return getCancelled();
    const std::size_t keptCount =
        std::accumulate(
            keptBySlice.begin(),
            keptBySlice.end(),
            std::size_t{ 0 });

    if (keptCount == 0) {
        return BuildResultFailure(
            params,
            CropFailure::EmptyResult,
            "Crop image build removed every voxel.");
    }

    auto result = BuildResultBase(params);
    result.isSucceeded = true;
    result.imageData = std::move(outputImage);
    if (sourcePayload) {
        auto output = DataInternal::ImageGridPayloadFactory::CreateMaskSnapshot(*sourcePayload, std::move(maskValues));
        if (!output || !output->GetValid())
            return BuildResultFailure(params, CropFailure::BadInput, "Crop formal image payload is invalid.");
        result.outputPayload = std::move(output);
    } else {
        auto maskImage = vtkSmartPointer<vtkImageData>::New();
        maskImage->CopyStructure(image);
        maskImage->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
        if (!maskImage->GetScalarPointer())
            return BuildResultFailure(params, CropFailure::MaskFailed, "Crop mask view allocation failed.");
        std::memcpy(maskImage->GetScalarPointer(), maskValues.data(), maskValues.size());
        result.maskImage = std::move(maskImage);
    }
    return result;
}

CropMaterializationCandidate CropAlgorithm::GetResult(
    vtkPolyData* polyData,
    const CropBuildParams& params,
    const CropShaderPayload& payload,
    const std::function<bool()>& getStopRequested,
    std::shared_ptr<const SurfaceMeshPayload> sourcePayload)
{
    const auto getCancelled = [&] {
        auto result = BuildResultFailure(params, CropFailure::Cancelled,
            "The crop build was cancelled before publication.");
        result.isCancelled = true;
        return result;
    };
    if (getStopRequested && getStopRequested()) return getCancelled();
    if (!polyData) {
        return BuildResultFailure(
            params,
            CropFailure::NoPolyData,
            "Crop result build requires PolyData input.");
    }
    if (!GetPayloadValid(params, payload)) {
        return BuildResultFailure(
            params,
            CropFailure::BadInput,
            "Crop PolyData build parameters are invalid.");
    }

    return CropMeshAlgorithm::GetResult(polyData,params,payload.predicateTable->geometry,getStopRequested,std::move(sourcePayload));
}

CropMaterializationCandidate CropAlgorithm::GetRoiResult(
    const CropInputSnapshot& input, const CropBuildParams& params, RoiReadSnapshot roi,
    const std::function<bool()>& getStopRequested)
{
    CropMaterializationCandidate result;
    result.failureReason=CropFailure::BadInput;
    if (!input.data || !GetInputValid(input) || !roi || roi->GetSource()!=input.data->self) return result;
    result.sourceRevision=input.data->self;
    result.roi=std::move(roi);
    result.inputRoi=result.roi->GetRevision();
    const auto cancelled=[&] {
        if (getStopRequested && getStopRequested()) {
            result.isCancelled=true; result.failureReason=CropFailure::Cancelled;
            result.message="ROI crop cancelled."; return true;
        }
        return false;
    };
    constexpr std::size_t bridgeReserve=16*1024*1024;
    const auto lowRam=[&] {
        result.failureReason=CropFailure::LowRam;
        result.message="ROI crop exceeds the available RAM budget.";
        return result;
    };
    try {
        if (cancelled()) return result;
        if (params.availableRamBytes <= bridgeReserve) return lowRam();
        const auto budget=params.availableRamBytes-bridgeReserve;
        if (input.image) {
            const auto* image=dynamic_cast<const ImageGrid3DPayload*>(input.data->payload.get());
            if (!image || !image->GetValid()) return result;
            const auto count=GetGridVoxelCount(image->GetGeometry());
            if (!count || !*count) return result;
            RoiMaskRequest request;
            request.chunkBytes=std::min(request.chunkBytes,*count);
            // Reserve the output mask, its bridge staging allowance and one read chunk.
            if (request.chunkBytes>budget || *count>(budget-request.chunkBytes)/2) return lowRam();
            std::vector<std::uint8_t> values(*count);
            for (int a=0;a<3;++a) request.region.size[a]=static_cast<std::size_t>(image->GetGeometry().dimensions[a]);
            request.getCancelled=getStopRequested;
            std::size_t selected=0;
            for (;;) {
                const auto chunk=result.roi->GetMaskChunk(request);
                if (chunk.error!=RoiError::None) {
                    result.isCancelled=chunk.error==RoiError::Cancelled;
                    result.failureReason=chunk.error==RoiError::Cancelled ? CropFailure::Cancelled
                        : chunk.error==RoiError::TooLarge ? CropFailure::LowRam:CropFailure::MaskFailed;
                    return result;
                }
                for (std::size_t i=0;i<chunk.values.size();++i) {
                    const auto index=request.voxelOffset+i;
                    const bool valid=(!image->GetValidityMask() || (*image->GetValidityMask())[index]!=0) && chunk.values[i]!=0;
                    values[index]=valid ? 255:0; selected+=valid;
                }
                if (chunk.isComplete) break;
                request.voxelOffset=chunk.nextOffset;
            }
            if (!selected) { result.failureReason=CropFailure::EmptyResult; return result; }
            if (cancelled()) return result;
            result.outputPayload=DataInternal::ImageGridPayloadFactory::CreateMaskSnapshot(*image, std::move(values));
        } else if (input.mesh && input.mesh->mesh) {
            const auto* mesh=dynamic_cast<const SurfaceMeshPayload*>(input.data->payload.get());
            if(!mesh || !mesh->GetValid())return result;
            // Include paged writer growth and the VTK bridge's offsets and staging.
            constexpr std::size_t triangleChunk=1024;
            constexpr std::size_t chunkReserve=triangleChunk*sizeof(RoiTriangle);
            constexpr std::size_t minWriterBytes=65536;
            auto meshBudget=budget;
            for (const auto writerCount : {mesh->GetPointFields().size(),mesh->GetCellFields().size(),std::size_t{4}}) {
                if (writerCount>meshBudget/minWriterBytes) return lowRam();
                meshBudget-=writerCount*minWriterBytes;
            }
            if (meshBudget<chunkReserve) return lowRam();
            meshBudget=(meshBudget-chunkReserve)/3;
            PagedArray<double> vertices;PagedArray<std::uint64_t> topology;std::vector<MeshFieldWriter> attributes,cellAttributes;
            for(const auto& attribute:mesh->GetPointFields())attributes.push_back({attribute.name,attribute.componentCount,{}});
            for(const auto& attribute:mesh->GetCellFields())cellAttributes.push_back({attribute.name,attribute.componentCount,{}});
            MeshFieldWriter barycentric{"roi.barycentric",3,{}},parents{"roi.parent-triangle",1,{}};
            std::size_t bytes=0;
            std::size_t cost=3*(sizeof(double)*6+sizeof(std::uint64_t))+sizeof(double)+sizeof(vtkIdType);
            if (cost>meshBudget) return lowRam();
            for (const auto& field:attributes) {
                if (field.componentCount>(meshBudget-cost)/(3*sizeof(double))) return lowRam();
                cost+=field.componentCount*3*sizeof(double);
            }
            for (const auto& field:cellAttributes) {
                if (field.componentCount>(meshBudget-cost)/sizeof(double)) return lowRam();
                cost+=field.componentCount*sizeof(double);
            }
            bool overBudget=false;
            const auto& sourceVertices=mesh->GetPointValues();const auto& sourceTopology=mesh->GetTriangleIndices();
            for(std::size_t i=0;i<sourceTopology.size()/3;++i){
                if(cancelled())return result;
                std::array<std::array<double,3>,3> triangle{};for(int k=0;k<3;++k)for(int axis=0;axis<3;++axis)triangle[k][axis]=sourceVertices[sourceTopology[i*3+k]*3+axis];
                std::array<double,3> u{},v{};double uu=0,vv=0,uv=0;for(int k=0;k<3;++k){u[k]=triangle[1][k]-triangle[0][k];v[k]=triangle[2][k]-triangle[0][k];uu+=u[k]*u[k];vv+=v[k]*v[k];uv+=u[k]*v[k];}const double determinant=uu*vv-uv*uv;if(!(determinant>0))continue;
                const auto selected=result.roi->GetTriangleChunks(triangle,triangleChunk,[&](const auto& pieces){
                    for(const auto& piece:pieces){
                    std::array<double,3> edgeA{},edgeB{},normal{};
                    for(int axis=0;axis<3;++axis){
                        edgeA[axis]=piece[1][axis]-piece[0][axis];
                        edgeB[axis]=piece[2][axis]-piece[0][axis];
                    }
                    vtkMath::Cross(edgeA.data(),edgeB.data(),normal.data());
                    const auto area=std::hypot(normal[0],normal[1],normal[2]);
                    if(!(area>0.) || !std::isfinite(area))continue;
                    if(cost>meshBudget-bytes){overBudget=true;return false;}
                    bytes+=cost;
                    for(const auto& point:piece){double qu=0,qv=0;for(int k=0;k<3;++k){qu+=(point[k]-triangle[0][k])*u[k];qv+=(point[k]-triangle[0][k])*v[k];}const double b=(qu*vv-qv*uv)/determinant,c=(qv*uu-qu*uv)/determinant;const std::array<double,3> weights{1-b-c,b,c};
                        topology.push_back(vertices.size()/3);vertices.insert(vertices.end(),point.begin(),point.end());barycentric.values.insert(barycentric.values.end(),weights.begin(),weights.end());
                        for(std::size_t ai=0;ai<attributes.size();++ai){const auto& source=mesh->GetPointFields()[ai];for(std::size_t component=0;component<source.componentCount;++component){double value=0;
                            if(source.name=="measurement.valid"){value=1;for(int k=0;k<3;++k)if(weights[k]>1e-12)value=std::min(value,source.values[sourceTopology[i*3+k]*source.componentCount+component]);}
                            else for(int k=0;k<3;++k)value+=weights[k]*source.values[sourceTopology[i*3+k]*source.componentCount+component];attributes[ai].values.push_back(value);
                        }}
                    }
                    parents.values.push_back(static_cast<double>(i));for(std::size_t ai=0;ai<cellAttributes.size();++ai){const auto& source=mesh->GetCellFields()[ai];cellAttributes[ai].values.insert(cellAttributes[ai].values.end(),source.values.begin()+i*source.componentCount,source.values.begin()+(i+1)*source.componentCount);}

                    }return !getStopRequested || !getStopRequested();
                },params.meshTolerance,getStopRequested);
                if(overBudget)return lowRam();
                if(selected.error!=RoiError::None){result.failureReason=selected.error==RoiError::TooLarge?CropFailure::LowRam:selected.error==RoiError::Cancelled?CropFailure::Cancelled:CropFailure::ClipFailed;result.isCancelled=selected.error==RoiError::Cancelled;return result;}
                result.meshErrorBound=std::max(result.meshErrorBound,selected.boundaryTolerance);
                // 栅格近似的面积误差采用父三角形面积上界，不改变选片容差。
                if(selected.boundaryTolerance>0)result.meshAreaErrorBound+=.5*std::sqrt(determinant);
            }
            if(topology.empty()){result.failureReason=CropFailure::EmptyResult;return result;}
            result.meshTriangleCount=topology.size()/3;
            attributes.erase(std::remove_if(attributes.begin(),attributes.end(),[](const auto& a){return a.name=="roi.barycentric";}),attributes.end());cellAttributes.erase(std::remove_if(cellAttributes.begin(),cellAttributes.end(),[](const auto& a){return a.name=="roi.parent-triangle";}),cellAttributes.end());
            attributes.push_back(std::move(barycentric));cellAttributes.push_back(std::move(parents));
            result.outputPayload=MeshPayloadBuilder::Build(vertices.Finish(),topology.Finish(),FinishMeshFields(std::move(attributes)),mesh->GetCoordinateFrame(),FinishMeshFields(std::move(cellAttributes)),getStopRequested);
            result.preparedView=DataInternal::VtkPreparedDataView::BuildDataView(result.outputPayload);
        } else return result;
        result.recipePayload=std::make_shared<const RoiGeometryPayload>(result.roi->GetDefinition());
        if (!result.preparedView) result.preparedView=DataInternal::VtkPreparedDataView::BuildDataView(result.outputPayload,input.image);
        if (!result.outputPayload || !result.preparedView) return result;
        if (result.preparedView->image) {
            result.imageData=result.preparedView->image->image; result.maskImage=result.preparedView->image->validityMask;
        } else result.polyData=result.preparedView->mesh->mesh;
        if (cancelled()) return result;
        result.buildParameters="{\"schemaVersion\":2,\"inputRoi\":true}";
        result.isSucceeded=true; result.failureReason=CropFailure::None; result.message="ROI crop candidate ready.";
    } catch (const std::bad_alloc&) { result.failureReason=CropFailure::LowRam; }
    catch (...) { result.failureReason=CropFailure::WorkerFailed; }
    return result;
}
