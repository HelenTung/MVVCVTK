#include "FeatureSupport/WorkLimit.h"
#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceContracts.h"
#include "SurfaceSeedBuilder.h"
#include "SurfaceEdgeKey.h"
#include "SurfaceHistogramEstimator.h"
#include "SurfaceCpuSampling.h"
#include "SurfaceEdgeTopology.h"
#include "SurfaceCudaCompute.h"
#include "SurfaceGpuFinalizer.h"
#include "SurfaceBackendCost.h"
#include "SurfaceValidityRules.h"
#include <chrono>
#include "Data/DataPayloads.h"

#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkMatrix3x3.h>
#include <vtkPointData.h>
#include <vtkType.h>
#include <Windows.h>
#include <Psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <climits>
#include <cfenv>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <new>
#include <optional>
#include <string>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <xmmintrin.h>

namespace {

using Point3 = std::array<double, 3>;

// 诊断开关：默认关闭；仅 MVVCVTK_SURFACE_DIAGNOSTICS=1 时输出阶段哈希/线程信息。
bool GetSurfaceDiagnosticsEnabled()
{
    char value[8]{};
    return GetEnvironmentVariableA("MVVCVTK_SURFACE_DIAGNOSTICS", value, sizeof(value)) == 1 &&
        value[0] == '1';
}

template <class Array>
std::uint64_t HashPointArray(const Array &points)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (std::size_t index = 0; index < points.size(); ++index) {
        const auto &point = points[index];
        for (const double value : point) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            hash = (hash ^ bits) * 1099511628211ULL;
        }
    }
    return hash;
}

constexpr std::uint32_t algorithmRevision = surfaceAlgorithmRevision;
constexpr double geometryEpsilon = 1.0e-12;
constexpr double qualityRatioThreshold = 0.5;

using Triangle = SurfaceSeedTriangle;
using SurfaceCpu::SurfaceCancelled;
void CheckCancellation(std::size_t &count, const SurfaceCancelCheck &cancelled)
{
    if ((count++ & 1023U) == 0 && cancelled && cancelled())
        throw SurfaceCancelled{};
}

// P5：按连续下标区间并行。段内只写各自下标，合并按段序进行，
// 整数计数与 min/max 与串行结果逐位一致；浮点累加仍在调用方串行完成。
// 调用方按固定槽位收集每 worker 的统计；线程数由共享配额函数钳制在槽位数内，
// 否则 worker 下标会越过调用方数组。
template<class Body> void RunPointRanges(std::size_t count, unsigned threadLimit, Body&& body)
{
    const auto threads=SurfaceCpu::GetPointRangeThreadCount(count,threadLimit);
    if(threads<=1){body(std::size_t(0),count,0u);return;}
    std::vector<std::pair<std::size_t,std::size_t>> ranges;ranges.reserve(threads);
    const auto width=count/threads,extra=count%threads;std::size_t begin=0;
    for(unsigned worker=0;worker<threads;++worker){const auto length=width+(worker<extra?1:0);ranges.emplace_back(begin,begin+length);begin+=length;}
    std::vector<std::thread> workers;workers.reserve(threads-1);
    std::vector<std::exception_ptr> failures(threads);
    const auto run=[&](unsigned worker) noexcept {
        try{body(ranges[worker].first,ranges[worker].second,worker);}
        catch(...){failures[worker]=std::current_exception();}
    };
    unsigned started=1;
    for(;started<threads;++started){try{workers.emplace_back(run,started);}catch(...){break;}}
    run(0);
    for(;started<threads;++started)run(started);
    for(auto& worker:workers)if(worker.joinable())worker.join();
    for(auto& failure:failures)if(failure)std::rethrow_exception(failure);
}

using SurfaceCpu::CpuSamplingPlan;
using SurfaceCpu::CpuSamplingLease;
using SurfaceCpu::GetCpuSamplingPlan;
using SurfaceCpu::RunPointSampling;

// 新 worker 的默认栈来自当前宿主 PE，不把固定线程栈大小当作所有调用方的事实。
std::optional<std::size_t> GetComponentWorkerStackReserve() {
    MODULEINFO module{};
    const auto handle=GetModuleHandleW(nullptr);
    if (!handle || !GetModuleInformation(GetCurrentProcess(),handle,&module,sizeof(module)) ||
        module.SizeOfImage<std::max(sizeof(IMAGE_DOS_HEADER),sizeof(IMAGE_NT_HEADERS64))) return {};
    const auto *base=static_cast<const unsigned char*>(module.lpBaseOfDll);
    const auto *dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<0 ||
        std::size_t(dos->e_lfanew)>module.SizeOfImage-sizeof(IMAGE_NT_HEADERS64)) return {};
    const auto *header=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if (header->Signature!=IMAGE_NT_SIGNATURE || header->OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        !header->OptionalHeader.SizeOfStackReserve) return {};
    return std::size_t(header->OptionalHeader.SizeOfStackReserve);
}

template<class ComponentCallback>
unsigned RunComponentJobs(std::size_t begin, std::size_t end, unsigned count,
                          const SurfaceCancelCheck &cancelled, const ComponentCallback &process) {
    constexpr auto capacity=sizeof(KAFFINITY)*CHAR_BIT/2;
    std::array<std::thread,capacity-1> workers;
    std::array<std::exception_ptr,capacity> failures{};
    std::atomic<std::size_t> next{begin};
    std::atomic<bool> stopped{false};
    const auto run=[&](unsigned worker) noexcept {
        try {
            while (!stopped.load(std::memory_order_acquire)) {
                if (cancelled && cancelled()) throw SurfaceCancelled{};
                // 动态领取小批次，避免海量组件产生一项任务一次原子操作。
                const auto first=next.fetch_add(16,std::memory_order_relaxed);
                if (first>=end) break;
                const auto last=std::min(end,first+16);
                for (auto position=first;position<last;++position) {
                    if (stopped.load(std::memory_order_acquire)) return;
                    process(position,worker);
                }
            }
        } catch (...) {
            failures[worker]=std::current_exception();
            stopped.store(true,std::memory_order_release);
        }
    };
    unsigned started=1;
    for (;started<count;++started) {
        try { workers[started-1]=std::thread(run,started); }
        catch (const std::system_error &) { break; }
        catch (const std::bad_alloc &) { break; }
    }
    run(0);
    for (unsigned worker=1;worker<started;++worker) workers[worker-1].join();
    for (const auto &failure : failures) if (failure) std::rethrow_exception(failure);
    return started;
}

struct ImageGeometry final {
    std::array<int, 6> extent{};
    std::array<int, 3> dimensions{};
    std::array<double, 3> spacing{};
    std::array<double, 3> origin{};
    std::array<double, 9> direction{};
    std::array<double, 9> indexToModel{};
    std::array<double, 9> modelToIndex{};
    double voxelVolume = 0.0;
};

template <class T> double ReadScalar(const void *values, const std::size_t index)
{
    return static_cast<double>(static_cast<const T *>(values)[index]);
}

struct ScalarView final {
    const void* values = nullptr;
    std::size_t valueCount = 0;
    int vtkType = VTK_VOID;
    double (*read)(const void *, std::size_t) = nullptr;
    std::optional<std::array<double, 2>> materialRange;
    double GetValue(std::size_t index) const noexcept
    {
        const auto value = read(values, index);
        // 非有限原始节点仍属缺失支持，不得饱和成有效材料。
        return materialRange && std::isfinite(value)
                   ? std::clamp(value, (*materialRange)[0], (*materialRange)[1]) : value;
    }
    void SetReader()
    {
        switch (vtkType)
        {
        case VTK_CHAR:
            read = ReadScalar<char>;
            break;
        case VTK_SIGNED_CHAR:
            read = ReadScalar<signed char>;
            break;
        case VTK_UNSIGNED_CHAR:
            read = ReadScalar<unsigned char>;
            break;
        case VTK_SHORT:
            read = ReadScalar<short>;
            break;
        case VTK_UNSIGNED_SHORT:
            read = ReadScalar<unsigned short>;
            break;
        case VTK_INT:
            read = ReadScalar<int>;
            break;
        case VTK_UNSIGNED_INT:
            read = ReadScalar<unsigned int>;
            break;
        case VTK_LONG:
            read = ReadScalar<long>;
            break;
        case VTK_UNSIGNED_LONG:
            read = ReadScalar<unsigned long>;
            break;
        case VTK_LONG_LONG:
            read = ReadScalar<long long>;
            break;
        case VTK_UNSIGNED_LONG_LONG:
            read = ReadScalar<unsigned long long>;
            break;
        case VTK_FLOAT:
            read = ReadScalar<float>;
            break;
        case VTK_DOUBLE:
            read = ReadScalar<double>;
            break;
        }
    }
};

struct VolumeView final {
    std::array<double, 2> sourceRange{};
    ImageGeometry geometry;
    ScalarView scalars;
    const unsigned char* validity = nullptr;
    std::size_t voxelCount = 0;
};

struct ResolvedParams final
{
    std::size_t histogramWorkingBytes = 0;
    SurfaceComponentSelection componentSelection = SurfaceComponentSelection::Largest;
    SurfaceDeterminationMethod method = SurfaceDeterminationMethod::GlobalAutomatic;
    SurfaceRoiMode surfaceRoiMode = SurfaceRoiMode::SelectionOnly;
    double initialIsoValue = 0.0;
    double boundaryToleranceModel = 0.0, haloModel = 0.0;
    // LocalSurface 的有效搜索距离（模型单位）：显式 0 表示紧贴 ROI；
    // 请求缺省时由 ResolveParams 填为既有 4 体素 halo。
    double searchDistanceModel = 0.0;
    std::optional<SurfaceIsoEstimate> isoEstimate;
    std::optional<Point3> seedModelPoint;
    RoiReadSnapshot roi;
    RoiReadSnapshot backgroundSampleRoi, materialSampleRoi;
    std::vector<RoiPlane> clipPlanes;
    // LocalSurface 的有效裁剪面：clipPlanes 外扩 searchDistance；用于种子裁剪
    // 与边界点判定，保证 RoiBoundary 标记与实际网格边界一致。
    std::vector<RoiPlane> localClipPlanes;
    std::uint64_t minimumObjectVoxels = 1;
    double sharpCornerAngleDeg = 75.0;
};

enum class SampleStatus : std::uint8_t {
    Valid,
    Clipped,
    InvalidSupport
};

struct ScalarSample final {
    SampleStatus status = SampleStatus::Clipped;
    double value = 0.0;
};

struct TopologyMetrics final {
    double signedVolume = 0.0;
    std::uint64_t boundaryEdgeCount = 0;
    std::uint64_t nonManifoldEdgeCount = 0;
    std::uint64_t degenerateTriangleCount = 0;
    bool isOrientationValid = true;
    // P2 路径标识（内部审计）：本组件是否走了 8 字节打包边键排序。
    bool usedPackedEdgeKeys = false;
};


// 定长文件区间由算法持有；worker 不改变容器结构。
using SurfaceRecordRange=PagedRange<SurfacePointRecord>;
struct ComponentTotals final {
    std::uint64_t accepted=0, rejected=0, lowContrast=0, truncated=0;
    std::uint32_t nonManifold=0;
    unsigned cpuThreads=1;
    double preparationMs=0, samplingMs=0, outputMs=0, cpuSamplingMs=0;
};
void MergeComponentTotals(SurfaceAlgorithmResult &result, const ComponentTotals &totals) {
    result.acceptedPointCount+=totals.accepted;
    result.rejectedPointCount+=totals.rejected;
    result.lowContrastPointCount+=totals.lowContrast;
    result.truncatedPointCount+=totals.truncated;
    result.nonManifoldObjectCount+=totals.nonManifold;
    result.cpuThreadCount=std::max(result.cpuThreadCount,totals.cpuThreads);
    result.meshPreparationMs+=totals.preparationMs;
    result.pointSamplingMs+=totals.samplingMs;
    result.outputMs+=totals.outputMs;
    result.cpuSamplingMs+=totals.cpuSamplingMs;
}

struct MeshComponent final {
    PagedRange<std::uint32_t> sourcePointIds;
    PagedRange<Triangle> triangles;
    std::uint32_t minimumPointId = 0;
    std::uint64_t estimatedVoxelCount = 0;
    bool isClosed = false;
    TopologyMetrics topology;
};

struct ComponentSet final {
    PagedArray<MeshComponent> records;
    std::shared_ptr<PagedArray<std::uint32_t>> pointIds=std::make_shared<PagedArray<std::uint32_t>>();
    std::shared_ptr<PagedArray<Triangle>> triangleStore=std::make_shared<PagedArray<Triangle>>();
    // P2 路径标识（内部审计）：组件排序是否走 8 字节打包键、拓扑是否走打包边键。
    bool usedPackedOrder=false;
    bool usedPackedEdgeKeys=false;
    std::size_t size()const noexcept{return records.size();}
    MeshComponent& operator[](std::size_t i){return records[i];}
    const MeshComponent& operator[](std::size_t i)const{return records[i];}
};

bool GetCancelled(const SurfaceCancelCheck& getCancelled)
{
    return getCancelled && getCancelled();
}

void SendProgress(
    const SurfaceProgressCallback& onProgress,
    const SurfaceDeterminationStage stage,
    const double progress)
{
    if (onProgress) onProgress(stage, std::clamp(progress, 0.0, 1.0));
}

bool GetProduct(
    const std::size_t left,
    const std::size_t right,
    std::size_t& product)
{
    if (left != 0
        && right > std::numeric_limits<std::size_t>::max() / left) {
        return false;
    }
    product = left * right;
    return true;
}

bool GetSum(
    const std::size_t left,
    const std::size_t right,
    std::size_t& sum)
{
    if (right > std::numeric_limits<std::size_t>::max() - left) {
        return false;
    }
    sum = left + right;
    return true;
}

Point3 Add(const Point3& left, const Point3& right)
{
    return {
        left[0] + right[0],
        left[1] + right[1],
        left[2] + right[2]
    };
}

Point3 Subtract(const Point3& left, const Point3& right)
{
    return {
        left[0] - right[0],
        left[1] - right[1],
        left[2] - right[2]
    };
}

Point3 Scale(const Point3& point, const double scale)
{
    return { point[0] * scale, point[1] * scale, point[2] * scale };
}

double Dot(const Point3& left, const Point3& right)
{
    return left[0] * right[0]
        + left[1] * right[1]
        + left[2] * right[2];
}

Point3 Cross(const Point3& left, const Point3& right)
{
    return {
        left[1] * right[2] - left[2] * right[1],
        left[2] * right[0] - left[0] * right[2],
        left[0] * right[1] - left[1] * right[0]
    };
}

double GetLength(const Point3& point)
{
    return std::sqrt(std::max(0.0, Dot(point, point)));
}

bool Normalize(Point3& point)
{
    const double length = GetLength(point);
    if (!std::isfinite(length) || length <= geometryEpsilon) return false;
    point = Scale(point, 1.0 / length);
    return true;
}

Point3 Multiply(
    const std::array<double, 9>& matrix,
    const Point3& point)
{
    return {
        matrix[0] * point[0] + matrix[1] * point[1]
            + matrix[2] * point[2],
        matrix[3] * point[0] + matrix[4] * point[1]
            + matrix[5] * point[2],
        matrix[6] * point[0] + matrix[7] * point[1]
            + matrix[8] * point[2]
    };
}

bool GetInverse(
    const std::array<double, 9>& matrix,
    std::array<double, 9>& inverse,
    double& determinant)
{
    determinant = matrix[0] * (matrix[4] * matrix[8]
        - matrix[5] * matrix[7])
        - matrix[1] * (matrix[3] * matrix[8]
            - matrix[5] * matrix[6])
        + matrix[2] * (matrix[3] * matrix[7]
            - matrix[4] * matrix[6]);
    if (!std::isfinite(determinant)
        || std::abs(determinant) <= geometryEpsilon) {
        return false;
    }
    const double scale = 1.0 / determinant;
    inverse = {
        (matrix[4] * matrix[8] - matrix[5] * matrix[7]) * scale,
        (matrix[2] * matrix[7] - matrix[1] * matrix[8]) * scale,
        (matrix[1] * matrix[5] - matrix[2] * matrix[4]) * scale,
        (matrix[5] * matrix[6] - matrix[3] * matrix[8]) * scale,
        (matrix[0] * matrix[8] - matrix[2] * matrix[6]) * scale,
        (matrix[2] * matrix[3] - matrix[0] * matrix[5]) * scale,
        (matrix[3] * matrix[7] - matrix[4] * matrix[6]) * scale,
        (matrix[1] * matrix[6] - matrix[0] * matrix[7]) * scale,
        (matrix[0] * matrix[4] - matrix[1] * matrix[3]) * scale
    };
    return true;
}

Point3 GetModelPoint(
    const ImageGeometry& geometry,
    const Point3& continuousIndex)
{
    return Add(
        geometry.origin,
        Multiply(geometry.indexToModel, continuousIndex));
}

Point3 GetContinuousIndex(
    const ImageGeometry& geometry,
    const Point3& modelPoint)
{
    return Multiply(
        geometry.modelToIndex,
        Subtract(modelPoint, geometry.origin));
}

bool GetScalarSupported(const int vtkType)
{
    switch (vtkType) {
    case VTK_CHAR:
    case VTK_SIGNED_CHAR:
    case VTK_UNSIGNED_CHAR:
    case VTK_SHORT:
    case VTK_UNSIGNED_SHORT:
    case VTK_INT:
    case VTK_UNSIGNED_INT:
    case VTK_LONG:
    case VTK_UNSIGNED_LONG:
    case VTK_LONG_LONG:
    case VTK_UNSIGNED_LONG_LONG:
    case VTK_FLOAT:
    case VTK_DOUBLE:
        return true;
    default:
        return false;
    }
}

bool GetSameGeometry(
    vtkImageData& image,
    const ImageGeometry& geometry)
{
    int extent[6]{};
    double spacing[3]{};
    double origin[3]{};
    image.GetExtent(extent);
    image.GetSpacing(spacing);
    image.GetOrigin(origin);
    for (std::size_t index = 0; index < geometry.extent.size(); ++index) {
        if (extent[index] != geometry.extent[index]) return false;
    }
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (spacing[axis] != geometry.spacing[axis]
            || origin[axis] != geometry.origin[axis]) {
            return false;
        }
    }
    const auto* direction = image.GetDirectionMatrix();
    if (!direction) return false;
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            if (direction->GetElement(
                    static_cast<int>(row),
                    static_cast<int>(column))
                != geometry.direction[row * 3 + column]) {
                return false;
            }
        }
    }
    return true;
}

