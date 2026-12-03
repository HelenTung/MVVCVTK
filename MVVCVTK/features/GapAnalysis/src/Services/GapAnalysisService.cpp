#include "../GapParentRecord.h"
#include "../Host/GapHostDiagnostics.h"
#include "Services/GapAnalysisService.h"

#include "Data/DataPayloads.h"
#include "LabelMapBuilder.h"
#include "MappedArrayStorage.h"
#include "BackedVtkArray.h"
#include "PagedArray.h"
#include "FeatureSupport/ReadTaskQueue.h"
#include <numeric>
#include "GapInputBuffer.h"
#include "GapKernelBridge.h"
#include "GapPerfLog.h"
#include "Render/Contracts/OverlayService.h"
#include "Render/Strategies/GapOverlayStrategies.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <vtkCellArray.h>
#include <vtkIdList.h>
#include <vtkPoints.h>
#include <vtkTriangleFilter.h>
#include <vtkDataArray.h>
#include <vtkFlyingEdges3D.h>
#include <vtkImageData.h>
#include <vtkIntArray.h>
#include <vtkMatrix3x3.h>
#include <vtkObjectFactory.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace {
const DataTypeId gapVoidTableType{"org.mvvcvtk.gap-analysis.void-table", 1};
const DataTypeId gapStatisticsType{"org.mvvcvtk.gap-analysis.statistics", 1};
class KernelOwnedIntArray final : public vtkIntArray {
public:
    static KernelOwnedIntArray* New();
    vtkTypeMacro(KernelOwnedIntArray, vtkIntArray);

    void SetOwner(std::shared_ptr<const void> owner)
    {
        m_owner = std::move(owner);
    }

    bool GetOwnerReady() const noexcept
    {
        return m_owner != nullptr;
    }

protected:
    KernelOwnedIntArray() = default;
    ~KernelOwnedIntArray() override
    {
        // 外部数组只借用 kernel owner；先断开裸指针，再让 owner 调用 bridge 配对释放。
        this->SetArray(nullptr, 0, 1);
        m_owner.reset();
    }

private:
    std::shared_ptr<const void> m_owner;
};

vtkStandardNewMacro(KernelOwnedIntArray);

// The wait callback only submits work. Retirement drains that bounded handoff;
// the independently owned work can still be inside the host notification.
class WorkerExitWait final {
public:
    explicit WorkerExitWait(std::shared_ptr<FeatureInternal::ReadTaskQueue> reads,
        std::function<void()> onClosingExit = {})
        : m_state(std::make_shared<Notification>(std::move(reads), std::move(onClosingExit)))
        , m_context(std::make_unique<NotificationOwner>(m_state)) {}

    bool GetIsClosingWake() const noexcept { return bool(m_state->onClosingExit); }

    bool Arm(HANDLE worker)
    {
        using Failure = GapInternal::WorkerExitArmFailure;
        const auto failure = GapInternal::workerExitArmFailureForTest;
        if (failure) {
            GapInternal::workerExitArmFailureForTest = nullptr;
            if (*failure == Failure::CreateWork) return false;
        }
        m_notification = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
            const std::unique_ptr<NotificationOwner> owner(static_cast<NotificationOwner*>(context));
            const auto& state = **owner;
            if (!state.onClosingExit) {
                state.reads->SendPendingIfNeeded();
                return;
            }
            try {
                if (!state.reads->GetIsStopping() && !state.isRetired.load())
                    state.onClosingExit();
            } catch (...) {}
        }, m_context.get(), nullptr);
        if (!m_notification) return false;

        const auto process = GetCurrentProcess();
        if (failure && *failure == Failure::DuplicateHandle) return false;
        if (!DuplicateHandle(process, worker, process, &m_handle, SYNCHRONIZE, FALSE, 0))
            return false;
        if (failure && *failure == Failure::CreateWait) return false;
        m_wait = CreateThreadpoolWait([](PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
            static_cast<WorkerExitWait*>(context)->Dispatch();
        }, this, nullptr);
        if (!m_wait) return false;
        SetThreadpoolWait(m_wait, m_handle, nullptr);
        return true;
    }

    ~WorkerExitWait()
    {
        m_state->isRetired.store(true);
        if (m_wait) {
            SetThreadpoolWait(m_wait, nullptr, nullptr);
            WaitForThreadpoolWaitCallbacks(m_wait, TRUE);
            CloseThreadpoolWait(m_wait);
            // Only an installed wait can replay a retired read wake.
            if (!GetIsClosingWake()) Dispatch();
        }
        if (m_handle) CloseHandle(m_handle);
        if (m_notification) CloseThreadpoolWork(m_notification);
    }

private:
    struct Notification {
        Notification(std::shared_ptr<FeatureInternal::ReadTaskQueue> queue,
            std::function<void()> notify)
            : reads(std::move(queue)), onClosingExit(std::move(notify)) {}

        const std::shared_ptr<FeatureInternal::ReadTaskQueue> reads;
        const std::function<void()> onClosingExit;
        std::atomic<bool> isRetired{false};
    };
    using NotificationOwner = std::shared_ptr<Notification>;

    void Dispatch() noexcept
    {
        if (!m_context) return;
        // Exactly one dispatch, from the wait or after its callbacks drain.
        (void)m_context.release();
        SubmitThreadpoolWork(m_notification);
    }

    const NotificationOwner m_state;
    std::unique_ptr<NotificationOwner> m_context;
    HANDLE m_handle = nullptr;
    PTP_WAIT m_wait = nullptr;
    PTP_WORK m_notification = nullptr;
};
}

// GapAnalysis 的并发与显示编排边界：后台 worker 只消费不可变体素/参数快照并一次性提交结果；
// 宿主 view 线程通过独立状态机消费终态、创建 overlay。分析状态、显示阶段和 overlay 可见意图互不推导。
class GapAnalysisService::Impl final {
public:
    std::function<void()> onWorkAvailable;
    Impl() = default;
    ~Impl();

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    bool SetGapInput(vtkSmartPointer<vtkImageData> image);
    void SetSurface(const GapSurfaceParams& params);
    void SetVoid(const GapVoidParams& params);
    bool StartAsync(std::function<void(bool isSuccess)> onComplete);
    void StopAsync();
    bool GetDoneEvent();
    void SendCallback();
    GapAnalysisState GetAnalysisState() const;
    HostInternal::FeatureOperationState GetExecutionState() const;
    void SetExecutionState(HostInternal::FeatureRunStatus status);
    bool GetDisplayOn() const { return GetViewThread() && !m_displayOverlayBindings.empty(); }
    std::vector<VoidRegion> GetVoidRegions() const;
    GapStatistics GetStatistics() const;
    bool ExportResults(const std::string& filePath) const;
    vtkSmartPointer<vtkPolyData> BuildVoidMesh() const;
    vtkSmartPointer<vtkImageData> BuildLabelImage() const;
    bool GetLabelStorageTransferred() const;

    bool StartView(GapViewRequest request, std::function<void(bool)> onComplete);
    bool SwitchOverlay();
    bool SetDisplay(const GapDisplayParams& params, std::function<bool()> acceptDisplay);
    std::optional<std::array<double,2>> GetDisplayRange() const {
        return GetViewThread() && m_displayData && m_displayData->hasRegions
            ? std::optional<std::array<double,2>>(m_displayData->mappingRange):std::nullopt;
    }
    GapDisplayParams GetDisplayParams() const
    { return GetViewThread() && m_displayData ? m_displayData->params : GapDisplayParams{}; }
    bool ExitView();
    bool ClearView();
    bool GetWorkerExited(bool wakeClosingOwner = false);
    bool GetViewOn() const;
    bool GetDisplayTickNeeded() const;
    void PumpReads();
    GapDisplayLoadState GetDisplayLoadState() const;
    GapDisplayCacheStats GetDisplayCacheStats() const;
    bool SetObjectSelection(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,
        std::optional<std::int32_t> regionId,bool isolated,const std::function<bool()>& accept);
    std::optional<std::int32_t> GetPickedRegion(const std::string& viewId,int x,int y,vtkRenderer* renderer);
    std::shared_ptr<FeatureInternal::ReadTaskQueue> GetReadQueue() const {return m_reads;}
    bool OnDisplayTick(vtkSmartPointer<vtkImageData> inputImage);
    bool GetCompletedResult(GapAnalysisResult& result);
    bool SetCommittedView(
        VtkLabelMapSnapshot labels,
        VtkSurfaceMeshSnapshot mesh,const DataRevisionRef& result,const std::optional<GapDisplayParams>& inherited={});
    void SetViewCommitFailed();

private:
    class KernelModule final {
    public:
        explicit KernelModule(HMODULE module) noexcept
            : m_module(module)
        {
        }

        ~KernelModule() noexcept
        {
            if (m_module) {
                FreeLibrary(m_module);
            }
        }

        KernelModule(const KernelModule&) = delete;
        KernelModule& operator=(const KernelModule&) = delete;
        KernelModule(KernelModule&&) = delete;
        KernelModule& operator=(KernelModule&&) = delete;

        HMODULE Get() const noexcept
        {
            return m_module;
        }

    private:
        HMODULE m_module = nullptr;
    };

    struct InputData final {
        GapInputBuffer volume;
        vtkSmartPointer<vtkImageData> image;
        vtkSmartPointer<vtkImageData> validityMask;
        VtkImageGridSnapshot graphOwner;
    };

    using InputSnapshot = std::shared_ptr<const InputData>;

    struct KernelBatch final {
        std::function<bool(const std::string&)> exportResults;
        GapKernelHeader header{};
        std::vector<GapKernelRegion> regions;
        vtkSmartPointer<vtkImageData> labelImage;
    };

    struct KernelSinkContext final {
        const Impl* owner = nullptr;
        vtkImageData* inputImage = nullptr;
        KernelBatch* output = nullptr;
        std::shared_ptr<const KernelModule> moduleOwner;
        std::uint64_t expectedLabelCount = 0;
    };

    enum class GapViewPhase {
        // 没有活动显示会话。
        Idle,
        // worker 已接纳任务，tick 只轮询原子终态。
        AwaitingResult,
        // 本次终态已回调并处理，后续 tick 不重复挂载或报错。
        Consumed
    };

    struct GapParamSnapshot {
        // StartAsync 从 m_paramsMutex 下复制；worker 将 isoValue 映射为 DefX 表面阈值。
        GapSurfaceParams surfParams;
        // 随任务按值冻结；worker 只把灰度边界和最小体积映射给私有算法内核。
        GapVoidParams voidParams;
        RoiReadSnapshot evaluationRoi,detectionRoi;
        GapRoiPolicy roiPolicy=GapRoiPolicy::WholeIfIntersects;
        std::shared_ptr<const GapAnalysisResult> parent;
        std::shared_ptr<const DataArray<VoidRegion>> parentVoids;
    };

    struct GapOverlayBinding {
        // 已挂载 overlay 的宿主 service 共享 owner；SetOverlayOff 用它执行 Remove 后清空 binding。
        std::shared_ptr<OverlayService> service;
        // 与 service 中同一 overlay 实例的共享 owner，确保 RemoveOverlay 前对象仍有效。
        std::shared_ptr<FeatureOverlay> overlay;
        std::string viewId;
    };

    void SetCompletionCallback(std::function<void(bool)> callback);
    void SetCallbackReady(bool isSuccess);
    bool GetMeshVisible(vtkSmartPointer<vtkPolyData> voidMesh) const;
    bool GetLabelExtent(vtkSmartPointer<vtkImageData> labelImage) const;
    static std::optional<std::filesystem::path> GetModulePath(
        HMODULE module);
    static std::optional<std::filesystem::path> GetRuntimePath(
        const std::filesystem::path& directory);
    static std::optional<std::wstring> GetEnvValue(
        const wchar_t* name);
    static bool GetPathEqual(
        const std::filesystem::path& left,
        const std::filesystem::path& right);
    static std::optional<std::filesystem::path> GetKernelPath();
    static bool GetValidityMaskValid(
        vtkImageData* image,
        vtkImageData* validityMask);
    bool BuildInputBuffer(
        vtkSmartPointer<vtkImageData> image,
        vtkImageData* validityMask,
        GapInputBuffer& out) const;
    bool BuildInputSnapshot(
        vtkSmartPointer<vtkImageData> image,
        vtkSmartPointer<vtkImageData> validityMask,
        InputSnapshot& out,
        VtkImageGridSnapshot graphOwner = nullptr) const;
    bool BuildInputSnapshot(
        VtkImageGridSnapshot graphInput,
        InputSnapshot& out) const;
    bool BuildKernelResult(
        const GapInputBuffer& volume,
        const GapParamSnapshot& params,
        vtkImageData* image,
        vtkImageData* validityMask,
        KernelBatch& result) const;
    static std::int32_t MVVCVTK_GAP_KERNEL_CALL SetKernelResult(
        const GapKernelResultView* result,
        void* context) noexcept;
    bool BuildResultPayload(
        KernelBatch& batch,
        vtkImageData* inputImage,
        const GapVoidParams& voidParams,
        GapAnalysisResult& result,
        const std::shared_ptr<DataArrayStorage>& storage) const;
    bool SetRoiEvaluation(const GapParamSnapshot& params,vtkImageData* validityMask,GapAnalysisResult& result,
        const std::shared_ptr<DataArrayStorage>& storage) const;
    bool GetRequestValid(
        const GapSurfaceConfig& surface,
        const GapVoidParams& voidParams) const;
    vtkSmartPointer<vtkImageData> BuildLabelImage(
        const std::int32_t* labelData,
        std::size_t labelCount,
        vtkImageData* inputImage,
        std::shared_ptr<const void> labelOwner) const;

    InputSnapshot GetInputSnapshot() const;
    GapParamSnapshot GetParamSnapshot() const;
    void StartWorker(
        InputSnapshot inputSnapshot,
        GapParamSnapshot params);
    static std::shared_ptr<const LabelMap3DPayload> CreateLabelPayload(
        vtkImageData*, const GridGeometry3D&, const std::atomic<bool>&,const char* id="GapAnalysis.labels");
    static std::shared_ptr<const RecordTablePayload> CreateVoidTable(
        const DataArray<VoidRegion>&, const std::atomic<bool>&,const DataArray<GapSurfaceRange>* ranges=nullptr);
    static std::shared_ptr<const RecordTablePayload> CreateStatisticsTable(
        const GapStatistics&);
    void StopWorker();
    bool JoinExitedWorker(std::unique_ptr<WorkerExitWait>& retiredWake);
    void SetAnalysisState(GapAnalysisState state);

    bool SetOverlayOff() noexcept;
    bool SetStoredView(std::shared_ptr<const GapDisplayData> display,
        const std::function<bool()>& acceptDisplay = {});
    bool ExitViewState();
    void ClearDisplayState();
    bool SetViewThread();
    bool GetViewBound() const;
    bool GetViewThreadReady() const;
    bool GetViewThread() const;
    bool ClearViewThread();
    double GetDisplayIso(
        const GapInputBuffer& inputSnapshot,
        const GapSurfaceConfig& surface) const;

    // callbackMutex 同时保护 active/pending callback 与 pending success payload。
    std::mutex m_callbackMutex;
    // 当前任务尚未完成的 callback；StartAsync 替换，SetCallbackReady 完成时移出。
    std::function<void(bool)> m_completionCallback;
    // 已完成 callback 的 pending 槽；存在未消费回调时 StartAsync 拒绝新任务，避免结果被覆盖。
    std::function<void(bool)> m_nextCallback;
    // 与 m_nextCallback 同一锁事务发布的单任务结果快照。
    bool m_isNextOk = false;
    // pending callback 门铃；SetCallbackReady 最后置位，GetDoneEvent 用 exchange 保证一次消费。
    std::atomic<bool> m_hasCallback{ false };

    // inputMutex 保护当前不可变体素快照 shared owner；worker 按值领取 owner 后不再访问该槽。
    mutable std::mutex m_inputMutex;
    // 两种输入入口最终都提交同一只读 float VTK 快照及其连续体素别名。
    InputSnapshot m_inputSnapshot;

    // paramsMutex 把两个可变参数对象作为同一份任务配置复制边界。
    mutable std::mutex m_paramsMutex;
    // 输入标量域表面参数；GetParamSnapshot 按值冻结，worker 当前消费其中 isoValue。
    GapSurfaceParams m_surfParams;
    // 灰度边界与最小体积由私有内核消费；其余 ABI 保留字段不参与计算。
    GapVoidParams m_voidParams;

    // resultMutex 保护完整结果 payload；读取入口只在锁内取得值或 VTK owner，复制/构建均在锁外。
    mutable std::mutex m_resultMutex;
    // 最近一次 worker 提交的结果真源；新任务启动前清空，label 与按需 mesh 在同一事务中发布。
    GapAnalysisResult m_result;

    // workerMutex 只串行化 std::thread 槽的 join/替换，不保护算法 payload。
    mutable std::mutex m_workerMutex;
    // Impl 唯一拥有的 worker 线程；复用或析构前由 owner 接管点 join，禁止越过 Impl 生命周期。
    std::thread m_workerThread;
    const std::shared_ptr<FeatureInternal::ReadTaskQueue> m_reads=std::make_shared<FeatureInternal::ReadTaskQueue>();
    std::atomic<bool> m_isReading{false};
    std::unique_ptr<WorkerExitWait> m_workerExitWake;
    // stopMutex 只线性化取消与终态发布；算法内部仍通过原子值协作式观察。
    mutable std::mutex m_stopMutex;
    // 取消请求轴：StopAsync 置位，下一次被接受的 StartAsync 清零。
    std::atomic<bool> m_isStopping{ false };
    // 分析执行轴：入口发布 Idle/Running/前置失败，worker 发布终态；它不表达 view/overlay 是否开启。
    std::atomic<int> m_analysisState{ static_cast<int>(GapAnalysisState::Idle) };
    mutable std::mutex m_executionMutex;
    HostInternal::FeatureOperationState m_execution;

    // 显示会话只允许绑定的宿主线程访问；线程 id 由独立 mutex 保护，VTK/overlay 调用不持该锁。
    mutable std::mutex m_viewThreadMutex;
    std::thread::id m_viewThreadId;
    // StartView 过滤并保留 3D target 的 shared owner，ClearDisplayState 统一释放。
    std::vector<std::shared_ptr<OverlayService>> m_meshTargets;
    std::map<OverlayService*,std::string> m_viewIds;
    // 2D target 的 [orientation, service] shared owner；orientation 在创建 slice overlay 时固化。
    std::vector<std::pair<Orientation, std::shared_ptr<OverlayService>>> m_sliceTargets;
    // 当前已实际 Attach 的 service/strategy 对；SetOverlayOff 逐项 Remove 后清空。
    std::vector<GapOverlayBinding> m_displayOverlayBindings;
    // 成功结果中 3D void mesh 的只读强引用；隐藏 overlay 时保留，退出或新会话时清空。
    vtkSmartPointer<vtkPolyData> m_displayVoidMesh;
    // 成功结果中 2D label image 的只读强引用；完整继承输入快照几何，生命周期和 mesh 缓存一致。
    vtkSmartPointer<vtkImageData> m_displayLabelImage;
    std::shared_ptr<const GapDisplayData> m_displayData;
    std::string m_displayError;
    std::shared_ptr<FeatureInternal::SpatialMeshCache> m_displayCache;
    std::optional<std::pair<std::uint64_t,std::uint64_t>> m_selectionRange;
    std::optional<std::int32_t> m_selectedRegion;
    bool m_isSelectionIsolated=false;
    // 显示缓存必须由正式 revision 的 typed view 持有，不再把 worker candidate 当成权威 owner。
    VtkSurfaceMeshSnapshot m_displayMeshOwner;
    VtkLabelMapSnapshot m_displayLabelOwner;
    // StartView 保存的 ISO 来源配方；接纳 worker 前用冻结输入的 min/max 解析，结束会话时清空。
    GapSurfaceConfig m_displaySurfaceConfig;
    // StartView 保存的 void 参数值副本；接纳 worker 时同步写入参数槽，结束会话时清空。
    GapVoidParams m_displayVoidParams;
    std::function<void(bool)> m_viewCallback;
    bool m_isExitPending = false;
    // 显示会话阶段只表达输入等待、结果等待与终态消费，不混入 worker 或 overlay 显隐状态。
    std::atomic<GapViewPhase> m_viewPhase{ GapViewPhase::Idle };
    // overlay 可见意图轴：用户可独立切换；关闭只卸载显示，不取消分析或丢弃缓存结果。
    bool m_isOverlayOn = false;
};

