#include "Host/VtkAppHostSession.h"

#include "../Render/Internal/VtkRuntimeOutputWindow.h"
#include "Host/HostCommandRouter.h"
#include "Host/HostCoreServices.h"
#include "Host/HostFeature.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Host/Internal/HostFrameControl.h"
#include "Host/Internal/HostFeatureRuntime.h"
#include "Host/Internal/HostImageReadRuntime.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/Internal/HostSharedUpload.h"
#include "Host/Internal/HostStateSnapshot.h"
#include "Host/Internal/HostStopControl.h"
#include "Host/Internal/HostTimerConfig.h"
#include "Host/Internal/HostTimerControl.h"
#include "Host/HostFrameCoordinator.h"
#include "Host/HostWorkSignal.h"
#include "Host/HostInputRegistry.h"
#include "Interaction/InteractionControllerAccess.h"
#include "Host/HostViewRuntimeRegistry.h"
#include "Host/Internal/SharedUploadContext.h"

#include "App/AppState.h"
#include "App/Services/AppServiceFactory.h"
#include "Data/DataManager.h"
#include "Data/DataPayloads.h"
#include "Data/LabelMapReader.h"
#include "Render/Support/RenderFrameLifetime.h"
#include "Data/RoiService.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <list>
#include <limits>
#include <cmath>
#include <chrono>
#include <memory>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {

// 会话访问注册表：公开头不再暴露友元；以 owner 地址映射存活实现。
// 函数内 static 单例避免跨 TU 静态析构顺序问题；移动在单锁内完成切换。
struct SessionAccessRegistry final {
    std::mutex mutex;
    std::map<const VtkAppHostSession*, HostInternal::HostSessionAccess*>
        entries;
};

SessionAccessRegistry& GetSessionAccessRegistry() noexcept
{
    static SessionAccessRegistry registry;
    return registry;
}

void RegisterSessionAccess(
    const VtkAppHostSession* owner,
    HostInternal::HostSessionAccess* access) noexcept
{
    if (!owner || !access) return;
    try {
        auto& registry = GetSessionAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        registry.entries.insert_or_assign(owner, access);
    }
    catch (...) {
    }
}

// 单锁切换：remove（移动赋值旧 this）→ from（moved-from owner）→ to。
void MoveSessionAccess(
    const VtkAppHostSession* from,
    const VtkAppHostSession* to,
    HostInternal::HostSessionAccess* access,
    const VtkAppHostSession* remove) noexcept
{
    try {
        auto& registry = GetSessionAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        if (remove) registry.entries.erase(remove);
        if (from) registry.entries.erase(from);
        if (to && access) registry.entries.insert_or_assign(to, access);
    }
    catch (...) {
    }
}

void UnregisterSessionAccess(const VtkAppHostSession* owner) noexcept
{
    if (!owner) return;
    try {
        auto& registry = GetSessionAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        registry.entries.erase(owner);
    }
    catch (...) {
    }
}

HostInternal::HostSessionAccess* FindSessionAccess(
    const VtkAppHostSession* owner) noexcept
{
    if (!owner) return nullptr;
    try {
        auto& registry = GetSessionAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        const auto found = registry.entries.find(owner);
        return found == registry.entries.end() ? nullptr : found->second;
    }
    catch (...) {
        return nullptr;
    }
}

std::size_t GetSessionAccessCount() noexcept
{
    try {
        auto& registry = GetSessionAccessRegistry();
        const std::lock_guard<std::mutex> lock(registry.mutex);
        return registry.entries.size();
    }
    catch (...) {
        return 0;
    }
}

// 全局停止回收器属于私有 Impl 的静态成员；公开访问头通过函数指针桥接，
// 不向公开头暴露实现类型，也不保留友元。
using DrainPendingStopsFn = bool (*)() noexcept;
using PendingSessionStopCountFn = std::size_t (*)() noexcept;
std::atomic<DrainPendingStopsFn> g_drainPendingStops{nullptr};
std::atomic<PendingSessionStopCountFn> g_pendingSessionStopCount{nullptr};

} // namespace

bool RoiService::ReleaseTransientScopes(AbstractDataManager& data,
    std::vector<DataEntityId>& releasingScopes)
{
    releasingScopes.erase(std::remove_if(releasingScopes.begin(), releasingScopes.end(),
        [&](const auto& scope) { return data.ReleaseData(scope).outcome == DataReleaseOutcome::Released; }),
        releasingScopes.end());
    const auto graph = data.GetDataGraph();
    if (!graph.view) return releasingScopes.empty();
    std::map<DataEntityId, DataInternal::DataLifetimeState> scopes;
    std::set<DataRevisionRef> retiringRefs;
    const auto dependsOnFeatureResult = [&](const DataSnapshot& revision) {
        std::vector<DataRevisionRef> pending;
        std::set<DataRevisionRef> visited;
        for (const auto& input : revision->inputs) pending.push_back(input.source);
        while (!pending.empty()) {
            const auto ref = pending.back(); pending.pop_back();
            if (!visited.insert(ref).second) continue;
            const auto input = graph.view->GetData(ref);
            if (!input) continue;
            const bool isHostRoi = input->type == DataTypes::roiGeometry || input->type == DataTypes::roiCatalog
                || (input->provenance && input->provenance->producerId == "Host.Roi");
            const bool isHostSource = input->provenance && input->provenance->producerId == "org.mvvcvtk.host";
            if (GetDataEntityIdValid(input->lifetimeScope) && !isHostRoi && !isHostSource) return true;
            for (const auto& parent : input->inputs) pending.push_back(parent.source);
        }
        return false;
    };
    {
        const auto revisions = graph.view->GetDataQuery({});
        for (const auto& revision : revisions.data) {
            // ROI 几何/目录由 Host 薄服务管理；掩码仅接管同一服务产生的输出。
            const bool isRoi = revision->type == DataTypes::roiGeometry
                || revision->type == DataTypes::roiCatalog
                || (revision->provenance && revision->provenance->producerId == "Host.Roi"
                    && revision->type == DataTypes::labelMap3D);
            if (!isRoi || revision->lifetimePolicy != DataLifetimePolicy::ExplicitRetirement
                || !GetDataEntityIdValid(revision->lifetimeScope) || !dependsOnFeatureResult(revision)) continue;
            const auto lifetime = FeatureInternal::GetLifetimeState(data, revision->lifetimeScope);
            if (lifetime.status == DataLifetimeStatus::Published) {
                scopes.emplace(lifetime.scopeId, lifetime);
                retiringRefs.insert(lifetime.ownedRevisions.begin(), lifetime.ownedRevisions.end());
            }
        }
    }
    if (scopes.empty()) return releasingScopes.empty();
    // 显式 ROI 的下游 Surface/计量等结果同样保留到用户卸载，Feature detach 不负责退休。
    // Session 停止时收集这一显式派生闭包；OwnerRetirement 消费者仍由其 Feature 先清理。
    std::vector<DataRevisionRef> pending(retiringRefs.begin(), retiringRefs.end());
    for (std::size_t index = 0; index < pending.size(); ++index)
        for (const auto& ref : graph.view->GetDerivedData(pending[index])) {
            const auto derived = graph.view->GetData(ref);
            if (!derived || derived->lifetimePolicy != DataLifetimePolicy::ExplicitRetirement
                || !GetDataEntityIdValid(derived->lifetimeScope) || scopes.count(derived->lifetimeScope)) continue;
            const auto lifetime = FeatureInternal::GetLifetimeState(data, derived->lifetimeScope);
            if (lifetime.status != DataLifetimeStatus::Published) continue;
            scopes.emplace(lifetime.scopeId, lifetime);
            for (const auto& owned : lifetime.ownedRevisions)
                if (retiringRefs.insert(owned).second) pending.push_back(owned);
        }
    const auto scopeCount = scopes.size();
    // ROI 可能再次成为裁切等生产者的输入。先回收没有集合外消费者的叶层，
    // 其余 scope 等对应 Feature 关闭后重试，不能让上游 ROI 阻塞整个清理批次。
    bool changed = true;
    while (changed) {
        changed = false;
        for (auto scope = scopes.begin(); scope != scopes.end();) {
            bool blocked = false;
            for (const auto& revision : scope->second.ownedRevisions)
                for (const auto& derived : graph.view->GetDerivedData(revision))
                    if (!retiringRefs.count(derived) && graph.view->GetData(derived)) blocked = true;
            if (!blocked) { ++scope; continue; }
            for (const auto& revision : scope->second.ownedRevisions)
                for (const auto& derived : graph.view->GetDerivedData(revision)) {
                    const auto dependent = graph.view->GetData(derived);
                    if (!retiringRefs.count(derived) && dependent)
                        std::cerr << "[Roi] Transient scope waits for type=" << dependent->type.name
                            << " producer=" << (dependent->provenance ? dependent->provenance->producerId : "none")
                            << " operation=" << (dependent->provenance ? dependent->provenance->operationId : "none") << '\n';
                }
            for (const auto& revision : scope->second.ownedRevisions) retiringRefs.erase(revision);
            scope = scopes.erase(scope);
            changed = true;
        }
    }
    if (scopes.empty()) return false;
    DataTransaction transaction;
    for (const auto& item : scopes)
        transaction.retireScopes.push_back({item.first, DataLifetimeStatus::Published,
            item.second.ownedRevisions, true});
    for (const auto& binding : graph.view->GetDataBindings()) {
        if (!binding.target || !retiringRefs.count(*binding.target)) continue;
        std::optional<DataRevisionRef> replacement;
        if (binding.name == roiCatalogBinding) {
            const auto catalogData = graph.view->GetData(*binding.target);
            const auto* catalog = catalogData ? dynamic_cast<const RoiCatalogPayload*>(catalogData->payload.get()) : nullptr;
            if (!catalog || catalogData->self.generation == std::numeric_limits<DataGeneration>::max()) return false;
            auto entries = catalog->GetEntries();
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                [&](const auto& entry) { return retiringRefs.count(entry.geometry) != 0; }), entries.end());
            // 保留普通来源的 ROI 与原目录身份，不将其他数据集一并清空。
            replacement = DataRevisionRef{catalogData->self.entityId, catalogData->self.generation + 1};
            std::vector<DataInputRef> inputs;
            for (std::size_t index = 0; index < entries.size(); ++index)
                inputs.push_back({"roi-" + std::to_string(index), entries[index].geometry});
            transaction.outputs.push_back({replacement->entityId, replacement->generation - 1,
                DataTypes::roiCatalog, std::move(inputs),
                std::make_shared<const RoiCatalogPayload>(std::move(entries)),
                DataProvenance{"Host.Roi", "release-transient-scopes", "1", {}}});
            // 只要保留项仍依赖 scoped ROI，替代目录仍需可退休，不能制造永久结构 blocker。
            for (const auto& input : transaction.outputs.back().inputs)
                if (GetInputTransient(graph.view->GetData(input.source))) {
                    transaction.outputs.back().lifetimeScope = data.CreateDataEntityId();
                    transaction.outputs.back().lifetimePolicy = DataLifetimePolicy::ExplicitRetirement;
                    break;
                }
        }
        transaction.bindings.push_back({binding.name, binding.revision, true, binding.target, replacement});
    }
    const auto committed = data.SetDataCommit(std::move(transaction));
    if (committed.status != DataCommitStatus::Succeeded) {
        std::cerr << "[Roi] Transient retirement pending: " << committed.message << '\n';
        for (const auto& blocker : committed.blockers) {
            const auto blocked = graph.view->GetData(blocker.revision);
            std::cerr << "[Roi] Retirement blocker: " << blocker.owner
                << " type=" << (blocked ? blocked->type.name : "unavailable")
                << " scoped=" << (blocked && GetDataEntityIdValid(blocked->lifetimeScope)) << '\n';
        }
        return false;
    }
    for (const auto& item : scopes) releasingScopes.push_back(item.first);
    releasingScopes.erase(std::remove_if(releasingScopes.begin(), releasingScopes.end(),
        [&](const auto& scope) { return data.ReleaseData(scope).outcome == DataReleaseOutcome::Released; }),
        releasingScopes.end());
    return scopes.size() == scopeCount && releasingScopes.empty();
}

