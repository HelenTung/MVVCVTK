#include "../Render/Internal/IsoInputRetirement.h"
#include "../Render/Internal/VtkErrorEvent.h"
#include "../Render/Internal/VtkRuntimeOutputWindow.h"
#include "AppRuntime.h"
#include "Data/DataPayloads.h"
#include "Render/Internal/RenderEffectStateInternal.h"
#include "../Data/Support/RobustScalarRangeEstimator.h"
#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

RenderInternal::EffectState GetStrategyEffectState(
    const AbstractVisualStrategy* strategy)
{
    if (!strategy) return {};
    const auto* provider =
        dynamic_cast<const RenderInternal::EffectStateProvider*>(strategy);
    return provider ? provider->GetEffectStateInternal()
                    : RenderInternal::EffectState{};
}

// 同一 stagedRevision 至多实际绘制两趟；与 CropShaderController 的
// m_stageRenderCount >= 2 编译失败判定对齐，避免真实编译失败后无限探测。
constexpr unsigned kShaderProbeRenderLimit = 2;

// 后缓冲探针结果：isAvailable=false 表示窗口尚未就绪，未执行 Render，
// 调用方不得消耗探测次数。
struct ShaderProbeResult final {
    bool isAvailable = false;
    bool isRendered = false;
    bool isSucceeded = false;
};

// 在 SwapBuffers 关闭的后缓冲渲染一帧，使 Staged 效果收到 mapper 的
// UpdateShaderEvent。零透明度等值面的 actor 被隐藏，VTK 会跳过 mapper，
// 因此需要临时把材质不透明度提到 1.0；RAII 保证正常返回与异常路径都恢复
// SwapBuffers 与原始材质，opacity==0 不会泄漏到屏幕。
ShaderProbeResult RunShaderProbe(vtkRenderWindow* window,
    AbstractVisualStrategy* strategy, const RenderParams& savedParams,
    const bool needsVisibleProbe)
{
    ShaderProbeResult result;
    if (!window || !strategy) return result;
    auto* generic = vtkGenericOpenGLRenderWindow::SafeDownCast(window);
    if (window->CheckInRenderStatus()
        || (!window->GetDoubleBuffer() && !window->GetOffScreenRendering())
        || (generic && (!generic->GetReadyForRendering()
            || window->GetSize()[0] <= 0 || window->GetSize()[1] <= 0))) {
        return result;
    }
    result.isAvailable = true;
    struct ProbeGuard final {
        vtkRenderWindow* window = nullptr;
        AbstractVisualStrategy* strategy = nullptr;
        RenderParams savedParams;
        vtkSmartPointer<vtkCallbackCommand> callback;
        unsigned long endTag = 0;
        unsigned long errorTag = 0;
        int swapBuffers = 0;
        bool ended = false;
        bool failed = false;
        bool restoresVisualState = false;
        ~ProbeGuard()
        {
            if (window) window->SetSwapBuffers(swapBuffers);
            if (window && endTag) window->RemoveObserver(endTag);
            if (window && errorTag) window->RemoveObserver(errorTag);
            if (callback) callback->SetClientData(nullptr);
            if (restoresVisualState && strategy) {
                try {
                    (void)strategy->SetVisualState(savedParams, UpdateFlags::Material);
                }
                catch (...) {
                }
            }
        }
    } guard;
    guard.window = window;
    guard.strategy = strategy;
    guard.savedParams = savedParams;
    guard.swapBuffers = window->GetSwapBuffers();
    guard.callback = vtkSmartPointer<vtkCallbackCommand>::New();
    guard.callback->SetClientData(&guard);
    guard.callback->SetCallback([](vtkObject*, unsigned long event, void* data, void* message) {
        auto& value = *static_cast<ProbeGuard*>(data);
        if (event == vtkCommand::EndEvent) value.ended = true;
        if (event == vtkCommand::ErrorEvent) {
            value.failed = true;
            RenderInternal::ForwardVtkErrorEvent(message);
        }
    });
    guard.endTag = window->AddObserver(vtkCommand::EndEvent, guard.callback);
    guard.errorTag = window->AddObserver(vtkCommand::ErrorEvent, guard.callback);
    try {
        if (needsVisibleProbe) {
            // 先置位恢复意图：即使 SetVisualState 只写入一部分也必须还原。
            guard.restoresVisualState = true;
            auto probeParams = savedParams;
            probeParams.material.opacity = 1.0;
            if (!strategy->SetVisualState(probeParams, UpdateFlags::Material)) {
                return result;
            }
        }
        window->SwapBuffersOff();
        result.isRendered = true;
        window->Render();
        result.isSucceeded = guard.ended && !guard.failed;
    }
    catch (...) {
        result.isSucceeded = false;
    }
    if (guard.restoresVisualState) {
        try {
            if (strategy->SetVisualState(savedParams, UpdateFlags::Material)) {
                guard.restoresVisualState = false;
            }
            else {
                result.isSucceeded = false;
            }
        }
        catch (...) {
            result.isSucceeded = false;
        }
    }
    return result;
}

// 来源文件身份：同一 uri/数据集身份、同一内容（摘要或字节数）与同维度的重载
// 才视为同一来源；值域/spacing/origin 的变化不改变来源身份（同源重载按新值域
// 校验显式节点）。空 uri 与摘要/维度变化一律按换源处理。
bool GetSameSourceIdentity(
    const VtkRenderInputSnapshot& left,
    const VtkRenderInputSnapshot& right)
{
    if (!left || !right || !left->data || !right->data) return false;
    const auto* leftPayload = dynamic_cast<const ImageGrid3DPayload*>(
        left->data->payload.get());
    const auto* rightPayload = dynamic_cast<const ImageGrid3DPayload*>(
        right->data->payload.get());
    if (!leftPayload || !rightPayload) return false;
    const auto& leftMetadata = leftPayload->GetMetadata();
    const auto& rightMetadata = rightPayload->GetMetadata();
    if (leftMetadata.source.uri.empty()
        || leftMetadata.source.uri != rightMetadata.source.uri
        || leftMetadata.identity.datasetId != rightMetadata.identity.datasetId
        || leftMetadata.identity.inspectionId
            != rightMetadata.identity.inspectionId
        || leftMetadata.identity.objectId != rightMetadata.identity.objectId
        || leftMetadata.identity.batchId != rightMetadata.identity.batchId) {
        return false;
    }
    // 有摘要时摘要必须一致；无摘要时退回字节数比较（零值不参与）。
    if (leftMetadata.source.digest.has_value()
        != rightMetadata.source.digest.has_value()) {
        return false;
    }
    if (leftMetadata.source.digest) {
        if (*leftMetadata.source.digest != *rightMetadata.source.digest)
            return false;
    }
    else if (leftMetadata.source.byteSize != 0
        && rightMetadata.source.byteSize != 0
        && leftMetadata.source.byteSize != rightMetadata.source.byteSize) {
        return false;
    }
    // 维度变化表示重新导入/替换，按换源处理。
    return leftPayload->GetGeometry().dimensions
        == rightPayload->GetGeometry().dimensions;
}

// 传递函数节点逐项比较，用于判断加载期间用户是否又改过节点。
bool GetTransferEqual(
    const VolumeTransferFunction& left,
    const VolumeTransferFunction& right)
{
    if (left.colorNodes.size() != right.colorNodes.size()
        || left.opacityNodes.size() != right.opacityNodes.size()) {
        return false;
    }
    const auto isSame = [](const double a, const double b) {
        return std::abs(a - b) <= 1e-9;
    };
    for (std::size_t index = 0; index < left.colorNodes.size(); ++index) {
        const auto& a = left.colorNodes[index];
        const auto& b = right.colorNodes[index];
        if (!isSame(a.scalar, b.scalar) || !isSame(a.r, b.r)
            || !isSame(a.g, b.g) || !isSame(a.b, b.b)) {
            return false;
        }
    }
    for (std::size_t index = 0; index < left.opacityNodes.size(); ++index) {
        if (!isSame(left.opacityNodes[index].scalar,
                right.opacityNodes[index].scalar)
            || !isSame(left.opacityNodes[index].opacity,
                right.opacityNodes[index].opacity)) {
            return false;
        }
    }
    return true;
}
// 浮点元素的逐位相等（按 IEEE 位模式比较，不做容差）。用于判断“仍是提交时写入的
// 默认传递函数”，来源（自动/显式）另行校验；数值近似相等不能替代来源判断。
bool GetTransferBitsEqual(
    const VolumeTransferFunction& left,
    const VolumeTransferFunction& right)
{
    if (left.colorNodes.size() != right.colorNodes.size()
        || left.opacityNodes.size() != right.opacityNodes.size()) {
        return false;
    }
    const auto isSame = [](const double a, const double b) {
        return std::memcmp(&a, &b, sizeof(double)) == 0;
    };
    for (std::size_t index = 0; index < left.colorNodes.size(); ++index) {
        const auto& a = left.colorNodes[index];
        const auto& b = right.colorNodes[index];
        if (!isSame(a.scalar, b.scalar) || !isSame(a.r, b.r)
            || !isSame(a.g, b.g) || !isSame(a.b, b.b)) {
            return false;
        }
    }
    for (std::size_t index = 0; index < left.opacityNodes.size(); ++index) {
        if (!isSame(left.opacityNodes[index].scalar,
                right.opacityNodes[index].scalar)
            || !isSame(left.opacityNodes[index].opacity,
                right.opacityNodes[index].opacity)) {
            return false;
        }
    }
    return true;
}
// 梯度不透明度节点逐项比较，用于同口径判断换源与加载期编辑。
bool GetGradientEqual(
    const std::vector<GradientOpacityNode>& left,
    const std::vector<GradientOpacityNode>& right)
{
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (std::abs(left[index].gradient - right[index].gradient) > 1e-9
            || std::abs(left[index].opacity - right[index].opacity) > 1e-9) {
            return false;
        }
    }
    return true;
}
} // namespace

namespace {
// 默认灰度映射：背景峰落到视口背景亮度，材料峰落到 80% 亮度，
// 材料以上的高值留出余量，避免纯黑框和材料饱和截断。
constexpr double kMaterialDisplayFraction = 0.80;

std::optional<WindowLevelParams> MakePeakWindowLevel(
    const double background,
    const double material,
    const double backgroundFraction)
{
    const double span = material - background;
    const double lowFraction =
        std::clamp(backgroundFraction, 0.02, 0.30);
    if (!std::isfinite(span) || span <= 0.0
        || lowFraction >= kMaterialDisplayFraction) {
        return std::nullopt;
    }
    const double width =
        span / (kMaterialDisplayFraction - lowFraction);
    const double center = background + width * (0.5 - lowFraction);
    if (!std::isfinite(width) || !std::isfinite(center)) {
        return std::nullopt;
    }
    return WindowLevelParams{width, center};
}
}

AppRuntime::AppRuntime(AppServiceArgs args)
    : m_dataManager(std::move(args.dataManager))
    , m_histogram(args.histogram
        ? std::move(args.histogram)
        : std::make_shared<HistogramConverter>())
    , m_strategyCreate(std::move(args.strategyCreate))
    , m_sharedState(std::move(args.interactionState))
    , m_stateEventSource(std::move(args.eventSource))
    , m_observerGate(std::make_shared<ObserverGate>(this))
    , m_viewState(std::make_shared<ViewPresentationState>(m_observerGate))
    , m_setLoadCommit(std::move(args.setLoadCommit))
    , m_setLoadCancelled(std::move(args.setLoadCancelled))
    , m_onWorkAvailable(std::move(args.onWorkAvailable))
{
    RenderInternal::InstallVtkStderrForWin32Default();
    m_taskExecutor = args.taskExecutor
        ? std::move(args.taskExecutor)
        : CreateAppTaskExecutor(std::move(args.workerStart), m_onWorkAvailable);
    m_renderServices = std::move(args.renderServices);
    if (!m_renderServices) {
        const std::weak_ptr<AppTaskExecutor> weakExecutor =
            m_taskExecutor;
        m_renderServices = std::make_shared<RenderStrategyServices>();
        m_renderServices->resources =
            std::make_shared<RenderResourceCoordinator>(
                [weakExecutor](RenderLaneWork work) {
                    return SendRenderTask(
                        weakExecutor.lock(), std::move(work));
                }, m_dataManager);
        m_ownsRenderResources = true;
    }
    if (!m_strategyCreate) {
        const auto renderServices = m_renderServices;
        m_strategyCreate = [renderServices](const VizMode mode) {
            return CreateRenderStrategy(mode, renderServices);
        };
    }
    m_dataLoadTaskService = std::make_shared<AppDataLoadTaskService>(m_dataManager);
    m_dataExportTaskService = std::make_shared<AppDataExportTaskService>(
        m_dataManager, m_sharedState, m_viewState);
}

AppRuntime::~AppRuntime()
{
    if (m_observerGate) {
        (void)m_observerGate->StopOwner();
    }
    (void)SetTaskStopping();
    (void)StopTasks(
        std::chrono::steady_clock::time_point::max());
    std::list<ActiveTask> activeTasks;
    {
        std::lock_guard<std::mutex> lock(m_activeTaskMutex);
        activeTasks.splice(activeTasks.end(), m_activeTasks);
    }
    for (auto& task : activeTasks) {
        if (task.result.valid()) {
            try { (void)task.result.get(); }
            catch (...) {}
        }
    }

    const auto ownedLoadKind = static_cast<LoadEventKind>(
        m_ownedLoadKind.exchange(static_cast<int>(LoadEventKind::None)));
    if (m_sharedState && ownedLoadKind != LoadEventKind::None) {
        // Reload worker 可能已发布 pending、但 Timer 尚未提交；先销毁 payload，再发布失败终态，
        // 防止共享 DataManager 在下一事务中提交旧批次。
        if (m_dataManager) m_dataManager->ClearLoadStage();
        if (ownedLoadKind == LoadEventKind::Reload) {
            if (m_sharedState->GetReloadLoadState() == LoadState::Loading) {
                m_sharedState->SetReloadLoadFailed();
            }
        }
        else if (ownedLoadKind == LoadEventKind::File
            && m_sharedState->GetFileLoadState() == LoadState::Loading) {
            m_sharedState->SetFileLoadFailed();
        }
        // Service 销毁后不会再消费 callback，但不能让它已接纳的全局事务永久占用 admission。
        m_sharedState->ResetLoad(ownedLoadKind);
    }
}

bool AppRuntime::SetDataTaskStopping()
{
    m_isAccepting = false;
    m_autoDisplayDefaults.reset();
    ResetRobustRangeDefaults();
    ClearDefaultTransferPlans();
    if (m_pendingLoadCommit) {
        PendingLoadCommit pending = std::move(*m_pendingLoadCommit);
        m_pendingLoadCommit.reset();
        if (m_setLoadCancelled) {
            (void)m_setLoadCancelled(
                pending.transactionRevision,
                LoadCommitFailure::Stopping);
        }
        if (m_dataManager) (void)m_dataManager->ClearLoadStage();
        SetCompletion(false, std::move(pending.callback));
    }
    if (m_taskExecutor && !m_taskExecutor->StartDataStop()) return false;
    // 只领取已经完成的加载 worker；仍在写 pending 的任务继续保留 admission。
    // 先收尾加载，Host 才能归还输入镜像并进入后续 Feature/完整任务清理。
    std::list<ActiveTask> stoppedLoads;
    bool hasPendingLoad = false;
    {
        const std::lock_guard<std::mutex> lock(m_activeTaskMutex);
        for (auto entry = m_activeTasks.begin(); entry != m_activeTasks.end();) {
            if (entry->loadKind == LoadEventKind::None) { ++entry; continue; }
            if (!entry->result.valid() || entry->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                hasPendingLoad = true;
                ++entry;
                continue;
            }
            const auto ready = entry++;
            stoppedLoads.splice(stoppedLoads.end(), m_activeTasks, ready);
        }
    }
    for (auto& task : stoppedLoads) {
        try { (void)task.result.get(); } catch (...) {}
        SetCompletion(false, std::move(task.callback));
    }
    if (!hasPendingLoad) ClearStoppedOwnedLoad();
    // 自动输入刷新不属于外部发布事务；关闭接纳后取消候选，避免 Stop 等待
    // 已经不会再进入 BuildPipeline 的 stage，同时保留既有可绘制输入。
    if (m_dataStage && m_dataStage->isRefresh) {
        const auto revision = m_dataStage->transactionRevision;
        if (m_dataStage->isCommitted) SetDataStageComplete(revision);
        else if (!ClearDataStage(revision)) return false;
    }
    return true;
}

bool AppRuntime::SetTaskStopping()
{
    const bool areDataTasksSet=SetDataTaskStopping();
    const bool areRenderTasksSet = !m_ownsRenderResources
        || !m_renderServices
        || !m_renderServices->resources
        || m_renderServices->resources->StartStop();
    const bool areAppTasksSet =
        !m_taskExecutor || m_taskExecutor->StartStop();
    return areDataTasksSet && areRenderTasksSet && areAppTasksSet;
}

bool AppRuntime::StopTasks(
    const std::chrono::steady_clock::time_point deadline)
{
    (void)SetTaskStopping();
    const bool areAppTasksStopped =
        !m_taskExecutor || m_taskExecutor->Stop(deadline);
    const bool areRenderTasksStopped = !m_ownsRenderResources
        || !m_renderServices
        || !m_renderServices->resources
        || m_renderServices->resources->Stop(deadline);
    if (!areAppTasksStopped || !areRenderTasksStopped) {
        return false;
    }

    // executor 已停止并 join，之后不会再有 worker 写入 pending 或 future。
    // Stop 不经过普通 frame/render barrier；所有尚未派发的已接纳请求必须在
    // runtime 释放前降级为取消终态，不能把未呈现的成功结果泄漏给调用方。
    std::list<ActiveTask> activeTasks;
    {
        const std::lock_guard<std::mutex> lock(m_activeTaskMutex);
        activeTasks.splice(activeTasks.end(), m_activeTasks);
    }
    std::deque<Completion> completions;
    {
        const std::lock_guard<std::mutex> lock(m_completionMutex);
        completions.swap(m_completions);
    }
    auto ownedCallback = std::move(m_ownedCallback);

    for (auto& task : activeTasks) {
        if (task.result.valid()) {
            try { (void)task.result.get(); }
            catch (...) {}
        }
    }

    ClearStoppedOwnedLoad();
    {
        const std::lock_guard<std::mutex> lock(m_loadNoticeMutex);
        m_loadNotices.clear();
    }

    const auto sendCancelled = [](std::function<void(bool)> callback) noexcept {
        if (!callback) return;
        try { callback(false); }
        catch (...) {}
    };
    for (auto& task : activeTasks) {
        sendCancelled(std::move(task.callback));
    }
    for (auto& completion : completions) {
        sendCancelled(std::move(completion.callback));
    }
    sendCancelled(std::move(ownedCallback));
    return true;
}

bool AppRuntime::GetDirty() const
{
    return m_isDirty;
}

void AppRuntime::SetDirty()
{
    // 先发布 dirty，再通知宿主；这里只排队，不执行更新或绘制。
    m_isDirty.store(true);
    try { if (m_onWorkAvailable) m_onWorkAvailable(); }
    catch (...) {}
}

bool AppRuntime::ResetDirty()
{
    // Timer 在本帧同步完成后领取一次请求；领取之后的新请求留给下一帧。
    return m_isDirty.exchange(false);
}

void AppRuntime::SetRenderComplete(
    const std::uint64_t durationUs) noexcept
{
    if (m_currentStrategy) {
        m_currentStrategy->SetFirstRenderDuration(durationUs);
    }
}

bool AppRuntime::SetInteractionPhase()
{
    if (!GetIsOwnerThread()) return false;
    if (!m_currentStrategy) return true;
    const double oldDesiredRate = m_renderWindow
        ? m_renderWindow->GetDesiredUpdateRate() : 0.0;
    const bool isInteracting = m_sharedState
        && m_sharedState->GetIsInteracting();
    if (m_renderWindow && !m_renderServices->isHostDriven) {
        m_renderWindow->SetDesiredUpdateRate(
            GetRenderRate(isInteracting));
    }
    const auto params = GetRenderParams(UpdateFlags::RenderRate);
    if (!m_currentStrategy->SetVisualState(
            params, UpdateFlags::RenderRate)) {
        if (m_renderWindow && !m_renderServices->isHostDriven) {
            m_renderWindow->SetDesiredUpdateRate(oldDesiredRate);
        }
        return false;
    }
    SetDirty();
    return true;
}

void AppRuntime::SetPendingFlags(UpdateFlags flags)
{
    int old = m_pendingFlags.load();
    // compare_exchange_weak 在竞争下允许伪失败，但循环体很小，适合这里做位图 OR 合并。
    // 这样多个线程/回调同时上报更新时，只会不断把新位并进同一个原子整数，不会丢标志。
    while (!m_pendingFlags.compare_exchange_weak(
        old, old | static_cast<int>(flags))) {
    }
}

void AppRuntime::SetSyncNeeded()
{
    // 这里只声明“下一帧需要把状态推给 Strategy”，不直接同步，保持所有渲染改动都经由 Timer 主循环收口。
    m_hasSyncNeed = true;
    SetDirty();
}