SurfaceFailureReason BuildVolumeView(
    const VtkImageGridSnapshot& source,
    VolumeView& volume,
    std::string& message)
{
    if (!source || !source->image || !source->data
        || !GetDataRevisionRefValid(source->data->self)) {
        message = "Surface source is unavailable.";
        return SurfaceFailureReason::InvalidSource;
    }
    auto* image = source->image.GetPointer();
    const auto* payload = dynamic_cast<const ImageGrid3DPayload*>(
        source->data->payload.get());
    if (!payload) return SurfaceFailureReason::InvalidSource;
    const auto& sourceGeometry = payload->GetGeometry();
    volume.sourceRange = payload->GetScalarRange();
    int dimensions[3]{};
    int extent[6]{};
    double spacing[3]{};
    double origin[3]{};
    image->GetDimensions(dimensions);
    image->GetExtent(extent);
    image->GetSpacing(spacing);
    image->GetOrigin(origin);
    std::size_t voxelCount = 1;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const std::int64_t extentSize =
            static_cast<std::int64_t>(extent[axis * 2 + 1])
            - static_cast<std::int64_t>(extent[axis * 2]) + 1;
        if (dimensions[axis] < 2 || extentSize != dimensions[axis] ||
            sourceGeometry.dimensions[axis] != dimensions[axis] ||
            sourceGeometry.extent[axis * 2] != extent[axis * 2] ||
            sourceGeometry.extent[axis * 2 + 1] != extent[axis * 2 + 1] || !std::isfinite(spacing[axis]) ||
            spacing[axis] <= 0.0 || !std::isfinite(origin[axis]) ||
            spacing[axis] != sourceGeometry.spacing[axis] || origin[axis] != sourceGeometry.origin[axis] ||
            !GetProduct(voxelCount, static_cast<std::size_t>(dimensions[axis]), voxelCount))
        {
            message = "Surface source geometry is invalid.";
            return SurfaceFailureReason::InvalidGeometry;
        }
        volume.geometry.dimensions[axis] = dimensions[axis];
        volume.geometry.spacing[axis] = spacing[axis];
        volume.geometry.origin[axis] = origin[axis];
        volume.geometry.extent[axis * 2] = extent[axis * 2];
        volume.geometry.extent[axis * 2 + 1] = extent[axis * 2 + 1];
    }

    const auto* direction = image->GetDirectionMatrix();
    if (!direction) {
        message = "Surface source direction is unavailable.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            const double value = direction->GetElement(
                static_cast<int>(row), static_cast<int>(column));
            if (!std::isfinite(value) || value != sourceGeometry.direction[row * 3 + column])
            {
                message = "Surface source direction is invalid.";
                return SurfaceFailureReason::InvalidGeometry;
            }
            volume.geometry.direction[row * 3 + column] = value;
            volume.geometry.indexToModel[row * 3 + column] =
                value * spacing[column];
        }
    }
    double determinant = 0.0;
    if (!GetInverse(
            volume.geometry.indexToModel,
            volume.geometry.modelToIndex,
            determinant)) {
        message = "Surface source direction is not invertible.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    volume.geometry.voxelVolume = std::abs(determinant);

    auto* scalars = image->GetPointData()
        ? image->GetPointData()->GetScalars() : nullptr;
    if (!scalars
        || scalars->GetNumberOfComponents() != 1
        || !scalars->HasStandardMemoryLayout()
        || !GetScalarSupported(scalars->GetDataType())) {
        message = "Surface source requires one supported contiguous scalar.";
        return SurfaceFailureReason::UnsupportedScalar;
    }
    const vtkIdType tupleCount = scalars->GetNumberOfTuples();
    if (tupleCount <= 0
        || static_cast<unsigned long long>(tupleCount)
            > std::numeric_limits<std::size_t>::max()
        || static_cast<std::size_t>(tupleCount) != voxelCount) {
        message = "Surface source tuple count is inconsistent.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    const void* values = scalars->GetVoidPointer(0);
    if (!values) {
        message = "Surface source scalar buffer is unavailable.";
        return SurfaceFailureReason::UnsupportedScalar;
    }
    volume.scalars = { values, voxelCount, scalars->GetDataType() };
    volume.scalars.SetReader();
    volume.voxelCount = voxelCount;

    if (source->validityMask) {
        auto* mask = source->validityMask.GetPointer();
        auto* maskScalars = mask && mask->GetPointData()
            ? mask->GetPointData()->GetScalars() : nullptr;
        if (!mask || !GetSameGeometry(*mask, volume.geometry)
            || (maskScalars
                && maskScalars->GetNumberOfTuples() != tupleCount)) {
            message = "Surface validity mask is inconsistent.";
            return SurfaceFailureReason::InvalidGeometry;
        }
        if (!maskScalars
            || maskScalars->GetDataType() != VTK_UNSIGNED_CHAR
            || maskScalars->GetNumberOfComponents() != 1
            || !maskScalars->HasStandardMemoryLayout()) {
            message = "Surface validity mask requires one contiguous uint8 scalar.";
            return SurfaceFailureReason::UnsupportedScalar;
        }
        volume.validity = static_cast<const unsigned char*>(
            maskScalars->GetVoidPointer(0));
        if (!volume.validity) {
            message = "Surface validity mask buffer is unavailable.";
            return SurfaceFailureReason::InvalidGeometry;
        }
    }
    return SurfaceFailureReason::None;
}

std::array<double, 6> GetDataBounds(const ImageGeometry& geometry)
{
    std::array<double, 6> bounds{
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest()
    };
    for (int corner = 0; corner < 8; ++corner) {
        Point3 index{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            index[axis] = static_cast<double>(
                geometry.extent[axis * 2 + ((corner >> axis) & 1)]);
        }
        const Point3 point = GetModelPoint(geometry, index);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            bounds[axis * 2] = std::min(bounds[axis * 2], point[axis]);
            bounds[axis * 2 + 1] =
                std::max(bounds[axis * 2 + 1], point[axis]);
        }
    }
    return bounds;
}

std::size_t GetTupleIndex(
    const ImageGeometry& geometry,
    const int x,
    const int y,
    const int z)
{
    const std::size_t localX = static_cast<std::size_t>(
        x - geometry.extent[0]);
    const std::size_t localY = static_cast<std::size_t>(
        y - geometry.extent[2]);
    const std::size_t localZ = static_cast<std::size_t>(
        z - geometry.extent[4]);
    return (localZ * static_cast<std::size_t>(geometry.dimensions[1])
        + localY) * static_cast<std::size_t>(geometry.dimensions[0])
        + localX;
}

template <bool Interpolate = true>
ScalarSample GetScalarAtIndex(
    const VolumeView& volume,
    const Point3& continuousIndex)
{
    std::array<int, 3> lower{};
    Point3 fraction{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double minimum = static_cast<double>(
            volume.geometry.extent[axis * 2]);
        const double maximum = static_cast<double>(
            volume.geometry.extent[axis * 2 + 1]);
        const double value = continuousIndex[axis];
        const double tolerance = 32.0
            * std::numeric_limits<double>::epsilon()
            * std::max({ 1.0, std::abs(minimum), std::abs(maximum) });
        if (!std::isfinite(value)
            || value < minimum - tolerance
            || value > maximum + tolerance) {
            return { SampleStatus::Clipped, 0.0 };
        }
        const double bounded = std::clamp(value, minimum, maximum);
        int base = static_cast<int>(std::floor(bounded));
        if (base >= volume.geometry.extent[axis * 2 + 1]) {
            base = volume.geometry.extent[axis * 2 + 1] - 1;
        }
        if (base < volume.geometry.extent[axis * 2]) {
            base = volume.geometry.extent[axis * 2];
        }
        lower[axis] = base;
        if constexpr (Interpolate)
            fraction[axis] = std::clamp(bounded - static_cast<double>(base), 0.0, 1.0);
    }

    // 原采样状态只取决于坐标和完整角点 mask，NaN 标量不会改变该状态。
    if constexpr (!Interpolate)
        if (!volume.validity) return {SampleStatus::Valid, 0.0};
    double value = 0.0;
    for (int corner = 0; corner < 8; ++corner) {
        const int x = lower[0] + (corner & 1);
        const int y = lower[1] + ((corner >> 1) & 1);
        const int z = lower[2] + ((corner >> 2) & 1);
        const std::size_t tupleIndex = GetTupleIndex(
            volume.geometry, x, y, z);
        if (volume.validity && volume.validity[tupleIndex] == 0) {
            return { SampleStatus::InvalidSupport, 0.0 };
        }
        if constexpr (Interpolate) {
            const double xWeight = (corner & 1) ? fraction[0] : 1.0 - fraction[0];
            const double yWeight = (corner & 2) ? fraction[1] : 1.0 - fraction[1];
            const double zWeight = (corner & 4) ? fraction[2] : 1.0 - fraction[2];
            value += xWeight * yWeight * zWeight * volume.scalars.GetValue(tupleIndex);
        }
    }
    return { SampleStatus::Valid, value };
}


bool GetGradientAtIndex(
    const VolumeView& volume,
    const Point3& center,
    Point3& gradientModel,
    double& magnitude)
{
    Point3 gradientIndex{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        Point3 negative = center;
        Point3 positive = center;
        negative[axis] -= 0.5;
        positive[axis] += 0.5;
        const ScalarSample before = GetScalarAtIndex(volume, negative);
        const ScalarSample after = GetScalarAtIndex(volume, positive);
        if (before.status != SampleStatus::Valid
            || after.status != SampleStatus::Valid) {
            return false;
        }
        gradientIndex[axis] = after.value - before.value;
    }
    gradientModel = {
        volume.geometry.modelToIndex[0] * gradientIndex[0]
            + volume.geometry.modelToIndex[3] * gradientIndex[1]
            + volume.geometry.modelToIndex[6] * gradientIndex[2],
        volume.geometry.modelToIndex[1] * gradientIndex[0]
            + volume.geometry.modelToIndex[4] * gradientIndex[1]
            + volume.geometry.modelToIndex[7] * gradientIndex[2],
        volume.geometry.modelToIndex[2] * gradientIndex[0]
            + volume.geometry.modelToIndex[5] * gradientIndex[1]
            + volume.geometry.modelToIndex[8] * gradientIndex[2]
    };
    magnitude = GetLength(gradientModel);
    return std::isfinite(magnitude) && magnitude > geometryEpsilon;
}

bool GetGradient(const VolumeView &volume, const Point3 &modelPoint, Point3 &gradientModel, double &magnitude)
{
    return GetGradientAtIndex(volume, GetContinuousIndex(volume.geometry, modelPoint), gradientModel, magnitude);
}

void AddFingerprint(
    std::uint64_t& fingerprint,
    const std::uint64_t value)
{
    constexpr std::uint64_t prime = 1099511628211ULL;
    for (std::size_t byte = 0; byte < sizeof(value); ++byte) {
        fingerprint ^= (value >> (byte * 8U)) & 0xffU;
        fingerprint *= prime;
    }
}

SurfaceHistogramInput GetSurfaceHistogramInput(const VolumeView& volume)
{
    SurfaceHistogramInput input{volume.geometry.dimensions, volume.scalars.values,
        volume.scalars.read, volume.validity, true};
    input.extentMinimum = {volume.geometry.extent[0], volume.geometry.extent[2],
        volume.geometry.extent[4]};
    input.origin = volume.geometry.origin;
    input.indexToModel = volume.geometry.indexToModel;
    input.modelToIndex = volume.geometry.modelToIndex;
    return input;
}