class VtkAppHostSession::Impl final : public HostInternal::HostSessionAccess {
public:
    using StopToken = std::uint64_t;

    struct PendingStopEntry;

    class InputEndpoint final : public HostInputEndpoint {
    public:
        explicit InputEndpoint(Impl& owner) noexcept
            : m_owner(owner)
        {
        }

        HostInputResult SendInput(
            const HostInputEvent& event) override
        {
            return m_owner.SendInput(event);
        }

    private:
        Impl& m_owner;
    };

    struct OwnerCompleteState final {
        std::mutex mutex;
        std::weak_ptr<HostWorkSignal> workSignal;
        std::vector<std::function<void()>> completes;
        bool isActive = true;
        bool isStopRetryQueued = false;
    };

    explicit Impl(HostSessionConfig sessionConfig)
        : config(std::move(sessionConfig))
        , inputEndpoint(*this)
        , ownerCompleteState(
            std::make_shared<OwnerCompleteState>())
    {
        g_drainPendingStops.store(
            &Impl::DrainPendingStops, std::memory_order_relaxed);
        g_pendingSessionStopCount.store(
            &Impl::GetPendingSessionStopCount, std::memory_order_relaxed);
    }

    ~Impl();

    bool BuildSession();
    void StopSharedUploadContexts() noexcept;
    HostInternal::UpdateResult UpdateFrame() override;
    HostInternal::RenderResult RenderFrame(const HostInternal::RenderRequest& request) override;
    bool DispatchRequest(
        HostRequest&& request,
        HostCompleteCallback onComplete,
        DataRevisionRef* publishedRevision = nullptr);
    bool ImportMesh(
        HostMeshImportRequest request,
        DataRevisionRef& publishedRevision);
    HostAdmission SendRequest(
        HostRequest&& request,
        HostResultCallback onComplete);
    HostInputResult SendInput(const HostInputEvent& event);
    std::optional<HostRenderViewState> GetRenderViewState(
        const HostViewTarget& target);
    std::vector<HostRenderViewState> GetRenderViewStates();
    std::optional<HostSceneViewState> GetSceneViewState(
        const HostViewTarget& target);
    std::vector<HostSceneViewState> GetSceneViewStates();
    std::optional<HostInternal::StateSnapshot> GetInternalSnapshot() const override;
    std::optional<HostInternal::FrameSceneState> GetFrameScene(const HostViewTarget& target) const override;
    std::vector<HostInternal::FrameSceneState> GetFrameScenes() const override;
    bool AttachUploadContext(const std::string& viewId,
        std::shared_ptr<HostInternal::SharedUploadContext> context) override;
    std::optional<ImageDescriptor> GetImageDescriptor();
    RoiResult SetRoi(const RoiRequest& request);
    RoiOperationResult SetRoiOperation(const RoiOperationRequest& request);
    RoiArchiveReadResult GetRoiArchiveReader(const std::vector<RoiArchiveSelection>&);
    RoiArchiveRestoreResult LoadRoiArchiveReader(const RoiArchiveReader&,const std::vector<RoiSourceMapping>&,const RoiArchiveRestoreOptions& options);
    std::vector<RoiDescriptor> GetRoiDescriptors(bool includeArchived);
    std::optional<RoiDescriptor> GetRoiDescriptor(const DataRevisionRef& ref);
    RoiSourceInfo GetRoiSource(const DataRevisionRef& ref);
    std::vector<LabelMapDescriptor> GetLabelMapDescriptors();
    std::optional<LabelMapDescriptor> GetLabelMapDescriptor(const std::string& id);
    LabelMapReadResult GetLabelMapReadResult(const LabelMapReadRequest& request);
    LabelMapReadChunkResult GetLabelMapReadChunk(const LabelMapReadRequest& request, std::size_t voxelOffset);
    std::optional<ImageReadState> GetImageReadState();
    ImageReadResult GetImageReadResult(std::size_t maxReadBytes);
    ImageReadResult GetImageReadResult(
        const ImageReadRequest& request);
    ImageReadChunkResult GetImageReadChunk(
        const ImageReadRequest& request,
        std::size_t voxelOffset);
    HostInternal::ImageReadAdmission StartImageRead(
        ImageReadRequest request,
        ImageReadCallback onComplete);
    bool SetSessionTimer(const HostInternal::TimerConfig& timerConfig) override;
    bool ActivateSession() override;
    bool RunNativeFrame(bool viewTimer);
    bool AttachFeature(const std::shared_ptr<HostFeatureEntry>& feature);
    bool DetachFeature(const HostFeatureEntry& feature);
    bool Stop() noexcept;
    static void SendStopRetry(std::weak_ptr<OwnerCompleteState> weak,
        const std::function<bool(std::function<void()>)>& dispatch, Impl* owner) noexcept;
    bool GetIsReady() const noexcept;
    bool GetIsStopped() const noexcept;
    HostInternal::StopState GetSessionStopState() const noexcept override;
    static bool SendOwnerStop(
        std::unique_ptr<Impl>& impl) noexcept;
    static bool DrainPendingStops() noexcept;
    static std::size_t GetPendingSessionStopCount() noexcept;

    HostSessionConfig config;
    HostCoreServices core;
    std::vector<DataEntityId> roiReleasingScopes;
    HostViewRuntimeRegistry renderViews;
    // 仅 BuildSession 前有效；按 HostRenderViewConfig::id 保存宿主注入的 provider。
    std::map<std::string, std::shared_ptr<HostInternal::SharedUploadContext>>
        sharedUploadContexts;
    std::set<std::string> stoppedSharedUploads;
    std::shared_ptr<HostFrameCoordinator> frameCoordinator;
    std::shared_ptr<HostCommandRouter> commandRouter;
    std::vector<HostRenderViewEndpoint> endpoints;
    std::unique_ptr<HostInputRegistry> inputRegistry;
    InputEndpoint inputEndpoint;
    HostFeatureRuntime featureRuntime;
    std::shared_ptr<HostImageReadRuntime> imageReadRuntime;
    // 保存实际已安装 handler 的目标；补偿失败时允许暂存双绑定并由后续请求重试收敛。
    std::vector<HostViewTarget> timerTargets;
    std::shared_ptr<OwnerCompleteState> ownerCompleteState;
    std::thread::id ownerThread;
    std::uint64_t nextSessionGeneration = 1;
    bool isBuilt = false;
    bool isFrameExecuting = false;
    std::unique_ptr<Impl>* nativeFrameRetirement = nullptr;
    bool isRendering = false;
    std::shared_ptr<HostWorkSignal> workSignal;
    HostInternal::StopControl stopControl;
    mutable std::recursive_mutex m_sessionMutex;

private:
    static bool SetPendingStop(
        std::unique_ptr<Impl>& impl,
        StopToken token) noexcept;
    static bool SendPendingStop(StopToken token) noexcept;
    static StopToken GetStopToken() noexcept;
    static HostCoreServices BuildCore();
    static bool SetOwnerComplete(
        const std::shared_ptr<OwnerCompleteState>& state,
        std::function<void()> complete, bool shouldNotify = true);
    void SendDiagnostic(const std::string& message) const noexcept;
    void SendImageReadComplete(bool isStopping) noexcept;
    void SendFeatureTicks() noexcept;
    void SendPendingFrameWork() noexcept;
    void SendOwnerCompletions(bool isStopping = false) noexcept;
    void OnViewTimer();
    void OnHostTimer();
    bool DetachTimer();
    bool DetachFeatures();

    struct PendingStopStorage;
    static PendingStopStorage& GetPendingStopStorage() noexcept;
    static std::atomic<StopToken> s_nextStopToken;
};

struct VtkAppHostSession::Impl::PendingStopEntry final {
    StopToken token = 0;
    std::thread::id ownerThread;
    std::unique_ptr<Impl> impl;
};

// 函数内 static：首次滞留 Stop 时才构造，进程退出时先于本会话构建期建立的
// 访问注册表等函数静态单例析构；否则滞留会话会在那些单例已销毁后才被静态
// 析构触碰，造成释放后使用和堆损坏。
struct VtkAppHostSession::Impl::PendingStopStorage final {
    std::mutex mutex;
    std::list<std::unique_ptr<PendingStopEntry>> entries;
};

VtkAppHostSession::Impl::PendingStopStorage&
VtkAppHostSession::Impl::GetPendingStopStorage() noexcept
{
    static PendingStopStorage storage;
    return storage;
}

std::atomic<VtkAppHostSession::Impl::StopToken>
VtkAppHostSession::Impl::s_nextStopToken{ 1 };

HostCoreServices VtkAppHostSession::Impl::BuildCore()
{
    HostCoreServices value;
    value.sharedDataMgr =
        std::make_shared<RawVolumeDataManager>();
    value.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    value.sharedState =
        std::make_shared<SharedInteractionState>(
            value.sharedStateBroadcaster);
    return value;
}

bool VtkAppHostSession::Impl::SetOwnerComplete(
    const std::shared_ptr<OwnerCompleteState>& state,
    std::function<void()> complete, const bool shouldNotify)
{
    if (!state || !complete) return false;
    try {
        {
            const std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->isActive) return false;
            state->completes.push_back(std::move(complete));
        }
        if (shouldNotify) {
            if (const auto signal = state->workSignal.lock())
                (void)signal->SendWorkAvailable();
        }
    }
    catch (...) {
        return false;
    }
    return true;
}

VtkAppHostSession::Impl::~Impl()
{
    // 外壳或 StopPending reaper 只在 Stop 成功后删除 Impl。
}

void VtkAppHostSession::Impl::SendDiagnostic(
    const std::string& message) const noexcept
{
    try { std::cerr << message << '\n'; }
    catch (...) {
    }
}