AppRuntime::CameraState AppRuntime::GetCameraState() const
{
    CameraState state;
    if (!m_renderer || !m_renderer->GetActiveCamera()) {
        return state;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    const double* position = camera->GetPosition();
    const double* focalPoint = camera->GetFocalPoint();
    const double* viewUp = camera->GetViewUp();
    const double* clippingRange = camera->GetClippingRange();
    if (!position || !focalPoint || !viewUp || !clippingRange) {
        return state;
    }

    std::copy_n(position, state.position.size(), state.position.begin());
    std::copy_n(focalPoint, state.focalPoint.size(), state.focalPoint.begin());
    std::copy_n(viewUp, state.viewUp.size(), state.viewUp.begin());
    std::copy_n(
        clippingRange,
        state.clippingRange.size(),
        state.clippingRange.begin());
    state.parallelScale = camera->GetParallelScale();
    state.viewAngle = camera->GetViewAngle();
    state.isParallelProjection = camera->GetParallelProjection() != 0;
    state.isValid = true;
    return state;
}

bool AppRuntime::SetCameraState(const CameraState& state)
{
    if (!state.isValid || !m_renderer
        || !m_renderer->GetActiveCamera()) {
        return false;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    camera->SetPosition(
        state.position[0], state.position[1], state.position[2]);
    camera->SetFocalPoint(
        state.focalPoint[0], state.focalPoint[1], state.focalPoint[2]);
    camera->SetViewUp(
        state.viewUp[0], state.viewUp[1], state.viewUp[2]);
    camera->SetClippingRange(
        state.clippingRange[0], state.clippingRange[1]);
    camera->SetParallelScale(state.parallelScale);
    camera->SetViewAngle(state.viewAngle);
    camera->SetParallelProjection(
        state.isParallelProjection ? 1 : 0);
    return true;
}

bool AppRuntime::SetModeCamera(
    const VizMode mode,
    const VtkRenderInputSnapshot& snapshot)
{
    if (!m_renderer || !m_renderer->GetActiveCamera()) {
        return false;
    }

    vtkCamera* camera = m_renderer->GetActiveCamera();
    switch (mode) {
    case VizMode::Volume:
    case VizMode::IsoSurface:
    case VizMode::CompositeVolume:
    case VizMode::CompositeIsoSurface:
    {
        camera->ParallelProjectionOff();
        // 用体数据范围而不是可见 actor 范围适配：等值面为空（阈值过高）时
        // ResetCamera() 会得到退化相机，后续改 ISO 也不会自动恢复。
        if (snapshot && (snapshot->image || snapshot->mesh)) {
            double bounds[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
            if (snapshot->image) snapshot->image->GetBounds(bounds);
            else snapshot->mesh->GetBounds(bounds);
            m_renderer->ResetCamera(bounds);
            // 默认沿世界 AABB 最短轴观察，使投影面最大；最短轴并列时按 Z、Y、X
            // 顺序取第一个（不引入 PCA/数据本征轴语义）。ResetCamera(bounds) 会
            // 保留上一次的 view plane normal（从切片返回或先看过其它轴时不一定
            // 回到 Z），所以无论选中哪条轴都显式设置位置与 up。
            const std::array<double, 3> extents{
                bounds[1] - bounds[0], bounds[3] - bounds[2], bounds[5] - bounds[4] };
            const double shortest = *std::min_element(extents.begin(), extents.end());
            const auto isShortest = [&](const int axis) {
                return extents[axis] <= shortest * (1.0 + 1e-9) + 1e-12;
            };
            const int viewAxis = isShortest(2) ? 2 : (isShortest(1) ? 1 : 0);
            {
                // 保持 ResetCamera 的焦点与距离，只改位置与 up。up 取其余两轴
                // 中较长者；Z 视野沿用原本的 Y 向上，避免改变 600/1000³ 观感。
                double focalPoint[3]{};
                camera->GetFocalPoint(focalPoint);
                const double distance = camera->GetDistance();
                double position[3]{ focalPoint[0], focalPoint[1], focalPoint[2] };
                position[viewAxis] += distance;
                double viewUp[3]{ 0.0, 0.0, 0.0 };
                if (viewAxis == 2) {
                    viewUp[1] = 1.0;
                }
                else {
                    const int otherA = viewAxis == 0 ? 1 : 0;
                    const int otherB = viewAxis == 2 ? 1 : 2;
                    viewUp[extents[otherA] >= extents[otherB] ? otherA : otherB] = 1.0;
                }
                camera->SetPosition(position);
                camera->SetViewUp(viewUp);
            }
            // 裁剪范围也按同一世界 bounds 计算：此刻可能只挂着很小的初始
            // 等值面碎片，按可见 prop 计算会把范围锁死在碎片深度，完整产品
            // 提交后瓶子等主体会被裁掉（bottle 默认视角只剩一个圆盘）。
            // 放在相机方向设置之后，按新视线计算深度。
            m_renderer->ResetCameraClippingRange(bounds);
        }
        else {
            m_renderer->ResetCamera();
            m_renderer->ResetCameraClippingRange();
        }
        return true;
    }
    case VizMode::SliceTop_down:
    case VizMode::SliceFront_back:
    case VizMode::SliceLeft_right:
        break;
    default:
        return false;
    }

    camera->ParallelProjectionOn();
    if (!snapshot || (!snapshot->image&&!snapshot->mesh)) {
        return false;
    }

    double imageCenter[3] = { 0.0, 0.0, 0.0 };
    double bounds[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    if(snapshot->image){
        snapshot->image->GetCenter(imageCenter);
        snapshot->image->GetBounds(bounds);
    }else{
        snapshot->mesh->GetCenter(imageCenter);
        snapshot->mesh->GetBounds(bounds);
    }
    // 平行投影距离只影响裁剪：把相机放到体外，避免细长体沿切片轴贴得太近。
    const double halfX = (bounds[1] - bounds[0]) * 0.5;
    const double halfY = (bounds[3] - bounds[2]) * 0.5;
    const double halfZ = (bounds[5] - bounds[4]) * 0.5;
    const double radius = std::sqrt(halfX * halfX + halfY * halfY + halfZ * halfZ);
    const double distance = (std::max)(radius * 3.0, 1e-6);
    camera->SetFocalPoint(imageCenter);
    if (mode == VizMode::SliceTop_down) {
        camera->SetPosition(
            imageCenter[0], imageCenter[1], imageCenter[2] + distance);
        camera->SetViewUp(0.0, 1.0, 0.0);
    }
    else if (mode == VizMode::SliceFront_back) {
        camera->SetPosition(
            imageCenter[0], imageCenter[1] + distance, imageCenter[2]);
        camera->SetViewUp(0.0, 0.0, 1.0);
    }
    else {
        camera->SetPosition(
            imageCenter[0] + distance, imageCenter[1], imageCenter[2]);
        camera->SetViewUp(0.0, 0.0, 1.0);
    }
    // 切片适配要按切片平面范围而不是三维包围球：细长体用包围球会把切片缩得很小。
    double halfWidth = halfX, halfHeight = halfY;
    if (mode == VizMode::SliceFront_back) {
        halfWidth = halfX;
        halfHeight = halfZ;
    }
    else if (mode == VizMode::SliceLeft_right) {
        halfWidth = halfY;
        halfHeight = halfZ;
    }
    const int* viewport = m_renderer->GetSize();
    const double aspect = viewport && viewport[1] > 0
        ? static_cast<double>(viewport[0]) / static_cast<double>(viewport[1])
        : 1.0;
    constexpr double fitMargin = 1.02;
    const double scale = (std::max)(halfHeight,
        aspect > 0.0 ? halfWidth / aspect : halfWidth) * fitMargin;
    if (std::isfinite(scale) && scale > 0.0) {
        camera->SetParallelScale(scale);
    }
    else {
        m_renderer->ResetCamera();
    }
    m_renderer->ResetCameraClippingRange();
    return true;
}

bool AppRuntime::SetCameraCenter(
    const std::array<double, 16>& modelToWorld,
    const VtkRenderInputSnapshot& snapshot)
{
    if (!m_renderer || !m_renderer->GetActiveCamera()
        || !snapshot || (!snapshot->image&&!snapshot->mesh)) {
        return false;
    }

    double modelCenter[3] = { 0.0, 0.0, 0.0 };
    if(snapshot->image)snapshot->image->GetCenter(modelCenter);else snapshot->mesh->GetCenter(modelCenter);
    const double sourceCenter[4] = {
        modelCenter[0], modelCenter[1], modelCenter[2], 1.0
    };
    double targetCenter[4] = { 0.0, 0.0, 0.0, 1.0 };
    auto modelToWorldMatrix = vtkSmartPointer<vtkMatrix4x4>::New();
    modelToWorldMatrix->DeepCopy(modelToWorld.data());
    modelToWorldMatrix->MultiplyPoint(sourceCenter, targetCenter);

    const double invW = std::abs(targetCenter[3]) > 1e-12
        ? 1.0 / targetCenter[3]
        : 1.0;
    const double worldCenter[3] = {
        targetCenter[0] * invW,
        targetCenter[1] * invW,
        targetCenter[2] * invW
    };

    vtkCamera* camera = m_renderer->GetActiveCamera();
    const double* oldFocalPoint = camera->GetFocalPoint();
    const double* oldPosition = camera->GetPosition();
    if (!oldFocalPoint || !oldPosition) {
        return false;
    }
    const double offset[3] = {
        oldPosition[0] - oldFocalPoint[0],
        oldPosition[1] - oldFocalPoint[1],
        oldPosition[2] - oldFocalPoint[2]
    };
    camera->SetFocalPoint(worldCenter);
    camera->SetPosition(
        worldCenter[0] + offset[0],
        worldCenter[1] + offset[1],
        worldCenter[2] + offset[2]);
    m_renderer->ResetCameraClippingRange();
    return true;
}

void AppRuntime::SetCurrentStrategy(
    std::shared_ptr<AbstractVisualStrategy> newStrategy,
    const VizMode mode,
    const bool isRendererAttached)
{
    if (m_currentStrategy == newStrategy) {
        if (!m_currentStrategy) {
            m_currentMode.reset();
            return;
        }
        bool isCameraSet = true;
        if (m_renderer
            && m_renderer->GetActiveCamera()) {
            const bool isSlice = mode == VizMode::SliceTop_down
                || mode == VizMode::SliceFront_back
                || mode == VizMode::SliceLeft_right;
            if (isSlice) {
                isCameraSet = SetModeCamera(mode, m_renderSnapshot);
            }
            else {
                m_renderer->GetActiveCamera()->ParallelProjectionOff();
            }
            SetDirty();
        }
        if (isCameraSet) {
            m_currentMode = mode;
        }
        return;
    }

    auto effect = m_renderEffect.lock();
    if (m_currentStrategy && m_renderer) {
        m_currentStrategy->DetachRenderer(m_renderer);
    }
    if (m_currentStrategy && effect) {
        (void)m_currentStrategy->DetachRenderEffect(effect.get());
    }

    m_currentStrategy = std::move(newStrategy);
    m_renderNeededProductRevision = 0;

    if (m_currentStrategy) {
        (void)m_currentStrategy->SetRenderInputStamp(
            GetRenderInputStamp());
        const auto nextEffect=m_dataStage&&m_dataStage->nextStrategy==m_currentStrategy?m_dataStage->nextEffect:effect;
        if (nextEffect) {
            const auto state = GetStrategyEffectState(m_currentStrategy.get());
            const bool hasBinding =
                state.failureReason != RenderEffectFailure::Unsupported;
            if (hasBinding) {
                (void)m_currentStrategy->SetRenderEffectUse(
                    RenderBindingUse::Current);
            }
            else {
                (void)m_currentStrategy->AttachRenderEffect(
                    nextEffect, RenderBindingUse::Current);
            }
        }
        if (m_renderer && !isRendererAttached) {
            m_currentStrategy->AttachRenderer(m_renderer);
        }
        if (m_renderer
            && !SetModeCamera(mode, m_renderSnapshot)) {
            throw std::runtime_error(
                "Committed mode camera initialization failed.");
        }
        m_currentMode = mode;
    }
    else {
        m_currentMode.reset();
    }
    SetDirty();
}

bool AppRuntime::AttachOverlay(
    std::shared_ptr<FeatureOverlay> overlay)
{
    if (!overlay) return false;

    const auto sameOverlay = std::find_if(
        m_overlays.begin(), m_overlays.end(),
        [overlay](const std::shared_ptr<FeatureOverlay>& current) {
            return current.get() == overlay.get();
        });
    if (sameOverlay != m_overlays.end()) {
        return false;
    }

    bool isStored = false;
    try {
        m_overlays.push_back(overlay);
        isStored = true;
        if (m_renderer) {
            overlay->AttachRenderer(m_renderer);
        }
    }
    catch (...) {
        if (m_renderer) {
            try { overlay->DetachRenderer(m_renderer); }
            catch (...) {}
        }
        if (isStored) m_overlays.pop_back();
        return false;
    }

    m_pendingFlags.fetch_or(static_cast<int>(UpdateFlags::All));
    m_hasSyncNeed = true;
    SetDirty();
    return true;
}

void AppRuntime::RemoveOverlay(
    std::shared_ptr<FeatureOverlay> overlay) noexcept
{
    if (!overlay) return;

    const auto it = std::find_if(
        m_overlays.begin(), m_overlays.end(),
        [overlay](const std::shared_ptr<FeatureOverlay>& current) {
            return current.get() == overlay.get();
        });
    if (it == m_overlays.end()) {
        return;
    }

    if (m_renderer) {
        // renderer 是外部策略边界；即使自定义策略清理抛出，service 也必须移除自身登记，
        // 让上层 Start/Clear 事务不会暴露异常或永久保留强 owner。
        try {
            overlay->DetachRenderer(m_renderer);
        }
        catch (...) {
        }
    }
    m_overlays.erase(it);
    SetDirty();
}

void AppRuntime::ClearOverlays() noexcept
{
    if (m_renderer) {
        for (auto& overlay : m_overlays) {
            try { overlay->DetachRenderer(m_renderer); }
            catch (...) {}
        }
    }
    m_overlays.clear();
    SetDirty();
}

RenderInputStamp AppRuntime::GetRenderInputStamp() const
{
    RenderInputStamp stamp;
    if (m_renderSnapshot && m_renderSnapshot->data) {
        stamp.dataRevision = m_renderSnapshot->data->self;
    }
    return stamp;
}

bool AppRuntime::GetPointVisible(const std::array<double,3>& world) const
{
    if(!GetIsOwnerThread()||!m_renderSnapshot||!m_renderSnapshot->data||!m_currentStrategy
        ||!std::all_of(world.begin(),world.end(),[](double value){return std::isfinite(value);}))return false;
    if(m_dataManager&&!m_dataManager->GetData(m_dataManager->GetDataGraph(),m_renderSnapshot->data->self))return false;
    auto inverse=vtkSmartPointer<vtkMatrix4x4>::New();inverse->DeepCopy(m_renderModelMatrix.data());
    const double determinant=inverse->Determinant();if(!std::isfinite(determinant)||determinant==0)return false;
    inverse->Invert();std::array<double,3> point{};
    InteractionComputeService::GetModelPositionFromWorld(inverse,world.data(),point.data());
    if(!std::all_of(point.begin(),point.end(),[](double value){return std::isfinite(value);}))return false;
    if(const auto* image=dynamic_cast<const ImageGrid3DPayload*>(m_renderSnapshot->data->payload.get())) {
        const auto& geometry=image->GetGeometry();double linear[9],inverted[9];
        for(int row=0;row<3;++row)for(int column=0;column<3;++column)linear[row*3+column]=geometry.direction[row*3+column]*geometry.spacing[column];
        const double det=vtkMatrix3x3::Determinant(linear);if(!std::isfinite(det)||det==0)return false;
        vtkMatrix3x3::Invert(linear,inverted);std::array<std::size_t,3> index{};
        for(int row=0;row<3;++row) {
            double value=0;for(int column=0;column<3;++column)value+=inverted[row*3+column]*(point[column]-geometry.origin[column]);
            if(!std::isfinite(value)||value<double(geometry.extent[row*2])-0.5||value>double(geometry.extent[row*2+1])+0.5)return false;
            const double nearest=std::clamp(std::floor(value+0.5),double(geometry.extent[row*2]),double(geometry.extent[row*2+1]));
            index[row]=static_cast<std::size_t>(nearest-geometry.extent[row*2]);
        }
        if(const auto& mask=image->GetValidityMask()) {
            const auto offset=(index[2]*geometry.dimensions[1]+index[1])*geometry.dimensions[0]+index[0];
            if(offset>=mask->size()||(*mask)[offset]==0)return false;
        }
    }
    const auto effect=m_renderEffect.lock();
    const auto* visibility = dynamic_cast<const RenderInternal::PickVisibility*>(effect.get());
    return !visibility || visibility->GetPointVisible(GetRenderInputStamp(), point);
}

bool AppRuntime::AttachRenderEffect(
    std::shared_ptr<RenderEffect> effect)
{
    if (!GetIsOwnerThread() || m_dataStage || !effect || !m_renderEffect.expired()) {
        return false;
    }
    m_renderEffect = effect;
    if (!m_currentStrategy) {
        return true;
    }
    if (!m_currentStrategy->SetRenderInputStamp(GetRenderInputStamp())
        || !m_currentStrategy->AttachRenderEffect(
            std::move(effect), RenderBindingUse::Current)) {
        m_renderEffect.reset();
        return false;
    }
    SetDirty();
    return true;
}

bool AppRuntime::DetachRenderEffect(const RenderEffect* effect)
{
    auto currentEffect = m_renderEffect.lock();
    if (!GetIsOwnerThread() || m_dataStage || !effect || currentEffect.get() != effect) {
        return false;
    }
    if (m_currentStrategy
        && !m_currentStrategy->DetachRenderEffect(effect)) {
        return false;
    }
    m_renderEffect.reset();
    SetDirty();
    return true;
}

void AppRuntime::ClearStrategies()
{
    // 当前 Strategy 从 renderer/effect 摘除后直接释放；每次重建使用全新候选，
    // 不再缓存带可变 VTK 状态的对象。
    if (m_currentStrategy && m_renderer) {
        m_currentStrategy->DetachRenderer(m_renderer);
    }
    if (m_currentStrategy) {
        if (auto effect = m_renderEffect.lock()) {
            (void)m_currentStrategy->DetachRenderEffect(effect.get());
        }
    }
    // During session Stop, a parked window may still own the detached ISO
    // actor. Return the mapper's input before retiring the source scope.
    if (m_currentStrategy && !m_isAccepting.load())
        RenderInternal::RetireIsoMapperInput(*m_currentStrategy);
    m_currentStrategy.reset();
    m_renderNeededProductRevision = 0;
    m_currentMode.reset();

    ClearOverlays();
}

bool AppRuntime::SetRenderContext(
    vtkSmartPointer<vtkRenderWindow> win,
    vtkSmartPointer<vtkRenderer> ren)
{
    // 首次绑定确定 VTK 归属线程；后续只能由同一线程更新绑定，
    // 防止外部线程通过重新注入 RenderContext 绕过提交门。
    {
        const std::lock_guard<std::mutex> lock(m_ownerMutex);
        const auto currentThread = std::this_thread::get_id();
        if (m_hasOwnerThread && m_ownerThread != currentThread) {
            return false;
        }
    }
    if (!SetRenderBinding(std::move(win), std::move(ren))) {
        return false;
    }
    {
        const std::lock_guard<std::mutex> lock(m_ownerMutex);
        m_ownerThread = std::this_thread::get_id();
        m_hasOwnerThread = true;
    }
    SetRendererBg();
    if (!m_stateEventSource) return true;

    SetStateObserver();
    return true;
}

bool AppRuntime::SetRenderBinding(
    vtkSmartPointer<vtkRenderWindow> win,
    vtkSmartPointer<vtkRenderer> ren)
{
    auto oldRenderer = m_renderer;
    auto oldWindow = m_renderWindow;
    const bool isBindingChanged =
        oldRenderer.GetPointer() != ren.GetPointer()
        || oldWindow.GetPointer() != win.GetPointer();
    if (!isBindingChanged) {
        return true;
    }
    // SetRenderContext 不是解绑 API；无效目标不得先卸载已提交的旧 binding。
    if (!win || !ren) {
        return false;
    }

    const CameraState oldCamera = GetCameraState();
    try {
        if (oldRenderer) {
            if (m_currentStrategy) {
                m_currentStrategy->DetachRenderer(oldRenderer);
            }
            for (auto& overlay : m_overlays) {
                if (overlay) overlay->DetachRenderer(oldRenderer);
            }
        }

        m_renderWindow = std::move(win);
        m_renderer = std::move(ren);
        if (m_currentStrategy) {
            m_currentStrategy->AttachRenderer(m_renderer);
        }
        for (auto& overlay : m_overlays) {
            if (overlay) overlay->AttachRenderer(m_renderer);
        }

        if (oldCamera.isValid) {
            if (!SetCameraState(oldCamera)) {
                throw std::runtime_error(
                    "Renderer rebind camera restore failed.");
            }
            if (m_currentMode && m_renderer->GetActiveCamera()) {
                const bool isSlice = *m_currentMode == VizMode::SliceTop_down
                    || *m_currentMode == VizMode::SliceFront_back
                    || *m_currentMode == VizMode::SliceLeft_right;
                m_renderer->GetActiveCamera()->SetParallelProjection(
                    isSlice ? 1 : 0);
                m_renderer->ResetCameraClippingRange();
            }
        }
        else if (m_currentMode) {
            if (!SetModeCamera(*m_currentMode, m_renderSnapshot)) {
                throw std::runtime_error(
                    "Renderer rebind mode camera initialization failed.");
            }
        }
        SetDirty();
        return true;
    }
    catch (...) {
        // 重绑是单视图事务；任一步失败都尽力卸载新目标并恢复旧 binding/camera。
    }

    try {
        if (m_renderer && m_renderer != oldRenderer) {
            if (m_currentStrategy) {
                m_currentStrategy->DetachRenderer(m_renderer);
            }
            for (auto& overlay : m_overlays) {
                if (overlay) overlay->DetachRenderer(m_renderer);
            }
        }
    }
    catch (...) {
    }

    m_renderWindow = std::move(oldWindow);
    m_renderer = std::move(oldRenderer);
    try {
        if (m_renderer) {
            if (m_currentStrategy) {
                m_currentStrategy->AttachRenderer(m_renderer);
            }
            for (auto& overlay : m_overlays) {
                if (overlay) overlay->AttachRenderer(m_renderer);
            }
            (void)SetCameraState(oldCamera);
        }
    }
    catch (...) {
    }
    return false;
}

void AppRuntime::SetRendererBg()
{
    if (!m_renderer || !m_viewState) {
        return;
    }

    const auto bg = m_viewState->GetBackground();
    m_renderer->SetBackground(bg.r, bg.g, bg.b);
}

void AppRuntime::SetStateObserver()
{
    const std::weak_ptr<ObserverGate> weakGate = m_observerGate;
    m_stateEventSource->SetObserver(m_observerGate,
        [weakGate](UpdateFlags flags)
        {
            const auto gate = weakGate.lock();
            if (gate) {
                gate->SendFlags(flags);
            }
        }
    );
}

void AppRuntime::ObserverGate::SendFlags(const UpdateFlags flags)
{
    AppRuntime* owner = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_owner) {
            return;
        }
        owner = m_owner;
        ++m_callCount;
    }

    try {
        const UpdateFlags loadFlags =
            UpdateFlags::DataReady | UpdateFlags::LoadFailed;
        if ((flags & loadFlags) != UpdateFlags::None) {
            LoadEventKind loadEventKind = LoadEventKind::None;
            if ((flags & UpdateFlags::FileLoad) != UpdateFlags::None) {
                loadEventKind = LoadEventKind::File;
            }
            else if ((flags & UpdateFlags::ReloadLoad) != UpdateFlags::None) {
                loadEventKind = LoadEventKind::Reload;
            }
            if (loadEventKind != LoadEventKind::None) {
                owner->CreateLoadNotice(
                    loadEventKind,
                    (flags & UpdateFlags::DataReady) != UpdateFlags::None);
            }
        }

        // 广播线程只登记主线程邮箱；VTK 与 Strategy 仍由 owner tick 消费。
        owner->SendStateFlags(flags);
    }
    catch (...) {
        (void)StopCall();
        throw;
    }
    (void)StopCall();
}

bool AppRuntime::ObserverGate::StopCall()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_callCount == 0) {
        return false;
    }
    --m_callCount;
    if (m_callCount == 0) {
        m_stopped.notify_all();
    }
    return true;
}

bool AppRuntime::ObserverGate::StopOwner()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_owner = nullptr;
    m_stopped.wait(lock, [this]() { return m_callCount == 0; });
    return true;
}

void AppRuntime::SendStateFlags(UpdateFlags flags)
{
    // 把跨层状态事件收敛为主线程邮箱；结构事件与普通增量使用不同消费路径。
    if ((flags & UpdateFlags::LoadFailed) != UpdateFlags::None
        || ((flags & UpdateFlags::DataReady) != UpdateFlags::None
            && ((flags & UpdateFlags::FileLoad) != UpdateFlags::None
                || (flags & UpdateFlags::ReloadLoad) != UpdateFlags::None))) {
        // load 终态的完整语义由主线程从 payload 队列消费，不能再拆回独立布尔门铃。
        return;
    }

    if ((flags & (UpdateFlags::Spacing | UpdateFlags::DataReady))
        != UpdateFlags::None) {
        // spacing 改变输入几何，不能只做 Strategy 增量写入，必须走结构重建。
        SetPendingFlags(UpdateFlags::All);
        SetDataRefresh();
        return;
    }

    // 其余状态可合并为增量位图，由下一次 Timer 心跳统一下发。
    SetPendingFlags(flags);
    SetSyncNeeded();
}

// ─────────────────────────────────────────────────────────────────────
// 视觉配置 — 前处理 / 运行期配置意图
// ─────────────────────────────────────────────────────────────────────
void AppRuntime::SetVizMode(VizMode mode)
{
    const int nextMode = static_cast<int>(mode);
    {
        std::lock_guard<std::mutex> lock(m_transitionMutex);
        if (m_pendingVizModeInt.load() == nextMode
            && !m_transitionFailure.has_value()) return;
        if (m_transitionRevision == (std::numeric_limits<std::uint64_t>::max)()) return;
        m_pendingVizModeInt.store(nextMode);
        ++m_transitionRevision;
        m_transitionFailure.reset();
    }
    m_hasDataRefreshNeed = true;
    SetDirty();
}

