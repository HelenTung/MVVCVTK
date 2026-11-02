#include "../../Data/Support/VtkDataResourceLease.h"
#include "Render/Internal/IsoSurfaceProductBuilder.h"

#include "Data/ImageProcessor.h"
#include "Render/Internal/VolumeLodProductBuilder.h"
#include "Render/Internal/RenderWorkBudget.h"

#include <vtkAlgorithm.h>
#include <vtkCallbackCommand.h>
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#include <vtkClipPolyData.h>
#include <vtkCommand.h>
#include <vtkDataArray.h>
#include <vtkFlyingEdges3D.h>
#include <vtkImageResample.h>
#include <vtkImplicitFunction.h>
#include <vtkMatrix3x3.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLIndexBufferObject.h>
#include <vtkPointData.h>
#include <vtkPoints.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace {

bool GetGeometryNear(const double left, const double right) noexcept
{
    if (!std::isfinite(left) || !std::isfinite(right)) return false;
    constexpr double geometryTolerance = 1e-12;
    const double scale = std::max({
        1.0, std::abs(left), std::abs(right)
    });
    return std::abs(left - right) <= geometryTolerance * scale;
}

bool GetGeometryMatch(
    vtkImageData* image,
    vtkImageData* mask)
{
    if (!image || !mask
        || !std::equal(
            image->GetExtent(), image->GetExtent() + 6,
            mask->GetExtent())
        || !std::equal(
            image->GetOrigin(), image->GetOrigin() + 3,
            mask->GetOrigin(), GetGeometryNear)
        || !std::equal(
            image->GetSpacing(), image->GetSpacing() + 3,
            mask->GetSpacing(), GetGeometryNear)) {
        return false;
    }
    auto* imageDirection = image->GetDirectionMatrix();
    auto* maskDirection = mask->GetDirectionMatrix();
    if (!imageDirection || !maskDirection) return false;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            if (!GetGeometryNear(
                    imageDirection->GetElement(row, column),
                    maskDirection->GetElement(row, column))) {
                return false;
            }
        }
    }
    return true;
}

std::uint64_t GetDataBytes(vtkDataObject* data) noexcept
{
    if (!data) return 0;
    const auto kibibytes = static_cast<std::uint64_t>(
        data->GetActualMemorySize());
    constexpr std::uint64_t bytesPerKib = 1024;
    return kibibytes
        <= (std::numeric_limits<std::uint64_t>::max)() / bytesPerKib
        ? kibibytes * bytesPerKib : 0;
}

class IsoMaskImplicit final : public vtkImplicitFunction {
public:
    static IsoMaskImplicit* New();
    vtkTypeMacro(IsoMaskImplicit, vtkImplicitFunction);

    bool SetMask(vtkImageData* mask)
    {
        if (!mask
            || mask->GetScalarType() != VTK_UNSIGNED_CHAR
            || mask->GetNumberOfScalarComponents() != 1) {
            return false;
        }
        m_mask = mask;
        Modified();
        return true;
    }

    double EvaluateFunction(double point[3]) override
    {
        if (!m_mask) return -1.0;
        double continuousIndex[3] = {};
        m_mask->TransformPhysicalPointToContinuousIndex(
            point, continuousIndex);
        const int* extent = m_mask->GetExtent();
        if (!extent) return -1.0;
        int index[3] = {};
        for (int axis = 0; axis < 3; ++axis) {
            index[axis] = static_cast<int>(
                std::llround(continuousIndex[axis]));
            if (index[axis] < extent[axis * 2]
                || index[axis] > extent[axis * 2 + 1]) {
                return -1.0;
            }
        }
        const auto* value = static_cast<const unsigned char*>(
            m_mask->GetScalarPointer(index[0], index[1], index[2]));
        return value && *value != 0 ? 1.0 : -1.0;
    }

    void EvaluateGradient(double[3], double gradient[3]) override
    {
        gradient[0] = 0.0;
        gradient[1] = 0.0;
        gradient[2] = 0.0;
    }

private:
    vtkSmartPointer<vtkImageData> m_mask;
};

vtkStandardNewMacro(IsoMaskImplicit);

struct VtkTaskWatch final {
    const RenderTaskToken* stopToken = nullptr;
    bool hasError = false;
};