bool VtkAppHostSession::Impl::BuildSession()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (isBuilt) {
        return stopControl.GetState() == HostInternal::StopState::Running
            && ownerThread == std::this_thread::get_id();
    }
    if (config.renderViews.empty()
        || (config.driveMode != HostDriveMode::Native
            && config.driveMode != HostDriveMode::HostDriven)) {
        return false;
    }
    if (stopControl.GetState() != HostInternal::StopState::Stopped) {
        return false;
    }
    if (ownerThread != std::thread::id{}
        && ownerThread != std::this_thread::get_id()) {
        return false;
    }
    RenderInternal::InstallVtkStderrForWin32Default();
    ownerThread = std::this_thread::get_id();
    stopControl.SetState(HostInternal::StopState::Building);
    bool isCompleteActive = false;
    if (ownerCompleteState) {
        const std::lock_guard<std::mutex> lock(
            ownerCompleteState->mutex);
        isCompleteActive = ownerCompleteState->isActive;
    }
    if (!isCompleteActive) {
        ownerCompleteState = std::make_shared<OwnerCompleteState>();
    }

    const auto clearBuild = [this]() noexcept {
        bool isStopped = false;
        try {
            if (frameCoordinator) frameCoordinator->Stop();
            (void)featureRuntime.StopOwner();
            endpoints.clear();
            const bool isInputStopped = !inputRegistry || inputRegistry->Stop();
            if (!isInputStopped) {
                stopControl.SetState(HostInternal::StopState::StopPending);
                return false;
            }
            inputRegistry.reset();
            commandRouter.reset();
            // 先排空共享上传任务，再销毁策略；返回后后台线程不再触碰缓冲/产品。
            StopSharedUploadContexts();
            isStopped = renderViews.StopLease();
            if (isStopped) frameCoordinator.reset();
        }
        catch (...) {
            isStopped = false;
        }
        if (!isStopped) {
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        imageReadRuntime.reset();
        // 回滚已完整完成，旧 provider 不再属于本会话；重试需宿主重新 Attach。
        sharedUploadContexts.clear();
        stoppedSharedUploads.clear();
        core = {};
        isBuilt = false;
        ownerThread = {};
        stopControl.SetState(HostInternal::StopState::Stopped);
        return true;
    };
    try {
        workSignal = std::make_shared<HostWorkSignal>(
            config.driveMode == HostDriveMode::HostDriven
                ? config.onWorkAvailable : std::function<void()>{},
            [this, weak = std::weak_ptr<OwnerCompleteState>(ownerCompleteState), dispatch = config.sendOwnerTask] {
                // worker 只操作共享门闩；Session identity 仅由排队后的 owner 任务访问。
                SendStopRetry(weak, dispatch, this);
            });
        ownerCompleteState->workSignal = workSignal;
        core = BuildCore();
        core.isHostDriven = config.driveMode == HostDriveMode::HostDriven;
        if (core.isHostDriven) {
            const std::weak_ptr<HostWorkSignal> weakSignal = workSignal;
            core.onWorkAvailable = [weakSignal] {
                if (const auto signal = weakSignal.lock())
                    (void)signal->SendWorkAvailable();
            };
        }
        if (!renderViews.SetSharedUploadContexts(sharedUploadContexts)) {
            return false;
        }
        if (!renderViews.Build(core, config.renderViews)) {
            (void)clearBuild();
            return false;
        }
        const auto viewDirectory = renderViews.GetViewDirectory();
        commandRouter = std::make_shared<HostCommandRouter>(viewDirectory);
        if (!renderViews.SetInitialVisibility()) {
            (void)clearBuild();
            return false;
        }

        std::uint64_t sessionGeneration = nextSessionGeneration++;
        if (sessionGeneration == 0) {
            sessionGeneration = nextSessionGeneration++;
        }
        if (nextSessionGeneration == 0) nextSessionGeneration = 1;
        core.sharedState->SetTransformGeneration(sessionGeneration);
        HostFrameCoordinator::Callbacks frameCallbacks;
        frameCallbacks.collectUpdates = [this]() {
            // 提交后的 Transform 刷新延迟到下一帧 collect 之前广播：提交帧结束
            // 时不残留 dirty，调用方紧随的 RenderFrame 才能返回 Rendered。
            (void)core.sharedState->ConsumeTransformRefresh();
            return renderViews.CollectFrameUpdates();
        };
        frameCallbacks.sendFeatureTicks = [this]() {
            SendFeatureTicks();
        };
        frameCallbacks.setIntents = [this](
            const std::vector<HostFrameIntent>& intents) {
            return renderViews.SetFrameIntents(intents);
        };
        frameCallbacks.applyFeatureUpdates = [this]() {
            return core.sharedState->StartTransformFrame()
                && renderViews.ApplyFrameUpdates();
        };
        frameCallbacks.buildStage = [this](
            const std::uint64_t epoch) {
            const auto status = renderViews.BuildFrameStage(epoch);
            if (!core.sharedState->GetTransformFrameValid())
                return HostFrameStageStatus::Failed;
            if (status == HostFrameStageStatus::Unchanged
                && !core.sharedState->SetTransformFrameCommit())
                return HostFrameStageStatus::Failed;
            // 提交只登记待刷新；host-driven 显式排下一帧，非 host-driven 由既有 Timer 驱动。
            if (core.sharedState->HasTransformRefreshPending()
                && core.isHostDriven && workSignal)
                (void)workSignal->SendWorkAvailable();
            return status;
        };
        frameCallbacks.setCommit = [this](const std::uint64_t epoch) {
            if (!core.sharedState->SetTransformFrameCommit())
                throw std::runtime_error("Model transform input changed before frame commit");
            renderViews.SetFrameCommit(epoch);
            // 同上：host-driven 显式排下一帧消费刷新；非 host-driven 由既有 Timer 驱动。
            if (core.sharedState->HasTransformRefreshPending()
                && core.isHostDriven && workSignal)
                (void)workSignal->SendWorkAvailable();
        };
        frameCallbacks.sendRender = [this](const std::uint64_t epoch) {
            return renderViews.SendFrameRender(epoch);
        };
        frameCallbacks.getRenderPending = [this]() {
            return renderViews.GetFrameRenderPending();
        };
        frameCallbacks.sendCompletions = []() {};
        frameCallbacks.sendReadyCompletions = [this]() {
            renderViews.SendFrameCompletions();
            SendOwnerCompletions();
            SendImageReadComplete(false);
        };
        frameCallbacks.clearStage = [this]() {
            renderViews.ClearFrameStage();
            if (core.sharedState->ClearTransformFrame()) {
                // 切回已发布姿态后恢复所有投影；失败仍保留 dirty，帧屏障禁止提前 Render。
                (void)renderViews.ApplyFrameUpdates();
            }
        };
        frameCoordinator = std::make_shared<HostFrameCoordinator>(
            sessionGeneration, std::move(frameCallbacks));
        if (!frameCoordinator
            || !renderViews.SetFrameGeneration(sessionGeneration)
            || (!core.isHostDriven && !renderViews.SetFrameHandlers(
                [this]() { OnViewTimer(); }))
            || !renderViews.SetInputsEnabled(false)
            || !renderViews.SetInteractorsReady()) {
            (void)clearBuild();
            return false;
        }
        endpoints = renderViews.BuildEndpoints();
        if (endpoints.size() != config.renderViews.size()) {
            (void)clearBuild();
            return false;
        }
        inputRegistry = std::make_unique<HostInputRegistry>(
            viewDirectory);
        HostViewTargets allViews;
        allViews.viewIds.reserve(config.renderViews.size());
        for (const auto& view : config.renderViews) {
            allViews.viewIds.push_back(view.id);
        }
        if (!inputRegistry
            || !inputRegistry->Start(std::move(allViews))) {
            (void)clearBuild();
            return false;
        }
        HostFeatureRuntime::Ports featurePorts;
        featurePorts.views = &renderViews;
        featurePorts.input = &inputRegistry->GetFeaturePort();
        featurePorts.data = core.sharedDataMgr;
        featurePorts.state = core.sharedState;
        featurePorts.frames = frameCoordinator;
        featurePorts.ownerThread = ownerThread;
        featurePorts.workSignal = workSignal;
        const std::weak_ptr<OwnerCompleteState> weakComplete = ownerCompleteState;
        featurePorts.onOwnerComplete = [weakComplete](std::function<void()> complete) {
            return SetOwnerComplete(weakComplete.lock(), std::move(complete), false);
        };
        imageReadRuntime = std::make_shared<HostImageReadRuntime>();
        if (!featureRuntime.StartOwner(std::move(featurePorts))) {
            (void)clearBuild();
            return false;
        }
        isBuilt = true;
        stopControl.SetState(HostInternal::StopState::Running);
        if (core.isHostDriven) {
            if (!renderViews.SetInputsEnabled(true)) {
                (void)clearBuild();
                return false;
            }
            (void)workSignal->SendWorkAvailable();
        }
        if (!config.sendOwnerTask) {
            SendDiagnostic(
                "[Host] Session has no owner dispatcher; call Stop() on the owner thread before destruction.");
        }
        return true;
    }
    catch (...) {
        (void)clearBuild();
        return false;
    }
}

bool VtkAppHostSession::Impl::ImportMesh(
    HostMeshImportRequest request, DataRevisionRef& publishedRevision)
{
    // 同步校验：几何形状、索引范围与属性长度都在发布前拒绝。
    if (request.vertices.empty() || request.vertices.size() % 3 != 0
        || request.triangles.size() % 3 != 0
        || request.coordinateFrame.empty()) return false;
    const auto pointCount = request.vertices.size() / 3;
    const auto faceCount = request.triangles.size() / 3;
    for (const auto index : request.triangles) {
        if (index >= pointCount) return false;
    }
    const auto getAttributesValid = [](const auto& attributes,
                                       const std::size_t rowCount) {
        std::vector<std::string> names;
        names.reserve(attributes.size());
        for (const auto& attribute : attributes) {
            if (attribute.name.empty() || attribute.componentCount == 0
                || rowCount > std::numeric_limits<std::size_t>::max()
                    / attribute.componentCount
                || attribute.values.size()
                    != rowCount * attribute.componentCount
                || std::find(names.begin(), names.end(), attribute.name)
                    != names.end()) {
                return false;
            }
            names.push_back(attribute.name);
        }
        return true;
    };
    if (!getAttributesValid(request.pointAttributes, pointCount)
        || !getAttributesValid(request.cellAttributes, faceCount)) {
        return false;
    }
    const auto data = core.sharedDataMgr;
    if (!data) return false;

    const auto getMeshAttributes = [](const auto& attributes) {
        std::vector<MeshAttribute> output;
        output.reserve(attributes.size());
        for (const auto& attribute : attributes) {
            MeshAttribute value;
            value.name = attribute.name;
            value.componentCount = attribute.componentCount;
            value.activeRoles = attribute.activeRoles;
            value.values = MeshAttributeValues(attribute.values);
            output.push_back(std::move(value));
        }
        return output;
    };
    auto payload = std::make_shared<const SurfaceMeshPayload>(
        DataArray<double>(std::move(request.vertices)),
        DataArray<std::uint64_t>(std::move(request.triangles)),
        getMeshAttributes(request.pointAttributes),
        std::move(request.coordinateFrame),
        getMeshAttributes(request.cellAttributes));
    if (!payload->GetValid()) return false;

    DataProvenance provenance;
    provenance.producerId = request.datasetId.value_or("host-mesh-import");
    provenance.operationId = request.sourceUri.value_or("mesh-import");
    provenance.algorithmVersion = "1";
    provenance.canonicalParameters = request.digest.value_or("");
    DataTransaction transaction;
    transaction.outputs.push_back({ data->CreateDataEntityId(), 0,
        DataTypes::surfaceMesh, {}, payload, std::move(provenance) });
    const auto result = data->SetDataCommit(std::move(transaction));
    if (result.status == DataCommitStatus::Rejected
        || result.published.empty()) {
        return false;
    }
    publishedRevision = result.published.front()->self;
    return true;
}