VizMode AppRuntime::GetVizMode() const
{
    return m_currentMode.value_or(
        static_cast<VizMode>(m_pendingVizModeInt.load()));
}

void AppRuntime::SetMaterial(const MaterialParams& mat)
{
    m_viewState->SetMaterial(mat);
}

MaterialParams AppRuntime::GetMaterial() const
{
    return m_viewState->GetMaterial();
}

void AppRuntime::SetOpacity(double opacity)
{
    auto mat = m_viewState->GetMaterial();
    mat.opacity = opacity;
    m_viewState->SetMaterial(mat);
}

double AppRuntime::GetOpacity() const
{
    return m_viewState->GetMaterial().opacity;
}

bool AppRuntime::GetVolumeTransferValid(
    const VolumeTransferFunction& function) const
{
    const auto isUnit = [](const double value) {
        return std::isfinite(value)
            && value >= 0.0 && value <= 1.0;
    };
    if (function.colorNodes.size() < 2
        || function.opacityNodes.size() < 2) {
        return false;
    }

    double previousScalar = function.colorNodes.front().scalar;
    for (std::size_t index = 0;
        index < function.colorNodes.size(); ++index) {
        const auto& node = function.colorNodes[index];
        if (!std::isfinite(node.scalar)
            || !isUnit(node.r) || !isUnit(node.g) || !isUnit(node.b)
            || (index > 0 && node.scalar <= previousScalar)) {
            return false;
        }
        previousScalar = node.scalar;
    }

    previousScalar = function.opacityNodes.front().scalar;
    for (std::size_t index = 0;
        index < function.opacityNodes.size(); ++index) {
        const auto& node = function.opacityNodes[index];
        if (!std::isfinite(node.scalar)
            || !isUnit(node.opacity)
            || (index > 0 && node.scalar <= previousScalar)) {
            return false;
        }
        previousScalar = node.scalar;
    }
    return true;
}

bool AppRuntime::GetTransferRangeValid(
    const VolumeTransferFunction& function,
    const std::array<double, 2>& scalarRange) const
{
    if (!GetVolumeTransferValid(function)
        || !std::isfinite(scalarRange[0])
        || !std::isfinite(scalarRange[1])
        || scalarRange[1] < scalarRange[0]) {
        return false;
    }
    const auto hasOverlap = [&scalarRange](
        const double lower,
        const double upper) {
        return upper >= scalarRange[0]
            && lower <= scalarRange[1];
    };
    return hasOverlap(
            function.colorNodes.front().scalar,
            function.colorNodes.back().scalar)
        && hasOverlap(
            function.opacityNodes.front().scalar,
            function.opacityNodes.back().scalar);
}

bool AppRuntime::SetVolumeTransferFunction(
    const VolumeTransferFunction& function)
{
    const bool hasData = m_renderSnapshot
        && m_renderSnapshot->image;
    const bool hasStage = m_dataStage.has_value();
    return m_viewState
        && GetVolumeTransferValid(function)
        && (!hasData
            || (m_sharedState
                && GetTransferRangeValid(
                    function,
                    m_sharedState->GetScalarRange())))
        && (!hasStage
            || GetTransferRangeValid(
                function,
                m_dataStage->readyState.scalarRange))
        && m_viewState->SetVolumeTransferFunction(function);
}

bool AppRuntime::SetAutoTransfer(
    const VolumeTransferFunction& function)
{
    const bool isEmpty = function.colorNodes.empty()
        && function.opacityNodes.empty();
    return m_viewState
        && (isEmpty || GetVolumeTransferValid(function))
        && m_viewState->SetAutoTransfer(function);
}

bool AppRuntime::ResetTransfer(
    const VolumeTransferFunction& function)
{
    const bool isEmpty = function.colorNodes.empty()
        && function.opacityNodes.empty();
    return m_viewState
        && (isEmpty || GetVolumeTransferValid(function))
        && m_viewState->ResetTransfer(function);
}

bool AppRuntime::ResetTransferToDefault()
{
    if (!m_viewState) return false;
    // 空载或暂时算不出默认节点时保持原值，不阻断视图 Reset 原有语义。
    if (!m_renderSnapshot) return true;
    // 值域不在界面线程扫描：已完成的稳健值域直接复用，否则先用完整值域提交，
    // 后台结果迟到后只在传递函数仍为该回退值时替换。
    const auto robustRange = GetReadyRobustRange(m_renderSnapshot);
    const auto function = GetDefaultVolumeTransfer(
        m_renderSnapshot, robustRange ? &*robustRange : nullptr);
    if (!function) return true;
    SetDefaultTransferPlan(m_renderSnapshot, *function);
    return m_viewState->ResetTransfer(*function);
}

VolumeTransferFunction AppRuntime::GetVolumeTransferFunction() const
{
    return m_viewState
        ? m_viewState->GetVolumeTransferFunction()
        : VolumeTransferFunction{};
}

bool AppRuntime::GetTransferAuto() const
{
    return !m_viewState || m_viewState->GetTransferAuto();
}

void AppRuntime::SetIsoThreshold(double val)
{
    std::lock_guard<std::mutex> transitionLock(m_transitionMutex);
    m_hasExplicitIso = true;
    m_viewState->SetIsoValue(val);
}

double AppRuntime::GetIsoThreshold() const
{
    return m_viewState->GetIsoValue();
}

bool AppRuntime::ResetIsoToAuto()
{
    if (!m_viewState) return false;
    std::optional<double> isoValue;
    {
        std::lock_guard<std::mutex> lock(m_transitionMutex);
        // 清除“用户显式阈值”，并把来源锚定到当前已提交输入；同一数据的晚到峰值
        // 因此可以继续覆盖，而不会把自动值当成新的显式输入。
        if (m_renderSnapshot && m_renderSnapshot->data)
            m_isoSource = m_renderSnapshot->data->self;
        m_hasExplicitIso = false;
        // 与数据提交路径共用同一自动默认值来源（峰值优先；无峰时由该函数统一回退）。
        // 自动重置使用当前共享范围（Data.Select/换源后即为新范围），与 A1 的自动窗宽窗位口径一致。
        if (m_renderSnapshot && m_renderSnapshot->data) {
            if (const auto peak = GetAutoDisplayIso(m_renderSnapshot)) {
                isoValue = peak;
            } else if (m_stageDefaultIso
                && m_stageDefaultIsoSource == m_renderSnapshot->data->self) {
                // 复用数据提交阶段实际采用的默认 ISO：与提交路径同一来源，
                // 即使共享范围尚未推进或与 readyState 不一致也不会得到不同数值。
                isoValue = m_stageDefaultIso;
            } else if (m_sharedState) {
                isoValue = GetAutomaticIsoDefault(m_renderSnapshot, m_sharedState->GetScalarRange());
            }
        }
    }
    if (!isoValue) return false;
    m_viewState->SetIsoValue(*isoValue);
    SetDirty();
    return true;
}

AppRuntime::AutoDisplayValues AppRuntime::GetAutoDisplayValues() const
{
    AutoDisplayValues values;
    const std::lock_guard<std::mutex> lock(m_transitionMutex);
    if (!m_autoDisplayDefaults || !m_autoDisplayDefaults->hasResult
        || !m_renderSnapshot
        || !GetSameInput(m_autoDisplayDefaults->snapshot, m_renderSnapshot)) {
        return values;
    }
    values.isoValue = m_autoDisplayDefaults->isoValue;
    values.backgroundValue = m_autoDisplayDefaults->backgroundValue;
    values.materialValue = m_autoDisplayDefaults->materialValue;
    return values;
}

void AppRuntime::SetBackground(const BackgroundColor& bg)
{
    m_viewState->SetBackground(bg);
}

BackgroundColor AppRuntime::GetBackground() const
{
    return m_viewState->GetBackground();
}

bool AppRuntime::SetSpacing(double sx, double sy, double sz)
{
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz)
        || sx <= 0.0 || sy <= 0.0 || sz <= 0.0) {
        return false;
    }
    if (!m_sharedState) return false;
    const std::weak_ptr<AbstractDataManager> weakData =
        m_dataManager;
    return m_sharedState->SetSpacingData(
        { sx, sy, sz },
        [weakData](const std::array<double, 3>& spacing) {
            const auto data = weakData.lock();
            DataReadyState committed;
            committed.spacing = spacing;
            if (!data) {
                return std::optional<DataReadyState>{ std::move(committed) };
            }
            if (!data->SetSpacing(spacing)) {
                return std::optional<DataReadyState>{};
            }
            const auto primary = data->GetPrimaryImage();
            if (primary && primary->data && primary->binding) {
                committed.dataRevision = primary->data->self;
                committed.bindingRevision = primary->binding->revision;
                committed.scalarRange = data->GetScalarRange();
                committed.spacing = data->GetSpacing();
            }
            return std::optional<DataReadyState>{ std::move(committed) };
        });
}

std::array<double, 3> AppRuntime::GetSpacing() const
{
    return m_sharedState->GetSpacing();
}

void AppRuntime::SetWindowLevel(double ww, double wc)
{
    // 展示状态同步记录两个字段都来自用户写入；事务失败时随 shadow 一起回滚。
    m_viewState->SetWindowLevel(ww, wc);
}

bool AppRuntime::ResetWindowLevel()
{
    if (!m_sharedState || !m_viewState) return false;
    auto windowLevel = GetAutoWindowLevel(
        m_sharedState->GetScalarRange());
    const bool sameInput = GetIsOwnerThread() && m_renderSnapshot
        && m_renderSnapshot->data
        && m_sharedState->GetDataRevision() == m_renderSnapshot->data->self;
    const bool peakBased = windowLevel && !m_dataStage && sameInput
        && m_autoDisplayDefaults && m_autoDisplayDefaults->hasResult
        && GetSameInput(m_autoDisplayDefaults->snapshot, m_renderSnapshot)
        && m_autoDisplayDefaults->backgroundValue
        && m_autoDisplayDefaults->materialValue;
    if (peakBased) {
        if (const auto peakLevel = MakePeakWindowLevel(
                *m_autoDisplayDefaults->backgroundValue,
                *m_autoDisplayDefaults->materialValue,
                GetViewportBackgroundFraction())) {
            windowLevel->windowWidth = peakLevel->windowWidth;
        }
    }
    // 共享范围可能已被 Data.Select 更新而 View 仍显示旧输入；
    // 只有两者指向同一修订时，缓存峰值才属于本次重置使用的输入。
    std::optional<double> isoValue;
    if (sameInput && m_renderSnapshot && m_autoDisplayDefaults
        && m_autoDisplayDefaults->hasResult
        && GetSameInput(m_autoDisplayDefaults->snapshot, m_renderSnapshot)
        && m_autoDisplayDefaults->isoValue) {
        isoValue = m_autoDisplayDefaults->isoValue;
    }
    if (!isoValue && sameInput) isoValue = GetAutoDisplayIso(m_renderSnapshot);
    if (isoValue) windowLevel->windowCenter = *isoValue;
    if (!windowLevel) return false;
    // 重置让宽度与中心都回到自动来源；晚到峰值可以继续更新这两个字段。
    if (!m_viewState->ResetWindowLevel(*windowLevel,
            WindowFieldSource::Auto, WindowFieldSource::Auto)) return false;
    m_hasAutoWindowReset = true;
    SetDirty();
    return true;
}

bool AppRuntime::ResetWindowLevel(
    const WindowLevelParams& windowLevel)
{
    if (!m_viewState || !std::isfinite(windowLevel.windowWidth)
        || windowLevel.windowWidth <= 0.0 || !std::isfinite(windowLevel.windowCenter)) return false;
    // 带参 Auto 是调用方/快照给出的确定值，两个字段都不被后台默认重写。
    if (!m_viewState->ResetWindowLevel(windowLevel,
            WindowFieldSource::Supplied, WindowFieldSource::Supplied)) return false;
    SetDirty();
    return true;
}

WindowLevelMode AppRuntime::GetWindowLevelMode() const
{
    return m_viewState
        ? m_viewState->GetWindowLevelMode()
        : WindowLevelMode::Auto;
}

void AppRuntime::SetVisualConfig(const PreInitConfig& cfg)
{
    std::lock_guard<std::mutex> lock(m_transitionMutex);
    const bool hasModeChanged = m_pendingVizModeInt.load() != static_cast<int>(cfg.vizMode);
    if (hasModeChanged) {
        if (m_transitionRevision == (std::numeric_limits<std::uint64_t>::max)()) return;
        m_pendingVizModeInt.store(static_cast<int>(cfg.vizMode));
        ++m_transitionRevision;
    }
    m_viewState->SetPreInitConfig(cfg);
    if (cfg.hasIso) m_hasExplicitIso = true;
    // 首次配置保留原有 bootstrap 语义，由数据事件/加载事务驱动首个候选。
    if (m_hasVisualConfig && (hasModeChanged || m_transitionFailure.has_value())) {
        m_transitionFailure.reset();
        m_hasDataRefreshNeed = true;
        m_isDirty = true;
    }
    m_hasVisualConfig = true;
}

PreInitConfig AppRuntime::GetVisualConfig() const
{
    // 读回当前完整值；自动窗宽窗位以 hasWindowLevel=false 保留其意图。
    PreInitConfig config;
    config.vizMode = GetVizMode();
    config.material = m_viewState->GetMaterial();
    config.volumeTransferFunction =
        m_viewState->GetVolumeTransferFunction();
    config.isoThreshold = m_viewState->GetIsoValue();
    config.bgColor = m_viewState->GetBackground();
    config.spacing = m_sharedState->GetSpacing();
    config.windowLevel = m_viewState->GetWindowLevel();
    config.hasVolumeTransferFunction =
        !m_viewState->GetTransferAuto()
        && GetVolumeTransferValid(config.volumeTransferFunction);
    config.hasIso = true;
    config.hasBgColor = true;
    config.hasSpacing = true;
    config.hasWindowLevel =
        m_viewState->GetWindowLevelMode()
        == WindowLevelMode::Manual;
    return config;
}

std::array<double, 2> AppRuntime::GetScalarRange() const
{
    return m_sharedState->GetScalarRange();
}

bool AppRuntime::SetVolumeQuality(const VolumeQuality quality)
{
    std::lock_guard<std::mutex> transitionLock(m_transitionMutex);
    switch (quality) {
    case VolumeQuality::Auto:
    case VolumeQuality::Low:
    case VolumeQuality::High:
    case VolumeQuality::XHigh:
    case VolumeQuality::Ultra:
        break;
    default:
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_viewConfigMutex);
        if (m_requestedQuality == quality
            && quality != VolumeQuality::Auto) return true;
        m_requestedQuality = quality;
    }
    SetPendingFlags(UpdateFlags::Quality);
    SetSyncNeeded();
    return true;
}

VolumeQuality AppRuntime::GetVolumeQuality() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return m_appliedQuality;
}

VolumeQuality AppRuntime::GetTargetQuality() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return m_requestedQuality;
}

bool AppRuntime::SetIsoQuality(const VolumeQuality quality)
{
    std::lock_guard<std::mutex> transitionLock(m_transitionMutex);
    switch (quality) {
    case VolumeQuality::Auto:
    case VolumeQuality::Low:
    case VolumeQuality::High:
    case VolumeQuality::XHigh:
    case VolumeQuality::Ultra:
        break;
    default:
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_viewConfigMutex);
        if (m_requestedIsoQuality == quality
            && quality != VolumeQuality::Auto) return true;
        m_requestedIsoQuality = quality;
    }
    SetPendingFlags(UpdateFlags::Quality);
    SetSyncNeeded();
    return true;
}

VolumeQuality AppRuntime::GetIsoQuality() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return m_appliedIsoQuality;
}

VolumeQuality AppRuntime::GetTargetIsoQuality() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return m_requestedIsoQuality;
}

bool AppRuntime::SetFeatureActive(
    const FeatureSource& source,
    bool isActive)
{
    if (source.id.empty()) return false;
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    const auto featureIt = std::find_if(
        m_activeFeatures.begin(),
        m_activeFeatures.end(),
        [&source](const ActiveFeature& feature) {
            return feature.source == source;
        });
    if (isActive && featureIt == m_activeFeatures.end()) {
        m_activeFeatures.push_back({ source });
    }
    else if (!isActive && featureIt != m_activeFeatures.end()) {
        m_activeFeatures.erase(featureIt);
    }
    return true;
}

bool AppRuntime::GetIsFeatureActive() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return !m_activeFeatures.empty();
}

bool AppRuntime::SetGradientOpacity(
    const std::vector<GradientOpacityNode>& nodes)
{
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const auto& node = nodes[index];
        if (!std::isfinite(node.gradient) || node.gradient < 0.0
            || !std::isfinite(node.opacity)
            || node.opacity < 0.0 || node.opacity > 1.0
            || (index > 0
                && node.gradient < nodes[index - 1].gradient)) {
            return false;
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_viewConfigMutex);
        const bool isSame = m_gradientOpacity.size() == nodes.size()
            && std::equal(
                m_gradientOpacity.begin(),
                m_gradientOpacity.end(),
                nodes.begin(),
                [](const GradientOpacityNode& left,
                    const GradientOpacityNode& right) {
                    return left.gradient == right.gradient
                        && left.opacity == right.opacity;
                });
        if (isSame) return true;
        m_gradientOpacity = nodes;
    }
    SetPendingFlags(UpdateFlags::GradientOpacity);
    SetSyncNeeded();
    return true;
}

std::vector<GradientOpacityNode>
AppRuntime::GetGradientOpacity() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return m_gradientOpacity;
}

bool AppRuntime::SetDenoiseOn(bool isDenoiseOn)
{
    std::lock_guard<std::mutex> transitionLock(m_transitionMutex);
    {
        std::lock_guard<std::mutex> lock(m_viewConfigMutex);
        if (m_isDenoiseOn == isDenoiseOn) return true;
        m_isDenoiseOn = isDenoiseOn;
    }
    SetPendingFlags(UpdateFlags::Denoise);
    SetSyncNeeded();
    return true;
}

bool AppRuntime::GetDenoiseOn() const
{
    std::lock_guard<std::mutex> lock(m_viewConfigMutex);
    return m_isDenoiseOn;
}

// ─────────────────────────────────────────────────────────────────────
// 数据加载 / 数据导出
// ─────────────────────────────────────────────────────────────────────
LoadState AppRuntime::GetFileLoadState() const
{
    return m_sharedState ? m_sharedState->GetFileLoadState() : LoadState::Idle;
}

LoadState AppRuntime::GetReloadLoadState() const
{
    return m_sharedState ? m_sharedState->GetReloadLoadState() : LoadState::Idle;
}

TaskAdmissionResult AppRuntime::StartTask(
    AppRuntime::TaskWork task,
    LoadEventKind loadKind,
    std::function<void(bool)> callback)
{
    // 未接纳请求不取得 callback；调用方可用同步结果区分错误，完成队列只承载已接纳任务。
    if (!m_isAccepting) return TaskAdmissionResult::Stopping;
    if (!task.valid()) return TaskAdmissionResult::InvalidRequest;
    if (!m_taskExecutor) return TaskAdmissionResult::Unavailable;

    // Load/Reload 严格单 admission；Export 最多双 admission。ready 结果在 owner tick
    // 消费前仍占槽，防止停更 View 累积完成 callback。
    std::unique_lock<std::mutex> lock(m_activeTaskMutex);
    const std::size_t activeCount = static_cast<std::size_t>(
        std::count_if(
            m_activeTasks.begin(), m_activeTasks.end(),
            [loadKind](const ActiveTask& active) {
                return loadKind == LoadEventKind::None
                    ? active.loadKind == LoadEventKind::None
                    : active.loadKind != LoadEventKind::None;
            }));
    const std::size_t taskLimit =
        loadKind == LoadEventKind::None ? 2U : 1U;
    if (activeCount >= taskLimit) {
        return TaskAdmissionResult::QueueFull;
    }

    // 先建立 future/callback 槽，再交给固定 worker lane；提交失败必须撤销完整槽。
    m_activeTasks.emplace_back();
    auto entry = std::prev(m_activeTasks.end());
    try {
        entry->loadKind = loadKind;
        if (loadKind != LoadEventKind::None) {
            if (m_nextLoadTransactionRevision
                == (std::numeric_limits<std::uint64_t>::max)()) {
                m_activeTasks.erase(entry);
                return TaskAdmissionResult::Unavailable;
            }
            entry->transactionRevision =
                ++m_nextLoadTransactionRevision;
        }
        entry->result = task.get_future();
        entry->callback = std::move(callback);
        const auto admission = m_taskExecutor->SendTask(
            std::move(task), loadKind);
        if (admission != TaskAdmissionResult::Accepted) {
            m_activeTasks.erase(entry);
            return admission;
        }
        return TaskAdmissionResult::Accepted;
    }
    catch (...) {
        m_activeTasks.erase(entry);
        return TaskAdmissionResult::Unavailable;
    }
}

TaskAdmissionResult AppRuntime::LoadFileAsync(
    std::string path,
    VolumeLayout layout,
    std::function<void(bool isSuccess)> onComplete)
{
    // File 链：构造任务 -> 领取全局 Load admission -> 清 pending -> 登记 owner -> 启动 worker。
    // 任一后置步骤失败都会发布 FileFailed、释放 admission/owner，并把 callback 排入完成队列。
    if (!m_isAccepting) return TaskAdmissionResult::Stopping;
    if (!m_dataLoadTaskService) return TaskAdmissionResult::Unavailable;
    auto task = m_dataLoadTaskService->BuildLoadFileTask(
        std::move(path), std::move(layout));
    if (!task) return TaskAdmissionResult::InvalidRequest;
    if (!m_sharedState) return TaskAdmissionResult::Unavailable;
    bool isReplaced = false;
    if (!SetPreparingLoadReplaced(
            LoadEventKind::File, isReplaced)) {
        return TaskAdmissionResult::Busy;
    }
    if (!isReplaced
        && !m_sharedState->StartLoad(LoadEventKind::File)) {
        return TaskAdmissionResult::Busy;
    }
    if (!m_dataManager || !m_dataManager->ClearLoadStage()
        || (!isReplaced && !SetOwnedLoad(LoadEventKind::File))) {
        if (m_dataManager) m_dataManager->ClearLoadStage();
        m_sharedState->SetFileLoadFailed();
        m_sharedState->ResetLoad(LoadEventKind::File);
        ResetOwnedLoad(LoadEventKind::File);
        return TaskAdmissionResult::Unavailable;
    }
    const auto admission = StartTask(
        std::move(*task),
        LoadEventKind::File,
        std::move(onComplete));
    if (admission != TaskAdmissionResult::Accepted) {
        m_dataManager->ClearLoadStage();
        m_sharedState->SetFileLoadFailed();
        m_sharedState->ResetLoad(LoadEventKind::File);
        ResetOwnedLoad(LoadEventKind::File);
        return admission;
    }
    return TaskAdmissionResult::Accepted;
}

