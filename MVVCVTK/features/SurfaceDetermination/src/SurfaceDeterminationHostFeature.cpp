#include "FeatureSupport/WorkLimit.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Host/SurfaceDeterminationHostFeature.h"
#include "../../common/FeatureResultScopes.h"
#include "../../common/FeatureInputReads.h"
#include "Data/DataPayloads.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/FeatureModelTransformPort.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/FeatureViewLeaseAccess.h"
#include "MappedArrayStorage.h"
#include "MeshStorageUsage.h"
#include "App/Services/FeatureViewService.h"

#include "Render/Contracts/OverlayService.h"
#include "SurfaceDeterminationService.h"
#include "SurfaceGenerationStore.h"
#include "SurfaceContracts.h"
#include "SurfaceGeometryStorage.h"
#include "SurfaceHistogramEstimator.h"
#include "SurfaceRecipe.h"

#include "MeshVtkStorage.h"
#include "SurfaceOverlayStrategy.h"

#include <vtkCellArray.h>
#include <vtkImageData.h>
#include <iostream>
#include <vtkContourFilter.h>
#include <vtkExtractCells.h>
#include <vtkExtractVOI.h>
#include <vtkIdList.h>
#include <vtkMatrix3x3.h>
#include <vtkUnstructuredGrid.h>
#include "Render/Contracts/SlicePlaneState.h"
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

// 诊断开关：只在显式设置 MVVCVTK_CONTOUR_DIAG=1 时打印轮廓落位数值。
bool GetContourDiagEnabled()
{
    char* value = nullptr;
    size_t length = 0;
    const bool found = _dupenv_s(&value, &length, "MVVCVTK_CONTOUR_DIAG") == 0
        && value != nullptr;
    const bool enabled = found && value[0] != '\0' && value[0] != '0';
    std::free(value);
    return enabled;
}

template <typename T>
double ReadScalarTyped(const void* values, const std::size_t index)
{
    return static_cast<double>(static_cast<const T*>(values)[index]);
}

bool AssignContourReadScalar(SurfaceHistogramInput& input, const int scalarType)
{
    switch (scalarType) {
    case VTK_UNSIGNED_CHAR: input.readScalar = &ReadScalarTyped<unsigned char>; return true;
    case VTK_CHAR: input.readScalar = &ReadScalarTyped<char>; return true;
    case VTK_SHORT: input.readScalar = &ReadScalarTyped<short>; return true;
    case VTK_UNSIGNED_SHORT: input.readScalar = &ReadScalarTyped<unsigned short>; return true;
    case VTK_INT: input.readScalar = &ReadScalarTyped<int>; return true;
    case VTK_UNSIGNED_INT: input.readScalar = &ReadScalarTyped<unsigned int>; return true;
    case VTK_FLOAT: input.readScalar = &ReadScalarTyped<float>; return true;
    case VTK_DOUBLE: input.readScalar = &ReadScalarTyped<double>; return true;
    default: return false;
    }
}

// 轻量轮廓失败（请求阈值高于材料分布、抽线 0 条）时，用表面算法同一套
// 直方图估计器求默认 ISO，再重试一次；不写结果、不改正式状态。
std::optional<double> EstimateContourIso(vtkImageData* image, vtkImageData* mask,
    const std::function<bool()>& isCancelled)
{
    if (!image || !image->GetPointData() || !image->GetPointData()->GetScalars())
        return std::nullopt;
    int extent[6]{};
    image->GetExtent(extent);
    SurfaceHistogramInput input;
    input.dimensions = {
        extent[1] - extent[0] + 1,
        extent[3] - extent[2] + 1,
        extent[5] - extent[4] + 1 };
    if (std::any_of(input.dimensions.begin(), input.dimensions.end(),
            [](const int value) { return value <= 0; })) return std::nullopt;
    input.values = image->GetScalarPointer();
    // 估计器只接受无捕获函数指针；按标量类型绑定模板实例，可并行采样。
    if (!AssignContourReadScalar(input, image->GetScalarType())) return std::nullopt;
    input.validity = mask
        ? static_cast<const unsigned char*>(mask->GetScalarPointer()) : nullptr;
    input.allowParallel = true;
    input.extentMinimum = { extent[0], extent[2], extent[4] };
    double origin[3]{};
    image->GetOrigin(origin);
    input.origin = { origin[0], origin[1], origin[2] };
    double spacing[3]{ 1.0, 1.0, 1.0 };
    image->GetSpacing(spacing);
    const auto* direction = image->GetDirectionMatrix();
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            const double element = direction
                ? direction->GetElement(row, column) : (row == column ? 1.0 : 0.0);
            input.indexToModel[row * 3 + column] = element * spacing[column];
        }
    }
    auto indexToModel = vtkSmartPointer<vtkMatrix3x3>::New();
    indexToModel->DeepCopy(input.indexToModel.data());
    if (!indexToModel->Determinant()) return std::nullopt;
    auto modelToIndex = vtkSmartPointer<vtkMatrix3x3>::New();
    vtkMatrix3x3::Invert(indexToModel, modelToIndex);
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            input.modelToIndex[row * 3 + column] = modelToIndex->GetElement(row, column);
    std::optional<SurfaceIsoEstimate> estimate;
    std::string message;
    const auto failure = SurfaceHistogramEstimator::BuildEstimate(
        input, isCancelled, estimate, message, nullptr);
    if (failure != SurfaceFailureReason::None || !estimate
        || !std::isfinite(estimate->isoValue) || estimate->isoValue <= 0.0)
        return std::nullopt;
    return estimate->isoValue;
}

constexpr std::string_view featureId = "surface-determination";
constexpr std::size_t completionBatchLimit = 8;
// I-04：进程级表面结果序号；同一运行跨 dataset 会话保留，进程重启/关闭数据集后重置。
std::atomic<std::uint64_t> g_surfaceOrdinalNext{1};
// 一个正在使用的候选和一个协作取消中的旧任务；积压时拒绝新增准备任务。
constexpr std::size_t objectJobLimit = 2;
static_assert(std::is_nothrow_move_constructible_v<SurfaceDeterminationResult>);
static_assert(std::is_nothrow_move_assignable_v<SurfaceDeterminationResult>);
static_assert(std::is_nothrow_move_assignable_v<HostInternal::FeatureOperationState>);

bool GetTargetsUsed(const HostViewTargets& targets)
{
    return !targets.viewIds.empty() || !targets.viewRoles.empty();
}

bool GetRoleSupported(const HostRenderViewRole role)
{
    return role == HostRenderViewRole::Primary3D
        || role == HostRenderViewRole::Composite3D
        || role == HostRenderViewRole::TopDownSlice
        || role == HostRenderViewRole::FrontBackSlice
        || role == HostRenderViewRole::LeftRightSlice;
}

bool GetConfigValid(const SurfaceDeterminationConfig& config)
{
    auto params = config.defaultStart;
    if (!GetTargetsUsed(params.targetViews)) {
        params.targetViews.viewRoles.push_back(
            HostRenderViewRole::Primary3D);
    }
    return SurfaceContract::GetInputValid(params);
}

std::array<double, 3> GetSliceNormal(const HostRenderViewRole role)
{
    const auto orientation = role == HostRenderViewRole::TopDownSlice ? Orientation::Top_down
        : role == HostRenderViewRole::FrontBackSlice ? Orientation::Front_back : Orientation::Left_right;
    return SlicePlaneState::Build(orientation, {}).worldNormal;
}
std::shared_ptr<FeatureOverlay> CreateOverlay(
    const HostRenderViewRole role, bool isPreview)
{
    if (role == HostRenderViewRole::Primary3D
        || role == HostRenderViewRole::Composite3D) {
        return std::make_shared<SurfaceOverlayStrategy>(isPreview);
    }
    if (role == HostRenderViewRole::TopDownSlice
        || role == HostRenderViewRole::FrontBackSlice
        || role == HostRenderViewRole::LeftRightSlice) {
        return std::make_shared<SurfaceSliceOverlayStrategy>(
            GetSliceNormal(role), isPreview);
    }
    return nullptr;
}

SurfaceDeterminationResult BuildResult(
    const std::uint64_t requestId,
    const SurfaceResultStatus status,
    const SurfaceFailureReason failureReason,
    const DataRevisionRef sourceRevision,
    const std::uint64_t resultRevision,
    const std::uint64_t pointCount,
    const std::uint32_t objectCount,
    std::string message)
{
    SurfaceDeterminationResult result;
    result.requestId = requestId;
    result.status = status;
    result.failureReason = failureReason;
    result.sourceRevision = sourceRevision;
    result.resultRevision = resultRevision;
    result.pointCount = pointCount;
    result.objectCount = objectCount;
    result.message = std::move(message);
    return result;
}

void FillSurfaceMetricTotals(
    SurfaceDeterminationResult& result,
    const PagedArray<SurfaceObjectRecord>& objects)
{
    result.objectCount = static_cast<std::uint32_t>(objects.size());
    result.totalAreaModelUnit2 = 0.0;
    result.validAreaModelUnit2 = 0.0;
    result.totalVolumeModelUnit3 = 0.0;
    result.validVolumeModelUnit3 = 0.0;
    result.areaObjectCount = 0;
    result.validAreaObjectCount = 0;
    result.volumeObjectCount = 0;
    result.validVolumeObjectCount = 0;
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const auto& object = objects[index];
        if (object.totalAreaModelUnit2) result.totalAreaModelUnit2 += *object.totalAreaModelUnit2;
        else if (object.areaModelUnit2) result.totalAreaModelUnit2 += *object.areaModelUnit2;
        if (object.areaModelUnit2) {
            result.validAreaModelUnit2 += *object.areaModelUnit2;
            ++result.areaObjectCount;
        }
        if (object.areaValidity == SurfaceMetricValidity::Valid) ++result.validAreaObjectCount;
        if (object.volumeModelUnit3) {
            result.totalVolumeModelUnit3 += *object.volumeModelUnit3;
            ++result.volumeObjectCount;
        }
        if (object.volumeValidity == SurfaceMetricValidity::Valid && object.volumeModelUnit3) {
            result.validVolumeModelUnit3 += *object.volumeModelUnit3;
            ++result.validVolumeObjectCount;
        }
    }
}

} // namespace

class SurfaceDeterminationHostFeature::Impl final : public FeatureInternal::OperationStateProvider {
public:
    explicit Impl(SurfaceDeterminationConfig config)
        : m_config(std::move(config))
    {
        m_state.isOverlayVisible = m_config.isOverlayVisible;
        m_stateBeforeRequest = m_state;
    }
    ~Impl()
    {
        if (m_registeredFeature && m_attachmentId != 0) {
            FeatureInternal::UnregisterOperationStateProvider(m_registeredFeature, m_attachmentId);
        }
        // 兜底回收：工作线程不得在 joinable 状态析构。
        for (auto& plane : m_contourPlanes) {
            if (!plane.job) continue;
            plane.job->cancelled->store(true, std::memory_order_release);
            if (plane.job->worker.joinable()) plane.job->worker.join();
            plane.job.reset();
        }
        for (auto& job : m_retiredContourJobs) {
            if (!job) continue;
            job->cancelled->store(true, std::memory_order_release);
            if (job->worker.joinable()) job->worker.join();
        }
        m_retiredContourJobs.clear();
    }

    bool AttachHost(const HostFeatureContext& context);
    // Fresh-attach failure rollback: clears attach-side state without calling
    // host DetachInput, data transactions or business callbacks; idempotent.
    void RollbackFreshAttach() noexcept;
    bool DetachHost();
    bool OnHostTick();
    SurfaceDeterminationAdmission SendRequest(
        SurfaceDeterminationRequest request,
        SurfaceDeterminationCallback onComplete);
    SurfaceDeterminationState GetState() const;
    std::optional<SurfaceVisibilityRequest> GetGenerationVisibility(DataRevisionRef revision) const;
    DataCommitResult RetireGeneration(DataRevisionRef revision, DataRevisionRef mesh,
        const std::vector<DataBinding>& retained);
    SurfacePointDiagnostic GetPointDiagnostic(DataRevisionRef revision, std::uint64_t pointIndex) const;
    SurfaceRestoreState GetResultValidity(DataRevisionRef revision) const;
    std::vector<HostInternal::FeatureOperationState> GetPublicOperationStates() const;
    std::vector<HostInternal::FeatureOperationState> GetOperationStates() const override
    {
        return GetPublicOperationStates();
    }
    const HostFeature* m_registeredFeature = nullptr;
    std::uint64_t m_attachmentId = 0;
    std::shared_ptr<const SurfaceGenerationSnapshot>
        GetSurfaceSnapshot() const;
    std::shared_ptr<const SurfaceGenerationSnapshot> GetSurfaceSnapshot(std::string_view scope) const
        { return m_store.GetCurrentGeneration(scope); }
    std::shared_ptr<const SurfaceGenerationSnapshot> GetSurfaceSnapshot(DataRevisionRef revision) const
        { return m_store.GetGeneration(revision); }
    std::shared_ptr<const SurfaceGenerationSnapshot> GetPreviewSnapshot() const
        { const std::lock_guard<std::mutex> lock(m_stateMutex); return m_preview; }
    bool GetHasContourPreview() const { return m_hasContourPreview; }
    std::size_t GetContourPreviewPlaneCount() const
    {
        std::size_t count = 0;
        for (const auto& plane : m_contourPlanes) if (plane.binding) ++count;
        return count;
    }
    std::array<double, 6> GetContourPreviewBounds() const { return m_contourBounds; }

private:
    struct SourceRetirementState final {
        std::mutex mutex;
        std::vector<DataEntityId> retiredScopes;
        bool isClosing = false;
    };
    struct OverlayBinding final {
        std::shared_ptr<OverlayService> service;
        std::shared_ptr<FeatureOverlay> overlay;
        std::string viewId;
    };

    struct FormalDisplay final {
        SurfaceVisibilityRequest visibility;
        DataRevisionRef source;
        DataRevisionRef mesh;
        HostInternal::FeatureOperationState operation;
        std::shared_ptr<FeatureInternal::SpatialMeshCache> cache;
        // The focused generation lends these bindings to m_bindings for object picking.
        std::vector<OverlayBinding> bindings;
    };

    // 同一数据源/同一轮三轴共用一次直方图估计，避免 3 份 108M 体数据扫描。
    struct ContourIsoShared final {
        std::mutex mutex;
        bool computed = false;
        std::optional<double> iso;
    };
    struct ContourJob final {
        std::uint64_t generation = 0;
        std::shared_ptr<ContourIsoShared> isoShared;
        DataRevisionRef sourceRevision;
        HostFeatureView view;
        int axis = 0;
        int slice = 0;
        // cursor 沿本轴的连续索引；slice 与它相差半个体素时，轮廓平面会在
        // 不透明灰阶切片之后被 Z-Buffer 遮挡，挂接时需在模型空间补偿。
        double continuous = 0.0;
        std::array<double, 3> planeOffset{ 0.0, 0.0, 0.0 };
        // 标量范围由宿主线程预计算；worker 只读，避免并发触发 VTK 懒缓存写。
        bool allowFallback = false;
        vtkSmartPointer<vtkImageData> sourceImage, validityMask;
        int extent[6]{ 0, 0, 0, 0, 0, 0 };
        double iso = 0.0;
        vtkSmartPointer<vtkPolyData> data;
        std::array<double, 6> bounds{ 0, 0, 0, 0, 0, 0 };
        std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
        std::atomic<bool> ready{ false };
        std::atomic<bool> failed{ false };
        std::chrono::steady_clock::time_point requestedAt = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point completedAt = std::chrono::steady_clock::now();
        std::thread worker;
    };
    struct ContourPlane final {
        std::unique_ptr<ContourJob> job;
        std::uint64_t generation = 0;
        DataRevisionRef sourceRevision;
        std::optional<OverlayBinding> binding;
        vtkSmartPointer<vtkPolyData> data;
        std::array<double, 6> bounds{ 0, 0, 0, 0, 0, 0 };
    };
    struct ObjectJob final {
        std::uint64_t id=0;
        std::shared_ptr<const SurfaceGenerationSnapshot> generation;
        SurfaceObjectRecord object;
        VtkImageGridSnapshot source;
        std::vector<HostFeatureView> views;
        SurfaceDeterminationCallback callback;
        std::shared_ptr<const FeatureInternal::InputReads> readers;
        std::shared_ptr<std::atomic<bool>> active = std::make_shared<std::atomic<bool>>(true);
        std::future<std::shared_ptr<const FeatureInternal::SpatialMeshSource>> future;
        std::thread worker;
        std::atomic<bool> isFinishing{false};
        SurfaceDeterminationResult result;
        FeatureOperationId operation;
        std::string successMessage;
        std::string cancellationMessage;
        bool isPrepared = false;
        // 正常路径只在线程实际退出后回收；取消仅转移所有权。
        ~ObjectJob() {
            // 调用方未完成 Detach 就销毁 Feature 时的最后防线，与原 future 析构的等待等价。
            if (worker.joinable()) { active->store(false); worker.join(); }
        }
    };
    bool ClearObjectSelection(SurfaceResultStatus status = SurfaceResultStatus::Cancelled,
        SurfaceFailureReason reason = SurfaceFailureReason::Cancelled, bool isSceneApplied = false);
    bool OwnsObjectHighlight(DataRevisionRef revision) const;
    bool GetObjectApplied(const ObjectJob& job) const;
    static void SendObjectComplete(SurfaceDeterminationCallback callback, SurfaceDeterminationResult result) noexcept {
        // 对象路径已在 owner 上完成状态转换；不再分配排队闭包或恰一次标记。
        try { if (callback) callback(std::move(result)); } catch (...) {}
    }
    void ContinueObjectSelection();
    void ReapObjectJobs();
    bool PollObjectJob(ObjectJob& job);
    struct RequestEntry final {
        VtkImageGridSnapshot source;
        std::vector<HostFeatureView> views;
        SurfaceDeterminationCallback onComplete;
        bool isSourceChanged = false;
        DataBinding resultBinding;
        std::shared_ptr<std::atomic<bool>> completeActive;
        HostInternal::FeatureOperationState operation;
        SurfaceDeterminationStartParams params;
        bool isSuperseded = false;
        SurfaceAlgorithmInputs inputs;
        std::shared_ptr<const FeatureInternal::InputReads> readers;
    };

    bool GetIsOwnerThread() const noexcept;
    bool GetLeaseReady(const std::string& viewId) const
    {
        if (!m_views) return false;
        const auto* port = dynamic_cast<FeatureInternal::ViewLeasePort*>(m_views.get());
        if (!port) return true;
        const auto lease = port->GetLease(viewId).lock();
        return lease && lease->GetIsActive() && lease->GetIsOwnerThread();
    }
    std::uint64_t GetNextRequestId() noexcept;
    bool GetSourceSame(const VtkImageGridSnapshot& source,
        DataPublishPolicy policy = DataPublishPolicy::RequireCurrentInputs) const;
    bool GetRequestInputsSame(const RequestEntry &request) const;
    std::size_t GetRetainedBytes() const;
    void ObserveSource(const DataSnapshot& source);
    void ObserveGenerationSource(
        const std::shared_ptr<const SurfaceGenerationSnapshot>& generation);
    void ProcessRetiredSources();
    void ClearRetiredSources(const std::vector<DataEntityId>& retiredScopes);
    std::shared_ptr<SurfaceGenerationSnapshot> BuildGeneration(const RequestEntry &request,
                                                               SurfaceAlgorithmResult &result,
                                                               std::uint64_t requestId, bool isFormal);
    void SetTransientResult(const RequestEntry& request, SurfaceAlgorithmResult& result, std::uint64_t requestId,
        SurfacePreparedMeshes display);
    bool ClearPreview();
    // 轻量 2D 等值线预览：只读体数据，按切片位置提取一至三条轮廓；不产生结果。
    bool SetContourPreview(const SurfaceContourPreviewRequest& request);
    void RemoveContourPreview();
    void RemoveContourPlane(int axis);
    void ClearContourDisplay(int axis);
    // 按当前仍挂接的轮廓轴 + 正式/对象绑定重算 Feature 活动视图，避免漏登记或残留登记。
    void SyncContourActiveViews();
    void CancelContourJob(int axis);
    bool PollContourJobs();
    void ReapContourJobs();
    void RecomputeContourSummary();
    bool SendContourDelta(const std::vector<std::string>& viewIds);
    std::shared_ptr<const SurfaceGenerationSnapshot> GetDisplayGeneration() const;
public:
    bool SetDisplayedGeneration(DataRevisionRef revision);
    std::optional<std::uint64_t> GetSurfaceDisplayOrdinal(DataRevisionRef revision) const;
private:
    bool GetRoiCurrent(const RoiReadSnapshot& roi, DataPublishPolicy policy) const;
    std::vector<HostFeatureView> GetTargetViews(
        const HostViewTargets& targets) const;
    static std::vector<std::string> GetViewIds(
        const std::vector<HostFeatureView>& views);
    void SetState(SurfaceDeterminationState state);
    void SetRequestRunning(
        std::uint64_t requestId,
        DataRevisionRef sourceRevision,
        bool isFirstRequest);
    void SetRequestProgress(const SurfaceRequestProgress& progress);
    void SendComplete(
        SurfaceDeterminationCallback callback,
        SurfaceDeterminationResult result,
        DataBindingRevision bindingRevision = 0,
        std::shared_ptr<std::atomic<bool>> requestActive = {}) const noexcept;
    bool BuildBindings(
        std::shared_ptr<FeatureInternal::SpatialMeshCache> displayData,
        const std::vector<HostFeatureView>& views,
        const VtkImageGridSnapshot& source,
        std::vector<OverlayBinding>& bindings, bool isPreview);
    static void RemoveBindings(
        std::vector<OverlayBinding>& bindings) noexcept;
    bool RemoveDisplay(bool preserveObjectSelection = false);
    // 实验 A：detach 前清理显示缓存/票据，避免 Stop 卡在数据任务。
    void ClearDisplayCaches();
    bool SendDisplayDelta(const std::vector<std::string>& changedViews = {});
    bool PreserveFocusedDisplay(bool clearObjectSelection = true);
    FormalDisplay& GetOrCreateFormalDisplay(const SurfaceGenerationSnapshot& generation,
        bool initialVisibility);
    void SetFocusedVisibility(const SurfaceVisibilityRequest& visibility);
    std::vector<HostFeatureView> GetFormalViews(DataRevisionRef revision) const;
    bool PublishDisplayHide(std::vector<OverlayBinding>& bindings, bool hideHighlight,
        std::vector<OverlayBinding>& removed);
    bool PublishDisplayViews(const std::vector<std::string>& changedViews = {}) noexcept;
    void DiscardDisplayCache(DataRevisionRef generation);
    void PruneFormalDisplays();
    bool RemoveAllDisplays();
    std::vector<std::string> GetBoundViewIds() const;
    bool SetSiblingVisibility(const SurfaceVisibilityRequest& request);
    bool HasVisibleFormalDisplay() const;
    static void ApplyLayerVisibility(const std::vector<OverlayBinding>& bindings,
        const SurfaceVisibilityRequest& visibility);
    bool SetVisibility(const SurfaceVisibilityRequest& request);
    void ApplyLayerVisibility();
    void ApplyObjectLayerVisibility();
    void ApplyFocusedObjectRange(
        const std::optional<std::pair<std::uint64_t, std::uint64_t>>& range, bool isolated);
    bool SetObjectSelection(const SurfaceObjectSelectionRequest& request);
    bool SetObjectPicking(bool enabled);
    InteractionResult OnObjectInput(const InteractionEvent& event);
    bool ClearResult();
    bool ClearResultBinding();
    DataBinding GetResultBinding() const;
    DataBinding GetResultBinding(std::string_view scope) const;
    void SetBindingProjection();
    bool SetDisplayProjection(bool preserveObjectSelection = false);
    void SetDisplayPending(bool pending, bool preserveSiblingHighlight = false) noexcept;
    void SetDisplayFailure(std::uint64_t requestId = 0);
    void SetSourceStale();
    void SetRequestComplete(SurfaceJobComplete complete);
    void SetRequestFailed(
        const RequestEntry& request,
        const SurfaceAlgorithmResult& result);
    DataSnapshot SetRequestSucceeded(
        const RequestEntry& request,
        SurfaceAlgorithmResult result,
        std::uint64_t requestId,SurfacePreparedMeshes meshes);

    SurfaceDeterminationConfig m_config;
    mutable std::mutex m_stateMutex;
    SurfaceDeterminationState m_state;
    SurfaceDeterminationState m_stateBeforeRequest;
    HostInternal::FeatureOperationState m_lastOperation;
    HostInternal::FeatureOperationState m_displayOperation;
    std::shared_ptr<FeatureViewDirectory> m_views;
    std::shared_ptr<TrustedDataPort> m_data;
    FeatureInternal::ResultScopes m_resultScopes;
    std::shared_ptr<FeatureHostControl> m_host;
    std::unique_ptr<SurfaceDeterminationService> m_service;
    SurfaceGenerationStore m_store;
    std::map<std::uint64_t, RequestEntry> m_requests;
    std::string m_activeScope;
    std::shared_ptr<const SurfaceGenerationSnapshot> m_preview;
    VtkImageGridSnapshot m_previewSource;
    std::vector<HostFeatureView> m_previewViews;
    VtkImageGridSnapshot m_activeSource;
    std::vector<std::string> m_retiredDisplayViews;
    std::vector<OverlayBinding> m_bindings,m_objectBindings;
    std::map<DataRevisionRef, FormalDisplay> m_formalDisplays;
    // View intent follows the generation across source switches and display teardown.
    // A stored empty vector is explicitly headless; an absent entry uses defaults.
    std::map<DataRevisionRef, std::vector<HostFeatureView>> m_formalViewIntents;
    // 预览轮廓按轴 0/1/2（LeftRight/FrontBack/TopDown）独立挂接，互不取消。
    std::array<ContourPlane,3> m_contourPlanes;
    // 轮廓失败回退的 ISO 估计按源修订缓存；三轴共享，最多估计一次。
    std::shared_ptr<ContourIsoShared> m_contourIsoShared;
    DataRevisionRef m_contourIsoSource;
    std::vector<std::unique_ptr<ContourJob>> m_retiredContourJobs;
    bool m_hasContourPreview = false;
    std::array<double, 6> m_contourBounds{ 0, 0, 0, 0, 0, 0 };
    std::unique_ptr<ObjectJob> m_objectJob;
    std::vector<std::unique_ptr<ObjectJob>> m_retiredObjectJobs;
    std::shared_ptr<const FeatureInternal::InputReads> m_objectReaders;
    // A rejected clear can retain readers after removing the visible generation.
    DataRevisionRef m_objectReaderRevision;
    std::shared_ptr<std::atomic<bool>> m_objectActive;
    std::shared_ptr<const SurfaceGenerationSnapshot> m_objectGeneration;
    VtkImageGridSnapshot m_objectSource;
    HostInternal::FeatureOperationState m_objectOperation;
    std::uint64_t m_objectIntent=0;
    std::shared_ptr<FeatureInternal::SpatialMeshCache> m_displayData;
    // I-16：历史显示代与按 generation 复用的显示缓存；只改显示，不改 m_store 的 active 绑定。
    std::shared_ptr<const SurfaceGenerationSnapshot> m_displayOverride;
    DataRevisionRef m_displayOverrideRevision;
    std::map<DataRevisionRef, std::shared_ptr<FeatureInternal::SpatialMeshCache>> m_displayCaches;
    std::vector<DataRevisionRef> m_displayCacheOrder;
    std::map<DataRevisionRef, DataRevisionRef> m_displayCacheSources;
    std::shared_ptr<SourceRetirementState> m_sourceRetirementState;
    DataObserverId m_sourceDataObserver = 0;
    bool m_sourceObserverAttached = false;
    std::map<DataEntityId, DataRevisionRef> m_sourceScopes;
    std::vector<DataEntityId> m_sourceRetirementRetry;
    std::set<DataRevisionRef> m_retiredSourceRevisions;
    bool m_pickBeforeOverride = false;
    bool m_hasPickBeforeOverride = false;
    std::shared_ptr<const FeatureInternal::SpatialMeshSource> m_previewDisplay;
    std::string m_previewDisplayError,m_displayPrepareError;
    std::thread::id m_ownerThread;
    std::uint64_t m_nextRequestId = 1;
    std::uint64_t m_latestRequestId = 0;
    std::uint64_t m_resultRevision = 0;
    DataBinding m_resultBinding;
    bool m_isDisplayPending = false;
    bool m_preserveSiblingHighlightPending = false;
    bool m_displayGateDirty = true;
    bool m_isAttached = false;
    bool m_isInputAttached=false;
    bool m_isClosing=false,m_pickOwnerActive=false;
    bool m_isDetaching = false;
    bool m_isStaleCleanupPending = false;
    std::shared_ptr<std::atomic<bool>> m_completeActive;
};