bool VtkAppHostSession::Impl::DispatchRequest(
    HostRequest&& request,
    HostCompleteCallback onComplete,
    DataRevisionRef* publishedRevision)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!BuildSession() || isRendering
        || ownerThread != std::this_thread::get_id()
        || !commandRouter) {
        return false;
    }
    // 公开网格导入直接写入同一数据管理器；失败按同步拒绝处理。
    if (auto* value = dynamic_cast<HostMeshImportRequest*>(&request)) {
        DataRevisionRef revision;
        if (!ImportMesh(std::move(*value), revision)) return false;
        if (publishedRevision) *publishedRevision = revision;
        if (onComplete) {
            try { onComplete(true); }
            catch (...) {}
        }
        return true;
    }

    HostCompleteCallback renderedComplete;
    if (onComplete) {
        auto callback = std::make_shared<HostCompleteCallback>(
            std::move(onComplete));
        auto isQueued = std::make_shared<std::atomic<bool>>(false);
        const std::weak_ptr<OwnerCompleteState> weakState =
            ownerCompleteState;
        renderedComplete = [callback, isQueued, weakState](
            const bool isSucceeded) noexcept {
            if (isQueued->exchange(true, std::memory_order_acq_rel)) {
                return;
            }
            const auto send = [callback, isSucceeded]() noexcept {
                try { (*callback)(isSucceeded); }
                catch (...) {}
            };
            if (!Impl::SetOwnerComplete(weakState.lock(), send)) {
                // 已接纳 callback 不能丢失；排队失败以失败终态同步收口。
                try { (*callback)(false); }
                catch (...) {}
            }
        };
    }
    const bool isSent = commandRouter->Dispatch(
        std::move(request),
        std::move(renderedComplete),
        [frames = frameCoordinator](HostCommandRouter::DisplayCheck getApplied,
            HostCompleteCallback complete) {
            return frames && frames->SendDisplayComplete(
                std::move(getApplied), std::move(complete));
        });
    if (isSent && workSignal) (void)workSignal->SendWorkAvailable();
    return isSent;
}

HostAdmission VtkAppHostSession::Impl::SendRequest(
    HostRequest&& request,
    HostResultCallback onComplete)
{
    std::unique_lock<std::recursive_mutex> lock(m_sessionMutex);
    if (ownerThread != std::thread::id{}
        && ownerThread != std::this_thread::get_id()) {
        return { HostAdmissionStatus::Rejected, HostErrorCode::WrongThread,
            "Request must run on the session owner thread." };
    }
    if (!BuildSession() || !commandRouter) {
        return { HostAdmissionStatus::Rejected, HostErrorCode::SessionNotReady,
            "Host session is not ready." };
    }
    // Dispatch 返回前可能产生同步完成。先保存结果，接纳确定后才兑现，
    // 避免拒绝路径误取得回调，也避免持有 Session 锁调用上位机代码。
    struct Completion final {
        enum class Phase { Pending, Accepted, Rejected, Completed };
        std::mutex mutex;
        HostResultCallback callback;
        Phase phase = Phase::Pending;
        std::optional<bool> pending;
    };
    auto completion = std::make_shared<Completion>();
    completion->callback = std::move(onComplete);
    // 发布型请求（网格导入）在同步分发阶段写入正式修订；完成回调可能排队。
    auto publishedRevision = std::make_shared<DataRevisionRef>();
    const HostCompleteCallback sendComplete = [completion, publishedRevision](bool succeeded) {
        HostResultCallback callback;
        {
            const std::lock_guard<std::mutex> guard(completion->mutex);
            if (completion->phase == Completion::Phase::Rejected
                || completion->phase == Completion::Phase::Completed) return;
            if (completion->phase == Completion::Phase::Pending) {
                if (!completion->pending) completion->pending = succeeded;
                return;
            }
            completion->phase = Completion::Phase::Completed;
            callback = std::move(completion->callback);
        }
        if (callback) {
            HostResult result;
            result.isSucceeded = succeeded;
            result.errorCode = succeeded ? HostErrorCode::None
                : HostErrorCode::OperationFailed;
            result.message = succeeded ? std::string{}
                : "The accepted host operation failed.";
            result.dataRevision = *publishedRevision;
            try { callback(std::move(result)); }
            catch (...) {}
        }
    };
    bool accepted = false;
    try {
        accepted = DispatchRequest(std::move(request),
            completion->callback ? sendComplete : HostCompleteCallback{},
            publishedRevision.get());
    }
    catch (...) {
        const std::lock_guard<std::mutex> guard(completion->mutex);
        completion->phase = Completion::Phase::Rejected;
        completion->callback = {};
        return { HostAdmissionStatus::Rejected, HostErrorCode::OperationFailed,
            "The host request raised an exception." };
    }
    std::optional<bool> pending;
    {
        const std::lock_guard<std::mutex> guard(completion->mutex);
        completion->phase = accepted ? Completion::Phase::Accepted : Completion::Phase::Rejected;
        pending = completion->pending;
        if (!accepted) completion->callback = {};
    }
    lock.unlock();
    if (!accepted) return { HostAdmissionStatus::Rejected, HostErrorCode::RequestRejected,
        "The host request was rejected before execution." };
    if (pending) sendComplete(*pending);
    return { HostAdmissionStatus::Accepted, HostErrorCode::None, {} };
}

HostInputResult VtkAppHostSession::Impl::SendInput(
    const HostInputEvent& event)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (ownerThread != std::thread::id{}
        && ownerThread != std::this_thread::get_id()) {
        return {
            false,
            false,
            false,
            HostErrorCode::WrongThread,
            "Host input must run on the session owner thread." };
    }
    // endpoint 从不惰性构建 Session，避免未绑定时由任意调用线程篡取 owner。
    if (!isBuilt || isRendering || stopControl.GetState() != HostInternal::StopState::Running
        || !inputRegistry) {
        return {
            false,
            false,
            false,
            HostErrorCode::SessionNotReady,
            "Host session is not ready for input." };
    }
    return inputRegistry->SendInput(event);
}

std::optional<ImageDescriptor> VtkAppHostSession::Impl::GetImageDescriptor()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    return core.sharedDataMgr->GetImageDescriptor();
}


RoiResult VtkAppHostSession::Impl::SetRoi(const RoiRequest& request)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (ownerThread != std::thread::id{} && ownerThread != std::this_thread::get_id()) return {RoiError::WrongThread};
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    const auto data = core.sharedDataMgr;
    return data->SetRoi(request);
}

RoiOperationResult VtkAppHostSession::Impl::SetRoiOperation(const RoiOperationRequest& request)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (ownerThread!=std::thread::id{} && ownerThread!=std::this_thread::get_id()) return {RoiError::WrongThread};
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    const auto data=core.sharedDataMgr;
    return data->SetRoiOperation(request);
}

std::vector<RoiDescriptor> VtkAppHostSession::Impl::GetRoiDescriptors(bool includeArchived)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    return RoiService::GetDescriptors(core.sharedDataMgr->GetDataGraph(), includeArchived);
}

std::optional<RoiDescriptor> VtkAppHostSession::Impl::GetRoiDescriptor(const DataRevisionRef& ref)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    return RoiService::GetDescriptor(core.sharedDataMgr->GetDataGraph(), ref);
}

RoiSourceInfo VtkAppHostSession::Impl::GetRoiSource(const DataRevisionRef& ref)
{
    RoiSourceInfo info;
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return info;
    const auto graph = core.sharedDataMgr->GetDataGraph();
    if (!graph.view) return info;
    const auto descriptor = RoiService::GetDescriptor(graph, ref);
    if (!descriptor || !GetDataRevisionRefValid(descriptor->definition.source)) return info;
    info.sourceRevision = descriptor->definition.source;
    const auto source = graph.view->GetData(info.sourceRevision);
    if (!source || !source->provenance) return info;
    info.producerId = source->provenance->producerId;
    info.operationId = source->provenance->operationId;
    return info;
}

std::vector<LabelMapDescriptor> VtkAppHostSession::Impl::GetLabelMapDescriptors()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    return LabelMapReader(core.sharedDataMgr->GetDataGraph()).GetDescriptors();
}

std::optional<LabelMapDescriptor> VtkAppHostSession::Impl::GetLabelMapDescriptor(const std::string& id)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return {};
    return LabelMapReader(core.sharedDataMgr->GetDataGraph()).GetDescriptor(id);
}

LabelMapReadResult VtkAppHostSession::Impl::GetLabelMapReadResult(const LabelMapReadRequest& request)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return { LabelMapError::Unavailable, 0, {} };
    return LabelMapReader(core.sharedDataMgr->GetDataGraph()).GetReadResult(request);
}

LabelMapReadChunkResult VtkAppHostSession::Impl::GetLabelMapReadChunk(const LabelMapReadRequest& request, std::size_t voxelOffset)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) return { LabelMapError::Unavailable, 0, 0, false, {} };
    return LabelMapReader(core.sharedDataMgr->GetDataGraph()).GetReadChunk(request, voxelOffset);
}

std::optional<ImageReadState>
VtkAppHostSession::Impl::GetImageReadState()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) {
        return std::nullopt;
    }
    return core.sharedDataMgr->GetImageReadState();
}

ImageReadResult VtkAppHostSession::Impl::GetImageReadResult(
    const std::size_t maxReadBytes)
{
    ImageReadRequest request;
    request.maxBytes = maxReadBytes;
    return GetImageReadResult(request);
}

ImageReadResult VtkAppHostSession::Impl::GetImageReadResult(
    const ImageReadRequest& request)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) {
        return {};
    }
    return core.sharedDataMgr->GetImageReadResult(
        request, TaskStopToken{});
}

ImageReadChunkResult VtkAppHostSession::Impl::GetImageReadChunk(
    const ImageReadRequest& request,
    const std::size_t voxelOffset)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady() || !core.sharedDataMgr) {
        return {};
    }
    return core.sharedDataMgr->GetImageReadChunk(
        request, voxelOffset, TaskStopToken{});
}

HostInternal::ImageReadAdmission VtkAppHostSession::Impl::StartImageRead(
    ImageReadRequest request, ImageReadCallback onComplete)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!onComplete) return HostInternal::ImageReadAdmission::InvalidRequest;
    if (!GetIsReady() || !imageReadRuntime)
        return HostInternal::ImageReadAdmission::Unavailable;
    return imageReadRuntime->StartImageRead(core.sharedDataMgr,
        renderViews.GetTaskExecutor(), std::move(request), std::move(onComplete));
}

std::optional<HostRenderViewState>
VtkAppHostSession::Impl::GetRenderViewState(
    const HostViewTarget& target)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady()) {
        return std::nullopt;
    }
    return renderViews.GetViewState(target);
}

std::vector<HostRenderViewState>
VtkAppHostSession::Impl::GetRenderViewStates()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady()) {
        return {};
    }
    return renderViews.GetViewStates();
}

std::optional<HostSceneViewState>
VtkAppHostSession::Impl::GetSceneViewState(
    const HostViewTarget& target)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady()) {
        return std::nullopt;
    }
    return renderViews.GetSceneViewState(target);
}

std::vector<HostSceneViewState>
VtkAppHostSession::Impl::GetSceneViewStates()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!GetIsReady()) {
        return {};
    }
    return renderViews.GetSceneViewStates();
}

std::optional<HostInternal::FrameSceneState>
VtkAppHostSession::Impl::GetFrameScene(const HostViewTarget& target) const
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    return GetIsReady() ? renderViews.GetFrameScene(target) : std::nullopt;
}