void GapAnalysisService::Impl::SetCompletionCallback(std::function<void(bool)> callback)
{
    std::lock_guard<std::mutex> lk(m_callbackMutex);
    m_completionCallback = std::move(callback);
}

void GapAnalysisService::Impl::SetCallbackReady(bool isSuccess)
{
    std::lock_guard<std::mutex> lk(m_callbackMutex);
    if (!m_completionCallback) {
        return;
    }

    // 完成路径把任务回调与 isSuccess 移入 pending 槽；门铃最后置位，供宿主线程领取。
    m_nextCallback = std::move(m_completionCallback);
    m_completionCallback = nullptr;
    m_isNextOk = isSuccess;
    m_hasCallback.store(true);
}

bool GapAnalysisService::Impl::GetDoneEvent()
{
    // exchange 保证同一 pending callback 只向轮询方报告一次；payload 仍由 SendCallback 在锁内取走。
    return m_hasCallback.exchange(false);
}

void GapAnalysisService::Impl::SendCallback()
{
    std::function<void(bool)> callback;
    bool isSuccess = false;
    {
        std::lock_guard<std::mutex> lk(m_callbackMutex);
        callback = std::move(m_nextCallback);
        m_nextCallback = nullptr;
        isSuccess = m_isNextOk;
    }

    // 回调可能触发 UI、VTK 或服务调用；锁外执行避免插件内部状态和宿主回调互相重入死锁。
    if (callback) {
        callback(isSuccess);
    }
}

bool GapAnalysisService::Impl::GetMeshVisible(vtkSmartPointer<vtkPolyData> voidMesh) const
{
    return voidMesh
        && voidMesh->GetNumberOfPoints() > 0
        && voidMesh->GetNumberOfCells() > 0;
}

bool GapAnalysisService::Impl::GetLabelExtent(vtkSmartPointer<vtkImageData> labelImage) const
{
    if (!labelImage) {
        return false;
    }

    int labelDims[3] = { 0, 0, 0 };
    labelImage->GetDimensions(labelDims);
    return labelDims[0] > 0 && labelDims[1] > 0 && labelDims[2] > 0;
}

std::optional<std::filesystem::path>
GapAnalysisService::Impl::GetModulePath(HMODULE module)
{
    constexpr std::size_t initialSize = 1024;
    constexpr std::size_t maxSize = 32768;
    std::vector<wchar_t> buffer(initialSize);
    while (buffer.size() <= maxSize) {
        SetLastError(ERROR_SUCCESS);
        const DWORD copied = GetModuleFileNameW(
            module,
            buffer.data(),
            static_cast<DWORD>(buffer.size()));
        if (copied == 0) {
            return std::nullopt;
        }
        if (copied < buffer.size()) {
            return std::filesystem::path(
                std::wstring(buffer.data(), copied));
        }
        if (buffer.size() == maxSize) {
            return std::nullopt;
        }
        buffer.resize((std::min)(buffer.size() * 2, maxSize));
    }
    return std::nullopt;
}

std::optional<std::filesystem::path>
GapAnalysisService::Impl::GetRuntimePath(
    const std::filesystem::path& directory)
{
    if (directory.empty() || !directory.is_absolute()) {
        return std::nullopt;
    }

    std::error_code error;
    const auto kernelCandidate =
        directory / L"GapKernel.dll";
    if (!std::filesystem::is_regular_file(kernelCandidate, error)
        || error) {
        return std::nullopt;
    }
    const auto kernelPath = std::filesystem::canonical(
        kernelCandidate, error);
    if (error) {
        return std::nullopt;
    }

    const auto defxPath =
        kernelPath.parent_path() / L"DefXAnalysis.dll";
    if (!std::filesystem::is_regular_file(defxPath, error)
        || error) {
        return std::nullopt;
    }
    return kernelPath;
}

std::optional<std::wstring>
GapAnalysisService::Impl::GetEnvValue(const wchar_t* name)
{
    if (!name || *name == L'\0') {
        return std::nullopt;
    }

    SetLastError(ERROR_SUCCESS);
    DWORD bufferSize = GetEnvironmentVariableW(name, nullptr, 0);
    if (bufferSize == 0) {
        return GetLastError() == ERROR_ENVVAR_NOT_FOUND
            ? std::nullopt : std::optional<std::wstring>(L"");
    }

    for (;;) {
        std::vector<wchar_t> buffer(bufferSize);
        const DWORD copied = GetEnvironmentVariableW(
            name, buffer.data(), bufferSize);
        if (copied == 0) {
            return std::wstring{};
        }
        if (copied < bufferSize) {
            return std::wstring(buffer.data(), copied);
        }
        bufferSize = copied;
    }
}

bool GapAnalysisService::Impl::GetPathEqual(
    const std::filesystem::path& left,
    const std::filesystem::path& right)
{
    std::error_code error;
    if (std::filesystem::equivalent(left, right, error) && !error) {
        return true;
    }

    const auto leftPath = left.lexically_normal().native();
    const auto rightPath = right.lexically_normal().native();
    return CompareStringOrdinal(
        leftPath.c_str(), static_cast<int>(leftPath.size()),
        rightPath.c_str(), static_cast<int>(rightPath.size()),
        TRUE) == CSTR_EQUAL;
}

std::optional<std::filesystem::path>
GapAnalysisService::Impl::GetKernelPath()
{
    // 1. SDK/宿主通过 Feature 专属环境变量给出受信任绝对目录；
    // 一旦显式配置，非法路径必须失败，不能再回退到其他搜索来源。
    const auto runtimeValue = GetEnvValue(
        L"MVVCVTK_GAP_RUNTIME_DIR");
    if (runtimeValue) {
        const std::filesystem::path runtimeDir(*runtimeValue);
        const auto configuredPath = GetRuntimePath(runtimeDir);
        if (!configuredPath) {
            std::wcerr
                << L"[GapAnalysis] Invalid MVVCVTK_GAP_RUNTIME_DIR: "
                << runtimeDir.native() << L'\n' << std::flush;
            return std::nullopt;
        }
        return configuredPath;
    }

    // 2. 源码构建或随应用部署只接受进程目录中的成对 runtime。
    const auto processPath = GetModulePath(nullptr);
    if (processPath) {
        const auto localPath = GetRuntimePath(
            processPath->parent_path());
        if (localPath) {
            return localPath;
        }
    }
    return std::nullopt;
}

GapAnalysisService::Impl::~Impl()
{
    {const std::lock_guard<std::mutex> lock(m_reads->mutex);m_reads->StopLocked();}
    if (GetViewOn()) {
        if (GetViewThread()) {
            ExitViewState();
        }
        else {
            std::cerr << "[GapAnalysis] Active view must exit on its bound host thread before destruction."
                << std::endl;
            assert(false && "GapAnalysisService destroyed before owner-thread ExitView");
        }
    }
    StopAsync();
    StopWorker();
}

GapAnalysisService::GapAnalysisService()
    : m_impl(std::make_unique<Impl>())
{
}

GapAnalysisService::~GapAnalysisService() = default;

bool GapAnalysisService::SetGapInput(vtkSmartPointer<vtkImageData> image)
{
    return m_impl->SetGapInput(std::move(image));
}

void GapAnalysisService::SetSurface(const GapSurfaceParams& params)
{
    m_impl->SetSurface(params);
}

void GapAnalysisService::SetVoid(const GapVoidParams& params)
{
    m_impl->SetVoid(params);
}

bool GapAnalysisService::StartAsync(std::function<void(bool isSuccess)> onComplete)
{
    return m_impl->StartAsync(std::move(onComplete));
}

void GapAnalysisService::StopAsync()
{
    m_impl->StopAsync();
}

bool GapAnalysisService::GetDoneEvent()
{
    return m_impl->GetDoneEvent();
}

void GapAnalysisService::SendCallback()
{
    m_impl->SendCallback();
}

GapAnalysisState GapAnalysisService::GetAnalysisState() const
{
    return m_impl->GetAnalysisState();
}

HostInternal::FeatureOperationState GapAnalysisService::GetExecutionState() const
{
    return m_impl->GetExecutionState();
}

bool GapAnalysisService::GetDisplayOn() const
{
    return m_impl->GetDisplayOn();
}

std::vector<VoidRegion> GapAnalysisService::GetVoidRegions() const
{
    return m_impl->GetVoidRegions();
}

GapStatistics GapAnalysisService::GetStatistics() const
{
    return m_impl->GetStatistics();
}

bool GapAnalysisService::ExportResults(const std::string& filePath) const
{
    return m_impl->ExportResults(filePath);
}

vtkSmartPointer<vtkPolyData> GapAnalysisService::BuildVoidMesh() const
{
    return m_impl->BuildVoidMesh();
}

vtkSmartPointer<vtkImageData> GapAnalysisService::BuildLabelImage() const
{
    return m_impl->BuildLabelImage();
}

bool GapAnalysisService::GetLabelStorageTransferred() const
{
    return m_impl->GetLabelStorageTransferred();
}

bool GapAnalysisService::StartView(
    GapViewRequest request,
    std::function<void(bool)> onComplete)
{
    return m_impl->StartView(std::move(request), std::move(onComplete));
}

bool GapAnalysisService::SwitchOverlay()
{
    return m_impl->SwitchOverlay();
}

std::optional<std::array<double,2>> GapAnalysisService::GetDisplayRange() const { return m_impl->GetDisplayRange(); }

bool GapAnalysisService::SetDisplay(const GapDisplayParams& params, std::function<bool()> acceptDisplay)
{
    return m_impl->SetDisplay(params, std::move(acceptDisplay));
}

GapDisplayParams GapAnalysisService::GetDisplayParams() const
{
    return m_impl->GetDisplayParams();
}

bool GapAnalysisService::ExitView()
{
    return m_impl->ExitView();
}

bool GapAnalysisService::ClearView()
{
    return m_impl->ClearView();
}

bool GapAnalysisService::GetWorkerExited()
{
    return m_impl->GetWorkerExited();
}

bool GapAnalysisService::GetViewOn() const
{
    return m_impl->GetViewOn();
}

bool GapAnalysisService::GetDisplayTickNeeded() const
{
    return m_impl->GetDisplayTickNeeded();
}
std::shared_ptr<FeatureInternal::ReadTaskQueue> GapAnalysisService::GetReadQueue() const
{
    return m_impl->GetReadQueue();
}
GapDisplayLoadState GapAnalysisService::GetDisplayLoadState() const {return m_impl->GetDisplayLoadState();}
GapDisplayCacheStats GapAnalysisService::GetDisplayCacheStats() const {return m_impl->GetDisplayCacheStats();}
bool GapAnalysisService::SetObjectSelection(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,
    std::optional<std::int32_t> regionId,bool isolated,std::function<bool()> accept)
{
    return m_impl->SetObjectSelection(range,regionId,isolated,accept);
}
std::optional<std::int32_t> GapAnalysisService::GetPickedRegion(const std::string& viewId,int x,int y,vtkRenderer* renderer)
{
    return m_impl->GetPickedRegion(viewId,x,y,renderer);
}

bool GapAnalysisService::OnDisplayTick(vtkSmartPointer<vtkImageData> inputImage)
{
    return m_impl->OnDisplayTick(std::move(inputImage));
}

bool GapAnalysisService::GetCompletedResult(GapAnalysisResult& result)
{
    return m_impl->GetCompletedResult(result);
}

bool GapAnalysisService::SetCommittedView(
    VtkLabelMapSnapshot labels,
    VtkSurfaceMeshSnapshot mesh,const DataRevisionRef& result,const std::optional<GapDisplayParams>& inherited)
{
    return m_impl->SetCommittedView(
        std::move(labels), std::move(mesh),result,inherited);
}

void GapAnalysisService::SetViewCommitFailed()
{
    m_impl->SetViewCommitFailed();
}

bool GapAnalysisService::Impl::SetGapInput(vtkSmartPointer<vtkImageData> image) {
    // 输入替换分三条路径：
    // A. 转换失败：退休旧快照，非 Running 时发布 Failed；运行中任务继续持有自己的旧 owner。
    // B. owner 分配失败：与转换失败保持相同状态语义。
    // C. 成功：与 StartAsync 在 workerMutex 下串行，替换输入；非 Running 时同时退休旧结果并回到 Idle。
    InputSnapshot snapshot;
    if (!BuildInputSnapshot(std::move(image), nullptr, snapshot)) {
        InputSnapshot retiredSnapshot;
        GapAnalysisResult retiredResult;
        {
            std::lock_guard<std::mutex> workerLock(m_workerMutex);
            {
                std::lock_guard<std::mutex> inputLock(m_inputMutex);
                retiredSnapshot = std::move(m_inputSnapshot);
            }
            if (GetAnalysisState() != GapAnalysisState::Running) {
                std::lock_guard<std::mutex> resultLock(m_resultMutex);
                retiredResult = std::move(m_result);
                m_result = {};
                SetAnalysisState(GapAnalysisState::Failed);
            }
        }
        return false;
    }

    // 输入、旧结果和执行状态作为一次提交与 StartAsync 串行，不能覆盖刚发布的 Running。
    InputSnapshot retiredSnapshot;
    GapAnalysisResult retiredResult;
    {
        std::lock_guard<std::mutex> workerLock(m_workerMutex);
        {
            std::lock_guard<std::mutex> inputLock(m_inputMutex);
            retiredSnapshot = std::move(m_inputSnapshot);
            m_inputSnapshot = std::move(snapshot);
        }
        if (GetAnalysisState() != GapAnalysisState::Running) {
            std::lock_guard<std::mutex> resultLock(m_resultMutex);
            retiredResult = std::move(m_result);
            m_result = {};
            SetAnalysisState(GapAnalysisState::Idle);
        }
    }
    return true;
}

void GapAnalysisService::Impl::SetSurface(const GapSurfaceParams& params) {
    std::lock_guard<std::mutex> lk(m_paramsMutex);
    m_surfParams = params;
}

void GapAnalysisService::Impl::SetVoid(const GapVoidParams& params) {
    std::lock_guard<std::mutex> lk(m_paramsMutex);
    m_voidParams = params;
}

bool GapAnalysisService::Impl::StartAsync(std::function<void(bool isSuccess)> onComplete) {
    std::unique_ptr<WorkerExitWait> retiredWake;
    // 1. workerMutex 串行化线程对象接管；Running 请求不替换当前任务或 callback。
    std::lock_guard<std::mutex> workerLock(m_workerMutex);
    if (GetAnalysisState() == GapAnalysisState::Running) {
        return false;
    }

    // pending callback 尚未由宿主消费时拒绝新任务，保证单槽结果不会被后一任务覆盖。
    {
        std::lock_guard<std::mutex> callbackLock(m_callbackMutex);
        if (m_completionCallback || m_nextCallback) {
            return false;
        }
    }

    // 2. 上一轮已结束线程在复用 std::thread 前必须 join；此处不会与新 worker 并行。
    if (!JoinExitedWorker(retiredWake)) return false;

    // 回调先进入任务槽；输入校验失败时，若存在回调也按同一 pending 通道发布 false。
    SetCompletionCallback(std::move(onComplete));

    // 输入已由隔离入口固化为最小只读快照；worker 只持有不可变 owner。
    auto inputSnapshot = GetInputSnapshot();
    if (!inputSnapshot || !inputSnapshot->volume.GetVoxelReady()
        || !inputSnapshot->image) {
        SetAnalysisState(GapAnalysisState::Failed);
        SetCallbackReady(false);
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(m_resultMutex);
        m_result = {};
    }

    // 3. 结果清场完成后再发布新执行状态；与 StopAsync 串行后，
    // 新任务的取消起点和 Running 状态属于同一提交。
    {
        std::lock_guard<std::mutex> stopLock(m_stopMutex);
        m_isStopping.store(false);
        SetAnalysisState(GapAnalysisState::Running);
    }

    // 4. worker 只捕获不可变输入快照和参数值副本。线程创建失败必须同步回滚 Running，
    // 否则服务会留下一个永远没有 worker 的假运行状态。
    try {
        m_workerThread = std::thread(
            [this, input = std::move(inputSnapshot),
                params = GetParamSnapshot(), onWork = onWorkAvailable]() mutable {
                StartWorker(std::move(input), std::move(params));
                try { if (onWork) onWork(); } catch (...) {}
            });
    }
    catch (...) {
        SetAnalysisState(GapAnalysisState::Failed);
        SetCallbackReady(false);
        return false;
    }
    {
        const std::lock_guard<std::mutex> lock(m_reads->mutex);
        m_reads->CancelLocked();
    }
    return true;
}

void GapAnalysisService::Impl::StopAsync() {
    {const std::lock_guard<std::mutex> lock(m_reads->mutex);m_reads->CancelLocked();}
    // 取消与 worker 的成功发布线性化；返回仍不表示线程已退出。
    std::lock_guard<std::mutex> stopLock(m_stopMutex);
    m_isStopping.store(true);
    const auto state = GetExecutionState().status;
    if (state == HostInternal::FeatureRunStatus::Preparing || state == HostInternal::FeatureRunStatus::Running)
        SetExecutionState(HostInternal::FeatureRunStatus::Stopping);
}

HostInternal::FeatureOperationState GapAnalysisService::Impl::GetExecutionState() const
{
    const std::lock_guard<std::mutex> lock(m_executionMutex);
    return m_execution;
}

void GapAnalysisService::Impl::SetExecutionState(const HostInternal::FeatureRunStatus status)
{
    const std::lock_guard<std::mutex> lock(m_executionMutex);
    if (m_execution.status == status) return;
    m_execution.status = status;
    m_execution.progress = status == HostInternal::FeatureRunStatus::Ready ? 1.0 : 0.0;
    ++m_execution.stateRevision;
}

GapAnalysisState GapAnalysisService::Impl::GetAnalysisState() const {
    return static_cast<GapAnalysisState>(m_analysisState.load());
}

std::vector<VoidRegion> GapAnalysisService::Impl::GetVoidRegions() const {
    std::lock_guard<std::mutex> lk(m_resultMutex);
    return {m_result.voids.begin(),m_result.voids.end()};
}

GapStatistics GapAnalysisService::Impl::GetStatistics() const
{
    std::lock_guard<std::mutex> lock(m_resultMutex);
    return m_result.isSucceeded
        ? m_result.statistics : GapStatistics{};
}

bool GapAnalysisService::Impl::ExportResults(const std::string& filePath) const
{
    if (filePath.empty() || filePath.find('\0') != std::string::npos) {
        return false;
    }
    std::function<bool(const std::string&)> exportResults;
    {
        const std::lock_guard<std::mutex> lock(m_resultMutex);
        if (!m_result.isSucceeded) return false;
        exportResults = m_result.exportResults;
    }
    try {
        return exportResults && exportResults(filePath);
    }
    catch (...) {
        return false;
    }
}

vtkSmartPointer<vtkPolyData> GapAnalysisService::Impl::BuildVoidMesh() const {
    vtkSmartPointer<vtkPolyData> voidMesh;
    {
        std::lock_guard<std::mutex> lk(m_resultMutex);
        if (!m_result.isSucceeded || !m_result.labelImage) {
            return nullptr;
        }
        voidMesh = m_result.voidMesh;
    }

    if (!voidMesh) {
        return nullptr;
    }

    // 显示缓存保持只读；显式读取 API 返回独立副本，避免调用方修改后污染重新显示。
    auto meshCopy = vtkSmartPointer<vtkPolyData>::New();
    meshCopy->DeepCopy(voidMesh);
    return meshCopy;
}

vtkSmartPointer<vtkImageData> GapAnalysisService::Impl::BuildLabelImage() const {
    vtkSmartPointer<vtkImageData> labelImage;
    {
        std::lock_guard<std::mutex> lk(m_resultMutex);
        labelImage = m_result.labelImage;
    }
    if (!labelImage) {
        return nullptr;
    }

    auto imageCopy = vtkSmartPointer<vtkImageData>::New();
    imageCopy->DeepCopy(labelImage);
    return imageCopy;
}

bool GapAnalysisService::Impl::GetLabelStorageTransferred() const
{
    std::lock_guard<std::mutex> lock(m_resultMutex);
    auto* scalars = m_result.labelImage
        && m_result.labelImage->GetPointData()
        ? m_result.labelImage->GetPointData()->GetScalars()
        : nullptr;
    const auto* owned = KernelOwnedIntArray::SafeDownCast(scalars);
    return owned && owned->GetOwnerReady();
}