TaskAdmissionResult AppRuntime::ReloadFromBufferAsync(
    VolumeBuffer buffer,
    std::function<void(bool isSuccess)> onComplete)
{
    // Reload 使用与 File 相同的 admission/owner 协议，但失败状态允许 SharedState 保留旧可信数据。
    if (!m_isAccepting) return TaskAdmissionResult::Stopping;
    if (!m_dataLoadTaskService) return TaskAdmissionResult::Unavailable;
    auto task = m_dataLoadTaskService->BuildReloadTask(std::move(buffer));
    if (!task) return TaskAdmissionResult::InvalidRequest;
    if (!m_sharedState) return TaskAdmissionResult::Unavailable;
    bool isReplaced = false;
    if (!SetPreparingLoadReplaced(
            LoadEventKind::Reload, isReplaced)) {
        return TaskAdmissionResult::Busy;
    }
    if (!isReplaced
        && !m_sharedState->StartLoad(LoadEventKind::Reload)) {
        return TaskAdmissionResult::Busy;
    }
    if (!m_dataManager || !m_dataManager->ClearLoadStage()
        || (!isReplaced && !SetOwnedLoad(LoadEventKind::Reload))) {
        if (m_dataManager) m_dataManager->ClearLoadStage();
        m_sharedState->SetReloadLoadFailed();
        m_sharedState->ResetLoad(LoadEventKind::Reload);
        ResetOwnedLoad(LoadEventKind::Reload);
        return TaskAdmissionResult::Unavailable;
    }
    const auto admission = StartTask(
        std::move(*task),
        LoadEventKind::Reload,
        std::move(onComplete));
    if (admission != TaskAdmissionResult::Accepted) {
        m_dataManager->ClearLoadStage();
        m_sharedState->SetReloadLoadFailed();
        m_sharedState->ResetLoad(LoadEventKind::Reload);
        ResetOwnedLoad(LoadEventKind::Reload);
        return admission;
    }
    return TaskAdmissionResult::Accepted;
}

TaskAdmissionResult AppRuntime::StartDataActivation(const DataRevisionRef& ref,
    DataBindingRevision expected, std::function<void(bool)> onComplete)
{
    if (!GetIsOwnerThread() || !m_dataManager || !m_sharedState || !m_setLoadCommit)
        return TaskAdmissionResult::Unavailable;
    if (!m_isAccepting) return TaskAdmissionResult::Stopping;
    if (!GetDataRevisionRefValid(ref) || m_dataManager->GetPrimaryBindingRevision() != expected
        || !m_dataManager->GetData(m_dataManager->GetDataGraph(), ref)) return TaskAdmissionResult::InvalidRequest;
    if (m_nextLoadTransactionRevision == std::numeric_limits<std::uint64_t>::max()) return TaskAdmissionResult::Unavailable;
    bool isReplaced = false;
    if (!SetPreparingLoadReplaced(LoadEventKind::Reload, isReplaced)) return TaskAdmissionResult::Busy;
    if (!isReplaced && !m_sharedState->StartLoad(LoadEventKind::Reload)) return TaskAdmissionResult::Busy;
    if ((!isReplaced && !SetOwnedLoad(LoadEventKind::Reload))
        || !m_dataManager->SetLoadActivation(ref, expected)) {
        m_sharedState->SetReloadLoadFailed(); m_sharedState->ResetLoad(LoadEventKind::Reload);
        ResetOwnedLoad(LoadEventKind::Reload); return TaskAdmissionResult::InvalidRequest;
    }
    const auto stage = m_dataManager->GetLoadStage();
    m_pendingLoadCommit = PendingLoadCommit{LoadEventKind::Reload, ++m_nextLoadTransactionRevision,
        stage->image, std::move(onComplete)};
    return TaskAdmissionResult::Accepted;
}

TaskAdmissionResult AppRuntime::ExportDataAsync(
    std::string outputDir,
    std::string extension,
    std::function<void(bool isSuccess)> onComplete)
{
    if (m_sharedState->GetTransformBusy()) return TaskAdmissionResult::InvalidRequest;
    auto task = m_dataExportTaskService
        ? m_dataExportTaskService->BuildDataTask(
            std::move(outputDir),
            std::move(extension)) : std::nullopt;
    if (!task) {
        return m_isAccepting
            ? TaskAdmissionResult::InvalidRequest
            : TaskAdmissionResult::Stopping;
    }
    // StartTask 从这里开始独占 callback，并负责启动失败通知。
    return StartTask(
        std::move(*task), LoadEventKind::None, std::move(onComplete));
}

TaskAdmissionResult AppRuntime::ExportSlicesAsync(
    const std::string& path,
    std::optional<double> rotationAngleDeg,
    std::function<void(bool isSuccess)> onComplete)
{
    if (m_sharedState->GetTransformBusy()) return TaskAdmissionResult::InvalidRequest;
    const VizMode currentMode = GetVizMode();
    auto task = m_dataExportTaskService
        ? m_dataExportTaskService->BuildSlicesTask(
            path, rotationAngleDeg, currentMode) : std::nullopt;
    if (!task) {
        return m_isAccepting
            ? TaskAdmissionResult::InvalidRequest
            : TaskAdmissionResult::Stopping;
    }
    // StartTask 从这里开始独占 callback，并负责启动失败通知。
    return StartTask(
        std::move(*task), LoadEventKind::None, std::move(onComplete));
}

// ─────────────────────────────────────────────────────────────────────
// 交互能力内部实现
// ─────────────────────────────────────────────────────────────────────
void AppRuntime::SetSliceScroll(int delta)
{
    if (!m_sharedState) return;
    auto img = m_renderSnapshot ? m_renderSnapshot->image : nullptr;
    if (!img) return;
    const VizMode mode = GetVizMode();
    const int axis = InteractionComputeService::GetSliceAxis(mode); // 当前切片滚动应推进的模型坐标轴
    if (axis < 0)
		return;

    double space[3] = { 0.0 };
    img->GetSpacing(space);

    auto cursorWorld = m_sharedState->GetCursorWorld();
    double cursorModel[3] = { 0.0 };
    GetModelPositionFromWorld(cursorWorld.data(), cursorModel);

    double bounds[6] = { 0.0 };
    img->GetBounds(bounds);
    double nextModel[3] = { 0.0, 0.0, 0.0 }; // 滚轮推进并钳制后的模型坐标
    InteractionComputeService::GetScrolledModelPosition(cursorModel, axis, delta, space, bounds, nextModel);

    double newCursorWorld[3] = { 0.0, 0.0, 0.0 };
    GetWorldPositionFromModel(nextModel, newCursorWorld);
    m_sharedState->SetCursorRawWorld(newCursorWorld[0], newCursorWorld[1], newCursorWorld[2]);
    m_sharedState->SetCursorAxis(axis);
    m_sharedState->SetCursorWorld(newCursorWorld[0], newCursorWorld[1], newCursorWorld[2]);
    SetSyncNeeded();
}

void AppRuntime::SetCursorWorldPosition(double worldPos[3], int axis)
{
    if (!m_sharedState || !m_renderSnapshot || (!m_renderSnapshot->image&&!m_renderSnapshot->mesh)) return;
    if(m_renderSnapshot->mesh)axis=-1;
    auto currentPos = m_sharedState->GetCursorWorld();
    m_sharedState->SetCursorRawWorld(worldPos[0], worldPos[1], worldPos[2]);
    m_sharedState->SetCursorAxis(axis);

    // 0 1 2 分别表示 SliceLeft_right SliceFront_back SliceTop_down
    if (axis == -1)
    {
        m_sharedState->SetCursorWorld(worldPos[0], worldPos[1], worldPos[2]);
    }
    else {
        double newPos[3] = { worldPos[0], worldPos[1], worldPos[2] };
        newPos[axis] = currentPos[axis];
        m_sharedState->SetCursorWorld(newPos[0], newPos[1], newPos[2]);
    }
}

bool AppRuntime::SetCursorState(
    const std::array<double, 3>& worldPosition,
    const AppCursorAxis axis)
{
    const int axisValue = static_cast<int>(axis);
    if (!m_sharedState || axisValue < -1 || axisValue > 2
        || !std::all_of(
            worldPosition.begin(),
            worldPosition.end(),
            [](const double value) { return std::isfinite(value); })) {
        return false;
    }

    m_sharedState->SetCursorRawWorld(
        worldPosition[0], worldPosition[1], worldPosition[2]);
    m_sharedState->SetCursorAxis(axisValue);
    m_sharedState->SetCursorWorld(
        worldPosition[0], worldPosition[1], worldPosition[2]);
    SetSyncNeeded();
    return true;
}

std::array<double, 3> AppRuntime::GetCursorWorld()
{
    return m_sharedState->GetCursorWorld();
}

AppCursorAxis AppRuntime::GetCursorAxis() const
{
    if (!m_sharedState) return AppCursorAxis::Free;
    const int axis = m_sharedState->GetCursorAxis();
    return axis >= -1 && axis <= 2
        ? static_cast<AppCursorAxis>(axis)
        : AppCursorAxis::Free;
}

bool AppRuntime::SetInteracting(
    const InteractionSource& source,
    bool isInteracting)
{
    return m_sharedState->SetInteracting(source, isInteracting);
}

bool AppRuntime::GetIsInteracting() const
{
    return m_sharedState->GetIsInteracting();
}

int AppRuntime::GetPlaneAxis(vtkActor* actor)
{
    return m_currentStrategy ? m_currentStrategy->GetPlaneAxis(actor) : -1;
}

vtkProp3D* AppRuntime::GetMainProp()
{
    return m_currentStrategy ? m_currentStrategy->GetMainProp() : nullptr;
}

bool AppRuntime::SetModelMatrix(vtkMatrix4x4* modelToWorldMatrix)
{
    if (!modelToWorldMatrix) return false;

    std::array<double, 16> matData = { 0 }; // 当前模型矩阵快照，回写 SharedState 使用
    std::memcpy(matData.data(), modelToWorldMatrix->GetData(), 16 * sizeof(double));
    return m_sharedState && m_sharedState->SetModelMatrix(matData);
}

std::array<double, 16> AppRuntime::GetModelMatrix()
{
    return m_sharedState ? m_sharedState->GetModelMatrix()
        : std::array<double, 16>{ 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
}

WindowLevelParams AppRuntime::GetWindowLevel() const
{
    if (m_viewState)
        return m_viewState->GetWindowLevel();

    WindowLevelParams p = {};
    return p;
}

int AppRuntime::GetNavigationAxis() const
{
    return m_currentStrategy ? m_currentStrategy->GetNavigationAxis() : -1;
}

void AppRuntime::SetElementVisible(uint32_t flagBit, bool isVisible)
{
    m_viewState->SetElementVisible(flagBit, isVisible);
}

uint32_t AppRuntime::GetVisibilityMask() const
{
    return m_viewState->GetVisibilityMask();
}

void AppRuntime::SetWindowLevelDrag(int totalDx, int totalDy, int viewWidth, int viewHeight, double startWW, double startWC)
{
    if (!m_viewState) return;

    const WindowLevelParams windowLevel = InteractionComputeService::GetWindowLevel(
        totalDx,
        totalDy,
        viewWidth,
        viewHeight,
        startWW,
        startWC); // 当前拖拽结束后应写回状态的窗宽窗位

    m_viewState->SetWindowLevel(
        windowLevel.windowWidth, windowLevel.windowCenter);
    SetSyncNeeded();
}

void AppRuntime::SetModelTransform(
    double translate[3], double rotate[3], double scale[3])
{
    auto currentModelToWorldMatrix = vtkSmartPointer<vtkMatrix4x4>::New(); // SharedState 当前模型矩阵快照，作为 TRS 叠加基准
    currentModelToWorldMatrix->Identity();
    if (m_sharedState) {
        const auto matrixData = m_sharedState->GetModelMatrix();
        currentModelToWorldMatrix->DeepCopy(matrixData.data());
    }

    auto nextModelToWorldMatrix = InteractionComputeService::GetModelMatrix(
        currentModelToWorldMatrix, translate, rotate, scale);
    std::array<double, 16> matData = { 0 }; // TRS 叠加后的模型矩阵快照，供状态同步使用
    std::memcpy(matData.data(), nextModelToWorldMatrix->GetData(), 16 * sizeof(double));
    if (m_sharedState) {
        m_sharedState->SetModelMatrix(matData);
    }
}

void AppRuntime::SetModelTransformReset()
{
    std::array<double, 16> identity = {
        1,0,0,0,
        0,1,0,0,
        0,0,1,0,
        0,0,0,1
    }; // 模型重置后的单位矩阵
    if (m_sharedState) {
        m_sharedState->SetModelMatrix(identity);
    }
}

void AppRuntime::GetModelPositionFromWorld(const double w[3], double m[3]) const
{
    auto worldToModelMatrix = vtkSmartPointer<vtkMatrix4x4>::New(); // 由 SharedState 现算的逆矩阵，避免维护第二份真相
    worldToModelMatrix->Identity();
    if (m_sharedState) {
        const auto matrixData = m_sharedState->GetModelMatrix();
        worldToModelMatrix->DeepCopy(matrixData.data());
        worldToModelMatrix->Invert();
    }

    InteractionComputeService::GetModelPositionFromWorld(worldToModelMatrix, w, m);
}

void AppRuntime::GetWorldPositionFromModel(const double m[3], double w[3]) const
{
    auto modelToWorldMatrix = vtkSmartPointer<vtkMatrix4x4>::New(); // SharedState 当前模型矩阵快照，保证 world/model 换算只依赖单一真源
    modelToWorldMatrix->Identity();
    if (m_sharedState) {
        const auto matrixData = m_sharedState->GetModelMatrix();
        modelToWorldMatrix->DeepCopy(matrixData.data());
    }

    InteractionComputeService::GetWorldPositionFromModel(modelToWorldMatrix, m, w);
}

std::optional<WindowLevelParams> AppRuntime::GetAutoWindowLevel(
    const std::array<double, 2>& scalarRange) const
{
    const double rangeMin = scalarRange[0];
    const double rangeMax = scalarRange[1];
    const double rangeWidth = rangeMax - rangeMin;
    if (!std::isfinite(rangeMin)
        || !std::isfinite(rangeMax)
        || !std::isfinite(rangeWidth)
        || rangeWidth < 0.0) {
        return std::nullopt;
    }

    // 1. 窗位取 (min + max) / 2，拆成半值相加以避免大数求和溢出。
    // 2. 窗宽取 max(max - min, 安全下限)；常量体数据也必须保留正窗宽。
    // 3. 安全下限同时覆盖交互约束与当前数量级的浮点分辨率。
    const double rangeScale = std::max({
        1.0, std::abs(rangeMin), std::abs(rangeMax) });
    const double safeWidth = std::max(
        0.01,
        rangeScale * std::numeric_limits<double>::epsilon() * 16.0);
    const double windowCenter =
        rangeMin * 0.5 + rangeMax * 0.5;
    if (!std::isfinite(safeWidth)
        || !std::isfinite(windowCenter)) {
        return std::nullopt;
    }
    return WindowLevelParams{
        std::max(rangeWidth, safeWidth), windowCenter };
}

std::optional<WindowLevelParams> AppRuntime::GetAutoDisplayWindowLevel(
    const VtkRenderInputSnapshot& snapshot,
    const std::array<double, 2>& scalarRange) const
{
    // 背景/材料峰可用时，默认窗宽窗位按峰到灰度的落点：空气与视口背景同灰，
    // 材料约 80% 亮度；仅在统计结果对应同一输入时使用，否则回退全范围。
    if (m_autoDisplayDefaults && m_autoDisplayDefaults->hasResult
        && GetSameInput(m_autoDisplayDefaults->snapshot, snapshot)
        && m_autoDisplayDefaults->backgroundValue
        && m_autoDisplayDefaults->materialValue) {
        if (const auto peakLevel = MakePeakWindowLevel(
                *m_autoDisplayDefaults->backgroundValue,
                *m_autoDisplayDefaults->materialValue,
                GetViewportBackgroundFraction())) {
            return peakLevel;
        }
    }
    return GetAutoWindowLevel(scalarRange);
}

double AppRuntime::GetViewportBackgroundFraction() const
{
    // 2D 视口背景由渲染器背景色决定；背景峰按同一亮度显示，矩形边界才会消失。
    if (GetIsOwnerThread() && m_renderer) {
        const double* color = m_renderer->GetBackground();
        const double luminance =
            0.2126 * color[0] + 0.7152 * color[1] + 0.0722 * color[2];
        if (std::isfinite(luminance))
            return std::clamp(luminance, 0.02, 0.30);
    }
    return 27.0 / 255.0;
}

// ─────────────────────────────────────────────────────────────────────
// 主线程更新编排入口
// ─────────────────────────────────────────────────────────────────────
bool AppRuntime::SendUpdates()
{
    if (!GetIsOwnerThread()) {
        // 未绑定或非归属线程只可经状态入口累积 pending/dirty，不能直接触碰 VTK 或 strategy。
        return false;
    }
    // 更新入口按固定阶段收敛 pending/current、完成回调和渲染变更；常规由主线程 Timer 驱动，
    // 外部 reload handler 只允许发布 pending，最终提交仍由 owner Timer 消费。
    // 1. 先领取所有 ready 任务并 join worker，load 的 pending 只由 owner 提交。
    SendTasks();

    // 2. Session render lane 只推进 CPU 产品；当前 View 只提交自己的 mailbox。
    const bool areRenderTasksSent = !m_renderServices
        || !m_renderServices->resources
        || m_renderServices->resources->SendTasks();
    const bool isProductCommitted = !m_currentStrategy
        || m_currentStrategy->SetProductCommit();
    const bool isProductStateSet = SetProductState();

    // 3. 发起 View 每个 tick 只推进一次跨 View load transaction。
    SendLoadCommit();

    // 默认结果只由完整 owner 更新领取，不能进入 frame freeze 的 pending-only 路径。
    SendAutoDisplayDefaults();
    // 稳健值域在后台估计；迟到结果只替换仍为默认派生的传递函数。
    SendRobustRangeDefaults();
    const bool isPendingSet = SendPendingUpdates();
    // 普通刷新可刚刚正式提交新输入；只接纳后台统计，不在本轮回读或等待结果。
    StartAutoDisplayDefaults();
    return areRenderTasksSent && isProductCommitted
        && isProductStateSet && isPendingSet;
}

bool AppRuntime::SendPendingUpdates()
{
    if (!GetIsOwnerThread()) return false;

    // freeze 后只消费已确定的状态，不领取新的 worker 或产品 mailbox。
    LoadNotice loadNotice;
    while (RemoveLoadNotice(loadNotice)) {
        if (!loadNotice.isStateSet) {
            if (loadNotice.isSucceeded) {
                const auto current=GetPrimaryRenderInput();
                const auto status = GetSameInput(current, m_renderSnapshot)
                    ? DataStageStatus::Ready : BuildPipeline();
                if (status == DataStageStatus::Preparing) {
                    // 仍在准备的显示不是 load 失败；保留 admission 和原终态通知。
                    CreateLoadNotice(loadNotice.kind, true, false);
                    break;
                }
                if (status != DataStageStatus::Ready) {
                    loadNotice.isSucceeded = false;
                    ClearLoadFail(loadNotice.kind);
                }
                else {
                    SetPendingFlags(UpdateFlags::All);
                }
            }
            else {
                ClearLoadFail(loadNotice.kind);
            }
        }

        // 非发起 view 只同步自己的最终显示；只有 owner 能释放全局 admission 和准备业务 callback。
        if (!GetOwnedLoad(loadNotice.kind)) {
            continue;
        }
        if (!m_sharedState || !m_sharedState->ResetLoad(loadNotice.kind)) {
            CreateLoadNotice(loadNotice.kind, loadNotice.isSucceeded, true);
            break;
        }
        ResetOwnedLoad(loadNotice.kind);
        SetCompletion(loadNotice.isSucceeded, std::move(m_ownedCallback));
    }

    // spacing / mode 等非 load 结构变化继续使用独立门铃，不与 load 终态混槽。
    if (m_hasDataRefreshNeed.exchange(false)) {
        const auto status = BuildPipeline();
        if (status == DataStageStatus::Preparing) m_hasDataRefreshNeed = true;
    }
    const bool isStrategySet = SetStrategyState();
    // 普通运行阶段复用后缓冲探针：零透明度等值面隐藏 actor 后，新 Staged 的
    // 着色器只能在一次可见后缓冲绘制中完成 Ready。
    TryProbeStagedIsoShader();

    // completion 只排入 owner 槽；具体 frame pump 在所需 Render 返回后派发。
    return isStrategySet && !GetHasTransitionFailure();
}

// 仅当零透明度等值面仍有一个待渲染的 Staged 着色器时补一次后缓冲探针；
// 按 stagedRevision 记录真实渲染次数并限制为两趟，防重入、防无限探测。
void AppRuntime::TryProbeStagedIsoShader()
{
    if (!GetIsOwnerThread() || m_dataStage || !m_currentStrategy
        || !m_currentMode
        || (*m_currentMode != VizMode::IsoSurface
            && *m_currentMode != VizMode::CompositeIsoSurface)
        || !m_viewState || !m_sharedState
        || m_viewState->GetMaterial().opacity != 0.0) {
        return;
    }
    if (m_isShaderProbeActive) return;
    const auto effectState = GetStrategyEffectState(m_currentStrategy.get());
    if (effectState.status != RenderInternal::EffectStatus::Staged
        || effectState.stagedRevision == 0) {
        return;
    }
    if (m_shaderProbeRevision != effectState.stagedRevision) {
        m_shaderProbeRevision = effectState.stagedRevision;
        m_shaderProbeRenders = 0;
    }
    if (m_shaderProbeRenders >= kShaderProbeRenderLimit) return;
    struct ProbeActiveGuard final {
        bool& active;
        explicit ProbeActiveGuard(bool& value) : active(value) { active = true; }
        ~ProbeActiveGuard() { active = false; }
    } probeActive(m_isShaderProbeActive);
    const auto params = GetRenderParams(UpdateFlags::Material);
    const auto probe = RunShaderProbe(m_renderWindow, m_currentStrategy.get(),
        params, true);
    if (!probe.isAvailable) {
        // 窗口尚未就绪：不消耗次数，保持可调度，等下一次准备就绪时再探。
        SetDirty();
        return;
    }
    if (!probe.isRendered) {
        // 探针材质被拒绝等未实际绘制的情况不计次数，也不在失败态空转。
        return;
    }
    ++m_shaderProbeRenders;
    const auto next = GetStrategyEffectState(m_currentStrategy.get());
    if (next.status == RenderInternal::EffectStatus::Staged
        && m_shaderProbeRenders < kShaderProbeRenderLimit) {
        // 本趟未推进着色器（常见于首帧只建程序）：保持可调度以跑第二趟。
        SetDirty();
    }
}

bool AppRuntime::SendReloadUpdate()
{
    if (!GetIsOwnerThread()) {
        return false;
    }
    SetPendingFlags(UpdateFlags::All);
    return BuildPipeline() == DataStageStatus::Ready;
}

void AppRuntime::SendTasks()
{
    // 1. 锁内只把 ready future 从 active 列表 splice 到局部列表；未完成任务继续由 service 持有。
    std::list<ActiveTask> readyTasks;
    {
        std::lock_guard<std::mutex> lock(m_activeTaskMutex);
        for (auto entry = m_activeTasks.begin(); entry != m_activeTasks.end();) {
            const bool isReady = entry->result.valid()
                && entry->result.wait_for(std::chrono::seconds(0))
                    == std::future_status::ready;
            if (!isReady) {
                ++entry;
                continue;
            }
            const auto ready = entry++;
            readyTasks.splice(readyTasks.end(), m_activeTasks, ready);
        }
    }
    // 2. 固定 worker 已完成 packaged_task；锁外读取结果并区分普通任务与 Load/Reload。
    for (auto& task : readyTasks) {
        bool isSuccess = false;
        try { isSuccess = task.result.get(); }
        catch (...) { isSuccess = false; }
        SetTaskResult(std::move(task), isSuccess);
    }
}

void AppRuntime::SetTaskResult(ActiveTask task, bool isSuccess)
{
    if (task.loadKind == LoadEventKind::None) {
        SetCompletion(isSuccess, std::move(task.callback));
        return;
    }
    SetLoadResult(std::move(task), isSuccess);
}

void AppRuntime::SetLoadResult(ActiveTask task, bool isSuccess)
{
    // owner 线程先接纳数据；显示激活保留独立终态和完成回调。
    if (isSuccess && m_dataManager) {
        isSuccess = m_dataManager->SetLoadAccepted(m_dataManager->GetLoadStage());
    }
    if (isSuccess && m_dataManager && m_setLoadCommit) {
        const auto loadStage = m_dataManager->GetLoadStage();
        const auto pending = loadStage ? loadStage->image : nullptr;
        if (pending && pending->image && pending->data
            && GetDataRevisionRefValid(pending->data->self)
            && task.transactionRevision != 0) {
            if (m_pendingLoadCommit && m_setLoadCancelled) {
                (void)m_setLoadCancelled(
                    m_pendingLoadCommit->transactionRevision,
                    LoadCommitFailure::StaleInput);
            }
            m_pendingLoadCommit = PendingLoadCommit{
                task.loadKind,
                task.transactionRevision,
                pending,
                std::move(task.callback)
            };
            return;
        }
        isSuccess = false;
    }

    // 独立 AppRuntime 没有跨 View coordinator，继续一次发布 pending。
    if (isSuccess && m_dataManager) {
        const auto loadStage = m_dataManager->GetLoadStage();
        VtkImageGridSnapshot published;
        isSuccess = loadStage
            && m_dataManager->SetLoadCommit(loadStage, published) && published;
    }
    if (!isSuccess && m_dataManager) m_dataManager->ClearLoadStage();

    // callback 暂存到 owner 槽，待共享终态广播、各视图管线同步和 admission 释放后再执行。
    m_ownedCallback = std::move(task.callback);
    if (!m_sharedState || !m_dataManager) return;
    if (isSuccess) {
        const auto readyState = std::move(m_readyState);
        m_readyState.reset();
        PrimaryDataActivation(*m_dataManager, *m_sharedState).SetLoadReady(readyState);
    }
    else if (task.loadKind == LoadEventKind::File) {
        m_readyState.reset();
        m_sharedState->SetFileLoadFailed();
    }
    else {
        m_readyState.reset();
        m_sharedState->SetReloadLoadFailed();
    }
}

void AppRuntime::SendLoadCommit()
{
    if (!m_pendingLoadCommit || !m_setLoadCommit) return;
    auto& pending = *m_pendingLoadCommit;
    const auto result = m_setLoadCommit(
        pending.loadKind,
        pending.transactionRevision,
        pending.pending);
    if (result.status == LoadCommitStatus::Preparing) return;

    PendingLoadCommit terminal = std::move(pending);
    m_pendingLoadCommit.reset();
    const bool isSuccess = result.status == LoadCommitStatus::Succeeded;
    if (m_dataManager && terminal.pending && terminal.pending->data)
        m_dataManager->SetLoadStatus(terminal.pending->data->self,
            isSuccess ? DataInternal::LoadStatus::Active
                : result.status == LoadCommitStatus::Cancelled ? DataInternal::LoadStatus::Cancelled : DataInternal::LoadStatus::Failed);
    // 显示失败保留正式数据修订和可重试候选。
    m_ownedCallback = std::move(terminal.callback);
    if (!m_sharedState || !m_dataManager) return;
    if (isSuccess) {
        const auto readyState = std::move(m_readyState);
        m_readyState.reset();
        PrimaryDataActivation(*m_dataManager, *m_sharedState).SetLoadReady(readyState);
    }
    else if (terminal.loadKind == LoadEventKind::File) {
        m_readyState.reset();
        m_sharedState->SetFileLoadFailed();
    }
    else {
        m_readyState.reset();
        m_sharedState->SetReloadLoadFailed();
    }
}

void AppRuntime::SetCompletion(
    bool isSuccess,
    std::function<void(bool)> callback)
{
    if (!callback) return;
    std::lock_guard<std::mutex> lock(m_completionMutex);
    m_completions.push_back({ isSuccess, std::move(callback) });
}

void AppRuntime::SendCompletions()
{
    // 整批 swap 后在锁外调用，允许 callback 重入下一任务，也隔离单个 callback 异常。
    std::deque<Completion> completions;
    {
        std::lock_guard<std::mutex> lock(m_completionMutex);
        completions.swap(m_completions);
    }
    for (auto& completion : completions) {
        try { completion.callback(completion.isSuccess); }
        catch (const std::exception& error) {
            std::cerr << "[AppRuntime] Completion failed: " << error.what() << '\n';
        }
        catch (...) {
            std::cerr << "[AppRuntime] Completion failed with an unknown exception.\n";
        }
    }
}

bool AppRuntime::CreateLoadNotice(
    LoadEventKind loadEventKind,
    bool isSucceeded,
    bool isStateSet)
{
    if (loadEventKind != LoadEventKind::File
        && loadEventKind != LoadEventKind::Reload) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_loadNoticeMutex);
    const auto ownedLoadKind = static_cast<LoadEventKind>(m_ownedLoadKind.load());
    if (ownedLoadKind != loadEventKind) {
        // 非 owner view 不需要重放每个历史终态；保留最新 payload 即可恢复最终显示，并避免停更 view 无界增长。
        m_loadNotices.clear();
    }
    m_loadNotices.push_back({ loadEventKind, isSucceeded, isStateSet });
    return true;
}