std::vector<HostInternal::FrameSceneState>
VtkAppHostSession::Impl::GetFrameScenes() const
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    return GetIsReady() ? renderViews.GetFrameScenes() : std::vector<HostInternal::FrameSceneState>{};
}

std::optional<HostInternal::StateSnapshot>
VtkAppHostSession::Impl::GetInternalSnapshot() const
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!isBuilt || ownerThread != std::this_thread::get_id()
        || stopControl.GetState() != HostInternal::StopState::Running || !frameCoordinator
        || !core.sharedDataMgr) return std::nullopt;
    try {
        HostInternal::StateSnapshot snapshot;
        snapshot.load = core.sharedDataMgr->GetLoadState();
        snapshot.sessionGeneration = frameCoordinator->GetSessionGeneration();
        const auto operations = featureRuntime.GetOperationStates();
        if (!operations || !isBuilt || stopControl.GetState() != HostInternal::StopState::Running
            || !frameCoordinator || snapshot.sessionGeneration != frameCoordinator->GetSessionGeneration())
            return std::nullopt;
        snapshot.operations = *operations;
        snapshot.scenes = renderViews.GetFrameScenes();
        const auto graph = core.sharedDataMgr->GetDataGraph();
        snapshot.graphCommitId = graph.commitId;
        for (const auto& operation : snapshot.operations) {
            for (const auto& output : operation.outputs) {
                const auto data = graph.view ? graph.view->GetData(output) : nullptr;
                if (!data || data->self != output) return std::nullopt;
            }
        }
        return snapshot;
    }
    catch (...) {
        return std::nullopt;
    }
}

bool VtkAppHostSession::Impl::DetachTimer()
{
    bool isCleared = true;
    auto target = timerTargets.begin();
    while (target != timerTargets.end()) {
        if (renderViews.SetTimerHandler(
                *target, [this]() { OnViewTimer(); })) {
            target = timerTargets.erase(target);
        }
        else {
            isCleared = false;
            ++target;
        }
    }
    return isCleared && timerTargets.empty();
}

bool VtkAppHostSession::Impl::SetSessionTimer(
    const HostInternal::TimerConfig& timerConfig)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (!isBuilt
        || ownerThread != std::this_thread::get_id()) {
        return false;
    }
    if (!timerConfig.isTimerEnabled) {
        return DetachTimer();
    }
    if (config.driveMode == HostDriveMode::HostDriven) return false;
    const auto getTargetSame = [](
        const HostViewTarget& first,
        const HostViewTarget& second) {
        return first.viewId == second.viewId
            && first.isViewRoleUsed == second.isViewRoleUsed
            && (!first.isViewRoleUsed
                || first.viewRole == second.viewRole);
    };

    // 上次补偿若留下双绑定，先按真实记录逐一清理；全部成功后本次请求可继续安装。
    if (timerTargets.size() > 1 && !DetachTimer()) {
        return false;
    }
    if (timerTargets.size() == 1
        && getTargetSame(timerTargets.front(), timerConfig.targetView)) {
        return renderViews.SetTimerHandler(
            timerTargets.front(), [this]() { OnHostTimer(); });
    }

    HostViewTarget nextTarget;
    HostViewTarget oldTarget;
    const bool hadOldTarget = !timerTargets.empty();
    try {
        nextTarget = timerConfig.targetView;
        if (hadOldTarget) oldTarget = timerTargets.front();
        timerTargets.reserve(2);
    }
    catch (...) {
        return false;
    }
    if (!renderViews.SetTimerHandler(
            nextTarget, [this]() { OnHostTimer(); })) {
        return false;
    }
    timerTargets.push_back(std::move(nextTarget));
    if (!hadOldTarget) return true;

    if (!renderViews.SetTimerHandler(
            oldTarget, [this]() { OnViewTimer(); })) {
        // 只有新 handler 的补偿清理确实成功，才能从实际绑定记录中移除它。
        if (renderViews.SetTimerHandler(
                timerTargets.back(), [this]() { OnViewTimer(); })) {
            timerTargets.pop_back();
        }
        else {
            // 新旧 handler 都仍存在；Session 保留两个真实目标并进入统一
            // StopPending，避免继续对外表现为健康 Running。
            stopControl.SetState(HostInternal::StopState::StopPending);
        }
        return false;
    }
    timerTargets.erase(timerTargets.begin());
    return true;
}

void VtkAppHostSession::Impl::SendFeatureTicks() noexcept
{
    featureRuntime.SendFeatureTicks();
}

void VtkAppHostSession::Impl::SendOwnerCompletions(const bool isStopping) noexcept
{
    std::vector<std::function<void()>> completes;
    if (ownerCompleteState) {
        const std::lock_guard<std::mutex> lock(
            ownerCompleteState->mutex);
        if (ownerCompleteState->isActive || isStopping) {
            completes.swap(ownerCompleteState->completes);
        }
    }
    for (auto& complete : completes) {
        try {
            complete();
        }
        catch (...) {
        }
    }
}

void VtkAppHostSession::Impl::OnViewTimer()
{
    (void)RunNativeFrame(true);
}

void VtkAppHostSession::Impl::OnHostTimer()
{
    (void)RunNativeFrame(false);
}

bool VtkAppHostSession::Impl::RunNativeFrame(bool viewTimer)
{
    struct Retirement {
        std::unique_ptr<Impl> owner;
        ~Retirement() { (void)Impl::SendOwnerStop(owner); }
    } retirement;
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (config.driveMode == HostDriveMode::HostDriven || ownerThread != std::this_thread::get_id()
        || !frameCoordinator || !GetIsReady() || isFrameExecuting
        || (viewTimer && !timerTargets.empty())) return false;
    const auto frames = frameCoordinator;
    const auto enclosingRetirement = nativeFrameRetirement;
    if (!enclosingRetirement) nativeFrameRetirement = &retirement.owner;
    isFrameExecuting = true;
    bool ready = false;
    try {
        ready = frames->FlushOnOwnerTick(true)
            == HostFrameCoordinator::FlushStatus::Completed;
    } catch (...) {}
    isFrameExecuting = false;
    nativeFrameRetirement = enclosingRetirement;
    if (retirement.owner) return false;
    if (stopControl.GetState() == HostInternal::StopState::StopRequested
        || (enclosingRetirement && *enclosingRetirement)) {
        (void)Stop();
        return false;
    }
    return ready;
}

bool VtkAppHostSession::Impl::ActivateSession()
{
    struct Retirement {
        std::unique_ptr<Impl> owner;
        ~Retirement() { (void)Impl::SendOwnerStop(owner); }
    } retirement;
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (config.driveMode != HostDriveMode::Native
        || ownerThread != std::this_thread::get_id()
        || !frameCoordinator || !GetIsReady() || isFrameExecuting) return false;
    const auto frames = frameCoordinator;
    const auto enclosingRetirement = nativeFrameRetirement;
    if (!enclosingRetirement) nativeFrameRetirement = &retirement.owner;
    isFrameExecuting = true;
    bool ready = false;
    try {
        const auto status = frames->FlushOnOwnerTick(true);
        if (status == HostFrameCoordinator::FlushStatus::Completed
            && frameCoordinator == frames && GetIsReady()) {
            ready = renderViews.SetInputsEnabled(true) && GetIsReady();
            if (!ready && GetIsReady()) (void)renderViews.SetInputsEnabled(false);
        }
    } catch (...) {}
    SendPendingFrameWork();
    isFrameExecuting = false;
    nativeFrameRetirement = enclosingRetirement;
    if (retirement.owner) return false;
    if (stopControl.GetState() == HostInternal::StopState::StopRequested
        || (enclosingRetirement && *enclosingRetirement)) {
        (void)Stop();
        return false;
    }
    return ready;
}

void VtkAppHostSession::Impl::SendImageReadComplete(const bool isStopping) noexcept
{
    // 回调可重入 Stop/rebuild；局部共享拥有保持当前分发器存活。
    const auto runtime = imageReadRuntime;
    if (runtime) runtime->SendComplete(isStopping);
}

bool VtkAppHostSession::Impl::AttachFeature(const std::shared_ptr<HostFeatureEntry>& feature)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    const bool canChange = !isFrameExecuting || config.driveMode==HostDriveMode::Native;
    return isBuilt && canChange && ownerThread == std::this_thread::get_id()
        && featureRuntime.AttachFeature(feature);
}

bool VtkAppHostSession::Impl::DetachFeature(const HostFeatureEntry& feature)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    // Native frame callbacks have always supported unsubscribing observers
    // and draining a feature. Whole-session retirement is deferred by Stop().
    const bool canChange = !isFrameExecuting || config.driveMode==HostDriveMode::Native;
    if (!isBuilt || !canChange || ownerThread != std::this_thread::get_id()) return false;
    const auto result = featureRuntime.DetachFeature(feature);
    if (result == HostFeatureRuntime::DetachResult::StopPending)
        stopControl.SetState(HostInternal::StopState::StopPending);
    return result == HostFeatureRuntime::DetachResult::Detached;
}

bool VtkAppHostSession::Impl::DetachFeatures()
{
    return featureRuntime.DetachFeatures();
}

void VtkAppHostSession::Impl::SendStopRetry(std::weak_ptr<OwnerCompleteState> weak,
    const std::function<bool(std::function<void()>)>& dispatch, Impl* owner) noexcept
{
    const auto state = weak.lock();
    if (!state || !dispatch) return;
    {
        const std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->isActive || state->isStopRetryQueued) return;
        state->isStopRetryQueued = true;
    }
    try {
        if (dispatch([owner, weak] {
                const auto state = weak.lock();
                if (!state) return;
                {
                    const std::lock_guard<std::mutex> lock(state->mutex);
                    if (!state->isActive) return;
                    state->isStopRetryQueued = false;
                }
                const auto current = owner->stopControl.GetState();
                if (current == HostInternal::StopState::Stopping || current == HostInternal::StopState::StopPending)
                    (void)owner->Stop();
            })) return;
    } catch (...) {}
    const std::lock_guard<std::mutex> lock(state->mutex);
    state->isStopRetryQueued = false;
}

void VtkAppHostSession::Impl::StopSharedUploadContexts() noexcept
{
    // 契约：Stop 有界返回并排空所有已提交任务（含已放弃的 fence）；
    // 重复 Stop 不应产生新任务。这里只在 owner thread 调用。
    for (auto& entry : sharedUploadContexts) {
        if (!entry.second || stoppedSharedUploads.count(entry.first)) continue;
        try {
            entry.second->Stop();
        }
        catch (...) {
            // 宿主实现违反“不得抛异常”；保留未标记状态，下一次 Stop 重试。
            continue;
        }
        stoppedSharedUploads.insert(entry.first);
    }
}