bool GapAnalysisService::Impl::StartView(
    GapViewRequest request,
    std::function<void(bool)> onComplete) {
    // 新会话采用“局部准备 -> worker 接纳 -> 可见状态提交”三段事务：
    // 1. 在不改变旧会话的前提下验证线程、参数、目标并冻结 image+mask。
    // 2. 串行领取 worker/callback 槽；只有线程对象成功启动才算接纳。
    // 3. 接纳后才卸载旧 overlay，并一次性提交新 target、callback 和显示阶段。
    if (!GetViewThreadReady()) {
        std::cerr << "[GapAnalysis] Display activation rejected: view thread mismatch." << std::endl;
        return false;
    }
    if (!GetRequestValid(request.surface, request.voidParams)) {
        return false;
    }

    std::vector<std::shared_ptr<OverlayService>> meshTargets;
    meshTargets.reserve(request.meshTargets.size());
    for (auto& target : request.meshTargets) {
        if (target) {
            meshTargets.push_back(std::move(target));
        }
    }

    std::vector<std::pair<Orientation, std::shared_ptr<OverlayService>>>
        sliceTargets;
    sliceTargets.reserve(request.sliceTargets.size());
    for (auto& target : request.sliceTargets) {
        if (target.second) {
            sliceTargets.push_back(std::move(target));
        }
    }

    if (meshTargets.empty() && sliceTargets.empty()) {
        std::cerr << "[GapAnalysis] Display activation skipped: no overlay target was provided." << std::endl;
        return false;
    }

    InputSnapshot inputSnapshot;
    const bool hasGraphInput = request.graphInput != nullptr;
    GapPerf::Timer perfInput;
    if ((hasGraphInput
            && (request.inputImage || request.validityMask))
        || !(hasGraphInput
            ? BuildInputSnapshot(
                std::move(request.graphInput),
                inputSnapshot)
            : BuildInputSnapshot(
                std::move(request.inputImage),
                std::move(request.validityMask),
                inputSnapshot))) {
        return false;
    }
    GapPerf::Log("input.snapshot",perfInput.GetMs());

    GapParamSnapshot params = GetParamSnapshot();
    params.surfParams = {};
    params.surfParams.isoValue = static_cast<float>(
        GetDisplayIso(inputSnapshot->volume, request.surface));
    params.surfParams.background = request.surface.backgroundMean;
    params.surfParams.material = request.surface.materialMean;
    params.voidParams = request.voidParams;
    params.evaluationRoi=request.evaluationRoi;params.detectionRoi=request.detectionRoi;params.roiPolicy=request.roiPolicy;
    if (params.roiPolicy!=GapRoiPolicy::InsideOnly && params.roiPolicy!=GapRoiPolicy::WholeIfIntersects) return false;
    if (request.isEvaluationOnly) {
        if(request.savedParent){params.parent=request.savedParent;params.parentVoids=request.savedParentVoids;}
        else{std::lock_guard<std::mutex> resultLock(m_resultMutex);if(!m_result.isSucceeded || !m_result.parent)return false;params.parent=m_result.parent;}
        if(!inputSnapshot->graphOwner || !params.parent || params.parent->sourceRevision!=inputSnapshot->graphOwner->data->self)return false;
        if (params.parent->detectionParameters.isoValue!=params.surfParams.isoValue
            || params.parent->detectionParameters.background!=params.surfParams.background
            || params.parent->detectionParameters.material!=params.surfParams.material) return false;
    }
    if (!std::isfinite(params.surfParams.isoValue)
        || !std::isfinite(params.surfParams.background)
        || !std::isfinite(params.surfParams.material)) {
        return false;
    }

    const bool wasViewBound = GetViewBound();
    if (!SetViewThread()) {
        return false;
    }

    GapAnalysisResult retiredResult;
    std::unique_ptr<WorkerExitWait> retiredWake;
    {
        std::lock_guard<std::mutex> workerLock(m_workerMutex);
        if (GetAnalysisState() == GapAnalysisState::Running
            || m_viewPhase.load() == GapViewPhase::AwaitingResult
            || m_isExitPending) {
            if (!wasViewBound) {
                ClearViewThread();
            }
            return false;
        }

        if (!JoinExitedWorker(retiredWake)) {
            if (!wasViewBound) ClearViewThread();
            return false;
        }

        {
            std::lock_guard<std::mutex> callbackLock(m_callbackMutex);
            if (m_completionCallback || m_nextCallback
                || m_hasCallback.load()) {
                if (!wasViewBound) {
                    ClearViewThread();
                }
                return false;
            }
        }

        // 取消锁覆盖 Running 提交和线程接纳；构造失败时可以恢复原状态，
        // 而不会抹除一个已经返回给调用方的并发 StopAsync。
        std::lock_guard<std::mutex> stopLock(m_stopMutex);
        const auto oldState = GetAnalysisState();
        const bool wasStopping = m_isStopping.load();
        {
            std::lock_guard<std::mutex> resultLock(m_resultMutex);
            retiredResult = std::move(m_result);
            m_result = {};
        }
        m_isStopping.store(false);
        SetAnalysisState(GapAnalysisState::Running);

        try {
            m_workerThread = std::thread(
                [this, inputSnapshot, params, onWork = onWorkAvailable]() {
                    StartWorker(inputSnapshot, params);
                    try { if (onWork) onWork(); } catch (...) {}
                });
        }
        catch (...) {
            {
                std::lock_guard<std::mutex> resultLock(m_resultMutex);
                m_result = std::move(retiredResult);
            }
            m_isStopping.store(wasStopping);
            SetAnalysisState(oldState);
            if (!wasViewBound) {
                ClearViewThread();
            }
            return false;
        }
        {
            const std::lock_guard<std::mutex> lock(m_reads->mutex);
            m_reads->CancelLocked();
        }
    }
    retiredWake.reset();

    // worker 已被接纳；RemoveOverlay 的 noexcept 契约保证旧 overlay 清理不会重新
    // 打开异常出口，因此从这里开始可以连续提交新会话且不再返回 false。
    SetOverlayOff();
    {
        std::lock_guard<std::mutex> inputLock(m_inputMutex);
        m_inputSnapshot = inputSnapshot;
    }
    {
        std::lock_guard<std::mutex> paramsLock(m_paramsMutex);
        m_surfParams = params.surfParams;
        m_voidParams = params.voidParams;
    }
    m_viewIds=std::move(request.viewIds);
    m_meshTargets = std::move(meshTargets);
    m_sliceTargets = std::move(sliceTargets);
    m_displayVoidMesh = nullptr;
    m_displayLabelImage = nullptr;
    m_displayMeshOwner.reset();
    m_displayLabelOwner.reset();
    m_displayCache.reset();
    m_selectionRange.reset();m_selectedRegion.reset();m_isSelectionIsolated=false;
    m_displayError.clear();
    m_displaySurfaceConfig = request.surface;
    m_displayVoidParams = request.voidParams;
    m_viewCallback = std::move(onComplete);
    m_isExitPending = false;
    m_viewPhase.store(GapViewPhase::AwaitingResult);
    m_isOverlayOn = true;
    std::cout << "[GapAnalysis] Display mode requested. Analysis worker accepted." << std::endl;
    return true;
}

bool GapAnalysisService::Impl::SwitchOverlay() {
    if (!GetViewThread()) {
        return false;
    }
    if (m_viewPhase.load() == GapViewPhase::Idle) {
        std::cerr << "[GapAnalysis] Overlay switch ignored: display mode is not active." << std::endl;
        return false;
    }

    // 可见意图独立于 worker 和显示完成状态；隐藏时保留 mesh/label 缓存，重新开启可直接挂载。
    m_isOverlayOn = !m_isOverlayOn;
    // A. 切到隐藏时只卸载 binding，不清除已经完成的显示缓存。
    if (!m_isOverlayOn) {
        SetOverlayOff();
        std::cout << "[GapAnalysis] Overlays hidden. Use the host overlay switch command to show them again." << std::endl;
        return true;
    }

    // B. 切到显示时，结果未完成就等待 tick；已有缓存则立即重新挂载。
    if (!m_displayVoidMesh && !m_displayLabelImage) {
        std::cout << "[GapAnalysis] Overlays enabled. They will appear after analysis completes." << std::endl;
        return true;
    }

    bool attached=false;
    try{attached=SetStoredView(m_displayData);}catch(const std::exception& error){m_displayError=error.what();}
    catch(...){m_displayError="Gap display attachment failed.";}
    if(!attached&&m_displayError.empty())m_displayError="Gap display attachment failed.";
    return attached;
}

bool GapAnalysisService::Impl::SetDisplay(const GapDisplayParams& params,
    std::function<bool()> acceptDisplay)
{
    if (!GetViewThread() || m_isExitPending || !m_displayData
        || m_viewPhase.load() != GapViewPhase::Consumed
        || !GapDisplayData::GetParamsValid(params)) return false;
    try {
        auto candidate = GapDisplayData::CreateColors(*m_displayData, params);
        if (!candidate) return false;
        if (m_isOverlayOn) return SetStoredView(std::move(candidate), acceptDisplay);
        if (acceptDisplay && !acceptDisplay()) return false;
        m_displayData = std::move(candidate);
        return true;
    } catch (...) { return false; }
}

bool GapAnalysisService::Impl::ExitView() {
    if (!GetViewThread()) {
        return false;
    }
    return ExitViewState();
}

bool GapAnalysisService::Impl::ExitViewState() {
    const bool isActive = m_viewPhase.load() != GapViewPhase::Idle;
    const bool hasCachedResult = m_displayVoidMesh != nullptr || m_displayLabelImage != nullptr;
    // 1. overlay 必须先从各目标卸载，避免 ClearDisplayState 丢失 binding 后无法移除。
    const bool hasRemoved = SetOverlayOff();
    if (isActive) {
        m_isOverlayOn = false;
        m_isExitPending = true;
        StopAsync();
    }
    if (isActive || hasCachedResult || hasRemoved) {
        std::cout << "[GapAnalysis] Display mode exited. Void overlays are hidden." << std::endl;
    }
    return isActive || hasCachedResult || hasRemoved;
}

bool GapAnalysisService::Impl::GetViewOn() const {
    return m_viewPhase.load() != GapViewPhase::Idle && !m_isExitPending;
}

bool GapAnalysisService::Impl::GetDisplayTickNeeded() const {
    return m_viewPhase.load() != GapViewPhase::Idle;
}
GapDisplayLoadState GapAnalysisService::Impl::GetDisplayLoadState() const
{
    GapDisplayLoadState result;if(!GetViewThread())return result;
    if(!m_displayError.empty()){result.isComplete=false;result.hasFailure=true;result.message=m_displayError;}
    for(const auto& binding:m_displayOverlayBindings) {
        FeatureInternal::SpatialMeshView* view=nullptr;
        if(auto mesh=std::dynamic_pointer_cast<GapMeshOverlayStrategy>(binding.overlay))view=&mesh->GetDisplay();
        else if(auto slice=std::dynamic_pointer_cast<GapSliceOverlayStrategy>(binding.overlay))view=&slice->GetDisplay();
        if(!view)continue;const auto& state=view->GetProgress();
        result.isComplete=result.isComplete&&state.isComplete;result.hasFailure=result.hasFailure||state.hasFailure;
        result.requested+=state.requested;result.loaded+=state.loaded;if(!state.message.empty())result.message=state.message;
    }
    return result;
}
GapDisplayCacheStats GapAnalysisService::Impl::GetDisplayCacheStats() const
{
    if(!GetViewThread()||!m_displayCache)return {};
    const auto counters=m_displayCache->GetCounters();
    return {counters.batchesRead,counters.facesRead,counters.cacheHits,counters.entries};
}

bool GapAnalysisService::Impl::SetObjectSelection(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,
    std::optional<std::int32_t> regionId,bool isolated,const std::function<bool()>& accept)
{
    if(!GetViewThread()||!GetViewOn()||(range.has_value()!=regionId.has_value())
        ||(regionId&&*regionId<=0)||(!regionId&&isolated))return false;
    if(range&&(range->first>range->second||(m_displayCache&&range->second>m_displayCache->GetSource().GetFaceCount())))return false;
    const auto apply=[&](const auto& selected,const auto& id,bool isIsolated){
        for(auto& binding:m_displayOverlayBindings) {
            if(auto mesh=std::dynamic_pointer_cast<GapMeshOverlayStrategy>(binding.overlay))mesh->SetObjectRange(selected,isIsolated);
            else if(auto slice=std::dynamic_pointer_cast<GapSliceOverlayStrategy>(binding.overlay))slice->SetObjectSelection(selected,id,isIsolated);
        }
    };
    try {apply(range,regionId,isolated);if(accept&&!accept())throw std::runtime_error("Gap selection scene change rejected.");}
    catch(...) {try{apply(m_selectionRange,m_selectedRegion,m_isSelectionIsolated);}catch(...){}return false;}
    m_selectionRange=range;m_selectedRegion=regionId;m_isSelectionIsolated=isolated;return true;
}

std::optional<std::int32_t> GapAnalysisService::Impl::GetPickedRegion(const std::string& viewId,int x,int y,vtkRenderer* renderer)
{
    if(!GetViewThread()||!m_displayCache||!renderer)return {};
    std::optional<std::uint64_t> face;
    for(const auto& binding:m_displayOverlayBindings)if(binding.viewId==viewId) {
        if(auto mesh=std::dynamic_pointer_cast<GapMeshOverlayStrategy>(binding.overlay))face=mesh->GetPickedFace(x,y,renderer);
        else if(auto slice=std::dynamic_pointer_cast<GapSliceOverlayStrategy>(binding.overlay)) {
            if(const auto id=slice->GetPickedRegion(x,y,renderer))return id;
            face=slice->GetDisplay().GetPickedFace(x,y,renderer);
        }
        break;
    }
    if(!face)return {};
    const auto& attributes=m_displayCache->GetSource().GetMesh().GetCellFields();
    const auto found=std::find_if(attributes.begin(),attributes.end(),[](const auto& a){return a.name=="gap.region.id"&&a.componentCount==1;});
    if(found==attributes.end()||*face>=found->values.size())return {};
    const auto id=found->values[static_cast<std::size_t>(*face)];
    return id>0&&id<=INT_MAX&&std::trunc(id)==id?std::optional<std::int32_t>{static_cast<std::int32_t>(id)}:std::nullopt;
}

bool GapAnalysisService::Impl::ClearView()
{
    if (GetViewBound() && !GetViewThread()) {
        std::cerr << "[GapAnalysis] ClearView rejected: view thread mismatch." << std::endl;
        return false;
    }

    StopAsync();
    if (!GetWorkerExited(true)) return false;
    SetOverlayOff();
    m_viewCallback = nullptr;
    {
        std::lock_guard<std::mutex> callbackLock(m_callbackMutex);
        m_completionCallback = nullptr;
        m_nextCallback = nullptr;
        m_isNextOk = false;
        m_hasCallback.store(false);
    }
    m_isExitPending = false;
    {
        std::lock_guard<std::mutex> lock(m_inputMutex);
        m_inputSnapshot.reset();
    }
    {
        std::lock_guard<std::mutex> resultLock(m_resultMutex);
        m_result = {};
    }
    SetAnalysisState(GapAnalysisState::Idle);
    ClearDisplayState();
    if (GetViewBound()) {
        ClearViewThread();
    }
    return true;
}

bool GapAnalysisService::Impl::OnDisplayTick(vtkSmartPointer<vtkImageData> inputImage) {
    (void)inputImage;
    if (!GetViewThread()) {
        return false;
    }
    if (m_viewPhase.load() == GapViewPhase::Idle) {
        return false;
    }

    // 1. Consumed 只阻止重复挂载；退出请求仍必须经过下方 join 与状态清理。
    if (m_viewPhase.load() == GapViewPhase::Consumed
        && !m_isExitPending) {
        bool changed=false;
        for(auto& binding:m_displayOverlayBindings) {
            if(auto mesh=std::dynamic_pointer_cast<GapMeshOverlayStrategy>(binding.overlay)) {
                // 交互 LOD 静止恢复由 tick 推进；stream 仍服务单孔精确高亮缓存。
                changed=mesh->RefreshLod()||changed;
                changed=mesh->GetDisplay().Refresh()||changed;
            }
            else if(auto slice=std::dynamic_pointer_cast<GapSliceOverlayStrategy>(binding.overlay))changed=slice->GetDisplay().Refresh()||changed;
        }
        PumpReads();
        return changed;
    }

    // 2. 显示线程先用原子执行状态判断是否到达终态；Idle/Running 均没有可消费的终态结果。
    const GapAnalysisState state = GetAnalysisState();
    if (state == GapAnalysisState::Running) {
        return false;
    }
    if (!GetWorkerExited()) {
        try { if (onWorkAvailable) onWorkAvailable(); } catch (...) {}
        return false;
    }

    if (m_isExitPending || state == GapAnalysisState::Idle) {
        auto callback = std::move(m_viewCallback);
        m_isExitPending = false;
        {
            std::lock_guard<std::mutex> lock(m_inputMutex);
            m_inputSnapshot.reset();
        }
        ClearDisplayState();
        ClearViewThread();
        if (callback) { try { callback(false); } catch (...) {} }
        return false;
    }

    // 3A. 失败只记一次日志并关闭本次消费，不挂载任何 overlay。
    if (state == GapAnalysisState::Failed) {
        auto callback = std::move(m_viewCallback);
        std::cerr << "[GapAnalysis] Analysis failed; overlay will not be attached." << std::endl;
        m_viewPhase.store(GapViewPhase::Consumed);
        if (callback) { try { callback(false); } catch (...) {} }
        return false;
    }

    // 3B. 成功终态只完成 join；Host 必须先原子提交正式数据，再调用 SetCommittedView。
    return false;
}

bool GapAnalysisService::Impl::GetCompletedResult(
    GapAnalysisResult& result)
{
    if (!GetViewThread()
        || m_viewPhase.load() != GapViewPhase::AwaitingResult
        || GetAnalysisState() != GapAnalysisState::Succeeded) {
        return false;
    }
    if (!GetWorkerExited()) return false;
    std::lock_guard<std::mutex> resultLock(m_resultMutex);
    if (!m_result.isSucceeded || !m_result.labelImage || !m_result.voidMesh) {
        return false;
    }
    if (m_result.payloads) {
        // Host 发布只领取强 owner 和小量状态，不再复制原始区域数组。
        result = {};
        result.labelImage = m_result.labelImage;
        result.voidMesh = m_result.voidMesh;
        result.payloads = m_result.payloads;
        result.display = m_result.display;
        result.displayError = m_result.displayError;
        result.statistics = m_result.statistics;
        result.parent=m_result.parent;result.sourceRevision=m_result.sourceRevision;result.detectionParameters=m_result.detectionParameters;
        result.isSucceeded = true;
    }
    else {
        result = m_result;
    }
    return true;
}

bool GapAnalysisService::Impl::SetCommittedView(
    VtkLabelMapSnapshot labels,
    VtkSurfaceMeshSnapshot mesh,const DataRevisionRef& result,const std::optional<GapDisplayParams>& inherited)
{
    if (!GetViewThread()
        || m_viewPhase.load() != GapViewPhase::AwaitingResult
        || !labels || !labels->data || !labels->labels
        || !mesh || !mesh->data || !mesh->mesh) {
        return false;
    }

    m_displayLabelOwner = std::move(labels);
    m_displayMeshOwner = std::move(mesh);
    m_displayLabelImage = m_displayLabelOwner->labels;
    {
        std::lock_guard<std::mutex> lock(m_resultMutex);
        m_displayError=m_result.displayError;
        try { if(m_result.display) {
            auto display=std::make_shared<GapDisplayData>(*m_result.display);
            display->resultLabel=AnalysisColorStyle::GetResultLabel(result);
            m_displayData=inherited ? GapDisplayData::CreateColors(*display,*inherited):std::move(display);
        } else m_displayData.reset(); }
        catch(const std::exception& error){m_displayData.reset();m_displayError=error.what();}
        catch(...) {m_displayData.reset();m_displayError="Gap display preparation failed.";}
    }
    m_displayVoidMesh = m_displayData ? m_displayData->mesh : nullptr;
    SetOverlayOff();

    bool isDisplayed = m_displayData != nullptr;
    if(!isDisplayed&&m_displayError.empty())m_displayError="Gap display preparation is unavailable.";
    if (m_isOverlayOn && isDisplayed) {
        try {
            isDisplayed = SetStoredView(m_displayData);
        }
        catch (...) {
            SetOverlayOff();
            isDisplayed = false;
        }
    }
    if(!isDisplayed&&m_displayError.empty())m_displayError="Gap display attachment failed.";
    m_viewPhase.store(GapViewPhase::Consumed);
    auto callback = std::move(m_viewCallback);
    if (callback) {
        try { callback(isDisplayed); }
        catch (...) {}
    }
    return isDisplayed;
}