bool SurfaceDeterminationHostFeature::Impl::AttachHost(
    const HostFeatureContext& context)
{
    if (m_isAttached || !context.views || !context.data || !context.host
        || !GetConfigValid(m_config)) {
        return false;
    }
    try {
        const auto graph = context.data->GetDataGraph();
        if (!graph.view || (graph.view->GetDataFacets(surfaceGenerationType).empty()
            && !context.data->SetDataType(DataTypeDescriptor{
                surfaceGenerationType, { surfaceGenerationFacet },
                [](const IDataPayload& value, std::string&) {
                    const auto* payload = dynamic_cast<const SurfaceGenerationPayload*>(&value);
                    const auto generation = payload ? payload->GetGeneration() : nullptr;
                    return generation && generation->points && generation->triangleIndices
                        && generation->objects && GetDataRevisionRefValid(generation->sourceRevision);
                } }))) return false;
        m_retiredObjectJobs.reserve(objectJobLimit);
        m_service = std::make_unique<SurfaceDeterminationService>(
            [weakHost = std::weak_ptr<FeatureHostControl>(context.host)] {
                if (const auto host = weakHost.lock())
                    (void)host->SendWorkAvailable();
            });
        m_views = context.views;
        m_data = context.data;
        m_store.SetDataPort(m_data);
        m_host = context.host;
        m_ownerThread = std::this_thread::get_id();
        m_completeActive = std::make_shared<std::atomic<bool>>(true);
        m_lastOperation = {};
        m_displayOperation = {};
        m_isClosing=false;m_pickOwnerActive=false;
        HostInputBinding input;input.featureId=std::string(featureId);
        input.targetViews.viewRoles={HostRenderViewRole::Primary3D,HostRenderViewRole::Composite3D,
            HostRenderViewRole::TopDownSlice,HostRenderViewRole::FrontBackSlice,HostRenderViewRole::LeftRightSlice};
        InteractionActionInfo select;select.actionId="surface.object.select";select.ownerId=input.featureId;select.isCurrentToolCommand=true;
        InputBinding pointer{InputTriggerKind::PointerPress,InputMouseButton::Primary};pointer.requiredModifiers=2;pointer.forbiddenModifiers=5;
        select.bindings.push_back({std::string(SurfaceObjectBindingKeys::Select),pointer,true,{},input.featureId,{InputTriggerKind::PointerPress}});
        input.actions.push_back(std::move(select));
        const std::weak_ptr<std::atomic<bool>> active=m_completeActive;
        input.onAction=[this,active](std::string_view,const InteractionEvent& event,const std::optional<HostSemanticTarget>&){
            const auto token=active.lock();return token&&token->load()?OnObjectInput(event):InteractionResult{};};
        input.getIsActionAvailable=[this,active](std::string_view,const InteractionEvent&){
            const auto token=active.lock();if(!token||!token->load())return false;
            const auto state=GetState();return state.isObjectPickingEnabled&&state.isOverlayVisible&&state.stage==SurfaceDeterminationStage::Ready;};
        input.getIsCaptureActive=[](std::string_view){return false;};
        if(!m_host->AttachInput(std::move(input))) {
            RollbackFreshAttach();
            return false;
        }
        m_isInputAttached=true;
        // 5944fab0：输入挂接成功后注册源退役状态与数据变更观察者；观察者
        // 注册失败只降级为未挂接，不阻断本次 Attach。
        try {
            m_sourceRetirementState = std::make_shared<SourceRetirementState>();
            const auto state = m_sourceRetirementState;
            const std::weak_ptr<FeatureHostControl> weakHost = m_host;
            m_sourceDataObserver = m_data->AttachDataChange(
                [state, weakHost](const DataChangeSet& change) {
                    {
                        const std::lock_guard<std::mutex> lock(state->mutex);
                        if (state->isClosing) return;
                        for (const auto& scope : change.retiredScopes)
                            state->retiredScopes.push_back(scope);
                    }
                    try {
                        if (const auto host = weakHost.lock()) (void)host->SendWorkAvailable();
                    } catch (...) {}
                });
            m_sourceObserverAttached = m_sourceDataObserver != 0;
        } catch (...) {
            m_sourceObserverAttached = false;
        }
        // Commit only after every fallible attach step succeeded.
        m_isAttached=true;
        return true;
    }
    catch (...) {
        RollbackFreshAttach();
        return false;
    }
}

void SurfaceDeterminationHostFeature::Impl::RollbackFreshAttach() noexcept
{
    m_formalViewIntents.clear();
    SetDisplayPending(false);
    m_isAttached = false;
    m_isInputAttached = false;
    m_isClosing = false;
    m_isDetaching = false;
    m_pickOwnerActive = false;
    m_isStaleCleanupPending = false;
    if (m_completeActive) m_completeActive->store(false);
    m_completeActive.reset();
    // 5944fab0：先摘除数据变更观察者再释放 m_data；本函数 noexcept，
    // 任何异常只吞掉并继续清零，避免异常/半初始化残留。
    try {
        if (m_data && m_sourceDataObserver)
            (void)m_data->DetachDataChange(m_sourceDataObserver);
    } catch (...) {
    }
    m_sourceDataObserver = 0;
    m_sourceObserverAttached = false;
    try {
        if (m_sourceRetirementState) {
            const std::lock_guard<std::mutex> lock(m_sourceRetirementState->mutex);
            m_sourceRetirementState->isClosing = true;
            m_sourceRetirementState->retiredScopes.clear();
        }
    } catch (...) {
    }
    m_sourceRetirementState.reset();
    m_displayCacheSources.clear();
    m_service.reset();
    m_views.reset();
    m_data.reset();
    m_host.reset();
    // SetDataPort 内部加锁，noexcept 回滚路径上吞掉异常以保持终止安全。
    try {
        m_store.SetDataPort({});
    } catch (...) {
    }
    m_ownerThread = {};
    m_retiredObjectJobs.clear();
    m_objectJob.reset();
    m_objectReaders.reset();
    m_objectReaderRevision = {};
    m_objectActive.reset();
    m_objectGeneration.reset();
    m_objectSource = {};
    m_objectOperation = {};
    m_objectIntent = 0;
    m_lastOperation = {};
    m_displayOperation = {};
}

void SurfaceDeterminationHostFeature::Impl::ClearDisplayCaches()
{
    // detach/Stop 前统一收集所有仍被引用到的显示缓存（map/current/preview/object/bindings，
    // 含 slice selection 的独立高优先级 cache），按指针去重后 Clear()，再清成员引用。
    std::set<FeatureInternal::SpatialMeshCache*> seen;
    for(auto& item:m_displayCaches)if(item.second)seen.insert(item.second.get());
    if(m_displayData)seen.insert(m_displayData.get());
    const auto collectBindings=[&](const std::vector<OverlayBinding>& bindings){
        for(const auto& binding:bindings){
            if(auto mesh=std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))mesh->CollectDisplayCaches(seen);
            else if(auto slice=std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))slice->CollectDisplayCaches(seen);
        }
    };
    collectBindings(m_bindings);
    collectBindings(m_objectBindings);
    for (const auto& [revision, display] : m_formalDisplays) {
        if (display.cache) seen.insert(display.cache.get());
        collectBindings(display.bindings);
    }
    for(auto* cache:seen)cache->Clear();
    m_displayCaches.clear();
    m_displayCacheOrder.clear();
    m_displayCacheSources.clear();
    m_displayOverride.reset();
    m_displayOverrideRevision={};
    m_displayData.reset();
    m_hasPickBeforeOverride=false;
    m_pickBeforeOverride=false;
}

bool SurfaceDeterminationHostFeature::Impl::DetachHost()
{
    if (!m_isAttached) return true;
    if (!GetIsOwnerThread() || !m_service || m_isDetaching) return false;
    m_isDetaching = true;
    struct ResetDetaching final { bool& flag; ~ResetDetaching() { flag = false; } } reset{m_isDetaching};
    m_isClosing=true;
    if (m_completeActive) m_completeActive->store(false);
    {
        const std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.stage = SurfaceDeterminationStage::Stopping;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    // 实验 A：显示缓存持有的读票据在 detach 前清掉，再停服务。
    ClearDisplayCaches();
    // 停止已开始后保持 closing；失败只保留挂载身份供重试解绑，读队列不再接纳工作。
    const bool objectCleared = ClearObjectSelection();
    ReapObjectJobs();
    const bool stopped=m_service->Stop(deadline);
    ReapObjectJobs();
    const bool inputStopped=SetObjectPicking(false);
    // 仍在途时保留端口、读取租约和挂载身份，调用方可继续 tick 或重试 Detach。
    if (!stopped || !inputStopped || !objectCleared || !m_retiredObjectJobs.empty() || !ClearResult()) {
        RemoveContourPreview();
        m_isDetaching = false;
        return false;
    }
    if(m_isInputAttached&&!m_host->DetachInput(featureId)){RemoveContourPreview();m_isDetaching=false;return false;}
    m_isInputAttached=false;
    RemoveContourPreview();
    // 先把所有可能抛异常的收尾做完，再一次性移走 m_requests。任一步抛异常时
    // m_requests 完整保留、m_isAttached 仍为 true、ResetDetaching 复位
    // m_isDetaching，Host 重试 DetachHost() 会跳过 DetachInput 并幂等续做
    // 未完成清理；已成功的步骤（observer 摘除等）在重试时按零值跳过。
    if (m_data && m_sourceDataObserver)
        (void)m_data->DetachDataChange(m_sourceDataObserver);
    m_sourceDataObserver = 0;
    m_sourceObserverAttached = false;
    if (m_sourceRetirementState) {
        const std::lock_guard<std::mutex> lock(m_sourceRetirementState->mutex);
        m_sourceRetirementState->isClosing = true;
        m_sourceRetirementState->retiredScopes.clear();
    }
    m_sourceRetirementState.reset();
    m_store.SetDataPort({});
    SurfaceDeterminationState idle;
    idle.isOverlayVisible = m_config.isOverlayVisible;
    SetState(std::move(idle));

    // 两段式取消：先在完全不动 m_requests 的前提下预构造所有 Cancelled
    // 结果与回调槽位。任一步分配失败时 cancelled 自动析构，m_requests、
    // m_isAttached 与全部挂起回调 100% 原封保留，Host 可无损重试。
    struct PreparedCancel final {
        SurfaceDeterminationCallback callback;
        SurfaceDeterminationResult result;
    };
    std::vector<PreparedCancel> cancelled;
    cancelled.resize(m_requests.size());
    {
        const auto resultRevision = m_resultRevision;
        std::size_t index = 0;
        for (auto& item : m_requests) {
            auto& request = item.second;
            auto result = BuildResult(item.first, SurfaceResultStatus::Cancelled,
                SurfaceFailureReason::Cancelled, request.source && request.source->data
                    ? request.source->data->self : DataRevisionRef{}, resultRevision, 0, 0,
                "Surface request was cancelled by detach.");
            result.purpose = SurfaceContract::GetPurpose(request.params);
            result.resultScope = request.params.resultScope;
            cancelled[index++].result = std::move(result);
        }
    }

    // 预构造全部成功后进入无异常提交段：按原顺序以 noexcept 的
    // std::function::swap 移走回调，不再移动整个 std::map。
    std::size_t cancelIndex = 0;
    for (auto& item : m_requests) {
        cancelled[cancelIndex++].callback.swap(item.second.onComplete);
    }
    m_requests.clear();
    m_latestRequestId = 0;
    m_formalViewIntents.clear();
    SetDisplayPending(false);
    m_activeSource.reset(); m_retiredDisplayViews.clear();
    m_sourceScopes.clear();
    m_sourceRetirementRetry.clear();
    m_retiredSourceRevisions.clear();
    m_service.reset(); m_views.reset(); m_data.reset();
    m_host.reset(); m_ownerThread = {};
    m_isAttached = false; m_isDetaching = false; m_isStaleCleanupPending = false;
    // provider 注销必须在取消回调之前：回调可能把同一 Feature 挂到另一个
    // Host 或重入 Detach/Attach；晚注销会误删新登记并残留旧登记。
    // UnregisterOperationStateProvider 为 noexcept，且本段已无可抛步骤。
    if (m_registeredFeature && m_attachmentId != 0) {
        FeatureInternal::UnregisterOperationStateProvider(
            m_registeredFeature, m_attachmentId);
    }
    m_registeredFeature = nullptr;
    m_attachmentId = 0;
    // 解绑状态已提交，再在 owner 线程直接逐个发送；跳过 SendComplete 的
    // make_shared/闭包路径（Cancelled 时其语义等价于直接调用回调），
    // 并隔离用户回调自身异常。
    for (auto& item : cancelled) {
        if (!item.callback) continue;
        try {
            item.callback(std::move(item.result));
        } catch (...) {
        }
    }
    return true;
}

bool SurfaceDeterminationHostFeature::Impl::OnHostTick()
{
    if (!m_isAttached || m_isDetaching || !GetIsOwnerThread() || !m_service || !m_data) {
        return false;
    }
    ObserveGenerationSource(m_store.GetGeneration());
    ObserveGenerationSource(m_displayOverride);
    ObserveGenerationSource(GetPreviewSnapshot());
    ObserveGenerationSource(m_objectGeneration);
    if (m_activeSource && m_activeSource->data) ObserveSource(m_activeSource->data);
    ProcessRetiredSources();
    ReapObjectJobs();
    (void)PollContourJobs();
    if (m_isClosing) return false;
    PruneFormalDisplays();
    if (!m_retiredDisplayViews.empty() && PublishDisplayViews(m_retiredDisplayViews))
        m_retiredDisplayViews.clear();
    if (m_isStaleCleanupPending && RemoveDisplay()) {
        m_isStaleCleanupPending = false;
    }
    if (m_previewSource && (!GetSourceSame(m_previewSource) ||
                            (m_preview && !SurfaceContract::GetInputsCurrent(*m_data, m_data->GetDataGraph(),
                                                                             m_preview->inputs))))
        (void)ClearPreview();
    const auto activeGeneration = m_store.GetGeneration();
    if (m_activeSource &&
        (!GetSourceSame(m_activeSource) ||
         (activeGeneration &&
          !SurfaceContract::GetInputsCurrent(*m_data, m_data->GetDataGraph(), activeGeneration->inputs))))
    {
        SetSourceStale();
    }
    SetBindingProjection();
    if (!m_isAttached || m_isClosing || m_isDetaching || !m_service || !m_data) return false;
    ContinueObjectSelection();
    if(!m_isAttached || m_isClosing || m_isDetaching || !m_service)return false;
    for (auto& item : m_requests) {
        RequestEntry& request = item.second;
        if (!request.isSourceChanged && !GetRequestInputsSame(request))
        {
            request.isSourceChanged = true;
            m_service->StopRequest(item.first);
            // 完成时只更新该请求；不能清除另一个来源/作用域的正式结果。
        }
    }
    if (m_latestRequestId != 0) {
        const auto progress = m_service->GetProgress(m_latestRequestId);
        if (progress) SetRequestProgress(*progress);
    }
    for (std::size_t index = 0;
        index < completionBatchLimit; ++index) {
        if (!m_isAttached || !m_service) break;
        auto complete = m_service->GetComplete();
        if (!complete) break;
        SetRequestComplete(std::move(*complete));
    }
    // dirty/revision 门控：无变化的 tick 不进入逐 binding 的显示推进。
    bool needsDisplay = m_displayGateDirty || m_isDisplayPending;
    if (!needsDisplay) {
        const auto needsView = [](auto& bindings) {
            for (auto& binding : bindings) {
                FeatureInternal::SpatialMeshView* view = nullptr;
                if (auto mesh = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay)) view = &mesh->GetDisplay();
                else if (auto slice = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay)) view = &slice->GetDisplay();
                if (view && view->NeedsRefresh()) return true;
            }
            return false;
        };
        needsDisplay = needsView(m_bindings) || needsView(m_objectBindings)
            || std::any_of(m_formalDisplays.begin(), m_formalDisplays.end(),
                [&](const auto& entry) { return needsView(entry.second.bindings); });
    }
    if (!needsDisplay) return true;
    bool changed=false,displayComplete=!m_isDisplayPending,displayFailed=m_isDisplayPending&&!m_displayPrepareError.empty();
    std::uint64_t requested=0,loaded=0;std::string displayMessage=m_displayPrepareError;
    for(auto& binding:m_bindings) {
        FeatureInternal::SpatialMeshView* view=nullptr;
        if(auto mesh=std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))view=&mesh->GetDisplay();
        else if(auto slice=std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))view=&slice->GetDisplay();
        if(!view)continue;
        try {changed=view->Refresh()||changed;}catch(const std::exception& error){displayComplete=false;displayFailed=true;displayMessage=error.what();}
        const auto& progress=view->GetProgress();requested+=progress.requested;loaded+=progress.loaded;
        displayComplete=displayComplete&&progress.isComplete;displayFailed=displayFailed||progress.hasFailure;
        if(!progress.message.empty())displayMessage=progress.message;
    }
    {const std::lock_guard<std::mutex> lock(m_stateMutex);m_state.isDisplayComplete=displayComplete;m_state.hasDisplayFailure=displayFailed;
        m_state.displayRequestedBatches=requested;m_state.displayLoadedBatches=loaded;m_state.displayMessage=std::move(displayMessage);}
    try {
        for(auto& binding:m_objectBindings) {
            if(auto mesh=std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))changed=mesh->GetDisplay().Refresh()||changed;
            else if(auto slice=std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))changed=slice->GetDisplay().Refresh()||changed;
        }
    } catch (...) {
        if(!m_objectJob)throw;
        (void)ClearObjectSelection(SurfaceResultStatus::Failed,SurfaceFailureReason::DisplayFailed);
    }
    for (const auto& [revision, display] : m_formalDisplays) {
        for (const auto& binding : display.bindings) {
            try {
                if (auto mesh = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))
                    changed = mesh->GetDisplay().Refresh() || changed;
                else if (auto slice = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))
                    changed = slice->GetDisplay().Refresh() || changed;
            } catch (...) {
                // A sibling's display failure must not change the focused result's progress.
            }
        }
    }
    if(changed)(void)SendDisplayDelta();
    m_displayGateDirty = false;
    return true;
}