bool VtkAppHostSession::Impl::Stop() noexcept
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (featureRuntime.GetIsChanging()) return false;
    if (stopControl.GetState() == HostInternal::StopState::Stopping) return false;
    if (ownerThread != std::thread::id{}
        && ownerThread != std::this_thread::get_id()) {
        stopControl.SetState(HostInternal::StopState::StopRequested);
        return false;
    }

    if (workSignal) workSignal->Stop();
    if (isFrameExecuting) {
        stopControl.SetState(HostInternal::StopState::StopRequested);
        if (frameCoordinator) frameCoordinator->Stop();
        return false;
    }
    stopControl.SetState(HostInternal::StopState::Stopping);
    try {
        (void)RenderFrameLifetime::PollAll();
        // P0 首先关闭普通 frame admission 与输入 gate；清理失败时保持
        // StopPending，但不再恢复可交互状态。
        if (frameCoordinator) frameCoordinator->Stop();
        if (isBuilt && !renderViews.SetInputsEnabled(false)) {
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        if(inputRegistry)if(const auto c=inputRegistry->GetController())InteractionControllerAccess::Stop(*c);
        // No new frames may submit uploads. Drain providers before retiring
        // strategies or asking Features to release their source leases.
        StopSharedUploadContexts();
        if (!renderViews.SetDataTasksStopping()) {
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        // Feature 退休需要数据租约已释放，而 render lane 的已派发请求仍持有
        // 输入租约；因此在退休前先停 render lane。
        //
        // 异步关闭契约：宿主提供 sendOwnerTask 时，表示它承诺在 owner 线程持续
        // 泵送 owner 任务（TestWindow/QtHostPump 的关闭控制器即按 100 ms 节奏
        // 重发 Stop 并调用 DrainPendingStops）。此时这里只提交取消并做 0 ms
        // 状态查询，未完成立即返回 StopPending，绝不在 owner/UI 线程等待 worker；
        // 后续同节奏重试。未提供该派发器的调用方保持原有 2 s 有界等待语义。
        // StopLease 在 StopRenderTasks 成功（各 lane 均已停）之后才执行，其内部
        // 同样带 deadline 的 StopTasks/resources->Stop 谓词已满足，不再产生等待。
        const auto taskDeadline = config.sendOwnerTask
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::now() + std::chrono::seconds(2);
        const bool render_tasksStopped = renderViews.StopRenderTasks(taskDeadline);
        if (!render_tasksStopped) {
            SendDiagnostic("[Host] Stop pending at render tasks.");
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        // 全部 Feature 的停止需要反复解除生产者/消费者依赖。ROI 正式状态属于
        // Host 数据服务，编辑器卸载只释放交互；临时 ROI 由组合根在此退休。
        if (core.sharedDataMgr)
            (void)RoiService::ReleaseTransientScopes(*core.sharedDataMgr, roiReleasingScopes);
        const bool areFeaturesDetached = DetachFeatures();
        const bool areRoisReleased = !core.sharedDataMgr
            || RoiService::ReleaseTransientScopes(*core.sharedDataMgr, roiReleasingScopes);
        if (!areFeaturesDetached || !areRoisReleased) {
            SendDiagnostic("[Host] Stop pending at data tasks / feature detach.");
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        if (inputRegistry && !inputRegistry->Stop()) {
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        const bool render_leaseStopped = renderViews.StopLease();
        if (!render_leaseStopped) {
            SendDiagnostic("[Host] Stop pending at render view lease.");
            stopControl.SetState(HostInternal::StopState::StopPending);
            return false;
        }
        // StopLease 成功后 timer 与 executor 都已停止；必须在任何后续可失败清理前，
        // 由当前 owner thread 兑现已接纳图像读取的唯一终态回调。
        // 先关闭 completion admission，再排空已接纳队列；回调重入和并发晚到
        // 不得返回成功后被下面的清理丢弃。
        if (ownerCompleteState) {
            const std::lock_guard<std::mutex> completeLock(ownerCompleteState->mutex);
            ownerCompleteState->isActive = false;
        }
        SendImageReadComplete(true);
        SendOwnerCompletions(true);
        endpoints.clear();
        timerTargets.clear();
        (void)featureRuntime.StopOwner();

        if (ownerCompleteState) {
            const std::lock_guard<std::mutex> lock(
                ownerCompleteState->mutex);
            ownerCompleteState->isActive = false;
            ownerCompleteState->completes.clear();
        }
        inputRegistry.reset();
        commandRouter.reset();
        frameCoordinator.reset();
        // 策略与视图注册表均已随 StopLease 释放 provider 引用；这里清空
        // 会话自身持有的最后一份，Stop 返回后 provider 可由宿主回收。
        sharedUploadContexts.clear();
        stoppedSharedUploads.clear();
        imageReadRuntime.reset();
        core = {};
        isBuilt = false;
        ownerThread = {};
        stopControl.SetState(HostInternal::StopState::Stopped);
        return true;
    }
    catch (...) {
        stopControl.SetState(HostInternal::StopState::StopPending);
        return false;
    }
}

bool VtkAppHostSession::Impl::GetIsStopped() const noexcept
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    return !isBuilt
        && stopControl.GetState() == HostInternal::StopState::Stopped
        && ownerThread == std::thread::id{}
        && endpoints.empty()
        && !frameCoordinator
        && !inputRegistry
        && featureRuntime.GetIsEmpty();
}

bool VtkAppHostSession::Impl::GetIsReady() const noexcept
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    return isBuilt
        && stopControl.GetState() == HostInternal::StopState::Running
        && ownerThread == std::this_thread::get_id();
}

HostInternal::StopState VtkAppHostSession::Impl::GetSessionStopState() const noexcept
{
    return stopControl.GetState();
}

VtkAppHostSession::Impl::StopToken
VtkAppHostSession::Impl::GetStopToken() noexcept
{
    StopToken token = 0;
    while (token == 0) {
        token = s_nextStopToken.fetch_add(
            1, std::memory_order_relaxed);
    }
    return token;
}

bool VtkAppHostSession::Impl::SetPendingStop(
    std::unique_ptr<Impl>& impl,
    const StopToken token) noexcept
{
    if (!impl || token == 0) return false;

    // 诊断必须发生在调用方仍持有强 owner 时，不能在转移后继续使用 Impl 裸地址。
    impl->stopControl.SetState(HostInternal::StopState::StopPending);
    impl->SendDiagnostic("[Host] Session entered StopPending.");

    std::unique_ptr<PendingStopEntry> entry;
    try {
        entry = std::make_unique<PendingStopEntry>();
        entry->token = token;
        entry->ownerThread = impl->ownerThread;
        entry->impl = std::move(impl);

        auto& storage = GetPendingStopStorage();
        const std::lock_guard<std::mutex> lock(storage.mutex);
        const auto duplicate = std::find_if(
            storage.entries.begin(),
            storage.entries.end(),
            [token](const auto& current) {
                return current && current->token == token;
            });
        if (duplicate != storage.entries.end()) {
            impl = std::move(entry->impl);
            return false;
        }
        storage.entries.push_back(std::move(entry));
        return true;
    }
    catch (...) {
        if (entry && !impl) {
            impl = std::move(entry->impl);
        }
        return false;
    }
}

bool VtkAppHostSession::Impl::SendPendingStop(
    const StopToken token) noexcept
{
    if (token == 0) return false;

    std::unique_ptr<Impl> pending;
    {
        auto& storage = GetPendingStopStorage();
        const std::lock_guard<std::mutex> lock(storage.mutex);
        const auto entry = std::find_if(
            storage.entries.begin(),
            storage.entries.end(),
            [token](const auto& current) {
                return current && current->token == token;
            });
        if (entry == storage.entries.end()) {
            // 延迟或重复 dispatcher callback 天然幂等。
            return true;
        }
        if (!(*entry)->impl) {
            // 另一个 owner-thread pump 已经接管该 token。
            return true;
        }
        const auto currentThread = std::this_thread::get_id();
        if ((*entry)->ownerThread != std::thread::id{}
            && (*entry)->ownerThread != currentThread) {
            return false;
        }
        pending = std::move((*entry)->impl);
    }

    const bool isStopped = pending->Stop();
    pending->SendDiagnostic(isStopped
        ? "[Host] StopPending session released on the owner thread."
        : "[Host] StopPending retry failed; the owner reaper retained the session.");

    auto& storage = GetPendingStopStorage();
    const std::lock_guard<std::mutex> lock(storage.mutex);
    const auto entry = std::find_if(
        storage.entries.begin(),
        storage.entries.end(),
        [token](const auto& current) {
            return current && current->token == token;
        });
    if (entry == storage.entries.end()) {
        // 只有本函数能移除正在处理的空 entry；若不变量被破坏，立即失败而不触碰其他 token。
        return false;
    }
    if (isStopped) {
        storage.entries.erase(entry);
        return true;
    }
    (*entry)->impl = std::move(pending);
    return false;
}

bool VtkAppHostSession::Impl::DrainPendingStops() noexcept
{
    std::vector<StopToken> pendingTokens;
    try {
        const auto currentThread = std::this_thread::get_id();
        auto& storage = GetPendingStopStorage();
        const std::lock_guard<std::mutex> lock(storage.mutex);
        pendingTokens.reserve(storage.entries.size());
        for (const auto& entry : storage.entries) {
            if (entry && entry->impl
                && (entry->ownerThread == std::thread::id{}
                    || entry->ownerThread == currentThread)) {
                pendingTokens.push_back(entry->token);
            }
        }
    }
    catch (...) {
        return false;
    }

    bool isComplete = true;
    for (const StopToken token : pendingTokens) {
        isComplete = SendPendingStop(token) && isComplete;
    }
    return isComplete;
}

std::size_t VtkAppHostSession::Impl::GetPendingSessionStopCount() noexcept
{
    auto& storage = GetPendingStopStorage();
    const std::lock_guard<std::mutex> lock(storage.mutex);
    return storage.entries.size();
}

bool VtkAppHostSession::Impl::SendOwnerStop(
    std::unique_ptr<Impl>& impl) noexcept
{
    if (!impl) return true;
    // The native entry keeps the dying session alive until its stack has
    // released the mutex and returned from any standalone interaction loop.
    auto* retirement = impl->ownerThread == std::this_thread::get_id()
        ? impl->nativeFrameRetirement : nullptr;
    const bool stopped = impl->Stop();
    if (retirement) {
        *retirement = std::move(impl);
        return true;
    }
    if (stopped) {
        impl.reset();
        return true;
    }
    std::function<bool(std::function<void()>)> sendOwnerTask;
    try { sendOwnerTask = impl->config.sendOwnerTask; }
    catch (...) {
    }
    if (!sendOwnerTask) {
        impl->SendDiagnostic(
            "[Host] Owner Stop dispatcher is missing; use DrainPendingStops() on the owner thread.");
        const StopToken token = GetStopToken();
        (void)SetPendingStop(impl, token);
        return false;
    }

    const StopToken token = GetStopToken();
    if (!SetPendingStop(impl, token)) return false;

    try {
        const bool isSent = sendOwnerTask([token]() {
            (void)SendPendingStop(token);
        });
        if (!isSent) {
            std::cerr
                << "[Host] Owner-thread Stop was rejected; "
                << "the owner reaper retained the session.\n";
        }
        return isSent;
    }
    catch (...) {
        std::cerr
            << "[Host] Owner-thread Stop dispatch failed; "
            << "the owner reaper retained the session.\n";
        return false;
    }
}

VtkAppHostSession::VtkAppHostSession(HostSessionConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config)))
{
    RegisterSessionAccess(this, static_cast<HostInternal::HostSessionAccess*>(m_impl.get()));
}