void GapAnalysisService::Impl::SetViewCommitFailed()
{
    if (!GetViewThread() || m_viewPhase.load()==GapViewPhase::Idle) {
        return;
    }
    if(m_displayError.empty())m_displayError="Gap display attachment failed.";
    SetOverlayOff();
    m_viewPhase.store(GapViewPhase::Consumed);
    auto callback = std::move(m_viewCallback);
    if (callback) {
        try { callback(false); }
        catch (...) {}
    }
}

GapAnalysisService::Impl::InputSnapshot GapAnalysisService::Impl::GetInputSnapshot() const {
    std::lock_guard<std::mutex> lk(m_inputMutex);
    return m_inputSnapshot;
}

GapAnalysisService::Impl::GapParamSnapshot GapAnalysisService::Impl::GetParamSnapshot() const {
    std::lock_guard<std::mutex> lk(m_paramsMutex);
    return { m_surfParams, m_voidParams };
}

void GapAnalysisService::Impl::StartWorker(
    InputSnapshot inputSnapshot,
    GapParamSnapshot params) {
    {
        const std::lock_guard<std::mutex> lock(m_stopMutex);
        SetExecutionState(m_isStopping.load()
            ? HostInternal::FeatureRunStatus::Stopping : HostInternal::FeatureRunStatus::Running);
    }
    // worker 只使用按值参数和共享只读输入快照；中间产物保持局部，完整结果在 resultMutex 下单次发布。
    // DefX 同步调用前后及 DTO 投影阶段观察取消；取消和算法异常都映射为 Failed。
    bool isSuccess = false;
    GapAnalysisResult result;
    const char* stage = "input";
    // 分阶段计时只供性能对比诊断；不参与任何判定或结果构造。
    auto stageClock = std::chrono::steady_clock::now();
    const auto logStage = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        std::cerr << "[GapAnalysis][stage] " << name << '='
            << std::chrono::duration<double, std::milli>(now - stageClock).count()
            << "ms\n" << std::flush;
        stageClock = now;
    };

    if (!inputSnapshot || !inputSnapshot->volume.GetVoxelReady()
        || !inputSnapshot->image || m_isStopping.load()) {
        SetAnalysisState(GapAnalysisState::Idle);
        SetExecutionState(m_isStopping.load() ? HostInternal::FeatureRunStatus::Cancelled : HostInternal::FeatureRunStatus::Failed);
        SetCallbackReady(false);
        return;
    }

    try {
        bool hasPayload = false;
        ResultArrayStorage summariesStorage;
        result.voids=DataArray<VoidRegion>(summariesStorage.GetStorage());
        if(params.parentVoids) {
            auto parent=std::make_shared<GapAnalysisResult>(*params.parent);
            parent->voids=DataArray<VoidRegion>(summariesStorage.GetStorage());
            parent->voids.assign(params.parentVoids->begin(),params.parentVoids->end());
            params.parent=std::move(parent);
        }
        if (params.parent) {result=*params.parent;result.display.reset();result.displayError.clear();result.payloads.reset();hasPayload=true;}
        else {
            KernelBatch batch;
            const auto kernelImage=inputSnapshot->image;
            const auto& kernelVolume=inputSnapshot->volume;
            // 1. 服务只传递原始只读数据与掩膜；材料填值和有效域派生由私有 bridge 负责。
            const bool hasKernelInput=!m_isStopping.load() && kernelImage && kernelVolume.GetVoxelReady();

            // 2. bridge 在自己的 DLL 内完成唯一一次 DefX 调用；同步 callback
            // 形成原始 label image，并复制小得多的 header/region。
            // DefX 没有取消入口，因此这里只能在调用前后观察停止标志。
            if (hasKernelInput) stage = "kernel-result";
            const bool hasKernelResult = hasKernelInput
                && BuildKernelResult(
                    kernelVolume,
                    params,
                    kernelImage,
                    inputSnapshot->validityMask,
                    batch)
                && !m_isStopping.load();
            logStage("kernel-result");

            // 3. 验证原始 DTO 后，Gap 按自身尺寸条件选择结果；保留供应商检测值和区域编号。
            if (hasKernelResult) stage = "result-payload";
            hasPayload = hasKernelResult
                && BuildResultPayload(
                    batch,
                    kernelImage,
                    GapVoidParams{},
                    result,
                    summariesStorage.GetStorage())
                && !m_isStopping.load();
            logStage("result-payload");
            if (hasPayload && GapPerf::GetEnabled()) {
                // 1-2 体素微孔占比决定网格减重策略；只在显式性能日志下统计。
                std::array<unsigned long long,6> buckets{};
                for(const auto& region:result.voids) {
                    const auto count=region.voxelCount;
                    if(count<=1)++buckets[0];else if(count==2)++buckets[1];else if(count<=5)++buckets[2];
                    else if(count<=20)++buckets[3];else if(count<=100)++buckets[4];else ++buckets[5];
                }
                GapPerf::LogCount("regions.voxels.1",buckets[0]);
                GapPerf::LogCount("regions.voxels.2",buckets[1]);
                GapPerf::LogCount("regions.voxels.3to5",buckets[2]);
                GapPerf::LogCount("regions.voxels.6to20",buckets[3]);
                GapPerf::LogCount("regions.voxels.21to100",buckets[4]);
                GapPerf::LogCount("regions.voxels.over100",buckets[5]);
                // 最大区域决定网格规模：记录体积、包围盒和编号，便于判断是否为大空腔/薄壳。
                const VoidRegion* largest=nullptr;
                for(const auto& region:result.voids)
                    if(!largest||region.voxelCount>largest->voxelCount)largest=&region;
                if(largest) {
                    GapPerf::LogCount("region.largest.id",static_cast<unsigned long long>(largest->id));
                    GapPerf::LogCount("region.largest.voxels",static_cast<unsigned long long>(largest->voxelCount));
                    GapPerf::Log("region.largest.volume",static_cast<double>(largest->volumeMM3));
                    std::fprintf(stderr,"[GapPerf] region.largest.bbox=%d,%d,%d,%d,%d,%d\n",
                        largest->bbox[0],largest->bbox[1],largest->bbox[2],largest->bbox[3],largest->bbox[4],largest->bbox[5]);
                    std::fflush(stderr);
                }
            }
            if (hasPayload) {result.sourceRevision=inputSnapshot->graphOwner ? inputSnapshot->graphOwner->data->self:DataRevisionRef{};result.detectionParameters=params.surfParams;}
        }
        if (hasPayload) {
            stage = "roi-evaluation";
            hasPayload=SetRoiEvaluation(params,inputSnapshot->validityMask,result,summariesStorage.GetStorage()) && !m_isStopping.load();
            logStage("roi-evaluation");
        }

        // KernelBatch 在进入全分辨率 mesh 构建前已释放，避免 region 中间量继续叠加峰值。
        if (hasPayload) {
            stage = "void-mesh";
            // SurfaceMesh 是正式输出；无 3D target 也必须在 worker 内构建候选。
            DataArray<GapSurfaceRange> geometryRanges(summariesStorage.GetStorage());
            std::shared_ptr<const SurfaceMeshPayload> surfacePayload;
            try {
                // 检测 ROI 采用“仅 ROI 内”时标签已被裁到 ROI，网格必须从裁剪后的标签构建，
                // 不能再走父标签 + 评价 ROI 的整孔几何路径，否则 ROI 外仍会外溢。
                const bool detectionClipped=params.detectionRoi&&params.roiPolicy==GapRoiPolicy::InsideOnly;
                const bool clipped=!detectionClipped&&params.evaluationRoi&&params.roiPolicy==GapRoiPolicy::InsideOnly&&result.parent;
                const auto* grid=inputSnapshot->graphOwner?dynamic_cast<const ImageGrid3DPayload*>(inputSnapshot->graphOwner->data->payload.get()):nullptr;
                surfacePayload=GapSurfaceBuilder::BuildPayload(clipped?result.parent->labelImage:result.labelImage,
                    result.voids,m_isStopping,clipped?params.evaluationRoi:RoiReadSnapshot{},clipped?&result.parent->voids:nullptr,
                    grid?grid->GetGeometry().coordinateFrame:"RAS",&geometryRanges,true,summariesStorage.GetStorage());
                std::sort(geometryRanges.begin(),geometryRanges.end(),[&](const auto& a,const auto& b){
                    if(m_isStopping.load())throw std::runtime_error("Gap result preparation cancelled.");return a.id<b.id;});
                if(GapPerf::GetEnabled()&&!geometryRanges.empty()) {
                    std::vector<const GapSurfaceRange*> top;
                    top.reserve(geometryRanges.size());
                    for(const auto& range:geometryRanges)top.push_back(&range);
                    const auto count=std::min<std::size_t>(3,top.size());
                    std::partial_sort(top.begin(),top.begin()+count,top.end(),
                        [](const auto* a,const auto* b){return a->triangleCount>b->triangleCount;});
                    for(std::size_t index=0;index<count;++index)
                        std::fprintf(stderr,"[GapPerf] surface.top%zu id=%d triangles=%llu points=%llu\n",
                            index+1,top[index]->id,
                            static_cast<unsigned long long>(top[index]->triangleCount),
                            static_cast<unsigned long long>(top[index]->pointCount));
                    std::fflush(stderr);
                }
                result.voidMesh=surfacePayload?MeshVtkStorage::Build(*surfacePayload,[&]{return m_isStopping.load();}):nullptr;
            }
            catch (const std::exception& error) {
                std::cerr << "[GapAnalysis] Void mesh failed: " << error.what() << '\n';
                result.voidMesh = nullptr;
            }
            catch (...) {
                std::cerr << "[GapAnalysis] Void mesh failed: unknown exception.\n";
                result.voidMesh = nullptr;
            }
            logStage("void-mesh");
            if (result.voidMesh) {
                GapPerf::LogCount("mesh.points",static_cast<unsigned long long>(result.voidMesh->GetNumberOfPoints()));
                GapPerf::LogCount("mesh.triangles",static_cast<unsigned long long>(result.voidMesh->GetNumberOfPolys()));
            }
            bool isPrepared = !m_isStopping.load() && result.voidMesh;
            if (isPrepared && inputSnapshot->graphOwner) {
                const auto* source = dynamic_cast<const ImageGrid3DPayload*>(
                    inputSnapshot->graphOwner->data->payload.get());
                auto payloads = std::make_shared<GapResultPayloads>();
                if (source && source->GetValid()) {
                    stage = "labels-payload";
                    payloads->labels = CreateLabelPayload(result.labelImage,
                        source->GetGeometry(), m_isStopping);
                    if (payloads->labels && !m_isStopping.load()) {
                        stage = "mesh-payload";
                        payloads->mesh = surfacePayload;
                    }
                    if (payloads->mesh && !m_isStopping.load()) {
                        stage = "report-payloads";
                        payloads->voids = CreateVoidTable(result.voids, m_isStopping,&geometryRanges);
                        payloads->statistics = CreateStatisticsTable(result.statistics);
                        if (result.parent) {
                            stage = "parent-payloads";
                            payloads->parentLabels = result.parent->labelImage == result.labelImage
                                ? LabelMapBuilder::ShareFrozen(payloads->labels,
                                    "GapAnalysis.parent-labels", "Gap parent detection")
                                : CreateLabelPayload(result.parent->labelImage,source->GetGeometry(),m_isStopping,"GapAnalysis.parent-labels");
                            payloads->parentVoids=CreateVoidTable(result.parent->voids,m_isStopping);
                            auto parent=std::make_shared<GapParentRecord>();parent->source=result.parent->sourceRevision;parent->parameters=result.parent->detectionParameters;parent->statistics=result.parent->statistics;parent->labels=payloads->parentLabels;auto parentVoids=std::make_shared<DataArray<VoidRegion>>(summariesStorage.GetStorage());parentVoids->assign(result.parent->voids.begin(),result.parent->voids.end());parent->voids=std::move(parentVoids);if(parent->GetValid())payloads->parentRecord=std::move(parent);
                        }
                    }
                }
                isPrepared = payloads->labels && payloads->mesh
                    && payloads->voids && payloads->statistics && (!result.parent || (payloads->parentLabels && payloads->parentVoids && payloads->parentRecord)) && !m_isStopping.load();
                if (isPrepared) result.payloads = std::move(payloads);
                else if (!m_isStopping.load())
                    std::cerr << "[GapAnalysis] Payload preparation failed: labels=" << bool(payloads->labels)
                        << " mesh=" << bool(payloads->mesh) << " voids=" << bool(payloads->voids)
                        << " statistics=" << bool(payloads->statistics) << " parentLabels=" << bool(payloads->parentLabels)
                        << " parentVoids=" << bool(payloads->parentVoids) << " parentRecord=" << bool(payloads->parentRecord) << '\n';
                logStage("payloads");
            }
            if (isPrepared && !m_isStopping.load()) {
                // 显示失败不把已经有效的正式数据改报为算法失败。
                try {
                    if (!result.display) {
                        result.display = GapDisplayData::Build(result.labelImage, result.voids,
                            m_isStopping, {}, nullptr, &result.displayError,result.voidMesh,result.payloads?result.payloads->mesh:nullptr);
                        if (!result.display && !m_isStopping.load())
                            std::cerr << "[GapAnalysis] Display preparation failed: " << result.displayError << '\n';
                    }
                }
                catch (const std::exception& error) {
                    std::cerr << "[GapAnalysis] Display preparation failed: " << error.what() << '\n';
                    result.display.reset();
                    result.displayError=error.what();
                }
                catch (...) {
                    std::cerr << "[GapAnalysis] Display preparation failed: unknown exception.\n";
                    result.display.reset();
                    result.displayError="Gap display preparation failed: unknown exception.";
                }
                logStage("display");
                summariesStorage.Finish();
                result.isSucceeded = true;
                isSuccess = true;
            }
        }
    }
    catch (const std::exception& error) {
        std::cerr << "[GapAnalysis] Worker exception at " << stage << ": " << error.what() << '\n';
        isSuccess = false;
    }
    catch (...) {
        std::cerr << "[GapAnalysis] Worker exception at " << stage << ": unknown exception.\n";
        isSuccess = false;
    }

    if (!isSuccess && !m_isStopping.load())
        std::cerr << "[GapAnalysis] Worker preparation failed at " << stage << '\n';

    // 终态发布与 StopAsync 串行：取消若先取得锁，本轮不得再提交成功；
    // worker 若先提交，StopAsync 只会在完整结果、状态和 callback 门铃发布后返回。
    {
        std::lock_guard<std::mutex> stopLock(m_stopMutex);
        if (m_isStopping.load()) {
            isSuccess = false;
        }
        if (isSuccess) {
            std::lock_guard<std::mutex> resultLock(m_resultMutex);
            m_result = std::move(result);
        }
        SetAnalysisState(isSuccess ? GapAnalysisState::Succeeded : GapAnalysisState::Failed);
        SetExecutionState(isSuccess ? HostInternal::FeatureRunStatus::Ready
            : m_isStopping.load() ? HostInternal::FeatureRunStatus::Cancelled : HostInternal::FeatureRunStatus::Failed);
        SetCallbackReady(isSuccess);
    }
}
void GapAnalysisService::Impl::StopWorker()
{
    std::unique_ptr<WorkerExitWait> retiredWake;
    std::thread worker;
    {
        const std::lock_guard<std::mutex> lock(m_workerMutex);
        retiredWake = std::move(m_workerExitWake);
        worker = std::move(m_workerThread);
    }
    if (worker.joinable()) worker.join();
}

bool GapAnalysisService::Impl::JoinExitedWorker(std::unique_ptr<WorkerExitWait>& retiredWake)
{
    if (!m_workerThread.joinable()) return true;
    // Terminal result publication and work notification precede thread exit.
    if (WaitForSingleObject(m_workerThread.native_handle(), 0) != WAIT_OBJECT_0)
        return false;
    retiredWake = std::move(m_workerExitWake);
    m_workerThread.join();
    return true;
}

bool GapAnalysisService::Impl::GetWorkerExited(bool wakeClosingOwner)
{
    std::unique_ptr<WorkerExitWait> retiredWake;
    std::unique_lock<std::mutex> workerLock(m_workerMutex);
    if (JoinExitedWorker(retiredWake)) return true;
    if (wakeClosingOwner && onWorkAvailable
        && (!m_workerExitWake || !m_workerExitWake->GetIsClosingWake())) {
        // Cancellation empties the read queue, but the closing owner still
        // needs a notification after the native thread has actually exited.
        auto closingWake = std::make_unique<WorkerExitWait>(m_reads, onWorkAvailable);
        if (closingWake->Arm(m_workerThread.native_handle())) {
            retiredWake = std::move(m_workerExitWake);
            m_workerExitWake = std::move(closingWake);
        } else {
            closingWake.reset();
            workerLock.unlock();
            try {
                if (!m_reads->GetIsStopping()) {
                    const auto notify = onWorkAvailable;
                    if (notify) notify();
                }
            } catch (...) {}
        }
    }
    return false;
}

void GapAnalysisService::Impl::PumpReads()
{
    // 与检测复用同一个线程槽；检测优先，读取最多保留八个在途批次。
    if(!GetViewThread()||GetAnalysisState()==GapAnalysisState::Running||m_isExitPending||m_isStopping.load())return;
    std::unique_ptr<WorkerExitWait> retiredWake;
    std::unique_lock<std::mutex> workerLock(m_workerMutex);
    if(m_isReading.load(std::memory_order_acquire))return;
    {const std::lock_guard<std::mutex> lock(m_reads->mutex);if(!m_reads->GetHasPendingLocked())return;}
    if (!JoinExitedWorker(retiredWake)) {
        // The in-thread notification can be consumed before the native handle is signaled.
        // Arm one notification on actual thread exit, even for hosts without periodic frames.
        if (m_workerExitWake) return;
        retiredWake = std::make_unique<WorkerExitWait>(m_reads);
        if (retiredWake->Arm(m_workerThread.native_handle())) {
            m_workerExitWake = std::move(retiredWake);
        } else {
            retiredWake.reset();
            workerLock.unlock();
            const auto reads = m_reads;
            if (!reads->GetIsStopping()) reads->SendPending();
        }
        return;
    }
    m_isReading.store(true,std::memory_order_release);
    try {
        m_workerThread=std::thread([this,onWork=onWorkAvailable]{
            try {
                for(;;) {
                    std::optional<FeatureInternal::ReadTaskQueue::Job> job;
                    {const std::lock_guard<std::mutex> lock(m_reads->mutex);job=m_reads->TakeLocked();}
                    if(!job)break;
                    try {job->task([token=job->cancelled]{return token->load(std::memory_order_acquire);});}catch(...){}
                    {const std::lock_guard<std::mutex> lock(m_reads->mutex);m_reads->FinishLocked();}
                    try {if(onWork)onWork();}catch(...){}
                }
            }catch(...){}
            m_isReading.store(false,std::memory_order_release);
            try {if(onWork)onWork();}catch(...){}
        });
    }catch(...) {
        m_isReading.store(false,std::memory_order_release);
        const std::lock_guard<std::mutex> lock(m_reads->mutex);m_reads->CancelLocked();
    }
}

void GapAnalysisService::Impl::SetAnalysisState(GapAnalysisState state) {
    if (state == GapAnalysisState::Running) SetExecutionState(HostInternal::FeatureRunStatus::Preparing);
    m_analysisState.store(static_cast<int>(state));
}

bool GapAnalysisService::Impl::SetOverlayOff() noexcept {
    bool hasRemoved = false;
    for (const auto& binding : m_displayOverlayBindings) {
        if (!binding.service || !binding.overlay) {
            continue;
        }
        binding.service->RemoveOverlay(binding.overlay);
        hasRemoved = true;
    }
    m_displayOverlayBindings.clear();
    return hasRemoved;
}