bool AppRuntime::RemoveLoadNotice(LoadNotice& loadNotice)
{
    std::lock_guard<std::mutex> lock(m_loadNoticeMutex);
    if (m_loadNotices.empty()) {
        return false;
    }
    loadNotice = m_loadNotices.front();
    m_loadNotices.pop_front();
    return true;
}

bool AppRuntime::SetOwnedLoad(LoadEventKind loadEventKind)
{
    if (loadEventKind != LoadEventKind::File
        && loadEventKind != LoadEventKind::Reload) {
        return false;
    }
    int expectedKind = static_cast<int>(LoadEventKind::None);
    const bool isOwned = m_ownedLoadKind.compare_exchange_strong(
        expectedKind,
        static_cast<int>(loadEventKind));
    if (isOwned) {
        std::lock_guard<std::mutex> lock(m_loadNoticeMutex);
        // 上一事务的广播已经结束；新 owner 不得让同 kind 的旧 notice 通过 ABA 释放新事务。
        m_loadNotices.clear();
    }
    return isOwned;
}

bool AppRuntime::SetPreparingLoadReplaced(
    const LoadEventKind loadEventKind,
    bool& isReplaced)
{
    isReplaced = false;
    if (!m_pendingLoadCommit) return true;
    if (m_pendingLoadCommit->loadKind != loadEventKind
        || !m_setLoadCancelled) {
        return false;
    }

    const auto cancellation = m_setLoadCancelled(
        m_pendingLoadCommit->transactionRevision,
        LoadCommitFailure::StaleInput);
    if (cancellation.status != LoadCommitStatus::Cancelled
        || cancellation.transactionRevision
            != m_pendingLoadCommit->transactionRevision) {
        return false;
    }

    PendingLoadCommit replaced = std::move(*m_pendingLoadCommit);
    m_pendingLoadCommit.reset();
    m_readyState.reset();
    if (m_dataManager) (void)m_dataManager->ClearLoadStage();
    SetCompletion(false, std::move(replaced.callback));
    isReplaced = true;
    return true;
}

bool AppRuntime::GetOwnedLoad(LoadEventKind loadEventKind) const
{
    return m_ownedLoadKind.load() == static_cast<int>(loadEventKind);
}

bool AppRuntime::StartViewUpdate()
{
    const std::lock_guard<std::mutex> lock(m_transitionMutex);
    if (!m_viewState || !m_viewState->StartUpdate()) return false;
    m_hasViewUpdate = true;
    return true;
}

bool AppRuntime::SetViewUpdateCommit(
    const bool isCommitted,
    UpdateFlags& pendingFlags)
{
    {
        const std::lock_guard<std::mutex> lock(m_transitionMutex);
        const bool isRetry = isCommitted && m_transitionFailure.has_value();
        if (isRetry && m_transitionRevision == (std::numeric_limits<std::uint64_t>::max)()) return false;
        if (!m_viewState || !m_viewState->SetUpdateCommit(isCommitted, pendingFlags)) return false;
        if (isRetry) {
            // 推进请求身份，使已终结候选与旧失败立即失效，而非只清查询标记。
            // 保留旧值至新候选冻结，清理重入期间接受的后续重试也须有独立代数。
            ++m_transitionRevision;
            m_hasDataRefreshNeed = true;
        }
        m_hasViewUpdate = false;
    }
    // 事务期间到达的默认保留原门铃，关闭后在完整 owner 更新恢复，锁外通知。
    if (m_hasAutoWindowReset.load()) SetDirty();
    return true;
}

void AppRuntime::SendViewUpdateFlags(
    const UpdateFlags flags) noexcept
{
    if (m_viewState) {
        m_viewState->SendUpdateFlags(flags);
    }
}

bool AppRuntime::GetCanClearRenderInput() const
{
    // 关闭新数据接纳后仍须归还已停用的输入镜像；清理不重新打开任务接纳。
    return GetIsOwnerThread() && !m_dataStage
        && m_sharedState && !m_sharedState->GetIsLoadActive();
}

bool AppRuntime::ClearRenderInput(const DataEntityId& entity) noexcept
{
    if (!GetCanClearRenderInput()) return false;
    if (!m_renderSnapshot || !m_renderSnapshot->data || m_renderSnapshot->data->self.entityId != entity) return true;
    try {
        ClearStrategies();
        m_renderSnapshot.reset();
        m_autoDisplayDefaults.reset();
        ResetRobustRangeDefaults();
        ClearDefaultTransferPlans();
        m_hasDataRefreshNeed = false;
        {
            const std::lock_guard<std::mutex> lock(m_transitionMutex);
            m_transitionFailure.reset();
        }
        m_pendingFlags = 0;
        SetDirty();
        return true;
    }
    catch (...) { return false; }
}

bool AppRuntime::SetPrimaryData(
    const DataRevisionRef& dataRevision,
    const DataBindingRevision expectedBindingRevision)
{
    if (!GetIsOwnerThread() || !m_isAccepting.load()
        || !m_dataManager || !m_sharedState
        || m_sharedState->GetIsLoadActive()
        || !GetDataRevisionRefValid(dataRevision)) {
        return false;
    }

    // 1. 所有可能失败的身份、类型与 VTK 输入检查在正式绑定提交前完成。
    const auto graph = m_dataManager->GetDataGraph();
    const auto primary = m_dataManager->GetDataBinding(graph, primaryVolumeBinding);
    if ((primary ? primary->revision : 0) != expectedBindingRevision) return false;
    const auto data = m_dataManager->GetData(graph, dataRevision);
    const auto* payload = data
        ? dynamic_cast<const ImageGrid3DPayload*>(data->payload.get()) : nullptr;
    if (!graph.view || !payload || !payload->GetValid()
        || payload->GetComponentCount() != 1) return false;
    const auto facets = graph.view->GetDataFacets(data->type);
    if (std::find(facets.begin(), facets.end(), DataFacets::scalarGrid3D)
        == facets.end()) return false;
    const auto candidate = m_dataManager->GetImageGrid(graph, dataRevision);
    if (!candidate || !candidate->image
        || !candidate->image->GetScalarPointer()) return false;
    if (primary && primary->target == dataRevision) return true;

    DataTransaction transaction;
    transaction.bindings.push_back(DataBindingUpdate{
        std::string(primaryVolumeBinding), expectedBindingRevision, true,
        primary ? primary->target : std::optional<DataRevisionRef>{}, dataRevision });
    const auto result = m_dataManager->SetDataCommit(std::move(transaction));
    if (result.status != DataCommitStatus::Succeeded) return false;

    // 2. observer 可重入选择/加载/Stop；重新读取真源，不用旧候选覆盖新的选择。
    // 绑定已提交，后续展示失败不能把正式事务反报为失败。
    if (m_isAccepting.load()) {
        const auto latestGraph = m_dataManager->GetDataGraph();
        const auto latest = m_dataManager->GetDataBinding(latestGraph, primaryVolumeBinding);
        const auto current = latest && latest->target
            ? m_dataManager->GetData(latestGraph, *latest->target) : nullptr;
        const auto* currentPayload = current
            ? dynamic_cast<const ImageGrid3DPayload*>(current->payload.get()) : nullptr;
        if (latest && currentPayload) {
            DataReadyState ready;
            ready.dataRevision = current->self;
            ready.bindingRevision = latest->revision;
            ready.scalarRange = currentPayload->GetScalarRange();
            ready.spacing = currentPayload->GetGeometry().spacing;
            ready.cursorWorld = m_sharedState->GetCursorWorld();
            m_sharedState->SetImageDataReady(ready);
        }
    }
    return true;
}

bool AppRuntime::SendSessionUpdate(
    const AppSessionUpdate& update)
{
    const bool hasSpacing = update.spacing.has_value();
    const bool hasCursor = update.cursorWorld.has_value();
    if (!m_sharedState || (!hasSpacing && !hasCursor)) {
        return false;
    }
    if (hasSpacing
        && std::any_of(
            update.spacing->begin(), update.spacing->end(),
            [](const double value) {
                return !std::isfinite(value) || value <= 0.0;
            })) {
        return false;
    }
    const int cursorAxis = static_cast<int>(update.cursorAxis);
    if (hasCursor
        && (cursorAxis < -1 || cursorAxis > 2
            || std::any_of(
                update.cursorWorld->begin(), update.cursorWorld->end(),
                [](const double value) {
                    return !std::isfinite(value);
                }))) {
        return false;
    }

    const auto oldSpacing = m_sharedState->GetSpacing();
    const auto oldCursor = m_sharedState->GetCursorWorld();
    const int oldAxis = m_sharedState->GetCursorAxis();
    if (!m_sharedState->StartViewUpdate()) return false;

    bool isUpdated = true;
    if (hasSpacing) {
        isUpdated = SetSpacing(
            (*update.spacing)[0],
            (*update.spacing)[1],
            (*update.spacing)[2]);
    }
    if (isUpdated && hasCursor) {
        isUpdated = SetCursorState(
            *update.cursorWorld, update.cursorAxis);
    }

    UpdateFlags pendingFlags = UpdateFlags::None;
    if (isUpdated && m_sharedState->SetViewUpdateCommit(
            true, pendingFlags)) {
        m_sharedState->SendViewUpdateFlags(pendingFlags);
        return true;
    }

    bool isRestored = true;
    if (hasSpacing) {
        isRestored = SetSpacing(
            oldSpacing[0], oldSpacing[1], oldSpacing[2]);
    }
    if (hasCursor) {
        const AppCursorAxis axis = oldAxis >= -1 && oldAxis <= 2
            ? static_cast<AppCursorAxis>(oldAxis)
            : AppCursorAxis::Free;
        isRestored = SetCursorState(oldCursor, axis) && isRestored;
    }
    UpdateFlags droppedFlags = UpdateFlags::None;
    const bool isClosed = m_sharedState->SetViewUpdateCommit(
        false, droppedFlags);
    if (isClosed) {
        m_sharedState->SendViewUpdateFlags(droppedFlags);
    }
    if (!isRestored || !isClosed) {
        std::cerr << "[AppRuntime] Session update rollback failed.\n";
    }
    return false;
}

bool AppRuntime::ResetOwnedLoad(LoadEventKind loadEventKind)
{
    int expectedKind = static_cast<int>(loadEventKind);
    return m_ownedLoadKind.compare_exchange_strong(
        expectedKind,
        static_cast<int>(LoadEventKind::None));
}

void AppRuntime::ClearStoppedOwnedLoad()
{
    const auto kind = static_cast<LoadEventKind>(
        m_ownedLoadKind.exchange(static_cast<int>(LoadEventKind::None)));
    if (kind == LoadEventKind::None) return;
    if (m_dataManager) m_dataManager->ClearLoadStage();
    m_readyState.reset();
    if (!m_sharedState) return;
    if (kind == LoadEventKind::Reload && m_sharedState->GetReloadLoadState() == LoadState::Loading)
        m_sharedState->SetReloadLoadFailed();
    else if (kind == LoadEventKind::File && m_sharedState->GetFileLoadState() == LoadState::Loading)
        m_sharedState->SetFileLoadFailed();
    (void)m_sharedState->ResetLoad(kind);
}

void AppRuntime::SetDataRefresh()
{
    // 状态发布线程只置结构重建门铃，不在回调栈内修改渲染管线。
    m_hasDataRefreshNeed = true;
}

// ─────────────────────────────────────────────────────────────────────
// 私有辅助
// ─────────────────────────────────────────────────────────────────────
bool AppRuntime::GetStageCurrent(const DataStage& stage) const
{
    std::lock_guard<std::mutex> lock(m_transitionMutex);
    if (stage.transitionRevision != m_transitionRevision
        || stage.mode != static_cast<VizMode>(m_pendingVizModeInt.load())) return false;
    // 只比较候选实际依赖的生产参数；颜色、游标等增量不会取消 CPU 产品。
    const bool isIsoMode = stage.mode == VizMode::IsoSurface
        || stage.mode == VizMode::CompositeIsoSurface;
    return (isIsoMode
            ? stage.nextParams.isoQuality == GetTargetIsoQuality()
            : stage.nextParams.volumeQuality == GetTargetQuality())
        && stage.nextParams.isDenoiseOn == GetDenoiseOn()
        && (stage.hasDefaultIso
            ? !m_hasExplicitIso && stage.previousIso == GetIsoThreshold()
            : stage.nextParams.isoValue == GetIsoThreshold());
}

VtkRenderInputSnapshot AppRuntime::GetPrimaryRenderInput() const {
    if(!m_dataManager)return {};
    if(auto image=m_dataManager->GetPrimaryImage())return VtkRenderInputView::FromImage(std::move(image));
    const auto graph=m_dataManager->GetDataGraph();
    const auto binding=m_dataManager->GetDataBinding(graph,primaryVolumeBinding);
    if(!binding||!binding->target)return {};
    return VtkRenderInputView::FromMesh(graph,binding,m_dataManager->GetSurfaceMesh(graph,*binding->target));
}

bool AppRuntime::GetDataStageIdentityCurrent(const DataStageIdentity& identity,
    const VtkRenderInputSnapshot& input) const
{
    // 调用方持有 m_transitionMutex；serial 标识候选尝试，转场修订区分失败后的新请求。
    // 主绑定按值另行核验，不能把同指针、同数据重绑或无关图提交当作相同请求。
    if (!m_dataStageIdentity || identity.serial != m_dataStageIdentity->serial
        || identity.transitionRevision != m_transitionRevision
        || identity.mode != static_cast<VizMode>(m_pendingVizModeInt.load())
        || !input || !input->data || identity.dataRevision != input->data->self
        || identity.binding.has_value() != input->binding.has_value()) return false;
    return !identity.binding || (identity.binding->name == input->binding->name
        && identity.binding->revision == input->binding->revision
        && identity.binding->target == input->binding->target);
}

void AppRuntime::SetTransitionFailure(const DataStageIdentity& identity,
    const DataStageStatus status)
{
    if (status != DataStageStatus::Failed && status != DataStageStatus::Cancelled) return;
    const auto input = GetPrimaryRenderInput();
    const std::lock_guard<std::mutex> lock(m_transitionMutex);
    if (GetDataStageIdentityCurrent(identity, input)) m_transitionFailure = identity;
}

bool AppRuntime::GetHasTransitionFailure() const
{
    std::optional<DataStageIdentity> failure;
    {
        const std::lock_guard<std::mutex> lock(m_transitionMutex);
        failure = m_transitionFailure;
    }
    if (!failure) return false;
    const auto input = GetPrimaryRenderInput();
    const std::lock_guard<std::mutex> lock(m_transitionMutex);
    return m_transitionFailure && m_transitionFailure->serial == failure->serial
        && GetDataStageIdentityCurrent(*failure, input);
}

DataStageStatus AppRuntime::BuildPipeline()
{
    if (!GetIsOwnerThread() || !m_dataManager) return DataStageStatus::Failed;
    // 跨 View load 事务只能由它自己的 coordinator 准备/提交；普通刷新等待它结束。
    if (m_dataStage && !m_dataStage->isRefresh) return DataStageStatus::Preparing;
    const auto snapshot = GetPrimaryRenderInput();
    if (!snapshot) return DataStageStatus::Idle;
    DataStageIdentity requested;
    {
        const std::lock_guard<std::mutex> lock(m_transitionMutex);
        requested.serial = m_dataStageIdentity ? m_dataStageIdentity->serial : 0;
        requested.transitionRevision = m_transitionRevision;
        requested.mode = static_cast<VizMode>(m_pendingVizModeInt.load());
        requested.dataRevision = snapshot->data->self;
        requested.binding = snapshot->binding;
    }
    const auto fail = [&](const DataStageStatus status) {
        if (requested.serial == 0) {
            const std::lock_guard<std::mutex> lock(m_transitionMutex);
            if (m_dataStageIdentity) return status;
            requested.serial = 1;
            m_dataStageIdentity = requested;
        }
        // 新请求也可能在旧候选清理阶段失败，尚未创建 nextStrategy。
        // 只归属调用开始时的输入与模式；重入新尝试会使 serial/代数核验拒绝旧结果。
        SetTransitionFailure(requested, status);
        return status;
    };
    if (m_dataStage && (m_dataStage->status == DataStageStatus::Failed
            || m_dataStage->status == DataStageStatus::Cancelled
            || !GetSameInput(m_dataStage->nextSnapshot, snapshot)
            || !GetStageCurrent(*m_dataStage))) {
        if (!ClearDataStage(m_dataStage->transactionRevision)) return fail(DataStageStatus::Failed);
    }
    std::uint64_t revision = m_dataStage ? m_dataStage->transactionRevision : 0;
    if (!m_dataStage) {
        if (m_nextLoadTransactionRevision == (std::numeric_limits<std::uint64_t>::max)()) {
            return fail(DataStageStatus::Failed);
        }
        revision = ++m_nextLoadTransactionRevision;
        const auto started = StartDataStage(snapshot, revision, {}, true);
        if (!m_dataStage) return fail(started);
    }
    const auto identity = m_dataStage->identity;
    const auto ready = SetDataStageReady(snapshot, revision);
    if (ready == DataStageStatus::Preparing) return ready;
    if (ready != DataStageStatus::Ready || !SetViewStage(snapshot, revision)) {
        if (m_dataStage && m_dataStage->identity.serial == identity.serial) {
            if (ready == DataStageStatus::Ready) m_dataStage->status = DataStageStatus::Failed;
            (void)ClearDataStage(revision);
        }
        const auto terminal = ready == DataStageStatus::Cancelled ? ready : DataStageStatus::Failed;
        return fail(terminal);
    }
    SetDataStageComplete(revision);
    return DataStageStatus::Ready;
}

std::optional<double> AppRuntime::GetAutoDisplayIso(const VtkRenderInputSnapshot& snapshot) const
{
    return m_autoDisplayDefaults && m_autoDisplayDefaults->hasResult
        && GetSameInput(m_autoDisplayDefaults->snapshot, snapshot)
        ? m_autoDisplayDefaults->isoValue : std::nullopt;
}

std::optional<double> AppRuntime::GetAutomaticIsoDefault(
    const VtkRenderInputSnapshot& snapshot,
    const std::array<double, 2>& scalarRange) const
{
    if (const auto iso = GetAutoDisplayIso(snapshot)) return iso;
    if (!std::isfinite(scalarRange[0]) || !std::isfinite(scalarRange[1])
        || scalarRange[1] < scalarRange[0]) {
        return std::nullopt;
    }
    // 无可靠双峰时的共享回退；执行者17 的单峰/无峰中位数规则在此统一生效，
    // 数据提交与“自动 ISO”请求自动跟随同一来源。
    return scalarRange[0] * 0.5 + scalarRange[1] * 0.5;
}