SurfaceFailureReason ResolveParams(
    const VolumeView& volume,
    const SurfaceDeterminationStartParams& input,
    const SurfaceCancelCheck& getCancelled,
    ResolvedParams& params,
    std::string& message)
{
    message = SurfaceRecipeCodec::GetError(input);
    if (!message.empty() || input.seedBlockDepth == 0 || input.seedBlockDepth > 4096)
        return SurfaceFailureReason::InvalidGeometry;
    params.sharpCornerAngleDeg = input.sharpCornerAngleDeg;
    params.method = input.method;
    params.surfaceRoiMode = input.surfaceRoiMode;
    params.componentSelection = input.componentSelection;
    params.seedModelPoint = input.seedModelPoint;

    params.minimumObjectVoxels = input.minimumObjectVoxels;
    if (params.componentSelection == SurfaceComponentSelection::Seeded
        && !params.seedModelPoint) {
        message = "Surface seeded selection requires a model-space seed.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    if (params.seedModelPoint) {
        for (const double value : *params.seedModelPoint) {
            if (!std::isfinite(value)) {
                message = "Surface seed contains a non-finite coordinate.";
                return SurfaceFailureReason::InvalidGeometry;
            }
        }
    }
    if (params.roi) {
        const auto planes=params.roi->GetClipPlanes();
        if (planes.error==RoiError::None) params.clipPlanes=planes.planes;
    }
    // BuildVolumeView 已把间距校验为有限正数；halo 必须先于搜索距离缺省值计算。
    params.boundaryToleranceModel = 0.25 * *std::min_element(volume.geometry.spacing.begin(), volume.geometry.spacing.end());
    params.haloModel = 4 * *std::max_element(volume.geometry.spacing.begin(), volume.geometry.spacing.end());
    // LocalSurface 未填搜索距离时沿用既有 4 体素 halo；显式 0.0 严格紧贴 ROI。
    params.searchDistanceModel = input.searchDistanceMm.value_or(params.haloModel);
    if (!std::isfinite(params.searchDistanceModel) || params.searchDistanceModel < 0.0) {
        message = "Surface search distance must be finite and non-negative.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    if (params.surfaceRoiMode == SurfaceRoiMode::LocalSurface) {
        // 局部起轮廓不允许无 ROI 整卷回退；裁剪域必须是可精确求交的凸平面区域。
        if (!params.roi) {
            message = "Local surface measurement requires an analysis ROI.";
            return SurfaceFailureReason::InvalidRoi;
        }
        if (params.clipPlanes.empty()) {
            // 球/圆柱/掩码/Difference/平面裁切没有精确凸平面表示；局部起轮廓必须显式
            // 拒绝，不能退化为整卷表面，也不能用近似裁剪冒充严格 ROI。
            message = "Local surface measurement requires a convex plane-clippable ROI (box crop or closed half-space).";
            return SurfaceFailureReason::UnsupportedRoi;
        }
        params.localClipPlanes = params.clipPlanes;
        if (params.searchDistanceModel > 0.0) {
            for (auto& plane : params.localClipPlanes) {
                double normal2 = 0.0;
                for (const double value : plane.normal) normal2 += value * value;
                if (!std::isfinite(normal2) || normal2 <= 0.0) {
                    message = "Surface local ROI clip plane is degenerate.";
                    return SurfaceFailureReason::InvalidRoi;
                }
                const double scale = params.searchDistanceModel / std::sqrt(normal2);
                for (std::size_t axis = 0; axis < 3; ++axis)
                    plane.origin[axis] -= plane.normal[axis] * scale;
            }
        }
    }

    const auto histogram = GetSurfaceHistogramInput(volume);
    if (input.method == SurfaceDeterminationMethod::RoiMeanIso50)
    {
        // 样本 ROI 定阈值：两个样本都必须存在且互不相同，均值必须真正分离背景/材料。
        if (!params.backgroundSampleRoi || !params.materialSampleRoi) {
            message = "RoiMeanIso50 requires background and material sample ROIs.";
            return SurfaceFailureReason::InvalidRoi;
        }
        if (params.backgroundSampleRoi->GetRevision() == params.materialSampleRoi->GetRevision()) {
            message = "Background and material sample ROIs must be different.";
            return SurfaceFailureReason::InvalidRoi;
        }
        SurfaceIsoEstimate estimate;
        SurfaceHistogramStats histogramStats;
        const auto status = SurfaceHistogramEstimator::BuildRoiMeanEstimate(histogram,
            *params.backgroundSampleRoi, *params.materialSampleRoi, getCancelled, estimate,
            message, &histogramStats);
        params.histogramWorkingBytes = histogramStats.workingBytes;
        if (status != SurfaceFailureReason::None)
            return status;
        params.isoEstimate = std::move(estimate);
    }
    else if (input.method == SurfaceDeterminationMethod::GlobalAutomatic)
    {
        if (input.materialRange)
        {
            SurfaceIsoEstimate estimate;
            estimate.backgroundValue = (*input.materialRange)[0];
            estimate.materialValue = (*input.materialRange)[1];
            params.isoEstimate = estimate;
        }
        else if (input.initialIsoValue)
        {
            // 显式阈值的缺省饱和范围来自同一正式输入，不能被另一次峰估计否决。
            SurfaceIsoEstimate estimate;
            estimate.backgroundValue = volume.sourceRange[0];
            estimate.materialValue = volume.sourceRange[1];
            if (!std::isfinite(estimate.backgroundValue) || !std::isfinite(estimate.materialValue) ||
                !std::isfinite(estimate.materialValue - estimate.backgroundValue))
                return SurfaceFailureReason::ThresholdUnreliable;
            params.isoEstimate = estimate;
        }
        else if (params.surfaceRoiMode == SurfaceRoiMode::LocalSurface)
        {
            // 局部起轮廓：同一自动阈值口径，但直方图只覆盖 analysisRoi 内有效体素。
            auto localHistogram = histogram;
            localHistogram.roi = params.roi.get();
            SurfaceHistogramStats histogramStats;
            const auto status = SurfaceHistogramEstimator::BuildRoiEstimate(
                localHistogram, getCancelled, params.isoEstimate, message, &histogramStats);
            params.histogramWorkingBytes = histogramStats.workingBytes;
            if (status != SurfaceFailureReason::None)
                return status;
        }
        else
        {
            // ROI 是评价选区；直方图只按正式输入的原始标量及有效域统计。
            SurfaceHistogramStats histogramStats;
            const auto status = SurfaceHistogramEstimator::BuildEstimate(
                histogram, getCancelled, params.isoEstimate, message, &histogramStats);
            params.histogramWorkingBytes = histogramStats.workingBytes;
            if (status != SurfaceFailureReason::None)
                return status;
        }
    }
    else
    {
        return SurfaceFailureReason::InvalidGeometry;
    }
    if (!params.isoEstimate)
        return SurfaceFailureReason::ThresholdUnreliable;
    auto &estimate = *params.isoEstimate;
    // RoiMeanIso50 的阈值恒定由样本均值按 seedFraction 生成，显式初值不覆盖；
    // 其它方法保持既有“显式初值优先、否则按估计值”的语义。
    params.initialIsoValue = input.method == SurfaceDeterminationMethod::RoiMeanIso50
        ? (1 - input.seedFraction) * estimate.backgroundValue + input.seedFraction * estimate.materialValue
        : input.initialIsoValue.value_or(
            (1 - input.seedFraction) * estimate.backgroundValue + input.seedFraction * estimate.materialValue);
    if (!(estimate.backgroundValue < params.initialIsoValue &&
          params.initialIsoValue < estimate.materialValue))
    {
        message = "Material ISO threshold must lie strictly between the material values.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    estimate.isoValue = params.initialIsoValue;
    return SurfaceFailureReason::None;
}

bool AddWorkingBytes(
    const std::size_t count,
    const std::size_t itemBytes,
    std::size_t& workingBytes)
{
    std::size_t bytes = 0;
    return GetProduct(count, itemBytes, bytes)
        && GetSum(workingBytes, bytes, workingBytes);
}

bool AddPagedWorkingBytes(std::size_t count,std::size_t width,std::size_t& bytes){
    std::size_t logical=0;if(!GetProduct(count,width,logical))return false;
    if(!logical)return true;
    std::size_t window=65536;
    while(window<logical && window<8*1024*1024)window*=2;
    return GetSum(bytes,window+8192,bytes);
}

class DisjointSet final {
public:
    explicit DisjointSet(const std::size_t size)
        : m_parent(size)
        , m_rank(size, 0)
    {
        std::iota(m_parent.begin(), m_parent.end(), 0U);
    }

    std::uint32_t GetRoot(const std::uint32_t value)
    {
        std::uint32_t current = value;
        while (m_parent[current] != current) current = m_parent[current];
        std::uint32_t next = value;
        while (m_parent[next] != next) {
            const std::uint32_t parent = m_parent[next];
            m_parent[next] = current;
            next = parent;
        }
        return current;
    }

    void SetJoined(const std::uint32_t left, const std::uint32_t right)
    {
        std::uint32_t leftRoot = GetRoot(left);
        std::uint32_t rightRoot = GetRoot(right);
        if (leftRoot == rightRoot) return;
        if (m_rank[leftRoot] < m_rank[rightRoot]) {
            std::swap(leftRoot, rightRoot);
        }
        m_parent[rightRoot] = leftRoot;
        if (m_rank[leftRoot] == m_rank[rightRoot]) ++m_rank[leftRoot];
    }

    PagedArray<std::uint32_t> ReleaseParents() { return std::move(m_parent); }
    PagedArray<std::uint8_t> ReleaseRanks() { return std::move(m_rank); }

private:
    PagedArray<std::uint32_t> m_parent;
    PagedArray<std::uint8_t> m_rank;
};

std::uint64_t GetEdgeKey(
    const std::uint32_t left,
    const std::uint32_t right)
{
    const std::uint32_t minimum = std::min(left, right);
    const std::uint32_t maximum = std::max(left, right);
    return (static_cast<std::uint64_t>(minimum) << 32U)
        | static_cast<std::uint64_t>(maximum);
}


// 64 位键的 LSD 基数排序；稳定排序，同键元素相对次序不影响后续聚合。
// 仅在键数量足够大时启用，避免小分量为 65536 个桶付出固定清零代价。
void SortPackedEdgeKeys(std::vector<std::uint64_t>& values,const SurfaceCancelCheck& cancelled)
{
    constexpr unsigned bits=16;
    constexpr std::size_t bucketCount=std::size_t{1}<<bits;
    constexpr std::uint64_t bucketMask=bucketCount-1;
    if(values.size()<65536){
        std::sort(values.begin(),values.end());
        return;
    }
    std::vector<std::uint64_t> buffer(values.size());
    std::vector<std::size_t> counts(bucketCount);
    for(unsigned pass=0;pass<4;++pass){
        const unsigned shift=pass*bits;
        std::fill(counts.begin(),counts.end(),std::size_t{0});
        for(std::size_t i=0;i<values.size();++i){
            if((i&((std::size_t{1}<<20)-1))==0 && cancelled && cancelled())throw SurfaceCancelled{};
            ++counts[(values[i]>>shift)&bucketMask];
        }
        std::size_t offset=0;
        for(auto& count:counts){const auto size=count;count=offset;offset+=size;}
        for(std::size_t i=0;i<values.size();++i){
            if((i&((std::size_t{1}<<20)-1))==0 && cancelled && cancelled())throw SurfaceCancelled{};
            buffer[counts[(values[i]>>shift)&bucketMask]++]=values[i];
        }
        values.swap(buffer);
    }
}

template<class PointArray,class TriangleArray>
TopologyMetrics GetTopologyMetrics(const PointArray& points,const TriangleArray& triangles,
                                   const SurfaceCancelCheck& cancelled={},
                                   const MeshStorage::FlushPolicy flushPolicy=MeshStorage::FlushPolicy::Sync)
{
    std::size_t cancellationBatch=0;
    TopologyMetrics metrics;
    // 退化三角形只统计，不产生边；点编号越界时整条三角形跳过。
    const auto accumulateTriangle=[&](const Triangle& triangle) {
        const auto& ids=triangle.vertices;
        if(ids[0]>=points.size() || ids[1]>=points.size() || ids[2]>=points.size()){
            ++metrics.degenerateTriangleCount;metrics.isOrientationValid=false;return false;
        }
        const Point3 edge01=Subtract(points[ids[1]],points[ids[0]]);
        const Point3 edge02=Subtract(points[ids[2]],points[ids[0]]);
        const double doubleArea=GetLength(Cross(edge01,edge02));
        if(!std::isfinite(doubleArea) || doubleArea<=geometryEpsilon)++metrics.degenerateTriangleCount;
        else metrics.signedVolume+=Dot(points[ids[0]],Cross(points[ids[1]],points[ids[2]]))/6.0;
        return true;
    };
    const auto checkpoint=[&]{if(cancelled && cancelled())throw SurfaceCancelled{};};
    bool packedCompleted=false;
    if(SurfaceEdgeKey::UsesPacked(points.size())) {
        try {
        // 每条无向边压成 8 字节：低位为 (min<<32|max)<<1，最低位保存方向（from<to 为 0，否则 1）。
        // 聚合只看同一键的条数与方向总和，元素内部顺序不影响结果。
        std::vector<std::uint64_t> edges;
        if(triangles.size()>edges.max_size()/3U)throw std::bad_alloc{};
        edges.reserve(triangles.size()*3U);
        for(const Triangle& triangle:triangles){
            CheckCancellation(cancellationBatch,cancelled);
            if(!accumulateTriangle(triangle))continue;
            const auto& ids=triangle.vertices;
            for(std::size_t i=0;i<3;++i){
                CheckCancellation(cancellationBatch,cancelled);
                const std::uint32_t from=ids[i],to=ids[(i+1)%3];
                // 方向放在最低位，保证同一无向键的所有边在排序后相邻。
                edges.push_back(SurfaceEdgeKey::Pack(from,to));
            }
        }
        SortPackedEdgeKeys(edges,cancelled);
        for(std::size_t first=0;first<edges.size();){
            CheckCancellation(cancellationBatch,cancelled);
            const auto key=SurfaceEdgeKey::UnpackKey(edges[first]);
            auto end=first;std::int64_t direction=0;
            while(end<edges.size() && SurfaceEdgeKey::UnpackKey(edges[end])==key){
                CheckCancellation(cancellationBatch,cancelled);
                direction+=SurfaceEdgeKey::UnpackDirection(edges[end]);++end;
            }
            const auto count=end-first;
            if(count==1)++metrics.boundaryEdgeCount;
            if(count>2){++metrics.nonManifoldEdgeCount;metrics.isOrientationValid=false;}
            if(count==2 && direction!=0)metrics.isOrientationValid=false;
            first=end;
        }
            packedCompleted=true;
        } catch (const std::bad_alloc&) {
            // 连续分配失败时回退到文件后备的 16 字节路径；度量从零重算，结果与打包路径一致。
            metrics=TopologyMetrics{};
        }
    }
    metrics.usedPackedEdgeKeys=packedCompleted;
    if(!packedCompleted) {
        struct Edge final {std::uint64_t key=0;int direction=0;};
        PagedArray<Edge> edges;
        if(triangles.size()>edges.max_size()/3U)throw std::bad_alloc{};
        edges.reserve(triangles.size()*3U);
        for(const Triangle& triangle:triangles){
            CheckCancellation(cancellationBatch,cancelled);
            if(!accumulateTriangle(triangle))continue;
            const auto& ids=triangle.vertices;
            for(std::size_t i=0;i<3;++i){
                CheckCancellation(cancellationBatch,cancelled);
                const auto from=ids[i],to=ids[(i+1)%3];
                edges.push_back({GetEdgeKey(from,to),from<to?1:-1});
            }
        }
        SortPagedArray(edges,[](const Edge& a,const Edge& b){return a.key<b.key || (a.key==b.key && a.direction<b.direction);},checkpoint,
            64U*1024U*1024U,flushPolicy);
        for(std::size_t first=0;first<edges.size();){
            CheckCancellation(cancellationBatch,cancelled);
            auto end=first;std::int64_t direction=0;
            while(end<edges.size() && edges[end].key==edges[first].key){CheckCancellation(cancellationBatch,cancelled);direction+=edges[end++].direction;}
            const auto count=end-first;
            if(count==1)++metrics.boundaryEdgeCount;
            if(count>2){++metrics.nonManifoldEdgeCount;metrics.isOrientationValid=false;}
            if(count==2 && direction!=0)metrics.isOrientationValid=false;
            first=end;
        }
    }
    if(metrics.degenerateTriangleCount)metrics.isOrientationValid=false;
    return metrics;
}

// 组件顺序的内存排序峰值是两份 64 位键（键 + 基数排序暂存 = 16 B/三角形），排序后保留 8 B/三角形。
// 只在可用物理内存与“剩余工作上限”都允许时驻留；不足时退回文件后备路径，两条路径全序一致。
bool GetFitsMemoryComponentOrder(const std::size_t count, const std::uint64_t availableBytes,
                                 const WorkLimit remainingBudget)
{
    if (count == 0) return true;
    if (count > SIZE_MAX / (2U * sizeof(std::uint64_t))) return false;
    const auto peakBytes = std::uint64_t(count) * 2U * std::uint64_t(sizeof(std::uint64_t));
    if (availableBytes / 8U < peakBytes) return false;
    const auto remaining = remainingBudget.GetValue();
    return !remaining || peakBytes <= std::uint64_t(*remaining);
}

std::uint64_t GetAvailablePhysicalBytes()
{
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    return GlobalMemoryStatusEx(&memory) ? memory.ullAvailPhys : 0;
}

ComponentSet BuildComponents(const PagedArray<Point3>& points,const PagedArray<Triangle>& triangles,
                             const double voxelVolume,const SurfaceCancelCheck& cancelled={},
                             const std::uint64_t packedOrderAvailableBytes=0,
                             const WorkLimit remainingBudget={},
                             const MeshStorage::FlushPolicy flushPolicy=MeshStorage::FlushPolicy::Sync)
{
    std::size_t cancellationBatch=0;
    const auto checkpoint=[&]{if(cancelled && cancelled())throw SurfaceCancelled{};};
    DisjointSet sets(points.size());
    for(const auto& triangle:triangles){
        CheckCancellation(cancellationBatch,cancelled);
        sets.SetJoined(triangle.vertices[0],triangle.vertices[1]);
        sets.SetJoined(triangle.vertices[1],triangle.vertices[2]);
    }
    struct RootTriangle final {std::uint32_t root=0;std::uint64_t index=0;};
    // 根编号与三角形序号打包成 64 位键（根在高 32 位）后排序：(root,index) 全序与逐位结果不变。
    // 可用内存不足或分配失败时退回文件后备路径，两条路径输出一致。
    PagedArray<RootTriangle> order;
    std::vector<std::uint64_t> packed;
    bool packedOrder=false;
    if(triangles.size()<=UINT32_MAX &&
        GetFitsMemoryComponentOrder(triangles.size(),
            packedOrderAvailableBytes?packedOrderAvailableBytes:GetAvailablePhysicalBytes(),
            remainingBudget)) {
        try {
            packed.resize(triangles.size());
            for(std::size_t i=0;i<triangles.size();++i){
                CheckCancellation(cancellationBatch,cancelled);
                packed[i]=(std::uint64_t(sets.GetRoot(triangles[i].vertices[0]))<<32U)|std::uint64_t(i);
            }
            SortPackedEdgeKeys(packed,cancelled);
            packedOrder=true;
        } catch(const std::bad_alloc&) {
            // 与临时 buffer 交换后立即释放；只 clear/shrink 不保证峰值内存回收。
            std::vector<std::uint64_t>().swap(packed);
        }
    }
    if(!packedOrder) {
        order.reserve(triangles.size());
        for(std::size_t i=0;i<triangles.size();++i){CheckCancellation(cancellationBatch,cancelled);order.push_back({sets.GetRoot(triangles[i].vertices[0]),i});}
        // 根编号与原三角形序号共同决定顺序，组件内的浮点累加次序不变。
        SortPagedArray(order,[](const RootTriangle& a,const RootTriangle& b){return a.root<b.root || (a.root==b.root && a.index<b.index);},checkpoint,
            2U*1024U*1024U,flushPolicy);
    }
    const auto orderSize=packedOrder?packed.size():order.size();
    const auto rootAt=[&](const std::size_t position) {
        return packedOrder?static_cast<std::uint32_t>(packed[position]>>32U):order[position].root;
    };
    const auto faceAt=[&](const std::size_t position) {
        return packedOrder?static_cast<std::size_t>(packed[position]&UINT64_C(0xffffffff)):static_cast<std::size_t>(order[position].index);
    };
    auto localIds=sets.ReleaseParents();auto seen=sets.ReleaseRanks();
    // F4：组件物化改为按组件并行（点去重、局部编号、三角形重编号），再按 root 顺序串行拼接。
    // 每个组件的产物只依赖自身三角形；拼接顺序就是原 root 顺序，点/面数组与编号逐位不变。
    std::vector<std::pair<std::size_t,std::size_t>> componentRanges;
    for(std::size_t first=0;first<orderSize;){
        auto end=first+1;
        while(end<orderSize && rootAt(end)==rootAt(first)){CheckCancellation(cancellationBatch,cancelled);++end;}
        componentRanges.emplace_back(first,end);first=end;
    }
    const auto materializePlan=GetCpuSamplingPlan();
    const auto materializeThreads=static_cast<unsigned>(std::max<std::size_t>(1,
        std::min<std::size_t>(materializePlan.threadLimit,componentRanges.size())));
    std::vector<std::vector<std::uint32_t>> componentIds(componentRanges.size());
    std::vector<std::vector<Triangle>> componentTriangles(componentRanges.size());
    std::vector<std::uint32_t> componentMinimum(componentRanges.size(),UINT32_MAX);
    // 每 worker 一份点去重标记；只清本组件写过的编号，避免每组都整表清零。
    std::vector<std::vector<std::uint8_t>> workerMarkers(materializeThreads);
    for(auto& markers:workerMarkers)markers.assign(points.size(),0);
    const auto materialize=[&](std::size_t position,unsigned worker){
        std::size_t localBatch=0;
        auto& markers=workerMarkers[worker];
        auto& ids=componentIds[position];
        auto& localTriangles=componentTriangles[position];
        const auto first=componentRanges[position].first;
        const auto end=componentRanges[position].second;
        ids.reserve((end-first)*2);
        for(auto i=first;i<end;++i){
            CheckCancellation(localBatch,cancelled);
            for(auto id:triangles[faceAt(i)].vertices)if(!markers[id]){markers[id]=1;ids.push_back(id);}
        }
        std::sort(ids.begin(),ids.end());
        ids.erase(std::unique(ids.begin(),ids.end()),ids.end());
        componentMinimum[position]=ids.front();
        localTriangles.resize(end-first);
        for(auto i=first;i<end;++i){
            CheckCancellation(localBatch,cancelled);
            auto triangle=triangles[faceAt(i)];
            for(auto& id:triangle.vertices)
                id=static_cast<std::uint32_t>(std::lower_bound(ids.begin(),ids.end(),id)-ids.begin());
            localTriangles[i-first]=triangle;
        }
        for(const auto id:ids)markers[id]=0;
    };
    if(materializeThreads>1)
        RunComponentJobs(0,componentRanges.size(),materializeThreads,cancelled,materialize);
    else
        for(std::size_t position=0;position<componentRanges.size();++position)materialize(position,0);
    (void)localIds;(void)seen;
    ComponentSet components;components.triangleStore->reserve(triangles.size());
    components.usedPackedOrder=packedOrder;
    for(std::size_t position=0;position<componentRanges.size();++position){
        CheckCancellation(cancellationBatch,cancelled);
        MeshComponent component;
        component.sourcePointIds={components.pointIds.get(),components.pointIds->size(),componentIds[position].size()};
        component.minimumPointId=componentMinimum[position];
        for(const auto id:componentIds[position])components.pointIds->push_back(id);
        component.triangles={components.triangleStore.get(),components.triangleStore->size(),componentTriangles[position].size()};
        for(const auto& triangle:componentTriangles[position])components.triangleStore->push_back(triangle);
        components.records.push_back(component);
    }
    // 拓扑度量按组件独立且只读输入/只写本组件：并行计算后按原顺序回填，结果与串行逐位一致。
    if(!components.records.empty()){
        const auto plan=GetCpuSamplingPlan();
        const auto requested=std::max<unsigned>(1,std::min<unsigned>(plan.threadLimit,
            static_cast<unsigned>(std::min<std::size_t>(components.records.size(),std::numeric_limits<unsigned>::max()))));
        std::vector<TopologyMetrics> metrics(components.records.size());
        const auto measure=[&](std::size_t position,unsigned){
            auto& component=components.records[position];
            if(component.sourcePointIds.size()==points.size()){
                metrics[position]=GetTopologyMetrics(points,component.triangles,cancelled,flushPolicy);
                return;
            }
            std::vector<Point3> localPoints(component.sourcePointIds.size());
            for(std::size_t i=0;i<component.sourcePointIds.size();++i)
                localPoints[i]=points[component.sourcePointIds[i]];
            metrics[position]=GetTopologyMetrics(localPoints,component.triangles,cancelled,flushPolicy);
        };
        if(requested>1)
            RunComponentJobs(0,components.records.size(),requested,cancelled,
                [&](std::size_t position,unsigned worker){measure(position,worker);});
        else
            for(std::size_t position=0;position<components.records.size();++position)measure(position,0);
        CheckCancellation(cancellationBatch,cancelled);
        for(std::size_t position=0;position<components.records.size();++position){
            auto& component=components.records[position];
            component.topology=std::move(metrics[position]);
            components.usedPackedEdgeKeys=components.usedPackedEdgeKeys||component.topology.usedPackedEdgeKeys;
            const auto& topology=component.topology;
            component.isClosed=topology.boundaryEdgeCount==0 && topology.nonManifoldEdgeCount==0;
            if(component.isClosed && voxelVolume>geometryEpsilon){
                const double voxelCount=std::abs(topology.signedVolume)/voxelVolume;
                if(std::isfinite(voxelCount) && voxelCount>=1.0)component.estimatedVoxelCount=voxelCount>=static_cast<double>(std::numeric_limits<long long>::max())?
                    std::numeric_limits<std::uint64_t>::max():static_cast<std::uint64_t>(std::llround(voxelCount));
            }
        }
    }
    components.pointIds->ReleasePages(flushPolicy);components.triangleStore->ReleasePages(flushPolicy);components.records.ReleasePages(flushPolicy);
    return components;
}

double GetComponentDistanceSquared(const MeshComponent &component, const PagedArray<Point3> &points,
                                   const Point3 &seed, const SurfaceCancelCheck &cancelled = {},
                                   std::uint64_t *visited = nullptr)
{
    std::size_t cancellationBatch = 0;
    double distance = std::numeric_limits<double>::max();
    for (const std::uint32_t pointId : component.sourcePointIds) {
        CheckCancellation(cancellationBatch, cancelled);
        const Point3 delta = Subtract(points[pointId], seed);
        distance = std::min(distance, Dot(delta, delta));
    }
    if(visited)*visited+=component.sourcePointIds.size();
    return distance;
}

PagedArray<std::size_t> GetSelectedComponents(const ComponentSet &components,
                                               const PagedArray<Point3> &points,
                                               const ResolvedParams &params,
                                               const SurfaceCancelCheck &cancelled,
                                               std::uint64_t &candidateCount,std::uint64_t &pointVisits,
                                               const MeshStorage::FlushPolicy flushPolicy=MeshStorage::FlushPolicy::Sync)
{
    std::size_t cancellationBatch = 0;
    PagedArray<std::size_t> eligible;
    const auto score = [&components](const std::size_t index) {
        const MeshComponent& component = components[index];
        return std::make_pair(component.estimatedVoxelCount,
                              static_cast<std::uint64_t>(component.triangles.size()));
    };
    const auto stableOrder = [&components, &score](const std::size_t left,const std::size_t right) {
        if (score(left) != score(right)) return score(left) > score(right);
        return components[left].minimumPointId < components[right].minimumPointId;
    };
    // Largest 的主键是三角形数（最大连通面片的面积代理），体积只作次键：
    // 开放截断主体没有可信体积，不能因此让闭合小碎片胜出。
    const auto largestScore = [&components](const std::size_t index) {
        const MeshComponent& component = components[index];
        return std::make_pair(static_cast<std::uint64_t>(component.triangles.size()),
                              component.estimatedVoxelCount);
    };
    const auto largestOrder = [&components, &largestScore](const std::size_t left,const std::size_t right) {
        if (largestScore(left) != largestScore(right)) return largestScore(left) > largestScore(right);
        return components[left].minimumPointId < components[right].minimumPointId;
    };
    std::optional<std::size_t> best;
    double bestDistance = 0;
    bool distanceKnown = false;
    for (std::size_t index = 0; index < components.size(); ++index) {
        CheckCancellation(cancellationBatch, cancelled);
        const auto &component = components[index];
        // 开放表面没有可信体积，保留原准入规则。
        if (component.isClosed && component.estimatedVoxelCount < params.minimumObjectVoxels) continue;
        ++candidateCount;
        if (params.componentSelection == SurfaceComponentSelection::All) {
            eligible.push_back(index);
            continue;
        }
        if (!best) { best = index; continue; }
        if (params.componentSelection == SurfaceComponentSelection::Largest) {
            // 只输出一项时不存储、排序其余候选；开放大组件按面数胜过闭合小碎片。
            if (largestOrder(index,*best)) best=index;
            continue;
        }
        // 仅一个候选时无需计算距离；存在竞争时，每件组件至多扫描一次。
        const auto &seed=*params.seedModelPoint;
        if (!distanceKnown) {
            bestDistance=GetComponentDistanceSquared(components[*best],points,seed,cancelled,&pointVisits);
            distanceKnown=true;
        }
        const auto distance=GetComponentDistanceSquared(component,points,seed,cancelled,&pointVisits);
        if (distance<bestDistance || (distance==bestDistance &&
                component.minimumPointId<components[*best].minimumPointId)) {
            best=index;bestDistance=distance;
        }
    }
    if (params.componentSelection != SurfaceComponentSelection::All)
        return best?PagedArray<std::size_t>{*best}:PagedArray<std::size_t>{};
    // All 仍按原规则排序，保留全部对象和点、面的发布顺序。
    SortPagedArray(eligible,stableOrder,[&]{if(cancelled && cancelled())throw SurfaceCancelled{};},
        2U*1024U*1024U,flushPolicy);
    return eligible;
}

void GetLocalMesh(MeshComponent &component, PagedArray<Point3> &sourcePoints,
                  PagedArray<Point3> &points, PagedArray<Triangle> &triangles,
                  const bool canConsumeSource,
                  const SurfaceCancelCheck &cancelled = {})
{
    std::size_t cancellationBatch = 0;
    if (canConsumeSource && component.sourcePointIds.size() == sourcePoints.size()) {
        CheckCancellation(cancellationBatch, cancelled);
        // 唯一组件的升序去重点编号覆盖整个源数组，局部编号与源编号相同。
        points = std::move(sourcePoints);
    } else {
        points.reserve(component.sourcePointIds.size());
        for (std::size_t index = 0; index < component.sourcePointIds.size(); ++index) {
            CheckCancellation(cancellationBatch, cancelled);
            points.push_back(sourcePoints[component.sourcePointIds[index]]);
        }
    }
    triangles.assign(component.triangles.begin(),component.triangles.end());
}

PagedArray<Point3> GetVertexNormals(const PagedArray<Point3> &points,
                                     const PagedArray<Triangle> &triangles,
                                     const CpuSamplingPlan &cpuPlan, unsigned &normalizationThreads,
                                     const SurfaceCancelCheck &cancelled = {}, const bool ownsCpuQuota = false)
{
    std::size_t cancellationBatch = 0;
    PagedArray<Point3> normals(points.size(), Point3{});
    for (const Triangle& triangle : triangles) {
        CheckCancellation(cancellationBatch, cancelled);
        const Point3 normal = Cross(
            Subtract(
                points[triangle.vertices[1]],
                points[triangle.vertices[0]]),
            Subtract(
                points[triangle.vertices[2]],
                points[triangle.vertices[0]]));
        for (const std::uint32_t pointId : triangle.vertices) {
            CheckCancellation(cancellationBatch, cancelled);
            normals[pointId] = Add(normals[pointId], normal);
        }
    }
    const auto normalize = [&](std::size_t begin, std::size_t end) {
            std::size_t batch = 0;
            for (auto i = begin; i < end; ++i) {
                CheckCancellation(batch, cancelled);
                if (!Normalize(normals[i])) normals[i] = {0.0, 0.0, 1.0};
            }
        };
    if (ownsCpuQuota) {
        // 外层组件池已租用配额；内部串行执行，不能再次申请 limit=1 的嵌套 lease。
        normalize(0,normals.size());
        normalizationThreads=1;
    } else normalizationThreads=RunPointSampling(normals.size(),cpuPlan.threadLimit,cancelled,normalize);
    return normals;
}

void SetOutwardWinding(
    const VolumeView& volume,
    const PagedArray<Point3>& points,
    PagedArray<Triangle>& triangles)
{
    double orientationScore = 0.0;
    std::size_t sampleCount = 0;
    const std::size_t stride = std::max<std::size_t>(
        1, triangles.size() / 256U);
    for (std::size_t index = 0; index < triangles.size(); index += stride) {
        const Triangle& triangle = triangles[index];
        const Point3& first = points[triangle.vertices[0]];
        const Point3& second = points[triangle.vertices[1]];
        const Point3& third = points[triangle.vertices[2]];
        Point3 triangleNormal = Cross(
            Subtract(second, first), Subtract(third, first));
        if (!Normalize(triangleNormal)) continue;
        const Point3 center = Scale(Add(Add(first, second), third), 1.0 / 3.0);
        Point3 gradient{};
        double magnitude = 0.0;
        if (!GetGradient(volume, center, gradient, magnitude)
            || !Normalize(gradient)) {
            continue;
        }
        const Point3 outward = Scale(gradient, -1.0);
        orientationScore += Dot(triangleNormal, outward);
        ++sampleCount;
    }
    if (sampleCount != 0 && orientationScore < 0.0) {
        for (Triangle& triangle : triangles) {
            std::swap(triangle.vertices[1], triangle.vertices[2]);
        }
    }
}

float GetFiniteFloat(const double value)
{
    if (!std::isfinite(value)) return 0.0F;
    const double bounded = std::clamp(
        value,
        -static_cast<double>(std::numeric_limits<float>::max()),
        static_cast<double>(std::numeric_limits<float>::max()));
    return static_cast<float>(bounded);
}

template<bool DeferRoiBoundary=false>
bool SetMaterialPoint(const VolumeView &volume, const ResolvedParams &params, const Point3 &initialPoint,
                      const Point3 &initialNormal, SurfacePointRecord &record,
                      SurfacePointDiagnostic *diagnostic = nullptr,
                      const SurfaceCudaSample* deviceSample = nullptr)
{
    record.seedPositionModel = record.positionModel = initialPoint;
    auto normal = initialNormal;
    Point3 gradient{};
    double magnitude = 0;
    // SelectionOnly 的 ROI 边缘不改变材料点细化或测量资格；LocalSurface 的
    // 裁剪边界在下面单独标记 RoiBoundary。
    Point3 center{};
    bool hasGradient = false;
    if (deviceSample) {
        std::copy_n(deviceSample->gradient, 3, gradient.begin());
        magnitude = deviceSample->magnitude;
        hasGradient = deviceSample->gradientValid != 0;
        if (hasGradient && Normalize(gradient)) normal = Scale(gradient, -1);
    } else {
        center = GetContinuousIndex(volume.geometry, initialPoint);
        hasGradient = GetGradientAtIndex(volume, center, gradient, magnitude);
        // CPU magnitude 已由同一梯度的 GetLength 得到；保留随后 normal 的归一化。
        if (hasGradient) normal = Scale(Scale(gradient, 1.0 / magnitude), -1);
    }
    if (!Normalize(normal)) {
        record.flags |= SurfacePointFlags::FitRejected | SurfacePointFlags::SeedRetained;
        return false;
    }
    record.seedNormalModel = normal;
    if (params.surfaceRoiMode == SurfaceRoiMode::LocalSurface && !params.localClipPlanes.empty()) {
        // 局部起轮廓的开放边界：点落在任一有效裁剪面 tolerance 内即属 ROI 截断边界。
        double distance = std::numeric_limits<double>::infinity();
        for (const auto& plane : params.localClipPlanes) {
            double normal2 = 0.0;
            for (std::size_t axis = 0; axis < 3; ++axis)
                normal2 += plane.normal[axis] * plane.normal[axis];
            if (!std::isfinite(normal2) || normal2 <= 0.0) continue;
            double offset = 0.0;
            for (std::size_t axis = 0; axis < 3; ++axis)
                offset += (initialPoint[axis] - plane.origin[axis]) * plane.normal[axis];
            distance = std::min(distance, offset / std::sqrt(normal2));
        }
        if (std::isfinite(distance) && distance <= params.boundaryToleranceModel)
            record.flags |= SurfacePointFlags::RoiBoundary;
    }
    // 原始分支的饱和节点梯度、位置和支持规则；不再保留局部剖面拟合路径。
    // 不可变输入下首次采样已给出相同 magnitude，无需重复 6 次插值。
    record.normalModel = {GetFiniteFloat(normal[0]), GetFiniteFloat(normal[1]), GetFiniteFloat(normal[2])};
    record.localThreshold = GetFiniteFloat(params.initialIsoValue);
    record.gradientMagnitude = GetFiniteFloat(magnitude);
    const auto support = deviceSample
        ? (deviceSample->support == 1 ? SampleStatus::Valid : SampleStatus::InvalidSupport)
        : GetScalarAtIndex<false>(volume, center).status;
    record.validSupportRatio = support == SampleStatus::Valid ? 1.0F : 0.0F;
    if (support != SampleStatus::Valid) record.flags |= SurfacePointFlags::InvalidSupport;
    if (diagnostic) {
        diagnostic->isAvailable = true;
        diagnostic->point = record;
        diagnostic->message = "Material threshold has no local refinement profile.";
    }
    return true;
}

bool GetPointAtDataBoundary(
    const ImageGeometry& geometry,
    const Point3& modelPoint,
    const double toleranceModel)
{
    const Point3 index = GetContinuousIndex(geometry, modelPoint);
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double toleranceIndex = toleranceModel
            / geometry.spacing[axis];
        if (std::abs(index[axis]
                - static_cast<double>(geometry.extent[axis * 2]))
                <= toleranceIndex
            || std::abs(index[axis]
                - static_cast<double>(geometry.extent[axis * 2 + 1]))
                <= toleranceIndex) {
            return true;
        }
    }
    return false;
}