bool GapAnalysisService::Impl::SetStoredView(std::shared_ptr<const GapDisplayData> display,
    const std::function<bool()>& acceptDisplay) {
    if (!display) return false;
    if(m_displayData && m_displayData->labels==display->labels && !m_displayOverlayBindings.empty()) {
        if(acceptDisplay && !acceptDisplay())return false;
        for(auto& binding:m_displayOverlayBindings) {
            if(auto mesh=std::dynamic_pointer_cast<GapMeshOverlayStrategy>(binding.overlay))mesh->SetPresentation([&]{auto p=display->params;p.legendPosition=AnalysisColorStyle::GetLegendPosition(p,binding.viewId);p.hasLegend=p.hasLegend && std::find(p.hiddenLegendViews.begin(),p.hiddenLegendViews.end(),binding.viewId)==p.hiddenLegendViews.end();return p;}());
            if(auto slice=std::dynamic_pointer_cast<GapSliceOverlayStrategy>(binding.overlay))slice->SetPresentation([&]{auto p=display->params;p.legendPosition=AnalysisColorStyle::GetLegendPosition(p,binding.viewId);p.hasLegend=p.hasLegend && std::find(p.hiddenLegendViews.begin(),p.hiddenLegendViews.end(),binding.viewId)==p.hiddenLegendViews.end();return p;}());
        }
        m_displayData=std::move(display);m_displayError.clear();return true;
    }
    std::vector<GapOverlayBinding> candidate;
    const auto rollback = [&] {
        for (auto item = candidate.rbegin(); item != candidate.rend(); ++item)
            item->service->RemoveOverlay(item->overlay);
    };
    try {
        auto cache=display->spatial?m_displayCache:nullptr;
        if(display->spatial&&(!cache||cache->GetSourceOwner()!=display->spatial)) {
            cache=std::make_shared<FeatureInternal::SpatialMeshCache>(display->spatial,m_reads,
                128,
                [](vtkPolyData& mesh,const auto& source,const auto& cancel){
                    const auto& attributes=source.GetMesh().GetCellFields();
                    const auto found=std::find_if(attributes.begin(),attributes.end(),[](const auto& a){return a.name=="gap.region.id"&&a.componentCount==1;});
                    auto* faces=vtkIdTypeArray::SafeDownCast(mesh.GetCellData()->GetArray(FeatureInternal::SpatialMeshSource::faceIds));
                    if(found==attributes.end()||!faces)throw std::runtime_error("Formal Gap object identity is unavailable.");
                    vtkNew<vtkIntArray> ids;ids->SetName("gap.display.id");ids->SetNumberOfValues(faces->GetNumberOfValues());
                    for(vtkIdType i=0;i<faces->GetNumberOfValues();++i){if(!(i%4096)&&cancel())throw std::runtime_error("Gap batch cancelled.");
                        const auto value=found->values.at(static_cast<std::size_t>(faces->GetValue(i)));
                        if(value<=0||value>INT_MAX||std::trunc(value)!=value)throw std::runtime_error("Invalid formal Gap object identity.");ids->SetValue(i,static_cast<int>(value));}
                    mesh.GetCellData()->SetScalars(ids);
                });
        }
        const bool hasMesh = GetMeshVisible(m_displayVoidMesh);
        const bool hasLabels = GetLabelExtent(m_displayLabelImage);
        for (const auto& service : m_meshTargets) {
            if (!hasMesh) continue;
            if (!service) { rollback(); return false; }
            auto overlay = std::make_shared<GapMeshOverlayStrategy>(display);
            // 3D 主体单一合并静态 VBO；缓存只服务单孔精确高亮。
            if(cache){overlay->SetDisplayCache(cache,128,onWorkAvailable);overlay->SetObjectRange(m_selectionRange,m_isSelectionIsolated);}
            overlay->SetStaticInput(m_displayVoidMesh);
            const auto viewId=m_viewIds.count(service.get()) ? m_viewIds.at(service.get()):std::string{};
            auto p=display->params;p.legendPosition=AnalysisColorStyle::GetLegendPosition(p,viewId);p.hasLegend=p.hasLegend && std::find(p.hiddenLegendViews.begin(),p.hiddenLegendViews.end(),viewId)==p.hiddenLegendViews.end();overlay->SetPresentation(p);
            candidate.push_back({service,overlay,viewId});
            if (!service->AttachOverlay(overlay)) { rollback(); return false; }
        }
        for (const auto& target : m_sliceTargets) {
            if (!hasLabels) continue;
            if (!target.second) { rollback(); return false; }
            auto overlay = std::make_shared<GapSliceOverlayStrategy>(target.first, display);
            if(cache){overlay->SetDisplayCache(cache,128,onWorkAvailable);overlay->SetObjectSelection(m_selectionRange,m_selectedRegion,m_isSelectionIsolated);}
            overlay->SetInputData(m_displayLabelImage);
            const auto viewId=m_viewIds.count(target.second.get()) ? m_viewIds.at(target.second.get()):std::string{};
            auto p=display->params;p.legendPosition=AnalysisColorStyle::GetLegendPosition(p,viewId);p.hasLegend=p.hasLegend && std::find(p.hiddenLegendViews.begin(),p.hiddenLegendViews.end(),viewId)==p.hiddenLegendViews.end();overlay->SetPresentation(p);
            candidate.push_back({target.second,overlay,viewId});
            if (!target.second->AttachOverlay(overlay)) { rollback(); return false; }
        }
        if (acceptDisplay && !acceptDisplay()) { rollback(); return false; }
        m_displayCache=std::move(cache);
    } catch (...) { rollback(); return false; }
    // 新目标全部挂接成功，才清退本 Feature 的旧绑定。
    SetOverlayOff();
    m_displayOverlayBindings.swap(candidate);
    m_displayData = std::move(display);
    const bool attached=!m_displayOverlayBindings.empty() || !m_displayData->hasRegions;
    if(attached)m_displayError.clear();return attached;
}

void GapAnalysisService::Impl::ClearDisplayState() {
    m_displayError.clear();
    m_displayData.reset();
    m_displayCache.reset();
    m_selectionRange.reset();m_selectedRegion.reset();m_isSelectionIsolated=false;
    m_viewIds.clear();m_meshTargets.clear();
    m_sliceTargets.clear();
    m_displayVoidMesh = nullptr;
    m_displayLabelImage = nullptr;
    m_displayMeshOwner.reset();
    m_displayLabelOwner.reset();
    m_displaySurfaceConfig = {};
    m_displayVoidParams = {};
    m_viewCallback = nullptr;
    // 显示阶段与可见意图在会话结束时一起复位；worker 状态保持独立。
    m_viewPhase.store(GapViewPhase::Idle);
    m_isOverlayOn = false;
}

bool GapAnalysisService::Impl::SetViewThread()
{
    const auto currentThreadId = std::this_thread::get_id();
    std::lock_guard<std::mutex> lock(m_viewThreadMutex);
    if (m_viewThreadId == std::thread::id{}) {
        m_viewThreadId = currentThreadId;
    }
    return m_viewThreadId == currentThreadId;
}

bool GapAnalysisService::Impl::GetViewBound() const
{
    std::lock_guard<std::mutex> lock(m_viewThreadMutex);
    return m_viewThreadId != std::thread::id{};
}

bool GapAnalysisService::Impl::GetViewThreadReady() const
{
    const auto currentThreadId = std::this_thread::get_id();
    std::lock_guard<std::mutex> lock(m_viewThreadMutex);
    return m_viewThreadId == std::thread::id{}
        || m_viewThreadId == currentThreadId;
}

bool GapAnalysisService::Impl::GetViewThread() const
{
    std::lock_guard<std::mutex> lock(m_viewThreadMutex);
    return m_viewThreadId == std::this_thread::get_id();
}

bool GapAnalysisService::Impl::ClearViewThread()
{
    std::lock_guard<std::mutex> lock(m_viewThreadMutex);
    if (m_viewThreadId != std::this_thread::get_id()) {
        return false;
    }
    m_viewThreadId = {};
    return true;
}

double GapAnalysisService::Impl::GetDisplayIso(
    const GapInputBuffer& inputSnapshot,
    const GapSurfaceConfig& surface) const {
    if (surface.isoMode == GapIsoMode::AbsoluteValue) {
        return surface.absoluteIsoValue;
    }

    // DataRangeRatio 的数学含义：
    // iso = min + (max - min) * ratio。ratio 只表达上位机配方，真实阈值在 feature 拿到当前数据快照后解析。
    return inputSnapshot.minVal
        + (inputSnapshot.maxVal - inputSnapshot.minVal) * surface.dataRangeRatio;
}

bool GapAnalysisService::Impl::BuildInputSnapshot(
    vtkSmartPointer<vtkImageData> image,
    vtkSmartPointer<vtkImageData> validityMask,
    InputSnapshot& out,
    VtkImageGridSnapshot graphOwner) const
{
    out.reset();
    if (!image
        || !GetValidityMaskValid(image, validityMask)) {
        return false;
    }

    try {
        auto* sourceScalars = image->GetPointData()
            ? image->GetPointData()->GetScalars() : nullptr;
        if (!sourceScalars
            || sourceScalars->GetNumberOfComponents() != 1) {
            return false;
        }

        auto imageCopy = vtkSmartPointer<vtkImageData>::New();
        if (sourceScalars->GetDataType() == VTK_FLOAT) {
            imageCopy->DeepCopy(image);
        }
        else {
            // DefX 固定消费连续 float；非 float 输入在接纳前一次性转换。
            imageCopy->CopyStructure(image);
            imageCopy->AllocateScalars(VTK_FLOAT, 1);
            auto* targetScalars = static_cast<float*>(
                imageCopy->GetScalarPointer());
            const auto pointCount = image->GetNumberOfPoints();
            if (!targetScalars || pointCount <= 0
                || sourceScalars->GetNumberOfTuples() < pointCount) {
                return false;
            }
            GapPerf::Timer perfConvert;
            for (vtkIdType index = 0; index < pointCount; ++index) {
                targetScalars[index] = static_cast<float>(
                    sourceScalars->GetTuple1(index));
            }
            imageCopy->Modified();
            GapPerf::Log("input.convert",perfConvert.GetMs());
        }

        vtkSmartPointer<vtkImageData> maskCopy;
        if (validityMask) {
            maskCopy = vtkSmartPointer<vtkImageData>::New();
            maskCopy->DeepCopy(validityMask);
        }

        auto workerImage = imageCopy;
        auto workerMask = maskCopy;
        GapInputBuffer volume;
        if (!BuildInputBuffer(
                std::move(imageCopy),
                workerMask,
                volume)) {
            return false;
        }
        auto snapshot = std::make_shared<InputData>();
        snapshot->volume = std::move(volume);
        snapshot->image = std::move(workerImage);
        snapshot->validityMask = std::move(workerMask);
        snapshot->graphOwner = std::move(graphOwner);
        out = std::move(snapshot);
        return out && out->volume.GetVoxelReady() && out->image;
    }
    catch (const std::bad_alloc&) {
        out.reset();
        return false;
    }
}

bool GapAnalysisService::Impl::BuildInputSnapshot(
    VtkImageGridSnapshot graphInput,
    InputSnapshot& out) const
{
    out.reset();
    const auto* payload = graphInput && graphInput->data
        ? dynamic_cast<const ImageGrid3DPayload*>(
            graphInput->data->payload.get())
        : nullptr;
    if (!graphInput
        || !graphInput->data
        || !GetDataRevisionRefValid(graphInput->data->self)
        || !payload
        || !payload->GetValid()
        || !graphInput->image
        || !GetValidityMaskValid(
            graphInput->image,
            graphInput->validityMask)) {
        return false;
    }

    auto* sourceScalars = graphInput->image->GetPointData()
        ? graphInput->image->GetPointData()->GetScalars() : nullptr;
    if (!sourceScalars
        || sourceScalars->GetNumberOfComponents() != 1) {
        return false;
    }
    if (sourceScalars->GetDataType() != VTK_FLOAT) {
        // 转换仅替换计算缓冲；正式结果仍使用原始图快照的几何和生命周期。
        const auto image = graphInput->image;
        const auto validityMask = graphInput->validityMask;
        return BuildInputSnapshot(image, validityMask, out, std::move(graphInput));
    }

    const auto& geometry = payload->GetGeometry();
    int imageDims[3] = {};
    double imageSpacing[3] = {};
    double imageOrigin[3] = {};
    graphInput->image->GetDimensions(imageDims);
    graphInput->image->GetSpacing(imageSpacing);
    graphInput->image->GetOrigin(imageOrigin);
    for (int axis = 0; axis < 3; ++axis) {
        if (imageDims[axis] != geometry.dimensions[axis]
            || imageSpacing[axis] != geometry.spacing[axis]
            || imageOrigin[axis] != geometry.origin[axis]) {
            return false;
        }
    }

    try {
        // 独立 VTK 外壳冻结 geometry；PointData/scalar 继续由可信不可变 snapshot 共享。
        auto imageView = vtkSmartPointer<vtkImageData>::New();
        imageView->ShallowCopy(graphInput->image);
        vtkSmartPointer<vtkImageData> maskView;
        if (graphInput->validityMask) {
            maskView = vtkSmartPointer<vtkImageData>::New();
            maskView->ShallowCopy(graphInput->validityMask);
        }
        auto workerImage = imageView;
        auto workerMask = maskView;
        GapInputBuffer volume;
        if (!BuildInputBuffer(
                std::move(imageView),
                workerMask,
                volume)
            || volume.dims != geometry.dimensions
            || volume.spacing != geometry.spacing
            || volume.origin != geometry.origin) {
            return false;
        }

        auto snapshot = std::make_shared<InputData>();
        snapshot->volume = std::move(volume);
        snapshot->image = std::move(workerImage);
        snapshot->validityMask = std::move(workerMask);
        snapshot->graphOwner = std::move(graphInput);
        out = std::move(snapshot);
        return out && out->volume.GetVoxelReady() && out->image;
    }
    catch (const std::bad_alloc&) {
        out.reset();
        return false;
    }
}

std::int32_t MVVCVTK_GAP_KERNEL_CALL
GapAnalysisService::Impl::SetKernelResult(
    const GapKernelResultView* result,
    void* context) noexcept
{
    auto* sinkContext = static_cast<KernelSinkContext*>(context);
    if (!result || !sinkContext
        || !sinkContext->owner
        || !sinkContext->inputImage
        || !sinkContext->output
        || !sinkContext->moduleOwner
        || result->abiVersion != GapKernelAbiVersion
        || result->structSize != sizeof(GapKernelResultView)
        || result->headerSize != sizeof(GapKernelHeader)
        || result->regionSize != sizeof(GapKernelRegion)
        || !result->header
        || !result->exportResults
        || (result->regionCount != 0 && !result->regions)
        || (result->labelCount != 0 && !result->labels)
        || (result->labelCount != 0
            && (!result->labelOwner
                || !result->cloneLabelOwner
                || !result->releaseLabelOwner))
        || result->labelCount
            != sinkContext->expectedLabelCount
        || result->regionCount > result->labelCount
        || result->regionCount
            > static_cast<std::uint64_t>(
                (std::numeric_limits<std::ptrdiff_t>::max)())
        || result->labelCount
            > static_cast<std::uint64_t>(
                (std::numeric_limits<std::ptrdiff_t>::max)())) {
        return 0;
    }

    try {
        KernelBatch batch;
        batch.header = *result->header;
        if (result->regionCount != 0) {
            batch.regions.assign(
                result->regions,
                result->regions
                    + static_cast<std::size_t>(result->regionCount));
        }
        if (result->labelCount != 0) {
            void* const clonedOwner =
                result->cloneLabelOwner(result->labelOwner);
            if (!clonedOwner) {
                return 0;
            }
            std::shared_ptr<const void> labelOwner(
                clonedOwner,
                [moduleOwner = sinkContext->moduleOwner,
                    release = result->releaseLabelOwner](
                    const void* owner) noexcept {
                    release(const_cast<void*>(owner));
                    (void)moduleOwner;
                });
            batch.exportResults = [labelOwner, exportResults = result->exportResults](
                const std::string& filePath) {
                return exportResults(labelOwner.get(), filePath.c_str()) != 0;
            };
            batch.labelImage = sinkContext->owner->BuildLabelImage(
                result->labels,
                static_cast<std::size_t>(result->labelCount),
                sinkContext->inputImage,
                std::move(labelOwner));
            if (!batch.labelImage) {
                return 0;
            }
        }
        *sinkContext->output = std::move(batch);
        return 1;
    }
    catch (const std::exception& error) {
        std::cerr << "[GapAnalysis] Kernel result projection failed: " << error.what() << '\n';
        return 0;
    }
    catch (...) {
        std::cerr << "[GapAnalysis] Kernel result projection failed: unknown exception.\n";
        return 0;
    }
}