void AppRuntime::StartAutoDisplayDefaults() noexcept
{
    if (!m_isAccepting.load() || !m_autoDisplayDefaults
        || m_autoDisplayDefaults->hasResult || m_autoDisplayDefaults->task) return;
    try {
        auto& defaults = *m_autoDisplayDefaults;
        const auto payload = std::dynamic_pointer_cast<const ImageGrid3DPayload>(defaults.snapshot->data->payload);
        const auto admission = m_histogram->StartAutoIso(defaults.snapshot->data->self, payload,
            [this](RenderLaneWork work) {
                // 复用通用后台 lane；统计绝不占用 load/render 的 worker 或提交槽。
                // 完成时把本视图标脏并通知宿主：否则界面已空闲时不会再有 owner
                // tick，迟到的默认值永远不会被应用。
                auto inner = std::make_shared<RenderLaneWork>(std::move(work));
                RenderLaneWork wrapped([this, inner](TaskStopToken token) {
                    bool isOk = true;
                    try { (*inner)(token); }
                    catch (const std::exception& error) {
                        std::cerr << "[AutoIso] worker exception: " << error.what() << '\n';
                        isOk = false;
                    }
                    catch (...) {
                        std::cerr << "[AutoIso] worker exception: unknown\n";
                        isOk = false;
                    }
                    // SetDirty 只写 atomic 并投递宿主队列，可由 worker 线程调用；
                    // AppRuntime 析构时先停并 join m_taskExecutor（声明顺序在
                    // m_viewState 之前，见 AppRuntime.h:464），本 lambda 不会
                    // 在析构后的成员上运行。
                    SetDirty();
                    return isOk;
                });
                return m_taskExecutor->SendTask(std::move(wrapped), LoadEventKind::None);
            }, defaults.task);
        if (admission == TaskAdmissionResult::Accepted || admission == TaskAdmissionResult::QueueFull) return;
        defaults.hasResult = true;
        defaults.needsApply = false;
        if (admission != TaskAdmissionResult::Stopping)
            std::cerr << "[AutoIso] 自动峰值不可用，沿用范围中点: statistics task unavailable\n";
    } catch (...) {
        m_autoDisplayDefaults->hasResult = true;
        m_autoDisplayDefaults->needsApply = false;
        std::cerr << "[AutoIso] 自动峰值不可用，沿用范围中点: statistics task unavailable\n";
    }
}

void AppRuntime::SendAutoDisplayDefaults()
{
    // 视图可能直接以已发布数据创建（没有自己的提交事务）：此时也要为当前
    // renderSnapshot 建立候选容器，否则迟到的默认值任务永远不会启动。
    // 口径与 SetDataStageComplete 一致：非图像快照（纯网格）不建候选，
    // 否则网格提交后在下一个 tick 会把刚清掉的候选又建回来并尝试峰值估计。
    if (!m_autoDisplayDefaults && m_renderSnapshot && m_renderSnapshot->image
        && m_isAccepting.load()) {
        m_autoDisplayDefaults = AutoDisplayDefaults{m_renderSnapshot};
        m_autoDefaultsCancelRetries = 0;
    }
    if (!m_isAccepting.load() || !m_autoDisplayDefaults) return;
    // 数据阶段进行中不应用也不销毁候选默认值：提交时按新快照接管/保留，
    // 避免每次布局或模式刷新都取消正在进行的峰值估计（大数据上永远算不完）。
    if (m_dataStage) return;
    if (m_hasAutoWindowReset.exchange(false)) m_autoDisplayDefaults->needsApply = true;
    const auto snapshot = m_autoDisplayDefaults->snapshot;
    const auto sharedSource = m_sharedState->GetDataRevision();
    if (!GetSameInput(snapshot, m_renderSnapshot)
        || (GetDataRevisionRefValid(sharedSource) && sharedSource != snapshot->data->self)) {
        m_autoDisplayDefaults.reset();
        return;
    }
    StartAutoDisplayDefaults();
    if (!m_autoDisplayDefaults->hasResult) {
        if (!m_autoDisplayDefaults->task) return;
        const auto result = m_autoDisplayDefaults->task->GetResult();
        if (!result) return;
        if (result->isCancelled) {
            // 统计被取消（会话重建/换源）：只在输入未变且仍接受时有限次重试，
            // 持续取消时不再自我唤醒，避免空转。
            m_autoDisplayDefaults->task.reset();
            m_autoDisplayDefaults->needsApply = true;
            if (m_isAccepting.load() && GetSameInput(snapshot, m_renderSnapshot)
                && m_autoDefaultsCancelRetries < 3) {
                ++m_autoDefaultsCancelRetries;
                if (m_onWorkAvailable) m_onWorkAvailable();
            }
            else {
                m_autoDisplayDefaults->hasResult = true;
                m_autoDisplayDefaults->needsApply = false;
                std::cerr << "[AutoIso] 自动峰值重试耗尽 reason=cancelled retries="
                          << m_autoDefaultsCancelRetries << "，沿用范围中点\n";
            }
            return;
        }
        m_autoDefaultsCancelRetries = 0;
        m_autoDisplayDefaults->hasResult = true;
        m_autoDisplayDefaults->isoValue = result->isoValue;
        m_autoDisplayDefaults->backgroundValue = result->backgroundValue;
        m_autoDisplayDefaults->materialValue = result->materialValue;
        m_autoDisplayDefaults->task.reset();
    }
    // 其他数据事务仍可使用原候选参数；迟到默认不使它失效或重启。
    if (!m_autoDisplayDefaults->needsApply) return;
    const std::lock_guard<std::mutex> lock(m_transitionMutex);
    if (m_hasViewUpdate) {
        // 视图更新在途：只置位，由 SetViewUpdateCommit 在更新结束后统一
        // SetDirty 再应用；不在锁内回调宿主，也不每个 tick 自我唤醒。
        m_hasAutoWindowReset = true;
        return;
    }
    m_autoDisplayDefaults->needsApply = false;
    const auto iso = m_autoDisplayDefaults->isoValue;
    if (!iso) return; // 失败有意保留提交时的范围中点；worker 已记录诊断。
    if (!m_hasExplicitIso && m_isoSource == snapshot->data->self
        && (m_currentMode == VizMode::IsoSurface || m_currentMode == VizMode::CompositeIsoSurface))
        m_viewState->SetIsoValue(*iso);
    if (!m_isAccepting.load() || !GetSameInput(snapshot, m_renderSnapshot)) {
        // 输入已变化：这一轮结果不再属于当前输入，丢弃而不是重试。
        m_autoDisplayDefaults.reset();
        return;
    }
    // 晚到峰值按字段来源更新：只有仍为“自动”的字段允许被替换；
    // 调用方或用户已给出的字段保持不动。
    if (m_viewState->GetWindowLevelMode() == WindowLevelMode::Auto) {
        if (m_autoDisplayDefaults->backgroundValue
            && m_autoDisplayDefaults->materialValue) {
            if (const auto peakLevel = MakePeakWindowLevel(
                    *m_autoDisplayDefaults->backgroundValue,
                    *m_autoDisplayDefaults->materialValue,
                    GetViewportBackgroundFraction())) {
                auto windowLevel = m_viewState->GetWindowLevel();
                bool changed = false;
                if (m_viewState->GetWindowWidthSource() == WindowFieldSource::Auto) {
                    windowLevel.windowWidth = peakLevel->windowWidth;
                    changed = true;
                }
                if (m_viewState->GetWindowCenterSource() == WindowFieldSource::Auto) {
                    windowLevel.windowCenter = *iso;
                    changed = true;
                }
                if (changed) (void)m_viewState->SetAutoWindowLevel(windowLevel);
            }
        } else {
            auto windowLevel = m_viewState->GetWindowLevel();
            if (m_viewState->GetWindowCenterSource() == WindowFieldSource::Auto) {
                windowLevel.windowCenter = *iso;
                (void)m_viewState->SetAutoWindowLevel(windowLevel);
            }
        }
    }
}

bool AppRuntime::GetSameInputIdentity(
    const TransferInputIdentity& identity,
    const VtkRenderInputSnapshot& snapshot)
{
    if (!snapshot || !snapshot->data || identity.data != snapshot->data->self
        || identity.binding.has_value() != snapshot->binding.has_value()) {
        return false;
    }
    return !identity.binding
        || (identity.binding->name == snapshot->binding->name
            && identity.binding->revision == snapshot->binding->revision
            && identity.binding->target == snapshot->binding->target);
}

std::optional<AppRuntime::DefaultTransferPlan> AppRuntime::GetDefaultTransferPlan(
    const VtkRenderInputSnapshot& snapshot) const
{
    const std::lock_guard<std::mutex> lock(m_defaultTransferPlanMutex);
    const auto plan = std::find_if(
        m_defaultTransferPlans.begin(), m_defaultTransferPlans.end(),
        [&](const DefaultTransferPlan& entry) {
            return GetSameInputIdentity(entry.input, snapshot);
        });
    return plan != m_defaultTransferPlans.end()
        ? std::optional<DefaultTransferPlan>(*plan) : std::nullopt;
}

void AppRuntime::SetDefaultTransferPlan(
    const VtkRenderInputSnapshot& snapshot,
    const VolumeTransferFunction& function)
{
    if (!snapshot || !snapshot->data) return;
    const std::lock_guard<std::mutex> lock(m_defaultTransferPlanMutex);
    const TransferInputIdentity input{ snapshot->data->self, snapshot->binding };
    const auto plan = std::find_if(
        m_defaultTransferPlans.begin(), m_defaultTransferPlans.end(),
        [&](const DefaultTransferPlan& entry) {
            return GetSameInputIdentity(entry.input, snapshot);
        });
    if (plan != m_defaultTransferPlans.end()) {
        plan->input = input;
        plan->function = function;
        return;
    }
    // 新候选准备期间仍须保留已提交输入的迟到应用计划。
    constexpr std::size_t planLimit = 2;
    if (m_defaultTransferPlans.size() >= planLimit)
        m_defaultTransferPlans.erase(m_defaultTransferPlans.begin());
    m_defaultTransferPlans.push_back(
        DefaultTransferPlan{ input, function });
}

void AppRuntime::RemoveDefaultTransferPlan(
    const VtkRenderInputSnapshot& snapshot)
{
    const std::lock_guard<std::mutex> lock(m_defaultTransferPlanMutex);
    m_defaultTransferPlans.erase(
        std::remove_if(
            m_defaultTransferPlans.begin(), m_defaultTransferPlans.end(),
            [&](const DefaultTransferPlan& entry) {
                return GetSameInputIdentity(entry.input, snapshot);
            }),
        m_defaultTransferPlans.end());
}

void AppRuntime::ClearDefaultTransferPlans() noexcept
{
    const std::lock_guard<std::mutex> lock(m_defaultTransferPlanMutex);
    m_defaultTransferPlans.clear();
}

std::optional<RobustScalarRange> AppRuntime::GetReadyRobustRange(
    const VtkRenderInputSnapshot& snapshot) const
{
    if (!snapshot || !snapshot->data) return std::nullopt;
    const std::lock_guard<std::mutex> lock(m_robustRangeMutex);
    const auto data = snapshot->data->self;
    if (m_robustRange && m_robustRange->data == data
        && m_robustRange->hasResult && m_robustRange->result) {
        return m_robustRange->result;
    }
    for (const auto& entry : m_robustRangeCache) {
        if (entry.data == data) return entry.range;
    }
    return std::nullopt;
}

void AppRuntime::CacheRobustRangeLocked(
    const DataRevisionRef& data,
    const RobustScalarRange& range)
{
    const auto found = std::find_if(
        m_robustRangeCache.begin(), m_robustRangeCache.end(),
        [&](const CachedRobustRange& entry) { return entry.data == data; });
    if (found != m_robustRangeCache.end()) {
        found->range = range;
        return;
    }
    constexpr std::size_t cacheLimit = 4;
    if (m_robustRangeCache.size() >= cacheLimit)
        m_robustRangeCache.erase(m_robustRangeCache.begin());
    m_robustRangeCache.push_back(CachedRobustRange{ data, range });
}

void AppRuntime::ResetRobustRangeDefaults() noexcept
{
    const std::lock_guard<std::mutex> lock(m_robustRangeMutex);
    ResetRobustRangeDefaultsLocked();
    // 停止或清空显示输入后不再保留历史结果与诊断。
    m_robustRangeCache.clear();
    m_robustRangeDiagnostic.clear();
}

void AppRuntime::ResetRobustRangeDefaultsLocked() noexcept
{
    if (m_robustRange && m_robustRange->state)
        m_robustRange->state->isCancelled.store(
            true, std::memory_order_release);
    m_robustRange.reset();
}

AppRuntime::RobustRangeStart AppRuntime::StartRobustRangeEstimatorLocked(
    const VtkRenderInputSnapshot& snapshot) noexcept
{
    if (!m_isAccepting.load() || !m_robustRange || m_robustRange->hasResult
        || m_robustRange->state) return RobustRangeStart::Unavailable;
    if (!snapshot || !snapshot->data || !snapshot->image
        || m_robustRange->data != snapshot->data->self
        || !m_taskExecutor) return RobustRangeStart::Unavailable;
    const auto payload = std::dynamic_pointer_cast<const ImageGrid3DPayload>(
        snapshot->data->payload);
    const auto values = payload ? payload->GetValues() : ImageScalarBytes{};
    if (!values || !values->data()) return RobustRangeStart::Unavailable;
    const auto type = payload->GetValueType();
    // RAW Float16 在加载边界统一转成 float32 载荷（RawVolumeDataManager::
    // SetDataLoaded 分配 VTK_FLOAT 并由 SetRasScalarsF16 转换，CreateImagePayload
    // 记录 Float32），此处只防御异常载荷，避免用错误宽度读出 NaN 采样。
    if (type == ImageValueType::Unknown
        || type == ImageValueType::Float16) return RobustRangeStart::Unavailable;
    const auto components = payload->GetComponentCount();
    const auto scalarBytes = GetImageValueBytes(type);
    const auto* scalars = snapshot->image->GetPointData()
        ? snapshot->image->GetPointData()->GetScalars() : nullptr;
    if (!scalars) return RobustRangeStart::Unavailable;
    const auto tupleCount = static_cast<std::size_t>(
        scalars->GetNumberOfTuples());
    if (components == 0 || scalarBytes == 0 || tupleCount == 0
        || tupleCount > values->size() / scalarBytes / components) {
        return RobustRangeStart::Unavailable;
    }
    try {
        // 状态分配与任务构造都纳入异常回退：本函数标 noexcept，分配失败
        // 只能落到“沿用完整值域”，不能让 terminate 中止界面线程。
        auto state = std::make_shared<RobustScalarRangeState>();
        RenderLaneWork work(
            [values, type, components, tupleCount, state](TaskStopToken stop) {
                // 私有统计执行期限（ENGINEERING.core 10.3）：固定 30 s，从 worker
                // 开始执行起算；排队由既有有界 lane 与停止治理，不改 TaskStopToken。
                // 依据：700 全流程（含 4.76 GB 加载）实测 7.6 s，2M 采样 Release
                // 亚秒级，30 s 是保守的固定上限且与数据量无关。
                const auto deadline = std::chrono::steady_clock::now()
                    + std::chrono::seconds(30);
                const auto isStopped = [&] {
                    return stop.GetIsStopped()
                        || state->isCancelled.load(std::memory_order_acquire);
                };
                std::optional<RobustScalarRange> result;
                std::string message;
                try {
                    if (!isStopped()) {
                        // 与提交路径同一抽样实现；只读取不可变载荷，不触碰 VTK 对象。
                        // 超时在采样检查与最终写结果前各核一次，返回空结果。
                        result = EstimateRobustScalarRange(
                            tupleCount,
                            [&](const std::size_t index) {
                                return ReadRobustScalarRangeValue(
                                    type, values->data(), index * components);
                            },
                            isStopped, deadline);
                        if (!result && !isStopped()
                            && std::chrono::steady_clock::now() >= deadline) {
                            message = "robust range deadline";
                        }
                    }
                }
                catch (const std::exception& error) {
                    message = error.what();
                }
                catch (...) {
                    message = "robust scalar range estimation failed";
                }
                // 诊断只随结果带回；worker 与 owner 都不在界面线程写日志。
                {
                    const std::lock_guard<std::mutex> lock(state->mutex);
                    state->result = std::move(result);
                    state->message = std::move(message);
                    state->isFinished = true;
                }
                return true;
            });
        const auto admission = m_taskExecutor->SendTask(
            std::move(work), LoadEventKind::None);
        if (admission == TaskAdmissionResult::Accepted) {
            m_robustRange->state = std::move(state);
            return RobustRangeStart::Started;
        }
        // QueueFull 不保留请求：等现有任务完成通知后按同一输入重试。
        if (admission == TaskAdmissionResult::QueueFull)
            return RobustRangeStart::RetryLater;
    }
    catch (...) {
    }
    // 后台 lane 不可用时不回退到界面线程扫描，保持完整值域默认。
    return RobustRangeStart::Unavailable;
}

void AppRuntime::SendRobustRangeDefaults()
{
    const std::lock_guard<std::mutex> lock(m_robustRangeMutex);
    if (!m_isAccepting.load()) {
        ResetRobustRangeDefaultsLocked();
        return;
    }
    const auto committed = m_renderSnapshot;
    if (!committed || !committed->image) {
        ResetRobustRangeDefaultsLocked();
        return;
    }
    // 只按数据修订失效：绑定重排、切页或同数据重绑都复用后台结果。
    if (m_robustRange && m_robustRange->data != committed->data->self)
        ResetRobustRangeDefaultsLocked();
    const auto plan = GetDefaultTransferPlan(committed);
    if (!plan) return;
    if (!m_robustRange) {
        m_robustRange = RobustRangeDefaults{};
        m_robustRange->data = committed->data->self;
    }
    auto& range = *m_robustRange;
    if (!range.hasResult) {
        if (!range.state) {
            const auto start = StartRobustRangeEstimatorLocked(committed);
            if (start == RobustRangeStart::RetryLater) return;
            if (start == RobustRangeStart::Unavailable) {
                // 同一修订的非 QueueFull 失败最多重试固定次数，耗尽后永久沿用
                // 完整值域；只在状态里记录诊断，不在界面线程写同步日志。
                constexpr int admissionFailureLimit = 3;
                if (++range.admissionFailures >= admissionFailureLimit) {
                    range.hasResult = true;
                    m_robustRangeDiagnostic =
                        "RobustRange: statistics task unavailable";
                }
                return;
            }
            if (!range.state) return;
        }
        bool isFinished = false;
        std::optional<RobustScalarRange> result;
        std::string message;
        {
            const std::lock_guard<std::mutex> lock(range.state->mutex);
            isFinished = range.state->isFinished;
            result = range.state->result;
            message = range.state->message;
        }
        if (!isFinished) return;
        range.state.reset();
        range.hasResult = true;
        range.result = std::move(result);
        if (range.result) CacheRobustRangeLocked(range.data, *range.result);
        // 值域不可分辨属于正常回退；真正失败只记录状态，不写同步日志。
        if (!range.result && !message.empty())
            m_robustRangeDiagnostic = "RobustRange: " + message;
    }
    // 数据事务期间不改展示真源；下一轮本函数会在同一输入上继续尝试。
    if (range.isApplied || !range.result || m_dataStage) return;
    if (!GetSameInput(committed, m_renderSnapshot)) return;
    // 来源标记是首要条件；数值按 IEEE 位模式精确比较，不使用 1e-9 近似。
    if (!m_viewState->GetTransferAuto()
        || !GetTransferBitsEqual(
            m_viewState->GetVolumeTransferFunction(), plan->function)) {
        return;
    }
    const auto function = GetDefaultVolumeTransfer(committed, &*range.result);
    if (!function) return;
    // 只有实际写入成功才记为已应用；SetAutoTransfer 内部对来源的拒绝不吞掉
    // 将来的自动恢复（届时仍可再次应用），也不提前结束本修订的迟到窗口。
    if (m_viewState->SetAutoTransfer(*function)) range.isApplied = true;
}