class VtkObserverSet final {
public:
    explicit VtkObserverSet(const RenderTaskToken& stopToken)
    {
        m_watch.stopToken = &stopToken;
        m_callback = vtkSmartPointer<vtkCallbackCommand>::New();
        m_callback->SetClientData(&m_watch);
        m_callback->SetCallback(
            [](vtkObject* caller,
                const unsigned long eventId,
                void* clientData,
                void*) {
                auto* watch = static_cast<VtkTaskWatch*>(clientData);
                if (!watch) return;
                if (eventId == vtkCommand::ErrorEvent) {
                    watch->hasError = true;
                }
                if (watch->stopToken
                    && watch->stopToken->GetIsStopped()) {
                    auto* algorithm = vtkAlgorithm::SafeDownCast(caller);
                    if (algorithm) {
                        algorithm->SetAbortExecuteAndUpdateTime();
                    }
                }
            });
    }

    ~VtkObserverSet()
    {
        for (const auto& observer : m_observers) {
            observer.first->RemoveObserver(observer.second);
        }
        m_callback->SetClientData(nullptr);
    }

    void Add(vtkAlgorithm* algorithm)
    {
        if (!algorithm) return;
        m_observers.push_back({
            algorithm,
            algorithm->AddObserver(
                vtkCommand::ErrorEvent, m_callback)
        });
        m_observers.push_back({
            algorithm,
            algorithm->AddObserver(
                vtkCommand::ProgressEvent, m_callback)
        });
    }

    bool GetError() const noexcept
    {
        return m_watch.hasError;
    }

private:
    VtkTaskWatch m_watch;
    vtkSmartPointer<vtkCallbackCommand> m_callback;
    std::vector<std::pair<vtkAlgorithm*, unsigned long>> m_observers;
};

IsoSurfaceBuildResult GetFailure(
    const RenderProductFailure failure,
    std::string message)
{
    IsoSurfaceBuildResult result;
    result.failureReason = failure;
    result.message = std::move(message);
    return result;
}

template<typename Scalar>
std::optional<std::uint64_t> GetActiveCells(vtkImageData* image,
    const double isoValue, const RenderTaskToken& stopToken)
{
    const auto* values = static_cast<const Scalar*>(image->GetScalarPointer());
    if (!values) return {};
    const int* dims = image->GetDimensions();
    vtkIdType inc[3]{};
    image->GetIncrements(inc);
    const std::array<vtkIdType, 8> corners{0, inc[0], inc[1], inc[1] + inc[0],
        inc[2], inc[2] + inc[0], inc[2] + inc[1], inc[2] + inc[1] + inc[0]};
    std::uint64_t count = 0;
    for (int z = 0; z < dims[2] - 1; ++z) {
        for (int y = 0; y < dims[1] - 1; ++y) {
            for (int x = 0; x < dims[0] - 1; ++x) {
                if (x % 4096 == 0 && stopToken.GetIsStopped()) return {};
                const auto* cell = values + z * inc[2] + y * inc[1] + x * inc[0];
                // 与 VTK 9.4.2 ProcessXEdge 相同：先转 double，再比较 >= iso。
                const bool firstAbove = static_cast<double>(*cell) >= isoValue;
                for (std::size_t corner = 1; corner < corners.size(); ++corner) {
                    if ((static_cast<double>(cell[corners[corner]]) >= isoValue) != firstAbove) {
                        ++count;
                        break;
                    }
                }
            }
        }
    }
    return count;
}