bool GapAnalysisService::Impl::BuildKernelResult(
    const GapInputBuffer& volume,
    const GapParamSnapshot& params,
    vtkImageData* image,
    vtkImageData* validityMask,
    KernelBatch& result) const
{
    result = {};
    if (!image || !volume.GetVoxelReady()
        || !std::isfinite(volume.minVal)
        || !std::isfinite(volume.maxVal)
        || !std::isfinite(params.surfParams.isoValue)
        || !std::isfinite(params.surfParams.background)
        || !std::isfinite(params.surfParams.material)
        || !std::isfinite(params.voidParams.minVolumeMM3)
        || volume.minVal > volume.maxVal
        || params.surfParams.background > params.surfParams.material
        || params.voidParams.minVolumeMM3 < 0.0
        || params.voidParams.minVolumeMM3
            > static_cast<double>(
                (std::numeric_limits<float>::max)())) {
        return false;
    }

    const auto dimX = static_cast<std::uint64_t>(volume.dims[0]);
    const auto dimY = static_cast<std::uint64_t>(volume.dims[1]);
    const auto dimZ = static_cast<std::uint64_t>(volume.dims[2]);
    if (volume.dims[0] <= 0 || volume.dims[1] <= 0
        || volume.dims[2] <= 0
        || dimX > (std::numeric_limits<std::uint64_t>::max)() / dimY
        || dimX * dimY
            > (std::numeric_limits<std::uint64_t>::max)() / dimZ) {
        return false;
    }
    const auto voxelCount = dimX * dimY * dimZ;
    if (voxelCount > static_cast<std::uint64_t>(
            (std::numeric_limits<vtkIdType>::max)())) {
        return false;
    }
    int imageDims[3] = {};
    int imageExtent[6] = {};
    double imageSpacing[3] = {};
    double imageOrigin[3] = {};
    image->GetDimensions(imageDims);
    image->GetExtent(imageExtent);
    image->GetSpacing(imageSpacing);
    image->GetOrigin(imageOrigin);
    auto* scalars = image->GetPointData()
        ? image->GetPointData()->GetScalars() : nullptr;
    if (!scalars || scalars->GetDataType() != VTK_FLOAT
        || scalars->GetNumberOfComponents() != 1
        || scalars->GetNumberOfTuples()
            != static_cast<vtkIdType>(voxelCount)
        || scalars->GetVoidPointer(0) != volume.GetVoxelData()) {
        return false;
    }

    GapKernelRequest request{};
    request.abiVersion = GapKernelAbiVersion;
    request.structSize = static_cast<std::uint32_t>(
        sizeof(GapKernelRequest));
    request.voxelData = volume.GetVoxelData();
    request.voxelCount = voxelCount;
    request.validityMask=validityMask ? static_cast<const std::uint8_t*>(validityMask->GetScalarPointer()):nullptr;
    request.validityCount=validityMask ? voxelCount:0;
    request.getCancelled=[](void* context) noexcept -> std::int32_t {
        return static_cast<const std::atomic<bool>*>(context)->load() ? 1:0;
    };
    request.cancelContext=const_cast<std::atomic<bool>*>(&m_isStopping);
    for (int axis = 0; axis < 3; ++axis) {
        if (imageDims[axis] != volume.dims[axis]
            || imageSpacing[axis] != volume.spacing[axis]
            || imageOrigin[axis] != volume.origin[axis]) {
            return false;
        }
        request.dims[axis] = imageDims[axis];
        request.spacing[axis] = imageSpacing[axis];
        request.origin[axis] = imageOrigin[axis];
    }
    std::copy_n(imageExtent, 6, request.extent);

    const auto* direction = image->GetDirectionMatrix();
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            request.direction[row * 3 + column] = direction
                ? direction->GetElement(row, column)
                : static_cast<double>(row == column);
        }
    }
    request.backgroundMean = params.surfParams.background;
    request.materialMean = params.surfParams.material;
    request.isoThreshold = params.surfParams.isoValue;
    request.numberRuns = 1;

    const auto kernelPath = GetKernelPath();
    if (!kernelPath) {
        std::cerr
            << "[GapAnalysis] A unique private kernel runtime was not found.\n"
            << std::flush;
        return false;
    }

    SetLastError(ERROR_SUCCESS);
    auto module = std::make_shared<KernelModule>(
        LoadLibraryExW(
            kernelPath->c_str(),
            nullptr,
            LOAD_WITH_ALTERED_SEARCH_PATH));
    if (!module->Get()) {
        const DWORD error = GetLastError();
        std::wcerr
            << L"[GapAnalysis] Private kernel load failed: "
            << kernelPath->native()
            << L" | win32=" << error << L'\n' << std::flush;
        return false;
    }

    // 完整路径锁定 bridge 本体；加载后再核对实际模块与同目录 DefX，
    // 防止已加载的同名依赖绕过 runtime 对选择。
    const auto loadedKernelPath = GetModulePath(module->Get());
    const HMODULE defxModule = GetModuleHandleW(L"DefXAnalysis.dll");
    const auto loadedDefxPath = defxModule
        ? GetModulePath(defxModule) : std::nullopt;
    const auto expectedDefxPath =
        kernelPath->parent_path() / L"DefXAnalysis.dll";
    if (!loadedKernelPath
        || !GetPathEqual(*kernelPath, *loadedKernelPath)
        || !loadedDefxPath
        || !GetPathEqual(expectedDefxPath, *loadedDefxPath)) {
        std::cerr
            << "[GapAnalysis] Private kernel runtime identity mismatch.\n"
            << std::flush;
        return false;
    }

    std::wcerr
        << L"[GapAnalysis] Private kernel loaded: "
        << loadedKernelPath->native() << L'\n' << std::flush;
    const auto buildResult = reinterpret_cast<GapKernelEntry>(
        GetProcAddress(module->Get(), "BuildGapResult"));
    if (!buildResult) {
        std::cerr
            << "[GapAnalysis] Private kernel entry is unavailable.\n"
            << std::flush;
        return false;
    }
    KernelSinkContext sinkContext{
        this,
        image,
        &result,
        module,
        voxelCount
    };
    const bool isBuilt = buildResult
        (
            &request,
            &GapAnalysisService::Impl::SetKernelResult,
            &sinkContext) != 0;
    if (!isBuilt) {
        result = {};
    }
    return isBuilt;
}
bool GapAnalysisService::Impl::BuildResultPayload(
    KernelBatch& batch,
    vtkImageData* inputImage,
    const GapVoidParams& voidParams,
    GapAnalysisResult& result,
    const std::shared_ptr<DataArrayStorage>& storage) const
{
    result = {};
    if (!inputImage
        || !batch.labelImage
        || batch.header.regionCount < 0
        || static_cast<std::uint64_t>(batch.header.regionCount)
            != static_cast<std::uint64_t>(batch.regions.size())
        || batch.header.totalVoxelCount < 0) {
        return false;
    }

    int inputDims[3] = {};
    int inputExtent[6] = {};
    inputImage->GetDimensions(inputDims);
    inputImage->GetExtent(inputExtent);
    std::uint64_t voxelCount = 1;
    for (int axis = 0; axis < 3; ++axis) {
        if (inputDims[axis] <= 0
            || batch.header.dims[axis] != inputDims[axis]) {
            return false;
        }
        const auto dimension = static_cast<std::uint64_t>(
            inputDims[axis]);
        if (voxelCount
            > (std::numeric_limits<std::uint64_t>::max)()
                / dimension) {
            return false;
        }
        voxelCount *= dimension;
    }
    if (voxelCount > static_cast<std::uint64_t>(
            (std::numeric_limits<vtkIdType>::max)())) {
        return false;
    }
    auto* labelScalars = batch.labelImage->GetPointData()
        ? batch.labelImage->GetPointData()->GetScalars() : nullptr;
    const auto* labels = static_cast<const int*>(
        batch.labelImage->GetScalarPointer());
    if (!labelScalars
        || labelScalars->GetDataType() != VTK_INT
        || labelScalars->GetNumberOfComponents() != 1
        || labelScalars->GetNumberOfTuples()
            != static_cast<vtkIdType>(voxelCount)
        || !labels
        || static_cast<std::uint64_t>(
            batch.header.totalVoxelCount) > voxelCount) {
        return false;
    }

    const float headerValues[]{
        batch.header.materialMean,
        batch.header.materialStd,
        batch.header.airMean,
        batch.header.airStd,
        batch.header.computedThreshold,
        batch.header.materialVolumeMM3,
        batch.header.defectVolumeMM3,
        batch.header.defectVolumeRatio,
        batch.header.objectMean,
        batch.header.objectStd
    };
    for (const float value : headerValues) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    if (batch.header.materialVolumeMM3 < 0.0f
        || batch.header.defectVolumeMM3 < 0.0f
        || batch.header.defectVolumeRatio < 0.0f) {
        return false;
    }

    GapAnalysisResult candidate;
    candidate.voids=DataArray<VoidRegion>(storage);
    candidate.voids.reserve(batch.regions.size());
    std::unordered_set<std::int32_t,std::hash<std::int32_t>,std::equal_to<std::int32_t>,DataArrayAllocator<std::int32_t>> regionIds(0,std::hash<std::int32_t>{},std::equal_to<std::int32_t>{},DataArrayAllocator<std::int32_t>(storage));
    std::uint64_t voidVoxelCount = 0;
    for (const auto& source : batch.regions) {
        if (m_isStopping.load()) {
            return false;
        }
        if (source.id <= 0 || source.voxelCount < 0
            || source.boundaryStatus>1 || source.hasWholeObjectGeometry>1
            || !regionIds.insert(source.id).second) {
            return false;
        }

        const float regionValues[]{
            source.volumeMM3,
            source.equivalentDiameterMM,
            source.radiusMM,
            source.diameterMM,
            source.minGray,
            source.maxGray,
            source.meanGray,
            source.stdDevGray,
            source.grayDeviation,
            source.gapMM,
            source.compactness,
            source.surfaceAreaMM2,
            source.sphericity,
            source.pcaDeviation1,
            source.pcaDeviation2,
            source.pcaDeviation3,
            source.pcaMaxDeviationRatio,
            source.pcaMinDeviationRatio,
            source.projectedAreaXMM2,
            source.projectedAreaYMM2,
            source.projectedAreaZMM2,
            source.projectedSizeX,
            source.projectedSizeY,
            source.projectedSizeZ,
            source.defectProbability
        };
        for (const float value : regionValues) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
        for (const double value : source.centerMM) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
        if (source.volumeMM3 < 0.0f
            || source.equivalentDiameterMM < 0.0f
            || source.radiusMM < 0.0f
            || source.diameterMM < 0.0f
            || source.surfaceAreaMM2 < 0.0f) {
            return false;
        }
        for (int axis = 0; axis < 3; ++axis) {
            if (source.bbox[axis * 2] > source.bbox[axis * 2 + 1]
                || source.bbox[axis * 2] < inputExtent[axis * 2]
                || source.bbox[axis * 2 + 1]
                    > inputExtent[axis * 2 + 1]
                || source.seedVoxel[axis] < inputExtent[axis * 2]
                || source.seedVoxel[axis]
                    > inputExtent[axis * 2 + 1]) {
                return false;
            }
        }
        const auto count = static_cast<std::uint64_t>(
            source.voxelCount);
        if (voidVoxelCount
            > (std::numeric_limits<std::uint64_t>::max)() - count) {
            return false;
        }
        voidVoxelCount += count;

        VoidRegion region;
        region.id = source.id;
        region.voxelCount = source.voxelCount;
        region.volumeMM3 = source.volumeMM3;
        region.equivalentDiameterMM = source.equivalentDiameterMM;
        region.radiusMM = source.radiusMM;
        region.diameterMM = source.diameterMM;
        std::copy_n(source.centerMM, 3, region.centerMM.begin());
        std::copy_n(source.centroidMM, 3, region.centroidMM.begin());
        std::copy_n(source.bbox, 6, region.bbox.begin());
        std::copy_n(source.seedVoxel, 3, region.seedVoxel.begin());
        region.minGray = source.minGray;
        region.maxGray = source.maxGray;
        region.meanGray = source.meanGray;
        region.stdDevGray = source.stdDevGray;
        region.grayDeviation = source.grayDeviation;
        region.gapMM = source.gapMM;
        region.compactness = source.compactness;
        region.surfaceAreaMM2 = source.surfaceAreaMM2;
        region.sphericity = source.sphericity;
        region.pcaDeviation = {
            source.pcaDeviation1,
            source.pcaDeviation2,
            source.pcaDeviation3
        };
        region.pcaMaxDeviationRatio =
            source.pcaMaxDeviationRatio;
        region.pcaMinDeviationRatio =
            source.pcaMinDeviationRatio;
        region.projectedAreaXMM2 = source.projectedAreaXMM2;
        region.projectedAreaYMM2 = source.projectedAreaYMM2;
        region.projectedAreaZMM2 = source.projectedAreaZMM2;
        region.projectedSize = {
            source.projectedSizeX,
            source.projectedSizeY,
            source.projectedSizeZ
        };
        region.defectProbability = source.defectProbability;
        region.boundaryStatus=static_cast<GapBoundaryStatus>(source.boundaryStatus);
        region.hasWholeObjectGeometry=source.hasWholeObjectGeometry!=0;
        candidate.voids.push_back(region);
    }

    std::unordered_map<std::int32_t, std::uint64_t> labelCounts;
    GapPerf::Timer perfLabels;
    // 整卷扫描按连续行程缓存标签判定：大连通腔只做一次集合/计数查询，不逐体素哈希。
    std::int32_t cachedLabel = INT_MIN;
    bool cachedIsKnown = false;
    std::uint64_t* cachedCount = nullptr;
    for (std::size_t index = 0;
        index < static_cast<std::size_t>(voxelCount);
        ++index) {
        if ((index & 4095U) == 0U && m_isStopping.load()) {
            return false;
        }
        const auto label = labels[index];
        if (label < 0) {
            return false;
        }
        if (label > 0) {
            if (label != cachedLabel) {
                cachedLabel = label;
                cachedIsKnown = regionIds.find(label) != regionIds.end();
                cachedCount = &labelCounts[label];
            }
            if (!cachedIsKnown) {
                return false;
            }
            if (*cachedCount
                == (std::numeric_limits<std::uint64_t>::max)()) {
                return false;
            }
            ++*cachedCount;
        }
    }
    GapPerf::Log("result.labelscan",perfLabels.ResetMs());
    for (const auto& region : batch.regions) {
        const auto iterator = labelCounts.find(region.id);
        const std::uint64_t labelCount = iterator == labelCounts.end()
            ? 0 : iterator->second;
        if (labelCount != static_cast<std::uint64_t>(
                region.voxelCount)) {
            return false;
        }
    }

    const auto totalVoxelCount = static_cast<std::uint64_t>(
        batch.header.totalVoxelCount);
    if (voidVoxelCount > totalVoxelCount
        || totalVoxelCount
            > static_cast<std::uint64_t>(
                (std::numeric_limits<std::size_t>::max)())
        || voidVoxelCount
            > static_cast<std::uint64_t>(
                (std::numeric_limits<std::size_t>::max)())) {
        return false;
    }

    candidate.exportResults = batch.exportResults;
    const auto sourceObjectVoxelCount = totalVoxelCount - voidVoxelCount;
    candidate.labelImage = batch.labelImage;
    GapPerf::Timer perfFilter;
    if (voidParams.isFilterEnabled) {
        const auto removed = std::remove_if(candidate.voids.begin(), candidate.voids.end(),
            [&](const auto& region) { return region.volumeMM3 < voidParams.minVolumeMM3; });
        if (removed != candidate.voids.end()) {
            candidate.voids.erase(removed, candidate.voids.end());
            std::unordered_set<std::int32_t> keptIds;
            voidVoxelCount = 0;
            for (const auto& region : candidate.voids) {
                keptIds.insert(region.id);
                voidVoxelCount += static_cast<std::uint64_t>(region.voxelCount);
            }
            auto selectedLabels = vtkSmartPointer<vtkImageData>::New();
            selectedLabels->CopyStructure(batch.labelImage);
            candidate.labelImage = nullptr;
            // 全部排除时先释放原始标签 owner，再分配零标签，避免叠加两份整卷标签。
            if (keptIds.empty()) batch.labelImage = nullptr;
            selectedLabels->AllocateScalars(VTK_INT, 1);
            auto* selected = static_cast<int*>(selectedLabels->GetScalarPointer());
            if (!selected) return false;
            // 同一标签按连续行程缓存保留判定，避免逐体素哈希查询。
            std::int32_t cachedLabel = INT_MIN;
            bool cachedKept = false;
            for (std::size_t index = 0; index < static_cast<std::size_t>(voxelCount); ++index) {
                if ((index & 4095U) == 0U && m_isStopping.load()) return false;
                const auto label = labels[index];
                if (label > 0 && label != cachedLabel) {
                    cachedLabel = label;
                    cachedKept = keptIds.count(label) != 0;
                }
                selected[index] = label > 0 && cachedKept ? label : 0;
            }
            selectedLabels->Modified();
            candidate.labelImage = std::move(selectedLabels);
        }
    }
    GapPerf::Log("result.filter",perfFilter.GetMs());
    candidate.statistics.objectVoxelCount = static_cast<std::size_t>(sourceObjectVoxelCount);
    std::size_t formalVoxels=0;
    for(const auto& region:candidate.voids) {
        if(region.boundaryStatus==GapBoundaryStatus::BoundaryUncertain) {
            ++candidate.statistics.boundaryUncertainCount;
            candidate.statistics.boundaryUncertainVoxelCount+=static_cast<std::size_t>(region.voxelCount);
            candidate.statistics.boundaryUncertainVolumeMM3+=region.volumeMM3;
        }else {++candidate.statistics.voidCount;formalVoxels+=static_cast<std::size_t>(region.voxelCount);}
    }
    candidate.statistics.voidVoxelCount = formalVoxels;
    candidate.statistics.objectVolumeMM3 = static_cast<double>(batch.header.materialVolumeMM3);
    // 未筛选时保留原始统计；开启时统计与选中区域、标签和后续网格使用同一集合。
    if (voidParams.isFilterEnabled) {
        double selectedVolume = 0;
        for (const auto& region : candidate.voids) if(region.boundaryStatus==GapBoundaryStatus::Interior)selectedVolume += region.volumeMM3;
        candidate.statistics.voidVolumeMM3 = selectedVolume;
        candidate.statistics.porosityRatio = candidate.statistics.objectVolumeMM3 > 0
            ? selectedVolume / candidate.statistics.objectVolumeMM3 : 0;
    } else {
        candidate.statistics.voidVolumeMM3 = static_cast<double>(batch.header.defectVolumeMM3);
        candidate.statistics.porosityRatio = static_cast<double>(batch.header.defectVolumeRatio);
    }
    result = std::move(candidate);
    return true;
}