VtkAppHostSession::~VtkAppHostSession()
{
    // 先移除公开 owner 地址索引，再停止/转移实现，避免析构期间残留悬垂映射。
    UnregisterSessionAccess(this);
    (void)Impl::SendOwnerStop(m_impl);
}
VtkAppHostSession::VtkAppHostSession(
    VtkAppHostSession&& other) noexcept
    : m_impl(std::move(other.m_impl))
{
    MoveSessionAccess(&other, this,
        static_cast<HostInternal::HostSessionAccess*>(m_impl.get()), nullptr);
}
VtkAppHostSession& VtkAppHostSession::operator=(
    VtkAppHostSession&& other) noexcept
{
    if (this == &other) return *this;
    // 先摘除索引并移出旧实现，旧实现停止回调期间不会经 this 拿到垂死对象。
    auto oldImpl = std::move(m_impl);
    UnregisterSessionAccess(this);
    (void)Impl::SendOwnerStop(oldImpl);
    m_impl = std::move(other.m_impl);
    // 同一把锁内清 moved-from 并登记新映射，消除短暂空窗。
    MoveSessionAccess(&other, this,
        static_cast<HostInternal::HostSessionAccess*>(m_impl.get()), nullptr);
    return *this;
}

HostInternal::HostSessionAccess* HostInternal::HostSessionAccess::Get(
    VtkAppHostSession& session) noexcept
{
    return FindSessionAccess(&session);
}

const HostInternal::HostSessionAccess* HostInternal::HostSessionAccess::Get(
    const VtkAppHostSession& session) noexcept
{
    return FindSessionAccess(&session);
}

std::size_t HostInternal::HostSessionAccess::GetSessionAccessRegistrySize() noexcept
{
    return GetSessionAccessCount();
}

HostInternal::HostSessionAccess* HostInternal::GetHostSessionAccess(
    VtkAppHostSession& session) noexcept
{
    return HostSessionAccess::Get(session);
}

const HostInternal::HostSessionAccess* HostInternal::GetHostSessionAccess(
    const VtkAppHostSession& session) noexcept
{
    return HostSessionAccess::Get(session);
}

bool VtkAppHostSession::BuildSession()
{
    return m_impl && m_impl->BuildSession();
}

std::shared_ptr<InteractionController> VtkAppHostSession::GetInteractionController() {
    if(!m_impl||!BuildSession()||m_impl->ownerThread!=std::this_thread::get_id())return {};
    return m_impl->inputRegistry?m_impl->inputRegistry->GetController():nullptr;
}

bool VtkAppHostSession::AttachFeature(
    const std::shared_ptr<HostFeatureEntry>& feature)
{
    return m_impl && m_impl->AttachFeature(feature);
}

bool VtkAppHostSession::DetachFeature(
    const HostFeatureEntry& feature)
{
    return m_impl && m_impl->DetachFeature(feature);
}

HostWaitStatus VtkAppHostSession::WaitUntil(
    const std::function<bool()>& isDone,
    const HostWaitParams& params)
{
    if (!m_impl || !isDone) return HostWaitStatus::NotReady;
    {
        const std::lock_guard<std::recursive_mutex> lock(m_impl->m_sessionMutex);
        if (!m_impl->BuildSession()
            || m_impl->ownerThread != std::this_thread::get_id()) {
            return HostWaitStatus::NotReady;
        }
    }
    const auto started = std::chrono::steady_clock::now();
    const auto poll = params.pollInterval > std::chrono::milliseconds::zero()
        ? params.pollInterval : std::chrono::milliseconds(1);
    for (;;) {
        (void)SendUpdates();
        bool isComplete = false;
        try { isComplete = isDone(); }
        catch (...) { return HostWaitStatus::NotReady; }
        if (isComplete) return HostWaitStatus::Completed;
        if (GetIsStopped()) return HostWaitStatus::NotReady;
        bool isCancelled = false;
        if (params.getCancelled) {
            try { isCancelled = params.getCancelled(); }
            catch (...) { isCancelled = true; }
        }
        if (isCancelled) return HostWaitStatus::Cancelled;
        if (params.timeout <= std::chrono::milliseconds::zero()) {
            return HostWaitStatus::Timeout;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        if (elapsed >= params.timeout) return HostWaitStatus::Timeout;
        const auto remaining = params.timeout - elapsed;
        std::this_thread::sleep_for(std::min(poll, remaining));
    }
}

HostAdmission VtkAppHostSession::SendRequest(
    HostRequest&& request,
    HostResultCallback onComplete)
{
    return m_impl ? m_impl->SendRequest(std::move(request), std::move(onComplete))
        : HostAdmission{HostAdmissionStatus::Rejected, HostErrorCode::SessionNotReady,
            "Host session is not available."};
}

const std::vector<HostRenderViewEndpoint>&
VtkAppHostSession::GetRenderViewEndpoints()
{
    static const std::vector<HostRenderViewEndpoint> empty;
    if (!m_impl) return empty;
    const std::lock_guard<std::recursive_mutex> lock(
        m_impl->m_sessionMutex);
    if (!m_impl->GetIsReady()) {
        return empty;
    }
    return m_impl->endpoints;
}

const HostRenderViewEndpoint*
VtkAppHostSession::GetRenderViewEndpoint(
    const std::string& viewId)
{
    if (!m_impl) return nullptr;
    const std::lock_guard<std::recursive_mutex> lock(
        m_impl->m_sessionMutex);
    if (!m_impl->GetIsReady()) {
        return nullptr;
    }
    for (const auto& endpoint : m_impl->endpoints) {
        if (endpoint.id == viewId) {
            return &endpoint;
        }
    }
    return nullptr;
}

const HostRenderViewEndpoint*
VtkAppHostSession::GetPrimaryEndpoint()
{
    if (!m_impl) return nullptr;
    const std::lock_guard<std::recursive_mutex> lock(
        m_impl->m_sessionMutex);
    if (!m_impl->GetIsReady()) {
        return nullptr;
    }
    for (const auto& endpoint : m_impl->endpoints) {
        if (endpoint.role == HostRenderViewRole::Primary3D) {
            return &endpoint;
        }
    }
    for (const auto& endpoint : m_impl->endpoints) {
        if (endpoint.role
            == HostRenderViewRole::Composite3D) {
            return &endpoint;
        }
    }
    return m_impl->endpoints.empty()
        ? nullptr : &m_impl->endpoints.front();
}

HostInputEndpoint* VtkAppHostSession::GetInputEndpoint() noexcept
{
    return m_impl ? &m_impl->inputEndpoint : nullptr;
}

bool VtkAppHostSession::Stop() noexcept
{
    return !m_impl || m_impl->Stop();
}

bool VtkAppHostSession::GetIsStopped() const noexcept
{
    return !m_impl || m_impl->GetIsStopped();
}

bool HostInternal::HostSessionAccess::DrainPendingStops() noexcept
{
    const auto drain = g_drainPendingStops.load(std::memory_order_acquire);
    return drain ? drain() : true;
}

std::size_t HostInternal::HostSessionAccess::GetPendingSessionStopCount() noexcept
{
    const auto count = g_pendingSessionStopCount.load(std::memory_order_acquire);
    return count ? count() : 0;
}

std::optional<HostRenderViewState>
VtkAppHostSession::GetRenderViewState(
    const HostViewTarget& target)
{
    return m_impl
        ? m_impl->GetRenderViewState(target)
        : std::nullopt;
}

std::vector<HostRenderViewState>
VtkAppHostSession::GetRenderViewStates()
{
    return m_impl ? m_impl->GetRenderViewStates()
        : std::vector<HostRenderViewState>{};
}

std::optional<HostSceneViewState>
VtkAppHostSession::GetSceneViewState(
    const HostViewTarget& target)
{
    return m_impl
        ? m_impl->GetSceneViewState(target)
        : std::nullopt;
}

std::vector<HostSceneViewState>
VtkAppHostSession::GetSceneViewStates()
{
    return m_impl
        ? m_impl->GetSceneViewStates()
        : std::vector<HostSceneViewState>{};
}

std::optional<ImageReadState>
VtkAppHostSession::GetImageReadState()
{
    return m_impl
        ? m_impl->GetImageReadState()
        : std::optional<ImageReadState>{};
}

ImageReadResult VtkAppHostSession::GetImageReadResult(
    const std::size_t maxReadBytes)
{
    return m_impl
        ? m_impl->GetImageReadResult(maxReadBytes)
        : ImageReadResult{};
}

ImageReadResult VtkAppHostSession::GetImageReadResult(
    const ImageReadRequest& request)
{
    return m_impl
        ? m_impl->GetImageReadResult(request)
        : ImageReadResult{};
}

ImageReadChunkResult VtkAppHostSession::GetImageReadChunk(
    const ImageReadRequest& request,
    const std::size_t voxelOffset)
{
    return m_impl
        ? m_impl->GetImageReadChunk(request, voxelOffset)
        : ImageReadChunkResult{};
}

ImageReadAdmissionResult VtkAppHostSession::StartImageReadAdmission(
    ImageReadRequest request,
    ImageReadCallback onComplete)
{
    if (!m_impl) {
        return { ImageReadAdmissionStatus::Rejected,
            ImageReadRejectionReason::Unavailable, "image read unavailable" };
    }
    switch (m_impl->StartImageRead(
        std::move(request), std::move(onComplete))) {
    case HostInternal::ImageReadAdmission::Accepted:
        return { ImageReadAdmissionStatus::Accepted,
            ImageReadRejectionReason::InvalidRequest, {} };
    case HostInternal::ImageReadAdmission::InvalidRequest:
        return { ImageReadAdmissionStatus::Rejected,
            ImageReadRejectionReason::InvalidRequest, "image read request invalid" };
    case HostInternal::ImageReadAdmission::Busy:
    case HostInternal::ImageReadAdmission::QueueFull:
    case HostInternal::ImageReadAdmission::Stopping:
        return { ImageReadAdmissionStatus::Rejected,
            ImageReadRejectionReason::Busy, "image read busy" };
    case HostInternal::ImageReadAdmission::Unavailable:
        return { ImageReadAdmissionStatus::Rejected,
            ImageReadRejectionReason::Unavailable, "image read unavailable" };
    }
    return { ImageReadAdmissionStatus::Rejected,
        ImageReadRejectionReason::Unavailable, "image read unavailable" };
}

std::optional<ImageDescriptor> VtkAppHostSession::GetImageDescriptor()
{
    return m_impl ? m_impl->GetImageDescriptor() : std::optional<ImageDescriptor>{};
}

std::optional<HostDataCatalog> VtkAppHostSession::GetDataCatalog(const DataQuery& query) const
{
    if (!m_impl) return {};
    const std::lock_guard<std::recursive_mutex> lock(m_impl->m_sessionMutex);
    if (!m_impl->GetIsReady() || m_impl->ownerThread != std::this_thread::get_id()
        || !m_impl->core.sharedDataMgr) return {};
    const auto graph = m_impl->core.sharedDataMgr->GetDataGraph();
    if (!graph.view) return {};
    const auto values = graph.view->GetDataQuery(query);
    HostDataCatalog catalog;
    catalog.commitId = values.commitId;
    catalog.data.reserve(values.data.size());
    for (const auto& data : values.data) if (data)
        catalog.data.push_back({data->self, data->type, data->inputs, data->provenance});
    return catalog;
}

std::optional<ImageDescriptor> VtkAppHostSession::GetImageDescriptor(const DataRevisionRef& revision)
{
    if (!m_impl || !GetDataRevisionRefValid(revision)) return {};
    const std::lock_guard<std::recursive_mutex> lock(m_impl->m_sessionMutex);
    if (!m_impl->GetIsReady() || m_impl->ownerThread != std::this_thread::get_id()
        || !m_impl->core.sharedDataMgr) return {};
    const auto graph = m_impl->core.sharedDataMgr->GetDataGraph();
    const auto data = graph.view ? graph.view->GetData(revision) : DataSnapshot{};
    const auto* image = data ? dynamic_cast<const ImageGrid3DPayload*>(data->payload.get()) : nullptr;
    if (!image || !image->GetValid()) return {};
    const auto& geometry = image->GetGeometry();
    ImageDescriptor descriptor;
    descriptor.dataRevision = revision;
    descriptor.metadata = image->GetMetadata();
    descriptor.dims = geometry.dimensions;
    descriptor.extent = geometry.extent;
    descriptor.spacing = geometry.spacing;
    descriptor.origin = geometry.origin;
    descriptor.direction = geometry.direction;
    descriptor.scalarRange = image->GetScalarRange();
    descriptor.valueType = image->GetValueType();
    descriptor.componentBytes = GetImageValueBytes(descriptor.valueType);
    descriptor.componentCount = image->GetComponentCount();
    const auto binding = graph.view->GetDataBinding(primaryVolumeBinding);
    if (binding && binding->target == revision) descriptor.bindingRevision = binding->revision;
    return descriptor;
}

RoiResult VtkAppHostSession::SetRoi(const RoiRequest& request)
{
    return m_impl ? m_impl->SetRoi(request) : RoiResult{};
}

RoiOperationResult VtkAppHostSession::SetRoiOperation(const RoiOperationRequest& request)
{
    return m_impl ? m_impl->SetRoiOperation(request):RoiOperationResult{};
}

std::vector<RoiDescriptor> VtkAppHostSession::GetRoiDescriptors(bool includeArchived)
{
    return m_impl ? m_impl->GetRoiDescriptors(includeArchived) : std::vector<RoiDescriptor>{};
}

std::optional<RoiDescriptor> VtkAppHostSession::GetRoiDescriptor(const DataRevisionRef& ref)
{
    return m_impl ? m_impl->GetRoiDescriptor(ref) : std::optional<RoiDescriptor>{};
}

RoiSourceInfo VtkAppHostSession::GetRoiSource(const DataRevisionRef& ref)
{
    return m_impl ? m_impl->GetRoiSource(ref) : RoiSourceInfo{};
}

std::vector<LabelMapDescriptor> VtkAppHostSession::GetLabelMapDescriptors()
{
    return m_impl ? m_impl->GetLabelMapDescriptors() : std::vector<LabelMapDescriptor>{};
}

std::optional<LabelMapDescriptor> VtkAppHostSession::GetLabelMapDescriptor(const std::string& id)
{
    return m_impl ? m_impl->GetLabelMapDescriptor(id) : std::optional<LabelMapDescriptor>{};
}

LabelMapReadResult VtkAppHostSession::GetLabelMapReadResult(const LabelMapReadRequest& request)
{
    return m_impl ? m_impl->GetLabelMapReadResult(request) : LabelMapReadResult{ LabelMapError::Unavailable, 0, {} };
}

LabelMapReadChunkResult VtkAppHostSession::GetLabelMapReadChunk(const LabelMapReadRequest& request, std::size_t voxelOffset)
{
    return m_impl ? m_impl->GetLabelMapReadChunk(request, voxelOffset) : LabelMapReadChunkResult{ LabelMapError::Unavailable, 0, 0, false, {} };
}


HostInternal::UpdateResult VtkAppHostSession::Impl::UpdateFrame()
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    HostInternal::UpdateResult result;
    if (!isBuilt || stopControl.GetState() != HostInternal::StopState::Running) {
        result.status = HostInternal::UpdateStatus::Stopped;
        return result;
    }
    if (config.driveMode != HostDriveMode::HostDriven
        || ownerThread != std::this_thread::get_id()) return result;
    if (isFrameExecuting) {
        result.status = HostInternal::UpdateStatus::Deferred;
        return result;
    }
    isFrameExecuting = true;
    if (workSignal) workSignal->SendUpdates();
    const auto frames = frameCoordinator;
    try {
        (void)RenderFrameLifetime::PollAll();
        const auto status = frames->SendUpdates();
        result.sceneEpoch = frames->GetCommittedEpoch();
        result.renderViewIds = renderViews.GetRenderViewIds();
        switch (status) {
        case HostFrameCoordinator::FlushStatus::Completed:
            result.status = HostInternal::UpdateStatus::Completed; break;
        case HostFrameCoordinator::FlushStatus::Deferred:
        case HostFrameCoordinator::FlushStatus::RenderPending:
            result.status = HostInternal::UpdateStatus::Deferred; break;
        case HostFrameCoordinator::FlushStatus::Stopped:
            result.status = HostInternal::UpdateStatus::Stopped; break;
        default: break;
        }
    }
    catch (...) { result.status = HostInternal::UpdateStatus::Failed; }
    SendPendingFrameWork();
    isFrameExecuting = false;
    if (stopControl.GetState() == HostInternal::StopState::StopRequested) {
        (void)Stop();
        result.status = HostInternal::UpdateStatus::Stopped;
        result.renderViewIds.clear();
    }
    return result;
}