std::optional<std::uint64_t> GetMeshBytes(vtkImageData* image,
    const double isoValue, const bool hasMask, const std::uint64_t imageBytes,
    const RenderTaskToken& stopToken)
{
    std::optional<std::uint64_t> cells;
    switch (image->GetScalarType()) {
        vtkTemplateMacro(cells = GetActiveCells<VTK_TT>(image, isoValue, stopToken));
    default: return {};
    }
    if (!cells || *cells > (std::numeric_limits<std::uint64_t>::max)() / 5) return {};
    const auto triangles = *cells * 5; // 一个 MC cell 至多五个三角面。
    const auto scalarBytes = static_cast<std::uint64_t>(image->GetScalarSize());
    RenderWorkBudget budget;
    budget.Add(1, imageBytes);
    // 不依赖点去重：每三角形三点，float 坐标/scalar + connectivity/offset。
    budget.Add(triangles, 3 * (3 * sizeof(float) + scalarBytes) + 4 * sizeof(vtkIdType));
    budget.Add(1, sizeof(vtkIdType));
    if (hasMask && triangles != 0) {
        // 三角形 clip 最多形成四边形（两个三角形）；同时保留 FE 输出、
        // clip scalar、点定位表和三个预分配 cell array，按不共享新点保守计入。
        budget.Add(triangles, 6 * (3 * sizeof(double) + scalarBytes
            + sizeof(float) + 4 * sizeof(vtkIdType)) + 16 * sizeof(vtkIdType));
        budget.Add(1, 2ULL * 1024 * 1024); // 默认 merge-points 桶和小量容器余量。
    }
    return budget.GetBytes();
}

std::optional<std::vector<unsigned int>> BuildTriangleIndices(vtkPolyData* surface,
    const std::uint64_t meshBytes, const RenderTaskToken& stopToken)
{
    try {
        if (!surface->GetPoints() || surface->GetNumberOfVerts() != 0
            || surface->GetNumberOfLines() != 0 || surface->GetNumberOfStrips() != 0) return {};
        const auto pointCount = surface->GetNumberOfPoints();
        if (pointCount > 0 && static_cast<std::uint64_t>(pointCount - 1)
            > (std::numeric_limits<unsigned int>::max)()) return {};
        auto* cells = surface->GetPolys();
        auto iterator = vtkSmartPointer<vtkCellArrayIterator>::Take(cells->NewIterator());
        constexpr vtkIdType chunkCells = 4096;
        std::uint64_t triangleCount = 0, chunkIds = 0, maximumChunkIds = 0;
        vtkIdType processed = 0;
        // 1. 先确定实际所需容量；Iso/clip 的三、四边形以外保持 VTK 原路径。
        for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell()) {
            if (processed % chunkCells == 0 && stopToken.GetIsStopped()) return {};
            vtkIdType size = 0; const vtkIdType* ids = nullptr;
            iterator->GetCurrentCell(size, ids);
            if (size != 3 && size != 4) return {};
            if (triangleCount > (std::numeric_limits<std::uint64_t>::max)() - (size - 2)) return {};
            triangleCount += size - 2;
            chunkIds += size;
            for (vtkIdType index = 0; index < size; ++index)
                if (ids[index] < 0 || ids[index] >= pointCount) return {};
            if (++processed % chunkCells == 0) {
                maximumChunkIds = std::max(maximumChunkIds, chunkIds);
                chunkIds = 0;
            }
        }
        maximumChunkIds = std::max(maximumChunkIds, chunkIds);
        RenderWorkBudget indicesBudget;
        indicesBudget.Add(triangleCount, 3 * sizeof(unsigned int));
        const auto indexBytes = indicesBudget.GetBytes();
        if (!indexBytes || *indexBytes / sizeof(unsigned int) > (std::numeric_limits<std::size_t>::max)()) return {};
        RenderWorkBudget working;
        working.Add(1, meshBytes); working.Add(1, *indexBytes);
        working.Add(maximumChunkIds + static_cast<std::uint64_t>(chunkCells) + 1, sizeof(vtkIdType));
        working.Add(1, 4096); // 临时 cell 壳与 VTK 小容器，不成为产品常驻字节。
        const auto workingBytes = working.GetBytes();
        if (!workingBytes || !stopToken.TrySetActualBytes(*workingBytes)) return {};

        // 2. 只调用 VTK 的纯 CPU 静态装配函数；batch 间可取消，不创建渲染对象。
        std::vector<unsigned int> result;
        result.reserve(static_cast<std::size_t>(*indexBytes / sizeof(unsigned int)));
        auto batch = vtkSmartPointer<vtkCellArray>::New();
        if (!batch->AllocateExact(chunkCells, static_cast<vtkIdType>(maximumChunkIds))) return {};
        processed = 0;
        for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell()) {
            if (processed % chunkCells == 0 && stopToken.GetIsStopped()) return {};
            vtkIdType size = 0; const vtkIdType* ids = nullptr;
            iterator->GetCurrentCell(size, ids);
            batch->InsertNextCell(size, ids);
            if (++processed % chunkCells == 0) {
                vtkOpenGLIndexBufferObject::AppendTriangleIndexBuffer(result, batch,
                    surface->GetPoints(), 0, nullptr, nullptr);
                batch->Reset();
            }
        }
        if (stopToken.GetIsStopped()) return {};
        if (batch->GetNumberOfCells() != 0)
            vtkOpenGLIndexBufferObject::AppendTriangleIndexBuffer(result, batch,
                surface->GetPoints(), 0, nullptr, nullptr);
        if (stopToken.GetIsStopped()) return {};
        return result;
    }
    catch (...) {
        // 可选缓存失败不影响几何产品；调用者恢复 mesh 字节并走原绘制路径。
        return {};
    }
}

} // namespace