SurfaceDeterminationAdmission
SurfaceDeterminationHostFeature::Impl::SendRequest(
    SurfaceDeterminationRequest request,
    SurfaceDeterminationCallback onComplete)
{
    SurfaceDeterminationAdmission admission;
    if (!m_isAttached || !GetIsOwnerThread() || !m_service) {
        admission.status = SurfaceAdmissionStatus::Unavailable;
        return admission;
    }
    if (m_isDetaching||m_isClosing) {
        admission.status = SurfaceAdmissionStatus::Stopping;
        return admission;
    }
    SetBindingProjection();
    if (!m_isAttached || !m_service || !m_data || !m_host) {
        admission.status = SurfaceAdmissionStatus::Unavailable;
        return admission;
    }
    if (m_isDetaching || m_isClosing) {
        admission.status = SurfaceAdmissionStatus::Stopping;
        return admission;
    }

    if(const auto* select=std::get_if<SurfaceObjectSelectionRequest>(&request)) {
        const auto displayed=GetDisplayGeneration();
        if(!GetTargetsUsed(select->targetViews)&&displayed&&displayed->dataRevision==select->generation) {
            if(!ClearObjectSelection()||!SetObjectSelection(*select))return admission;
            const auto id=GetNextRequestId();const auto state=GetState();
            auto result=BuildResult(id,SurfaceResultStatus::Succeeded,SurfaceFailureReason::None,state.sourceRevision,
                state.resultRevision,state.pointCount,state.objectCount,"Surface object selection updated.");
            result.dataRevision=select->generation;SendObjectComplete(std::move(onComplete),std::move(result));
            return {SurfaceAdmissionStatus::Accepted,id};
        }
        if(!select->objectIndex) {
            const auto id=GetNextRequestId();
            auto result=BuildResult(id,SurfaceResultStatus::Succeeded,SurfaceFailureReason::None,{},m_resultRevision,0,0,"Surface object highlight cleared.");
            if(!ClearObjectSelection())return admission;
            admission={SurfaceAdmissionStatus::Accepted,id};
            SendObjectComplete(std::move(onComplete),std::move(result));
            return admission;
        }
        if(!GetTargetsUsed(select->targetViews))return admission;
        const auto generation=m_store.GetGeneration(select->generation);
        if(!generation || !generation->objects || *select->objectIndex>=generation->objects->size())return admission;
        const auto object=(*generation->objects)[*select->objectIndex];if(object.objectIndex!=*select->objectIndex)return admission;
        const auto graph = m_data->GetDataGraph();
        const auto source=m_data->GetImageGrid(graph,generation->sourceRevision);
        const auto primary=m_data->GetPrimaryImage();
        if(!primary || !primary->data || primary->data->self!=generation->sourceRevision || !source || !GetSourceSame(source)){admission.status=SurfaceAdmissionStatus::Unavailable;return admission;}
        auto targets=select->targetViews;if(!GetTargetsUsed(targets))targets.viewRoles={HostRenderViewRole::Primary3D};
        auto views=GetTargetViews(targets);if(views.empty())return admission;
        ReapObjectJobs();
        const auto running = m_retiredObjectJobs.size() + (m_objectJob && !PollObjectJob(*m_objectJob) ? 1U : 0U);
        if (running >= objectJobLimit) { admission.status = SurfaceAdmissionStatus::Busy; return admission; }
        auto readers = FeatureInternal::StartInputReads(graph,
            std::vector<DataRevisionRef>{generation->sourceRevision, generation->dataRevision, generation->meshRevision},
            "surface-object-reader");
        if (!readers) { admission.status = SurfaceAdmissionStatus::Unavailable; return admission; }
        const auto intention=m_objectIntent+1;
        if(!ClearObjectSelection())return admission;
        // 清除旧高亮的回调可能解绑；重新核对，不能在重入后使用失效的 Host。
        if(m_objectIntent!=intention || !m_isAttached || m_isDetaching || m_isClosing || !m_host || !GetSourceSame(source))return admission;
        auto job=std::make_unique<ObjectJob>();job->id=GetNextRequestId();job->generation=generation;
        job->object=object;job->source=source;job->views=std::move(views);job->callback=std::move(onComplete);
        job->readers = std::make_shared<const FeatureInternal::InputReads>(std::move(*readers));
        const auto active = job->active;
        HostInternal::FeatureOperationState operation;
        try {
            // 全部可能分配的状态先准备好；线程启动后只做无失败的 owner 接管。
            operation.operation = {std::string(featureId), m_host->GetAttachmentId(), job->id};
            operation.status = HostInternal::FeatureRunStatus::Running; operation.stateRevision = 1;
            operation.inputs = {{"source-volume", generation->sourceRevision}, {"generation", generation->dataRevision}, {"mesh", generation->meshRevision}};
            job->operation = operation.operation;
            job->result = BuildResult(job->id, SurfaceResultStatus::Failed, SurfaceFailureReason::DisplayFailed,
                generation->sourceRevision, generation->resultRevision, object.pointCount, 1, "Surface object highlight failed.");
            job->result.dataRevision = generation->dataRevision;
            job->result.meshRevision = generation->meshRevision;
            job->successMessage = "Surface object range highlighted without re-extraction.";
            job->cancellationMessage = "Surface object highlight was cancelled.";
            std::packaged_task<std::shared_ptr<const FeatureInternal::SpatialMeshSource>()> task([generation, object, active] {
                const auto stopped = [active] { return !active->load(); };
                const auto mesh = BuildSurfaceObjectMesh(*generation, object, stopped);
                return mesh ? FeatureInternal::SpatialMeshSource::Build(mesh, stopped) : nullptr;
            });
            job->future = task.get_future();
            job->worker = std::thread([task = std::move(task), running = job.get(),
                host = std::weak_ptr<FeatureHostControl>(m_host)]() mutable {
                try { task(); } catch (...) {} // 计算异常由 packaged_task 保存，退出前仍完成收尾通知。
                running->isFinishing.store(true, std::memory_order_release);
                try { if (const auto owner = host.lock()) (void)owner->SendWorkAvailable(); } catch (...) {}
            });
        }
        catch (...) { admission.status = SurfaceAdmissionStatus::Unavailable; return admission; }
        admission = {SurfaceAdmissionStatus::Accepted, job->id};
        m_objectOperation = std::move(operation);
        m_objectJob = std::move(job);
        try { (void)m_host->SendWorkAvailable(); } catch (...) {}
        return admission;
    }
    if (const auto* start = std::get_if<SurfaceStartRequest>(&request)) {
        auto params = start->start.value_or(m_config.defaultStart);
        if (params.businessMode != SurfaceBusinessMode::Production) {
            admission.status = SurfaceAdmissionStatus::UnsupportedMode;
            return admission;
        }
        if (!SurfaceContract::GetInputValid(params)) return admission;
        auto targetViews = GetTargetViews(params.targetViews);
        if (GetTargetsUsed(params.targetViews) && targetViews.empty()) return admission;
        if (params.sourcePolicy == DataPublishPolicy::AllowHistoricalResult
            && (!params.sourceVolume || GetTargetsUsed(params.targetViews)
                || SurfaceContract::GetPurpose(params) != SurfaceTaskPurpose::Determine)) return admission;
        auto source = m_data ? (params.sourceVolume
            ? m_data->GetImageGrid(m_data->GetDataGraph(), *params.sourceVolume)
            : m_data->GetPrimaryImage()) : nullptr;
        if (!source || !source->image || !source->data
            || !GetSourceSame(source, params.sourcePolicy)) {
            admission.status = SurfaceAdmissionStatus::Unavailable;
            return admission;
        }
        const auto graph = m_data->GetDataGraph();
        SurfaceAlgorithmInputs inputs;
        if (params.analysisRoi) {
            const auto resolved = m_data->GetRoi(graph, *params.analysisRoi, source->data->self);
            if (resolved.error != RoiError::None || !resolved.roi) return admission;
            inputs.roi = resolved.roi;
            if (!GetRoiCurrent(inputs.roi, params.sourcePolicy)) return admission;
        }
        // 样本 ROI 与 analysisRoi 一样只来自数据图；任一不可用即拒绝，不回退全卷估计。
        const auto resolveSampleRoi = [&](const std::optional<DataRevisionRef>& ref,
                                          RoiReadSnapshot& snapshot) {
            if (!ref) return true;
            const auto resolved = m_data->GetRoi(graph, *ref, source->data->self);
            if (resolved.error != RoiError::None || !resolved.roi) return false;
            snapshot = resolved.roi;
            return GetRoiCurrent(snapshot, params.sourcePolicy);
        };
        if (!resolveSampleRoi(params.backgroundSampleRoi, inputs.backgroundSampleRoi)
            || !resolveSampleRoi(params.materialSampleRoi, inputs.materialSampleRoi)) {
            admission.status = SurfaceAdmissionStatus::InvalidRequest;
            return admission;
        }
        if(params.parentGeneration){inputs.parent=m_store.GetGeneration(*params.parentGeneration);
            const auto data=m_data->GetData(graph,*params.parentGeneration);
            const auto* payload=data?dynamic_cast<const SurfaceGenerationPayload*>(data->payload.get()):nullptr;
            if(payload)inputs.parentStorage=payload->GetStorage();
            if(!inputs.parent || inputs.parent->sourceRevision!=source->data->self || inputs.parent->algorithmRevision!=surfaceAlgorithmRevision
                || SurfaceRecipeCodec::BuildText(params)!=SurfaceRecipeCodec::BuildText(inputs.parent->requestedParams)
                // 样本 ROI 不在配方文本中，必须逐修订对齐才能复用父结果。
                || inputs.parent->requestedParams.backgroundSampleRoi!=params.backgroundSampleRoi
                || inputs.parent->requestedParams.materialSampleRoi!=params.materialSampleRoi)return admission;
            const auto parent=m_data->GetData(graph,inputs.parent->dataRevision);
            const auto mesh=m_data->GetData(graph,inputs.parent->meshRevision);
            const auto* parentPayload=parent?dynamic_cast<const SurfaceGenerationPayload*>(parent->payload.get()):nullptr;
            if(parentPayload)inputs.parentDisplay=parentPayload->GetDisplaySource();
            inputs.parentMesh=mesh?std::dynamic_pointer_cast<const SurfaceMeshPayload>(mesh->payload):nullptr;
            if(!inputs.parentMesh)return admission;
        }
        if (SurfaceDeterminationAlgorithm::GetInputFailure(source, params, inputs) !=
            SurfaceFailureReason::None)
            return admission;
        params.sourceVolume = source->data->self;
        params.purpose = SurfaceContract::GetPurpose(params);
        const std::uint64_t requestId = GetNextRequestId();
        const bool isFirstRequest = m_requests.empty();
        auto requestItem = m_requests.end();
        try {
            std::vector<DataRevisionRef> readRefs{source->data->self};
            if(inputs.parent){readRefs.push_back(inputs.parent->dataRevision);readRefs.push_back(inputs.parent->meshRevision);}
            const auto addReadRoi = [&](const RoiReadSnapshot& roi) {
                if (!roi) return;
                readRefs.push_back(roi->GetRevision());
                const auto dependencies=roi->GetDependencies();
                readRefs.insert(readRefs.end(),dependencies.begin(),dependencies.end());
            };
            addReadRoi(inputs.roi);
            addReadRoi(inputs.backgroundSampleRoi);
            addReadRoi(inputs.materialSampleRoi);
            auto readers=FeatureInternal::StartInputReads(graph,readRefs,"surface-determination-reader");
            if (!readers) return admission;
            const auto inputReads=std::make_shared<const FeatureInternal::InputReads>(std::move(*readers));
            struct ReadSource { VtkImageGridSnapshot source; std::shared_ptr<const FeatureInternal::InputReads> readers; };
            const auto readSource=std::make_shared<const ReadSource>(ReadSource{source,inputReads});
            const VtkImageGridSnapshot workerSource(readSource,source.get());
            const auto inserted = m_requests.emplace(
                requestId,
                RequestEntry{
                    source,
                    targetViews,
                    std::move(onComplete),
                    false,
                    GetResultBinding(params.resultScope),
                    m_completeActive
                });
            if (!inserted.second) return admission;
            requestItem = inserted.first;
            requestItem->second.params = params;
            requestItem->second.inputs = inputs;
            requestItem->second.readers = inputReads;
            admission.status = m_service->Start(workerSource, params, WorkLimit(m_config.maxWorkingBytes), requestId, inputs);
        }
        catch (...) {
            if (requestItem != m_requests.end()) {
                m_requests.erase(requestItem);
            }
            admission.status = SurfaceAdmissionStatus::Unavailable;
            return admission;
        }
        if (admission.status != SurfaceAdmissionStatus::Accepted) {
            m_requests.erase(requestItem);
            return admission;
        }
        admission.requestId = requestId;
        for (auto& item : m_requests) if (item.first != requestId
            && item.second.params.resultScope == params.resultScope
            && item.second.params.purpose == params.purpose) item.second.isSuperseded = true;
        requestItem->second.operation.operation = {
            std::string(featureId), m_host->GetAttachmentId(), requestId };
        requestItem->second.operation.inputs = { { "source-volume", source->data->self } };
        const auto addOperationRoi = [&](const char* role, const RoiReadSnapshot& roi) {
            if (!roi) return;
            auto& operationInputs = requestItem->second.operation.inputs;
            operationInputs.push_back({role, roi->GetRevision()});
            std::size_t index = 0;
            for (const auto& ref : roi->GetDependencies())
                if (ref != roi->GetRevision() && ref != source->data->self)
                    operationInputs.push_back({std::string(role) + ".input-" + std::to_string(index++), ref});
        };
        addOperationRoi("analysis-roi", inputs.roi);
        // 样本 ROI 进入 generationInputs 图边：结果只在其冻结样本仍可用时可重算。
        addOperationRoi("background-sample-roi", inputs.backgroundSampleRoi);
        addOperationRoi("material-sample-roi", inputs.materialSampleRoi);
        if(inputs.parent){requestItem->second.operation.inputs.push_back({"measurement-parent",inputs.parent->dataRevision});requestItem->second.operation.inputs.push_back({"measurement-parent.mesh",inputs.parent->meshRevision});}
        requestItem->second.operation.status = HostInternal::FeatureRunStatus::Preparing;
        requestItem->second.operation.stateRevision = 1;
        m_latestRequestId = requestId;
        SetRequestRunning(
            requestId,
            requestItem->second.source->data->self,
            isFirstRequest);
        return admission;
    }

    if (const auto* stop = std::get_if<SurfaceStopRequest>(&request)) {
        const std::uint64_t targetRequestId = stop->targetRequestId == 0
            ? m_latestRequestId : stop->targetRequestId;
        if (targetRequestId == 0
            || m_requests.find(targetRequestId) == m_requests.end()) {
            return admission;
        }
        if (!m_service->StopRequest(targetRequestId)) return admission;
        const std::uint64_t controlRequestId = GetNextRequestId();
        admission = { SurfaceAdmissionStatus::Accepted, controlRequestId };
        if (targetRequestId == m_latestRequestId) {
            const std::lock_guard<std::mutex> lock(m_stateMutex);
            m_state.stage = SurfaceDeterminationStage::Stopping;
        }
        const auto state = GetState();
        SendComplete(
            std::move(onComplete),
            BuildResult(
                controlRequestId,
                SurfaceResultStatus::Succeeded,
                SurfaceFailureReason::None,
                state.sourceRevision,
                m_resultRevision,
                state.pointCount,
                state.objectCount,
                "Surface stop was requested."));
        return admission;
    }

    if(const auto* mode=std::get_if<SurfaceObjectPickModeRequest>(&request)) {
        if(!SetObjectPicking(mode->isEnabled))return admission;
        const auto id=GetNextRequestId();const auto state=GetState();
        SendComplete(std::move(onComplete),BuildResult(id,SurfaceResultStatus::Succeeded,SurfaceFailureReason::None,
            state.sourceRevision,state.resultRevision,state.pointCount,state.objectCount,"Surface object picking mode updated."));return {SurfaceAdmissionStatus::Accepted,id};
    }
    if (const auto* contour = std::get_if<SurfaceContourPreviewRequest>(&request)) {
        const std::uint64_t contourId = GetNextRequestId();
        if (!SetContourPreview(*contour)) return { SurfaceAdmissionStatus::InvalidRequest, 0 };
        const auto state = GetState();
        SendComplete(std::move(onComplete), BuildResult(contourId, SurfaceResultStatus::Succeeded,
            SurfaceFailureReason::None, contour->source, state.resultRevision,
            state.pointCount, state.objectCount, "Surface contour preview updated."));
        return { SurfaceAdmissionStatus::Accepted, contourId };
    }
    // 预览清理只动预览/显示，不碰正式计算；必须在 Busy 门之前，保证正式在途切页也能清预览。
    if (std::holds_alternative<SurfaceClearPreviewRequest>(request) && ClearPreview()) {
        const std::uint64_t clearId = GetNextRequestId();
        const auto state = GetState();
        SendComplete(std::move(onComplete), BuildResult(clearId, SurfaceResultStatus::Succeeded,
            SurfaceFailureReason::None, state.sourceRevision, state.resultRevision,
            state.pointCount, state.objectCount, "Surface preview cleared."));
        return { SurfaceAdmissionStatus::Accepted, clearId };
    }
    if (m_service->GetIsBusy() || !m_requests.empty()) {
        admission.status = SurfaceAdmissionStatus::Busy;
        return admission;
    }
    const std::uint64_t requestId = GetNextRequestId();
    const auto* visibility = std::get_if<SurfaceVisibilityRequest>(&request);
    if (visibility && SetVisibility(*visibility)) {
        admission = { SurfaceAdmissionStatus::Accepted, requestId };
    }
    else if (std::holds_alternative<SurfaceClearRequest>(request) && ClearResult()) {
        admission = { SurfaceAdmissionStatus::Accepted, requestId };
    }
    if (admission.status == SurfaceAdmissionStatus::Accepted) {
        const auto state = GetState();
        SendComplete(
            std::move(onComplete),
            BuildResult(
                requestId,
                SurfaceResultStatus::Succeeded,
                SurfaceFailureReason::None,
                state.sourceRevision,
                state.resultRevision,
                state.pointCount,
                state.objectCount,
                "Surface control request succeeded."));
    }
    return admission;
}

SurfaceDeterminationState
SurfaceDeterminationHostFeature::Impl::GetState() const
{
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state;
}

std::shared_ptr<const SurfaceGenerationSnapshot>
SurfaceDeterminationHostFeature::Impl::GetSurfaceSnapshot() const
{
    return m_store.GetCurrentGeneration();
}

bool SurfaceDeterminationHostFeature::Impl::GetIsOwnerThread() const noexcept
{
    return m_ownerThread == std::this_thread::get_id();
}

std::uint64_t
SurfaceDeterminationHostFeature::Impl::GetNextRequestId() noexcept
{
    const std::uint64_t requestId = m_nextRequestId++;
    if (m_nextRequestId == 0) m_nextRequestId = 1;
    return requestId == 0 ? m_nextRequestId++ : requestId;
}

bool SurfaceDeterminationHostFeature::Impl::GetRoiCurrent(const RoiReadSnapshot& roi, const DataPublishPolicy policy) const
{
    if (!roi) return true;
    if (!m_data) return false;
    const auto graph=m_data->GetDataGraph();
    auto dependencies = roi->GetDependencies();
    dependencies.push_back(roi->GetRevision());
    for (const auto& ref:dependencies) {
        if (!m_data->GetData(graph, ref)) return false;

    }
    return true;
}

bool SurfaceDeterminationHostFeature::Impl::GetSourceSame(
    const VtkImageGridSnapshot& source, const DataPublishPolicy policy) const
{
    if (!m_data || !source || !source->data) return false;
    const auto graph = m_data->GetDataGraph();
    if (policy == DataPublishPolicy::AllowHistoricalResult)
        return bool(m_data->GetData(graph, source->data->self));
    return SurfaceContract::GetSourceCurrent(*m_data, graph, source->data->self, source->binding);
}

std::size_t SurfaceDeterminationHostFeature::Impl::GetRetainedBytes() const
{
    std::size_t bytes = 0;
    const auto active = m_store.GetGeneration();
    for (const auto &generation : {active, m_preview})
        if (generation)
        {
            const auto add = [&](std::size_t count, std::size_t width) {
                if (count > (SIZE_MAX - bytes) / width)
                {
                    bytes = SIZE_MAX;
                    return;
                }
                bytes += count * width;
            };
            // 驻留字节由仓内源类型精确核算；未知源按逻辑字节保守估计。
            if (generation->points)
                add(FeatureInternal::GetResidentBytes(*generation->points),1);
            if (generation->triangleIndices)
                add(FeatureInternal::GetResidentBytes(*generation->triangleIndices),1);
            if (generation->triangleValidity)
                add(FeatureInternal::GetResidentBytes(*generation->triangleValidity),1);
            if (generation->objects)
                add(FeatureInternal::GetResidentBytes(*generation->objects),1);
            if(generation->selection)add(FeatureInternal::GetResidentBytes(*generation->selection),1);
            // VTK 连接数组另计固定映射窗口，属性与点共享正式文件来源。
            add(8*1024*1024,1);
        }
    return bytes;
}

bool SurfaceDeterminationHostFeature::Impl::GetRequestInputsSame(const RequestEntry &request) const
{
    if (!GetSourceSame(request.source, request.params.sourcePolicy)
        || !GetRoiCurrent(request.inputs.roi, request.params.sourcePolicy)
        || !GetRoiCurrent(request.inputs.backgroundSampleRoi, request.params.sourcePolicy)
        || !GetRoiCurrent(request.inputs.materialSampleRoi, request.params.sourcePolicy))
        return false;
    if(request.inputs.parent){const auto graph=m_data->GetDataGraph();if(!m_data->GetData(graph,request.inputs.parent->dataRevision) || !m_data->GetData(graph,request.inputs.parent->meshRevision))return false;}
    return true;
}

void SurfaceDeterminationHostFeature::Impl::ObserveSource(const DataSnapshot& source)
{
    if (!source || !GetDataEntityIdValid(source->lifetimeScope)) return;
    m_sourceScopes[source->lifetimeScope] = source->self;
}

void SurfaceDeterminationHostFeature::Impl::ObserveGenerationSource(
    const std::shared_ptr<const SurfaceGenerationSnapshot>& generation)
{
    if (!generation || !m_data) return;
    const auto graph = m_data->GetDataGraph();
    ObserveSource(m_data->GetData(graph, generation->sourceRevision));
}

void SurfaceDeterminationHostFeature::Impl::ProcessRetiredSources()
{
    if (!m_data || m_isDetaching) return;
    std::vector<DataEntityId> pending;
    if (m_sourceRetirementState) {
        std::lock_guard<std::mutex> lock(m_sourceRetirementState->mutex);
        if (!m_sourceRetirementState->isClosing)
            pending.swap(m_sourceRetirementState->retiredScopes);
    }
    if (!m_sourceRetirementRetry.empty()) {
        pending.insert(pending.end(), m_sourceRetirementRetry.begin(), m_sourceRetirementRetry.end());
        m_sourceRetirementRetry.clear();
    }
    if (!m_sourceObserverAttached) {
        // 注册失败兜底：owner thread 按源 scope/代查图，发现失配也走同一选择性清理。
        const auto graph = m_data->GetDataGraph();
        for (const auto& entry : m_sourceScopes) {
            const auto value = m_data->GetData(graph, entry.second);
            const auto lifetime = FeatureInternal::GetLifetimeState(*m_data, entry.first);
            if (!value || lifetime.status != DataLifetimeStatus::Published)
                pending.push_back(entry.first);
        }
        for (const auto& entry : m_displayCacheSources)
            if (!m_data->GetData(graph, entry.second))
                m_retiredSourceRevisions.insert(entry.second);
    }
    if (!pending.empty()) ClearRetiredSources(pending);
}

void SurfaceDeterminationHostFeature::Impl::ClearRetiredSources(
    const std::vector<DataEntityId>& retiredScopes)
{
    if (!m_data || retiredScopes.empty()) return;
    std::set<DataRevisionRef> retiredSources = m_retiredSourceRevisions;
    for (const auto& scope : retiredScopes) {
        const auto found = m_sourceScopes.find(scope);
        if (found != m_sourceScopes.end()) retiredSources.insert(found->second);
    }
    if (retiredSources.empty()) return;
    m_retiredSourceRevisions.insert(retiredSources.begin(), retiredSources.end());

    const auto display = GetDisplayGeneration();
    const bool isDisplayRetired =
        display && retiredSources.count(display->sourceRevision) != 0;
    const auto preview = GetPreviewSnapshot();
    const bool isPreviewRetired = preview
        && retiredSources.count(preview->sourceRevision) != 0;
    const bool isObjectRetired = m_objectGeneration
        && retiredSources.count(m_objectGeneration->sourceRevision) != 0;
    const bool isActiveRetired = m_activeSource && m_activeSource->data
        && retiredSources.count(m_activeSource->data->self) != 0;

    std::vector<DataRevisionRef> retiredCacheKeys;
    std::set<FeatureInternal::SpatialMeshCache*> retiredCaches;
    for (const auto& entry : m_displayCaches) {
        const auto source = m_displayCacheSources.find(entry.first);
        if (source == m_displayCacheSources.end()
            || !retiredSources.count(source->second)) continue;
        retiredCacheKeys.push_back(entry.first);
        if (entry.second) retiredCaches.insert(entry.second.get());
    }
    if (isDisplayRetired && m_displayData) retiredCaches.insert(m_displayData.get());
    // 同步清理 order/source 中可能已无 map 条目的 A 身份，避免 order 残留。
    for (auto it = m_displayCacheSources.begin(); it != m_displayCacheSources.end();) {
        if (retiredSources.count(it->second)) {
            if (std::find(retiredCacheKeys.begin(), retiredCacheKeys.end(), it->first)
                == retiredCacheKeys.end()) retiredCacheKeys.push_back(it->first);
            it = m_displayCacheSources.erase(it);
        } else ++it;
    }

    // 先记下命中身份，再清源字段；overlay 仍引用的 cache 也纳入本批 Clear。
    std::set<FeatureInternal::SpatialMeshCache*> boundCaches;
    const auto collectBindings = [&boundCaches](const std::vector<OverlayBinding>& bindings) {
        for (const auto& binding : bindings) {
            if (auto mesh = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))
                mesh->CollectDisplayCaches(boundCaches);
            else if (auto slice = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))
                slice->CollectDisplayCaches(boundCaches);
        }
    };
    collectBindings(m_bindings);
    collectBindings(m_objectBindings);
    if (isDisplayRetired)
        for (auto* cache : boundCaches)
            if (cache) retiredCaches.insert(cache);

    for (auto* cache : retiredCaches) if (cache) cache->Clear();
    for (const auto& key : retiredCacheKeys) {
        m_displayCaches.erase(key);
        m_displayCacheSources.erase(key);
    }
    m_displayCacheOrder.erase(std::remove_if(
        m_displayCacheOrder.begin(), m_displayCacheOrder.end(),
        [&retiredCacheKeys](const DataRevisionRef& key) {
            return std::find(retiredCacheKeys.begin(), retiredCacheKeys.end(), key)
                != retiredCacheKeys.end();
        }), m_displayCacheOrder.end());

    // 2D contour preview 不经过图正式 generation；按每轴 sourceRevision 命中 A 时
    // 只取消/移除该轴，保留其它源的轴与轮廓。
    std::vector<std::string> retiredContourViews;
    for (int axis = 0; axis < 3; ++axis) {
        auto& plane = m_contourPlanes[axis];
        const bool isDisplayRetired = GetDataRevisionRefValid(plane.sourceRevision)
            && retiredSources.count(plane.sourceRevision) != 0;
        const bool isJobRetired = plane.job
            && retiredSources.count(plane.job->sourceRevision) != 0;
        if (!isDisplayRetired && !isJobRetired) continue;
        if (isDisplayRetired && plane.binding)
            retiredContourViews.push_back(plane.binding->viewId);
        // 只清已显示的 A；若同轴还有 pending B job，保留其 generation/job。
        if (isDisplayRetired) ClearContourDisplay(axis);
        // 只取消命中 A 的 pending job；不整轴清掉 B 的显示。
        if (isJobRetired) CancelContourJob(axis);
    }
    if (!retiredContourViews.empty()) (void)SendContourDelta(retiredContourViews);
    bool removedDisplay = isDisplayRetired;
    if (isDisplayRetired) {
        RemoveBindings(m_bindings);
        m_displayData.reset();
    }
    for (auto it = m_formalDisplays.begin(); it != m_formalDisplays.end();) {
        if (!retiredSources.count(it->second.source)) {
            ++it;
            continue;
        }
        if (it->second.cache) it->second.cache->Clear();
        removedDisplay = removedDisplay || !it->second.bindings.empty();
        RemoveBindings(it->second.bindings);
        it = m_formalDisplays.erase(it);
    }
    if (removedDisplay) SyncContourActiveViews();
    if (isPreviewRetired) {
        const std::lock_guard<std::mutex> lock(m_stateMutex);
        m_preview.reset();
        m_previewDisplay.reset();
        m_previewSource.reset();
        m_previewViews.clear();
    }
    if (isObjectRetired) (void)ClearObjectSelection();
    if (m_displayOverride && retiredSources.count(m_displayOverride->sourceRevision)) {
        m_displayOverride.reset();
        m_displayOverrideRevision = {};
        m_hasPickBeforeOverride = false;
        m_pickBeforeOverride = false;
    }
    const auto generation = m_store.GetGeneration();
    if (generation && retiredSources.count(generation->sourceRevision))
        m_store.ClearGeneration();
    if (isActiveRetired) {
        m_activeSource.reset();
    }
    for (auto it = m_sourceScopes.begin(); it != m_sourceScopes.end();) {
        if (retiredSources.count(it->second)) it = m_sourceScopes.erase(it);
        else ++it;
    }
    m_resultScopes.Collect(*m_data);
}

SurfacePointDiagnostic SurfaceDeterminationHostFeature::Impl::GetPointDiagnostic(
    const DataRevisionRef revision, const std::uint64_t pointIndex) const
{
    const auto generation = m_store.GetGeneration(revision);
    if (!m_data || !generation || !generation->points || pointIndex >= generation->points->size())
    {
        SurfacePointDiagnostic result;
        result.message = "Surface generation or point is unavailable.";
        return result;
    }
    if (generation->algorithmRevision != surfaceAlgorithmRevision)
    {
        SurfacePointDiagnostic result;
        result.message = "Surface algorithm revision is incompatible with diagnostic replay.";
        return result;
    }
    const auto graph = m_data->GetDataGraph();
    SurfaceAlgorithmInputs inputs;
    if (generation->resolvedParams.analysisRoi)
        inputs.roi = m_data->GetRoi(graph, *generation->resolvedParams.analysisRoi,
                                  generation->sourceRevision).roi;
    if (generation->resolvedParams.backgroundSampleRoi)
        inputs.backgroundSampleRoi = m_data->GetRoi(graph,
            *generation->resolvedParams.backgroundSampleRoi, generation->sourceRevision).roi;
    if (generation->resolvedParams.materialSampleRoi)
        inputs.materialSampleRoi = m_data->GetRoi(graph,
            *generation->resolvedParams.materialSampleRoi, generation->sourceRevision).roi;
    return SurfaceDeterminationAlgorithm::GetPointDiagnostic(
        m_data->GetImageGrid(graph, generation->sourceRevision), generation->resolvedParams,
        (*generation->points)[static_cast<std::size_t>(pointIndex)], inputs);
}