void SetMaterialTriangleFlags(const PagedArray<Point3> &points, const PagedArray<Triangle> &triangles,
                              const PagedArray<Point3> &normals, const double cornerCosine,
                              SurfaceRecordRange records,
                              const SurfaceCancelCheck &cancelled = {})
{
    std::size_t cancellationBatch = 0;
    for (const Triangle& triangle : triangles) {
        CheckCancellation(cancellationBatch, cancelled);
        const auto& ids = triangle.vertices;
        auto face = Cross(Subtract(points[ids[1]],points[ids[0]]),
                          Subtract(points[ids[2]],points[ids[0]]));
        const double length = GetLength(face);
        // 材料流程的前后位置相同；复用尖角检测的原面及长度，保留原比较而非用 Normalize 失败代替。
        if (length <= geometryEpsilon || Dot(face,face) <= 0.0) {
            for (const std::uint32_t pointId : ids) {
                CheckCancellation(cancellationBatch, cancelled);
                records[pointId].flags |=
                    SurfacePointFlags::TriangleFlipRisk | SurfacePointFlags::SeedRetained;
            }
        }
        if (!std::isfinite(length) || length <= geometryEpsilon) continue;
        face = Scale(face,1.0/length);
        for (const auto pointId : ids) {
            if (Dot(face,normals[pointId]) < cornerCosine)
                records[pointId].flags |= SurfacePointFlags::SharpCorner;
        }
    }
}

SurfaceMetricValidity GetVolumeValidity(
    const TopologyMetrics& topology,
    const bool isTruncated,
    const bool hasQuality)
{
    // 规则实现放在内部头中由测试直接覆盖；此处只做字段投影，判定顺序不变。
    const SurfaceTopologyGate gate{
        topology.boundaryEdgeCount, topology.nonManifoldEdgeCount,
        topology.degenerateTriangleCount, topology.isOrientationValid,
        topology.signedVolume};
    return GetVolumeValidityRule(gate, isTruncated, hasQuality);
}

SurfaceMetricValidity GetAreaValidity(
    const TopologyMetrics& topology,
    const bool isTruncated,
    const bool hasQuality)
{
    if (!hasQuality) return SurfaceMetricValidity::InsufficientQuality;
    if (topology.nonManifoldEdgeCount != 0
        || topology.degenerateTriangleCount != 0
        || !topology.isOrientationValid) {
        return SurfaceMetricValidity::NonManifold;
    }
    if (isTruncated) return SurfaceMetricValidity::Truncated;
    if (topology.boundaryEdgeCount != 0) {
        return SurfaceMetricValidity::OpenSurface;
    }
    return SurfaceMetricValidity::Valid;
}

// 裁切/有效域的开放边界：采样点所在体素或其六邻域不属于有效域时视为 ROI 边界。
// 只读查询，不改变掩膜或采样结果。
bool GetPointAtRoiBoundary(const VolumeView& volume, const Point3& modelPoint)
{
    if (!volume.validity) return false;
    const auto index = GetContinuousIndex(volume.geometry, modelPoint);
    const auto& extent = volume.geometry.extent;
    std::int64_t center[3]{};
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(index[axis])) return true;
        const auto rounded = std::llround(index[axis]);
        if (rounded < extent[axis * 2] || rounded > extent[axis * 2 + 1]) return true;
        center[axis] = rounded;
    }
    const auto isInvalid = [&](const std::int64_t x, const std::int64_t y, const std::int64_t z) {
        if (x < extent[0] || x > extent[1] || y < extent[2] || y > extent[3]
            || z < extent[4] || z > extent[5]) return true;
        return volume.validity[GetTupleIndex(volume.geometry, static_cast<int>(x), static_cast<int>(y), static_cast<int>(z))] == 0;
    };
    if (isInvalid(center[0], center[1], center[2])) return true;
    static constexpr int offsets[6][3] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& offset : offsets)
        if (isInvalid(center[0] + offset[0], center[1] + offset[1], center[2] + offset[2])) return true;
    return false;
}

// 开放/截断对象的体素法体积：在对象点包围盒内按材料阈值建行段，取与表面点相邻的
// 材料连通段并累计体素数。只用于发布/对照，不改变拓扑有效性或网格。
std::optional<double> GetObjectVoxelVolume(
    const VolumeView& volume, const ResolvedParams& params,
    const SurfaceRecordRange& records, const SurfaceCancelCheck& cancelled)
{
    const double iso = params.initialIsoValue;
    if (!std::isfinite(iso) || records.empty() || volume.geometry.voxelVolume <= 0
        || !(volume.sourceRange[0] < iso && iso < volume.sourceRange[1])) return std::nullopt;
    const auto& extent = volume.geometry.extent;
    std::array<std::int64_t, 6> bounds{
        std::numeric_limits<std::int64_t>::max(), std::numeric_limits<std::int64_t>::lowest(),
        std::numeric_limits<std::int64_t>::max(), std::numeric_limits<std::int64_t>::lowest(),
        std::numeric_limits<std::int64_t>::max(), std::numeric_limits<std::int64_t>::lowest()};
    for (const auto& record : records) {
        const auto index = GetContinuousIndex(volume.geometry, record.positionModel);
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(index[axis])) return std::nullopt;
            const auto low = static_cast<std::int64_t>(std::floor(index[axis])) - 1;
            const auto high = static_cast<std::int64_t>(std::ceil(index[axis])) + 1;
            bounds[axis * 2] = std::min(bounds[axis * 2], low);
            bounds[axis * 2 + 1] = std::max(bounds[axis * 2 + 1], high);
        }
    }
    for (int axis = 0; axis < 3; ++axis) {
        bounds[axis * 2] = std::max<std::int64_t>(bounds[axis * 2], extent[axis * 2]);
        bounds[axis * 2 + 1] = std::min<std::int64_t>(bounds[axis * 2 + 1], extent[axis * 2 + 1]);
        if (bounds[axis * 2] > bounds[axis * 2 + 1]) return std::nullopt;
    }
    const auto nx = static_cast<std::size_t>(bounds[1] - bounds[0] + 1);
    const auto ny = static_cast<std::size_t>(bounds[3] - bounds[2] + 1);
    const auto nz = static_cast<std::size_t>(bounds[5] - bounds[4] + 1);
    constexpr std::size_t voxelLimit = 2500000000ULL;
    if (ny > voxelLimit / nx || nz > voxelLimit / (nx * ny)) return std::nullopt;
    const auto isMaterial = [&](const std::int64_t x, const std::int64_t y, const std::int64_t z) {
        const auto tuple = GetTupleIndex(volume.geometry, static_cast<int>(x), static_cast<int>(y), static_cast<int>(z));
        if (volume.validity && volume.validity[tuple] == 0) return false;
        const auto value = volume.scalars.GetValue(tuple);
        return std::isfinite(value) && value >= iso;
    };
    using Run = std::pair<std::int64_t, std::int64_t>;
    std::vector<std::vector<Run>> rows(ny * nz);
    std::size_t cancellationBatch = 0;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        CheckCancellation(cancellationBatch, cancelled);
        const auto y = bounds[2] + static_cast<std::int64_t>(row / nz);
        const auto z = bounds[4] + static_cast<std::int64_t>(row % nz);
        auto& runs = rows[row];
        bool inRun = false;
        Run current{};
        for (std::int64_t x = bounds[0]; x <= bounds[1]; ++x) {
            if (isMaterial(x, y, z)) {
                if (!inRun) { current = {x, x}; inRun = true; }
                else current.second = x;
            } else if (inRun) {
                runs.push_back(current);
                inRun = false;
            }
        }
        if (inRun) runs.push_back(current);
    }
    const auto findRun = [](const std::vector<Run>& runs, const std::int64_t x) -> std::optional<std::size_t> {
        for (std::size_t index = 0; index < runs.size(); ++index)
            if (x >= runs[index].first && x <= runs[index].second) return index;
        return std::nullopt;
    };
    std::optional<std::pair<std::size_t, std::size_t>> seed;
    double seedValue = -std::numeric_limits<double>::infinity();
    static constexpr int seedOffsets[7][3] = {
        {0, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& record : records) {
        const auto index = GetContinuousIndex(volume.geometry, record.positionModel);
        const std::int64_t x = std::llround(index[0]);
        const std::int64_t y = std::llround(index[1]);
        const std::int64_t z = std::llround(index[2]);
        for (const auto& offset : seedOffsets) {
            const auto sx = x + offset[0], sy = y + offset[1], sz = z + offset[2];
            if (sx < bounds[0] || sx > bounds[1] || sy < bounds[2] || sy > bounds[3]
                || sz < bounds[4] || sz > bounds[5] || !isMaterial(sx, sy, sz)) continue;
            const auto row = static_cast<std::size_t>(sy - bounds[2]) * nz
                + static_cast<std::size_t>(sz - bounds[4]);
            const auto run = findRun(rows[row], sx);
            if (!run) continue;
            const auto value = volume.scalars.GetValue(GetTupleIndex(volume.geometry,
                static_cast<int>(sx), static_cast<int>(sy), static_cast<int>(sz)));
            if (value > seedValue) { seedValue = value; seed = std::make_pair(row, *run); }
        }
        if (seed) break;
    }
    if (!seed) return std::nullopt;
    std::vector<std::vector<std::uint8_t>> visited(rows.size());
    for (std::size_t row = 0; row < rows.size(); ++row) visited[row].assign(rows[row].size(), 0);
    std::vector<std::pair<std::size_t, std::size_t>> stack{*seed};
    visited[seed->first][seed->second] = 1;
    // 部分体积权重：体素中心到等值面的有符号距离由灰度/梯度估计，
    // 体素占有率为 clamp(0.5 + (v-iso)/|grad v|, 0, 1)，比二值计数更接近真实体积。
    const double background = params.isoEstimate
        ? params.isoEstimate->backgroundValue : volume.sourceRange[0];
    const double material = params.isoEstimate
        ? params.isoEstimate->materialValue : volume.sourceRange[1];
    const bool hasPartialVolume = std::isfinite(background) && std::isfinite(material)
        && background < iso && iso < material;
    const auto valueAt = [&](const std::int64_t x, const std::int64_t y, const std::int64_t z) {
        if (x < extent[0] || x > extent[1] || y < extent[2] || y > extent[3]
            || z < extent[4] || z > extent[5]) return background;
        const auto tuple = GetTupleIndex(volume.geometry,
            static_cast<int>(x), static_cast<int>(y), static_cast<int>(z));
        if (volume.validity && volume.validity[tuple] == 0) return background;
        const auto value = volume.scalars.GetValue(tuple);
        return std::isfinite(value) ? value : background;
    };
    const auto occupancy = [&](const std::int64_t x, const std::int64_t y, const std::int64_t z) {
        const double value = valueAt(x, y, z);
        if (!hasPartialVolume) return value >= iso ? 1.0 : 0.0;
        const double gx = 0.5 * (valueAt(x + 1, y, z) - valueAt(x - 1, y, z));
        const double gy = 0.5 * (valueAt(x, y + 1, z) - valueAt(x, y - 1, z));
        const double gz = 0.5 * (valueAt(x, y, z + 1) - valueAt(x, y, z - 1));
        const double gradient = std::sqrt(gx * gx + gy * gy + gz * gz);
        if (!(gradient > 1.0e-12)) return value >= iso ? 1.0 : 0.0;
        return std::clamp(0.5 + (value - iso) / gradient, 0.0, 1.0);
    };
    std::unordered_set<std::size_t> countedBackground;
    double materialVolumeVoxels = 0.0;
    std::size_t cancellationChecks = 0;
    static constexpr int neighbourOffsets[6][3] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    while (!stack.empty()) {
        CheckCancellation(cancellationBatch, cancelled);
        const auto [row, runIndex] = stack.back();
        stack.pop_back();
        const auto& run = rows[row][runIndex];
        const auto yIndex = static_cast<std::int64_t>(row / nz);
        const auto zIndex = static_cast<std::int64_t>(row % nz);
        const auto y = bounds[2] + yIndex;
        const auto z = bounds[4] + zIndex;
        for (std::int64_t x = run.first; x <= run.second; ++x) {
            CheckCancellation(cancellationChecks, cancelled);
            bool isBoundary = false;
            for (const auto& offset : neighbourOffsets) {
                const auto nx = x + offset[0], ny = y + offset[1], nz2 = z + offset[2];
                const bool inExtent = nx >= extent[0] && nx <= extent[1]
                    && ny >= extent[2] && ny <= extent[3]
                    && nz2 >= extent[4] && nz2 <= extent[5];
                if (!inExtent || !isMaterial(nx, ny, nz2)) {
                    isBoundary = true;
                    // 背景侧紧邻体素只在其物理边界内计入；同一体素只加一次。
                    if (inExtent) {
                        const auto tuple = GetTupleIndex(volume.geometry,
                            static_cast<int>(nx), static_cast<int>(ny), static_cast<int>(nz2));
                        if ((!volume.validity || volume.validity[tuple] != 0)
                            && countedBackground.insert(tuple).second)
                            materialVolumeVoxels += occupancy(nx, ny, nz2);
                    }
                }
            }
            materialVolumeVoxels += isBoundary ? occupancy(x, y, z) : 1.0;
        }
        // 六邻接：同行的 x 方向由 run 自身覆盖；只扩散 y±1 和 z±1 两行。
        const std::array<std::pair<std::int64_t, std::int64_t>, 4> adjacent{{
            {yIndex + 1, zIndex}, {yIndex - 1, zIndex},
            {yIndex, zIndex + 1}, {yIndex, zIndex - 1}}};
        for (const auto& [ay, az] : adjacent) {
            if (ay < 0 || az < 0 || ay >= static_cast<std::int64_t>(ny)
                || az >= static_cast<std::int64_t>(nz)) continue;
            const auto nextRow = static_cast<std::size_t>(ay) * nz + static_cast<std::size_t>(az);
            for (std::size_t index = 0; index < rows[nextRow].size(); ++index) {
                if (visited[nextRow][index]) continue;
                const auto& next = rows[nextRow][index];
                if (next.second < run.first || next.first > run.second) continue;
                visited[nextRow][index] = 1;
                stack.emplace_back(nextRow, index);
            }
        }
    }
    return materialVolumeVoxels * volume.geometry.voxelVolume;
}