DataStageStatus AppRuntime::StartDataStage(
    const VtkRenderInputSnapshot& snapshot,
    const std::uint64_t transactionRevision,const std::optional<RenderEffectChange>& effectChange,
    const bool isRefresh)
{
    if (!GetIsOwnerThread() || transactionRevision == 0
        || !snapshot || !snapshot->GetValid()
        || !m_sharedState || !m_viewState || !m_renderer) {
        return DataStageStatus::Failed;
    }
    if (m_dataStage && m_dataStage->isRefresh && !m_dataStage->isCommitted
        && (m_dataStage->transactionRevision != transactionRevision
            || !GetSameInput(m_dataStage->nextSnapshot, snapshot))) {
        if (!ClearDataStage(m_dataStage->transactionRevision)) return DataStageStatus::Failed;
    }
    if (m_dataStage) {
        return m_dataStage->transactionRevision == transactionRevision
            && GetSameInput(m_dataStage->nextSnapshot, snapshot) && m_dataStage->effectChange==effectChange
            ? m_dataStage->status : DataStageStatus::Failed;
    }

    if(effectChange&&m_renderEffect.lock()!=effectChange->expected)return DataStageStatus::Failed;
    if(snapshot->image) {
        int dimensions[3]={};snapshot->image->GetDimensions(dimensions);
        if(dimensions[0]<=0||dimensions[1]<=0||dimensions[2]<=0||!snapshot->imageView)return DataStageStatus::Failed;
    } else if(!snapshot->meshView||snapshot->mesh->GetNumberOfPoints()==0)return DataStageStatus::Failed;

    DataStage stage;
    stage.isRefresh = isRefresh;
    stage.effectChange=effectChange;stage.oldEffect=m_renderEffect.lock();
    stage.nextEffect=effectChange?effectChange->replacement:stage.oldEffect;
    stage.oldSnapshot = m_renderSnapshot;
    stage.oldModelMatrix=m_renderModelMatrix;
    stage.nextSnapshot = snapshot;
    stage.oldStrategy = m_currentStrategy;
    stage.oldMode = m_currentMode;
    stage.oldCamera = GetCameraState();
    {
        std::lock_guard<std::mutex> lock(m_transitionMutex);
        stage.mode = static_cast<VizMode>(m_pendingVizModeInt.load());
        stage.transitionRevision = m_transitionRevision;
        stage.nextParams = GetRenderParams(UpdateFlags::All);
        stage.startTransfer = stage.nextParams.volumeTransferFunction;
        stage.startGradient = GetGradientOpacity();
        if (m_dataStageIdentity
            && m_dataStageIdentity->serial == (std::numeric_limits<std::uint64_t>::max)())
            return DataStageStatus::Failed;
        DataStageIdentity identity;
        identity.serial = m_dataStageIdentity ? m_dataStageIdentity->serial + 1 : 1;
        identity.transitionRevision = stage.transitionRevision;
        identity.dataRevision = snapshot->data->self;
        identity.binding = snapshot->binding;
        identity.mode = stage.mode;
        m_dataStageIdentity = std::move(identity);
        stage.identity = *m_dataStageIdentity;
        m_transitionFailure.reset();
    }
    const auto finish = [&](const DataStageStatus status) {
        if (isRefresh) SetTransitionFailure(stage.identity, status);
        return status;
    };
    stage.transactionRevision = transactionRevision;
    stage.status = DataStageStatus::Preparing;
    if(!stage.oldCamera.isValid)return finish(DataStageStatus::Failed);
    if(snapshot->image) {
        if(!PrimaryDataActivation::GetDataReadyState(snapshot->imageView,m_sharedState.get(),stage.readyState))return finish(DataStageStatus::Failed);
    } else {
        if(!snapshot->binding)return finish(DataStageStatus::Failed);
        stage.readyState.hasImageGeometry=false;stage.readyState.dataRevision=snapshot->data->self;
        stage.readyState.bindingRevision=snapshot->binding->revision;
        snapshot->mesh->GetCenter(stage.readyState.cursorWorld.data());
    }
    if(snapshot->image) {
    stage.nextParams.scalarRange[0] = stage.readyState.scalarRange[0];
    stage.nextParams.scalarRange[1] = stage.readyState.scalarRange[1];
    {
        std::unique_lock<std::mutex> lock(m_transitionMutex);
        if (!m_hasExplicitIso && m_isoSource != snapshot->data->self
            && (stage.mode == VizMode::IsoSurface
                || stage.mode == VizMode::CompositeIsoSurface)) {
            const auto low = stage.readyState.scalarRange[0];
            const auto high = stage.readyState.scalarRange[1];
            if (!std::isfinite(low) || !std::isfinite(high) || low > high) {
                // 失败归属核验会再次取转场锁，必须先释放当前锁。
                lock.unlock();
                return finish(DataStageStatus::Failed);
            }
            // 统计尚未完成时保持原同步默认；后台结果不进入数据准备关键路径。
            // 自动默认值与“自动 ISO”请求共用 GetAutomaticIsoDefault 的同一回退。
            stage.previousIso = stage.nextParams.isoValue;
            const auto automaticIso = GetAutomaticIsoDefault(snapshot, {low, high});
            if (!automaticIso) {
                lock.unlock();
                return finish(DataStageStatus::Failed);
            }
            stage.nextParams.isoValue = *automaticIso;
            stage.hasDefaultIso = true;
        }
    }
    stage.nextParams.cursor = stage.readyState.cursorWorld;
    stage.nextParams.cursorRaw = stage.readyState.cursorWorld;
    stage.nextParams.cursorAxis = -1;
    const bool hasColorTransfer =
        !stage.nextParams.volumeTransferFunction.colorNodes.empty();
    const bool hasOpacityTransfer =
        !stage.nextParams.volumeTransferFunction.opacityNodes.empty();
    // 同源重载保留用户显式节点（按新值域校验）；真正的换源才使用按新数据
    // 计算的默认节点，并在提交时决定是否覆盖（加载期间的显式编辑仍然保留）。
    const bool isNewSource = m_autoDisplayDefaults
        && !GetSameSourceIdentity(m_autoDisplayDefaults->snapshot, snapshot);
    if (m_viewState->GetTransferAuto() || isNewSource) {
        // 值域不在界面线程扫描：同一输入已完成的后台结果直接复用，否则先用
        // 完整值域完成提交，稳健值域由 SendRobustRangeDefaults 迟到替换。
        const auto robustRange = GetReadyRobustRange(snapshot);
        const auto function = GetDefaultVolumeTransfer(
            snapshot, robustRange ? &*robustRange : nullptr);
        if (!function) return finish(DataStageStatus::Failed);
        stage.nextParams.volumeTransferFunction = *function;
        stage.hasDefaultTransfer = true;
        // 记录本次实际写入的默认值，供迟到值域核对“仍未被改写”。
        SetDefaultTransferPlan(snapshot, *function);
    }
    else if (hasColorTransfer != hasOpacityTransfer
        || !hasColorTransfer
        || !GetVolumeTransferValid(
            stage.nextParams.volumeTransferFunction)
        || !GetTransferRangeValid(
            stage.nextParams.volumeTransferFunction,
            stage.readyState.scalarRange)) {
        return finish(DataStageStatus::Failed);
    }
    else {
        // 显式节点不是默认派生值，后台值域不得替换。
        RemoveDefaultTransferPlan(snapshot);
    }
    const auto autoWindowLevel = GetAutoDisplayWindowLevel(
        snapshot, stage.readyState.scalarRange);
    if (!autoWindowLevel) return finish(DataStageStatus::Failed);
    stage.autoWindowLevel = *autoWindowLevel;
    // 峰映射已按背景/材料确定窗位；只有回退全范围时才用自动 ISO 作为窗位。
    const bool peakBased = m_autoDisplayDefaults && m_autoDisplayDefaults->hasResult
        && GetSameInput(m_autoDisplayDefaults->snapshot, snapshot)
        && m_autoDisplayDefaults->backgroundValue
        && m_autoDisplayDefaults->materialValue;
    if (!peakBased) {
        if (const auto iso = GetAutoDisplayIso(snapshot))
            stage.autoWindowLevel.windowCenter = *iso;
    }
    if (m_viewState->GetWindowLevelMode()
        == WindowLevelMode::Auto) {
        stage.nextParams.windowLevel = stage.autoWindowLevel;
    }

    }
    const auto effect = stage.nextEffect;
    if (stage.oldStrategy && effect
        && (!stage.oldSnapshot || !stage.oldSnapshot->data
            || stage.oldSnapshot->data->self != snapshot->data->self)) {
        const auto effectState =
            GetStrategyEffectState(stage.oldStrategy.get());
        // 只等待“已渲染、待提交”的 effect 事务：它下一帧就会推进。
        // 尚未渲染的 Staged 事务在换源期间拿不到帧（Pending 的数据阶段不做绘制），
        // 继续等待会与绘制互锁；让换源完成，effect 随新策略重建 binding。
        if (effectState.status == RenderInternal::EffectStatus::Ready
            && effectState.stagedRevision != 0) {
            return DataStageStatus::Preparing;
        }
    }

    try {
        stage.nextStrategy = snapshot->mesh?CreateMeshRenderStrategy():CreateStrategy(stage.mode);
        if (!stage.nextStrategy || stage.nextStrategy == stage.oldStrategy)
            return finish(DataStageStatus::Failed);
        constexpr auto producerFlags = static_cast<UpdateFlags>(
            static_cast<int>(UpdateFlags::Quality)
            | static_cast<int>(UpdateFlags::Denoise)
            | static_cast<int>(UpdateFlags::IsoValue));
        if (!stage.nextStrategy->SetVisualState(
                stage.nextParams, producerFlags)
            || !stage.nextStrategy->SetRenderInputStamp({
                snapshot->data->self })
            || !stage.nextStrategy->SetInputData(
                snapshot->image?vtkSmartPointer<vtkDataObject>(snapshot->image):vtkSmartPointer<vtkDataObject>(snapshot->mesh), snapshot->validityMask)) {
            throw std::runtime_error(
                "Candidate rejected its product request.");
        }
        if (effect) {
            if (!stage.nextStrategy->AttachRenderEffect(
                    effect, RenderBindingUse::Candidate)) {
                throw std::runtime_error(
                    "Candidate render effect attach failed.");
            }
            stage.isEffectAttached = true;
        }
        m_dataStage = std::move(stage);
        return DataStageStatus::Preparing;
    }
    catch (const std::exception& error) {
        std::cerr << "[StartDataStage] Failed: "
            << error.what() << '\n';
    }
    catch (...) {
        std::cerr
            << "[StartDataStage] Failed with an unknown exception.\n";
    }
    if (stage.nextStrategy && effect && stage.isEffectAttached) {
        (void)stage.nextStrategy->DetachRenderEffect(effect.get());
    }
    return finish(DataStageStatus::Failed);
}

DataStageStatus AppRuntime::SetDataStageReady(
    const VtkRenderInputSnapshot& snapshot,
    const std::uint64_t transactionRevision)
{
    if (!GetIsOwnerThread() || !m_dataStage
        || transactionRevision == 0
        || m_dataStage->transactionRevision != transactionRevision
        || !GetSameInput(m_dataStage->nextSnapshot, snapshot)) {
        return DataStageStatus::Failed;
    }
    // 已提交候选属于事务收尾；之后到达的意图必须等待 Complete 后再生效。
    if (m_dataStage->isCommitted) return m_dataStage->status;
    if (!GetStageCurrent(*m_dataStage)) {
        const bool isRefresh = m_dataStage->isRefresh;
        const auto effectChange=m_dataStage->effectChange;
        if (!ClearDataStage(transactionRevision)) return DataStageStatus::Failed;
        // Load 只替换显示候选，保留原事务号/输入和最终 callback。
        const auto status = StartDataStage(snapshot, transactionRevision,effectChange,isRefresh);
        if (m_dataStage) m_dataStage->isRefresh = isRefresh;
        return status;
    }
    auto& stage = *m_dataStage;
    if (stage.status != DataStageStatus::Preparing) {
        return stage.status;
    }
    if (!stage.nextStrategy->SetProductCommit()) {
        const auto failed = stage.nextStrategy->GetTransitionState();
        std::cerr << "[SetDataStageReady] Product commit failed: "
            << static_cast<int>(failed.failureReason) << ' ' << failed.message << '\n';
        stage.status = DataStageStatus::Failed;
        return stage.status;
    }
    if (!GetStageCurrent(stage)) return DataStageStatus::Preparing;
    const auto productState =
        stage.nextStrategy->GetTransitionState();
    if (productState.status == RenderProductStatus::Preparing
        || productState.status == RenderProductStatus::Ready) {
        return DataStageStatus::Preparing;
    }
    if (productState.status == RenderProductStatus::Failed) {
        stage.status = DataStageStatus::Failed;
        return stage.status;
    }
    if (productState.status == RenderProductStatus::Cancelled) {
        stage.status = DataStageStatus::Cancelled;
        return stage.status;
    }

    const auto effect = stage.nextEffect;
    try {
        stage.nextStrategy->AttachRenderer(m_renderer);
        stage.isRendererAttached = true;
        constexpr int producerBits =
            static_cast<int>(UpdateFlags::Quality)
            | static_cast<int>(UpdateFlags::Denoise)
            | static_cast<int>(UpdateFlags::IsoValue);
        const auto visualFlags = static_cast<UpdateFlags>(
            static_cast<int>(UpdateFlags::All) & ~producerBits);
        if (!stage.nextStrategy->SetVisualState(
                stage.nextParams, visualFlags)) {
            throw std::runtime_error(
                "Candidate visual state was rejected.");
        }
        if (effect) {
            auto effectState = GetStrategyEffectState(stage.nextStrategy.get());
            if (effectState.status==RenderInternal::EffectStatus::Staged) {
                // Hidden iso actors skip the mapper and its shader callbacks. Draw the
                // candidate in the back buffer to validate the replay, then restore visibility.
                const bool needsVisibleProbe = stage.nextParams.material.opacity == 0.0
                    && (stage.mode == VizMode::IsoSurface || stage.mode == VizMode::CompositeIsoSurface);
                const auto probe = RunShaderProbe(m_renderWindow,
                    stage.nextStrategy.get(), stage.nextParams, needsVisibleProbe);
                if (!probe.isAvailable)
                    throw std::runtime_error("Candidate render context is unavailable.");
                if (!probe.isSucceeded)
                    throw std::runtime_error("Candidate shader render failed.");
                effectState=GetStrategyEffectState(stage.nextStrategy.get());
            }
            const bool hasNoReplay =
                effectState.status == RenderInternal::EffectStatus::Idle;
            const bool isCommitted =
                effectState.status == RenderInternal::EffectStatus::Committed;
            const bool isReadyCommitted =
                effectState.status == RenderInternal::EffectStatus::Ready
                && effectState.stagedRevision != 0
                && stage.nextStrategy->SetRenderEffectCommit(
                    effectState.stagedRevision);
            const bool isUnsupported =
                effectState.status == RenderInternal::EffectStatus::Failed
                && effectState.failureReason == RenderEffectFailure::Unsupported;
            if ((!hasNoReplay && !isCommitted && !isReadyCommitted && !isUnsupported)
                || !stage.nextStrategy->SetRenderEffectUse(
                    RenderBindingUse::Current)) {
                std::cerr << "[SetDataStageReady] Effect commit rejected: mode="
                    << static_cast<int>(stage.mode) << " status=" << static_cast<int>(effectState.status)
                    << " reason=" << static_cast<int>(effectState.failureReason)
                    << " staged=" << effectState.stagedRevision << ' ' << effectState.message << '\n';
                throw std::runtime_error(
                    "Candidate render effect commit failed.");
            }
        }
        stage.nextStrategy->DetachRendererForStage(m_renderer);
        stage.isRendererAttached = false;
        stage.isPrepared = true;
        stage.status = DataStageStatus::Ready;
        return stage.status;
    }
    catch (const std::exception& error) {
        std::cerr << "[SetDataStageReady] Failed: "
            << error.what() << '\n';
    }
    catch (...) {
        std::cerr
            << "[SetDataStageReady] Failed with an unknown exception.\n";
    }
    if (stage.isRendererAttached) {
        try {
            stage.nextStrategy->DetachRenderer(m_renderer);
        }
        catch (...) {
        }
        stage.isRendererAttached = false;
    }
    stage.status = DataStageStatus::Failed;
    return stage.status;
}

DataStageStatus AppRuntime::GetDataStageStatus(
    const std::uint64_t transactionRevision) const
{
    if (!m_dataStage
        || m_dataStage->transactionRevision != transactionRevision) {
        return DataStageStatus::Idle;
    }
    return m_dataStage->status;
}

bool AppRuntime::SetViewStage(
    const VtkRenderInputSnapshot& snapshot,
    const std::uint64_t transactionRevision)
{
    if (!GetIsOwnerThread() || !m_dataStage || !snapshot
        || !snapshot->GetValid() || m_dataStage->isCommitted
        || m_dataStage->status != DataStageStatus::Ready
        || !GetStageCurrent(*m_dataStage)
        || m_dataStage->transactionRevision != transactionRevision
        || !GetSameInput(m_dataStage->nextSnapshot, snapshot)) {
        return false;
    }

    try {
        if (!m_dataStage->nextStrategy->SetRenderInputStamp({
                snapshot->data->self })) {
            throw std::runtime_error(
                "Committed input stamp was rejected.");
        }
        {
            const std::lock_guard<std::mutex> lock(m_viewConfigMutex);
            m_dataStage->oldAppliedQuality = m_appliedQuality;
            m_dataStage->oldAppliedIsoQuality = m_appliedIsoQuality;
        }
        m_renderSnapshot = snapshot;
        SetCurrentStrategy(
            m_dataStage->nextStrategy, m_dataStage->mode, false);
        m_renderEffect=m_dataStage->nextEffect;
        m_renderModelMatrix=m_dataStage->nextParams.modelMatrix;
        {
            // 只确认本 stage 对应模式的 applied 槽；另一模式的 applied
            // 必须由该模式自己的产品提交更新，不能被这里的请求值提前写入。
            const bool isIsoStage =
                m_dataStage->mode == VizMode::IsoSurface
                || m_dataStage->mode == VizMode::CompositeIsoSurface;
            std::lock_guard<std::mutex> lock(m_viewConfigMutex);
            if (isIsoStage) {
                m_appliedIsoQuality =
                    m_dataStage->nextParams.isoQuality;
            }
            else {
                m_appliedQuality =
                    m_dataStage->nextParams.volumeQuality;
            }
        }
        SetRendererBg();
        SetPendingFlags(UpdateFlags::All);
        SetSyncNeeded();
        m_dataStage->isCommitted = true;
        return true;
    }
    catch (const std::exception& error) {
        std::cerr << "[SetViewStage] Failed: " << error.what() << '\n';
    }
    catch (...) {
        std::cerr << "[SetViewStage] Failed with an unknown exception.\n";
    }
    (void)ResetViewStage(transactionRevision);
    return false;
}

bool AppRuntime::ResetViewStage(
    const std::uint64_t transactionRevision)
{
    if (!GetIsOwnerThread() || !m_dataStage
        || m_dataStage->transactionRevision != transactionRevision) {
        return false;
    }
    auto& stage = *m_dataStage;
    const auto effect = stage.nextEffect;
    const bool isCandidateCurrent =
        m_currentStrategy == stage.nextStrategy;
    bool isReset = true;
    try {
        if (isCandidateCurrent && stage.nextStrategy && m_renderer) {
            stage.nextStrategy->DetachRenderer(m_renderer);
        }
        if (stage.nextStrategy && effect && stage.isEffectAttached) {
            isReset = stage.nextStrategy->DetachRenderEffect(
                effect.get()) && isReset;
            stage.isEffectAttached = false;
        }

        if (isCandidateCurrent) {
            m_renderEffect=stage.oldEffect;
            m_renderSnapshot = stage.oldSnapshot;
            m_renderModelMatrix=stage.oldModelMatrix;
            m_currentStrategy = stage.oldStrategy;
            m_currentMode = stage.oldMode;
            {
                const std::lock_guard<std::mutex> lock(m_viewConfigMutex);
                m_appliedQuality = stage.oldAppliedQuality;
                m_appliedIsoQuality = stage.oldAppliedIsoQuality;
            }
            if (stage.oldStrategy) {
                isReset = stage.oldStrategy->SetRenderInputStamp(
                    GetRenderInputStamp()) && isReset;
                if (stage.oldEffect) {
                    isReset = stage.oldStrategy->AttachRenderEffect(
                        stage.oldEffect, RenderBindingUse::Current) && isReset;
                }
                if (m_renderer) {
                    stage.oldStrategy->AttachRenderer(m_renderer);
                }
            }
        }
        isReset = SetCameraState(stage.oldCamera) && isReset;
    }
    catch (...) {
        isReset = false;
    }
    stage.isCommitted = false;
    SetDirty();
    return isReset;
}

bool AppRuntime::ClearDataStage(
    const std::uint64_t transactionRevision)
{
    if (!GetIsOwnerThread()) return false;
    if (!m_dataStage) return true;
    if (m_dataStage->transactionRevision != transactionRevision) {
        return false;
    }
    if (m_dataStage->isCommitted) {
        // 成功候选只能走 SetDataStageComplete；Clear 专用于失败补偿。
        return false;
    }
    if (m_currentStrategy == m_dataStage->nextStrategy) {
        return false;
    }

    // 在销毁候选之前保留实际终态；清理中的重入新请求会用新的 serial 使旧终态失效。
    if (m_dataStage->isRefresh) SetTransitionFailure(m_dataStage->identity, m_dataStage->status);

    const auto effect = m_dataStage->nextEffect;
    bool isCleared = true;
    try {
        if (m_dataStage->nextStrategy && m_renderer) {
            m_dataStage->nextStrategy->DetachRenderer(m_renderer);
        }
        if (m_dataStage->nextStrategy && effect
            && m_dataStage->isEffectAttached) {
            const auto effectState =
                GetStrategyEffectState(m_dataStage->nextStrategy.get());
            if (effectState.stagedRevision != 0) {
                isCleared = m_dataStage->nextStrategy
                    ->ClearRenderEffectStage(effectState.stagedRevision)
                    && isCleared;
            }
            isCleared = m_dataStage->nextStrategy
                ->DetachRenderEffect(effect.get()) && isCleared;
        }
    }
    catch (...) {
        isCleared = false;
    }
    if (isCleared) m_dataStage.reset();
    return isCleared;
}

void AppRuntime::SetDataStageComplete(
    const std::uint64_t transactionRevision) noexcept
{
    if (!m_dataStage || !m_dataStage->isCommitted
        || m_dataStage->transactionRevision != transactionRevision) {
        // SetViewStage 成功后到 DataManager 发布之间禁止外部改变 stage；
        // 违反该协议时已无法安全回滚，不能伪装成普通 load 失败。
        std::terminate();
    }
    if (m_setLoadCommit) {
        m_readyState = m_dataStage->readyState;
    }
    if (m_dataStage->hasDefaultIso) {
        std::lock_guard<std::mutex> lock(m_transitionMutex);
        // 记录本次提交采用的默认 ISO（与 StartDataStage 的 GetAutomaticIsoDefault 同源），
        // 供之后的“自动 ISO”重置复用，不按可能滞后的共享范围重新计算。
        m_stageDefaultIso = m_dataStage->nextParams.isoValue;
        m_stageDefaultIsoSource = m_dataStage->nextSnapshot->data->self;
        if (!m_hasExplicitIso && GetIsoThreshold() == m_dataStage->previousIso) {
            m_isoSource = m_dataStage->nextSnapshot->data->self;
            m_viewState->SetIsoValue(m_dataStage->nextParams.isoValue);
        }
    }
    if (m_dataStage->nextSnapshot->image && m_viewState
        && m_viewState->GetWindowLevelMode()
            == WindowLevelMode::Auto) {
        // 候选阶段不改展示真源；只有数据已不可逆发布后才提交自动值。
        // 若期间出现显式设置/拖拽，SetAutoWindowLevel 会保留新的 Manual 意图。
        const std::lock_guard<std::mutex> lock(m_transitionMutex);
        (void)m_viewState->SetAutoWindowLevel(m_dataStage->autoWindowLevel);
        // 正常数据提交仍执行 c722 的 Auto 重置；带参请求不跨该重置固化。
        m_viewState->SetWindowFieldSources(
            WindowFieldSource::Auto, WindowFieldSource::Auto);
    }
    if (m_dataStage->hasDefaultTransfer && m_viewState) {
        // 同源重载：SetAutoTransfer 只作用于自动来源，用户显式节点保持不变。
        // 换源：加载期间用户改过节点则保留该编辑，否则重置为新数据默认节点。
        const bool isSameSource = m_autoDisplayDefaults
            && GetSameSourceIdentity(
                m_autoDisplayDefaults->snapshot,
                m_dataStage->nextSnapshot);
        if (isSameSource) {
            (void)m_viewState->SetAutoTransfer(
                m_dataStage->nextParams.volumeTransferFunction);
        }
        else {
            const bool wasEditedDuringLoad =
                !m_viewState->GetTransferAuto()
                && !GetTransferEqual(
                    m_viewState->GetVolumeTransferFunction(),
                    m_dataStage->startTransfer);
            if (!wasEditedDuringLoad) {
                (void)m_viewState->ResetTransfer(
                    m_dataStage->nextParams.volumeTransferFunction);
            }
            // 梯度节点与灰度节点同一来源口径：换源且用户未在本轮加载期间改过时，
            // 清空为用户默认（随新数据重新推导），避免残留旧数据量纲的节点。
            if (GetGradientEqual(
                    GetGradientOpacity(), m_dataStage->startGradient)) {
                (void)SetGradientOpacity({});
            }
        }
    }
    const auto committed = m_dataStage->nextSnapshot;
    m_dataStage.reset();
    if (!committed->image || !m_isAccepting.load()) {
        m_autoDisplayDefaults.reset();
        return;
    }
    if (!m_autoDisplayDefaults || !GetSameInput(m_autoDisplayDefaults->snapshot, committed)) {
        AutoDisplayDefaults next{committed};
        // 同一底层载荷的刷新提交（布局/模式切换）保留正在进行的峰值估计；
        // 否则每次提交都会销毁任务并在统计完成前取消，大数据上永远算不出结果。
        const auto* previousPayload = m_autoDisplayDefaults
            && m_autoDisplayDefaults->snapshot
            && m_autoDisplayDefaults->snapshot->data
            ? dynamic_cast<const ImageGrid3DPayload*>(
                m_autoDisplayDefaults->snapshot->data->payload.get())
            : nullptr;
        const auto* nextPayload = committed->data
            ? dynamic_cast<const ImageGrid3DPayload*>(
                committed->data->payload.get())
            : nullptr;
        if (previousPayload && nextPayload
            && previousPayload->GetValues() == nextPayload->GetValues()) {
            next.task = std::move(m_autoDisplayDefaults->task);
            next.isoValue = m_autoDisplayDefaults->isoValue;
            next.backgroundValue = m_autoDisplayDefaults->backgroundValue;
            next.materialValue = m_autoDisplayDefaults->materialValue;
            next.hasResult = m_autoDisplayDefaults->hasResult;
        }
        m_autoDisplayDefaults = std::move(next);
        m_autoDefaultsCancelRetries = 0;
    }
    m_autoDisplayDefaults->needsApply = true;
}