SurfaceRestoreState SurfaceDeterminationHostFeature::Impl::GetResultValidity(
    const DataRevisionRef revision) const
{
    SurfaceRestoreState state;
    const auto generation = m_store.GetGeneration(revision);
    if (!m_data || !generation)
    {
        state.message = "Surface result is unavailable.";
        return state;
    }
    state.inputs = generation->inputs;
    const auto graph = m_data->GetDataGraph();
    const auto mesh = m_data->GetData(graph, generation->meshRevision);
    const auto *payload = mesh ? dynamic_cast<const SurfaceMeshPayload *>(mesh->payload.get()) : nullptr;
    state.canDisplay = payload && payload->GetValid();
    if (!state.canDisplay)
    {
        state.message = "Surface mesh is unavailable.";
        return state;
    }
    if (generation->algorithmRevision != surfaceAlgorithmRevision ||
        !SurfaceRecipeCodec::GetError(generation->resolvedParams).empty())
    {
        state.status = SurfaceRestoreStatus::IncompatibleRecipe;
        state.message = "Surface recipe requires explicit version migration.";
        return state;
    }
    if (!m_data->GetData(graph, generation->sourceRevision))
    {
        state.status = SurfaceRestoreStatus::MissingInput;
        state.message = "The frozen source volume is unavailable.";
        return state;
    }
    for (const auto &input : state.inputs)
        if (!m_data->GetData(graph, input.source))
        {
            state.status = SurfaceRestoreStatus::MissingInput;
            state.message = "A frozen surface input is unavailable.";
            return state;
        }
    SurfaceAlgorithmInputs inputs;
    if (generation->resolvedParams.analysisRoi)
        inputs.roi = m_data->GetRoi(graph, *generation->resolvedParams.analysisRoi,
                                  generation->sourceRevision).roi;
    if (generation->resolvedParams.backgroundSampleRoi)
        inputs.backgroundSampleRoi = m_data->GetRoi(graph,
            *generation->resolvedParams.backgroundSampleRoi, generation->sourceRevision).roi;
    if (generation->resolvedParams.materialSampleRoi)
        inputs.materialSampleRoi = m_data->GetRoi(graph,
            *generation->resolvedParams.materialSampleRoi, generation->sourceRevision).roi;
    if ((generation->resolvedParams.analysisRoi && !inputs.roi)
        || (generation->resolvedParams.backgroundSampleRoi && !inputs.backgroundSampleRoi)
        || (generation->resolvedParams.materialSampleRoi && !inputs.materialSampleRoi))
    {
        state.status = SurfaceRestoreStatus::MissingInput;
        state.message = "A recipe input is unavailable.";
        return state;
    }
    const auto source = m_data->GetImageGrid(graph, generation->sourceRevision);
    const auto *image = source && source->data
                            ? dynamic_cast<const ImageGrid3DPayload *>(source->data->payload.get())
                            : nullptr;
    if (!image || image->GetGeometry().coordinateFrame != generation->coordinateFrame ||
        payload->GetCoordinateFrame() != generation->coordinateFrame ||
        generation->resolvedParams.sourceVolume != generation->sourceRevision ||
        SurfaceDeterminationAlgorithm::GetInputFailure(source, generation->resolvedParams, inputs) !=
            SurfaceFailureReason::None)
    {
        state.status = SurfaceRestoreStatus::IncompatibleRecipe;
        state.message = "Surface recipe references, input geometry or coordinate frame are inconsistent.";
        return state;
    }
    state.canRecompute = true;
    const bool current = SurfaceContract::GetSourceCurrent(*m_data, graph, generation->sourceRevision,
                                                           generation->sourceBinding) &&
                         SurfaceContract::GetInputsCurrent(*m_data, graph, state.inputs);
    state.status = current ? SurfaceRestoreStatus::Current : SurfaceRestoreStatus::Historical;
    state.canMeasure =
        current && generation->points &&
        std::any_of(generation->points->begin(), generation->points->end(), [&](const auto &point) {
            return SurfaceContract::GetPointValid(point, generation->method);
        });
    state.message = current ? "Surface inputs are current; measurement requires valid point and face quality."
                            : "Surface inputs are historical; recomputation uses explicit frozen inputs.";
    return state;
}

std::vector<HostFeatureView>
SurfaceDeterminationHostFeature::Impl::GetTargetViews(
    const HostViewTargets& targets) const
{
    auto views = m_views
        ? m_views->GetViews(targets)
        : std::vector<HostFeatureView>{};
    if (views.empty()
        || !std::all_of(
            views.begin(), views.end(),
            [](const HostFeatureView& view) {
                return !view.id.empty() && GetRoleSupported(view.role);
            })) {
        return {};
    }
    std::sort(views.begin(), views.end(), [](const auto& left, const auto& right) {
        return left.id < right.id;
    });
    views.erase(
        std::unique(
            views.begin(), views.end(),
            [](const auto& left, const auto& right) {
                return left.id == right.id;
            }),
        views.end());
    return views;
}

std::vector<std::string>
SurfaceDeterminationHostFeature::Impl::GetViewIds(
    const std::vector<HostFeatureView>& views)
{
    std::vector<std::string> viewIds;
    viewIds.reserve(views.size());
    for (const HostFeatureView& view : views) viewIds.push_back(view.id);
    return viewIds;
}

void SurfaceDeterminationHostFeature::Impl::SetState(
    SurfaceDeterminationState state)
{
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    m_state = std::move(state);
}

void SurfaceDeterminationHostFeature::Impl::SetRequestRunning(
    const std::uint64_t requestId,
    const DataRevisionRef sourceRevision,
    const bool isFirstRequest)
{
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    (void)isFirstRequest; // 只在正式结果采用/绑定投影时更新恢复状态。
    m_state.stage = SurfaceDeterminationStage::Preparing;
    m_state.failureReason = SurfaceFailureReason::None;
    m_state.requestId = requestId;
    m_state.sourceRevision = sourceRevision;
    m_state.progress01 = 0.0;
    m_state.errorMessage.clear();
}

void SurfaceDeterminationHostFeature::Impl::SetRequestProgress(
    const SurfaceRequestProgress& progress)
{
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    if (m_state.requestId != m_latestRequestId) return;
    m_state.stage = progress.stage;
    m_state.progress01 = std::min(progress.progress01, 0.999);
}

void SurfaceDeterminationHostFeature::Impl::SendComplete(
    SurfaceDeterminationCallback callback,
    SurfaceDeterminationResult result,
    const DataBindingRevision bindingRevision,
    std::shared_ptr<std::atomic<bool>> requestActive) const noexcept
{
    if (!callback) return;
    try {
        const auto active = requestActive ? std::move(requestActive) : m_completeActive;
        const std::weak_ptr<TrustedDataPort> data = m_data;
        const auto pending = std::make_shared<SurfaceDeterminationResult>(std::move(result));
        const auto once = std::make_shared<std::atomic<bool>>(false);
        const auto send = [active, data, pending, once, bindingRevision, callback = std::move(callback)]() mutable {
            if (once->exchange(true)) return;
            if (pending->status == SurfaceResultStatus::Succeeded) {
                if (!active || !active->load()) {
                    pending->status = SurfaceResultStatus::Cancelled;
                    pending->failureReason = SurfaceFailureReason::Cancelled;
                }
                else if (!pending->isPublished && GetDataRevisionRefValid(pending->sourceRevision)) {
                    const auto port = data.lock();
                    const auto graph = port ? port->GetDataGraph() : DataGraphSnapshot{};
                    const auto binding = port && bindingRevision != 0
                        ? port->GetDataBinding(graph, primaryVolumeBinding) : std::optional<DataBinding>{};
                    if (!port || !SurfaceContract::GetSourceCurrent(*port, graph, pending->sourceRevision)
                        || (bindingRevision != 0 && (!binding || binding->revision != bindingRevision
                            || binding->target != pending->sourceRevision))) {
                        pending->status = SurfaceResultStatus::Failed;
                        pending->failureReason = SurfaceFailureReason::SourceChanged;
                    }
                }
            }
            try { callback(std::move(*pending)); } catch (...) {}
        };
        if (!m_host || !m_host->SendOwnerComplete(send)) {
            if (pending->status == SurfaceResultStatus::Succeeded) {
                pending->status = SurfaceResultStatus::Cancelled;
                pending->failureReason = SurfaceFailureReason::Cancelled;
            }
            auto fallback = send;
            fallback();
        }
    }
    catch (...) {
    }
}

bool SurfaceDeterminationHostFeature::Impl::BuildBindings(
    std::shared_ptr<FeatureInternal::SpatialMeshCache> displayData,
    const std::vector<HostFeatureView>& views,
    const VtkImageGridSnapshot& source,
    std::vector<OverlayBinding>& bindings, bool isPreview)
{
    if (!displayData || !source || !source->image || !m_views) return false;
    bindings.reserve(views.size());
    for (const HostFeatureView& view : views) {
        auto service = m_views->GetOverlayPort(view.id);
        auto overlay = service
            ? CreateOverlay(view.role, isPreview) : nullptr;
        if (!service || !overlay) {
            RemoveBindings(bindings);
            return false;
        }
        const std::weak_ptr<FeatureHostControl> weakHost=m_host;
        auto notify=[weakHost]{if(const auto host=weakHost.lock())host->SendWorkAvailable();};
        if(auto mesh=std::dynamic_pointer_cast<SurfaceOverlayStrategy>(overlay))mesh->SetDisplayCache(displayData,128,notify);
        else if(auto slice=std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(overlay))slice->SetDisplayCache(displayData,128,notify);
        else {RemoveBindings(bindings);return false;}
        OverlayBinding binding{ service, overlay, view.id };
        bool isAttached = false;
        try { isAttached = service->AttachOverlay(overlay); }
        catch (...) {}
        if (!isAttached) {
            service->RemoveOverlay(overlay);
            RemoveBindings(bindings);
            return false;
        }
        bindings.push_back(std::move(binding));
    }
    return true;
}

void SurfaceDeterminationHostFeature::Impl::RemoveBindings(
    std::vector<OverlayBinding>& bindings) noexcept
{
    for (auto item = bindings.rbegin(); item != bindings.rend(); ++item) {
        if (item->service && item->overlay) {
            item->service->RemoveOverlay(item->overlay);
        }
    }
    bindings.clear();
}

bool SurfaceDeterminationHostFeature::Impl::PollObjectJob(ObjectJob& job)
{
    if (!job.worker.joinable()) return true;
    // future 的零时等待仍会取得内部锁，ready 也不包含通知和捕获资源的销毁。
    // 句柄只由本 owner 持有；零超时确认线程退出后，join/get 不再等待任何业务工作。
    if (WaitForSingleObject(job.worker.native_handle(), 0) != WAIT_OBJECT_0) {
        // 唯一终末通知可能先于退出被消费；仅在收尾阶段补排，计算期间不轮询。
        if (job.isFinishing.load(std::memory_order_acquire) && m_host)
            try { (void)m_host->SendWorkAvailable(); } catch (...) {}
        return false;
    }
    job.worker.join();
    return true;
}

void SurfaceDeterminationHostFeature::Impl::ReapObjectJobs()
{
    // 集合最多 objectJobLimit 项；只消费已退出线程，VTK 快照和候选均在 owner 上释放。
    for (auto item = m_retiredObjectJobs.begin(); item != m_retiredObjectJobs.end();) {
        if (!PollObjectJob(**item)) {
            ++item;
            continue;
        }
        try { if ((*item)->future.valid()) (void)(*item)->future.get(); } catch (...) {}
        item = m_retiredObjectJobs.erase(item);
    }
}

bool SurfaceDeterminationHostFeature::Impl::OwnsObjectHighlight(DataRevisionRef revision) const
{
    return GetDataRevisionRefValid(revision) && (m_objectReaderRevision == revision
        || (m_objectGeneration && m_objectGeneration->dataRevision == revision)
        || (m_objectJob && m_objectJob->generation && m_objectJob->generation->dataRevision == revision));
}

bool SurfaceDeterminationHostFeature::Impl::ClearObjectSelection(
    SurfaceResultStatus status, SurfaceFailureReason reason, const bool isSceneApplied)
{
    ++m_objectIntent;
    SurfaceDeterminationCallback callback;
    SurfaceDeterminationResult result;
    if (m_objectJob) {
        auto job=std::move(m_objectJob);
        job->active->store(false);
        result=std::move(job->result);result.status=status;result.failureReason=reason;
        if(status==SurfaceResultStatus::Cancelled) {
            result.message.swap(job->cancellationMessage);result.pointCount=0;result.objectCount=0;
        }
        callback=std::move(job->callback);
        // Attach 已预留两个槽；既有准入上限保证接管不分配，不能在局部任务析构中等 worker。
        m_retiredObjectJobs.push_back(std::move(job));
    }
    if (m_objectActive) m_objectActive->store(false);
    // 保留原绑定的 viewId/source 直到清除投影接纳；失败时下一次 Clear 仍能完整重试。
    for(auto item=m_objectBindings.rbegin();item!=m_objectBindings.rend();++item)
        if(item->service&&item->overlay)item->service->RemoveOverlay(item->overlay);
    m_objectGeneration.reset();
    m_objectOperation.status=status==SurfaceResultStatus::Failed?HostInternal::FeatureRunStatus::Failed:HostInternal::FeatureRunStatus::Cancelled;
    ++m_objectOperation.stateRevision;
    // Host Stop 先关闭普通帧准入，再解绑 Feature；关闭路径只释放本地显示资源。
    // 正常 Clear 仍须提交清除投影，失败则保留原身份供重试。
    bool updated=isSceneApplied||m_isClosing||SendDisplayDelta();
    try {
        if (!isSceneApplied && m_host && (m_bindings.empty() || !m_objectBindings.empty()))
            updated = m_host->SetActiveViews(GetBoundViewIds()) && updated;
    } catch (...) { updated=false; }
    if(updated) {
        m_objectBindings.clear();m_objectSource.reset();m_objectReaders.reset();m_objectActive.reset();
        m_objectReaderRevision = {};
    }
    try { ReapObjectJobs(); } catch (...) { updated=false; }
    // 不分配完成闭包；回调可查询、请求、清除或重试解绑，之后不再访问旧成员状态。
    SendObjectComplete(std::move(callback),std::move(result));
    return updated;
}
bool SurfaceDeterminationHostFeature::Impl::GetObjectApplied(const ObjectJob& job) const
{
    const auto host=m_host;
    if(!host||job.views.empty())return false;
    for(const auto& view:job.views) {
        const auto target=host->GetDisplayTarget(view.id,"surface-object");
        if(!target||target->display.data!=job.result.meshRevision||!(target->display.operation==job.operation))return false;
    }
    return true;
}
void SurfaceDeterminationHostFeature::Impl::ContinueObjectSelection()
{
    std::unique_ptr<ObjectJob> job;
    const auto intention=m_objectIntent;
    const auto completeLocal=[&](SurfaceResultStatus status,SurfaceFailureReason reason) {
        job->result.status=status;job->result.failureReason=reason;
        if(status==SurfaceResultStatus::Cancelled) {
            job->result.message.swap(job->cancellationMessage);job->result.pointCount=0;job->result.objectCount=0;
        }
        job->readers.reset();job->source.reset();job->generation.reset();
        SendObjectComplete(std::move(job->callback),std::move(job->result));
    };
    try {
        const auto primary=m_data->GetPrimaryImage();
        const auto same=[&](const VtkImageGridSnapshot& source) {
            return primary&&primary->data&&source&&source->data
                &&primary->data->self==source->data->self&&GetSourceSame(source);
        };
        if(m_objectSource&&!same(m_objectSource)){(void)ClearObjectSelection();return;}
        if(!m_objectJob)return;
        if(!same(m_objectJob->source)){(void)ClearObjectSelection();return;}
        if(m_objectJob->isPrepared) {
            // 查询也可抛出或重入；局部始终持有已退出的任务及 callback。
            job=std::move(m_objectJob);
            const bool applied=GetObjectApplied(*job);
            if(intention!=m_objectIntent){completeLocal(SurfaceResultStatus::Cancelled,SurfaceFailureReason::Cancelled);return;}
            if(!applied){m_objectJob=std::move(job);return;}
            m_objectOperation.status=HostInternal::FeatureRunStatus::Succeeded;m_objectOperation.progress=1.;++m_objectOperation.stateRevision;
            job->result.message.swap(job->successMessage);
            completeLocal(SurfaceResultStatus::Succeeded,SurfaceFailureReason::None);
            return;
        }
        if(!PollObjectJob(*m_objectJob))return;
        job=std::move(m_objectJob);
        const auto source = job->future.get();
        const auto display = source
            ? std::make_shared<FeatureInternal::SpatialMeshCache>(source, m_service->GetReadQueue(), 128) : nullptr;
        bool adopted=false;
        if(display) {
            m_objectGeneration = job->generation;
            m_objectSource = job->source;
            m_objectReaders = job->readers;
            m_objectReaderRevision = job->generation->dataRevision;
            m_objectActive = job->active;
            m_objectOperation.status = HostInternal::FeatureRunStatus::Preparing;
            ++m_objectOperation.stateRevision;
            if(BuildBindings(display,job->views,job->source,m_objectBindings,true)) {
                ApplyObjectLayerVisibility();
                adopted=m_host->SetActiveViews(GetBoundViewIds())&&intention==m_objectIntent&&SendDisplayDelta();
            }
        }
        if(intention!=m_objectIntent){completeLocal(SurfaceResultStatus::Cancelled,SurfaceFailureReason::Cancelled);return;}
        if(!adopted) {
            m_objectJob=std::move(job);
            (void)ClearObjectSelection(SurfaceResultStatus::Failed,SurfaceFailureReason::DisplayFailed);
            return;
        }
        // 不再构造捕获 views/operation 的 std::function；展示身份留在任务已有字段。
        job->isPrepared=true;m_objectJob=std::move(job);
        try { if(m_host)(void)m_host->SendWorkAvailable(); } catch (...) {}
    }
    catch (...) {
        const auto original=std::current_exception();
        if(job&&intention!=m_objectIntent){completeLocal(SurfaceResultStatus::Cancelled,SurfaceFailureReason::Cancelled);return;}
        auto* failed=job?job.get():m_objectJob.get();
        if(!failed)std::rethrow_exception(original);
        // 尽力保留原诊断；说明分配失败仍使用接纳前准备的失败结果，不让二次异常丢掉 callback。
        try { std::rethrow_exception(original); }
        catch(const std::exception& error){try{failed->result.message=error.what();}catch(...){}}
        catch(...){}
        if(job)m_objectJob=std::move(job);
        (void)ClearObjectSelection(SurfaceResultStatus::Failed,SurfaceFailureReason::DisplayFailed);
    }
}
bool SurfaceDeterminationHostFeature::Impl::RemoveDisplay(const bool preserveObjectSelection)
{
    if (!preserveObjectSelection) (void)ClearObjectSelection();
    (void)SetObjectPicking(false);
    std::vector<std::string> changedViews;
    for (const auto& binding : m_bindings) changedViews.push_back(binding.viewId);
    RemoveBindings(m_bindings);
    m_displayData.reset();
    if (!m_host) return true;
    const bool updated = m_host->SetActiveViews(GetBoundViewIds());
    return updated && (m_isClosing || changedViews.empty() || SendDisplayDelta(changedViews));
}

SurfaceDeterminationHostFeature::Impl::FormalDisplay&
SurfaceDeterminationHostFeature::Impl::GetOrCreateFormalDisplay(
    const SurfaceGenerationSnapshot& generation, const bool initialVisibility)
{
    auto [it, inserted] = m_formalDisplays.try_emplace(generation.dataRevision);
    auto& display = it->second;
    if (inserted) {
        display.visibility = { initialVisibility, true, true, generation.dataRevision };
        display.source = generation.sourceRevision;
        display.mesh = generation.meshRevision;
    }
    if (display.operation.operation.requestId == 0) {
        HostInternal::FeatureOperationState operation;
        operation.operation = { std::string(featureId), m_host->GetAttachmentId(), GetNextRequestId() };
        operation.stateRevision = 1;
        operation.status = HostInternal::FeatureRunStatus::Succeeded;
        operation.progress = 1.0;
        operation.inputs = generation.inputs;
        operation.outputs = { generation.meshRevision, generation.dataRevision };
        display.operation = std::move(operation);
    }
    return display;
}

std::vector<HostFeatureView> SurfaceDeterminationHostFeature::Impl::GetFormalViews(DataRevisionRef revision) const
{
    if (const auto recorded = m_formalViewIntents.find(revision); recorded != m_formalViewIntents.end())
        return recorded->second;
    auto targets = m_config.defaultStart.targetViews;
    if (!GetTargetsUsed(targets)) targets.viewRoles = { HostRenderViewRole::Primary3D };
    return GetTargetViews(targets);
}

bool SurfaceDeterminationHostFeature::Impl::PublishDisplayHide(std::vector<OverlayBinding>& bindings,
    const bool hideHighlight, std::vector<OverlayBinding>& removed)
{
    std::vector<std::string> changedViews;
    for (const auto& binding : bindings) changedViews.push_back(binding.viewId);
    std::vector<OverlayBinding> objects;
    if (hideHighlight) {
        for (const auto& binding : m_objectBindings) changedViews.push_back(binding.viewId);
        objects.swap(m_objectBindings);
    }
    removed.swap(bindings);
    // Publish the proposal with both roles absent. Until accepted, the original actors and Reader stay alive.
    const bool accepted = PublishDisplayViews(changedViews);
    if (hideHighlight) objects.swap(m_objectBindings);
    if (!accepted) {
        removed.swap(bindings);
        (void)PublishDisplayViews(changedViews);
    }
    return accepted;
}

bool SurfaceDeterminationHostFeature::Impl::PublishDisplayViews(
    const std::vector<std::string>& changedViews) noexcept
{
    try {
        return m_host && m_host->SetActiveViews(GetBoundViewIds()) && SendDisplayDelta(changedViews);
    } catch (...) {
        return false;
    }
}

void SurfaceDeterminationHostFeature::Impl::DiscardDisplayCache(DataRevisionRef revision)
{
    const auto cached = m_displayCaches.find(revision);
    if (cached != m_displayCaches.end()) {
        cached->second->Clear();
        m_displayCaches.erase(cached);
    }
    m_displayCacheSources.erase(revision);
    m_displayCacheOrder.erase(std::remove(m_displayCacheOrder.begin(), m_displayCacheOrder.end(), revision),
        m_displayCacheOrder.end());
}

void SurfaceDeterminationHostFeature::Impl::SetFocusedVisibility(const SurfaceVisibilityRequest& visibility)
{
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    for (auto* state : { &m_state, &m_stateBeforeRequest }) {
        state->isOverlayVisible = visibility.isVisible;
        state->is3DVisible = visibility.is3DVisible.value_or(state->is3DVisible);
        state->isSliceVisible = visibility.isSliceVisible.value_or(state->isSliceVisible);
    }
}

bool SurfaceDeterminationHostFeature::Impl::PreserveFocusedDisplay(const bool clearObjectSelection)
{
    const auto generation = GetDisplayGeneration();
    if (clearObjectSelection) (void)ClearObjectSelection();
    // An object completion can reenter before the focus handoff.
    if (!m_isAttached || m_isClosing || m_isDetaching || GetDisplayGeneration() != generation)
        return false;
    const auto state = GetState();
    (void)SetObjectPicking(false);
    if (generation && generation->purpose == SurfaceTaskPurpose::Determine) {
        auto& display = GetOrCreateFormalDisplay(*generation, state.isOverlayVisible);
        display.visibility = { state.isOverlayVisible, state.is3DVisible, state.isSliceVisible,
            generation->dataRevision };
        if (state.selectedObject) ApplyFocusedObjectRange({}, false);
        if (m_displayOperation.operation.requestId != 0) display.operation = std::move(m_displayOperation);
        display.cache = std::move(m_displayData);
        display.bindings = std::move(m_bindings);
    } else {
        RemoveBindings(m_bindings);
        m_displayData.reset();
    }
    m_displayOperation = {};
    return true;
}

void SurfaceDeterminationHostFeature::Impl::PruneFormalDisplays()
{
    const auto primary = m_data->GetPrimaryImage();
    const auto graph = m_data->GetDataGraph();
    if (!graph.view) return;
    for (auto it = m_formalViewIntents.begin(); it != m_formalViewIntents.end();) {
        if (!m_data->GetData(graph, it->first))
            it = m_formalViewIntents.erase(it);
        else ++it;
    }
    if (m_formalDisplays.empty()) return;
    const auto focused = GetDisplayGeneration();
    const auto source = m_activeSource ? m_activeSource : primary;
    std::vector<std::string> changedViews;
    for (auto it = m_formalDisplays.begin(); it != m_formalDisplays.end();) {
        const auto& display = it->second;
        const bool exists = m_data->GetData(graph, it->first) && m_data->GetData(graph, display.mesh);
        if (exists && ((focused && focused->dataRevision == it->first)
            || (source && source->data && source->data->self == display.source))) {
            ++it;
            continue;
        }
        for (const auto& binding : display.bindings) changedViews.push_back(binding.viewId);
        if (display.cache) display.cache->Clear();
        DiscardDisplayCache(it->first);
        RemoveBindings(it->second.bindings);
        it = m_formalDisplays.erase(it);
    }
    if (!changedViews.empty()) {
        (void)m_host->SetActiveViews(GetBoundViewIds());
        (void)SendDisplayDelta(changedViews);
    }
}

std::optional<SurfaceVisibilityRequest>
SurfaceDeterminationHostFeature::Impl::GetGenerationVisibility(const DataRevisionRef revision) const
{
    if (!GetIsOwnerThread() || !m_isAttached) return std::nullopt;
    const auto generation = GetSurfaceSnapshot(revision);
    if (!generation || generation->purpose != SurfaceTaskPurpose::Determine) return std::nullopt;
    const auto it = m_formalDisplays.find(revision);
    if (it == m_formalDisplays.end()) return SurfaceVisibilityRequest{ false, true, true, revision };
    auto visibility = it->second.visibility;
    const auto focused = GetDisplayGeneration();
    visibility.isVisible = visibility.isVisible && (!it->second.bindings.empty()
        || (focused && focused->dataRevision == revision && !m_bindings.empty()));
    return visibility;
}

bool SurfaceDeterminationHostFeature::Impl::HasVisibleFormalDisplay() const
{
    const auto focused = GetDisplayGeneration();
    return std::any_of(m_formalDisplays.begin(), m_formalDisplays.end(), [&](const auto& entry) {
        const auto& visibility = entry.second.visibility;
        const bool isBound = !entry.second.bindings.empty()
            || (focused && focused->dataRevision == entry.first && !m_bindings.empty());
        return isBound && visibility.isVisible && (visibility.is3DVisible.value_or(true)
            || visibility.isSliceVisible.value_or(true));
    });
}

std::shared_ptr<const SurfaceGenerationSnapshot>
SurfaceDeterminationHostFeature::Impl::GetDisplayGeneration() const
{
    // 历史显示代优先；预览只在其后，避免过期预览压过用户选择。
    if (m_displayOverride) return m_displayOverride;
    const auto preview = GetPreviewSnapshot();
    return preview ? preview : m_store.GetGeneration();
}