class IsoSurfaceIndexCache::Impl final {
public:
    std::mutex mutex;
    std::unique_ptr<std::vector<unsigned int>> indices;
    std::shared_ptr<const std::vector<unsigned int>> preparedIndices;
    std::weak_ptr<const void> owner;
    std::function<void()> onReleased;
    std::atomic<std::uint64_t> bytes{0};
    std::uint64_t expectedBytes = 0;
};

IsoSurfaceIndexCache::IsoSurfaceIndexCache(std::vector<unsigned int> indices,
    std::weak_ptr<const void> owner, std::function<void()> onReleased)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->indices = std::make_unique<std::vector<unsigned int>>(std::move(indices));
    m_impl->bytes.store(m_impl->indices->capacity() * sizeof(unsigned int));
    m_impl->expectedBytes = m_impl->bytes.load();
    m_impl->owner = std::move(owner);
    m_impl->onReleased = std::move(onReleased);
}

IsoSurfaceIndexCache::~IsoSurfaceIndexCache() = default;

std::uint64_t IsoSurfaceIndexCache::GetBytes() const noexcept
{
    return m_impl->bytes.load(std::memory_order_acquire);
}

bool IsoSurfaceIndexCache::GetHasIndices() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->indices || m_impl->preparedIndices;
}

std::uint64_t IsoSurfaceIndexCache::GetExpectedBytes() const noexcept
{
    return m_impl->expectedBytes;
}

void IsoSurfaceIndexCache::SetPreparedIndices(
    std::shared_ptr<const std::vector<unsigned int>> indices)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->indices && !m_impl->preparedIndices)
        m_impl->preparedIndices = std::move(indices);
}

std::shared_ptr<const std::vector<unsigned int>> IsoSurfaceIndexCache::TakeIndices()
{
    // 不持缓存锁执行归还通知，避免与协调器的缓存驱逐锁形成反向顺序。
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    if (!m_impl->indices) return std::move(m_impl->preparedIndices);
    auto owner = m_impl->owner.lock();
    if (!owner || !m_impl->indices) return {};
    auto* indices = m_impl->indices.release();
    lock.unlock();
    // shared_ptr控制块分配失败也会调用deleter，仍先真实释放再归还。
    return std::shared_ptr<const std::vector<unsigned int>>(indices,
        [this, owner = std::move(owner)](const std::vector<unsigned int>* values) noexcept {
            static_cast<void>(owner); // 生命周期持有，不只是缓存身份。
            delete values;
            m_impl->bytes.store(0, std::memory_order_release);
            if (m_impl->onReleased) m_impl->onReleased();
        });
}

std::optional<std::uint64_t> IsoSurfaceProductBuilder::GetIndexEstimatedBytes(
    const std::shared_ptr<const IsoSurfaceProduct>& product)
{
    if (!product || !product->triangleIndices) return {};
    RenderWorkBudget budget;
    budget.Add(1, product->triangleIndices->GetExpectedBytes());
    // 与原装配的4096个cell切片一致，四边形是受支持的最大单元。
    budget.Add(5ULL * 4096 + 1, sizeof(vtkIdType));
    budget.Add(1, 4096);
    return budget.GetBytes();
}