std::optional<VolumeTransferFunction>
AppRuntime::GetDefaultVolumeTransfer(
    const VtkRenderInputSnapshot& snapshot,
    const RobustScalarRange* robustRange)
{
    if (!snapshot || !snapshot->image || !snapshot->data) {
        return std::nullopt;
    }

    double scalarRange[2] = {};
    snapshot->image->GetScalarRange(scalarRange);
    // 优先使用按分布估计的稳健值域，避免孤立极大值把材料推到透明区。
    // 估计由后台完成；未就绪时先用完整值域，结果迟到后再替换。
    const double rangeMin = robustRange ? robustRange->lower : scalarRange[0];
    double rangeMax = robustRange ? robustRange->upper : scalarRange[1];
    // 与 2D 窗宽窗位对齐：传递函数顶部取材料峰，而不是稳健上界。
    // 稳健上界常高于材料峰（pedal 21178 vs 62207），整段被抬到饱和后 3D 呈白色块。
    if (m_autoDisplayDefaults && m_autoDisplayDefaults->hasResult
        && GetSameInput(m_autoDisplayDefaults->snapshot, snapshot)
        && m_autoDisplayDefaults->materialValue) {
        const double materialPeak = *m_autoDisplayDefaults->materialValue;
        if (std::isfinite(materialPeak) && materialPeak > rangeMin)
            rangeMax = materialPeak;
    }
    const double rangeWidth = rangeMax - rangeMin;
    if (!std::isfinite(rangeWidth) || rangeWidth < 0.0) {
        return std::nullopt;
    }
    VolumeTransferFunction function;
    if (rangeWidth == 0.0) {
        double upperScalar = std::nextafter(
            rangeMin, std::numeric_limits<double>::infinity());
        double lowerScalar = rangeMin;
        if (!std::isfinite(upperScalar)) {
            lowerScalar = std::nextafter(
                rangeMin,
                -std::numeric_limits<double>::infinity());
            upperScalar = rangeMin;
        }
        if (!std::isfinite(lowerScalar)
            || !std::isfinite(upperScalar)
            || upperScalar <= lowerScalar) {
            return std::nullopt;
        }
        function.colorNodes = {
            { lowerScalar, 1.0, 1.0, 1.0 },
            { upperScalar, 1.0, 1.0, 1.0 }
        };
        function.opacityNodes = {
            { lowerScalar, 1.0 },
            { upperScalar, 1.0 }
        };
        return function;
    }

    // 稳健值域已经裁到材料区间，这里只需在材料内部做透明->不透明的过渡：
    // 最暗材料接近全透明，亮部保留层次；顶部不再压到全不透明，
    // 避免材料峰以上整段饱和成白色块（用户反馈的 3D 过曝）。
    constexpr std::array<double, 4> positions{
        0.0, 0.3, 0.7, 1.0
    };
    constexpr std::array<double, 4> opacities{
        0.0, 0.35, 0.65, 0.8
    };
    constexpr double defaultColor = 0.75;
    std::array<double, 4> scalars{};
    for (std::size_t index = 0; index < positions.size(); ++index) {
        scalars[index] = index == 0 ? rangeMin
            : index + 1 == positions.size() ? rangeMax
            : rangeMin + positions[index] * rangeWidth;
        if (!std::isfinite(scalars[index])) return std::nullopt;
    }
    // 背景噪声带：只把 (rangeMin, 噪声带上界) 置透明，材料段的节点位置与
    // 不透明度保持不变——首节点移到噪声带上界；若原 30% 节点落在带内，
    // 按 30:70 的比例在噪声带上界与 70% 节点之间重排，保持斜坡连续。
    if (robustRange && robustRange->hasNoiseBand) {
        const double noiseUpper = robustRange->noiseUpper;
        if (noiseUpper > rangeMin && noiseUpper < scalars[2]) {
            if (scalars[1] <= noiseUpper) {
                scalars[1] = noiseUpper
                    + (scalars[2] - noiseUpper)
                        * (positions[1] / positions[2]);
            }
            scalars[0] = noiseUpper;
        }
    }
    const bool hasDistinctScalars = std::adjacent_find(
        scalars.begin(), scalars.end(),
        [](const double left, const double right) {
            return right <= left;
        }) == scalars.end();
    if (!hasDistinctScalars) {
        function.colorNodes = {
            { rangeMin, defaultColor, defaultColor, defaultColor },
            { rangeMax, defaultColor, defaultColor, defaultColor }
        };
        function.opacityNodes = {
            { rangeMin, 0.0 },
            { rangeMax, 1.0 }
        };
        return function;
    }

    function.colorNodes.reserve(positions.size());
    function.opacityNodes.reserve(positions.size());
    for (std::size_t index = 0; index < positions.size(); ++index) {
        function.colorNodes.push_back({
            scalars[index], defaultColor, defaultColor, defaultColor });
        function.opacityNodes.push_back({
            scalars[index], opacities[index] });
    }
    return function;
}

double AppRuntime::GetRenderRate(
    const bool isInteracting) const noexcept
{
    constexpr double staticRate = 0.001;
    constexpr double fastRate = 15.0;
    return isInteracting ? fastRate : staticRate;
}

bool AppRuntime::SetStrategyState()
{
    bool isExpected = true;
    // CAS 同时领取并清掉同步闸门；没有外部请求时无需进入策略计算。
    if (!m_hasSyncNeed.compare_exchange_strong(isExpected, false)) {
        return true;
    }
    // 当前无 Strategy 时位图仍保留；只有后续再次置同步闸门才会消费。
    if (!m_currentStrategy) return true;

    // 用 exchange(0) 取走当前整包增量标志，相当于把这一帧前累计的状态改动做一次原子快照。
    // 后续新来的事件会写入新的 m_pendingFlags，留到下一帧继续消费，不会和本次同步互相覆盖。
    int flagsInt = m_pendingFlags.exchange(0);
    UpdateFlags flags = static_cast<UpdateFlags>(flagsInt);

    if (flags == UpdateFlags::None) {
        // CAS 已领取旧门铃；此处不能再次写 false，否则会覆盖 exchange
        // 之后由并发状态请求置起的新门铃，留下永不消费的 pending flags。
        return true;
    }

    // 刷新率只跟随通用交互生命周期，不参与质量档或 producer 选择。
    const double oldDesiredRate = m_renderWindow
        ? m_renderWindow->GetDesiredUpdateRate() : 0.0;
    if ((flags & (UpdateFlags::RenderRate | UpdateFlags::Quality))
            != UpdateFlags::None
        && m_renderWindow && !m_renderServices->isHostDriven) {
        const bool isInteracting = m_sharedState->GetIsInteracting();
        m_renderWindow->SetDesiredUpdateRate(
            GetRenderRate(isInteracting));
    }
    // RenderRate 继续透传给 Strategy，使屏幕采样与慢速 LOD
    // 提交都能观察交互边界；它不直接更换 mapper input。

    const bool hasBackgroundChanged =
        (flags & UpdateFlags::Background) != UpdateFlags::None;
    const UpdateFlags strategyFlags = static_cast<UpdateFlags>(
        static_cast<int>(flags)
        & ~static_cast<int>(UpdateFlags::Background));

    RenderParams params;
    bool isVisualSet = true;
    try {
        if (strategyFlags != UpdateFlags::None) {
            params = GetRenderParams(strategyFlags);
            isVisualSet = m_currentStrategy->SetVisualState(
                params, strategyFlags);
            if (isVisualSet
                && (strategyFlags
                    & (UpdateFlags::Cursor | UpdateFlags::Transform))
                    != UpdateFlags::None) {
                FeatureOverlayState overlayState;
                overlayState.cursor = params.cursor;
                overlayState.modelToWorld = params.modelMatrix;
                for (auto& overlay : m_overlays) {
                    overlay->SetOverlayState(overlayState);
                }
            }
            // 等值面阈值更新后若相机仍停在退化尺度（历史空面适配），用体数据
            // 范围恢复；正常缩放不会触发。避免后到的 ISO 变化继续留下黑屏。
            if (isVisualSet
                && (strategyFlags & UpdateFlags::IsoValue) != UpdateFlags::None
                && m_currentMode && m_renderer
                && (*m_currentMode == VizMode::IsoSurface
                    || *m_currentMode == VizMode::CompositeIsoSurface)
                && m_renderSnapshot
                && (m_renderSnapshot->image || m_renderSnapshot->mesh)) {
                double bounds[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
                if (m_renderSnapshot->image)
                    m_renderSnapshot->image->GetBounds(bounds);
                else
                    m_renderSnapshot->mesh->GetBounds(bounds);
                const double dx = bounds[1] - bounds[0];
                const double dy = bounds[3] - bounds[2];
                const double dz = bounds[5] - bounds[4];
                const double diagonal = std::sqrt(dx * dx + dy * dy + dz * dz);
                auto* camera = m_renderer->GetActiveCamera();
                if (camera && diagonal > 0.0) {
                    constexpr double pi = 3.14159265358979323846;
                    const double framed = camera->GetParallelProjection()
                        ? 2.0 * camera->GetParallelScale()
                        : 2.0 * camera->GetDistance()
                            * std::tan(camera->GetViewAngle() * pi / 360.0);
                    // 裁剪范围也要覆盖数据 bounds：产品替换后取景尺度可能正常，
                    // 但 clip 仍锁在初始碎片深度，主体会被裁掉。当前 clip 已覆盖
                    // 时不改，用户/回滚设置的裁剪范围保持原值。
                    if (!(framed > diagonal * 0.05)) {
                        m_renderer->ResetCamera(bounds);
                        m_renderer->ResetCameraClippingRange(bounds);
                    }
                    else if (!ClipCoversBounds(bounds)) {
                        // 只重算裁剪范围，不移动相机位置/焦点。
                        m_renderer->ResetCameraClippingRange(bounds);
                    }
                }
            }
        }
    }
    catch (...) {
        // 外部策略/overlay 抛错等同于准备失败；下面归还已领取 flags，恢复失败也可重试。
        isVisualSet = false;
    }
    if (!isVisualSet) {
        if (m_renderWindow && !m_renderServices->isHostDriven) {
            m_renderWindow->SetDesiredUpdateRate(oldDesiredRate);
        }
        bool hasNewQuality = false;
        if ((strategyFlags & UpdateFlags::Quality)
            != UpdateFlags::None) {
            std::lock_guard<std::mutex> lock(m_viewConfigMutex);
            const bool isIsoMode = m_currentMode
                && (*m_currentMode == VizMode::IsoSurface
                    || *m_currentMode == VizMode::CompositeIsoSurface);
            if (isIsoMode) {
                if (m_requestedIsoQuality == params.isoQuality) {
                    m_requestedIsoQuality = m_appliedIsoQuality;
                }
                else {
                    hasNewQuality = true;
                }
            }
            else if (m_requestedQuality == params.volumeQuality) {
                m_requestedQuality = m_appliedQuality;
            }
            else {
                hasNewQuality = true;
            }
        }
        // 当前失败的 Quality 不重试；失败期间到达的更新必须保留。
        UpdateFlags retryFlags = static_cast<UpdateFlags>(
            static_cast<int>(flags)
            & ~static_cast<int>(UpdateFlags::Quality));
        if (hasNewQuality) {
            retryFlags = retryFlags | UpdateFlags::Quality;
        }
        if (retryFlags != UpdateFlags::None) {
            m_pendingFlags.fetch_or(static_cast<int>(retryFlags));
            m_hasSyncNeed = true;
        }
        return false;
    }
    if ((strategyFlags & UpdateFlags::Quality)
        != UpdateFlags::None) {
        const auto transition =
            m_currentStrategy->GetTransitionState();
        if (transition.status == RenderProductStatus::Idle
            || transition.status == RenderProductStatus::Active) {
            bool hasNewQuality = false;
            std::lock_guard<std::mutex> lock(m_viewConfigMutex);
            const bool isIsoMode = m_currentMode
                && (*m_currentMode == VizMode::IsoSurface
                    || *m_currentMode == VizMode::CompositeIsoSurface);
            // 同步策略立即更新；异步策略的 Preparing 只接纳 requested，
            // applied 由后续 owner commit 更新。两组质量各写各的槽。
            const VolumeQuality appliedQuality = transition.status
                == RenderProductStatus::Active
                ? transition.appliedQuality
                : (isIsoMode ? params.isoQuality : params.volumeQuality);
            if (isIsoMode) m_appliedIsoQuality = appliedQuality;
            else m_appliedQuality = appliedQuality;
            hasNewQuality = isIsoMode
                ? m_requestedIsoQuality != m_appliedIsoQuality
                : m_requestedQuality != m_appliedQuality;
            if (hasNewQuality) {
                m_pendingFlags.fetch_or(
                    static_cast<int>(UpdateFlags::Quality));
                m_hasSyncNeed = true;
            }
        }
    }

    if((strategyFlags&UpdateFlags::Transform)!=UpdateFlags::None)m_renderModelMatrix=params.modelMatrix;

    // 背景与主体视觉状态属于同一帧提交；策略拒绝时不得先暴露新背景。
    if (hasBackgroundChanged && m_renderer) {
        SetRendererBg();
    }

    // 受控姿态编辑固定手势相机；既有直接 TRS 请求保留相机中心跟随语义。
    if ((strategyFlags & UpdateFlags::Transform)
        != UpdateFlags::None) {
        if (m_sharedState->GetTransformBusy()) {
            if (m_renderer) m_renderer->ResetCameraClippingRange();
        }
        else {
            (void)SetCameraCenter(params.modelMatrix, m_renderSnapshot);
        }
    }

    // Strategy 已消费本次快照，发布本帧 Render 请求；Timer 随后用 ResetDirty() 领取。
    SetDirty();
    return true;
}

void AppRuntime::RefreshCameraClippingRange()
{
    // 产品替换（初始碎片 → 完整网格）后按“数据 bounds ∪ 可见 prop bounds”
    // 重算裁剪范围；只写 clip，不移动相机位置/焦点，用户缩放与视角保持不变。
    if (!m_renderer || !m_renderer->GetActiveCamera() || !m_renderSnapshot) return;
    double bounds[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    if (m_renderSnapshot->image) m_renderSnapshot->image->GetBounds(bounds);
    else if (m_renderSnapshot->mesh) m_renderSnapshot->mesh->GetBounds(bounds);
    else return;
    double visible[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    m_renderer->ComputeVisiblePropBounds(visible);
    // 无可见 prop 时 VTK 返回 ±VTK_DOUBLE_MAX，不能并进 bounds。
    const bool hasVisible = std::isfinite(visible[0]) && std::isfinite(visible[1])
        && std::abs(visible[0]) < 1e30 && std::abs(visible[1]) < 1e30
        && visible[1] >= visible[0] && visible[3] >= visible[2]
        && visible[5] >= visible[4];
    if (hasVisible) {
        for (int axis = 0; axis < 3; ++axis) {
            bounds[2 * axis] = std::min(bounds[2 * axis], visible[2 * axis]);
            bounds[2 * axis + 1] = std::max(bounds[2 * axis + 1], visible[2 * axis + 1]);
        }
    }
    // 当前裁剪范围已经覆盖目标 bounds 时保持原值：用户手动设置或回滚恢复的
    // clip 不应被产品修订覆盖；只有确实覆盖不到时才扩大。
    if (ClipCoversBounds(bounds)) return;
    m_renderer->ResetCameraClippingRange(bounds);
}

bool AppRuntime::ClipCoversBounds(const double bounds[6]) const
{
    auto* camera = m_renderer ? m_renderer->GetActiveCamera() : nullptr;
    if (!camera || !bounds) return true;
    double clip[2] = { 0.0, 0.0 };
    camera->GetClippingRange(clip);
    double direction[3] = { 0.0, 0.0, 0.0 };
    camera->GetDirectionOfProjection(direction);
    const double* position = camera->GetPosition();
    bool hasFrontCorner = false;
    for (int corner = 0; corner < 8; ++corner) {
        const double point[3] = {
            bounds[(corner & 1) ? 1 : 0],
            bounds[(corner & 2) ? 3 : 2],
            bounds[(corner & 4) ? 5 : 4]};
        // DirectionOfProjection 的定义是“相机位置 → 焦点”，沿视线进入场景；
        // 相机前方角点的深度为正。
        const double depth =
            (point[0] - position[0]) * direction[0]
            + (point[1] - position[1]) * direction[1]
            + (point[2] - position[2]) * direction[2];
        if (depth <= 0.0) continue;
        hasFrontCorner = true;
        if (depth < clip[0] - 1e-6 || depth > clip[1] + 1e-6) return false;
    }
    // 没有任何角点在相机前方时无法证明覆盖（相机退化/朝向背离数据），
    // 按未覆盖处理，让调用方按数据 bounds 重算。
    return hasFrontCorner;
}

bool AppRuntime::SetProductState()
{
    if (!m_currentStrategy) return true;
    // 新产品生效时重算裁剪范围：初始等值面碎片可能已被完整网格替换，
    // 但 SetModeCamera 时刻的裁剪范围仍锁在碎片深度（只改 clip，不动相机）。
    const auto refreshClipForProduct = [this] {
        if (!m_currentMode) return;
        switch (*m_currentMode) {
        case VizMode::Volume:
        case VizMode::IsoSurface:
        case VizMode::CompositeVolume:
        case VizMode::CompositeIsoSurface:
            RefreshCameraClippingRange();
            break;
        default:
            break;
        }
    };
    const auto transition =
        m_currentStrategy->GetTransitionState();
    if (transition.status == RenderProductStatus::Idle) {
        return true;
    }

    if (transition.status == RenderProductStatus::Active
        && transition.stats.activeRevision
            == transition.stats.requestRevision
        && !transition.stats.isPreview) {
        if (m_renderNeededProductRevision
            != transition.stats.activeRevision) {
            m_renderNeededProductRevision =
                transition.stats.activeRevision;
            refreshClipForProduct();
            SetDirty();
        }
        std::lock_guard<std::mutex> lock(m_viewConfigMutex);
        const bool isIsoMode = m_currentMode
            && (*m_currentMode == VizMode::IsoSurface
                || *m_currentMode == VizMode::CompositeIsoSurface);
        if (isIsoMode) m_appliedIsoQuality = transition.appliedQuality;
        else m_appliedQuality = transition.appliedQuality;
        const bool hasQualityMismatch = isIsoMode
            ? m_requestedIsoQuality != m_appliedIsoQuality
            : m_requestedQuality != m_appliedQuality;
        if (hasQualityMismatch) {
            m_pendingFlags.fetch_or(
                static_cast<int>(UpdateFlags::Quality));
            m_hasSyncNeed = true;
        }
        return true;
    }

    if (transition.status == RenderProductStatus::Active
        && transition.stats.activeRevision
            == transition.stats.requestRevision
        && m_renderNeededProductRevision
            != transition.stats.activeRevision) {
        m_renderNeededProductRevision = transition.stats.activeRevision;
        refreshClipForProduct();
        SetDirty();
    }

    if (transition.status == RenderProductStatus::Failed
        || transition.status == RenderProductStatus::Cancelled) {
        std::lock_guard<std::mutex> lock(m_viewConfigMutex);
        const bool isIsoMode = m_currentMode
            && (*m_currentMode == VizMode::IsoSurface
                || *m_currentMode == VizMode::CompositeIsoSurface);
        if (isIsoMode
            ? m_requestedIsoQuality == transition.requestedQuality
            : m_requestedQuality == transition.requestedQuality) {
            if (isIsoMode) m_requestedIsoQuality = m_appliedIsoQuality;
            else m_requestedQuality = m_appliedQuality;
        }
        return transition.status != RenderProductStatus::Failed;
    }
    return true;
}

void AppRuntime::ClearLoadFail(LoadEventKind loadEventKind)
{
    if ((m_renderSnapshot && (m_renderSnapshot->image || m_renderSnapshot->mesh))
        || (m_dataManager && m_dataManager->GetPrimaryBindingRevision() != 0)) {
        // Reload 失败不替换 current；保留旧 snapshot/strategy/overlay，使可信数据继续可见。
        SetDirty();
        return;
    }

    std::cerr << "[ClearLoadFail] Load failed; clearing pipeline state.\n";

    // 清理策略缓存（无有效数据，不应保留旧 Strategy）
    ClearStrategies();
    m_renderSnapshot.reset();

    // 失败终态取消尚未消费的重建与增量，防止旧 DataReady 在后续帧恢复管线。
    m_hasDataRefreshNeed = false;
    m_pendingFlags = 0;

    // 标脏使渲染器刷新空场景
    SetDirty();
}

RenderParams AppRuntime::GetRenderParams(UpdateFlags flags) const
{
    RenderParams p;

    // RenderParams 是当前这一帧需要下发给 Strategy 的“最小快照”，
    // 只按 flags 拿必要字段，避免每次同步都把全部状态搬运一遍。

    if (((flags & UpdateFlags::Cursor) != UpdateFlags::None) || ((flags & UpdateFlags::Transform) != UpdateFlags::None)) {
        auto pos = m_sharedState->GetCursorWorld();
        auto rawPos = m_sharedState->GetCursorRawWorld();
        p.cursor = { pos[0], pos[1], pos[2] };
        p.cursorRaw = { rawPos[0], rawPos[1], rawPos[2] };
        p.cursorAxis = m_sharedState->GetCursorAxis();
        p.modelMatrix = m_sharedState->GetModelMatrix();
    }
    if ((flags & UpdateFlags::VolumeTransfer)
        != UpdateFlags::None) {
        p.volumeTransferFunction =
            m_viewState->GetVolumeTransferFunction();
        // material.opacity 是 scalar opacity 的独立倍率，
        // 传输函数快照必须携带当前材质值。
        p.material = m_viewState->GetMaterial();
    }

    if (((flags & UpdateFlags::WindowLevel) != UpdateFlags::None)) {
        auto range = m_sharedState->GetDataRange();
        p.scalarRange[0] = range[0];
        p.scalarRange[1] = range[1];
        p.windowLevel = m_viewState->GetWindowLevel();
    }

    if (((flags & UpdateFlags::Material) != UpdateFlags::None)) {
        auto range = m_sharedState->GetDataRange();
        p.scalarRange[0] = range[0];
        p.scalarRange[1] = range[1];
        p.material = m_viewState->GetMaterial();
        p.volumeTransferFunction =
            m_viewState->GetVolumeTransferFunction();
    }

    if ((flags & (UpdateFlags::Quality | UpdateFlags::RenderRate))
        != UpdateFlags::None) {
        p.isFeatureActive = GetIsFeatureActive();
        p.isInteracting = m_sharedState->GetIsInteracting();
        p.volumeQuality = GetTargetQuality();
        p.isoQuality = GetTargetIsoQuality();
    }

    if ((flags & UpdateFlags::GradientOpacity) != UpdateFlags::None) {
        p.gradientOpacity = GetGradientOpacity();
    }

    if ((flags & UpdateFlags::Denoise) != UpdateFlags::None) {
        p.isDenoiseOn = GetDenoiseOn();
    }

    if (((flags & UpdateFlags::IsoValue) != UpdateFlags::None))
        p.isoValue = m_viewState->GetIsoValue();

    if (((flags & UpdateFlags::Visibility) != UpdateFlags::None))
		p.visibilityMask = m_viewState->GetVisibilityMask();

    return p;
}

std::shared_ptr<AbstractVisualStrategy>
AppRuntime::CreateStrategy(const VizMode mode)
{
    return m_strategyCreate ? m_strategyCreate(mode) : nullptr;
}