bool SurfaceDeterminationHostFeature::Impl::SetDisplayedGeneration(const DataRevisionRef revision)
{
    if (!m_isAttached || m_isDetaching || m_isClosing || !m_data || !GetIsOwnerThread()) return false;
    // 进入前快照：任何投影失败都回滚 override/拾取/对象选择，避免“调用方看到 blocked、产品显示却已清空”。
    const auto previousOverride = m_displayOverride;
    const auto previousOverrideRevision = m_displayOverrideRevision;
    const bool previousHasPick = m_hasPickBeforeOverride;
    const bool previousPick = m_pickBeforeOverride;
    const auto previousActiveSource = m_activeSource;
    const auto previousResultBinding = m_resultBinding;
    const auto previousState = GetState();
    const auto previousOperation = m_displayOperation;
    const auto project = [this] {
        try { return SetDisplayProjection(); }
        catch (...) { return false; }
    };
    const auto restorePrevious=[&](bool wasVisible){
        if (wasVisible) {
            if (!PreserveFocusedDisplay()) return false;
        } else {
            (void)RemoveDisplay();
        }
        m_displayOverride = previousOverride;
        m_displayOverrideRevision = previousOverrideRevision;
        m_hasPickBeforeOverride = previousHasPick;
        m_pickBeforeOverride = previousPick;
        // 无 active 分支会重建投影源/视图/绑定；拒绝时必须回到调用前状态。
        m_activeSource = previousActiveSource;
        m_resultBinding = previousResultBinding;
        m_displayOperation = previousOperation;
        SetFocusedVisibility({ previousState.isOverlayVisible, previousState.is3DVisible, previousState.isSliceVisible });
        SetDisplayPending(!project());
        if (m_isDisplayPending) return false;
        // 投影恢复后再恢复拾取与对象选择；对象选择仅在仍属于当前显示代时可恢复。
        if (previousState.isObjectPickingEnabled) (void)SetObjectPicking(true);
        if (previousState.selectedObject && GetDataRevisionRefValid(previousState.selectionGeneration))
            (void)SetObjectSelection({previousState.selectionGeneration, previousState.selectedObject,
                previousState.isSelectionIsolated});
        return true;
    };
    if (!GetDataRevisionRefValid(revision)) {
        if (!m_displayOverride) return !m_isDisplayPending;
        const auto active = m_store.GetGeneration();
        const auto visibility = active ? GetGenerationVisibility(active->dataRevision) : std::nullopt;
        if (!PreserveFocusedDisplay()) return false;
        m_displayOverride.reset();
        m_displayOverrideRevision = {};
        if (project()) {
            SetDisplayPending(false);
            // 回 active 成功后才提交拾取恢复；对象选择按设计清空，不在此恢复。
            if (m_hasPickBeforeOverride && m_pickBeforeOverride)
                (void)SetObjectPicking(true);
            m_hasPickBeforeOverride = false;
            m_pickBeforeOverride = false;
            return true;
        }
        (void)restorePrevious(visibility && visibility->isVisible);
        return false;
    }
    // 计算/预览在途或显示准备未收口时不切换；由调用方给用户 reason。
    if (!m_requests.empty() || m_isDisplayPending) return false;
    const auto active = m_store.GetGeneration();
    if (active && active->purpose != SurfaceTaskPurpose::Determine) return false;
    if (active && revision == active->dataRevision) return SetDisplayedGeneration(DataRevisionRef{});
    if (m_displayOverrideRevision == revision) return true;
    const auto graph = m_data->GetDataGraph();
    const auto snapshot = m_data->GetData(graph, revision);
    const auto* payload = snapshot
        ? dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()) : nullptr;
    const auto generation = payload ? payload->GetGeneration() : nullptr;
    if (!generation || generation->purpose != SurfaceTaskPurpose::Determine
        || generation->resultScope != m_activeScope || !generation->triangleIndices) return false;
    if (active) {
        // 同源限制：跨源历史的 2D 截线缺少当前 source grid，保守拒绝。
        if (!(generation->sourceRevision == active->sourceRevision)) return false;
    } else {
        // L3：清除正式表面后仍可切换历史显示。没有 active 代时按“历史源是否仍是当前输入”
        // 校验（与 active 存在时比较 sourceRevision 同口径），并重建显示投影所需的活动源与视图；
        // active 绑定保持为空，重新生成仍走正常请求路径。
        const auto currentSource = m_data->GetPrimaryImage();
        if (!currentSource || !currentSource->data
            || currentSource->data->self != generation->sourceRevision) return false;
        // m_resultBinding 是“已投影业务意图”的比较基准。只有确认业务绑定为空（清除墓碑）
        // 才能同步；若外部已激活新 target 而 OnHostTick 尚未投影，先拒绝本次历史切换，
        // 由既有 SetBindingProjection 接管，不能把未应用 target 记成已应用。
        const auto binding = GetResultBinding();
        if (binding.target) return false;
        // active 已清空：用当前输入重建投影源，后续 tick 的同源性检查也用它。
        m_activeSource = currentSource;
        m_resultBinding = binding;
    }
    if (!m_hasPickBeforeOverride) {
        m_pickBeforeOverride = GetState().isObjectPickingEnabled;
        m_hasPickBeforeOverride = true;
    }
    const auto visibility = GetGenerationVisibility(revision);
    if (!PreserveFocusedDisplay()) return false;
    m_displayOverride = generation;
    m_displayOverrideRevision = revision;
    if (project()) {
        SetDisplayPending(false);
        return true;
    }
    (void)restorePrevious(visibility && visibility->isVisible);
    return false;
}

std::optional<std::uint64_t> SurfaceDeterminationHostFeature::Impl::GetSurfaceDisplayOrdinal(
    const DataRevisionRef revision) const
{
    if(!m_data||!GetDataRevisionRefValid(revision))return std::nullopt;
    const auto graph=m_data->GetDataGraph();
    const auto snapshot=m_data->GetData(graph,revision);
    const auto* payload=snapshot
        ?dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()):nullptr;
    if(!payload)return std::nullopt;
    const auto ordinal=payload->GetSurfaceOrdinal();
    return ordinal?std::optional<std::uint64_t>(ordinal):std::nullopt;
}
bool SurfaceDeterminationHostFeature::Impl::SendDisplayDelta(
    const std::vector<std::string>& changedViews)
{
    try {
        if (changedViews.empty() && m_bindings.empty() && m_objectBindings.empty()
            && std::none_of(m_formalDisplays.begin(), m_formalDisplays.end(),
                [](const auto& entry) { return !entry.second.bindings.empty(); })) return true;
        if (!m_host || !m_data) return false;
        const auto generation = GetDisplayGeneration();
        const bool isPreview = generation && generation->purpose == SurfaceTaskPurpose::Preview;
        const auto source = !m_bindings.empty() ? (isPreview ? m_previewSource : m_activeSource)
            : m_objectGeneration ? m_objectSource : m_activeSource ? m_activeSource : m_data->GetPrimaryImage();
        if (!source || !source->data) return false;
        FeatureSceneDelta delta;
        delta.requestId = GetNextRequestId();
        delta.priority = FeatureScenePriority::Scene;
        delta.scope = FeatureSceneScope::RequiredAllViews;
        delta.inputStamp = { source->data->self };
        delta.viewIds = changedViews;
        delta.hasDisplayUpdate = true;
        delta.inputs = { { "source-volume", source->data->self } };
        const auto appendViews = [&](const std::vector<OverlayBinding>& bindings) {
            for (const auto& binding : bindings) delta.viewIds.push_back(binding.viewId);
        };
        appendViews(m_bindings);
        appendViews(m_objectBindings); // Preserve the view when clearing an object display.
        if (generation && !isPreview && !m_bindings.empty()) {
            delta.inputs.push_back({ "mesh", generation->meshRevision });
            for (const auto& binding : m_bindings)
                delta.displays.push_back({ binding.viewId, std::string(featureId), "surface",
                    generation->meshRevision, m_displayOperation.operation });
        }
        for (const auto& [revision, display] : m_formalDisplays) {
            if (display.bindings.empty() || display.source != source->data->self) continue;
            appendViews(display.bindings);
            if (isPreview) continue;
            const auto id = "surface-" + std::to_string(display.operation.operation.requestId);
            delta.inputs.push_back({ id, display.mesh });
            for (const auto& binding : display.bindings)
                delta.displays.push_back({ binding.viewId, std::string(featureId), id,
                    display.mesh, display.operation.operation });
        }
        if (m_objectGeneration && !m_objectBindings.empty()) {
            delta.inputs.push_back({"object-generation",m_objectGeneration->dataRevision});
            delta.inputs.push_back({"object-mesh",m_objectGeneration->meshRevision});
            for (const auto& binding : m_objectBindings)
                delta.displays.push_back({binding.viewId,std::string(featureId),"surface-object",
                    m_objectGeneration->meshRevision,m_objectOperation.operation});
        }
        std::sort(delta.viewIds.begin(), delta.viewIds.end());
        delta.viewIds.erase(std::unique(delta.viewIds.begin(), delta.viewIds.end()), delta.viewIds.end());
        return delta.viewIds.empty() || m_host->SendSceneDelta(std::move(delta));
    }
    catch (...) { return false; }
}

std::vector<HostInternal::FeatureOperationState> SurfaceDeterminationHostFeature::Impl::GetPublicOperationStates() const
{
    if (!m_isAttached || !GetIsOwnerThread() || !m_service) return {};
    std::vector<HostInternal::FeatureOperationState> states;
    for (const auto& [id, request] : m_requests) {
        auto state = request.operation;
        const auto execution = m_service->GetExecutionState(id);
        state.stateRevision += execution.stateRevision;
        state.status = execution.status;
        state.progress = execution.progress;
        states.push_back(std::move(state));
    }
    if (m_lastOperation.operation.requestId != 0
        && m_requests.find(m_lastOperation.operation.requestId) == m_requests.end())
        states.push_back(m_lastOperation);
    if (!m_bindings.empty() && m_displayOperation.operation.requestId != 0
        && m_displayOperation.operation.requestId != m_lastOperation.operation.requestId
        && m_requests.find(m_displayOperation.operation.requestId) == m_requests.end())
        states.push_back(m_displayOperation);
    for (const auto& [revision, display] : m_formalDisplays)
        if (!display.bindings.empty() && !(display.operation.operation == m_lastOperation.operation)
            && !(display.operation.operation == m_displayOperation.operation))
            states.push_back(display.operation);
    if(m_objectJob || !m_objectBindings.empty())states.push_back(m_objectOperation);
    return states;
}

void SurfaceDeterminationHostFeature::Impl::ApplyFocusedObjectRange(
    const std::optional<std::pair<std::uint64_t, std::uint64_t>>& range, bool isolated)
{
    for (const auto& binding : m_bindings) {
        if (auto mesh = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))
            mesh->GetDisplay().SetObjectRange(range, isolated);
        else if (auto slice = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))
            slice->GetDisplay().SetObjectRange(range, isolated);
    }
}

bool SurfaceDeterminationHostFeature::Impl::SetObjectSelection(const SurfaceObjectSelectionRequest& request)
{
    const auto generation=GetDisplayGeneration();
    if(!generation||generation->purpose!=SurfaceTaskPurpose::Determine||generation->dataRevision!=request.generation
        ||!GetDataRevisionRefValid(request.generation)||!generation->triangleIndices||!m_data)return false;
    const auto graph=m_data->GetDataGraph();
    if(!SurfaceContract::GetSourceCurrent(*m_data,graph,generation->sourceRevision,generation->sourceBinding)
        ||!SurfaceContract::GetInputsCurrent(*m_data,graph,generation->inputs))return false;
    std::optional<std::pair<std::uint64_t,std::uint64_t>> range;
    if(request.objectIndex) {
        const auto object=generation->GetObjectById(*request.objectIndex);
        const auto count=generation->triangleIndices->size()/3;
        if(!object||object->firstTriangle>count||object->triangleCount>count-object->firstTriangle)return false;
        range=std::make_pair(object->firstTriangle,object->firstTriangle+object->triangleCount);
    }else if(request.isIsolated)return false;
    const auto before=GetState();
    std::optional<std::pair<std::uint64_t,std::uint64_t>> previous;
    if(before.selectionGeneration==generation->dataRevision&&before.selectedObject){const auto old=generation->GetObjectById(*before.selectedObject);if(old)previous=std::make_pair(old->firstTriangle,old->firstTriangle+old->triangleCount);}
    try {
        ApplyFocusedObjectRange(range, request.isIsolated);
        if (!SendDisplayDelta()) throw std::runtime_error("Surface object display change was rejected.");
    } catch (...) {
        try { ApplyFocusedObjectRange(previous, before.isSelectionIsolated); }
        catch (...) {
            const std::lock_guard<std::mutex> lock(m_stateMutex);
            m_state.hasDisplayFailure = true;
            m_state.displayMessage = "Surface object display restoration failed.";
        }
        return false;
    }
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    for(auto* state:{&m_state,&m_stateBeforeRequest}){state->selectionGeneration=request.generation;state->selectedObject=request.objectIndex;state->isSelectionIsolated=request.isIsolated;}
    return true;
}

bool SurfaceDeterminationHostFeature::Impl::SetObjectPicking(bool enabled)
{
    if(!m_host||!m_isInputAttached)return !enabled;
    if(enabled) {
        const auto generation=GetDisplayGeneration();const auto state=GetState();
        if(!generation||generation->purpose!=SurfaceTaskPurpose::Determine||state.stage!=SurfaceDeterminationStage::Ready
            ||!state.isOverlayVisible||m_bindings.empty())return false;
    }
    std::vector<std::string> viewIds;
    for (const auto& binding : m_bindings) viewIds.push_back(binding.viewId);
    if(enabled||m_pickOwnerActive) {
        // 清除时不携带可能已经失效的旧视图列表；Host 仅清除本 Feature 当前拥有的路由。
        const bool applied=m_host->SetInputOwner(featureId,enabled,enabled?viewIds:std::vector<std::string>{});
        if(!applied)return false;
        m_pickOwnerActive=enabled;
    }
    {const std::lock_guard<std::mutex> lock(m_stateMutex);m_state.isObjectPickingEnabled=enabled;m_stateBeforeRequest.isObjectPickingEnabled=enabled;}
    (void)m_host->SetViewStatus(viewIds,enabled?u8"Ctrl + 点击选择表面对象":"");
    return true;
}

InteractionResult SurfaceDeterminationHostFeature::Impl::OnObjectInput(const InteractionEvent& event)
{
    if(event.eventKind!=InteractionEventKind::PrimaryPress&&event.eventKind!=InteractionEventKind::SecondaryPress
        &&event.eventKind!=InteractionEventKind::MiddlePress)return {true,true,true};
    if(!GetIsOwnerThread()||!m_isAttached||m_isDetaching||!GetState().isObjectPickingEnabled||!m_views||!m_host)return {};
    const auto generation=GetDisplayGeneration();
    const auto target=m_host->GetDisplayTarget(event.viewId,"surface");
    if(!generation||!target||target->display.data!=generation->meshRevision||!(target->display.operation==m_displayOperation.operation))return {true,true,true};
    const auto view=m_views->GetInputView({event.viewId,false,HostRenderViewRole::Auxiliary});
    if(!view||!GetLeaseReady(event.viewId)||!view->renderer)return {true,true,true};
    std::optional<std::uint64_t> face;
    for(const auto& binding:m_bindings)if(binding.viewId==event.viewId) {
        if(auto mesh=std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))face=mesh->GetDisplay().GetPickedFace(event.x,event.y,view->renderer);
        else if(auto slice=std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))face=slice->GetDisplay().GetPickedFace(event.x,event.y,view->renderer);
        break;
    }
    if(!face||!generation->objects)return {true,true,true};
    const auto& objects=*generation->objects;
    std::size_t first=0,last=objects.size();
    while(first<last){const auto middle=first+(last-first)/2;const auto object=objects[middle];
        if(*face>=object.firstTriangle&&*face-object.firstTriangle>=object.triangleCount)first=middle+1;else last=middle;}
    if(first==objects.size())return {true,true,true};
    const auto object=objects[first];
    if(*face<object.firstTriangle||*face-object.firstTriangle>=object.triangleCount)return {true,true,true};
    const bool succeeded=SetObjectSelection({generation->dataRevision,object.objectIndex,false});
    return {true,true,succeeded};
}

void SurfaceDeterminationHostFeature::Impl::ApplyLayerVisibility(
    const std::vector<OverlayBinding>& bindings, const SurfaceVisibilityRequest& visibility)
{
    for (const auto& binding : bindings) {
        if (auto mesh = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(binding.overlay))
            mesh->SetLayerVisible(visibility.isVisible && visibility.is3DVisible.value_or(true));
        else if (auto slice = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(binding.overlay))
            slice->SetLayerVisible(visibility.isVisible && visibility.isSliceVisible.value_or(true));
    }
}

void SurfaceDeterminationHostFeature::Impl::ApplyLayerVisibility()
{
    const auto state = GetState();
    const SurfaceVisibilityRequest visibility{ state.isOverlayVisible, state.is3DVisible, state.isSliceVisible };
    ApplyLayerVisibility(m_bindings, visibility);
    ApplyObjectLayerVisibility();
}

void SurfaceDeterminationHostFeature::Impl::ApplyObjectLayerVisibility()
{
    if (!m_objectGeneration) return;
    const auto owner = m_formalDisplays.find(m_objectGeneration->dataRevision);
    const auto visibility = owner != m_formalDisplays.end()
        ? owner->second.visibility : SurfaceVisibilityRequest{m_config.isOverlayVisible, true, true};
    ApplyLayerVisibility(m_objectBindings, visibility);
}

bool SurfaceDeterminationHostFeature::Impl::SetSiblingVisibility(const SurfaceVisibilityRequest& request)
{
    const auto generation = GetSurfaceSnapshot(request.generation);
    const auto source = m_activeSource ? m_activeSource : m_data->GetPrimaryImage();
    if (!generation || !source || !source->data || source->data->self != generation->sourceRevision)
        return false;
    const auto graph = m_data->GetDataGraph();
    if (!m_data->GetData(graph, generation->meshRevision)) return false;
    ObserveGenerationSource(generation);
    auto& display = GetOrCreateFormalDisplay(*generation, false);
    const auto previous = display.visibility;
    const bool wasBound = !display.bindings.empty();
    auto next = previous;
    next.isVisible = request.isVisible;
    if (request.is3DVisible) next.is3DVisible = request.is3DVisible;
    if (request.isSliceVisible) next.isSliceVisible = request.isSliceVisible;
    std::vector<OverlayBinding> changed;
    if (!next.isVisible) {
        const bool hideHighlight = OwnsObjectHighlight(request.generation);
        if (!PublishDisplayHide(display.bindings, hideHighlight, changed)) return false;
        RemoveBindings(changed);
        display.cache.reset();
        display.visibility = next;
        m_displayGateDirty = true;
        if (hideHighlight)
            (void)ClearObjectSelection(SurfaceResultStatus::Cancelled, SurfaceFailureReason::Cancelled, true);
        return true;
    }
    try {
        if (display.bindings.empty()) {
            const auto snapshot = m_data->GetData(graph, request.generation);
            const auto* payload = snapshot
                ? dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()) : nullptr;
            const auto geometry = payload ? payload->GetDisplaySource() : nullptr;
            if (!geometry) return false;
            const auto views = GetFormalViews(request.generation);
            if (views.empty()) return false;
            if (!display.cache)
                display.cache = std::make_shared<FeatureInternal::SpatialMeshCache>(
                    geometry, m_service->GetReadQueue(), 128);
            if (!BuildBindings(display.cache, views, source, changed, false)) return false;
            display.bindings.swap(changed);
        }
        auto layer = next;
        const auto focused = GetDisplayGeneration();
        if (focused && focused->purpose == SurfaceTaskPurpose::Preview) layer.isVisible = false;
        ApplyLayerVisibility(display.bindings, layer);
        if (!PublishDisplayViews())
            throw std::runtime_error("Surface sibling display change was rejected.");
    } catch (...) {
        if (!wasBound) RemoveBindings(display.bindings);
        RemoveBindings(changed);
        auto layer = previous;
        const auto focused = GetDisplayGeneration();
        if (focused && focused->purpose == SurfaceTaskPurpose::Preview) layer.isVisible = false;
        ApplyLayerVisibility(display.bindings, layer);
        (void)PublishDisplayViews();
        return false;
    }
    RemoveBindings(changed);
    display.visibility = next;
    if (m_objectGeneration && m_objectGeneration->dataRevision == request.generation) ApplyObjectLayerVisibility();
    if (next.is3DVisible.value_or(true) || next.isSliceVisible.value_or(true))
        RemoveContourPreview();
    m_displayGateDirty = true;
    return true;
}

bool SurfaceDeterminationHostFeature::Impl::SetVisibility(const SurfaceVisibilityRequest& request)
{
    const auto generation = GetDisplayGeneration();
    if (GetDataRevisionRefValid(request.generation)) {
        if (!generation || request.generation != generation->dataRevision)
            return SetSiblingVisibility(request);
        if (!m_activeSource || !GetSourceSame(m_activeSource)) return false;
    }
    const auto state = GetState();
    const SurfaceVisibilityRequest previous{ state.isOverlayVisible, state.is3DVisible, state.isSliceVisible };
    auto next = previous;
    next.isVisible = request.isVisible;
    if (request.is3DVisible) next.is3DVisible = request.is3DVisible;
    if (request.isSliceVisible) next.isSliceVisible = request.isSliceVisible;
    if (generation && generation->purpose == SurfaceTaskPurpose::Determine) {
        next.generation = generation->dataRevision;
        (void)GetOrCreateFormalDisplay(*generation, previous.isVisible);
    }
    const auto setPreference = [&](SurfaceVisibilityRequest visibility) {
        SetFocusedVisibility(visibility);
        if (const auto display = m_formalDisplays.find(next.generation); display != m_formalDisplays.end()) {
            visibility.generation = next.generation;
            display->second.visibility = visibility;
        }
    };
    const bool wasBound = !m_bindings.empty();
    bool accepted = false;
    if (!next.isVisible) {
        std::vector<OverlayBinding> removed;
        const bool hideHighlight = OwnsObjectHighlight(next.generation);
        if (!PublishDisplayHide(m_bindings, hideHighlight, removed)) return false;
        setPreference(next);
        m_bindings.swap(removed);
        try { (void)SetObjectPicking(false); } catch (...) {}
        RemoveBindings(m_bindings);
        m_displayData.reset();
        SetDisplayPending(false);
        m_displayGateDirty = true;
        if (hideHighlight)
            (void)ClearObjectSelection(SurfaceResultStatus::Cancelled, SurfaceFailureReason::Cancelled, true);
        return true;
    } else if (wasBound) {
        if (!SendDisplayDelta()) return false;
        setPreference(next);
        ApplyLayerVisibility(m_bindings, next);
        if (m_objectGeneration && m_objectGeneration->dataRevision == next.generation)
            ApplyObjectLayerVisibility();
        accepted = true;
    } else {
        setPreference(next);
        try { accepted = SetDisplayProjection(!OwnsObjectHighlight(next.generation)); }
        catch (...) {}
        if (!accepted) {
            RemoveBindings(m_bindings);
            m_displayData.reset();
            setPreference(previous);
            (void)PublishDisplayViews();
            return false;
        }
    }
    SetDisplayPending(!accepted);
    if (HasVisibleFormalDisplay()) RemoveContourPreview();
    return accepted;
}

void SurfaceDeterminationHostFeature::Impl::RemoveContourPreview()
{
    for (int axis = 0; axis < 3; ++axis) {
        auto& plane = m_contourPlanes[axis];
        if (plane.job) {
            plane.job->cancelled->store(true, std::memory_order_release);
            m_retiredContourJobs.push_back(std::move(plane.job));
            ++plane.generation;
        }
        if (plane.binding) {
            std::vector<OverlayBinding> removed;
            removed.push_back(*plane.binding);
            plane.binding.reset();
            RemoveBindings(removed);
        }
        plane.data = nullptr;
        plane.bounds = { 0, 0, 0, 0, 0, 0 };
        plane.sourceRevision = {};
    }
    RecomputeContourSummary();
    SyncContourActiveViews();
}

void SurfaceDeterminationHostFeature::Impl::ClearContourDisplay(const int axis)
{
    if (axis < 0 || axis >= 3) return;
    auto& plane = m_contourPlanes[axis];
    if (plane.binding) {
        std::vector<OverlayBinding> removed;
        removed.push_back(*plane.binding);
        plane.binding.reset();
        RemoveBindings(removed);
    }
    plane.data = nullptr;
    plane.bounds = { 0, 0, 0, 0, 0, 0 };
    plane.sourceRevision = {};
    RecomputeContourSummary();
    SyncContourActiveViews();
}

void SurfaceDeterminationHostFeature::Impl::RemoveContourPlane(const int axis)
{
    if (axis < 0 || axis >= 3) return;
    auto& plane = m_contourPlanes[axis];
    CancelContourJob(axis);
    if (plane.binding) {
        std::vector<OverlayBinding> removed;
        removed.push_back(*plane.binding);
        plane.binding.reset();
        RemoveBindings(removed);
    }
    plane.data = nullptr;
    plane.bounds = { 0, 0, 0, 0, 0, 0 };
    plane.sourceRevision = {};
    RecomputeContourSummary();
    SyncContourActiveViews();
}

void SurfaceDeterminationHostFeature::Impl::RecomputeContourSummary()
{
    bool any = false;
    std::array<double, 6> bounds{
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest() };
    for (const auto& plane : m_contourPlanes) {
        if (!plane.binding) continue;
        any = true;
        bounds[0] = std::min(bounds[0], plane.bounds[0]);
        bounds[1] = std::max(bounds[1], plane.bounds[1]);
        bounds[2] = std::min(bounds[2], plane.bounds[2]);
        bounds[3] = std::max(bounds[3], plane.bounds[3]);
        bounds[4] = std::min(bounds[4], plane.bounds[4]);
        bounds[5] = std::max(bounds[5], plane.bounds[5]);
    }
    m_hasContourPreview = any;
    m_contourBounds = any ? bounds : std::array<double, 6>{ 0, 0, 0, 0, 0, 0 };
}

std::vector<std::string> SurfaceDeterminationHostFeature::Impl::GetBoundViewIds() const
{
    std::vector<std::string> active;
    const auto append = [&](const std::vector<OverlayBinding>& bindings) {
        for (const auto& binding : bindings) active.push_back(binding.viewId);
    };
    for (const auto& plane : m_contourPlanes)
        if (plane.binding) active.push_back(plane.binding->viewId);
    append(m_bindings);
    if (m_objectGeneration) append(m_objectBindings);
    for (const auto& [revision, display] : m_formalDisplays) append(display.bindings);
    std::sort(active.begin(), active.end());
    active.erase(std::unique(active.begin(), active.end()), active.end());
    return active;
}

void SurfaceDeterminationHostFeature::Impl::SyncContourActiveViews()
{
    if (m_host) (void)m_host->SetActiveViews(GetBoundViewIds());
}