std::shared_ptr<const std::vector<unsigned int>> IsoSurfaceProductBuilder::BuildIndexCandidate(
    const std::shared_ptr<const IsoSurfaceProduct>& product,
    const RenderTaskToken& stopToken) const
{
    try {
        if (!product || !product->surface || !product->inputUse.GetIsPublished()
            || product->triangleIndicesTime == 0
            || product->triangleIndicesTime != product->surface->GetMeshMTime()
            || stopToken.GetIsStopped()) return {};
        // 共享几何只读；VTK遍历器、临时cell和索引均属于本worker候选。
        auto surface = vtkSmartPointer<vtkPolyData>::New();
        surface->ShallowCopy(product->surface);
        auto indices = BuildTriangleIndices(surface, 0, stopToken);
        if (!indices || stopToken.GetIsStopped() || !product->inputUse.GetIsPublished()
            || product->triangleIndicesTime != product->surface->GetMeshMTime()) return {};
        RenderWorkBudget retained;
        retained.Add(indices->capacity(), sizeof(unsigned int));
        const auto bytes = retained.GetBytes();
        if (!bytes || !stopToken.TrySetActualBytes(*bytes)) return {};
        // 沿既有产品租约登记独立分配身份，避免重复计入缓存几何的mesh字节。
        auto owner = std::make_shared<const unsigned char>(0);
        auto values = std::make_unique<std::vector<unsigned int>>(std::move(*indices));
        std::shared_ptr<const std::vector<unsigned int>> candidate(values.release(),
            [owner](const std::vector<unsigned int>* data) mutable noexcept {
                delete data;
                // 先释放存储，再使原有弱租约失效；即使缓存被锁内驱逐也不反向取锁。
                owner.reset();
            });
        if (!stopToken.SetProductOwner(owner, *bytes)) return {};
        return candidate;
    }
    catch (...) {
        // 可选重装配不可把已成功的缓存几何改报失败。
        return {};
    }
}

std::optional<std::uint64_t> IsoSurfaceProductBuilder::GetEstimatedBytes(
    const IsoSurfaceBuildRequest& request)
{
    if (!request.input) return {};
    const auto& dims = request.key.outputDimensions;
    const auto count = RenderWorkBudget::GetVoxelCount(dims);
    if (!count) return {};
    RenderWorkBudget budget;
    budget.AddGrid(request.input, dims);
    budget.AddGrid(request.mask, dims);
    // FlyingEdges 的 XCases 字节数组和每条 X row 的六个 vtkIdType 元数据。
    budget.Add(*count, 1);
    budget.Add(static_cast<std::uint64_t>(dims[1]) * dims[2], 6 * sizeof(vtkIdType));
    budget.Add(1, 4096);
    return budget.GetBytes();
}