bool GapAnalysisService::Impl::SetRoiEvaluation(const GapParamSnapshot& params,vtkImageData* validityMask,GapAnalysisResult& result,
    const std::shared_ptr<DataArrayStorage>& storage) const
{
    if (!result.labelImage) return false;
    const auto* labels=static_cast<const int*>(result.labelImage->GetScalarPointer());
    const auto count=static_cast<std::size_t>(result.labelImage->GetNumberOfPoints());if (!labels || !count) return false;
    for (auto& region:result.voids) {
        region.parentVoxelCount=region.voxelCount;region.parentVolumeMM3=region.volumeMM3;
        region.intersectionVoxelCount=region.voxelCount;region.intersectionVolumeMM3=region.volumeMM3;
    }
    const auto* validity=validityMask ? static_cast<const unsigned char*>(validityMask->GetScalarPointer()):nullptr;
    result.statistics.actualSupportVoxelCount=validity ? static_cast<std::size_t>(std::count_if(validity,validity+count,[](auto value){return value!=0;})):count;
    result.parent=params.parent ? params.parent:std::make_shared<const GapAnalysisResult>(result);
    struct Intersection {std::size_t count=0;std::array<int,6> bounds{INT_MAX,INT_MIN,INT_MAX,INT_MIN,INT_MAX,INT_MIN};};
    using IntersectionMap=std::unordered_map<int,Intersection,std::hash<int>,std::equal_to<int>,DataArrayAllocator<std::pair<const int,Intersection>>>;
    IntersectionMap intersections(0,std::hash<int>{},std::equal_to<int>{},
        DataArrayAllocator<std::pair<const int,Intersection>>(storage));
    using RegionSet=std::unordered_set<int,std::hash<int>,std::equal_to<int>,DataArrayAllocator<int>>;
    RegionSet detected(0,std::hash<int>{},std::equal_to<int>{},DataArrayAllocator<int>(storage));
    std::size_t evaluated=0;int extent[6];result.labelImage->GetExtent(extent);
    auto evaluation=params.evaluationRoi?params.evaluationRoi->GetQuery():RoiQueryResult{};
    auto detection=params.detectionRoi?params.detectionRoi->GetQuery():RoiQueryResult{};
    if((params.evaluationRoi && (evaluation.error!=RoiError::None || !evaluation.query)) || (params.detectionRoi && (detection.error!=RoiError::None || !detection.query)))return false;
    int dims[3]{};result.labelImage->GetDimensions(dims);
    const auto dimensionX=dims[0]>0?static_cast<std::size_t>(dims[0]):0;
    const auto dimensionY=dims[1]>0?static_cast<std::size_t>(dims[1]):0;
    if(!dimensionX || !dimensionY || dims[2]<=0 || dimensionX>count/dimensionY
        || dimensionX*dimensionY>count/static_cast<std::size_t>(dims[2]))return false;
    const auto plane=dimensionX*dimensionY;
    if(plane>std::numeric_limits<std::size_t>::max()/static_cast<std::size_t>(dims[2])
        || plane*static_cast<std::size_t>(dims[2])!=count)return false;
    // 体素索引到物理点与 vtkImageData::GetPoint 完全同式：origin + direction*(spacing.*index)；
    // 步长只算一次，避免逐体素虚调用 GetPoint 的矩阵展开。
    double spacing[3]{};result.labelImage->GetSpacing(spacing);
    double originPoint[3]{};result.labelImage->GetOrigin(originPoint);
    const auto* direction=result.labelImage->GetDirectionMatrix();
    double axisDirection[3][3]{};
    for(int axis=0;axis<3;++axis)for(int component=0;component<3;++component)
        axisDirection[axis][component]=direction?direction->GetElement(component,axis)
            :(axis==component?1.0:0.0);
    const auto pointAt=[&](std::size_t x,std::size_t y,std::size_t z,double* point) {
        // 与 vtkImageData 相同乘法顺序：direction * (spacing .* index)；index 为绝对索引，
        // 必须加回 extent 低端（非零 extent 网格平移时与 GetPoint/RoiMaskChunk 语义一致）。
        const double indexX=spacing[0]*(static_cast<double>(extent[0])+static_cast<double>(x));
        const double indexY=spacing[1]*(static_cast<double>(extent[2])+static_cast<double>(y));
        const double indexZ=spacing[2]*(static_cast<double>(extent[4])+static_cast<double>(z));
        for(int component=0;component<3;++component)
            point[component]=originPoint[component]+axisDirection[0][component]*indexX
                +axisDirection[1][component]*indexY+axisDirection[2][component]*indexZ;
    };
    const auto containsAt=[&](const std::unique_ptr<RoiQuery>& roi,std::size_t x,std::size_t y,std::size_t z) {
        if(!roi)return true;double point[3];pointAt(x,y,z,point);return roi->GetContains({point[0],point[1],point[2]});
    };
    Intersection* cachedIntersection=nullptr;std::int32_t cachedIntersectionLabel=INT_MIN;
    // 坐标由扫描循环增量维护，避免逐体素除模（43.9M 体素时是主要耗时）。
    const auto accumulateIntersection=[&](std::size_t x,std::size_t y,std::size_t z,int label) {
        if(label!=cachedIntersectionLabel){cachedIntersectionLabel=label;cachedIntersection=&intersections[label];}
        auto& intersection=*cachedIntersection;++intersection.count;
        const std::array<int,3> voxel{extent[0]+static_cast<int>(x),
            extent[2]+static_cast<int>(y),extent[4]+static_cast<int>(z)};
        for (int axis=0;axis<3;++axis) {intersection.bounds[axis*2]=std::min(intersection.bounds[axis*2],voxel[axis]);
            intersection.bounds[axis*2+1]=std::max(intersection.bounds[axis*2+1],voxel[axis]);}
    };
    const bool hasRoi=params.evaluationRoi||params.detectionRoi;
    // 检测 ROI 的“仅 ROI 内”口径：相交体素才进入对象体积/几何，杜绝整孔外溢到 ROI 外。
    const bool clipByDetection=params.detectionRoi&&params.roiPolicy==GapRoiPolicy::InsideOnly;
    // ROI 世界包围盒 → 图像索引包围盒：扫描/重标只走该范围；包围盒外的体素不可能
    // 落在任一 ROI 内，因此结果与逐体素查询完全等价，却避免整卷询点。
    std::int64_t indexLow[3]{0,0,0},indexHigh[3]{-1,-1,-1};
    bool hasRoiBounds=false;
    const auto applyRoiBounds=[&](const RoiReadSnapshot& roi) {
        if(!roi)return;
        const auto bounds=roi->GetBounds();
        double matrix[3][3]{},inverse[3][3]{};
        for(int row=0;row<3;++row)for(int col=0;col<3;++col)
            matrix[row][col]=direction?direction->GetElement(row,col):(row==col?1.0:0.0);
        const double determinant=matrix[0][0]*(matrix[1][1]*matrix[2][2]-matrix[1][2]*matrix[2][1])
            -matrix[0][1]*(matrix[1][0]*matrix[2][2]-matrix[1][2]*matrix[2][0])
            +matrix[0][2]*(matrix[1][0]*matrix[2][1]-matrix[1][1]*matrix[2][0]);
        if(!std::isfinite(determinant)||determinant==0)return;
        inverse[0][0]=(matrix[1][1]*matrix[2][2]-matrix[1][2]*matrix[2][1])/determinant;
        inverse[0][1]=(matrix[0][2]*matrix[2][1]-matrix[0][1]*matrix[2][2])/determinant;
        inverse[0][2]=(matrix[0][1]*matrix[1][2]-matrix[0][2]*matrix[1][1])/determinant;
        inverse[1][0]=(matrix[1][2]*matrix[2][0]-matrix[1][0]*matrix[2][2])/determinant;
        inverse[1][1]=(matrix[0][0]*matrix[2][2]-matrix[0][2]*matrix[2][0])/determinant;
        inverse[1][2]=(matrix[0][2]*matrix[1][0]-matrix[0][0]*matrix[1][2])/determinant;
        inverse[2][0]=(matrix[1][0]*matrix[2][1]-matrix[1][1]*matrix[2][0])/determinant;
        inverse[2][1]=(matrix[0][1]*matrix[2][0]-matrix[0][0]*matrix[2][1])/determinant;
        inverse[2][2]=(matrix[0][0]*matrix[1][1]-matrix[0][1]*matrix[1][0])/determinant;
        constexpr double kInfinity=std::numeric_limits<double>::infinity();
        std::array<double,3> axisLow{kInfinity,kInfinity,kInfinity},axisHigh{-kInfinity,-kInfinity,-kInfinity};
        for(unsigned corner=0;corner<8;++corner) {
            const std::array<double,3> point{bounds[(corner&1)?1:0],bounds[(corner&2)?3:2],bounds[(corner&4)?5:4]};
            for(int component=0;component<3;++component) {
                double local=0;for(int row=0;row<3;++row)local+=inverse[component][row]*(point[row]-originPoint[row]);
                const double value=local/spacing[component];
                axisLow[component]=std::min(axisLow[component],value);
                axisHigh[component]=std::max(axisHigh[component],value);
            }
        }
        std::int64_t roiLow[3]{},roiHigh[3]{};
        for(int axis=0;axis<3;++axis) {
            if(!std::isfinite(axisLow[axis])||!std::isfinite(axisHigh[axis]))return;
            const auto first=static_cast<double>(extent[axis*2]),last=static_cast<double>(extent[axis*2+1]);
            roiLow[axis]=static_cast<std::int64_t>(std::max(first,std::floor(axisLow[axis])-1.0));
            roiHigh[axis]=static_cast<std::int64_t>(std::min(last,std::ceil(axisHigh[axis])+1.0));
        }
        // 该 ROI 与网格无重叠：本身不贡献候选体素，但不得抹掉另一个 ROI 的包围盒。
        for(int axis=0;axis<3;++axis)if(roiLow[axis]>roiHigh[axis])return;
        if(!hasRoiBounds) {
            std::copy_n(roiLow,3,indexLow);std::copy_n(roiHigh,3,indexHigh);hasRoiBounds=true;return;
        }
        // 双 ROI 时取两者包围盒的并集：各自独有的区间都必须进入扫描范围。
        for(int axis=0;axis<3;++axis) {
            indexLow[axis]=std::min(indexLow[axis],roiLow[axis]);
            indexHigh[axis]=std::max(indexHigh[axis],roiHigh[axis]);
        }
    };
    applyRoiBounds(params.evaluationRoi);
    applyRoiBounds(params.detectionRoi);
    if(!hasRoiBounds) {
        for(int axis=0;axis<3;++axis) {
            indexLow[axis]=static_cast<std::int64_t>(extent[axis*2]);
            indexHigh[axis]=static_cast<std::int64_t>(extent[axis*2+1]);
        }
    }
    const bool isScanEmpty=indexLow[0]>indexHigh[0]||indexLow[1]>indexHigh[1]||indexLow[2]>indexHigh[2];
    const auto regionLowX=static_cast<std::size_t>(indexLow[0]-extent[0]);
    const auto regionLowY=static_cast<std::size_t>(indexLow[1]-extent[2]);
    const auto regionLowZ=static_cast<std::size_t>(indexLow[2]-extent[4]);
    const auto regionSizeX=isScanEmpty?0:static_cast<std::size_t>(indexHigh[0]-indexLow[0])+1;
    const auto regionSizeY=isScanEmpty?0:static_cast<std::size_t>(indexHigh[1]-indexLow[1])+1;
    const auto regionSizeZ=isScanEmpty?0:static_cast<std::size_t>(indexHigh[2]-indexLow[2])+1;
    const auto regionPlane=regionSizeX*regionSizeY;
    const auto regionChunks=regionPlane*regionSizeZ;
    bool isMaskPathTrusted=false;
    if(!hasRoi) {
        // 全卷评价且未筛选：评价体素就是有效域支撑，无需再扫整卷标签。
        evaluated=result.statistics.actualSupportVoxelCount;
    } else {
        // ROI 分块掩膜：块内直接读 0/1 字节，Box/VoxelSet/SourceDomain 可整块填充；
        // 首块用三次逐点查询核对索引映射，失败或几何不一致时整体退回逐体素路径。
        RoiMaskRequest maskRequest;
        maskRequest.region.offset={regionLowX,regionLowY,regionLowZ};
        maskRequest.region.size={regionSizeX,regionSizeY,regionSizeZ};
        maskRequest.getCancelled=[this]{return m_isStopping.load();};
        bool isMaskUsable=!isScanEmpty,isEvaluationChecked=false,isDetectionChecked=false;
        std::int32_t lastDetectedLabel=INT_MIN;
        while(isMaskUsable) {
            RoiMaskResult evaluationMask,detectionMask;
            if(params.evaluationRoi){evaluationMask=params.evaluationRoi->GetMaskChunk(maskRequest);
                if(evaluationMask.error!=RoiError::None){isMaskUsable=false;break;}}
            if(params.detectionRoi){detectionMask=params.detectionRoi->GetMaskChunk(maskRequest);
                if(detectionMask.error!=RoiError::None){isMaskUsable=false;break;}}
            const auto& primary=params.evaluationRoi?evaluationMask:detectionMask;
            const auto chunkBytes=primary.values.size();
            if(!chunkBytes){isMaskUsable=false;break;}
            const auto localOf=[&](std::size_t local,std::size_t& x,std::size_t& y,std::size_t& z) {
                x=regionLowX+local%regionSizeX;
                y=regionLowY+(local/regionSizeX)%regionSizeY;
                z=regionLowZ+local/regionPlane;
            };
            const auto probeMatches=[&](const RoiMaskResult& mask,const std::unique_ptr<RoiQuery>& roi,bool& isChecked) {
                if(isChecked||!roi)return true;isChecked=true;
                const std::array<std::size_t,3> probes{0,chunkBytes/2,chunkBytes-1};
                for(const auto probe:probes) {
                    const auto local=maskRequest.voxelOffset+probe;if(local>=regionChunks)continue;
                    std::size_t x=0,y=0,z=0;localOf(local,x,y,z);
                    if((mask.values[probe]!=0)!=containsAt(roi,x,y,z))return false;
                }
                return true;
            };
            if(!probeMatches(evaluationMask,evaluation.query,isEvaluationChecked)
                ||!probeMatches(detectionMask,detection.query,isDetectionChecked)){isMaskUsable=false;break;}
            const auto offset=maskRequest.voxelOffset;
            std::size_t x=regionLowX+offset%regionSizeX;
            std::size_t y=regionLowY+(offset/regionSizeX)%regionSizeY;
            std::size_t z=regionLowZ+offset/regionPlane;
            auto index=(z*dimensionY+y)*dimensionX+x;
            const auto xEnd=regionLowX+regionSizeX,yEnd=regionLowY+regionSizeY;
            for(std::size_t k=0;k<chunkBytes;++k) {
                if(!(index&4095U)&&m_isStopping.load())return false;
                if(!validity||validity[index]) {
                    const bool isSelected=!params.evaluationRoi||evaluationMask.values[k]!=0;
                    const bool isDetectionInside=!params.detectionRoi||detectionMask.values[k]!=0;
                    if(isSelected)++evaluated;
                    const auto label=labels[index];
                    if(label>0) {
                        if(isDetectionInside&&label!=lastDetectedLabel) {
                            detected.insert(label);lastDetectedLabel=label;
                        }
                        if(isSelected&&(params.evaluationRoi||clipByDetection)&&(!clipByDetection||isDetectionInside))
                            accumulateIntersection(x,y,z,label);
                    }
                }
                ++x;++index;
                if(x==xEnd){x=regionLowX;++y;index+=dimensionX-regionSizeX;
                    if(y==yEnd){y=regionLowY;++z;index+=(dimensionY-regionSizeY)*dimensionX;}}
            }
            if(primary.isComplete)break;
            if(primary.nextOffset<=maskRequest.voxelOffset){isMaskUsable=false;break;}
            maskRequest.voxelOffset=primary.nextOffset;
        }
        if(isMaskUsable)isMaskPathTrusted=true;
        else {
            // 分块路径不可用：丢弃中间量，按逐体素 ROI 查询重算，结果与旧实现一致。
            intersections.clear();detected.clear();evaluated=0;
            cachedIntersection=nullptr;cachedIntersectionLabel=INT_MIN;
            lastDetectedLabel=INT_MIN;
            for(std::int64_t z=indexLow[2];z<=indexHigh[2];++z)
                for(std::int64_t y=indexLow[1];y<=indexHigh[1];++y)
                    for(std::int64_t x=indexLow[0];x<=indexHigh[0];++x) {
                        const auto index=(static_cast<std::size_t>(z-extent[4])*dimensionY
                            +static_cast<std::size_t>(y-extent[2]))*dimensionX+static_cast<std::size_t>(x-extent[0]);
                        if(!(index&4095U)&&m_isStopping.load())return false;
                        if(validity&&!validity[index])continue;
                        const auto sx=static_cast<std::size_t>(x-extent[0]);
                        const auto sy=static_cast<std::size_t>(y-extent[2]);
                        const auto sz=static_cast<std::size_t>(z-extent[4]);
                        const bool isSelected=containsAt(evaluation.query,sx,sy,sz);
                        if(isSelected)++evaluated;
                        const auto label=labels[index];
                        if(label<=0)continue;
                        const bool isDetectionInside=containsAt(detection.query,sx,sy,sz);
                        if(isDetectionInside&&label!=lastDetectedLabel){detected.insert(label);lastDetectedLabel=label;}
                        if(isSelected&&(params.evaluationRoi||clipByDetection)&&(!clipByDetection||isDetectionInside))
                            accumulateIntersection(sx,sy,sz,label);
                    }
        }
    }
    const double voxelVolume=spacing[0]*spacing[1]*spacing[2]*std::abs(result.labelImage->GetDirectionMatrix()->Determinant());
    RegionSet kept(0,std::hash<int>{},std::equal_to<int>{},DataArrayAllocator<int>(storage));
    DataArray<VoidRegion> selectedRegions(storage);std::size_t selectedVoxels=0,formalCount=0,boundaryCount=0,boundaryVoxels=0;double selectedVolume=0,boundaryVolume=0;
    for (auto region:result.voids) {
        if (params.detectionRoi && !detected.count(region.id)) continue;
        const auto found=intersections.find(region.id);if (params.evaluationRoi && found==intersections.end()) continue;
        // 无 ROI 的整卷结果沿用父对象自身交集量；只有评价 ROI 或“仅 ROI 内”检测
        // 才由扫描结果覆盖（整孔保留模式的交集量仍是完整对象量）。
        if (params.evaluationRoi || clipByDetection) {
            region.intersectionVoxelCount=found==intersections.end()?0:static_cast<std::int64_t>(found->second.count);
            region.intersectionVolumeMM3=region.intersectionVoxelCount*voxelVolume;
        }
        if (params.roiPolicy==GapRoiPolicy::InsideOnly && (params.evaluationRoi || clipByDetection)
            && found!=intersections.end()) {
            region.voxelCount=region.intersectionVoxelCount;region.volumeMM3=static_cast<float>(region.intersectionVolumeMM3);
            region.bbox=found->second.bounds;region.isRoiPartial=region.voxelCount!=region.parentVoxelCount;region.hasWholeObjectGeometry=region.hasWholeObjectGeometry && !region.isRoiPartial;
        }
        if (params.voidParams.isFilterEnabled && region.volumeMM3<params.voidParams.minVolumeMM3) continue;
        kept.insert(region.id);
        if(region.boundaryStatus==GapBoundaryStatus::BoundaryUncertain) {
            ++boundaryCount;boundaryVoxels+=static_cast<std::size_t>(region.voxelCount);boundaryVolume+=region.volumeMM3;
        }else {++formalCount;selectedVoxels+=static_cast<std::size_t>(region.voxelCount);selectedVolume+=region.volumeMM3;}
        selectedRegions.push_back(std::move(region));
    }
    const bool partial=std::any_of(selectedRegions.begin(),selectedRegions.end(),[](const auto& r){return r.isRoiPartial;});
    if (partial || selectedRegions.size()!=result.voids.size()) {
        auto image=vtkSmartPointer<vtkImageData>::New();image->CopyStructure(result.labelImage);image->AllocateScalars(VTK_INT,1);auto* selected=static_cast<int*>(image->GetScalarPointer());if (!selected) return false;
        const bool clipInside=params.roiPolicy==GapRoiPolicy::InsideOnly
            && (params.evaluationRoi || clipByDetection);
        // 同一标签的保留判定按连续行程缓存，避免逐体素 unordered_set 查询。
        std::int32_t cachedLabel=INT_MIN;bool cachedKept=false;
        const auto keepLabel=[&](int label) {
            if(label<=0)return false;
            if(label!=cachedLabel){cachedLabel=label;cachedKept=kept.count(label)!=0;}
            return cachedKept;
        };
        const bool needsEvaluationMask=clipInside&&params.evaluationRoi!=nullptr;
        const bool needsDetectionMask=clipInside&&clipByDetection;
        bool isComplete=!clipInside;
        if(clipInside) {
            // 包围盒外不可能是 ROI 内：整体清零后只写 ROI 包围盒。
            std::fill_n(selected,count,0);
            if(isScanEmpty)isComplete=true;
        }
        if(clipInside&&!isScanEmpty&&isMaskPathTrusted) {
            RoiMaskRequest maskRequest;
            maskRequest.region.offset={regionLowX,regionLowY,regionLowZ};
            maskRequest.region.size={regionSizeX,regionSizeY,regionSizeZ};
            maskRequest.getCancelled=[this]{return m_isStopping.load();};
            for(;;) {
                RoiMaskResult evaluationMask,detectionMask;
                if(needsEvaluationMask){evaluationMask=params.evaluationRoi->GetMaskChunk(maskRequest);
                    if(evaluationMask.error!=RoiError::None)break;}
                if(needsDetectionMask){detectionMask=params.detectionRoi->GetMaskChunk(maskRequest);
                    if(detectionMask.error!=RoiError::None)break;}
                const auto& primary=needsEvaluationMask?evaluationMask:detectionMask;
                if(!primary.values.size())break;
                const auto offset=maskRequest.voxelOffset;
                std::size_t x=regionLowX+offset%regionSizeX;
                std::size_t y=regionLowY+(offset/regionSizeX)%regionSizeY;
                std::size_t z=regionLowZ+offset/regionPlane;
                auto index=(z*dimensionY+y)*dimensionX+x;
                const auto xEnd=regionLowX+regionSizeX,yEnd=regionLowY+regionSizeY;
                for(std::size_t k=0;k<primary.values.size();++k) {
                    const bool isInside=(!needsEvaluationMask||evaluationMask.values[k]!=0)
                        &&(!needsDetectionMask||detectionMask.values[k]!=0);
                    if(isInside) {
                        if(!(index&4095U)&&m_isStopping.load())return false;
                        const auto label=labels[index];
                        selected[index]=keepLabel(label)?label:0;
                    }
                    ++x;++index;
                    if(x==xEnd){x=regionLowX;++y;index+=dimensionX-regionSizeX;
                        if(y==yEnd){y=regionLowY;++z;index+=(dimensionY-regionSizeY)*dimensionX;}}
                }
                if(primary.isComplete){isComplete=true;break;}
                if(primary.nextOffset<=maskRequest.voxelOffset)break;
                maskRequest.voxelOffset=primary.nextOffset;
            }
        }
        if(clipInside&&!isComplete) {
            // 掩膜分块不可用：在 ROI 包围盒内逐体素重算，保证“仅 ROI 内”语义不变。
            for(std::int64_t z=indexLow[2];z<=indexHigh[2];++z)
                for(std::int64_t y=indexLow[1];y<=indexHigh[1];++y)
                    for(std::int64_t x=indexLow[0];x<=indexHigh[0];++x) {
                        const auto index=(static_cast<std::size_t>(z-extent[4])*dimensionY
                            +static_cast<std::size_t>(y-extent[2]))*dimensionX+static_cast<std::size_t>(x-extent[0]);
                        if(!(index&4095U)&&m_isStopping.load())return false;
                        const auto sx=static_cast<std::size_t>(x-extent[0]);
                        const auto sy=static_cast<std::size_t>(y-extent[2]);
                        const auto sz=static_cast<std::size_t>(z-extent[4]);
                        const bool isInside=(!params.evaluationRoi||containsAt(evaluation.query,sx,sy,sz))
                            &&(!clipByDetection||containsAt(detection.query,sx,sy,sz));
                        const auto label=labels[index];
                        selected[index]=(keepLabel(label)&&isInside)?label:0;
                    }
        } else if(!clipInside) {
            // WholeIfIntersects 只清洗被移除对象的标签，不裁切保留对象的 ROI 外几何。
            for (std::size_t i=0;i<count;++i) {
                if (!(i%4096) && m_isStopping.load()) return false;
                const auto label=labels[i];
                selected[i]=keepLabel(label)?label:0;
            }
        }
        image->Modified();result.labelImage=std::move(image);
    }
    result.voids=std::move(selectedRegions);
    result.statistics.voidCount=formalCount;
    result.statistics.boundaryUncertainCount=boundaryCount;
    result.statistics.boundaryUncertainVoxelCount=boundaryVoxels;
    result.statistics.boundaryUncertainVolumeMM3=boundaryVolume;
    if (params.voidParams.isFilterEnabled || params.evaluationRoi || params.detectionRoi) {
        result.statistics.voidVoxelCount=selectedVoxels;result.statistics.voidVolumeMM3=selectedVolume;
    }
    result.statistics.evaluationVoxelCount=evaluated;
    result.statistics.evaluationRoi=params.evaluationRoi ? std::optional<DataRevisionRef>{params.evaluationRoi->GetRevision()}:std::nullopt;
    result.statistics.detectionRoi=params.detectionRoi ? std::optional<DataRevisionRef>{params.detectionRoi->GetRevision()}:std::nullopt;
    // 供应商只提供完整对象量，未提供区域内材料支持；不伪造区域孔隙率。
    result.statistics.isPorosityAvailable=!params.evaluationRoi && !params.detectionRoi
        && (!validityMask || result.statistics.objectVolumeMM3>0);
    if (params.voidParams.isFilterEnabled || params.evaluationRoi || params.detectionRoi)
        result.statistics.porosityRatio=result.statistics.objectVolumeMM3>0 ? selectedVolume/result.statistics.objectVolumeMM3:0;
    return true;
}

bool GapAnalysisService::Impl::GetRequestValid(
    const GapSurfaceConfig& surface,
    const GapVoidParams& voidParams) const
{
    if (!std::isfinite(surface.dataRangeRatio)
        || !std::isfinite(surface.absoluteIsoValue)
        || !std::isfinite(surface.backgroundMean)
        || !std::isfinite(surface.materialMean)
        || !std::isfinite(voidParams.minVolumeMM3)) {
        return false;
    }

    switch (surface.isoMode) {
    case GapIsoMode::DataRangeRatio:
        if (surface.dataRangeRatio < 0.0
            || surface.dataRangeRatio > 1.0) {
            return false;
        }
        break;
    case GapIsoMode::AbsoluteValue:
        break;
    default:
        return false;
    }

    return surface.backgroundMean <= surface.materialMean
        && voidParams.minVolumeMM3 >= 0.0
        && voidParams.minVolumeMM3
            <= static_cast<double>(
                (std::numeric_limits<float>::max)())
        && (voidParams.minVolumeMM3 == 0.0
            || voidParams.minVolumeMM3
                >= static_cast<double>(
                    (std::numeric_limits<float>::denorm_min)()));
}