bool SurfaceDeterminationHostFeature::Impl::SendContourDelta(const std::vector<std::string>& viewIds)
{
    if (!m_host || viewIds.empty()) return false;
    auto ids = viewIds;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    FeatureSceneDelta delta;
    delta.requestId = GetNextRequestId();
    delta.priority = FeatureScenePriority::Scene;
    delta.scope = FeatureSceneScope::RequiredAllViews;
    delta.viewIds = std::move(ids);
    // Contour actors have no semantic display entry of their own.
    if (m_data) {
        const auto primary = m_data->GetPrimaryImage();
        if (primary && primary->data) delta.inputStamp = { primary->data->self };
    }
    const bool sent = m_host->SendSceneDelta(std::move(delta));
    if (sent) (void)m_host->SendWorkAvailable();
    return sent;
}

bool SurfaceDeterminationHostFeature::Impl::SetContourPreview(
    const SurfaceContourPreviewRequest& request)
{
    const auto started = std::chrono::steady_clock::now();
    if (!m_data || !m_host || !m_views || !std::isfinite(request.iso)) return false;
    // 完整预览/正式计算在途时不允许再建轻量轮廓，避免两套预览叠加。
    if (GetPreviewSnapshot() || !m_requests.empty()) return false;
    // 正式结果显示已启用时，正式显示优先，轮廓预览不得覆盖。
    if (HasVisibleFormalDisplay()) return false;
    const auto graph = m_data->GetDataGraph();
    const auto source = m_data->GetImageGrid(graph, request.source);
    if (!source || !source->image
        || !SurfaceContract::GetSourceCurrent(*m_data, graph, request.source, source->binding))
        return false;
    ObserveSource(source->data);
    HostViewTargets targets = request.targetViews;
    if (!GetTargetsUsed(targets)) targets.viewRoles = { request.planeRole };
    const auto views = GetTargetViews(targets);
    if (views.empty()) return false;

    std::array<bool, 3> selectedAxis{ false, false, false };
    std::array<HostFeatureView, 3> planeViews;
    std::size_t selectedCount = 0;
    for (const auto& candidate : views) {
        int axis = -1;
        switch (candidate.role) {
        case HostRenderViewRole::TopDownSlice: axis = 2; break;
        case HostRenderViewRole::FrontBackSlice: axis = 1; break;
        case HostRenderViewRole::LeftRightSlice: axis = 0; break;
        default: continue;
        }
        if (selectedAxis[axis]) continue;
        selectedAxis[axis] = true;
        planeViews[axis] = candidate;
        if (++selectedCount == 3) break;
    }
    if (selectedCount == 0) return false;

    auto* image = source->image.GetPointer();
    int extent[6];
    image->GetExtent(extent);
    // 标量范围在宿主线程只算一次，worker 只读结果，避免并发懒缓存写与重复扫描。
    double scalarRange[2]{};
    image->GetScalarRange(scalarRange);
    const bool hasScalarRange = std::isfinite(scalarRange[0])
        && std::isfinite(scalarRange[1]) && scalarRange[1] > scalarRange[0];
    const auto transform = std::dynamic_pointer_cast<FeatureModelTransformPort>(m_host);
    const auto pose = transform ? transform->GetTransformState() : std::nullopt;
    auto point = request.cursorWorld;
    if (pose) {
        const auto& inverse = pose->worldToModel;
        for (int axis = 0; axis < 3; ++axis) {
            const int row = axis * 4;
            point[axis] = inverse[row] * request.cursorWorld[0]
                + inverse[row + 1] * request.cursorWorld[1]
                + inverse[row + 2] * request.cursorWorld[2] + inverse[row + 3];
        }
    }
    double continuous[3]{};
    image->TransformPhysicalPointToContinuousIndex(point.data(), continuous);
    if (!std::all_of(std::begin(continuous), std::end(continuous),
            [](double value) { return std::isfinite(value); })) return false;
    // 临时诊断钩子：核对实数据三轴连续索引与半体素落侧，缺省关闭。
    if (GetContourDiagEnabled()) {
        std::cout << "CONTOUR_DIAG cursorWorld=" << request.cursorWorld[0] << ','
                  << request.cursorWorld[1] << ',' << request.cursorWorld[2]
                  << " modelPoint=" << point[0] << ',' << point[1] << ',' << point[2]
                  << " continuous=" << continuous[0] << ',' << continuous[1] << ','
                  << continuous[2] << " iso=" << request.iso
                  << " pose=" << (pose ? 1 : 0) << '\n';
    }

    // 同一源修订复用同一估计缓存；源变化时换新对象（owner 线程独占写引用）。
    if (!m_contourIsoShared || m_contourIsoSource != request.source) {
        m_contourIsoShared = std::make_shared<ContourIsoShared>();
        m_contourIsoSource = request.source;
    }
    const auto contourIsoShared = m_contourIsoShared;

    for (int axis = 0; axis < 3; ++axis) {
        if (!selectedAxis[axis] || extent[axis * 2] > extent[axis * 2 + 1]) continue;
        const auto& view = planeViews[axis];
        const double continuousOnAxis = std::clamp(continuous[axis],
            static_cast<double>(extent[axis * 2]), static_cast<double>(extent[axis * 2 + 1]));
        const auto slice = static_cast<int>(std::lround(continuousOnAxis));
        // 轮廓只在整数体素切片上抽取，而灰阶切片停在 cursor 连续坐标；偶数尺寸
        // 的体数据中心会得到 x.4999…，lround 向下后轮廓落到切片背面被 Z-Buffer
        // 吞掉。这里把半体素差值折算成模型空间平移，并沿相机方向留极小余量。
        double spacing[3]{ 1.0, 1.0, 1.0 };
        image->GetSpacing(spacing);
        const auto* direction = image->GetDirectionMatrix();
        const double indexDelta = continuousOnAxis - static_cast<double>(slice);
        std::array<double, 3> planeOffset{ 0.0, 0.0, 0.0 };
        if (indexDelta != 0.0) {
            for (int row = 0; row < 3; ++row) {
                const double element = direction
                    ? direction->GetElement(row, axis)
                    : (row == axis ? 1.0 : 0.0);
                planeOffset[row] = indexDelta * spacing[axis] * element;
            }
        }
        // 三个 2D 视图的相机都在世界 +axis 方向；换算到模型空间后朝相机微偏。
        std::array<double, 3> cameraModel{
            axis == 0 ? 1.0 : 0.0, axis == 1 ? 1.0 : 0.0, axis == 2 ? 1.0 : 0.0 };
        if (pose) {
            for (int row = 0; row < 3; ++row)
                cameraModel[row] = pose->worldToModel[row * 4 + axis];
        }
        const double cameraLength = std::sqrt(
            cameraModel[0] * cameraModel[0] + cameraModel[1] * cameraModel[1]
            + cameraModel[2] * cameraModel[2]);
        const double minSpacing = std::min({ spacing[0], spacing[1], spacing[2] });
        if (std::isfinite(cameraLength) && cameraLength > 0.0
            && std::isfinite(minSpacing) && minSpacing > 0.0) {
            const double epsilon = minSpacing * 0.02;
            for (int row = 0; row < 3; ++row)
                planeOffset[row] += cameraModel[row] / cameraLength * epsilon;
        }
        if (GetContourDiagEnabled()) {
            std::cout << "CONTOUR_DIAG axis=" << axis << " continuous=" << continuousOnAxis
                      << " slice=" << slice << " indexDelta=" << indexDelta
                      << " planeOffset=" << planeOffset[axis] << '\n';
        }
        // 只替换本轴 job；其他两轴保持现有 job/binding，不互相取消。
        auto& plane = m_contourPlanes[axis];
        CancelContourJob(axis);
        ++plane.generation;
        auto job = std::make_unique<ContourJob>();
        job->generation = plane.generation;
        job->isoShared = contourIsoShared;
        job->sourceRevision = request.source;
        job->view = view;
        job->axis = axis;
        job->slice = slice;
        job->continuous = continuousOnAxis;
        job->planeOffset = planeOffset;
        job->iso = request.iso;
        job->allowFallback = hasScalarRange
            && request.iso >= scalarRange[0] && request.iso <= scalarRange[1];
        job->sourceImage = source->image;
        job->validityMask = source->validityMask;
        std::copy_n(extent, 6, job->extent);
        job->extent[axis * 2] = slice;
        job->extent[axis * 2 + 1] = slice;
        job->requestedAt = started;
        auto* rawJob = job.get();
        job->worker = std::thread([rawJob,
            weakHost = std::weak_ptr<FeatureHostControl>(m_host)] {
            try {
                auto voi = vtkSmartPointer<vtkExtractVOI>::New();
                voi->SetInputData(rawJob->sourceImage);
                voi->SetVOI(rawJob->extent);
                voi->Update();
                auto* sliceImage = voi->GetOutput();
                if (sliceImage && sliceImage->GetDataDimension() == 2
                    && !rawJob->cancelled->load(std::memory_order_acquire)) {
                    auto contour = vtkSmartPointer<vtkContourFilter>::New();
                    bool canContour = !rawJob->validityMask;
                    vtkSmartPointer<vtkExtractCells> extract;
                    if (rawJob->validityMask) {
                        auto maskVoi = vtkSmartPointer<vtkExtractVOI>::New();
                        maskVoi->SetInputData(rawJob->validityMask);
                        maskVoi->SetVOI(rawJob->extent);
                        maskVoi->Update();
                        auto* mask = maskVoi->GetOutput();
                        if (mask && mask->GetNumberOfPoints() == sliceImage->GetNumberOfPoints()
                            && mask->GetScalarType() == VTK_UNSIGNED_CHAR
                            && mask->GetNumberOfScalarComponents() == 1) {
                            const auto* valid = static_cast<const unsigned char*>(mask->GetScalarPointer());
                            auto validCells = vtkSmartPointer<vtkIdList>::New();
                            auto points = vtkSmartPointer<vtkIdList>::New();
                            for (vtkIdType cell = 0; valid && cell < sliceImage->GetNumberOfCells(); ++cell) {
                                if ((cell & 1023) == 0 && rawJob->cancelled->load(std::memory_order_acquire))
                                    break;
                                sliceImage->GetCellPoints(cell, points);
                                bool keep = true;
                                for (vtkIdType i = 0; i < points->GetNumberOfIds(); ++i)
                                    keep = keep && valid[points->GetId(i)] != 0;
                                if (keep) validCells->InsertNextId(cell);
                            }
                            // Exclude the whole cell when any of its four samples was clipped.
                            if (validCells->GetNumberOfIds() && !rawJob->cancelled->load(std::memory_order_acquire)) {
                                extract = vtkSmartPointer<vtkExtractCells>::New();
                                extract->SetInputData(sliceImage);
                                extract->SetCellList(validCells);
                                contour->SetInputConnection(extract->GetOutputPort());
                                canContour = true;
                            }
                        }
                    } else {
                        // The 2D contour filter consumes the slice's native extent.
                        contour->SetInputData(sliceImage);
                    }
                    const auto applyContour = [&](const double iso) {
                        contour->SetValue(0, iso);
                        contour->Update();
                        auto* output = contour->GetOutput();
                        if (output && output->GetNumberOfLines()
                            && !rawJob->cancelled->load(std::memory_order_acquire)) {
                            rawJob->data = output;
                            output->GetBounds(rawJob->bounds.data());
                            return true;
                        }
                        return false;
                    };
                    if (canContour) (void)applyContour(rawJob->iso);
                    // 只对落在原始灰度范围内的“偏高但合理”阈值回退；越界阈值
                    // （如 1e9）保持失败语义，供既有失败/清轴契约使用。
                    if (canContour && !rawJob->data && rawJob->iso > 0.0
                        && rawJob->allowFallback
                        && !rawJob->cancelled->load(std::memory_order_acquire)) {
                        // 显示自动阈值偏高时首轮抽线为 0；用表面直方图估计的默认 ISO 重试。
                        // 三轴共用同一缓存：持锁计算一次，其余轴等待后直接复用。
                        std::optional<double> fallback;
                        if (rawJob->isoShared) {
                            const std::lock_guard<std::mutex> lock(rawJob->isoShared->mutex);
                            if (!rawJob->isoShared->computed) {
                                const auto estimate = EstimateContourIso(rawJob->sourceImage,
                                    rawJob->validityMask, [&] {
                                        return rawJob->cancelled->load(std::memory_order_acquire);
                                    });
                                // 取消且无结果时不置 computed，避免把空估计锁死在同一源修订。
                                if (!rawJob->cancelled->load(std::memory_order_acquire) || estimate) {
                                    rawJob->isoShared->iso = estimate;
                                    rawJob->isoShared->computed = true;
                                }
                                fallback = estimate;
                            } else {
                                fallback = rawJob->isoShared->iso;
                            }
                        }
                        if (fallback && GetContourDiagEnabled()) {
                            std::cout << "CONTOUR_DIAG fallback axis=" << rawJob->axis
                                      << " requestIso=" << rawJob->iso
                                      << " estimateIso=" << *fallback << '\n';
                        }
                        if (fallback && std::abs(*fallback - rawJob->iso) > 1e-9) {
                            rawJob->iso = *fallback;
                            (void)applyContour(*fallback);
                        }
                    }
                }
            } catch (...) {
                rawJob->data = nullptr;
            }
            if (GetContourDiagEnabled()) {
                std::cout << "CONTOUR_DIAG worker axis=" << rawJob->axis
                          << " slice=" << rawJob->slice << " iso=" << rawJob->iso
                          << " lines=" << (rawJob->data ? rawJob->data->GetNumberOfLines() : 0)
                          << " cancelled=" << (rawJob->cancelled->load(std::memory_order_acquire) ? 1 : 0)
                          << '\n';
            }
            rawJob->failed.store(!rawJob->data, std::memory_order_release);
            rawJob->completedAt = std::chrono::steady_clock::now();
            rawJob->ready.store(true, std::memory_order_release);
            // 大体积 X/Y 抽线可能超过前端 2 s 轮询窗口；ready 后再次唤醒 owner。
            // weak_ptr 在 host 退场后失效，不会在析构竞争窗口触碰已销毁对象。
            if (const auto host = weakHost.lock()) (void)host->SendWorkAvailable();
        });
        // plane.sourceRevision 只表示当前已挂接的显示源；pending B 的身份在
        // job.sourceRevision，不能提前覆盖仍显示的 A。
        plane.job = std::move(job);
    }
    // 一次性唤醒 owner；PollContourJobs 会挂接所有已 ready 的轴。
    (void)m_host->SendWorkAvailable();
    return true;
}

void SurfaceDeterminationHostFeature::Impl::CancelContourJob(const int axis)
{
    if (axis < 0 || axis >= 3) return;
    auto& plane = m_contourPlanes[axis];
    if (!plane.job) return;
    plane.job->cancelled->store(true, std::memory_order_release);
    // 不在 UI 线程 join；移入 retired，由 OnHostTick 回收已退出的线程。
    m_retiredContourJobs.push_back(std::move(plane.job));
    ++plane.generation;
}

void SurfaceDeterminationHostFeature::Impl::ReapContourJobs()
{
    for (auto item = m_retiredContourJobs.begin(); item != m_retiredContourJobs.end();) {
        auto& job = **item;
        if (!job.worker.joinable()) { item = m_retiredContourJobs.erase(item); continue; }
        if (WaitForSingleObject(job.worker.native_handle(), 0) != WAIT_OBJECT_0) { ++item; continue; }
        job.worker.join();
        item = m_retiredContourJobs.erase(item);
    }
}

bool SurfaceDeterminationHostFeature::Impl::PollContourJobs()
{
    ReapContourJobs();
    std::vector<std::string> attachedViews;
    for (int axis = 0; axis < 3; ++axis) {
        auto& plane = m_contourPlanes[axis];
        if (!plane.job) continue;
        auto& job = *plane.job;
        if (!job.ready.load(std::memory_order_acquire)) continue;
        if (GetContourDiagEnabled()) {
            std::cout << "CONTOUR_DIAG poll axis=" << axis
                      << " failed=" << (job.failed.load(std::memory_order_acquire) ? 1 : 0)
                      << " cancelled=" << (job.cancelled->load(std::memory_order_acquire) ? 1 : 0)
                      << " hasData=" << (job.data ? 1 : 0) << '\n';
        }
        if (job.worker.joinable()) job.worker.join();
        const bool cancelled = job.cancelled->load(std::memory_order_acquire);
        const bool failed = job.failed.load(std::memory_order_acquire);
        const auto generation = job.generation;
        const auto sourceRevision = job.sourceRevision;
        auto data = job.data;
        const auto view = job.view;
        const auto bounds = job.bounds;
        const auto planeOffset = job.planeOffset;
        const auto jobIso = job.iso;
        const auto jobSlice = job.slice;
        const auto waitMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - job.requestedAt).count();
        plane.job.reset();
        const auto diagDrop = [axis](const char* reason) {
            if (GetContourDiagEnabled())
                std::cout << "CONTOUR_DIAG drop axis=" << axis << " reason=" << reason << '\n';
        };
        if (cancelled || generation != plane.generation) {
            diagDrop(cancelled ? "cancelled" : "generation");
            continue;
        }
        // 源在 job 在途时被卸载：即使 generation 匹配也不得挂回已退役 A。
        const bool isSourceRetired = m_retiredSourceRevisions.count(sourceRevision) != 0
            || (GetDataRevisionRefValid(sourceRevision) && m_data
                && !m_data->GetData(m_data->GetDataGraph(), sourceRevision));
        if (isSourceRetired) {
            // pending job 已 reset；仅当当前显示源也是该退役源时移除显示，
            // 若同轴仍显示其它源（例如 A 显示、B job 退役），保留其 binding。
            const bool isDisplayRetired =
                (GetDataRevisionRefValid(plane.sourceRevision)
                    && plane.sourceRevision == sourceRevision)
                || (GetDataRevisionRefValid(plane.sourceRevision)
                    && m_retiredSourceRevisions.count(plane.sourceRevision) != 0);
            if (isDisplayRetired) {
                const bool hadContour = plane.binding.has_value();
                const auto contourView = view.id;
                ClearContourDisplay(axis);
                if (hadContour) (void)SendContourDelta({ contourView });
            }
            diagDrop("source-retired");
            continue;
        }
        if (failed || !data) {
            const bool hadContour = plane.binding.has_value();
            const auto contourView = view.id;
            RemoveContourPlane(axis);
            if (hadContour) (void)SendContourDelta({ contourView });
            diagDrop("failed-or-empty");
            continue;
        }
        // 正式显示可能在本 job 在途时被重新打开：挂接前再次检查，正式优先。
        if (HasVisibleFormalDisplay()) {
            const bool hadContour = plane.binding.has_value();
            const auto contourView = view.id;
            RemoveContourPlane(axis);
            if (hadContour) (void)SendContourDelta({ contourView });
            diagDrop("formal-display");
            continue;
        }

        auto service = m_views ? m_views->GetOverlayPort(view.id) : nullptr;
        if (!service) {
            const bool hadContour = plane.binding.has_value();
            const auto contourView = view.id;
            RemoveContourPlane(axis);
            if (hadContour) (void)SendContourDelta({ contourView });
            diagDrop("no-overlay-service");
            continue;
        }
        std::shared_ptr<SurfaceContourOverlayStrategy> reuse;
        if (plane.binding && plane.binding->viewId == view.id)
            reuse = std::dynamic_pointer_cast<SurfaceContourOverlayStrategy>(plane.binding->overlay);
        if (reuse) {
            reuse->SetPlaneOffset(planeOffset);
            reuse->SetInputData(data);
        } else {
            if (plane.binding) {
                std::vector<OverlayBinding> removed;
                removed.push_back(*plane.binding);
                plane.binding.reset();
                RemoveBindings(removed);
            }
            auto overlay = std::make_shared<SurfaceContourOverlayStrategy>();
            overlay->SetPlaneOffset(planeOffset);
            overlay->SetInputData(data);
            if (!service->AttachOverlay(overlay)) {
                service->RemoveOverlay(overlay);
                RemoveContourPlane(axis);
                diagDrop("attach-rejected");
                continue;
            }
            plane.binding = OverlayBinding{ service, overlay, view.id };
        }
        plane.sourceRevision = sourceRevision;
        plane.data = data;
        plane.bounds = bounds;
        RecomputeContourSummary();
        attachedViews.push_back(view.id);
        if (GetContourDiagEnabled()) {
            std::cout << "CONTOUR_DIAG attach axis=" << axis << " view=" << view.id
                      << " slice=" << jobSlice << " iso=" << jobIso
                      << " wait_ms=" << waitMs << '\n';
        }
    }
    if (attachedViews.empty()) return false;
    // 活动集合必须覆盖所有仍挂接的轮廓轴 + 正式/对象绑定；仅用本轮 attachedViews
    // 会把先前 tick 已挂接的轴挤掉，导致宿主允许该视图 rebind。
    const auto active = GetBoundViewIds();
    if (!m_host || !m_host->SetActiveViews(active)) {
        RemoveContourPreview();
        return false;
    }
    if (!SendContourDelta(active)) {
        RemoveContourPreview();
        return false;
    }
    return true;
}

bool SurfaceDeterminationHostFeature::Impl::ClearPreview()
{
    m_displayGateDirty = true;
    // 契约：ClearPreview 只终止并移除“预览”。没有预览时必须是无副作用的空操作，
    // 不得移除正式显示、改写正式状态或清空也用于正式结果的成员。
    // 页面/模式退出只会走到本函数；正式结果生命周期必须完全独立。
    std::vector<std::uint64_t> pendingPreviews;
    for (const auto& item : m_requests)
        if (item.second.params.purpose == SurfaceTaskPurpose::Preview)
            pendingPreviews.push_back(item.first);
    for (const auto id : pendingPreviews) (void)m_service->StopRequest(id);

    bool hadPreview = false;
    {
        const std::lock_guard<std::mutex> lock(m_stateMutex);
        hadPreview = m_preview != nullptr || m_previewSource != nullptr || !m_previewViews.empty();
    }
    const bool hadContour = m_hasContourPreview || [this] {
        for (const auto& plane : m_contourPlanes) if (plane.job) return true;
        return false;
    }();
    // 幂等：无预览（完整预览与轻量轮廓都没有）直接成功返回，正式显示与 state 保持原样。
    if (!hadPreview && !hadContour) return true;
    if (hadContour) {
        std::vector<std::string> contourViews;
        for (const auto& plane : m_contourPlanes)
            if (plane.binding) contourViews.push_back(plane.binding->viewId);
        RemoveContourPreview();
        // 移除 actor 后显式提交一次场景增量，确保旧轮廓从画面消失；不触碰正式显示。
        (void)SendContourDelta(contourViews);
    }
    // 只有轻量轮廓时，正式 state/显示从未被改写，清理后直接成功。
    if (!hadPreview) return true;

    const auto displayed = GetDisplayGeneration();
    const bool wasPreview = displayed && displayed->purpose == SurfaceTaskPurpose::Preview;
    if (wasPreview && !RemoveDisplay()) return false;

    { const std::lock_guard<std::mutex> lock(m_stateMutex); m_preview.reset(); }
    m_previewDisplay.reset();
    m_previewSource.reset();
    m_previewViews.clear();
    if (wasPreview) SetDisplayPending(!SetDisplayProjection());
    const auto visibility = GetState();

    // 恢复正式状态：有正式 generation 时以 generation 为准重建 Ready 投影，
    // 不依赖可能过期的 m_stateBeforeRequest；没有正式结果时才回到请求前状态。
    SurfaceDeterminationState restored;
    const auto generation = m_store.GetGeneration();
    if (generation) {
        restored = m_stateBeforeRequest;
        restored.stage = SurfaceDeterminationStage::Ready;
        restored.failureReason = SurfaceFailureReason::None;
        restored.errorMessage.clear();
        restored.purpose = SurfaceTaskPurpose::Determine;
        restored.sourceRevision = generation->sourceRevision;
        restored.resultRevision = generation->resultRevision;
        restored.isoEstimate = generation->isoEstimate;
        restored.pointCount = generation->points ? generation->points->size() : 0;
        restored.objectCount = generation->objects
            ? static_cast<std::uint32_t>(generation->objects->size()) : 0;
        try {
            const auto snapshot = m_data
                ? m_data->GetData(m_data->GetDataGraph(), generation->dataRevision)
                : DataSnapshot{};
            const auto* payload = snapshot
                ? dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()) : nullptr;
            if (payload) {
                const auto& statistics = payload->GetStatistics();
                restored.acceptedPointCount = statistics.acceptedPointCount;
                restored.lowContrastPointCount = statistics.lowContrastPointCount;
                restored.rejectedPointCount = statistics.rejectedPointCount;
                restored.truncatedPointCount = statistics.truncatedPointCount;
                restored.nonManifoldObjectCount = statistics.nonManifoldObjectCount;
            }
        } catch (...) {}
    } else {
        restored = m_stateBeforeRequest;
    }
    restored.isOverlayVisible = visibility.isOverlayVisible;
    restored.is3DVisible = visibility.is3DVisible;
    restored.isSliceVisible = visibility.isSliceVisible;
    SetState(std::move(restored));
    if (m_isDisplayPending) SetDisplayFailure();
    return !m_isDisplayPending;
}