void VtkAppHostSession::Impl::SendPendingFrameWork() noexcept
{
    // 仅实际未完成的 GPU 栅栏续约 owner 更新，隐藏视图的待绘制需求不会触发空转。
    if(workSignal)for(const auto& endpoint:endpoints)
        if(RenderFrameLifetime::GetHasPending(endpoint.renderWindow)) {
            (void)workSignal->SendWorkAvailable();break;
        }
}

HostInternal::RenderResult VtkAppHostSession::Impl::RenderFrame(
    const HostInternal::RenderRequest& request)
{
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    HostInternal::RenderResult result;
    if (!isBuilt || stopControl.GetState() != HostInternal::StopState::Running) {
        result.status = HostInternal::RenderStatus::Stopped;
        return result;
    }
    if (config.driveMode != HostDriveMode::HostDriven
        || ownerThread != std::this_thread::get_id()) return result;
    if (isFrameExecuting) {
        result.status = HostInternal::RenderStatus::Deferred;
        return result;
    }
    isFrameExecuting = true;
    isRendering = true;
    try {
        result = renderViews.SendFrameRender(request, [this] {
            return stopControl.GetState() == HostInternal::StopState::Running;
        });
    }
    catch (...) { result.status = HostInternal::RenderStatus::Failed; }
    SendPendingFrameWork();
    isRendering = false;
    isFrameExecuting = false;
    if (stopControl.GetState() == HostInternal::StopState::StopRequested) {
        (void)Stop();
        result.status = HostInternal::RenderStatus::Stopped;
    }
    return result;
}

bool VtkAppHostSession::SendUpdates()
{
    return HostInternal::UpdateFrame(*this).status == HostInternal::UpdateStatus::Completed;
}

bool VtkAppHostSession::SendRender(const std::vector<std::string>& viewIds)
{
    const auto status = HostInternal::RenderFrame(*this, HostInternal::RenderRequest{viewIds}).status;
    return status == HostInternal::RenderStatus::Rendered || status == HostInternal::RenderStatus::Unchanged;
}

RoiArchiveReadResult VtkAppHostSession::Impl::GetRoiArchiveReader(const std::vector<RoiArchiveSelection>& selection){
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if(ownerThread!=std::thread::id{} && ownerThread!=std::this_thread::get_id())return {RoiError::WrongThread};
    if(!GetIsReady() || !core.sharedDataMgr)return {};
    return RoiService::GetArchiveReader(core.sharedDataMgr->GetDataGraph(),selection);
}
RoiArchiveRestoreResult VtkAppHostSession::Impl::LoadRoiArchiveReader(const RoiArchiveReader& reader,const std::vector<RoiSourceMapping>& mappings,const RoiArchiveRestoreOptions& options){
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if(ownerThread!=std::thread::id{} && ownerThread!=std::this_thread::get_id())return {RoiError::WrongThread};
    if(!GetIsReady() || !core.sharedDataMgr)return {};
    const auto data=core.sharedDataMgr;return data->LoadRoiArchiveReader(reader,mappings,options);
}
RoiArchiveReadResult VtkAppHostSession::GetRoiArchiveReader(const std::vector<RoiArchiveSelection>& selection)
{return m_impl?m_impl->GetRoiArchiveReader(selection):RoiArchiveReadResult{};}
RoiArchiveRestoreResult VtkAppHostSession::LoadRoiArchiveReader(const RoiArchiveReader& reader,const std::vector<RoiSourceMapping>& mappings,const RoiArchiveRestoreOptions& options)
{return m_impl?m_impl->LoadRoiArchiveReader(reader,mappings,options):RoiArchiveRestoreResult{};}

bool VtkAppHostSession::Impl::AttachUploadContext(
    const std::string& viewId,
    std::shared_ptr<HostInternal::SharedUploadContext> context)
{
    if (viewId.empty() || !context) return false;
    const std::lock_guard<std::recursive_mutex> lock(m_sessionMutex);
    if (isBuilt || stopControl.GetState() != HostInternal::StopState::Stopped) return false;
    if (ownerThread != std::thread::id{} && ownerThread != std::this_thread::get_id()) return false;
    return sharedUploadContexts.emplace(viewId, std::move(context)).second;
}

namespace HostInternal {

UpdateResult UpdateFrame(VtkAppHostSession& session)
{
    if (auto* access = GetHostSessionAccess(session)) return access->UpdateFrame();
    return {UpdateStatus::Stopped};
}

bool ActivateSession(VtkAppHostSession& session)
{
    if (!session.BuildSession()) return false;
    auto* access = GetHostSessionAccess(session);
    return access && access->ActivateSession();
}

RenderResult RenderFrame(VtkAppHostSession& session, const RenderRequest& request)
{
    if (auto* access = GetHostSessionAccess(session)) return access->RenderFrame(request);
    return {RenderStatus::Stopped};
}

bool SetSessionTimer(VtkAppHostSession& session, const TimerConfig& config)
{
    if (!session.BuildSession()) return false;
    auto* access = GetHostSessionAccess(session);
    return access && access->SetSessionTimer(config);
}

StopState GetSessionStopState(const VtkAppHostSession& session) noexcept
{
    const auto* access = GetHostSessionAccess(session);
    return access ? access->GetSessionStopState() : StopState::Stopped;
}

std::optional<StateSnapshot> GetSessionSnapshot(const VtkAppHostSession& session)
{
    const auto* access = GetHostSessionAccess(session);
    return access ? access->GetInternalSnapshot() : std::nullopt;
}

std::optional<FrameSceneState> GetFrameScene(const VtkAppHostSession& session,
    const HostViewTarget& target)
{
    const auto* access = GetHostSessionAccess(session);
    return access ? access->GetFrameScene(target) : std::nullopt;
}

std::vector<FrameSceneState> GetFrameScenes(const VtkAppHostSession& session)
{
    const auto* access = GetHostSessionAccess(session);
    return access ? access->GetFrameScenes() : std::vector<FrameSceneState>{};
}

bool AttachUploadContext(VtkAppHostSession& session,
    const std::string& viewId, std::shared_ptr<SharedUploadContext> context)
{
    auto* access = GetHostSessionAccess(session);
    return access && access->AttachUploadContext(viewId, std::move(context));
}

} // namespace HostInternal