bool GapAnalysisService::Impl::GetValidityMaskValid(
    vtkImageData* image,
    vtkImageData* validityMask)
{
    if (!validityMask) {
        return true;
    }
    if (!image
        || validityMask->GetScalarType() != VTK_UNSIGNED_CHAR
        || validityMask->GetNumberOfScalarComponents() != 1
        || !validityMask->GetScalarPointer()) {
        return false;
    }
    auto* maskScalars = validityMask->GetPointData()
        ? validityMask->GetPointData()->GetScalars() : nullptr;
    if (!maskScalars
        || maskScalars->GetNumberOfTuples()
            != image->GetNumberOfPoints()) {
        return false;
    }

    int imageExtent[6] = {};
    int maskExtent[6] = {};
    double imageOrigin[3] = {};
    double maskOrigin[3] = {};
    double imageSpacing[3] = {};
    double maskSpacing[3] = {};
    image->GetExtent(imageExtent);
    validityMask->GetExtent(maskExtent);
    image->GetOrigin(imageOrigin);
    validityMask->GetOrigin(maskOrigin);
    image->GetSpacing(imageSpacing);
    validityMask->GetSpacing(maskSpacing);
    for (int index = 0; index < 6; ++index) {
        if (imageExtent[index] != maskExtent[index]) {
            return false;
        }
    }
    for (int axis = 0; axis < 3; ++axis) {
        if (imageOrigin[axis] != maskOrigin[axis]
            || imageSpacing[axis] != maskSpacing[axis]) {
            return false;
        }
    }

    const auto* imageDirection = image->GetDirectionMatrix();
    const auto* maskDirection = validityMask->GetDirectionMatrix();
    if (!imageDirection || !maskDirection) {
        return imageDirection == maskDirection;
    }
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

bool GapAnalysisService::Impl::BuildInputBuffer(
    vtkSmartPointer<vtkImageData> image,
    vtkImageData* validityMask,
    GapInputBuffer& out) const
{
    if (!image
        || !GetValidityMaskValid(image, validityMask)) {
        return false;
    }

    int dims[3] = { 0, 0, 0 };
    image->GetDimensions(dims);
    if (dims[0] <= 0 || dims[1] <= 0 || dims[2] <= 0) {
        return false;
    }

    auto scalars = image->GetPointData() ? image->GetPointData()->GetScalars() : nullptr;
    if (!scalars || scalars->GetNumberOfComponents() != 1
        || scalars->GetDataType() != VTK_FLOAT) {
        return false;
    }

    const auto dimX = static_cast<std::size_t>(dims[0]);
    const auto dimY = static_cast<std::size_t>(dims[1]);
    const auto dimZ = static_cast<std::size_t>(dims[2]);
    const auto maxCount = (std::numeric_limits<std::size_t>::max)();
    if (dimX > maxCount / dimY || dimX * dimY > maxCount / dimZ) {
        return false;
    }
    const auto expectedCount = dimX * dimY * dimZ;
    if (expectedCount > static_cast<std::size_t>((std::numeric_limits<vtkIdType>::max)())
        || scalars->GetNumberOfTuples()
            != static_cast<vtkIdType>(expectedCount)) {
        return false;
    }

    out.dims = { dims[0], dims[1], dims[2] }; // voxel index 布局为 [x, y, z]。

    double spacing[3] = { 1.0, 1.0, 1.0 };
    image->GetSpacing(spacing);
    // 此处信任 DataManager 生产的 spacing/origin 已合法；DefX 请求入口会再次核对 VTK 几何。
    out.spacing = { spacing[0], spacing[1], spacing[2] }; // 输入 physical 坐标每 voxel 间距，沿 [x, y, z]。

    double origin[3] = { 0.0, 0.0, 0.0 };
    image->GetOrigin(origin);
    out.origin = { origin[0], origin[1], origin[2] }; // 输入 physical 坐标原点，沿 [x, y, z]。

    // BuildInputSnapshot 已把所有标量归一到同一份连续 float 快照；这里只扫描数值域并建立只读别名。
    const auto* source = static_cast<const float*>(
        scalars->GetVoidPointer(0));
    if (!source) {
        return false;
    }
    const auto* mask = validityMask
        ? static_cast<const unsigned char*>(
            validityMask->GetScalarPointer())
        : nullptr;
    float minValue = (std::numeric_limits<float>::max)();
    float maxValue = (std::numeric_limits<float>::lowest)();
    bool hasValidVoxel = false;
    GapPerf::Timer perfScan;
    for (std::size_t index = 0; index < expectedCount; ++index) {
        if (mask && mask[index] == 0) {
            continue;
        }
        if (!std::isfinite(source[index])) {
            return false;
        }
        hasValidVoxel = true;
        minValue = (std::min)(minValue, source[index]);
        maxValue = (std::max)(maxValue, source[index]);
    }
    if (!hasValidVoxel) {
        return false;
    }
    GapPerf::Log("input.minmax",perfScan.GetMs());
    out.minVal = minValue;
    out.maxVal = maxValue;
    try {
        std::shared_ptr<const void> imageOwner =
            std::make_shared<vtkSmartPointer<vtkImageData>>(
                std::move(image));
        return out.SetVoxels(std::move(imageOwner), source);
    }
    catch (const std::bad_alloc&) {
        return false;
    }
}

vtkSmartPointer<vtkImageData> GapAnalysisService::Impl::BuildLabelImage(
    const std::int32_t* labelData,
    const std::size_t labelCount,
    vtkImageData* inputImage,
    std::shared_ptr<const void> labelOwner) const
{
    // 原始标签值和 x-fast 布局保持不变；CopyStructure 保留完整 extent、spacing、
    // origin 与 direction，避免 Feature 重新构造几何后产生 overlay 错位。
    if (!inputImage || !labelData || !labelOwner || labelCount == 0
        || labelCount
            > static_cast<std::size_t>(
                (std::numeric_limits<vtkIdType>::max)())
        || inputImage->GetNumberOfPoints()
            != static_cast<vtkIdType>(labelCount)) {
        return nullptr;
    }

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->CopyStructure(inputImage);
    static_assert(sizeof(int) == sizeof(std::int32_t));
    auto scalars = vtkSmartPointer<KernelOwnedIntArray>::New();
    scalars->SetNumberOfComponents(1);
    scalars->SetArray(
        const_cast<int*>(
            reinterpret_cast<const int*>(labelData)),
        static_cast<vtkIdType>(labelCount),
        1);
    scalars->SetOwner(std::move(labelOwner));
    image->GetPointData()->SetScalars(scalars);
    if (image->GetScalarPointer() != labelData
        || image->GetNumberOfPoints()
            != static_cast<vtkIdType>(labelCount)) {
        return nullptr;
    }
    image->Modified();
    return image;
}

std::shared_ptr<const LabelMap3DPayload> GapAnalysisService::Impl::CreateLabelPayload(
    vtkImageData* labels,
    const GridGeometry3D& geometry,
    const std::atomic<bool>& isStopping,const char* id)
{
    const auto voxelCount = GetGridVoxelCount(geometry);
    auto* scalars = labels && labels->GetPointData()
        ? labels->GetPointData()->GetScalars() : nullptr;
    if (!voxelCount || !scalars
        || scalars->GetDataType() != VTK_INT
        || !scalars->GetVoidPointer(0)
        || scalars->GetNumberOfComponents() != 1
        || scalars->GetNumberOfTuples()
            != static_cast<vtkIdType>(*voxelCount)) {
        return {};
    }
    if (*voxelCount > std::numeric_limits<std::size_t>::max() / sizeof(std::int32_t)) return {};
    auto values = std::make_unique<std::vector<std::int32_t>>(*voxelCount);
    const auto* source = static_cast<const std::int32_t*>(scalars->GetVoidPointer(0));
    constexpr std::size_t copyBatch = 65536;
    for (std::size_t offset = 0; offset < values->size(); offset += copyBatch) {
        if (isStopping.load()) return {};
        std::copy_n(source + offset, std::min(copyBatch, values->size() - offset),
            values->data() + offset);
    }
    if (isStopping.load()) return {};
    return LabelMapBuilder::Build(geometry, std::move(values),
        [&isStopping] { return isStopping.load(); }, id,
        std::string_view(id)=="GapAnalysis.labels" ? "Gap analysis":"Gap parent detection");
}

std::shared_ptr<const RecordTablePayload> GapAnalysisService::Impl::CreateVoidTable(
    const DataArray<VoidRegion>& regions,
    const std::atomic<bool>& isStopping,const DataArray<GapSurfaceRange>* ranges)
{
    ResultArrayStorage columnsStorage;
    const auto storage=columnsStorage.GetStorage();

    DataArray<std::int64_t> ids(storage);
    DataArray<std::int64_t> voxelCounts(storage);
    DataArray<double> volumes(storage);
    DataArray<double> equivalentDiameters(storage);
    DataArray<double> radii(storage);
    DataArray<double> diameters(storage);
    DataArray<std::array<double, 3>> centers(storage);
    DataArray<std::array<std::int64_t, 3>> centroids(storage);
    DataArray<std::array<std::int64_t, 6>> boxes(storage);
    DataArray<std::array<std::int64_t, 3>> seeds(storage);
    DataArray<double> minimumGrayValues(storage);
    DataArray<double> maximumGrayValues(storage);
    DataArray<double> meanGrayValues(storage);
    DataArray<double> grayStandardDeviations(storage);
    DataArray<double> grayDeviations(storage);
    DataArray<double> gaps(storage);
    DataArray<double> compactnessValues(storage);
    DataArray<double> surfaceAreas(storage);
    DataArray<double> sphericityValues(storage);
    DataArray<std::array<double, 3>> pcaDeviations(storage);
    DataArray<double> pcaMaximumDeviationRatios(storage);
    DataArray<double> pcaMinimumDeviationRatios(storage);
    DataArray<double> projectedAreasX(storage);
    DataArray<double> projectedAreasY(storage);
    DataArray<double> projectedAreasZ(storage);
    DataArray<std::array<double, 3>> projectedSizes(storage);
    DataArray<double> probabilities(storage);
    ids.reserve(regions.size());
    voxelCounts.reserve(regions.size());
    volumes.reserve(regions.size());
    equivalentDiameters.reserve(regions.size());
    radii.reserve(regions.size());
    diameters.reserve(regions.size());
    centers.reserve(regions.size());
    centroids.reserve(regions.size());
    boxes.reserve(regions.size());
    seeds.reserve(regions.size());
    minimumGrayValues.reserve(regions.size());
    maximumGrayValues.reserve(regions.size());
    meanGrayValues.reserve(regions.size());
    grayStandardDeviations.reserve(regions.size());
    grayDeviations.reserve(regions.size());
    gaps.reserve(regions.size());
    compactnessValues.reserve(regions.size());
    surfaceAreas.reserve(regions.size());
    sphericityValues.reserve(regions.size());
    pcaDeviations.reserve(regions.size());
    pcaMaximumDeviationRatios.reserve(regions.size());
    pcaMinimumDeviationRatios.reserve(regions.size());
    projectedAreasX.reserve(regions.size());
    projectedAreasY.reserve(regions.size());
    projectedAreasZ.reserve(regions.size());
    projectedSizes.reserve(regions.size());
    probabilities.reserve(regions.size());
    for (const auto& region : regions) {
        if (isStopping.load()) return {};
        ids.push_back(region.id);
        voxelCounts.push_back(region.voxelCount);
        volumes.push_back(region.volumeMM3);
        equivalentDiameters.push_back(region.equivalentDiameterMM);
        radii.push_back(region.radiusMM);
        diameters.push_back(region.diameterMM);
        centers.push_back(region.centerMM);
        std::array<std::int64_t, 3> centroid{};
        std::transform(
            region.centroidMM.begin(), region.centroidMM.end(),
            centroid.begin(),
            [](const std::int32_t value) {
                return static_cast<std::int64_t>(value);
            });
        centroids.push_back(centroid);
        std::array<std::int64_t, 6> box{};
        std::transform(
            region.bbox.begin(), region.bbox.end(), box.begin(),
            [](const std::int32_t value) {
                return static_cast<std::int64_t>(value);
            });
        boxes.push_back(box);
        std::array<std::int64_t, 3> seed{};
        std::transform(
            region.seedVoxel.begin(), region.seedVoxel.end(), seed.begin(),
            [](const std::int32_t value) {
                return static_cast<std::int64_t>(value);
            });
        seeds.push_back(seed);
        minimumGrayValues.push_back(region.minGray);
        maximumGrayValues.push_back(region.maxGray);
        meanGrayValues.push_back(region.meanGray);
        grayStandardDeviations.push_back(region.stdDevGray);
        grayDeviations.push_back(region.grayDeviation);
        gaps.push_back(region.gapMM);
        compactnessValues.push_back(region.compactness);
        surfaceAreas.push_back(region.surfaceAreaMM2);
        sphericityValues.push_back(region.sphericity);
        pcaDeviations.push_back({
            static_cast<double>(region.pcaDeviation[0]),
            static_cast<double>(region.pcaDeviation[1]),
            static_cast<double>(region.pcaDeviation[2]) });
        pcaMaximumDeviationRatios.push_back(
            region.pcaMaxDeviationRatio);
        pcaMinimumDeviationRatios.push_back(
            region.pcaMinDeviationRatio);
        projectedAreasX.push_back(region.projectedAreaXMM2);
        projectedAreasY.push_back(region.projectedAreaYMM2);
        projectedAreasZ.push_back(region.projectedAreaZMM2);
        projectedSizes.push_back({
            static_cast<double>(region.projectedSize[0]),
            static_cast<double>(region.projectedSize[1]),
            static_cast<double>(region.projectedSize[2]) });
        probabilities.push_back(region.defectProbability);
    }
    DataArray<std::uint64_t> sortedRows(storage);sortedRows.resize(regions.size());std::iota(sortedRows.begin(),sortedRows.end(),0);
    std::sort(sortedRows.begin(),sortedRows.end(),[&](auto a,auto b){
        if(isStopping.load())throw std::runtime_error("Gap object indexing cancelled.");return regions[a].id<regions[b].id;});
    DataArray<std::uint64_t> pointFirst(storage),pointCounts(storage),triangleFirst(storage),triangleCounts(storage);
    DataArray<std::uint8_t> hasGeometry(storage);
    for(const auto& region:regions) {
        if(isStopping.load())return {};
        const GapSurfaceRange* range=nullptr;
        if(ranges){const auto found=std::lower_bound(ranges->begin(),ranges->end(),region.id,
            [](const auto& row,auto id){return row.id<id;});if(found!=ranges->end()&&found->id==region.id)range=&*found;}
        pointFirst.push_back(range?range->firstPoint:0);pointCounts.push_back(range?range->pointCount:0);
        triangleFirst.push_back(range?range->firstTriangle:0);triangleCounts.push_back(range?range->triangleCount:0);
        hasGeometry.push_back(range?1:0);
    }
    auto table = std::make_shared<const RecordTablePayload>(
        gapVoidTableType,
        "gap-analysis.void-regions",
        std::vector<RecordColumn>{
            { "void-id", std::move(ids) },
            { "boundary-status",[&]{DataArray<std::uint64_t> v(storage);for(const auto& r:regions)v.push_back(static_cast<std::uint64_t>(r.boundaryStatus));return v;}() },
            { "voxel-count", std::move(voxelCounts) },
            { "volume-mm3", std::move(volumes) },
            { "equivalent-diameter-mm", std::move(equivalentDiameters) },
            { "radius-mm", std::move(radii) },
            { "diameter-mm", std::move(diameters) },
            { "center-mm", std::move(centers) },
            { "centroid-mm", std::move(centroids) },
            { "voxel-bbox", std::move(boxes) },
            { "seed-voxel", std::move(seeds) },
            { "gray-min", std::move(minimumGrayValues) },
            { "gray-max", std::move(maximumGrayValues) },
            { "gray-mean", std::move(meanGrayValues) },
            { "gray-standard-deviation",
              std::move(grayStandardDeviations) },
            { "gray-deviation", std::move(grayDeviations) },
            { "gap-mm", std::move(gaps) },
            { "compactness", std::move(compactnessValues) },
            { "surface-area-mm2", std::move(surfaceAreas) },
            { "sphericity", std::move(sphericityValues) },
            { "pca-deviation", std::move(pcaDeviations) },
            { "pca-maximum-deviation-ratio",
              std::move(pcaMaximumDeviationRatios) },
            { "pca-minimum-deviation-ratio",
              std::move(pcaMinimumDeviationRatios) },
            { "projected-area-x-mm2", std::move(projectedAreasX) },
            { "projected-area-y-mm2", std::move(projectedAreasY) },
            { "projected-area-z-mm2", std::move(projectedAreasZ) },
            { "projected-size-voxel", std::move(projectedSizes) },
            { "defect-probability", std::move(probabilities) },
            { "parent-voxel-count",[&]{DataArray<std::int64_t> v(storage);for(const auto& r:regions)v.push_back(r.parentVoxelCount);return v;}() },
            { "intersection-voxel-count",[&]{DataArray<std::int64_t> v(storage);for(const auto& r:regions)v.push_back(r.intersectionVoxelCount);return v;}() },
            { "parent-volume-mm3",[&]{DataArray<double> v(storage);for(const auto& r:regions)v.push_back(r.parentVolumeMM3);return v;}() },
            { "intersection-volume-mm3",[&]{DataArray<double> v(storage);for(const auto& r:regions)v.push_back(r.intersectionVolumeMM3);return v;}() },
            { "roi-partial",[&]{DataArray<std::uint64_t> v(storage);for(const auto& r:regions)v.push_back(r.isRoiPartial?1:0);return v;}() },
            { "whole-object-geometry",[&]{DataArray<std::uint64_t> v(storage);for(const auto& r:regions)v.push_back(r.hasWholeObjectGeometry?1:0);return v;}() },
            { "object-row-by-id",std::move(sortedRows) },
            { "mesh-first-point",std::move(pointFirst) },{ "mesh-point-count",std::move(pointCounts) },
            { "mesh-first-triangle",std::move(triangleFirst) },{ "mesh-triangle-count",std::move(triangleCounts) },
            { "mesh-range-valid",std::move(hasGeometry) } });
    columnsStorage.Finish();return table->GetValid() ? table : nullptr;
}

std::shared_ptr<const RecordTablePayload> GapAnalysisService::Impl::CreateStatisticsTable(
    const GapStatistics& statistics)
{
    auto table = std::make_shared<const RecordTablePayload>(
        gapStatisticsType,
        "gap-analysis.statistics",
        std::vector<RecordColumn>{
            { "object-voxel-count",
              std::vector<std::uint64_t>{ statistics.objectVoxelCount } },
            { "void-voxel-count",
              std::vector<std::uint64_t>{ statistics.voidVoxelCount } },
            { "void-count",std::vector<std::uint64_t>{statistics.voidCount} },
            { "boundary-uncertain-count",std::vector<std::uint64_t>{statistics.boundaryUncertainCount} },
            { "boundary-uncertain-voxel-count",std::vector<std::uint64_t>{statistics.boundaryUncertainVoxelCount} },
            { "boundary-uncertain-volume-mm3",std::vector<double>{statistics.boundaryUncertainVolumeMM3} },
            { "object-volume-mm3",
              std::vector<double>{ statistics.objectVolumeMM3 } },
            { "void-volume-mm3",
              std::vector<double>{ statistics.voidVolumeMM3 } },
            { "porosity-ratio",
              std::vector<double>{ statistics.porosityRatio } },
            { "porosity-available",std::vector<std::uint64_t>{statistics.isPorosityAvailable?1ULL:0ULL} },
            { "evaluation-voxel-count",std::vector<std::uint64_t>{statistics.evaluationVoxelCount} },
            { "actual-support-voxel-count",std::vector<std::uint64_t>{statistics.actualSupportVoxelCount} } });
    return table->GetValid() ? table : nullptr;
}

void GapAnalysisService::SetWorkAvailable(std::function<void()> onWorkAvailable)
{
    m_impl->onWorkAvailable = std::move(onWorkAvailable);
    const auto queue=m_impl->GetReadQueue();
    const std::lock_guard<std::mutex> lock(queue->mutex);queue->onPending=m_impl->onWorkAvailable;
}