DataCommitResult SurfaceDeterminationHostFeature::Impl::RetireGeneration(
    DataRevisionRef revision, DataRevisionRef mesh, const std::vector<DataBinding>& retained)
{
    DataCommitResult result;
    if (!GetIsOwnerThread() || !m_isAttached || m_isClosing || m_isDetaching || !m_data || !m_service
        || !m_requests.empty() || m_service->GetIsBusy()) {
        result.message = "Surface is busy or unavailable.";
        return result;
    }
    const auto graph = m_data->GetDataGraph();
    const auto snapshot = m_data->GetData(graph, revision);
    const auto* payload = snapshot
        ? dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()) : nullptr;
    const auto generation = payload ? payload->GetGeneration() : nullptr;
    if (!generation || generation->purpose != SurfaceTaskPurpose::Determine
        || generation->dataRevision != revision || generation->meshRevision != mesh
        || !GetDataEntityIdValid(snapshot->lifetimeScope)) {
        result.message = "The selected surface generation is unavailable for retirement.";
        return result;
    }
    const auto meshSnapshot = m_data->GetData(graph, mesh);
    if (!meshSnapshot || meshSnapshot->type != DataTypes::surfaceMesh) {
        result.message = "The selected surface mesh is unavailable for retirement.";
        return result;
    }
    const auto lifetime = FeatureInternal::GetLifetimeState(*m_data, snapshot->lifetimeScope);
    std::set<DataRevisionRef> expected{revision};
    // A derived generation borrows its parent's measurement mesh.
    if (meshSnapshot->lifetimeScope == snapshot->lifetimeScope) expected.insert(mesh);
    if (GetDataRevisionRefValid(generation->selectionMeshRevision)) expected.insert(generation->selectionMeshRevision);
    const std::set<DataRevisionRef> owned(lifetime.ownedRevisions.begin(), lifetime.ownedRevisions.end());
    if (lifetime.status != DataLifetimeStatus::Published || owned != expected) {
        result.message = "The selected surface scope does not own exactly this generation and its meshes.";
        return result;
    }
    DataTransaction transaction;
    const auto name = SurfaceContract::GetBindingName(generation->resultScope);
    const auto binding = m_data->GetDataBinding(graph, name).value_or(DataBinding{name, {}, 0});
    const bool currentScope = generation->resultScope == m_activeScope;
    if (currentScope && (binding.revision != m_resultBinding.revision || binding.target != m_resultBinding.target)) {
        result.message = "The active surface binding changed. Refresh before retiring this generation.";
        return result;
    }
    const bool clearsBinding = binding.target == revision;
    if (clearsBinding) transaction.bindings.push_back({binding.name, binding.revision, true, revision, {}});
    for (const auto& keep : retained) {
        if (!keep.target || !owned.count(*keep.target) || keep.name == binding.name) {
            result.message = "A retention binding does not belong to the selected surface.";
            return result;
        }
        transaction.bindings.push_back({keep.name, keep.revision, true, keep.target, {}});
    }
    transaction.retireScopes.push_back({lifetime.scopeId, DataLifetimeStatus::Published,
        lifetime.ownedRevisions, true});

    const auto targetsRevision = [&](const ObjectJob& job) {
        return job.generation && job.generation->dataRevision == revision;
    };
    ReapObjectJobs();
    if (m_objectJob && targetsRevision(*m_objectJob)) {
        result.failureReason = DataCommitFailure::ResultInUse;
        result.message = "The selected surface object job is stopping. Retry retirement after it exits.";
        // Cancel the target job only. Its completion can reenter, so restart at a fresh graph.
        if (!m_objectGeneration || m_objectGeneration->dataRevision == revision)
            (void)ClearObjectSelection();
        return result;
    }
    if (std::any_of(m_retiredObjectJobs.begin(), m_retiredObjectJobs.end(),
            [&](const auto& job) { return targetsRevision(*job); })) {
        result.failureReason = DataCommitFailure::ResultInUse;
        result.message = "The selected surface object job has not exited.";
        return result;
    }
    const bool retireHighlight = (m_objectGeneration && m_objectGeneration->dataRevision == revision)
        || m_objectReaderRevision == revision;
    if (retireHighlight && m_objectReaders.use_count() > 1) {
        result.failureReason = DataCommitFailure::ResultInUse;
        result.message = "The selected surface object display is still being adopted.";
        return result;
    }
    const bool preserveSiblingHighlight = (m_objectGeneration && m_objectGeneration->dataRevision != revision)
        || (GetDataRevisionRefValid(m_objectReaderRevision) && m_objectReaderRevision != revision)
        || (m_objectJob && !targetsRevision(*m_objectJob));
    const auto active = m_store.GetGeneration();
    const auto focused = GetDisplayGeneration();
    const bool wasActive = active && active->dataRevision == revision;
    const bool wasFocused = focused && focused->dataRevision == revision;
    auto changedViews = m_retiredDisplayViews;
    const auto record = m_formalDisplays.find(revision);
    if (record != m_formalDisplays.end())
        for (const auto& layer : record->second.bindings) changedViews.push_back(layer.viewId);
    if (wasFocused)
        for (const auto& layer : m_bindings) changedViews.push_back(layer.viewId);
    if (retireHighlight)
        for (const auto& layer : m_objectBindings) changedViews.push_back(layer.viewId);
    const auto previous = GetState();
    SurfaceDeterminationState idle;
    idle.isOverlayVisible = previous.isOverlayVisible;
    idle.is3DVisible = previous.is3DVisible;
    idle.isSliceVisible = previous.isSliceVisible;
    if (!wasFocused) idle.isObjectPickingEnabled = previous.isObjectPickingEnabled;
    if (previous.selectionGeneration != revision) {
        idle.selectionGeneration = previous.selectionGeneration;
        idle.selectedObject = previous.selectedObject;
        idle.isSelectionIsolated = previous.isSelectionIsolated;
    }
    DataBinding cleared;
    if (clearsBinding) cleared = {binding.name, {}, binding.revision + 1};
    const auto data = m_data;
    auto batch = data->StartDataChanges();
    if (!batch) return result;
    struct Receipt final : DataCommitReceipt {
        bool accepted = false;
        void SetDataCommitted(const DataCommitResult& value) noexcept override
        { accepted = value.status == DataCommitStatus::Succeeded; }
    } receipt;
    const auto removeHighlight = [&] {
        if (m_objectActive) m_objectActive->store(false);
        RemoveBindings(m_objectBindings);
        m_objectGeneration.reset();
        m_objectSource.reset();
        m_objectReaders.reset();
        m_objectReaderRevision = {};
        m_objectActive.reset();
        m_objectOperation.status = HostInternal::FeatureRunStatus::Cancelled;
        ++m_objectOperation.stateRevision;
    };
    const bool releaseReaders = retireHighlight && m_objectReaders;
    std::shared_ptr<FeatureInternal::InputReads> restoredReaders;
    std::vector<DataRevisionRef> readerInputs;
    if (releaseReaders) {
        restoredReaders = std::make_shared<FeatureInternal::InputReads>();
        readerInputs = { generation->sourceRevision, revision, mesh };
        m_objectReaders.reset();
    }
    const auto restoreHighlight = [&] {
        if (!releaseReaders) return;
        try {
            auto readers = FeatureInternal::StartInputReads(data->GetDataGraph(), readerInputs, "surface-object-reader");
            if (readers) {
                *restoredReaders = std::move(*readers);
                m_objectReaders = std::move(restoredReaders);
                return;
            }
        } catch (...) {}
        // A vanished input or resource failure cannot leave a highlight without its Reader.
        removeHighlight();
        m_retiredDisplayViews.swap(changedViews);
        m_displayGateDirty = true;
    };
    try {
        result = data->SetDataCommit(std::move(transaction), &receipt);
    } catch (...) {
        if (!receipt.accepted) {
            restoreHighlight();
            throw;
        }
        result.status = DataCommitStatus::Succeeded;
    }
    // Keep the adopted actor and its settings in place until exact retirement commits.
    if (result.status != DataCommitStatus::Succeeded) {
        restoreHighlight();
        return result;
    }
    if (retireHighlight) removeHighlight();

    if (clearsBinding && currentScope)
        m_resultBinding = std::move(cleared);
    m_retiredDisplayViews.swap(changedViews);
    if (wasFocused) {
        try { (void)SetObjectPicking(false); } catch (...) {}
        RemoveBindings(m_bindings);
        m_displayData.reset();
        m_displayOperation = {};
        m_displayOverride.reset();
        m_displayOverrideRevision = {};
        m_hasPickBeforeOverride = false;
        m_pickBeforeOverride = false;
    }
    if (record != m_formalDisplays.end()) {
        RemoveBindings(record->second.bindings);
        m_formalDisplays.erase(record);
    }
    m_formalViewIntents.erase(revision);
    if (wasActive) {
        m_store.ClearGeneration();
        m_stateBeforeRequest = idle;
        SetState(std::move(idle));
    } else if (previous.selectionGeneration == revision) {
        const std::lock_guard<std::mutex> lock(m_stateMutex);
        for (auto* state : {&m_state, &m_stateBeforeRequest}) {
            state->selectionGeneration = {};
            state->selectedObject.reset();
            state->isSelectionIsolated = false;
        }
    }
    if (wasFocused) SetDisplayPending(bool(GetDisplayGeneration()), preserveSiblingHighlight);
    try {
        DiscardDisplayCache(revision);
        if (wasFocused && m_isDisplayPending && SetDisplayProjection(m_preserveSiblingHighlightPending))
            SetDisplayPending(false);
        if (!m_retiredDisplayViews.empty() && PublishDisplayViews(m_retiredDisplayViews))
            m_retiredDisplayViews.clear();
    } catch (...) {
        // The committed retirement stays successful; the owner tick retries view publication.
        m_displayGateDirty = true;
    }
    (void)FeatureInternal::ReleaseScope(*data, lifetime.scopeId);
    return result;
}

bool SurfaceDeterminationHostFeature::Impl::RemoveAllDisplays()
{
    std::vector<std::string> changedViews;
    for (auto& [revision, display] : m_formalDisplays) {
        for (const auto& binding : display.bindings) changedViews.push_back(binding.viewId);
        RemoveBindings(display.bindings);
    }
    m_formalDisplays.clear();
    return RemoveDisplay() && (m_isClosing || changedViews.empty() || SendDisplayDelta(changedViews));
}

bool SurfaceDeterminationHostFeature::Impl::ClearResult()
{
    if (!ClearResultBinding()) return false;
    if (!RemoveAllDisplays()) return false;
    { const std::lock_guard<std::mutex> lock(m_stateMutex); m_preview.reset(); }
    m_previewDisplay.reset();
    m_previewSource.reset(); m_previewViews.clear();
    RemoveContourPreview();
    m_store.ClearGeneration();
    // 清除结果同时退出历史显示覆盖，避免后续 tick/投影再次复用旧覆盖。
    m_displayOverride.reset();
    m_displayOverrideRevision = {};
    m_hasPickBeforeOverride = false;
    m_pickBeforeOverride = false;
    m_activeSource.reset(); m_retiredDisplayViews.clear();
    SetDisplayPending(false);
    SurfaceDeterminationState idle;
    idle.isOverlayVisible = GetState().isOverlayVisible;
    idle.is3DVisible = GetState().is3DVisible;
    idle.isSliceVisible = GetState().isSliceVisible;
    m_stateBeforeRequest = idle;
    SetState(std::move(idle));
    return !m_data || m_resultScopes.Clear(*m_data);
}

bool SurfaceDeterminationHostFeature::Impl::ClearResultBinding()
{
    const auto generation = m_store.GetGeneration();
    if (!generation || !m_data) return true;
    const auto binding = m_data->GetDataBinding(m_data->GetDataGraph(), SurfaceContract::GetBindingName(m_activeScope));
    if (!binding || binding->revision != m_resultBinding.revision
        || binding->target != m_resultBinding.target) return true;
    DataTransaction transaction;
    transaction.bindings.push_back({ binding->name,
        binding->revision, true, binding->target, {} });
    return m_resultScopes.Commit(*m_data,std::move(transaction)).status == DataCommitStatus::Succeeded;
}

DataBinding SurfaceDeterminationHostFeature::Impl::GetResultBinding() const
{ return GetResultBinding(m_activeScope); }

DataBinding SurfaceDeterminationHostFeature::Impl::GetResultBinding(const std::string_view scope) const
{
    const auto name = SurfaceContract::GetBindingName(scope);
    return m_data ? m_data->GetDataBinding(m_data->GetDataGraph(), name)
        .value_or(DataBinding{ name, {}, 0 }) : DataBinding{};
}

void SurfaceDeterminationHostFeature::Impl::SetDisplayPending(
    const bool pending, const bool preserveSiblingHighlight) noexcept
{
    m_isDisplayPending = pending;
    m_preserveSiblingHighlightPending = pending && preserveSiblingHighlight;
}

void SurfaceDeterminationHostFeature::Impl::SetDisplayFailure(const std::uint64_t requestId)
{
    SetDisplayPending(true, m_preserveSiblingHighlightPending);
    const auto generation = m_store.GetGeneration();
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    if (m_latestRequestId != 0 && m_state.stage != SurfaceDeterminationStage::Ready
        && (requestId == 0 || requestId != m_latestRequestId)) return;
    if (requestId != 0 && generation) {
        m_state.stage = SurfaceDeterminationStage::Ready;
        m_state.sourceRevision = generation->sourceRevision;
        m_state.resultRevision = generation->resultRevision;
        m_state.pointCount = generation->points->size();
        m_state.objectCount = static_cast<std::uint32_t>(generation->objects->size());
    }
    m_state.failureReason = SurfaceFailureReason::DisplayFailed;
    m_state.errorMessage = m_displayPrepareError.empty()?"Surface candidate is ready; display attachment is pending."
        :"Surface result is ready; display preparation failed: "+m_displayPrepareError;
}

bool SurfaceDeterminationHostFeature::Impl::SetDisplayProjection(const bool preserveObjectSelection)
{
    m_displayGateDirty = true;
    const auto generation = GetDisplayGeneration();
    const bool isPreview = generation && generation->purpose == SurfaceTaskPurpose::Preview;
    // The explicit full preview temporarily takes over rendering. Formal bindings and
    // their visibility preferences survive the preview and resume when it is cleared.
    for (const auto& [revision, display] : m_formalDisplays) {
        auto layer = display.visibility;
        if (isPreview) layer.isVisible = false;
        ApplyLayerVisibility(display.bindings, layer);
    }
    if (!generation || !m_host) return RemoveDisplay(preserveObjectSelection);
    ObserveGenerationSource(generation);
    const auto source = isPreview ? m_previewSource : m_activeSource;
    if (!isPreview) PruneFormalDisplays();
    const auto views = isPreview ? m_previewViews : GetFormalViews(generation->dataRevision);
    bool bindingsChanged = false;
    if (!isPreview) {
        auto& display = GetOrCreateFormalDisplay(*generation, m_config.isOverlayVisible);
        SetFocusedVisibility(display.visibility);
        if (m_displayOperation.operation.requestId == 0) m_displayOperation = display.operation;
        if (!display.bindings.empty()) {
            m_displayOperation = display.operation;
            m_bindings.swap(display.bindings);
            m_displayData = std::move(display.cache);
            bindingsChanged = true;
        }
    }
    if (!GetState().isOverlayVisible || views.empty()) return RemoveDisplay(preserveObjectSelection);
    if (!m_displayData) {
        std::shared_ptr<const FeatureInternal::SpatialMeshSource> display=m_previewDisplay;
        m_displayPrepareError=m_previewDisplayError;
        if(!isPreview) {
            // 按 generation 复用显示缓存：重复 A↔history 不重建；几何解码始终在异步队列，
            // 本调用栈只做缓存查找/绑定，保证点击切换不阻塞 UI。
            const auto key=generation->dataRevision;
            const auto found=m_displayCaches.find(key);
            if(found!=m_displayCaches.end()){
                m_displayData=found->second;
                m_displayCacheSources[key]=generation->sourceRevision;
                m_displayPrepareError.clear();
            } else {
                const auto snapshot=m_data->GetData(m_data->GetDataGraph(),generation->dataRevision);
                const auto* payload=snapshot?dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()):nullptr;
                display=payload?payload->GetDisplaySource():nullptr;
                m_displayPrepareError=payload?payload->GetDisplayError():"Display source metadata is unavailable.";
                if(!display)return false;
                m_displayPrepareError.clear();
                m_displayData=std::make_shared<FeatureInternal::SpatialMeshCache>(std::move(display),m_service->GetReadQueue(),
                    128);
                m_displayCaches.emplace(key,m_displayData);
                m_displayCacheSources[key]=generation->sourceRevision;
            }
            m_displayCacheOrder.erase(std::remove(m_displayCacheOrder.begin(),m_displayCacheOrder.end(),key),
                m_displayCacheOrder.end());
            m_displayCacheOrder.push_back(key);
            // 内存上限：最多保留 3 个 generation 的显示缓存；当前代与 active 代不淘汰。
            const auto active=m_store.GetGeneration();
            const auto activeKey=active?active->dataRevision:DataRevisionRef{};
            while(m_displayCaches.size()>3){
                bool evicted=false;
                for(auto it=m_displayCacheOrder.begin();it!=m_displayCacheOrder.end();++it){
                    if(*it==key||*it==activeKey)continue;
                    m_displayCaches.erase(*it);m_displayCacheSources.erase(*it);
                    m_displayCacheOrder.erase(it);evicted=true;break;
                }
                if(!evicted)break;
            }
        } else {
            if(!display)return false;
            m_displayPrepareError.clear();
            m_displayData=std::make_shared<FeatureInternal::SpatialMeshCache>(std::move(display),m_service->GetReadQueue(),
                128);
        }
    }
    if (m_bindings.empty()) {
        std::vector<OverlayBinding> bindings;
        try {
            if (!BuildBindings(m_displayData, views, source, bindings, isPreview)) return false;
            m_bindings.swap(bindings);
            bindingsChanged = true;
            if (!m_host->SetActiveViews(GetBoundViewIds())) {
                RemoveBindings(m_bindings);
                return false;
            }
        }
        catch (...) { RemoveBindings(bindings); RemoveBindings(m_bindings); return false; }
    }
    if (bindingsChanged && !isPreview) {
        const auto state = GetState();
        if (state.selectedObject && state.selectionGeneration == generation->dataRevision) {
            if (const auto object = generation->GetObjectById(*state.selectedObject))
                ApplyFocusedObjectRange(std::make_pair(object->firstTriangle,
                    object->firstTriangle + object->triangleCount), state.isSelectionIsolated);
        }
    }
    if (preserveObjectSelection) {
        const auto state = GetState();
        ApplyLayerVisibility(m_bindings, {state.isOverlayVisible, state.is3DVisible, state.isSliceVisible});
    } else {
        ApplyLayerVisibility();
    }
    return SendDisplayDelta();
}

void SurfaceDeterminationHostFeature::Impl::SetBindingProjection()
{
    if (!m_isAttached || m_isDetaching || m_isClosing || !m_data) return;
    try {
        const auto binding = GetResultBinding();
        if (binding.revision != m_resultBinding.revision
            || binding.target != m_resultBinding.target) {
            // 外部重新激活（包括 ABA）是新的业务意图；退休旧展示但不写图。
            SetDisplayPending(false);
            m_displayGateDirty = true;
            // 当前显示代切回 active；其他正式代保留各自的图层。
            if (binding.target) {
                if (!PreserveFocusedDisplay()) return;
            } else if (!RemoveAllDisplays()) {
                m_isStaleCleanupPending = true;
            }
            m_resultBinding = binding;
            m_displayOverride.reset();
            m_displayOverrideRevision = {};
            m_hasPickBeforeOverride = false;
            m_pickBeforeOverride = false;
            // 外部重新激活是新的业务意图：旧源的轻量轮廓必须退休，避免与正式显示叠加。
            RemoveContourPreview();
            // 取消高亮的完成端口可能同步回调并解绑或再次改变绑定；先重新核验再投影。
            if (!m_isAttached || m_isClosing || m_isDetaching || !m_data || !m_host) return;
            const auto currentBinding = GetResultBinding();
            if (currentBinding.revision != binding.revision || currentBinding.target != binding.target) return;
            const auto graph = m_data->GetDataGraph();
            const auto snapshot = binding.target ? m_data->GetData(graph, *binding.target) : DataSnapshot{};
            const auto* payload = snapshot
                ? dynamic_cast<const SurfaceGenerationPayload*>(snapshot->payload.get()) : nullptr;
            const auto generation = payload ? payload->GetGeneration() : nullptr;
            const auto source = generation ? m_data->GetImageGrid(graph, generation->sourceRevision) : nullptr;
            if (!generation || !source || !source->data || generation->dataRevision != snapshot->self ||
                generation->resultScope != m_activeScope ||
                generation->purpose != SurfaceTaskPurpose::Determine ||
                !SurfaceContract::GetSourceCurrent(*m_data, graph, generation->sourceRevision,
                                                   generation->sourceBinding) ||
                !SurfaceContract::GetInputsCurrent(*m_data, graph, generation->inputs))
            {
                m_store.ClearGeneration();
                m_displayOverride.reset();
                m_displayOverrideRevision = {};
                m_hasPickBeforeOverride = false;
                m_pickBeforeOverride = false;
                m_activeSource.reset();
                SetDisplayPending(false);
                auto state = GetState();
                m_stateBeforeRequest = {};
                m_stateBeforeRequest.isOverlayVisible = state.isOverlayVisible;
                m_stateBeforeRequest.is3DVisible = state.is3DVisible;
                m_stateBeforeRequest.isSliceVisible = state.isSliceVisible;
                if (state.stage == SurfaceDeterminationStage::Ready) {
                    const bool isVisible = state.isOverlayVisible;
                    const bool is3DVisible = state.is3DVisible;
                    const bool isSliceVisible = state.isSliceVisible;
                    state = {};
                    state.isOverlayVisible = isVisible;
                    state.is3DVisible = is3DVisible;
                    state.isSliceVisible = isSliceVisible;
                    if (binding.target) {
                        state.stage = SurfaceDeterminationStage::Stale;
                        state.failureReason = SurfaceFailureReason::SourceChanged;
                    }
                    SetState(std::move(state));
                }
                return;
            }
            m_store.SetGeneration(snapshot);
            m_displayData.reset();
            // Historical activation is a new display attempt; it does not rewrite graph history.
            m_displayOperation = {};
            m_displayOperation.operation = { std::string(featureId), m_host->GetAttachmentId(), GetNextRequestId() };
            m_displayOperation.stateRevision = 1;
            m_displayOperation.status = HostInternal::FeatureRunStatus::Succeeded;
            m_displayOperation.progress = 1.0;
            m_displayOperation.inputs = generation->inputs;
            if (GetDataRevisionRefValid(generation->meshRevision))
                m_displayOperation.outputs.push_back(generation->meshRevision);
            m_displayOperation.outputs.push_back(snapshot->self);
            auto activeSource = std::make_shared<VtkImageGridView>(*source);
            activeSource->binding = generation->sourceBinding;
            m_activeSource = std::move(activeSource);
            m_resultRevision = std::max(m_resultRevision, generation->resultRevision);
            SurfaceDeterminationState ready;
            ready.stage = SurfaceDeterminationStage::Ready;
            ready.sourceRevision = generation->sourceRevision;
            ready.purpose = generation->purpose;
            ready.resultScope = generation->resultScope;
            ready.isoEstimate = generation->isoEstimate;
            ready.resultRevision = generation->resultRevision;
            ready.progress01 = 1.0;
            ready.pointCount = generation->points ? generation->points->size() : 0;
            ready.objectCount = generation->objects
                ? static_cast<std::uint32_t>(generation->objects->size()) : 0;
            const auto& statistics = payload->GetStatistics();
            ready.acceptedPointCount = statistics.acceptedPointCount;
            ready.lowContrastPointCount = statistics.lowContrastPointCount;
            ready.rejectedPointCount = statistics.rejectedPointCount;
            ready.truncatedPointCount = statistics.truncatedPointCount;
            ready.nonManifoldObjectCount = statistics.nonManifoldObjectCount;
            ready.isOverlayVisible = GetState().isOverlayVisible;
            ready.is3DVisible = GetState().is3DVisible;
            ready.isSliceVisible = GetState().isSliceVisible;
            if (!GetPreviewSnapshot() && (m_latestRequestId == 0
                || GetState().stage == SurfaceDeterminationStage::Ready)) SetState(ready);
            m_stateBeforeRequest = std::move(ready);
            SetDisplayPending(true);
        }
        if (m_isDisplayPending) {
            if (SetDisplayProjection(m_preserveSiblingHighlightPending)) {
                SetDisplayPending(false);
                const std::lock_guard<std::mutex> lock(m_stateMutex);
                if (m_state.failureReason == SurfaceFailureReason::DisplayFailed) {
                    m_state.failureReason = SurfaceFailureReason::None;
                    m_state.errorMessage.clear();
                }
            }
            else { SetDisplayFailure(); }
        }
    }
    catch (...) { SetDisplayFailure(); }
}

void SurfaceDeterminationHostFeature::Impl::SetSourceStale()
{
    // 源已失效时旧源轮廓不可继续显示；即使正式清理待重试也先退休轮廓。
    RemoveContourPreview();
    if (!ClearResultBinding()) {
        m_isStaleCleanupPending = true;
        return;
    }
    const auto previousState = GetState();
    m_store.ClearGeneration();
    m_activeSource.reset();
    SetDisplayPending(false);
    if (!RemoveDisplay()) m_isStaleCleanupPending = true;
    const bool isVisible = GetState().isOverlayVisible;
    SurfaceDeterminationState stale;
    stale.stage = SurfaceDeterminationStage::Stale;
    stale.failureReason = SurfaceFailureReason::SourceChanged;
    stale.requestId = m_latestRequestId != 0
        ? m_latestRequestId : previousState.requestId;
    stale.sourceRevision = previousState.sourceRevision;
    stale.resultRevision = m_resultRevision;
    stale.isOverlayVisible = isVisible;
    stale.is3DVisible = GetState().is3DVisible;
    stale.isSliceVisible = GetState().isSliceVisible;
    stale.errorMessage = "Surface source changed before commit.";
    SetState(std::move(stale));
}