void WriteObjectResult(const VolumeView &volume, const ResolvedParams &params, const std::uint32_t objectIndex,
                     const PagedArray<Point3> &originalPoints, const PagedArray<Triangle> &triangles,
                     SurfaceRecordRange records, PagedArray<Point3>& classifications,
                     const TopologyMetrics& cachedTopology, SurfaceAlgorithmResult &result, ComponentTotals &totals,
                     const SurfaceCancelCheck &cancelled = {})
{
    std::size_t cancellationBatch = 0;
    const auto firstPoint=result.objects[objectIndex].firstPoint;
    const auto firstTriangle=result.objects[objectIndex].firstTriangle;
    // 当前材料流程保留 seed 位置；直接复用同一几何，省去整组件副本。
    const auto& refinedPoints=originalPoints;
    // 整体翻转不改变边关联、退化和方向一致性；体积仍按最终顺序重新累加。
    auto topology=cachedTopology;
    topology.signedVolume=0;

    std::uint64_t acceptedCount = 0;
    std::uint64_t lowContrastCount = 0;
    bool isTruncated = false;
    const double boundaryTolerance = std::max(
        params.boundaryToleranceModel, 1.0e-8);
    std::array<double, 6> bounds{
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest()
    };
    struct PointRangeTotals final {
        std::uint64_t accepted=0, lowContrast=0, truncated=0;
        bool isTruncated=false;
        std::array<double,6> bounds{
            std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
            std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
            std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest()};
    };
    const auto pointCount = records.size();
    // 固定 SurfaceCpu::kPointRangeSlotCount 个槽位：RunPointRanges 保证 worker 下标不越界，
    // 未使用的槽保持中性值，按区间顺序合并不会改变结果。
    std::vector<PointRangeTotals> rangeTotals(SurfaceCpu::kPointRangeSlotCount);
    const auto outputThreads=GetCpuSamplingPlan().threadLimit;
    RunPointRanges(pointCount,outputThreads,[&](std::size_t first,std::size_t last,unsigned worker){
        std::size_t localBatch=0;
        auto& acc=rangeTotals[worker];
        for(std::size_t pointIndex=first;pointIndex<last;++pointIndex){
            CheckCancellation(localBatch,cancelled);
            SurfacePointRecord& record=records[pointIndex];
            // 风险已在三角面准备时判定；恢复仍在采样后执行，使用采样完成的 seedNormalModel。
            if (GetSurfaceFlag(record.flags,SurfacePointFlags::TriangleFlipRisk)) {
                record.positionModel=originalPoints[pointIndex];
                record.offsetFromSeed=0;
                record.normalModel={GetFiniteFloat(record.seedNormalModel[0]),
                                    GetFiniteFloat(record.seedNormalModel[1]),
                                    GetFiniteFloat(record.seedNormalModel[2])};
            }
            record.objectIndex = objectIndex;
            const bool roiBoundary = GetPointAtRoiBoundary(volume, record.positionModel);
            auto& classified=classifications[pointIndex];
            classified={SurfaceContract::GetPointValid(record,params.method)?1.:0.,
                GetPointAtDataBoundary(volume.geometry,record.positionModel,boundaryTolerance)?1.:0.,
                roiBoundary?1.:0.};
            if (classified[0]!=0) ++acc.accepted;
            if (GetSurfaceFlag(
                    record.flags, SurfacePointFlags::LowContrast)) {
                ++acc.lowContrast;
            }
            if (GetSurfaceFlag(record.flags, SurfacePointFlags::ProfileClipped) ||
                GetSurfaceFlag(record.flags, SurfacePointFlags::RoiBoundary) ||
                classified[1]!=0 || classified[2]!=0)
            {
                acc.isTruncated = true;
                ++acc.truncated;
            }
            for (std::size_t axis = 0; axis < 3; ++axis) {
                acc.bounds[axis * 2] = std::min(acc.bounds[axis * 2], record.positionModel[axis]);
                acc.bounds[axis * 2 + 1] = std::max(acc.bounds[axis * 2 + 1], record.positionModel[axis]);
            }
        }
    });
    // 合并严格按区间顺序：整数求和与 min/max 均与串行逐位一致。
    for(const auto& acc:rangeTotals){
        acceptedCount+=acc.accepted;
        lowContrastCount+=acc.lowContrast;
        totals.truncated+=acc.truncated;
        isTruncated=isTruncated||acc.isTruncated;
        for(std::size_t axis=0;axis<3;++axis){
            bounds[axis*2]=std::min(bounds[axis*2],acc.bounds[axis*2]);
            bounds[axis*2+1]=std::max(bounds[axis*2+1],acc.bounds[axis*2+1]);
        }
    }
    double validArea = 0.0;
    double totalArea = 0.0;
    // 无体积输出的对象不再累加体积；面积、质量判定和有效体积的顺序保持原样。
    const bool calculateVolume = topology.nonManifoldEdgeCount == 0 && !isTruncated &&
        topology.boundaryEdgeCount == 0 && topology.isOrientationValid && topology.degenerateTriangleCount == 0;
    std::size_t triangleIndex=0;
    for (const auto& triangle : triangles) {
        CheckCancellation(cancellationBatch, cancelled);
        const auto& ids = triangle.vertices;
        const auto edgeA = Subtract(records[ids[1]].positionModel, records[ids[0]].positionModel);
        const auto edgeB = Subtract(records[ids[2]].positionModel, records[ids[0]].positionModel);
        const double doubleArea=GetLength(Cross(edgeA,edgeB));
        const double area = 0.5 * doubleArea;
        // 体积按全体三角形完整累加，不再被“所有顶点通过质量检查”的前缀门控截断；
        // 有效性仍由 GetVolumeValidity 的拓扑与质量条件统一判定。
        if(calculateVolume && std::isfinite(doubleArea)&&doubleArea>geometryEpsilon)
            topology.signedVolume+=Dot(refinedPoints[ids[0]],Cross(refinedPoints[ids[1]],refinedPoints[ids[2]]))/6.0;
        bool isValid = std::isfinite(area) && area > geometryEpsilon;
        for (const auto id : ids) {
            CheckCancellation(cancellationBatch, cancelled);
            isValid = isValid && classifications[id][0]!=0 && classifications[id][1]==0 && classifications[id][2]==0;
        }
        if (std::isfinite(area)) { totalArea += area; if (isValid) validArea += area; }
        result.triangleValidity[std::size_t(firstTriangle)+triangleIndex++]=isValid ? 1 : 0;
    }
    const bool hasFiniteArea = std::isfinite(totalArea) && std::isfinite(validArea);
    const double validAreaRatio = hasFiniteArea && totalArea > 0.0 ? validArea / totalArea : 0.0;
    const bool hasQuality = hasFiniteArea && validAreaRatio >= qualityRatioThreshold;

    SurfaceObjectRecord object;
    object.objectIndex = objectIndex;
    object.firstPoint = firstPoint;
    object.pointCount = records.size();
    object.firstTriangle = firstTriangle;
    object.triangleCount = triangles.size();
    object.boundsModel = bounds;
    object.validAreaRatio = validAreaRatio;
    object.isClosed = topology.boundaryEdgeCount == 0;
    object.isManifold = topology.nonManifoldEdgeCount == 0
        && topology.degenerateTriangleCount == 0;
    object.isTruncated = isTruncated;
    object.isOrientationValid = topology.isOrientationValid;
    object.areaValidity = GetAreaValidity(
        topology, isTruncated, hasQuality);
    object.totalAreaModelUnit2 = totalArea;
    if (object.areaValidity != SurfaceMetricValidity::InsufficientQuality
        && object.areaValidity != SurfaceMetricValidity::NonManifold) {
        object.areaModelUnit2 = validArea;
    }
    object.volumeValidity = GetVolumeValidity(
        topology, isTruncated, hasQuality);
    const auto voxelVolume = GetObjectVoxelVolume(volume, params, records, cancelled);
    if (voxelVolume) object.voxelVolumeModelUnit3 = *voxelVolume;
    if (object.volumeValidity == SurfaceMetricValidity::Valid) {
        object.volumeModelUnit3 = std::abs(topology.signedVolume);
        object.volumeMethod = SurfaceVolumeMethod::Signed;
    } else if (voxelVolume) {
        // 开放/截断对象用体素法给出可比较的体积，但有效性仍保持原判定，不冒充认证值。
        object.volumeModelUnit3 = *voxelVolume;
        object.volumeMethod = SurfaceVolumeMethod::Voxel;
    }

    if (!object.isManifold) ++totals.nonManifold;
    totals.accepted+=acceptedCount;
    totals.lowContrast+=lowContrastCount;
    totals.rejected+=records.size()-acceptedCount;
    const auto pointOffset=static_cast<std::uint32_t>(firstPoint);
    const auto indexBase=std::size_t(firstTriangle)*3;
    const auto triangleCount=triangles.size();
    RunPointRanges(triangleCount,outputThreads,[&](std::size_t first,std::size_t last,unsigned){
        std::size_t localBatch=0;
        for(std::size_t triangleIndex=first;triangleIndex<last;++triangleIndex){
            CheckCancellation(localBatch,cancelled);
            const auto& triangle=triangles[triangleIndex];
            for(unsigned corner=0;corner<3;++corner){
                CheckCancellation(localBatch,cancelled);
                result.triangleIndices[indexBase+triangleIndex*3+corner]=pointOffset+triangle.vertices[corner];
            }
        }
    });
    result.objects[objectIndex]=std::move(object);
}