IsoSurfaceBuildResult IsoSurfaceProductBuilder::BuildProduct(
    const IsoSurfaceBuildRequest& request,
    const RenderTaskToken& stopToken) const
{
    if (!request.inputUse.GetIsPublished()) {
        return GetFailure(RenderProductFailure::StaleInput, "The product source has retired.");
    }
    if (stopToken.GetIsStopped()) {
        return GetFailure(
            RenderProductFailure::Cancelled,
            "The iso-surface build was cancelled.");
    }
    if (!request.input || request.requestRevision == 0
        || !std::isfinite(request.key.isoValue)
        || std::any_of(
            request.key.outputDimensions.begin(),
            request.key.outputDimensions.end(),
            [](const int value) { return value <= 0; })) {
        return GetFailure(
            RenderProductFailure::InvalidInput,
            "The iso-surface build request is invalid.");
    }

    const int* sourceDimensions = request.input->GetDimensions();
    if (!sourceDimensions
        || !RenderWorkBudget::GetScalarStorageValid(request.input)
        || !request.input->GetPointData()
        || !request.input->GetPointData()->GetScalars()) {
        return GetFailure(
            RenderProductFailure::InvalidInput,
            "The iso-surface source has no scalar volume.");
    }
    const std::array<int, 3> sourceSize{
        sourceDimensions[0], sourceDimensions[1], sourceDimensions[2]
    };
    for (std::size_t axis = 0; axis < sourceSize.size(); ++axis) {
        if (sourceSize[axis] <= 0
            || request.key.outputDimensions[axis] > sourceSize[axis]) {
            return GetFailure(
                RenderProductFailure::InvalidInput,
                "The iso-surface output dimensions are invalid.");
        }
    }
    if (request.mask
        && (!RenderWorkBudget::GetScalarStorageValid(request.mask)
            || request.mask->GetScalarType() != VTK_UNSIGNED_CHAR
            || request.mask->GetNumberOfScalarComponents() != 1
            || !GetGeometryMatch(request.input, request.mask))) {
        return GetFailure(
            RenderProductFailure::InvalidInput,
            "The iso-surface mask geometry is invalid.");
    }

    const auto estimate = GetEstimatedBytes(request);
    if ((!estimate && stopToken.GetIsBudgetEnforced())
        || (estimate && !stopToken.SetEstimatedBytes(*estimate))) {
        return GetFailure(RenderProductFailure::ResourceRejected,
            "The iso image working set was rejected before allocation.");
    }
    try {
        auto isoFilter = vtkSmartPointer<vtkFlyingEdges3D>::New();
        // 点法线用于平滑着色；梯度数组仍不额外发布，避免增加无关字段。
        isoFilter->ComputeNormalsOn();
        isoFilter->ComputeGradientsOff();
        isoFilter->SetValue(0, request.key.isoValue);

        VolumeLodBuildRequest scalarRequest;
        scalarRequest.inputUse = request.inputUse;
        scalarRequest.resources = request.resources;
        scalarRequest.requestRevision = request.requestRevision;
        scalarRequest.requestedQuality = request.requestedQuality;
        scalarRequest.input = request.input; scalarRequest.mask = request.mask;
        scalarRequest.key.inputStamp = request.key.inputStamp;
        scalarRequest.key.inputIdentity = request.key.inputIdentity;
        scalarRequest.key.maskIdentity = request.key.maskIdentity;
        scalarRequest.key.inputMTime = request.key.inputMTime;
        scalarRequest.key.inputScalarMTime = request.key.inputScalarMTime;
        scalarRequest.key.maskMTime = request.key.maskMTime;
        scalarRequest.key.maskScalarMTime = request.key.maskScalarMTime;
        scalarRequest.key.outputDimensions = request.key.outputDimensions;
        // 在同一受控执行通道直接构建依赖，避免入队后等待自身队列。
        auto scalar = VolumeLodProductBuilder().BuildProduct(scalarRequest, stopToken);
        if (!scalar.product) return GetFailure(scalar.failureReason, scalar.message);
        auto* builtImage = scalar.product->volume.GetPointer();
        isoFilter->SetInputData(builtImage);
        vtkSmartPointer<IsoMaskImplicit> maskFunction;
        vtkSmartPointer<vtkClipPolyData> clip;
        vtkAlgorithm* outputAlgorithm = isoFilter;
        VtkObserverSet observers(stopToken);
        observers.Add(isoFilter);
        if (stopToken.GetIsBudgetEnforced()) {
            const auto meshBytes = GetMeshBytes(builtImage, request.key.isoValue,
                request.mask != nullptr, *estimate, stopToken);
            if (stopToken.GetIsStopped()) {
                return GetFailure(RenderProductFailure::Cancelled, "The iso count was cancelled.");
            }
            if (!meshBytes || !stopToken.SetEstimatedBytes(*meshBytes)) {
                return GetFailure(RenderProductFailure::ResourceRejected,
                    "The iso mesh working set was rejected before extraction.");
            }
        }
        if (request.mask) {
            vtkImageData* builtMask = scalar.product->mask;
            if (stopToken.GetIsStopped()) {
                return GetFailure(
                    RenderProductFailure::Cancelled,
                    "The iso-surface build was cancelled.");
            }
            if (observers.GetError()) {
                return GetFailure(
                    RenderProductFailure::BuildFailed,
                    "The iso-surface mask resample reported an error.");
            }
            maskFunction = vtkSmartPointer<IsoMaskImplicit>::New();
            if (!maskFunction->SetMask(builtMask)) {
                return GetFailure(
                    RenderProductFailure::BuildFailed,
                    "The iso-surface mask product is invalid.");
            }
            clip = vtkSmartPointer<vtkClipPolyData>::New();
            clip->SetInputConnection(isoFilter->GetOutputPort());
            clip->SetClipFunction(maskFunction);
            clip->SetValue(0.0);
            clip->InsideOutOff();
            clip->GenerateClippedOutputOff();
            observers.Add(clip);
            outputAlgorithm = clip;
        }
        outputAlgorithm->Update();
        if (stopToken.GetIsStopped()) {
            return GetFailure(
                RenderProductFailure::Cancelled,
                "The iso-surface build was cancelled.");
        }
        if (observers.GetError()) {
            return GetFailure(
                RenderProductFailure::BuildFailed,
                "The iso-surface VTK pipeline reported an error.");
        }

        auto* output = vtkPolyData::SafeDownCast(
            outputAlgorithm->GetOutputDataObject(0));
        if (!output) {
            return GetFailure(
                RenderProductFailure::BuildFailed,
                "The iso-surface VTK pipeline produced no output.");
        }
        auto surface = vtkSmartPointer<vtkPolyData>::New();
        surface->ShallowCopy(output);
        // ResetCamera 的 mapper 读取单元范围；在私有候选上完成惰性拓扑扫描，
        // 缓存仍由 VTK 按 points/cells/ghost 的 GetMeshMTime 正常失效。
        if (stopToken.GetIsStopped()) {
            return GetFailure(RenderProductFailure::Cancelled, "The iso bounds preparation was cancelled.");
        }
        try {
            surface->ComputeCellsBounds();
        }
        catch (...) {
            // 原生计算可能先更新缓存时间再分配内存；丢弃此壳，保留未预热的
            // 私有 output，避免半成品缓存，也不因可选预热拒绝原有显示路径。
            surface = output;
        }
        if (stopToken.GetIsStopped()) {
            return GetFailure(RenderProductFailure::Cancelled, "The iso bounds preparation was cancelled.");
        }
        const std::uint64_t meshBytes = GetDataBytes(surface);
        if (!stopToken.SetActualBytes(meshBytes)) {
            return GetFailure(
                RenderProductFailure::ResourceRejected,
                "The iso-surface product exceeded its resource lease.");
        }
        auto triangleIndices = BuildTriangleIndices(surface, meshBytes, stopToken);
        if (stopToken.GetIsStopped()) {
            return GetFailure(RenderProductFailure::Cancelled, "The iso index preparation was cancelled.");
        }
        RenderWorkBudget productBytes;
        productBytes.Add(1, meshBytes);
        if (triangleIndices) productBytes.Add(triangleIndices->capacity(), sizeof(unsigned int));
        auto actualBytes = productBytes.GetBytes();
        if (!actualBytes || !stopToken.TrySetActualBytes(*actualBytes)) {
            triangleIndices.reset();
            actualBytes = meshBytes;
        }
        if (!stopToken.SetActualBytes(*actualBytes)) {
            return GetFailure(RenderProductFailure::ResourceRejected,
                "The iso-surface product exceeded its resource lease.");
        }
        if (!request.inputUse.GetIsPublished()) {
            return GetFailure(RenderProductFailure::StaleInput, "The product source retired while building.");
        }
        auto product = std::make_shared<IsoSurfaceProduct>();
        product->inputUse = request.inputUse;
        product->requestRevision = request.requestRevision;
        product->inputStamp = request.key.inputStamp;
        product->requestedQuality = request.requestedQuality;
        product->inputDimensions = request.key.outputDimensions;
        product->isoValue = request.key.isoValue;
        product->surface = std::move(surface);
        product->meshBytes = meshBytes;
        if (triangleIndices) {
            try {
                product->triangleIndices = std::make_unique<IsoSurfaceIndexCache>(
                    std::move(*triangleIndices), product,
                    stopToken.GetProductBytesRelease(product, meshBytes));
                product->triangleIndicesTime = product->surface->GetMeshMTime();
            }
            catch (...) { /* 可选缓存壳分配失败仍保留原网格。 */ }
        }
        product->isPreview = request.isPreview;

        VtkDataResourceLease::AttachMesh(product->surface, product->inputUse.resource);

        if (!stopToken.SetProductOwner(product, product->GetActualBytes())) {
            return GetFailure(RenderProductFailure::ResourceRejected,
                "The product allocation lease was rejected.");
        }
        IsoSurfaceBuildResult result;
        result.product = std::move(product);
        return result;
    }
    catch (...) {
        return GetFailure(
            RenderProductFailure::BuildFailed,
            "The iso-surface build raised an exception.");
    }
}