void SurfaceDeterminationHostFeature::Impl::SetRequestComplete(SurfaceJobComplete complete)
{
    const auto item = m_requests.find(complete.requestId);
    if (item == m_requests.end()) return;
    RequestEntry request = std::move(item->second);
    m_requests.erase(item);
    request.operation.stateRevision += m_service->GetExecutionState(complete.requestId).stateRevision;
    auto operation = request.operation;
    const bool isLatest = complete.requestId == m_latestRequestId;
    auto& result = complete.result;
    const auto purpose = SurfaceContract::GetPurpose(request.params);
    if (request.isSourceChanged || !GetRequestInputsSame(request))
    {
        result.status = SurfaceResultStatus::Failed;
        result.failureReason = SurfaceFailureReason::SourceChanged;
        result.message = "Surface source changed before commit.";
    }
    else if (request.isSuperseded) {
        result.status = SurfaceResultStatus::Cancelled;
        result.failureReason = SurfaceFailureReason::Cancelled;
        result.message = "Surface request was superseded in its scope and purpose.";
    }
    else if (result.status == SurfaceResultStatus::Succeeded && purpose == SurfaceTaskPurpose::Determine
        && request.params.sourcePolicy == DataPublishPolicy::RequireCurrentInputs) {
        const auto current = GetResultBinding(request.params.resultScope);
        if (current.revision != request.resultBinding.revision || current.target != request.resultBinding.target) {
            result.status = SurfaceResultStatus::Cancelled;
            result.failureReason = SurfaceFailureReason::Cancelled;
            result.message = "Surface result binding changed before commit.";
        }
    }
    auto callbackResult = BuildResult(complete.requestId, result.status, result.failureReason,
        result.sourceRevision, 0, result.points.size(), static_cast<std::uint32_t>(result.objects.size()), result.message);
    FillSurfaceMetricTotals(callbackResult, result.objects);
    callbackResult.purpose = purpose;
    callbackResult.resultScope = request.params.resultScope;
    callbackResult.isoEstimate = result.isoEstimate;
    DataSnapshot published;
    if (result.status == SurfaceResultStatus::Succeeded) {
        try {
            if (purpose == SurfaceTaskPurpose::Determine) {
                published = SetRequestSucceeded(request, std::move(result), complete.requestId,std::move(complete.meshes));
                if (!published) {
                    callbackResult.status = SurfaceResultStatus::Failed;
                    callbackResult.failureReason = SurfaceFailureReason::PublishFailed;
                    callbackResult.message = "Surface candidate could not be published.";
                }
            }
            else if (isLatest) SetTransientResult(request, result, complete.requestId,std::move(complete.meshes));
        }
        catch (...) {
            callbackResult.status = SurfaceResultStatus::Failed;
            callbackResult.failureReason = SurfaceFailureReason::BudgetExceeded;
            callbackResult.message = "Surface candidate allocation failed.";
        }
    }
    if (callbackResult.status != SurfaceResultStatus::Succeeded && isLatest && m_isAttached) {
        SurfaceAlgorithmResult failure;
        failure.status = callbackResult.status; failure.failureReason = callbackResult.failureReason;
        failure.message = callbackResult.message;
        SetRequestFailed(request, failure);
    }
    if (published) {
        const auto* payload = dynamic_cast<const SurfaceGenerationPayload*>(published->payload.get());
        const auto generation = payload->GetGeneration();
        callbackResult.isPublished = true;
        callbackResult.isActivated = request.params.sourcePolicy == DataPublishPolicy::RequireCurrentInputs;
        callbackResult.dataRevision = generation->dataRevision;
        callbackResult.meshRevision = generation->meshRevision;
        callbackResult.resultRevision = generation->resultRevision;
        callbackResult.pointCount = generation->points->size();
        callbackResult.objectCount = static_cast<std::uint32_t>(generation->objects->size());
        operation.outputs = { generation->meshRevision, generation->dataRevision };
    }
    if (isLatest && m_isAttached && callbackResult.status == SurfaceResultStatus::Succeeded
        && request.params.sourcePolicy != DataPublishPolicy::AllowHistoricalResult
        && (m_isDisplayPending
            || (published && GetResultBinding(request.params.resultScope).target != published->self))) {
        callbackResult.failureReason = SurfaceFailureReason::DisplayFailed;
        callbackResult.message = "Surface calculation completed; display has not followed the result.";
    }
    operation.status = callbackResult.status == SurfaceResultStatus::Succeeded ? HostInternal::FeatureRunStatus::Succeeded
        : callbackResult.status == SurfaceResultStatus::Cancelled ? HostInternal::FeatureRunStatus::Cancelled : HostInternal::FeatureRunStatus::Failed;
    operation.progress = callbackResult.status == SurfaceResultStatus::Succeeded ? 1.0 : 0.0;
    operation.stateRevision += 2;
    if (m_isAttached && operation.operation.requestId >= m_lastOperation.operation.requestId) m_lastOperation = operation;
    if (m_latestRequestId == complete.requestId) m_latestRequestId = 0;
    SendComplete(std::move(request.onComplete), std::move(callbackResult),
        request.source->binding ? request.source->binding->revision : 0, std::move(request.completeActive));
}

void SurfaceDeterminationHostFeature::Impl::SetRequestFailed(
    const RequestEntry& request,
    const SurfaceAlgorithmResult& result)
{
    if (result.failureReason == SurfaceFailureReason::SourceChanged || !GetRequestInputsSame(request))
    {
        if (m_activeSource && !GetSourceSame(m_activeSource)) SetSourceStale();
        else {
            auto state = m_stateBeforeRequest;
            state.stage = SurfaceDeterminationStage::Stale;
            state.failureReason = SurfaceFailureReason::SourceChanged;
            state.requestId = GetState().requestId;
            state.sourceRevision = request.source->data->self;
            SetState(std::move(state));
        }
        return;
    }
    const std::lock_guard<std::mutex> lock(m_stateMutex);
    if (m_stateBeforeRequest.stage == SurfaceDeterminationStage::Ready) {
        m_state = m_stateBeforeRequest;
        return;
    }
    const auto requestId = m_state.requestId;
    m_state = m_stateBeforeRequest;
    m_state.requestId = requestId;
    m_state.sourceRevision = request.source && request.source->data ? request.source->data->self : DataRevisionRef{};
    m_state.stage = result.status == SurfaceResultStatus::Cancelled
        ? SurfaceDeterminationStage::Cancelled
        : SurfaceDeterminationStage::Failed;
    m_state.failureReason = result.failureReason;
    m_state.progress01 = 0.0;
    m_state.errorMessage = result.message;
}

std::shared_ptr<SurfaceGenerationSnapshot> SurfaceDeterminationHostFeature::Impl::BuildGeneration(
    const RequestEntry &request, SurfaceAlgorithmResult &result, const std::uint64_t requestId,
    const bool isFormal)
{
    if (!result.prepared || result.points.empty() || result.triangleIndices.empty() || result.objects.empty()
        || result.triangleValidity.size() != result.triangleIndices.size() / 3) return {};
    const auto* image = dynamic_cast<const ImageGrid3DPayload*>(request.source->data->payload.get());
    if (!image || image->GetGeometry().coordinateFrame.empty()) return {};
    SurfaceGenerationSnapshot generation;
    generation.inputs = request.operation.inputs;
    // 只有 SelectionOnly 的 analysisRoi 产生选片；LocalSurface 的 ROI 是起轮廓域。
    if (request.inputs.roi && request.params.surfaceRoiMode == SurfaceRoiMode::SelectionOnly)
        generation.selection=std::make_shared<const MeshReadArray<SurfaceSelectionPiece>>(result.prepared->selection);
    generation.selectedAreaMM2=result.selectedAreaMM2;generation.selectionToleranceMM=result.selectionToleranceMM;
    generation.execution = result.execution;
    generation.interfaces =
        std::make_shared<const std::vector<SurfaceInterfaceRecord>>(std::move(result.interfaces));
    generation.requestId = requestId;
    generation.purpose = SurfaceContract::GetPurpose(request.params);
    generation.resultScope = request.params.resultScope;
    generation.coordinateFrame = image->GetGeometry().coordinateFrame;
    generation.modelUnit = request.params.modelUnit;
    generation.requestedParams = request.params;
    generation.requestedParams.targetViews = {};
    generation.resolvedParams = result.resolvedParams;
    generation.canonicalParameters = SurfaceContract::BuildParameters(
        generation.requestedParams, generation.resolvedParams, generation.coordinateFrame, WorkLimit(m_config.maxWorkingBytes));
    generation.sourceBinding = request.source->binding;
    if (isFormal) {
        generation.meshRevision = request.inputs.parent?request.inputs.parent->meshRevision:DataRevisionRef{ m_data->CreateDataEntityId(), 1 };
        generation.dataRevision = { m_data->CreateDataEntityId(), 1 };
        generation.resultRevision = m_resultRevision + 1;
    }
    generation.sourceRevision = result.sourceRevision;
    generation.parameterFingerprint = result.parameterFingerprint;
    generation.algorithmRevision = result.algorithmRevision;
    generation.method = result.method;
    generation.isoEstimate = result.isoEstimate;
    generation.points = std::make_shared<const MeshReadArray<SurfacePointRecord>>(result.prepared->points);
    generation.triangleIndices = std::make_shared<const MeshReadArray<std::uint32_t>>(result.prepared->triangles);
    generation.triangleValidity = std::make_shared<const MeshReadArray<std::uint8_t>>(result.prepared->validity);
    generation.objects = std::make_shared<const MeshReadArray<SurfaceObjectRecord>>(result.prepared->objects);
    if(request.inputs.parent){generation.points=request.inputs.parent->points;generation.triangleIndices=request.inputs.parent->triangleIndices;generation.triangleValidity=request.inputs.parent->triangleValidity;generation.objects=request.inputs.parent->objects;generation.interfaces=request.inputs.parent->interfaces;}
    return std::make_shared<SurfaceGenerationSnapshot>(std::move(generation));
}

void SurfaceDeterminationHostFeature::Impl::SetTransientResult(const RequestEntry& request,
    SurfaceAlgorithmResult& result, const std::uint64_t requestId,
    SurfacePreparedMeshes display)
{
    const auto purpose = SurfaceContract::GetPurpose(request.params);
    SetBindingProjection(); // 先吸收其他通道刚发布的正式槽，供预览退出时恢复。
    SurfaceDeterminationState ready = m_stateBeforeRequest;
    ready.stage = SurfaceDeterminationStage::Ready;
    ready.failureReason = SurfaceFailureReason::None;
    ready.errorMessage.clear(); ready.requestId = requestId;
    ready.sourceRevision = result.sourceRevision; ready.progress01 = 1.0;
    ready.purpose = purpose; ready.resultScope = request.params.resultScope;
    ready.isoEstimate = result.isoEstimate;
    if (purpose == SurfaceTaskPurpose::Preview) {
        const auto preview = BuildGeneration(request, result, requestId, false);
        if (!preview) throw std::runtime_error("Invalid surface preview");
        ready.pointCount = preview->points->size(); ready.objectCount = static_cast<std::uint32_t>(preview->objects->size());
        ready.isObjectPickingEnabled=false;
        ready.acceptedPointCount = 0; ready.rejectedPointCount = ready.pointCount;
        if (!PreserveFocusedDisplay(false)) return;
        { const std::lock_guard<std::mutex> lock(m_stateMutex); m_preview = preview; }
        m_previewSource = request.source; m_previewViews = request.views;m_previewDisplay=std::move(display.display);m_previewDisplayError=std::move(display.displayError);
        SetState(ready);
        SetDisplayPending(!SetDisplayProjection());
        if (m_isDisplayPending) SetDisplayFailure();
    }
}

DataSnapshot SurfaceDeterminationHostFeature::Impl::SetRequestSucceeded(
    const RequestEntry& request, SurfaceAlgorithmResult result, const std::uint64_t requestId,SurfacePreparedMeshes prepared)
{
    // 本路径的正式几何全部走 PagedArray 文件后备，不再有依赖隐式上下文的 DataArray；
    // 显式存储 owner 仍覆盖本作用域内的候选构建，离开作用域只影响新分配。
    ResultArrayStorage publicationStorage(WorkLimit(m_config.maxWorkingBytes).GetBound(8 * 1024 * 1024));
    if (!GetRequestInputsSame(request) || m_resultRevision == std::numeric_limits<std::uint64_t>::max())
        return {};
    const auto publicationStarted = std::chrono::steady_clock::now();
    std::size_t publicationBytes = GetRetainedBytes();
    const auto charge = [&](std::size_t count, std::size_t width) {
        if (count > (SIZE_MAX - publicationBytes) / width)
            return false;
        publicationBytes += count * width;
        return true; // 正式结果由后备存储保活，总逻辑字节数不作为驻留准入。
    };
    if(!result.prepared || !charge(result.points.GetResidentBytes(),1) || !charge(result.triangleIndices.GetResidentBytes(),1)
        || !charge(result.triangleValidity.GetResidentBytes(),1) || !charge(result.objects.GetResidentBytes(),1)
        || !charge(result.selection.GetResidentBytes(),1))throw std::bad_alloc{};
    result.execution.estimatedWorkingBytes =
        std::max(result.execution.estimatedWorkingBytes, publicationBytes);
    const auto stagedGeneration = BuildGeneration(request, result, requestId, true);
    if (!stagedGeneration) return {};
    const auto meshRef = stagedGeneration->meshRevision;
    const auto generationRef = stagedGeneration->dataRevision;
    auto mesh=std::move(prepared.measurement);
    if(request.inputs.parent) {
        const auto existing=m_data->GetData(m_data->GetDataGraph(),request.inputs.parent->meshRevision);
        mesh=existing?std::dynamic_pointer_cast<const SurfaceMeshPayload>(existing->payload):nullptr;
    }
    if(!mesh||!mesh->GetValid())return {};
    const auto& expected = request.resultBinding;
    DataTransaction transaction;
    transaction.policy = request.params.sourcePolicy;
    const bool isHistorical = request.params.sourcePolicy == DataPublishPolicy::AllowHistoricalResult;
    if (!isHistorical) {
        for (const auto& input : request.operation.inputs) {
            if (input.source == request.source->data->self) continue;
            DataExpectation expectation;
            expectation.kind = DataExpectationKind::EntityHead;
            expectation.entityId = input.source.entityId;
            expectation.expectedGeneration = input.source.generation;
            transaction.expectations.push_back(expectation);
        }
        DataExpectation sourceExpected;
        sourceExpected.kind = DataExpectationKind::EntityHead;
        sourceExpected.entityId = request.source->data->self.entityId;
        sourceExpected.expectedGeneration = request.source->data->self.generation;
        transaction.expectations.push_back(sourceExpected);
        if (request.source->binding) {
            sourceExpected = {};
            sourceExpected.kind = DataExpectationKind::Binding;
            sourceExpected.binding = request.source->binding->name;
            sourceExpected.expectedBindingRevision = request.source->binding->revision;
            sourceExpected.isTargetChecked = true;
            sourceExpected.expectedTarget = request.source->data->self;
            transaction.expectations.push_back(sourceExpected);
        }
    }
    // 每个正式代使用独立 operationId：数据图按“生产者+操作+类型”识别可替换结果，
    // 共用同一操作会把上一代当作被替换结果并退役；带请求代后旧表面作为历史保留，
    // 直到用户显式卸载（与 PartSegmentation 的独立 Start 语义一致）。
    const DataProvenance provenance{ std::string(featureId),
        "global-automatic-surface:" + std::to_string(requestId),
        std::to_string(stagedGeneration->algorithmRevision),
        stagedGeneration->canonicalParameters };
    std::vector<DataInputRef> generationInputs = request.operation.inputs;
    {
        if(!request.inputs.parent)transaction.outputs.push_back(
            {meshRef.entityId, 0, DataTypes::surfaceMesh, request.operation.inputs, mesh, provenance});
        generationInputs.push_back({"mesh", meshRef});
    }
    if (stagedGeneration->selection) {
        if(!prepared.selection||!prepared.selection->GetValid())return {};
        const DataRevisionRef selectionRef{m_data->CreateDataEntityId(),1};stagedGeneration->selectionMeshRevision=selectionRef;
        transaction.outputs.push_back({selectionRef.entityId,0,DataTypes::surfaceMesh,{{"measurement-parent",meshRef},{"analysis-roi",*request.params.analysisRoi}},std::move(prepared.selection),provenance});
        generationInputs.push_back({"selection-mesh",selectionRef});
    }
    stagedGeneration->execution.publicationPreparationMs +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - publicationStarted)
            .count();
    transaction.outputs.push_back({generationRef.entityId, 0, surfaceGenerationType,
        std::move(generationInputs),
        std::make_shared<const SurfaceGenerationPayload>(stagedGeneration,
            SurfaceGenerationPayload::Statistics{result.acceptedPointCount, result.lowContrastPointCount,
                result.rejectedPointCount, result.truncatedPointCount, result.nonManifoldObjectCount},result.prepared,std::move(prepared.display),std::move(prepared.displayError),
                g_surfaceOrdinalNext.fetch_add(1,std::memory_order_relaxed)), provenance});
    if (!isHistorical) transaction.bindings.push_back({ expected.name,
        expected.revision, true, expected.target, generationRef });

    const auto previousVisibility = GetState();
    decltype(m_formalViewIntents) publishedViews;
    publishedViews.emplace(generationRef, request.views);
    const auto data = m_data;
    publicationStorage.Finish();
    auto committed = m_resultScopes.Commit(*data,std::move(transaction));
    if (committed.status != DataCommitStatus::Succeeded
        && committed.status != DataCommitStatus::SucceededHistorical) {
        return {};
    }
    // 从这里起正式结果已经有效；显示失败不回滚业务数据。
    const auto published = committed.published.back();
    m_resultRevision = std::max(m_resultRevision, stagedGeneration->resultRevision);
    if (m_isAttached && m_data == data && request.completeActive && request.completeActive->load())
        m_formalViewIntents.merge(publishedViews);
    if (isHistorical || requestId != m_latestRequestId) {
        if (isHistorical && m_isAttached && requestId == m_latestRequestId) {
            auto ready = GetState();
            ready.stage = SurfaceDeterminationStage::Ready; ready.progress01 = 1.0;
            ready.purpose = SurfaceTaskPurpose::Determine; ready.resultScope = request.params.resultScope;
            ready.resultRevision = stagedGeneration->resultRevision;
            ready.sourceRevision = stagedGeneration->sourceRevision;
            ready.isoEstimate = stagedGeneration->isoEstimate;
            ready.pointCount = stagedGeneration->points->size(); ready.objectCount = static_cast<std::uint32_t>(stagedGeneration->objects->size());
            ready.acceptedPointCount = result.acceptedPointCount; ready.rejectedPointCount = result.rejectedPointCount;
            SetState(std::move(ready));
        }
        return published;
    }
    if (!m_isAttached || !m_data || !request.completeActive
        || !request.completeActive->load()) return published;
    try {
        const bool hasFormal = !m_formalDisplays.empty() || m_store.GetGeneration();
        // Publishing a new generation must leave an in-flight historical reader
        // in charge of its own completion and retirement.
        if (!PreserveFocusedDisplay(false)) return published;
        m_activeScope = request.params.resultScope;
        { const std::lock_guard<std::mutex> lock(m_stateMutex); m_preview.reset(); }
        m_previewDisplay.reset();
        m_previewSource.reset(); m_previewViews.clear();
        // 正式结果一旦发布，轻量轮廓必须由产品主动移除，不能依赖宿主在终态回调里兜底。
        RemoveContourPreview();
        m_resultBinding = std::move(committed.bindings.back());
        m_store.SetGeneration(published);
        // 新正式结果即成为当前代：退出历史显示覆盖，重新生成后显示新结果而非旧历史。
        m_displayOverride.reset();
        m_displayOverrideRevision = {};
        m_hasPickBeforeOverride = false;
        m_pickBeforeOverride = false;
        m_displayOperation = request.operation;
        m_displayOperation.status = HostInternal::FeatureRunStatus::Succeeded;
        m_displayOperation.progress = 1.0;
        m_displayOperation.stateRevision += 2;
        for (const auto& output : committed.published) m_displayOperation.outputs.push_back(output->self);
        auto& display = GetOrCreateFormalDisplay(*stagedGeneration,
            hasFormal ? m_config.isOverlayVisible : previousVisibility.isOverlayVisible);
        display.operation = m_displayOperation;
        if (!hasFormal) {
            display.visibility.is3DVisible = previousVisibility.is3DVisible;
            display.visibility.isSliceVisible = previousVisibility.isSliceVisible;
        }
        m_activeSource = request.source;
        m_resultRevision = std::max(m_resultRevision, stagedGeneration->resultRevision);
        SurfaceDeterminationState ready;
        ready.stage = SurfaceDeterminationStage::Ready;
        ready.requestId = requestId;
        ready.purpose = SurfaceTaskPurpose::Determine;
        ready.resultScope = request.params.resultScope;
        ready.sourceRevision = stagedGeneration->sourceRevision;
        ready.isoEstimate = stagedGeneration->isoEstimate;
        ready.resultRevision = stagedGeneration->resultRevision;
        ready.progress01 = 1.0;
        ready.pointCount = stagedGeneration->points->size();
        ready.acceptedPointCount = result.acceptedPointCount;
        ready.lowContrastPointCount = result.lowContrastPointCount;
        ready.rejectedPointCount = result.rejectedPointCount;
        ready.truncatedPointCount = result.truncatedPointCount;
        ready.objectCount = static_cast<std::uint32_t>(
            stagedGeneration->objects->size());
        ready.nonManifoldObjectCount = result.nonManifoldObjectCount;
        ready.isOverlayVisible = display.visibility.isVisible;
        ready.is3DVisible = display.visibility.is3DVisible.value_or(true);
        ready.isSliceVisible = display.visibility.isSliceVisible.value_or(true);
        // observer 可能已经接纳下一请求；旧提交不得覆盖新的 Preparing/requestId。
        if (m_latestRequestId == requestId) SetState(ready);
        m_stateBeforeRequest = std::move(ready);
        SetDisplayPending(true);
        SetBindingProjection();
    }
    catch (...) { SetDisplayFailure(requestId); }
    return published;
}

FeatureDataContract SurfaceDeterminationHostFeature::GetDataContract() const
{
    return {{{"source-volume", DataFacets::scalarGrid3D, true},
             {"analysis-roi", DataFacets::roiGeometry, false},
             {"material-labels", DataFacets::labelMap3D, false},
             {"initial-surface", DataFacets::surfaceMesh, false}},
            {{"mesh", DataTypes::surfaceMesh, {DataFacets::surfaceMesh}},
             {"generation", surfaceGenerationType, {surfaceGenerationFacet}}}};
}

SurfaceDeterminationHostFeature::SurfaceDeterminationHostFeature(
    SurfaceDeterminationConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config)))
{
}

SurfaceDeterminationHostFeature::~SurfaceDeterminationHostFeature() noexcept =
    default;

std::string_view
SurfaceDeterminationHostFeature::GetFeatureId() const noexcept
{
    return featureId;
}

bool SurfaceDeterminationHostFeature::AttachHost(
    const HostFeatureContext& context)
{
    if (!m_impl) return false;
    const auto attachmentId = context.host ? context.host->GetAttachmentId() : 0;
    // B4 attach transaction: validate and reserve before any attach-side effect.
    // A real Host always assigns a non-zero id; zero would silently lose the
    // operation-state provider (REV5 residual risk R-B4B-03).
    if (attachmentId == 0) {
        std::cerr << "[SurfaceDetermination] Attach rejected: attachment id is 0.\n";
        return false;
    }
    // Exception-safe reservation: unwinding before commit revokes the provider.
    struct Reservation final {
        const HostFeature* feature;
        const std::uint64_t id;
        bool hasProvider = false;
        bool committed = false;
        ~Reservation()
        {
            if (committed || !hasProvider) return;
            FeatureInternal::UnregisterOperationStateProvider(feature, id);
        }
    } reservation{this, attachmentId};
    if (!FeatureInternal::RegisterOperationStateProvider(this, attachmentId, m_impl.get())) {
        std::cerr << "[SurfaceDetermination] Attach rejected: operation-state provider registration failed.\n";
        return false;
    }
    reservation.hasProvider = true;
    bool isAttached = false;
    try {
        isAttached = m_impl->AttachHost(context);
    }
    catch (...) {
        std::cerr << "[SurfaceDetermination] Attach rejected: exception during fresh attach; rolled back.\n";
        isAttached = false;
    }
    if (!isAttached) {
        // Impl rolled back its fresh-attach state; Reservation revokes the provider.
        return false;
    }
    m_impl->m_registeredFeature = this;
    m_impl->m_attachmentId = attachmentId;
    reservation.committed = true;
    return true;
}

bool SurfaceDeterminationHostFeature::DetachHost()
{
    // 注销已在 Impl::DetachHost() 的无异常提交段、取消回调之前完成；
    // 外层不得再碰 provider 字段，否则会误删取消回调中重新挂接的登记。
    return !m_impl || m_impl->DetachHost();
}

bool SurfaceDeterminationHostFeature::OnHostTick()
{
    return m_impl && m_impl->OnHostTick();
}

SurfaceDeterminationAdmission
SurfaceDeterminationHostFeature::SendRequest(
    SurfaceDeterminationRequest request,
    SurfaceDeterminationCallback onComplete)
{
    return m_impl
        ? m_impl->SendRequest(
            std::move(request), std::move(onComplete))
        : SurfaceDeterminationAdmission{
            SurfaceAdmissionStatus::Unavailable, 0 };
}

SurfaceDeterminationState
SurfaceDeterminationHostFeature::GetState() const
{
    return m_impl ? m_impl->GetState() : SurfaceDeterminationState{};
}

std::optional<SurfaceVisibilityRequest>
SurfaceDeterminationHostFeature::GetGenerationVisibility(const DataRevisionRef generation) const
{
    return m_impl ? m_impl->GetGenerationVisibility(generation) : std::nullopt;
}

DataCommitResult SurfaceDeterminationHostFeature::RetireGeneration(
    DataRevisionRef generation, DataRevisionRef mesh, const std::vector<DataBinding>& retained)
{
    return m_impl ? m_impl->RetireGeneration(generation, mesh, retained) : DataCommitResult{};
}

std::shared_ptr<const SurfaceGenerationSnapshot>
SurfaceDeterminationHostFeature::GetSurfaceSnapshot() const
{
    return m_impl ? m_impl->GetSurfaceSnapshot() : nullptr;
}

std::shared_ptr<const SurfaceGenerationSnapshot>
SurfaceDeterminationHostFeature::GetSurfaceSnapshot(const std::string_view scope) const
{ return m_impl ? m_impl->GetSurfaceSnapshot(scope) : nullptr; }

std::shared_ptr<const SurfaceGenerationSnapshot>
SurfaceDeterminationHostFeature::GetSurfaceSnapshot(const DataRevisionRef revision) const
{ return m_impl ? m_impl->GetSurfaceSnapshot(revision) : nullptr; }

std::shared_ptr<const SurfaceGenerationSnapshot>
SurfaceDeterminationHostFeature::GetPreviewSnapshot() const
{ return m_impl ? m_impl->GetPreviewSnapshot() : nullptr; }

bool SurfaceDeterminationHostFeature::GetHasContourPreview() const
{ return m_impl ? m_impl->GetHasContourPreview() : false; }

std::size_t SurfaceDeterminationHostFeature::GetContourPreviewPlaneCount() const
{ return m_impl ? m_impl->GetContourPreviewPlaneCount() : 0; }

std::array<double, 6> SurfaceDeterminationHostFeature::GetContourPreviewBounds() const
{ return m_impl ? m_impl->GetContourPreviewBounds() : std::array<double, 6>{ 0, 0, 0, 0, 0, 0 }; }

SurfacePointDiagnostic SurfaceDeterminationHostFeature::GetPointDiagnostic(
    const DataRevisionRef revision, const std::uint64_t pointIndex) const
{
    return m_impl ? m_impl->GetPointDiagnostic(revision, pointIndex) : SurfacePointDiagnostic{};
}

SurfaceRestoreState SurfaceDeterminationHostFeature::GetResultValidity(const DataRevisionRef revision) const
{
    return m_impl ? m_impl->GetResultValidity(revision) : SurfaceRestoreState{};
}
bool SurfaceDeterminationHostFeature::SetDisplayedGeneration(const DataRevisionRef generation)
{
    return m_impl ? m_impl->SetDisplayedGeneration(generation) : false;
}
std::optional<std::uint64_t> SurfaceDeterminationHostFeature::GetSurfaceDisplayOrdinal(
    const DataRevisionRef generation) const
{
    return m_impl ? m_impl->GetSurfaceDisplayOrdinal(generation) : std::nullopt;
}