SurfaceFailureReason SetAdditionalInputs(const VtkImageGridSnapshot &source,
                                         const SurfaceDeterminationStartParams &params,
                                         const SurfaceAlgorithmInputs &inputs, VolumeView &volume,
                                         std::string &message)
{
    if (params.analysisRoi.has_value() != static_cast<bool>(inputs.roi)
        || (inputs.roi && (inputs.roi->GetRevision() != *params.analysisRoi
                           || inputs.roi->GetSource() != source->data->self))) {
        message = "Surface ROI snapshot does not match the request/source.";
        return SurfaceFailureReason::InvalidRoi;
    }
    const auto sampleValid = [&](const std::optional<DataRevisionRef>& ref,
                                 const RoiReadSnapshot& snapshot) {
        if (ref.has_value() != static_cast<bool>(snapshot)) return false;
        return !snapshot
            || (snapshot->GetRevision() == *ref && snapshot->GetSource() == source->data->self);
    };
    if (!sampleValid(params.backgroundSampleRoi, inputs.backgroundSampleRoi)
        || !sampleValid(params.materialSampleRoi, inputs.materialSampleRoi)) {
        message = "Surface sample ROI snapshot does not match the request/source.";
        return SurfaceFailureReason::InvalidRoi;
    }
    if (params.method == SurfaceDeterminationMethod::RoiMeanIso50) {
        if (!inputs.backgroundSampleRoi || !inputs.materialSampleRoi) {
            message = "RoiMeanIso50 requires both sample ROI snapshots.";
            return SurfaceFailureReason::InvalidRoi;
        }
        if (inputs.backgroundSampleRoi->GetRevision() == inputs.materialSampleRoi->GetRevision()) {
            message = "Background and material sample ROIs must be different.";
            return SurfaceFailureReason::InvalidRoi;
        }
    }
    else if (inputs.backgroundSampleRoi || inputs.materialSampleRoi) {
        message = "Sample ROIs are only valid for RoiMeanIso50.";
        return SurfaceFailureReason::InvalidRoi;
    }
    if (params.surfaceRoiMode == SurfaceRoiMode::LocalSurface && !inputs.roi) {
        message = "Local surface measurement requires an analysis ROI.";
        return SurfaceFailureReason::InvalidRoi;
    }
    // 父表面复用只允许 SelectionOnly 的重新选片；LocalSurface 若复用完整父表面
    // 会绕过 ROI 裁剪输出整面表面。
    if (params.surfaceRoiMode == SurfaceRoiMode::LocalSurface && params.parentGeneration) {
        message = "Local surface measurement cannot reuse a complete parent surface.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    return SurfaceFailureReason::None;
}


SurfaceAlgorithmResult BuildSurfaceImpl(const VtkImageGridSnapshot &source,
                                        const SurfaceDeterminationStartParams &inputParams,
                                        const WorkLimit maxWorkingBytes,
                                        const SurfaceCancelCheck &getCancelled,
                                        const SurfaceProgressCallback &onProgress,
                                        const SurfaceAlgorithmInputs &inputs,
                                        const std::uint64_t availableBytesForComponentOrder,
                                        const std::uint64_t denseEdgesAvailableBytes,
                                        const MeshStorage::FlushPolicy flushPolicy)
{
    SurfaceAlgorithmResult result;
    std::optional<std::pair<SurfaceBackendCalibrationCache::Key,SurfaceBackendCalibration>> completedCalibration;
    char profilingSetting[8]{};
    result.cudaProfilingRequested =
        GetEnvironmentVariableA("MVVCVTK_SURFACE_GPU_PROFILE",profilingSetting,sizeof(profilingSetting))==1 &&
        profilingSetting[0]=='1';
    const auto profileStart = [&] {
        return result.cudaProfilingRequested ? std::chrono::steady_clock::now() :
                                              std::chrono::steady_clock::time_point{};
    };
    const auto profileRecord = [&](double &milliseconds, const std::chrono::steady_clock::time_point start) {
        if (result.cudaProfilingRequested)
            milliseconds += std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    };
    result.sourceRevision = source && source->data ? source->data->self : DataRevisionRef{};
    result.method = inputParams.method;
    result.algorithmRevision = algorithmRevision;
    const auto fail = [&](SurfaceFailureReason reason, const std::string &message) {
        result.failureReason = reason;
        result.message = message;
        result.status = reason == SurfaceFailureReason::Cancelled ? SurfaceResultStatus::Cancelled
                                                                  : SurfaceResultStatus::Failed;
        PagedArray<SurfacePointRecord>().swap(result.points);
        PagedArray<std::uint32_t>().swap(result.triangleIndices);
        PagedArray<std::uint8_t>().swap(result.triangleValidity);
        PagedArray<SurfaceObjectRecord>().swap(result.objects);
        result.interfaces.clear();
        result.acceptedPointCount = 0;
        result.rejectedPointCount = 0;
        result.lowContrastPointCount = 0;
        result.truncatedPointCount = 0;
        result.nonManifoldObjectCount = 0;
        PagedArray<SurfaceSelectionPiece>().swap(result.selection);
        return std::move(result);
    };
    SendProgress(onProgress, SurfaceDeterminationStage::Preparing, 0.01);
    VolumeView volume;
    auto reason = BuildVolumeView(source, volume, result.message);
    if (reason != SurfaceFailureReason::None)
        return fail(reason, result.message);
    reason = SetAdditionalInputs(source, inputParams, inputs, volume, result.message);
    if (reason != SurfaceFailureReason::None)
        return fail(reason, result.message);
    result.requiredBytes = 64 * 1024;
    if (inputParams.method == SurfaceDeterminationMethod::RoiMeanIso50
        || (!inputParams.initialIsoValue && !inputParams.materialRange))
        result.requiredBytes = SurfaceHistogramEstimator::GetWorkingBytes();
    SendProgress(onProgress, SurfaceDeterminationStage::ThresholdEstimation, 0.05);
    ResolvedParams params;
    params.roi = inputs.roi;
    params.backgroundSampleRoi = inputs.backgroundSampleRoi;
    params.materialSampleRoi = inputs.materialSampleRoi;
    reason = ResolveParams(volume, inputParams, getCancelled, params, result.message);
    result.requiredBytes = std::max(result.requiredBytes, params.histogramWorkingBytes);
    if (reason != SurfaceFailureReason::None)
        return fail(reason, result.message);
    result.resolvedParams = inputParams;
    if (inputParams.method == SurfaceDeterminationMethod::GlobalAutomatic
        || inputParams.method == SurfaceDeterminationMethod::RoiMeanIso50)
    {
        // 估计必须先读原始灰度；此后种子、梯度和诊断统一读同一饱和节点场。
        volume.scalars.materialRange = std::array<double, 2>{params.isoEstimate->backgroundValue,
                                                            params.isoEstimate->materialValue};
        result.resolvedParams.materialRange = volume.scalars.materialRange;
    }
    // 局部起轮廓的 ROI+搜索距离参与指纹：同一几何但不同邻域不能复用结果。
    result.hasSelection = inputs.roi && inputParams.surfaceRoiMode == SurfaceRoiMode::SelectionOnly;
    result.resolvedParams.targetViews = {};
    auto &resolved = result.resolvedParams;
    resolved.purpose = SurfaceContract::GetPurpose(inputParams);
    resolved.sourceVolume = result.sourceRevision;
    resolved.initialIsoValue = params.initialIsoValue;
    result.initialIsoValue = params.initialIsoValue;
    result.isoEstimate = params.isoEstimate;
    const auto cpuPlan = GetCpuSamplingPlan();
    result.availablePhysicalCores = cpuPlan.physicalCores;
    result.availableLogicalThreads = cpuPlan.logicalThreads;
    result.plannedCpuThreads = cpuPlan.threadLimit;
    result.parameterFingerprint = 1469598103934665603ULL;
    AddFingerprint(result.parameterFingerprint, algorithmRevision);
    for (const unsigned char c : SurfaceRecipeCodec::BuildText(resolved))
        AddFingerprint(result.parameterFingerprint, c);
    AddFingerprint(result.parameterFingerprint, params.roi ? 1U : 0U);
    if (params.roi) {
        AddFingerprint(result.parameterFingerprint, roiSchemaVersion);
        for (const auto byte : params.roi->GetRevision().entityId.bytes)
            AddFingerprint(result.parameterFingerprint, byte);
        AddFingerprint(result.parameterFingerprint, params.roi->GetRevision().generation);
    }
    const auto addSampleFingerprint = [&](const RoiReadSnapshot& sample) {
        // 历史无样本路径不追加任何字节，既有参数指纹保持不变。
        if (!sample) return;
        AddFingerprint(result.parameterFingerprint, roiSchemaVersion);
        for (const auto byte : sample->GetRevision().entityId.bytes)
            AddFingerprint(result.parameterFingerprint, byte);
        AddFingerprint(result.parameterFingerprint, sample->GetRevision().generation);
    };
    addSampleFingerprint(params.backgroundSampleRoi);
    addSampleFingerprint(params.materialSampleRoi);
    const double halo = params.haloModel;
    // 局部起轮廓：扫描 AABB 收紧到 ROI + 搜索距离 + 既有 halo，并把裁剪面
    // 外扩搜索距离。SelectionOnly 完全保持历史整卷零裁剪路径。
    const bool localSurface = params.surfaceRoiMode == SurfaceRoiMode::LocalSurface;
    const double searchDistance = localSurface ? params.searchDistanceModel : 0.0;
    std::vector<RoiPlane> seedClipPlanes;
    std::array<double, 6> seedBounds{};
    if (localSurface) {
        seedClipPlanes = params.localClipPlanes;
        seedBounds = params.roi->GetBounds();
        for (std::size_t axis = 0; axis < 3; ++axis) {
            seedBounds[axis * 2] -= searchDistance;
            seedBounds[axis * 2 + 1] += searchDistance;
        }
    }
    SurfaceSeedGrid grid;
    grid.extent = volume.geometry.extent;
    grid.dimensions = volume.geometry.dimensions;
    grid.origin = volume.geometry.origin;
    grid.indexToModel = volume.geometry.indexToModel;
    grid.modelToIndex = volume.geometry.modelToIndex;
    grid.values = &volume.scalars;
    grid.scalarValues = volume.scalars.values;
    grid.scalarType = volume.scalars.vtkType;
    grid.materialRange = volume.scalars.materialRange ? &*volume.scalars.materialRange : nullptr;
    grid.readScalar = [](const void *view, std::size_t index) {
        return static_cast<const ScalarView *>(view)->GetValue(index);
    };
    grid.validity = volume.validity;
    // 仅 LocalSurface 用膨胀后的 ROI 域；SeedBuilder 缺省仍用 ROI 自身平面/包围盒。
    grid.roiClipPlanes = localSurface ? &seedClipPlanes : nullptr;
    grid.roiBounds = localSurface ? &seedBounds : nullptr;
    constexpr std::size_t pairIndex = 0, pairCount = 1;
    {
        SurfaceInterfaceRecord interfaceRecord;
        interfaceRecord.canonicalId = "gray";
        interfaceRecord.firstPoint = result.points.size();
        interfaceRecord.firstTriangle = result.triangleIndices.size() / 3;
        std::size_t retained = 0;
        if (!AddPagedWorkingBytes(result.points.capacity(), sizeof(SurfacePointRecord), retained) ||
            !AddPagedWorkingBytes(result.triangleIndices.capacity(), sizeof(std::uint32_t), retained) ||
            !AddPagedWorkingBytes(result.triangleValidity.capacity(), sizeof(std::uint8_t), retained) ||
            !AddPagedWorkingBytes(result.objects.capacity(), sizeof(SurfaceObjectRecord), retained))
            return fail(SurfaceFailureReason::BudgetExceeded,
                        "Surface retained interface count overflows.");
        PagedArray<Point3> meshPoints;
        PagedArray<Triangle> meshTriangles;
        SurfaceExecutionStats statistics;
        SendProgress(onProgress, SurfaceDeterminationStage::SeedExtraction,
                     0.1 + 0.8 * pairIndex / pairCount);
        SurfaceSeedAudit seedAudit;
        grid.audit = &seedAudit;
        const auto seedStatus = SurfaceSeedBuilder::BuildMesh(
            grid, params.initialIsoValue, localSurface ? params.roi : RoiReadSnapshot{}, halo,
            inputParams.seedBlockDepth, maxWorkingBytes, getCancelled, meshPoints,
            meshTriangles, statistics, denseEdgesAvailableBytes, flushPolicy);
        result.requiredBytes =
            std::max(result.requiredBytes, statistics.estimatedWorkingBytes + retained);
        result.seedClassificationCacheBytes = std::max(result.seedClassificationCacheBytes,
                                                       seedAudit.classificationCacheBytes);
        result.seedClassifiedNodeCount += seedAudit.classifiedNodeCount;
        result.seedUniformCellCount += seedAudit.uniformCellCount;
        result.seedCacheBudgetFallbackCount += seedAudit.budgetFallbackCount;
        result.seedDenseEdgeActive = seedAudit.denseEdgeActive;
        result.seedDenseEdgeBytes = seedAudit.denseEdgeBytes;
        result.seedRequestedBlockDepth = seedAudit.requestedBlockDepth;
        result.seedEffectiveBlockDepth = seedAudit.effectiveBlockDepth;
        result.execution.scannedCellCount += statistics.scannedCellCount;
        result.execution.skippedCellCount += statistics.skippedCellCount;
        result.execution.blockCount += statistics.blockCount;
        result.execution.processedExtent = statistics.processedExtent;
        result.execution.seedMs += statistics.seedMs;
        if (seedStatus != SurfaceSeedStatus::Succeeded)
        {
            return fail(seedStatus == SurfaceSeedStatus::Cancelled ? SurfaceFailureReason::Cancelled
                        : seedStatus == SurfaceSeedStatus::BudgetExceeded
                            ? SurfaceFailureReason::BudgetExceeded
                        : seedStatus == SurfaceSeedStatus::NoSurface ? SurfaceFailureReason::NoSurface
                                                                     : SurfaceFailureReason::InvalidGeometry,
                        "Surface seed extraction failed (status=" +
                            std::to_string(static_cast<unsigned>(seedStatus)) + ").");
        }
        // 仅在种子成功终态散列，避免取消后对部分点数组输出无状态的 seed 行。
        if (GetSurfaceDiagnosticsEnabled()) {
            GROUP_AFFINITY threadAffinity{};
            GetThreadGroupAffinity(GetCurrentThread(), &threadAffinity);
            std::fprintf(stderr, "POS_DIAG stage=seed count=%zu hash=%016llx\n",
                         meshPoints.size(), (unsigned long long)HashPointArray(meshPoints));
            std::fprintf(stderr, "CPU_DIAG stage=seed plannedThreads=%u affinityMask=%llx group=%u\n",
                         cpuPlan.threadLimit, (unsigned long long)threadAffinity.Mask,
                         (unsigned)threadAffinity.Group);
            std::fflush(stderr);
        }
        if (meshPoints.size() > UINT32_MAX - result.points.size())
            return fail(SurfaceFailureReason::BudgetExceeded, "Surface output exceeds uint32 topology.");
        const auto started = std::chrono::steady_clock::now();
        SendProgress(onProgress, SurfaceDeterminationStage::SubvoxelRefinement,
                     .1 + .8 * (pairIndex + .25) / pairCount);
        auto components =
            BuildComponents(meshPoints, meshTriangles, volume.geometry.voxelVolume, getCancelled,
                availableBytesForComponentOrder,
                // 与现有工作量估算同一口径：组件排序的峰值内存占用剩余工作上限。
                maxWorkingBytes - result.requiredBytes, flushPolicy);
        result.componentsMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
        result.componentOrderPacked=components.usedPackedOrder;
        result.topologyEdgeKeysPacked=components.usedPackedEdgeKeys;
        [[maybe_unused]] const auto meshTriangleLogicalBytes=meshTriangles.size()*sizeof(Triangle);
        PagedArray<Triangle>().swap(meshTriangles);
        const auto selectionStarted=std::chrono::steady_clock::now();
        const auto selected = GetSelectedComponents(components, meshPoints, params, getCancelled,
            result.componentCandidateCount,result.componentSelectionPointVisits,flushPolicy);
        result.componentSelectionMs+=std::chrono::duration<double,std::milli>(
            std::chrono::steady_clock::now()-selectionStarted).count();
        // 数量已确定后一次预留最终产物，避免追加时同时存活的新旧大数组。
        std::size_t outputPoints=result.points.size(),outputTriangles=result.triangleIndices.size()/3;
        std::size_t outputObjects=0,reservedBytes=0,reservationCancellation=0;
        for(const auto index:selected) {
            CheckCancellation(reservationCancellation,getCancelled);
            if(!GetSum(outputPoints,components[index].sourcePointIds.size(),outputPoints)
                ||!GetSum(outputTriangles,components[index].triangles.size(),outputTriangles))
                return fail(SurfaceFailureReason::BudgetExceeded,"Surface output counts overflow.");
        }
        if(outputTriangles>std::numeric_limits<std::size_t>::max()/3)
            return fail(SurfaceFailureReason::BudgetExceeded,"Surface output indices overflow.");
        if(!GetSum(result.objects.size(),selected.size(),outputObjects)
            ||!AddPagedWorkingBytes(outputPoints,sizeof(SurfacePointRecord),reservedBytes)
            ||!AddPagedWorkingBytes(outputTriangles*3,sizeof(std::uint32_t),reservedBytes)
            ||!AddPagedWorkingBytes(outputTriangles,sizeof(std::uint8_t),reservedBytes)
            ||!AddPagedWorkingBytes(outputObjects,sizeof(SurfaceObjectRecord),reservedBytes))
            return fail(SurfaceFailureReason::BudgetExceeded,"Surface output reservation count overflows.");
        if(GetCancelled(getCancelled)) return fail(SurfaceFailureReason::Cancelled,"Surface reservation was cancelled.");
        result.points.reserve(outputPoints);
        result.triangleIndices.reserve(outputTriangles*3);
        result.triangleValidity.reserve(outputTriangles);
        result.objects.reserve(outputObjects);

        const auto objectBase=result.objects.size();
        auto pointOffset=result.points.size(),triangleOffset=result.triangleIndices.size()/3;
        result.points.resize(outputPoints);
        result.triangleIndices.resize(outputTriangles*3);
        result.triangleValidity.resize(outputTriangles);
        result.objects.resize(outputObjects);
        for (std::size_t position=0;position<selected.size();++position) {
            CheckCancellation(reservationCancellation,getCancelled);
            const auto &component=components[selected[position]];
            auto &object=result.objects[objectBase+position];
            object.firstPoint=pointOffset;object.pointCount=component.sourcePointIds.size();
            object.firstTriangle=triangleOffset;object.triangleCount=component.triangles.size();
            pointOffset+=std::size_t(object.pointCount);triangleOffset+=std::size_t(object.triangleCount);
        }
        [[maybe_unused]] const auto largest=std::max_element(selected.begin(),selected.end(),[&](auto a,auto b) {
            return components[a].sourcePointIds.size()<components[b].sourcePointIds.size();
        });
        const auto processComponent=[&](std::size_t position,bool ownsCpuQuota,ComponentTotals &totals) {
            const auto selectedIndex=selected[position];
            const auto objectIndex=static_cast<std::uint32_t>(objectBase+position);
            if (GetCancelled(getCancelled))
                throw SurfaceCancelled{};
            const auto preparationStart=std::chrono::steady_clock::now();
            PagedArray<Point3> points;
            PagedArray<Triangle> triangles;
            GetLocalMesh(components[selectedIndex], meshPoints, points, triangles,
                         !ownsCpuQuota && components.size() == 1, getCancelled);
            SetOutwardWinding(volume, points, triangles);
            unsigned normalizationThreads = 1;
            auto normals = GetVertexNormals(points, triangles, cpuPlan, normalizationThreads, getCancelled,ownsCpuQuota);
            totals.cpuThreads = std::max(totals.cpuThreads, normalizationThreads);
            SurfaceRecordRange records{&result.points,std::size_t(result.objects[objectIndex].firstPoint),points.size()};
            const double cornerCosine = std::cos(params.sharpCornerAngleDeg * 0.5 * 3.141592653589793 / 180);
            SetMaterialTriangleFlags(points,triangles,normals,cornerCosine,records,getCancelled);
            std::atomic<bool> cancelled{false};
            const auto samplingStart=std::chrono::steady_clock::now();
            totals.preparationMs+=std::chrono::duration<double,std::milli>(samplingStart-preparationStart).count();
            {
                SurfaceCudaCompute cuda;
                const auto collectProfile = [&] {
                    if (!result.cudaProfilingRequested || !cuda.GetActive()) return;
                    const auto profile=cuda.GetProfile();
                    if (!profile.requested) return;
                    auto &total=result.cudaProfile;
                    const bool first=!total.requested;
                    total.eventsAvailable=first?profile.eventsAvailable:total.eventsAvailable&&profile.eventsAvailable;
                    total.complete=first?profile.complete:total.complete&&profile.complete;
                    total.requested=1; total.failed=total.failed||profile.failed;
                    total.submittedBatchCount+=profile.submittedBatchCount;
                    total.measuredBatchCount+=profile.measuredBatchCount;
                    total.measuredPointCount+=profile.measuredPointCount;
                    total.slabUploadCount+=profile.slabUploadCount;
                    total.slabUploadBytes+=profile.slabUploadBytes;
                    total.eventSetupMs+=profile.eventSetupMs;
                    total.slabWaitMs+=profile.slabWaitMs;
                    total.slabUploadHostMs+=profile.slabUploadHostMs;
                    total.pointUploadMs+=profile.pointUploadMs;
                    total.kernelMs+=profile.kernelMs;
                    total.sampleDownloadMs+=profile.sampleDownloadMs;
                };
                const auto closeCuda = [&] {
                    if (!cuda.GetActive()) return;
                    collectProfile();
                    const auto started=profileStart();
                    cuda.Reset();
                    profileRecord(result.cudaCloseMs,started);
                };
                const auto sampleCpu = [&](std::size_t begin, std::size_t end) {
                    for (auto i = begin; i < end; ++i) {
                        if (cancelled.load(std::memory_order_acquire)) return;
                        if (((i-begin)&31U)==0 && GetCancelled(getCancelled)) {
                            cancelled.store(true); return;
                        }
                        SetMaterialPoint<true>(volume,params,points[i],normals[i],records[i]);
                        records[i].interfaceIndex=static_cast<std::uint32_t>(pairIndex);
                    }
                };
                bool adaptive=false;
                std::size_t cpuPrefix=0,adaptiveVolumeBytes=0;
                std::optional<SurfaceBackendCalibrationCache::Key> calibrationKey;
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                unsigned adaptiveFault=0;
                char adaptiveFaultSetting[4]{};
                if(GetEnvironmentVariableA("MVVCVTK_SURFACE_COST_TEST_FAULT",adaptiveFaultSetting,sizeof(adaptiveFaultSetting))==1 &&
                    adaptiveFaultSetting[0]>='1' && adaptiveFaultSetting[0]<='4')adaptiveFault=unsigned(adaptiveFaultSetting[0]-'0');
#endif
#ifdef MVVCVTK_SURFACE_CUDA_ENABLED
                if (!ownsCpuQuota && largest != selected.end() && selectedIndex == *largest &&
                    (volume.scalars.vtkType == VTK_FLOAT || volume.scalars.vtkType == VTK_DOUBLE)) {
                    SurfaceCudaVolume input;
                    input.values = volume.scalars.values;
                    input.validity = volume.validity;
                    std::copy(volume.geometry.extent.begin(), volume.geometry.extent.end(), input.extent);
                    std::copy(volume.geometry.dimensions.begin(), volume.geometry.dimensions.end(), input.dimensions);
                    std::copy(volume.geometry.origin.begin(), volume.geometry.origin.end(), input.origin);
                    std::copy(volume.geometry.modelToIndex.begin(), volume.geometry.modelToIndex.end(),
                              input.modelToIndex);
                    input.scalarBytes = volume.scalars.vtkType == VTK_FLOAT ? sizeof(float) : sizeof(double);
                    if (volume.scalars.materialRange) {
                        input.hasMaterialRange = 1;
                        std::copy(volume.scalars.materialRange->begin(), volume.scalars.materialRange->end(),
                                  input.materialRange);
                    }
                    MEMORYSTATUSEX memory{};memory.dwLength=sizeof(memory);
                    const auto hostCredit=GlobalMemoryStatusEx(&memory)?std::min<std::size_t>(
                        (maxWorkingBytes-result.requiredBytes).GetBound(SIZE_MAX),std::min(memory.ullAvailPhys,memory.ullAvailPageFile)):0;
                    if (points.size() >= surfaceCudaBatchCapacity && meshTriangleLogicalBytes > surfaceCudaHostBufferBytes &&
                        !GetCancelled(getCancelled)) {
                        result.cudaStartAttempted = true;
                        result.cudaHostCreditBytes = hostCredit;
                        result.cudaDeviceLimitBytes = maxWorkingBytes.GetBound(MVVCVTK_SURFACE_CUDA_DEVICE_BYTES);
                        result.cudaBatchCapacity = surfaceCudaBatchCapacity;
                        result.cudaSlotCount = surfaceCudaSlotCount;
                        char adaptiveSetting[8]{},backendSetting[16]{};
                        GetEnvironmentVariableA("MVVCVTK_SURFACE_COMPUTE_BACKEND",backendSetting,sizeof(backendSetting));
                        adaptive=MVVCVTK_SURFACE_ADAPTIVE_BACKEND && std::string(backendSetting)!="cpu" &&
                            std::fegetround()==FE_TONEAREST && (_mm_getcsr()&0xffc0U)==0x1f80U &&
                            hostCredit>=MVVCVTK_SURFACE_CUDA_DEVICE_BYTES &&
                            hostCredit>=MVVCVTK_SURFACE_CUDA_HOST_BYTES &&
                            GetProduct(volume.voxelCount,std::size_t(input.scalarBytes)+(volume.validity?1:0),adaptiveVolumeBytes) &&
                            !(GetEnvironmentVariableA("MVVCVTK_SURFACE_ADAPTIVE_BACKEND",adaptiveSetting,sizeof(adaptiveSetting))==1 && adaptiveSetting[0]=='0');
                        if(adaptive){
                            // 使用最终 records 作为输出；前缀规模由实际核心计划和既有批次容量确定。
                            cpuPrefix=std::min(points.size(),std::max(surfaceCudaBatchCapacity,
                                std::min(points.size()/16,std::size_t(cpuPlan.threadLimit)*surfaceCudaBatchCapacity)));
                            const auto probeStart=std::chrono::steady_clock::now();
                            const auto threads=RunPointSampling(cpuPrefix,cpuPlan.threadLimit,getCancelled,sampleCpu);
                            const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-probeStart).count();
                            result.adaptiveCpuPrefixMs+=elapsed;result.adaptiveCpuPrefixPoints+=cpuPrefix;
                            if(result.cudaProfilingRequested)totals.cpuSamplingMs+=elapsed;
                            totals.cpuThreads=std::max(totals.cpuThreads,threads);
                            result.adaptiveCpuPrefixThreads=threads;
                            if(cancelled.load())throw SurfaceCancelled{};
                            char cacheSetting[8]{};
                            bool cacheAllowed=!(GetEnvironmentVariableA("MVVCVTK_SURFACE_COST_CACHE",cacheSetting,sizeof(cacheSetting))==1 && cacheSetting[0]=='0');
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                            for(const auto name:{"MVVCVTK_SURFACE_CUDA_TEST_FAULT","MVVCVTK_SURFACE_FINALIZER_TEST_FAULT","MVVCVTK_SURFACE_COST_TEST_FAULT"}){
                                char fault[8]{};
                                if(GetEnvironmentVariableA(name,fault,sizeof(fault))==1 && fault[0]!='0')cacheAllowed=false;
                            }
#endif
                            const auto deployment=cacheAllowed?SurfaceCudaCompute::GetBackendStamp():0;
                            if(deployment){
                                SurfaceBackendCalibrationCache::Key key{};
                                std::memcpy(&key[0],result.sourceRevision.entityId.bytes.data(),8);
                                std::memcpy(&key[1],result.sourceRevision.entityId.bytes.data()+8,8);
                                key[2]=result.sourceRevision.generation;key[3]=result.parameterFingerprint;
                                key[4]=1469598103934665603ULL;
                                AddFingerprint(key[4],std::uint64_t(volume.scalars.vtkType));
                                AddFingerprint(key[4],volume.validity?1:0);AddFingerprint(key[4],volume.voxelCount);
                                for(const auto value:volume.geometry.extent)AddFingerprint(key[4],std::uint64_t(value));
                                for(const auto value:volume.geometry.origin){std::uint64_t bits=0;std::memcpy(&bits,&value,8);AddFingerprint(key[4],bits);}
                                for(const auto value:volume.geometry.spacing){std::uint64_t bits=0;std::memcpy(&bits,&value,8);AddFingerprint(key[4],bits);}
                                for(const auto value:volume.geometry.direction){std::uint64_t bits=0;std::memcpy(&bits,&value,8);AddFingerprint(key[4],bits);}
                                for(const auto value:volume.geometry.modelToIndex){std::uint64_t bits=0;std::memcpy(&bits,&value,8);AddFingerprint(key[4],bits);}
                                GROUP_AFFINITY affinity{};DWORD_PTR processMask=0,systemMask=0;
                                if(GetThreadGroupAffinity(GetCurrentThread(),&affinity)){
                                    AddFingerprint(key[4],affinity.Mask);AddFingerprint(key[4],affinity.Group);
                                }
                                if(GetProcessAffinityMask(GetCurrentProcess(),&processMask,&systemMask))AddFingerprint(key[4],processMask);
                                key[5]=deployment;key[6]=points.size();key[7]=maxWorkingBytes.GetBound(SIZE_MAX);
                                key[8]=std::uint64_t(cpuPlan.threadLimit)|(std::uint64_t(threads)<<16)|
                                    (std::uint64_t(cpuPlan.physicalCores)<<32)|(std::uint64_t(cpuPlan.logicalThreads)<<48);
                                char finalize[8]{},reuse[8]{};
                                const bool finalizeOn=MVVCVTK_SURFACE_GPU_FINALIZE_PARALLEL &&
                                    !(GetEnvironmentVariableA("MVVCVTK_SURFACE_GPU_FINALIZE_PARALLEL",finalize,sizeof(finalize))==1 && finalize[0]=='0');
                                const bool reuseOn=!(GetEnvironmentVariableA("MVVCVTK_SURFACE_GPU_SLAB_REUSE",reuse,sizeof(reuse))==1 && reuse[0]=='0');
                                key[9]=std::uint64_t(finalizeOn)|(std::uint64_t(reuseOn)<<1)|(std::uint64_t(result.cudaProfilingRequested)<<2);
                                calibrationKey=key;result.adaptiveCalibrationBytes=sizeof(SurfaceBackendCalibrationCache);
                                const auto prior=SurfaceBackendCalibrationCache::Get().Take(key,std::chrono::steady_clock::now());
                                if(prior){
                                    const auto admission=GetSurfaceBackendAdmission(*prior,cpuPrefix,elapsed,points.size()-cpuPrefix,adaptiveVolumeBytes);
                                    result.adaptiveCalibrationHit=true;
                                    if(admission.hasEstimate && !admission.keepGpu){
                                        result.adaptiveSkippedStartup=true;result.adaptiveEstimateAvailable=true;
                                        result.adaptiveCpuEstimateMs=admission.cpuTotalMs;result.adaptiveGpuEstimateMs=admission.gpuTotalMs;
                                    }
                                }
                            }
                        }
                        const auto adaptiveStart=std::chrono::steady_clock::now();
                        const auto started=profileStart();
                        bool startAllowed=true;
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                        if(adaptive && adaptiveFault==3){
                            std::fprintf(stderr,"Surface cost startup refusal fault entered.\n");startAllowed=false;
                        }
#endif
                        const bool active=cpuPrefix<points.size() && !result.adaptiveSkippedStartup && startAllowed && cuda.Start(input,hostCredit,
                            maxWorkingBytes.GetBound(MVVCVTK_SURFACE_CUDA_DEVICE_BYTES));
                        result.cudaStartActive = active;
                        profileRecord(result.cudaStartMs,started);
                        if(adaptive)result.adaptiveStartupMs+=std::chrono::duration<double,std::milli>(
                            std::chrono::steady_clock::now()-adaptiveStart).count();
                        if (active) {
                            result.cudaDeviceBytes = cuda.GetDeviceBytes();
                            result.cudaHostBufferBytes = cuda.GetHostBytes()+surfaceCudaHostBufferBytes;
                            result.requiredBytes+=result.cudaHostBufferBytes;
                        }
                    }
                }
#endif
                if (cuda.GetActive()) {
                    const auto pipelineStart=profileStart();
                    const auto adaptiveGpuStarted=std::chrono::steady_clock::now();
                    bool deciding=adaptive;
                    unsigned pilotSubmitted=0;
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                    char faultSetting[4]{};
                    const unsigned finalizerFault=GetEnvironmentVariableA("MVVCVTK_SURFACE_FINALIZER_TEST_FAULT",
                        faultSetting,sizeof(faultSetting))==1 && faultSetting[0]>='1' && faultSetting[0]<='3'
                        ?unsigned(faultSetting[0]-'0'):0;
                    const auto cudaOwner=std::this_thread::get_id();
#endif
                    struct PendingBatch final { std::size_t begin=0; SurfaceCudaTicket ticket; };
                    std::array<PendingBatch,surfaceCudaSlotCount> pending;
                    unsigned head=0, queued=0;
                    std::size_t cursor=cpuPrefix;
                    bool healthy=true;
                    const auto finalize=[&](std::size_t begin,std::size_t count,const SurfaceCudaSample *samples) {
                        SurfaceGpuFinalizedBatch finalized;
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                        if(begin==cpuPrefix && std::this_thread::get_id()!=cudaOwner && finalizerFault>=2) {
                            std::fprintf(stderr,"Surface finalizer worker fault %u entered.\n",finalizerFault);
                            if(finalizerFault==2){cancelled.store(true);return finalized;}
                            throw std::runtime_error("Surface finalizer worker failure probe.");
                        }
#endif
                        const auto started=profileStart();
                        for (std::size_t i=0;i<count;++i) {
                            if (cancelled.load(std::memory_order_acquire)) break;
                            if ((i&31U)==0 && GetCancelled(getCancelled)) {cancelled.store(true);break;}
                            const auto *accepted=samples && samples[i].support==1 && samples[i].gradientValid
                                ?samples+i:nullptr;
                            const auto id=begin+i;
                            SetMaterialPoint<true>(volume,params,points[id],normals[id],records[id],nullptr,accepted);
                            records[id].interfaceIndex=static_cast<std::uint32_t>(pairIndex);
                            if (accepted) ++finalized.accepted;
                        }
                        profileRecord(finalized.cpuMs,started);
                        return finalized;
                    };
                    using Finalizer=SurfaceGpuFinalizer<decltype(finalize)>;
                    std::optional<CpuSamplingLease> finalizerLease;
                    std::unique_ptr<Finalizer> finalizer;
                    char setting[8]{};
                    const bool allowFinalizers=MVVCVTK_SURFACE_GPU_FINALIZE_PARALLEL && cpuPlan.threadLimit>1 &&
                        !(GetEnvironmentVariableA("MVVCVTK_SURFACE_GPU_FINALIZE_PARALLEL",setting,sizeof(setting))==1 && setting[0]=='0');
                    const auto stack=allowFinalizers?GetComponentWorkerStackReserve():std::optional<std::size_t>{};
                    auto requested=stack?std::min(cpuPlan.threadLimit-1,surfaceCudaSlotCount):0U;
                    std::size_t perWorker=0,workspace=0;
                    if (requested && GetSum(*stack,64*1024,perWorker)) {
                        const auto remaining=maxWorkingBytes-result.requiredBytes;
                        const auto available=remaining.GetBound(SIZE_MAX-result.requiredBytes);
                        if (available>=Finalizer::sampleBytes) requested=unsigned(std::min<std::size_t>(requested,
                            (available-Finalizer::sampleBytes)/perWorker));
                        else requested=0;
                    } else requested=0;
                    // 未创建 worker 时 owner 仍执行索引转换和材料回填，也必须占用一个共享槽。
                    finalizerLease.emplace(requested+1,cpuPlan.threadLimit,getCancelled);
                    if (requested) {
                        try {
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                            if(finalizerFault==1){
                                std::fprintf(stderr,"Surface finalizer allocation fault entered.\n");
                                throw std::bad_alloc{};
                            }
#endif
                            // 配额包括 CUDA owner；两个可重用样本槽决定最多同时存在两个后处理任务。
                            if (finalizerLease->GetThreadCount()>1) {
                                finalizer=std::make_unique<Finalizer>(finalizerLease->GetThreadCount()-1,finalize);
                                const auto workers=finalizer->GetThreadCount();
                                if (workers) {
                                    workspace=Finalizer::sampleBytes+workers*perWorker;
                                    result.cudaFinalizeThreads=workers+1;
                                    result.cudaFinalizeWorkspaceBound=std::max(result.cudaFinalizeWorkspaceBound,workspace);
                                    result.requiredBytes+=workspace;
                                    totals.cpuThreads=std::max(totals.cpuThreads,workers+1);
                                } else finalizer.reset();
                            }
                        } catch (const std::bad_alloc &) { finalizer.reset(); }
                    }
                    const auto mergeFinalized=[&](const SurfaceGpuFinalizedBatch &batch) {
                        result.cudaPointCount+=batch.accepted;
                        // 并行时为 worker 累计 CPU 时间，不能当作独占 wall 时间相加。
                        result.cudaFinalizeMs+=batch.cpuMs;
                    };
                    const auto finishFinalizers=[&] {
                        if (finalizer) {
                            for (unsigned slot=0;slot<surfaceCudaSlotCount;++slot) mergeFinalized(finalizer->Finish(slot));
                            finalizer.reset();
                        }
                        finalizerLease.reset();
                    };
                    while (cursor<points.size() || queued) {
                        if (GetCancelled(getCancelled)) {cancelled.store(true);break;}
                        // 两批可同时入队；CPU 回填前一批时 GPU 继续处理后一批。
                        while (healthy && cursor<points.size() && queued<surfaceCudaSlotCount &&
                               (!deciding || pilotSubmitted<surfaceCudaSlotCount)) {
                            const auto slot=(head+queued)%surfaceCudaSlotCount;
                            const auto indexStart=profileStart();
                            auto *indices=cuda.Prepare(slot);
                            if (!indices) {profileRecord(result.cudaIndexMs,indexStart);healthy=false;break;}
                            const auto count=std::min(surfaceCudaBatchCapacity,points.size()-cursor);
                            result.cudaBatchMaxPoints=std::max(result.cudaBatchMaxPoints,std::size_t(count));
                            for (std::size_t i=0;i<count;++i) {
                                const auto index=GetContinuousIndex(volume.geometry,points[cursor+i]);
                                std::copy(index.begin(),index.end(),indices+i*3);
                            }
                            profileRecord(result.cudaIndexMs,indexStart);
                            auto &batch=pending[slot];batch.begin=cursor;
                            const auto submitStart=profileStart();
                            const bool submitted=cuda.Submit(slot,count,batch.ticket);
                            profileRecord(result.cudaSubmitMs,submitStart);
                            if (!submitted) {healthy=false;break;}
                            cursor+=batch.ticket.count; ++queued; ++result.cudaBatchCount;
                            if(deciding)++pilotSubmitted;
                        }
                        if (queued) {
                            const auto &batch=pending[head];
                            const auto collectStart=profileStart();
                            const auto *samples=cuda.Collect(batch.ticket);
                            profileRecord(result.cudaCollectMs,collectStart);
                            if (!samples) healthy=false;
                            if (finalizer) {
                                mergeFinalized(finalizer->Finish(head));
                                finalizer->Submit(head,batch.begin,batch.ticket.count,samples);
                            } else mergeFinalized(finalize(batch.begin,batch.ticket.count,samples));
                            head=(head+1)%surfaceCudaSlotCount; --queued;
                            if (cancelled.load()) break;
                            if(deciding && !queued && healthy){
                                // 探测仅提交现有两个槽；先收完并排空回填，计时包含全部回传与CPU处理。
                                if(finalizer)for(unsigned slot=0;slot<surfaceCudaSlotCount;++slot)
                                    mergeFinalized(finalizer->Finish(slot));
                                const auto elapsed=std::chrono::duration<double,std::milli>(
                                    std::chrono::steady_clock::now()-adaptiveGpuStarted).count();
                                auto traffic=cuda.GetProfile();
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                                if(adaptiveFault==4){
                                    std::fprintf(stderr,"Surface cost missing traffic fault entered.\n");
                                    traffic={};
                                }
#endif
                                const SurfaceBackendProbe probe{cpuPrefix,cursor-cpuPrefix,points.size()-cursor,
                                    adaptiveVolumeBytes,traffic.slabUploadBytes,result.adaptiveCpuPrefixMs,
                                    elapsed,traffic.slabUploadHostMs,result.adaptiveStartupMs};
                                const auto choice=GetSurfaceBackendChoice(probe);
                                if(calibrationKey){
                                    const auto calibration=GetSurfaceBackendCalibration(probe);
                                    if(calibration)completedCalibration=std::make_pair(*calibrationKey,*calibration);
                                }
                                result.adaptiveGpuPilotPoints+=cursor-cpuPrefix;result.adaptiveGpuPilotMs+=elapsed;
                                result.adaptiveEstimateAvailable=choice.hasEstimate;
                                result.adaptiveCpuEstimateMs=choice.cpuTotalMs;result.adaptiveGpuEstimateMs=choice.gpuTotalMs;
                                bool keep=choice.keepGpu;
#ifdef MVVCVTK_SURFACE_CUDA_TESTING
                                if(adaptiveFault==1 || adaptiveFault==2){
                                    std::fprintf(stderr,"Surface cost decision fault %u entered.\n",adaptiveFault);
                                    keep=adaptiveFault==2 && choice.hasEstimate;
                                }
#endif
                                result.adaptiveKeptGpu=keep;
                                deciding=false;
                                if(!keep)healthy=false;
                            }
                        } else if (!healthy) {
                            // 已提交批次收集完再关闭；未提交的连续余段保持原 CPU 计算。
                            finishFinalizers(); // 先释放共享配额，再申请 CPU 余段的点级配额。
                            closeCuda();
                            const auto cpuStarted=profileStart();
                            const auto threads=RunPointSampling(points.size()-cursor,cpuPlan.threadLimit,getCancelled,
                                [&](std::size_t begin,std::size_t end){sampleCpu(cursor+begin,cursor+end);});
                            profileRecord(totals.cpuSamplingMs,cpuStarted);
                            totals.cpuThreads=std::max(totals.cpuThreads,threads);
                            cursor=points.size();
                        }
                    }
                    finishFinalizers();
                    profileRecord(result.cudaPipelineMs,pipelineStart);
                } else {
                    const auto cpuStarted=profileStart();
                    unsigned threads=1;
                    if (ownsCpuQuota) sampleCpu(0,points.size());
                    else if(cpuPrefix<points.size())threads=RunPointSampling(points.size()-cpuPrefix,cpuPlan.threadLimit,getCancelled,
                        [&](std::size_t begin,std::size_t end){sampleCpu(cpuPrefix+begin,cpuPrefix+end);});
                    profileRecord(totals.cpuSamplingMs,cpuStarted);
                    totals.cpuThreads=std::max(totals.cpuThreads,threads);
                }
                closeCuda();
            } // 设备/回传工作区在拓扑分配前释放。
            if (cancelled.load())
                throw SurfaceCancelled{};
            const auto outputStart=std::chrono::steady_clock::now();
            totals.samplingMs+=std::chrono::duration<double,std::milli>(outputStart-samplingStart).count();
            if(!ownsCpuQuota && largest!=selected.end() && selectedIndex==*largest){
                result.largestPointSamplingMs+=std::chrono::duration<double,std::milli>(outputStart-samplingStart).count();
                result.largestPointCount+=points.size();result.largestTriangleCount+=triangles.size();
            }
            if (!ownsCpuQuota) SendProgress(onProgress, SurfaceDeterminationStage::TopologyValidation,
                                           .1 + .8 * (pairIndex + .85) / pairCount);
            WriteObjectResult(volume,params,objectIndex,points,triangles,records,normals,
                              components[selectedIndex].topology,result,totals,getCancelled);
            totals.outputMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-outputStart).count();
            result.objects[objectIndex].interfaceIndex=static_cast<std::uint32_t>(pairIndex);
        };

        const auto serialWorkingBound=result.requiredBytes;
        char componentSetting[8]{};
        const bool enableComponents=MVVCVTK_SURFACE_COMPONENT_PARALLEL && cpuPlan.threadLimit>1 &&
            !(GetEnvironmentVariableA("MVVCVTK_SURFACE_COMPONENT_PARALLEL",componentSetting,sizeof(componentSetting))==1 &&
              componentSetting[0]=='0');
        const auto stackReserve=enableComponents?GetComponentWorkerStackReserve():std::optional<std::size_t>{};
        const auto eligible=[&](std::size_t position) {
            return components[selected[position]].sourcePointIds.size()<=8192 &&
                (largest==selected.end() || selected[position]!=*largest);
        };
        for (std::size_t position=0;position<selected.size();) {
            auto end=position;
            std::size_t pointWork=0,maxPoints=0;
            if (enableComponents && stackReserve) while (end<selected.size() && eligible(end)) {
                CheckCancellation(reservationCancellation,getCancelled);
                const auto count=components[selected[end]].sourcePointIds.size();
                pointWork+=count;maxPoints=std::max(maxPoints,count);++end;
            }
            auto requested=unsigned(std::min<std::size_t>(cpuPlan.threadLimit,pointWork/8192));
            std::size_t perWorker=0;
            if (requested>=2) {
                // 工作区为一件组件的 points+normals、宿主默认栈及有界线程/分配 bookkeeping。
                const bool valid=GetSum(*stackReserve,64*1024,perWorker) &&
                    AddWorkingBytes(maxPoints,2*sizeof(Point3),perWorker);
                if (valid && perWorker<=SIZE_MAX/requested) requested=unsigned(
                    (maxWorkingBytes-serialWorkingBound).GetBound(std::min(
                        std::size_t(requested)*perWorker,SIZE_MAX-serialWorkingBound))/perWorker);
                else requested=0;
                if (requested<2) ++result.componentBudgetFallbackCount;
            }
            if (requested>=2) {
                CpuSamplingLease lease(requested,cpuPlan.threadLimit,getCancelled);
                const auto count=lease.GetThreadCount();
                if (count>=2) {
                    constexpr auto capacity=sizeof(KAFFINITY)*CHAR_BIT/2;
                    std::array<ComponentTotals,capacity> workerTotals{};
                    SendProgress(onProgress,SurfaceDeterminationStage::TopologyValidation,
                                 .1+.8*(pairIndex+.85)/pairCount);
                    const auto poolStarted=std::chrono::steady_clock::now();
                    const auto actual=RunComponentJobs(position,end,count,getCancelled,
                        [&](std::size_t item,unsigned worker){processComponent(item,true,workerTotals[worker]);});
                    result.componentParallelMs+=std::chrono::duration<double,std::milli>(
                        std::chrono::steady_clock::now()-poolStarted).count();
                    result.componentCpuThreads=std::max(result.componentCpuThreads,actual);
                    result.cpuThreadCount=std::max(result.cpuThreadCount,actual);
                    result.componentCpuPointCount+=pointWork;
                    const auto workspace=std::size_t(count)*perWorker;
                    result.componentWorkspaceBound=std::max(result.componentWorkspaceBound,workspace);
                    result.requiredBytes=std::max(result.requiredBytes,serialWorkingBound+workspace);
                    for (unsigned worker=0;worker<actual;++worker) MergeComponentTotals(result,workerTotals[worker]);
                    position=end;
                    continue;
                }
                // lease 只有一个可用槽时先结束租约，再走保留的点级调度。
            }
            // 不够分摊调度或预算不足时一次处理已扫描整段，避免重扫后缀形成平方复杂度。
            const auto serialEnd=end>position?end:position+1;
            ComponentTotals totals;
            while (position<serialEnd) processComponent(position++,false,totals);
            MergeComponentTotals(result,totals);
        }
        result.execution.refinementMs +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        interfaceRecord.pointCount = result.points.size() - interfaceRecord.firstPoint;
        interfaceRecord.triangleCount = result.triangleIndices.size() / 3 - interfaceRecord.firstTriangle;
        result.interfaces.push_back(std::move(interfaceRecord));
    }
    if (GetCancelled(getCancelled))
        return fail(SurfaceFailureReason::Cancelled, "Surface validation was cancelled.");
    if (result.points.empty() || result.triangleIndices.empty())
        return fail(SurfaceFailureReason::NoSurface, "Surface output is empty.");
    if (inputs.roi && params.surfaceRoiMode == SurfaceRoiMode::SelectionOnly) {
        // 在完整正式表面上选片，保留父三角形及重心来源，不生成封口或移动新点。
        for (std::size_t i=0;i<result.triangleIndices.size();i+=3) {
            if (GetCancelled(getCancelled)) return fail(SurfaceFailureReason::Cancelled,"ROI surface selection cancelled.");
            const std::array<Point3,3> triangle{result.points[result.triangleIndices[i]].positionModel,
                result.points[result.triangleIndices[i+1]].positionModel,result.points[result.triangleIndices[i+2]].positionModel};
            const auto a=Subtract(triangle[1],triangle[0]),b=Subtract(triangle[2],triangle[0]);
            const double aa=Dot(a,a),bb=Dot(b,b),ab=Dot(a,b),denominator=aa*bb-ab*ab;
            if (!(denominator>0)) continue;
            const auto selected=inputs.roi->GetTriangleChunks(triangle,1024,[&](const auto& pieces){
                for(const auto& piece:pieces){
                SurfaceSelectionPiece record;record.parentTriangle=i/3;record.points=piece;
                for (int p=0;p<3;++p) {const auto q=Subtract(piece[p],triangle[0]);const double aq=Dot(a,q),bq=Dot(b,q);
                    const double v=(bb*aq-ab*bq)/denominator,w=(aa*bq-ab*aq)/denominator;record.barycentric[p]={1-v-w,v,w};}
                const auto u=Subtract(piece[1],piece[0]),v=Subtract(piece[2],piece[0]);
                result.selectedAreaMM2+=0.5*std::hypot(u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]);
                result.selection.push_back(std::move(record));

                }return !GetCancelled(getCancelled);
            },0,getCancelled);
            if(selected.error!=RoiError::None)return fail(selected.error==RoiError::Cancelled?SurfaceFailureReason::Cancelled:selected.error==RoiError::TooLarge?SurfaceFailureReason::BudgetExceeded:SurfaceFailureReason::UnsupportedRoi,"ROI triangle selection failed.");
            result.selectionToleranceMM=std::max(result.selectionToleranceMM,selected.boundaryTolerance);
        }
    }
    result.execution.estimatedWorkingBytes = result.requiredBytes;
    result.execution.retainedBytes=result.points.GetResidentBytes()+result.triangleIndices.GetResidentBytes()
        +result.triangleValidity.GetResidentBytes()+result.objects.GetResidentBytes()+result.selection.GetResidentBytes();
    result.points.ReleasePages(flushPolicy);result.triangleIndices.ReleasePages(flushPolicy);result.triangleValidity.ReleasePages(flushPolicy);result.objects.ReleasePages(flushPolicy);result.selection.ReleasePages(flushPolicy);
    result.status = SurfaceResultStatus::Succeeded;
    result.failureReason = SurfaceFailureReason::None;
    result.message = "Surface determination succeeded: points=" + std::to_string(result.points.size()) +
                     ", accepted=" + std::to_string(result.acceptedPointCount) + ".";
    SendProgress(onProgress, SurfaceDeterminationStage::TopologyValidation, 1);
    if(completedCalibration)SurfaceBackendCalibrationCache::Get().Store(completedCalibration->first,
        completedCalibration->second,std::chrono::steady_clock::now());
    return result;
}

SurfaceAlgorithmResult SelectParentSurface(const VtkImageGridSnapshot& source,const SurfaceDeterminationStartParams& params,WorkLimit maxWorkingBytes,const SurfaceCancelCheck& getCancelled,const SurfaceAlgorithmInputs& inputs)
{
    SurfaceAlgorithmResult result;
    const auto fail=[&](SurfaceFailureReason reason,const std::string& message){result.failureReason=reason;result.status=reason==SurfaceFailureReason::Cancelled?SurfaceResultStatus::Cancelled:SurfaceResultStatus::Failed;result.message=message;return std::move(result);};
    const auto& parent=*inputs.parent;
    if(!source || !source->data || parent.sourceRevision!=source->data->self || !parent.points || !parent.triangleIndices || !parent.objects || !parent.triangleValidity
        || !params.parentGeneration || parent.dataRevision!=*params.parentGeneration || parent.algorithmRevision!=surfaceAlgorithmRevision
        || parent.requestedParams.backgroundSampleRoi!=params.backgroundSampleRoi
        || parent.requestedParams.materialSampleRoi!=params.materialSampleRoi)
        return fail(SurfaceFailureReason::InvalidGeometry,"Parent surface does not match the source/revision.");
    if(GetCancelled(getCancelled))return fail(SurfaceFailureReason::Cancelled,"Surface selection cancelled.");
    const auto inputError=SurfaceDeterminationAlgorithm::GetInputFailure(source,params,inputs);
    if(inputError!=SurfaceFailureReason::None)return fail(inputError,"Surface selection inputs are invalid.");
    std::size_t bytes=0;
    if(!AddPagedWorkingBytes(parent.points->size(),sizeof(SurfacePointRecord),bytes) || !AddPagedWorkingBytes(parent.triangleIndices->size(),sizeof(std::uint32_t),bytes)
        || !AddPagedWorkingBytes(parent.triangleValidity->size(),sizeof(std::uint8_t),bytes) || !AddPagedWorkingBytes(parent.objects->size(),sizeof(SurfaceObjectRecord),bytes))
        return fail(SurfaceFailureReason::BudgetExceeded,"Parent surface selection count overflows.");
    result.sourceRevision=parent.sourceRevision;result.algorithmRevision=parent.algorithmRevision;result.method=parent.method;result.isoEstimate=parent.isoEstimate;
    result.resolvedParams=parent.resolvedParams;result.resolvedParams.analysisRoi=params.analysisRoi;result.resolvedParams.parentGeneration=params.parentGeneration;
    result.resolvedParams.surfaceRoiMode=params.surfaceRoiMode;
    result.resolvedParams.searchDistanceMm=params.searchDistanceMm;
    result.resolvedParams.backgroundSampleRoi=params.backgroundSampleRoi;
    result.resolvedParams.materialSampleRoi=params.materialSampleRoi;
    result.hasSelection = inputs.roi && params.surfaceRoiMode == SurfaceRoiMode::SelectionOnly;
    result.points=MeshPayloadBuilder::ShareFrozen(*parent.points,getCancelled);result.triangleIndices=MeshPayloadBuilder::ShareFrozen(*parent.triangleIndices,getCancelled);result.objects=MeshPayloadBuilder::ShareFrozen(*parent.objects,getCancelled);result.triangleValidity=MeshPayloadBuilder::ShareFrozen(*parent.triangleValidity,getCancelled);
    if(parent.interfaces)result.interfaces=*parent.interfaces;
    result.parameterFingerprint=parent.parameterFingerprint;
    for(auto byte:parent.dataRevision.entityId.bytes){result.parameterFingerprint^=byte;result.parameterFingerprint*=1099511628211ULL;}
    if(inputs.roi){for(auto byte:inputs.roi->GetRevision().entityId.bytes){result.parameterFingerprint^=byte;result.parameterFingerprint*=1099511628211ULL;}result.parameterFingerprint^=inputs.roi->GetRevision().generation;}
    const auto& points=result.points;const auto& triangles=result.triangleIndices;
    std::size_t checked=0;
    for(const auto& point:points){CheckCancellation(checked,getCancelled);if(SurfaceContract::GetPointValid(point,parent.method))++result.acceptedPointCount;else ++result.rejectedPointCount;if(GetSurfaceFlag(point.flags,SurfacePointFlags::LowContrast))++result.lowContrastPointCount;}
    if (inputs.roi && params.surfaceRoiMode == SurfaceRoiMode::SelectionOnly) {
        // 在完整正式表面上选片，保留父三角形及重心来源，不生成封口或移动新点。
        for (std::size_t i=0;i<triangles.size();i+=3) {
            if (GetCancelled(getCancelled)) return fail(SurfaceFailureReason::Cancelled,"ROI surface selection cancelled.");
            const std::array<Point3,3> triangle{points[triangles[i]].positionModel,
                points[triangles[i+1]].positionModel,points[triangles[i+2]].positionModel};
            const auto a=Subtract(triangle[1],triangle[0]),b=Subtract(triangle[2],triangle[0]);
            const double aa=Dot(a,a),bb=Dot(b,b),ab=Dot(a,b),denominator=aa*bb-ab*ab;
            if (!(denominator>0)) continue;
            const auto selected=inputs.roi->GetTriangleChunks(triangle,1024,[&](const auto& pieces){
                for(const auto& piece:pieces){
                SurfaceSelectionPiece record;record.parentTriangle=i/3;record.points=piece;
                for (int p=0;p<3;++p) {const auto q=Subtract(piece[p],triangle[0]);const double aq=Dot(a,q),bq=Dot(b,q);
                    const double v=(bb*aq-ab*bq)/denominator,w=(aa*bq-ab*aq)/denominator;record.barycentric[p]={1-v-w,v,w};}
                const auto u=Subtract(piece[1],piece[0]),v=Subtract(piece[2],piece[0]);
                result.selectedAreaMM2+=0.5*std::hypot(u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]);
                result.selection.push_back(std::move(record));

                }return !GetCancelled(getCancelled);
            },0,getCancelled);
            if(selected.error!=RoiError::None)return fail(selected.error==RoiError::Cancelled?SurfaceFailureReason::Cancelled:selected.error==RoiError::TooLarge?SurfaceFailureReason::BudgetExceeded:SurfaceFailureReason::UnsupportedRoi,"ROI triangle selection failed.");
            result.selectionToleranceMM=std::max(result.selectionToleranceMM,selected.boundaryTolerance);
        }
    }
    if(!AddPagedWorkingBytes(result.selection.size(),sizeof(SurfaceSelectionPiece),bytes))return fail(SurfaceFailureReason::BudgetExceeded,"Surface selected fragment size overflows.");
    result.requiredBytes=bytes;result.execution.estimatedWorkingBytes=bytes;result.execution.retainedBytes=bytes;
    result.status=SurfaceResultStatus::Succeeded;result.failureReason=SurfaceFailureReason::None;result.message="Selected the immutable parent surface without measurement.";return result;
}

} // namespace

SurfaceAlgorithmResult SurfaceDeterminationAlgorithm::BuildSurface(
    const VtkImageGridSnapshot &source, const SurfaceDeterminationStartParams &params,
    const WorkLimit maxWorkingBytes, const SurfaceCancelCheck &getCancelled,
    const SurfaceProgressCallback &onProgress, const SurfaceAlgorithmInputs &inputs,
    const std::uint64_t availableBytesForComponentOrder,
    const std::uint64_t denseEdgesAvailableBytes,
    const MeshStorage::FlushPolicy flushPolicy)
{
    try {
        if(inputs.parent)return SelectParentSurface(source,params,maxWorkingBytes,getCancelled,inputs);
        return BuildSurfaceImpl(source, params, maxWorkingBytes, getCancelled, onProgress, inputs,
            availableBytesForComponentOrder, denseEdgesAvailableBytes, flushPolicy);
    }
    catch (const SurfaceCancelled &)
    {
        SurfaceAlgorithmResult result;
        result.sourceRevision = source && source->data ? source->data->self : DataRevisionRef{};
        result.status = SurfaceResultStatus::Cancelled;
        result.failureReason = SurfaceFailureReason::Cancelled;
        result.message = "Surface topology operation was cancelled.";
        return result;
    }
    catch (const std::bad_alloc&) {
        SurfaceAlgorithmResult result;
        result.sourceRevision = source && source->data ? source->data->self : DataRevisionRef{};
        result.method = params.method;
        result.failureReason = SurfaceFailureReason::BudgetExceeded;
        result.message = "Surface storage allocation failed.";
        return result;
    }
    catch (...) {
        SurfaceAlgorithmResult result;
        result.sourceRevision = source && source->data ? source->data->self : DataRevisionRef{};
        result.method = params.method;
        result.failureReason = SurfaceFailureReason::InternalError;
        result.message = "Surface determination raised an internal error.";
        return result;
    }
}

SurfacePointDiagnostic SurfaceDeterminationAlgorithm::GetPointDiagnostic(
    const VtkImageGridSnapshot &source, const SurfaceDeterminationStartParams &resolved,
    const SurfacePointRecord &point, const SurfaceAlgorithmInputs &inputs)
{
    SurfacePointDiagnostic diagnostic;
    try
    {
        VolumeView volume;
        if (BuildVolumeView(source, volume, diagnostic.message) != SurfaceFailureReason::None)
            return diagnostic;
        if (SetAdditionalInputs(source, resolved, inputs, volume, diagnostic.message) !=
            SurfaceFailureReason::None)
            return diagnostic;
        if (!resolved.initialIsoValue)
        {
            diagnostic.message = "Diagnostic replay requires a resolved recipe.";
            return diagnostic;
        }
        ResolvedParams params;
        params.roi = inputs.roi;
        params.backgroundSampleRoi = inputs.backgroundSampleRoi;
        params.materialSampleRoi = inputs.materialSampleRoi;
        if (ResolveParams(volume, resolved, {}, params, diagnostic.message) != SurfaceFailureReason::None)
            return diagnostic;
        if (resolved.method == SurfaceDeterminationMethod::GlobalAutomatic
            || resolved.method == SurfaceDeterminationMethod::RoiMeanIso50)
            volume.scalars.materialRange = std::array<double, 2>{params.isoEstimate->backgroundValue,
                                                                params.isoEstimate->materialValue};
        SurfacePointRecord replay;
        const Point3 normal{point.seedNormalModel[0], point.seedNormalModel[1], point.seedNormalModel[2]};
        SetMaterialPoint(volume, params, point.seedPositionModel, normal, replay, &diagnostic);
        // 拓扑/覆盖区边界是网格级判定；保留发布记录，使调用方能区分节点定位与最终质量。
        diagnostic.point = point;
        diagnostic.message = "Point replay uses the frozen source, resolved recipe and original seed; "
                             "point includes final mesh quality flags.";
    }
    catch (const std::bad_alloc &)
    {
        diagnostic = {};
        diagnostic.message = "Diagnostic workspace allocation failed.";
    }
    catch (...)
    {
        diagnostic = {};
        diagnostic.message = "Diagnostic replay failed.";
    }
    return diagnostic;
}

SurfaceFailureReason SurfaceDeterminationAlgorithm::GetInputFailure(
    const VtkImageGridSnapshot &source, const SurfaceDeterminationStartParams &params,
    const SurfaceAlgorithmInputs &inputs)
{
    try
    {
        VolumeView volume;
        std::string message;
        const auto reason = BuildVolumeView(source, volume, message);
        return reason == SurfaceFailureReason::None
                   ? SetAdditionalInputs(source, params, inputs, volume, message)
                   : reason;
    }
    catch (...)
    {
        return SurfaceFailureReason::InvalidSource;
    }
}
