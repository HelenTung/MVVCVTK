#include "Host/HostViewRuntimeRegistry.h"
#include "Host/Internal/FeatureRenderResourcePoll.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Host/Internal/FeatureDataTransition.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/FeatureViewLease.h"
#include "Host/Internal/HostRenderViewRuntime.h"
#include "Host/Internal/HostFrameRuntime.h"
#include "Host/Internal/HostTransferCodec.h"

#include "App/AppStateEvents.h"
#include "App/AppState.h"
#include "Data/DataPayloads.h"
#include "App/AppTypes.h"
#include "App/Services/AppPorts.h"
#include "App/Services/AppServiceFactory.h"
#include "DataConverters.h"
#include "Host/LoadCommitCoordinator.h"
#include "Interaction/AbstractViewContext.h"
#include "Interaction/InteractionPorts.h"
#include "Interaction/ViewContextFactory.h"
#include "Render/Contracts/OverlayService.h"
#include "Render/Contracts/RenderBindPort.h"
#include "Host/Internal/SharedUploadContext.h"

#include <vtkRenderer.h>
#include <vtkPolyData.h>
#include <vtkRenderWindow.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <iostream>
#include <map>
#include <set>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

class HostViewRuntimeRegistry::Impl final {
    bool m_isHostDriven = false;
public:
    Impl();
    ~Impl();

    bool Build(
        const HostCoreServices& core,
        const std::vector<HostRenderViewConfig>& configs,
        const NavigationBindings* bindings);
    bool SetSharedUploadContexts(
        std::map<std::string, std::shared_ptr<HostInternal::SharedUploadContext>> contexts);
    const std::vector<HostRenderViewRuntime>& GetViews() const;
    const HostRenderViewRuntime* GetViewById(
        const std::string& id) const;
    const HostRenderViewRuntime* GetFirstViewByRole(
        HostRenderViewRole role) const;
    const HostRenderViewRuntime* GetViewBySelector(
        const HostViewTarget& target) const;
    std::optional<HostRenderViewState> GetViewState(
        const HostViewTarget& target) const;
    std::vector<HostRenderViewState> GetViewStates() const;
    std::optional<HostInternal::FrameSceneState> GetFrameScene(
        const HostViewTarget& target);
    std::vector<HostInternal::FrameSceneState> GetFrameScenes();
    std::optional<HostInternal::FrameTracking> GetFrameTracking(
        const std::string& viewId);
    std::optional<HostDataRoute> GetDataRoute(
        const HostViewTarget& target) const;
    std::optional<HostViewRoute> GetViewRoute(
        const HostViewTarget& target) const;
    std::weak_ptr<AppSessionPort> GetSessionPort() const;
    bool StopView(std::string_view viewId);
    bool UnloadData(const DataRevisionRef&);
    HostInternal::FeatureDataTransitionState StartDataTransition(std::uint64_t ownerId, HostInternal::FeatureDataTransitionRequest request);
    HostInternal::FeatureDataTransitionState SetDataTransition(std::uint64_t ownerId, std::uint64_t requestId);
    HostInternal::FeatureDataTransitionState StopDataTransition(std::uint64_t ownerId, std::uint64_t requestId);
    LoadCommitResult SetLoadCommit(
        LoadEventKind loadKind,
        std::uint64_t transactionRevision,
        const VtkImageGridSnapshot& pending);
    LoadCommitResult SetLoadCancelled(
        std::uint64_t transactionRevision,
        LoadCommitFailure failureReason);
    std::vector<HostInputRoute> GetInputRouteValues(
        const HostViewTargets& targets) const;
    const HostRenderViewRuntime* GetPrimaryView() const;
    const HostRenderViewRuntime* GetStandaloneStartView() const;
    std::vector<const HostRenderViewRuntime*> GetViewsByTargets(
        const HostViewTargets& targets) const;
    std::vector<HostFeatureView> GetFeatureViews(
        const HostViewTargets& targets) const;
    std::shared_ptr<FeatureViewService> GetFeaturePort(
        const std::string& viewId) const;
    std::shared_ptr<OverlayService> GetOverlayPort(
        const std::string& viewId) const;
    std::optional<HostInputView> GetInputView(
        const HostViewTarget& target) const;
    // D-14 source-only lease for one exact view; owner/active checked by the
    // caller as well.
    std::weak_ptr<const HostInternal::FeatureViewLease> GetViewLease(
        const std::string& viewId) const;
    bool SetFeatureViews(
        const std::string& featureId,
        const std::vector<std::string>& viewIds);
    std::vector<std::string> GetFeatureViewIds(
        const std::string& featureId) const;
    bool SetViewStatus(
        const std::vector<std::string>& viewIds,
        const std::string& status) const;
    bool SetViewWindow(
        const std::string& viewId,
        vtkSmartPointer<vtkRenderWindow> renderWindow);
    bool SetTimerHandler(
        const HostViewTarget& target,
        std::function<void()> handler) const;
    bool ClearTimerHandler(const HostViewTarget& target) const;
    bool SetFrameHandlers(std::function<void()> handler) const;
    bool SetInputsEnabled(bool isEnabled) const;
    bool GetInputsIdle() const;
    bool SetFrameGeneration(std::uint64_t sessionGeneration);
    bool SetFrameIntents(
        const std::vector<HostFrameIntent>& intents);
    bool CollectFrameUpdates();
    bool ApplyFrameUpdates();
    HostFrameStageStatus BuildFrameStage(std::uint64_t nextEpoch);
    void SetFrameCommit(std::uint64_t epoch) noexcept;
    bool SendFrameRender(std::uint64_t epoch);
    HostInternal::RenderResult SendFrameRender(const HostInternal::RenderRequest& request,
        const std::function<bool()>& getIsRunning);
    std::vector<std::string> GetRenderViewIds() const;
    bool GetFrameRenderPending() const noexcept;
    void SendFrameCompletions() noexcept;
    void ClearFrameStage() noexcept;
    bool SetModelMatrix(
        const HostViewTarget& target,
        const std::array<double, 16>& modelToWorld) const;
    bool SendViewUpdates(const HostViewTarget& target) const;
    bool StartStandaloneView() const;
    std::shared_ptr<AppTaskExecutor> GetTaskExecutor() const;
    bool SetDataTasksStopping();
    bool StopRenderTasks(std::chrono::steady_clock::time_point deadline);
    bool StopLease();
    bool StopRoutes();
    bool SetInitialVisibility() const;
    bool SendRenderAll() const;
    bool SetInteractorsReady() const;
    std::vector<HostRenderViewEndpoint> BuildEndpoints() const;
    bool GetRoleIs3DView(HostRenderViewRole role) const;
    bool GetRoleIsSliceView(HostRenderViewRole role) const;
    std::weak_ptr<IHostViewDirectory> GetViewDirectory() const;

private:
    class ViewDirectory final : public IHostViewDirectory {
    public:
        explicit ViewDirectory(Impl* owner)
            : m_owner(owner)
        {
        }

        std::optional<HostDataRoute> GetDataRoute(
            const HostViewTarget& target) const override;
        std::optional<HostViewRoute> GetViewRoute(
            const HostViewTarget& target) const override;
        std::weak_ptr<AppSessionPort> GetSessionPort() const override;
        std::vector<HostInputRoute> GetInputRoutes(
            const HostViewTargets& targets) const override;
        bool SetOwnerThread(std::thread::id ownerThread);
        bool StopView(std::string_view viewId) override;
        bool UnloadData(const DataRevisionRef& ref) override {
            Impl* owner = nullptr;
            {
                const std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_owner || !m_hasOwnerThread || m_ownerThread != std::this_thread::get_id()) return false;
                owner = m_owner;
            }
            return owner->UnloadData(ref);
        }
        LoadCommitResult SetLoadCommit(
            LoadEventKind loadKind,
            std::uint64_t transactionRevision,
            const VtkImageGridSnapshot& pending);
        LoadCommitResult SetLoadCancelled(
            std::uint64_t transactionRevision,
            LoadCommitFailure failureReason);
        bool StopOwner();

    private:
        mutable std::mutex m_mutex;
        Impl* m_owner = nullptr;
        std::thread::id m_ownerThread;
        bool m_hasOwnerThread = false;
    };

    class FeatureLeasePort final
        : public FeatureViewService
        , public HostInternal::RenderResourcePollPort {
    public:
        FeatureLeasePort(
            std::weak_ptr<FeatureViewService> port,
            std::weak_ptr<const HostInternal::FeatureViewLease> lease)
            : m_port(std::move(port))
            , m_lease(std::move(lease))
        {
        }

        bool SetInteracting(
            const InteractionSource& source,
            bool isInteracting) override;
        std::optional<std::array<double, 16>>
            GetModelToWorld() const override;
        std::optional<std::array<double, 3>> GetWorldPosition(
            const std::array<double, 3>& modelPosition) const override;
        std::optional<RenderInputStamp>
            GetRenderInputStamp() const override;
        bool AttachRenderEffect(
            std::shared_ptr<RenderEffect> effect) override;
        bool DetachRenderEffect(
            const RenderEffect* effect) override;
        bool SetRenderNeeded() override;
        bool PollRenderResources() override;

    private:
        std::shared_ptr<FeatureViewService> GetPort() const;

        std::weak_ptr<FeatureViewService> m_port;
        std::weak_ptr<const HostInternal::FeatureViewLease> m_lease;
    };

    class OverlayLeasePort final : public OverlayService {
    public:
        OverlayLeasePort(
            std::weak_ptr<OverlayService> port,
            std::weak_ptr<const HostInternal::FeatureViewLease> lease)
            : m_port(std::move(port))
            , m_lease(std::move(lease))
        {
        }

        bool AttachOverlay(
            std::shared_ptr<FeatureOverlay> overlay) override;
        void RemoveOverlay(
            std::shared_ptr<FeatureOverlay> overlay)
            noexcept override;
        void ClearOverlays() noexcept override;

    private:
        std::shared_ptr<OverlayService> GetPort() const;

        std::weak_ptr<OverlayService> m_port;
        std::weak_ptr<const HostInternal::FeatureViewLease> m_lease;
    };

    struct ViewLeasePorts final {
        std::shared_ptr<FeatureViewService> feature;
        std::shared_ptr<OverlayService> overlay;
    };

    std::optional<HostRenderViewRuntime> BuildView(
        const HostCoreServices& core,
        HostRenderViewConfig config,
        const std::shared_ptr<AppTaskExecutor>& taskExecutor,
        const std::shared_ptr<HistogramConverter>& histogram,
        const std::shared_ptr<RenderStrategyServices>& renderServices,
        const NavigationBindings* bindings);
    bool SetViewWindow(
        HostRenderViewRuntime& view,
        vtkSmartPointer<vtkRenderWindow> renderWindow);
    std::optional<VizMode> GetAppViewMode(
        HostRenderMode mode) const;

    std::optional<PreInitConfig> BuildAppInit(
        const HostViewInitConfig& config) const;

    const HostRenderViewRuntime* GetSceneViewBySelector(
        const HostViewTarget& target) const;
    std::vector<std::string> GetActiveFeatureIds(
        const HostRenderViewRuntime& view) const;

    const ViewLeasePorts* GetLeasePorts(
        const HostRenderViewRuntime* view) const;

    std::vector<HostRenderViewRuntime> m_views;
    std::vector<ViewLeasePorts> m_leasePorts;
    // D-14: session lease is source-only; no public lease projection remains.
    std::shared_ptr<HostInternal::FeatureViewLease> m_lease;
    std::map<std::string, std::vector<std::shared_ptr<AppFeaturePort>>>
        m_featureViews;
    std::shared_ptr<ViewDirectory> m_directory;
    std::unique_ptr<LoadCommitCoordinator> m_loadCommit;
    struct FeatureTransition final {
        std::uint64_t ownerId = 0;
        HostInternal::FeatureDataTransitionRequest request;
        LoadCommitRequest load;
        DataReadyState ready;
        HostInternal::FeatureDataTransitionState state;
        std::shared_ptr<const DataInternal::DataResourceLease> sourceLease;
        bool isAdvancing = false;
    };
    std::shared_ptr<FeatureTransition> m_featureTransition;
    std::weak_ptr<AbstractDataManager> m_transitionData;
    std::weak_ptr<SharedInteractionState> m_transitionState;
    std::shared_ptr<AppTaskExecutor> m_taskExecutor;
    std::shared_ptr<RenderStrategyServices> m_renderServices;
    std::map<std::string, std::shared_ptr<HostInternal::SharedUploadContext>>
        m_uploadContexts;
    std::unique_ptr<HostFrameRuntime> m_frameRuntime;
};

HostViewRuntimeRegistry::Impl::Impl()
    : m_directory(std::make_shared<ViewDirectory>(this))
    , m_frameRuntime(std::make_unique<HostFrameRuntime>(m_views, m_lease,
        [this](const HostRenderViewRuntime& view) { return GetActiveFeatureIds(view); }))
{
}

std::optional<HostDataRoute>
HostViewRuntimeRegistry::Impl::ViewDirectory::GetDataRoute(
    const HostViewTarget& target) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_owner && m_hasOwnerThread
        && m_ownerThread == std::this_thread::get_id()
        ? m_owner->GetDataRoute(target)
        : std::optional<HostDataRoute>{};
}

std::optional<HostViewRoute>
HostViewRuntimeRegistry::Impl::ViewDirectory::GetViewRoute(
    const HostViewTarget& target) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_owner && m_hasOwnerThread
        && m_ownerThread == std::this_thread::get_id()
        ? m_owner->GetViewRoute(target)
        : std::optional<HostViewRoute>{};
}

std::weak_ptr<AppSessionPort>
HostViewRuntimeRegistry::Impl::ViewDirectory::GetSessionPort() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_owner && m_hasOwnerThread
        && m_ownerThread == std::this_thread::get_id()
        ? m_owner->GetSessionPort()
        : std::weak_ptr<AppSessionPort>{};
}

std::vector<HostInputRoute>
HostViewRuntimeRegistry::Impl::ViewDirectory::GetInputRoutes(
    const HostViewTargets& targets) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_owner && m_hasOwnerThread
        && m_ownerThread == std::this_thread::get_id()
        ? m_owner->GetInputRouteValues(targets)
        : std::vector<HostInputRoute>{};
}

bool HostViewRuntimeRegistry::Impl::ViewDirectory::SetOwnerThread(
    const std::thread::id ownerThread)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_owner
        || (m_hasOwnerThread && m_ownerThread != ownerThread)) {
        return false;
    }
    m_ownerThread = ownerThread;
    m_hasOwnerThread = true;
    return true;
}

bool HostViewRuntimeRegistry::Impl::ViewDirectory::StopView(
    const std::string_view viewId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_owner && m_hasOwnerThread
        && m_ownerThread == std::this_thread::get_id()
        && m_owner->StopView(viewId);
}

LoadCommitResult
HostViewRuntimeRegistry::Impl::ViewDirectory::SetLoadCommit(
    const LoadEventKind loadKind,
    const std::uint64_t transactionRevision,
    const VtkImageGridSnapshot& pending)
{
    Impl* owner = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_owner || !m_hasOwnerThread
            || m_ownerThread != std::this_thread::get_id()) {
            return {};
        }
        owner = m_owner;
    }
    return owner->SetLoadCommit(
        loadKind, transactionRevision, pending);
}

LoadCommitResult
HostViewRuntimeRegistry::Impl::ViewDirectory::SetLoadCancelled(
    const std::uint64_t transactionRevision,
    const LoadCommitFailure failureReason)
{
    Impl* owner = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_owner || !m_hasOwnerThread
            || m_ownerThread != std::this_thread::get_id()) {
            return {};
        }
        owner = m_owner;
    }
    return owner->SetLoadCancelled(
        transactionRevision, failureReason);
}

bool HostViewRuntimeRegistry::Impl::ViewDirectory::StopOwner()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_owner = nullptr;
    return true;
}

std::weak_ptr<IHostViewDirectory>
HostViewRuntimeRegistry::Impl::GetViewDirectory() const
{
    return m_directory;
}

std::shared_ptr<FeatureViewService>
HostViewRuntimeRegistry::Impl::FeatureLeasePort::GetPort() const
{
    const auto lease = m_lease.lock();
    if (!lease
        || !lease->GetIsActive()
        || !lease->GetIsOwnerThread()) {
        return nullptr;
    }
    return m_port.lock();
}

bool HostViewRuntimeRegistry::Impl::FeatureLeasePort::SetInteracting(
    const InteractionSource& source,
    const bool isInteracting)
{
    const auto port = GetPort();
    return port && port->SetInteracting(source, isInteracting);
}

std::optional<std::array<double, 16>>
HostViewRuntimeRegistry::Impl::FeatureLeasePort::GetModelToWorld() const
{
    const auto port = GetPort();
    return port ? port->GetModelToWorld() : std::nullopt;
}

std::optional<std::array<double, 3>>
HostViewRuntimeRegistry::Impl::FeatureLeasePort::GetWorldPosition(
    const std::array<double, 3>& modelPosition) const
{
    const auto port = GetPort();
    return port
        ? port->GetWorldPosition(modelPosition)
        : std::nullopt;
}

std::optional<RenderInputStamp>
HostViewRuntimeRegistry::Impl::FeatureLeasePort::GetRenderInputStamp() const
{
    const auto port = GetPort();
    return port ? port->GetRenderInputStamp() : std::nullopt;
}

bool HostViewRuntimeRegistry::Impl::FeatureLeasePort::AttachRenderEffect(
    std::shared_ptr<RenderEffect> effect)
{
    const auto port = GetPort();
    return port && port->AttachRenderEffect(std::move(effect));
}

bool HostViewRuntimeRegistry::Impl::FeatureLeasePort::DetachRenderEffect(
    const RenderEffect* effect)
{
    const auto port = GetPort();
    return port && port->DetachRenderEffect(effect);
}

bool HostViewRuntimeRegistry::Impl::FeatureLeasePort::SetRenderNeeded()
{
    const auto port = GetPort();
    return port && port->SetRenderNeeded();
}

std::shared_ptr<OverlayService>
HostViewRuntimeRegistry::Impl::OverlayLeasePort::GetPort() const
{
    const auto lease = m_lease.lock();
    if (!lease
        || !lease->GetIsActive()
        || !lease->GetIsOwnerThread()) {
        return nullptr;
    }
    return m_port.lock();
}

bool HostViewRuntimeRegistry::Impl::OverlayLeasePort::AttachOverlay(
    std::shared_ptr<FeatureOverlay> overlay)
{
    const auto port = GetPort();
    if (!port) return false;
    return port->AttachOverlay(std::move(overlay));
}

void HostViewRuntimeRegistry::Impl::OverlayLeasePort::RemoveOverlay(
    std::shared_ptr<FeatureOverlay> overlay) noexcept
{
    const auto port = GetPort();
    if (port) port->RemoveOverlay(std::move(overlay));
}

void HostViewRuntimeRegistry::Impl::OverlayLeasePort::ClearOverlays() noexcept
{
    const auto port = GetPort();
    if (port) {
        try { port->ClearOverlays(); } catch (...) {}
    }
}

bool HostViewRuntimeRegistry::Impl::SetViewWindow(
    HostRenderViewRuntime& view,
    vtkSmartPointer<vtkRenderWindow> renderWindow)
{
    if (!view.context || !view.renderBind) return false;
    const bool hasActiveFeature = std::any_of(
        m_featureViews.begin(), m_featureViews.end(),
        [&view](const auto& featureViews) {
            return std::find(
                featureViews.second.begin(),
                featureViews.second.end(),
                view.app.feature) != featureViews.second.end();
        });
    if (hasActiveFeature) return false;
    if (!renderWindow) {
        renderWindow = view.context->GetRenderWindow();
    }
    if (!renderWindow) return false;

    const bool wasAvailable = view.isAvailable;
    vtkSmartPointer<vtkRenderWindow> oldWindow =
        view.context->GetRenderWindow();
    vtkSmartPointer<vtkRenderer> oldRenderer =
        view.context->GetRenderer();

    if (!view.context->SetRenderWindow(renderWindow)) {
        const bool isRolledBack = oldWindow
            && view.context->SetRenderWindow(oldWindow);
        view.isAvailable = wasAvailable && isRolledBack;
        return false;
    }

    vtkSmartPointer<vtkRenderWindow> nextWindow =
        view.context->GetRenderWindow();
    vtkSmartPointer<vtkRenderer> nextRenderer =
        view.context->GetRenderer();
    if (nextWindow && nextRenderer
        && view.renderBind->SetRenderTarget(
            nextWindow, nextRenderer)) {
        view.isAvailable = true;
        return true;
    }

    // Render port 承诺失败时保留旧绑定；Host 再回滚 Context。
    const bool isContextRolledBack = oldWindow
        && view.context->SetRenderWindow(oldWindow);
    const bool isRenderRolledBack = !wasAvailable
        || (isContextRolledBack
            && oldRenderer
            && view.renderBind->SetRenderTarget(
                oldWindow, oldRenderer));
    view.isAvailable = wasAvailable
        && isContextRolledBack
        && isRenderRolledBack;
    return false;
}

std::optional<HostRenderViewRuntime>
HostViewRuntimeRegistry::Impl::BuildView(
    const HostCoreServices& core,
    HostRenderViewConfig config,
    const std::shared_ptr<AppTaskExecutor>& taskExecutor,
    const std::shared_ptr<HistogramConverter>& histogram,
    const std::shared_ptr<RenderStrategyServices>& renderServices,
    const NavigationBindings* bindings)
{
    const auto appInit = BuildAppInit(config.window.viewInit);
    if (!appInit) return std::nullopt;

    AppServiceArgs args;
    args.dataManager = core.sharedDataMgr;
    args.onWorkAvailable = core.onWorkAvailable;
    args.interactionState = core.sharedState;
    args.eventSource = core.sharedStateBroadcaster;
    args.taskExecutor = taskExecutor;
    args.histogram = histogram;
    args.renderServices = renderServices;
    const std::weak_ptr<ViewDirectory> directory = m_directory;
    args.setLoadCommit = [directory](
        const LoadEventKind loadKind,
        const std::uint64_t transactionRevision,
        const VtkImageGridSnapshot& pending) {
        const auto current = directory.lock();
        return current
            ? current->SetLoadCommit(
                loadKind, transactionRevision, pending)
            : LoadCommitResult{};
    };
    args.setLoadCancelled = [directory](
        const std::uint64_t transactionRevision,
        const LoadCommitFailure failureReason) {
        const auto current = directory.lock();
        return current
            ? current->SetLoadCancelled(
                transactionRevision, failureReason)
            : LoadCommitResult{};
    };
    auto ports = CreateAppPorts(std::move(args));
    if (!ports.app.data || !ports.app.view || !ports.app.session
        || !ports.app.feature
        || !ports.dataStage
        || !ports.interaction.update || !ports.interaction.state
        || !ports.interaction.slice || !ports.interaction.model
        || !ports.renderBind || !ports.featureView
        || !ports.overlay || !ports.taskControl) {
        return std::nullopt;
    }

    auto context = CreateViewContext(
        ports.interaction,
        config.inputMode == HostInputMode::HostInjected,
        core.isHostDriven, bindings);
    if (!context) return std::nullopt;
    // 仅 3D 视图启用 FXAA；切片视图保持原始灰度采样。
    if (config.role == HostRenderViewRole::Primary3D
        || config.role == HostRenderViewRole::Composite3D) {
        (void)context->SetRenderAntialiasing(true);
    }

    HostRenderViewRuntime view;
    view.config = std::move(config);
    view.app = std::move(ports.app);
    view.dataStage = std::move(ports.dataStage);
    view.interaction = std::move(ports.interaction);
    view.renderBind = std::move(ports.renderBind);
    view.featureView = std::move(ports.featureView);
    view.overlay = std::move(ports.overlay);
    view.taskControl = std::move(ports.taskControl);
    view.context = std::move(context);

    // 首次绑定与后续 Qt rebind 共享同一事务入口。
    if (!SetViewWindow(view, view.config.renderWindow)
        || !view.app.view->SetViewConfig(*appInit)
        || (!(core.isHostDriven && view.config.renderWindow)
            && (!view.context->SetWindowTitle(view.config.window.title)
                || !view.context->SetWindowSize(
                    view.config.window.width, view.config.window.height)
                || !view.context->SetWindowPosition(
                    view.config.window.posX, view.config.window.posY)))
        || !view.context->SetCameraStyle(appInit->vizMode)
        || !view.context->SetOrientationAxesVisible(
            view.config.window.isAxesVisible)) {
        view.isAvailable = false;
        return std::nullopt;
    }
    return view;
}

std::optional<VizMode>
HostViewRuntimeRegistry::Impl::GetAppViewMode(
    const HostRenderMode mode) const
{
    switch (mode) {
    case HostRenderMode::Volume: return VizMode::Volume;
    case HostRenderMode::IsoSurface: return VizMode::IsoSurface;
    case HostRenderMode::SliceTopDown: return VizMode::SliceTop_down;
    case HostRenderMode::SliceFrontBack:
        return VizMode::SliceFront_back;
    case HostRenderMode::SliceLeftRight:
        return VizMode::SliceLeft_right;
    case HostRenderMode::CompositeVolume:
        return VizMode::CompositeVolume;
    case HostRenderMode::CompositeIsoSurface:
        return VizMode::CompositeIsoSurface;
    }
    return std::nullopt;
}

std::vector<std::string>
HostViewRuntimeRegistry::Impl::GetActiveFeatureIds(
    const HostRenderViewRuntime& view) const
{
    std::vector<std::string> ids;
    if (!view.app.feature) return ids;

    for (const auto& [featureId, ports] : m_featureViews) {
        if (std::find(ports.begin(), ports.end(), view.app.feature)
            != ports.end()) {
            ids.push_back(featureId);
        }
    }
    return ids;
}

std::optional<PreInitConfig>
HostViewRuntimeRegistry::Impl::BuildAppInit(
    const HostViewInitConfig& config) const
{
    const auto mode = GetAppViewMode(config.viewMode);
    const auto isFinite = [](const double value) {
        return std::isfinite(value);
    };
    const auto isUnit = [&isFinite](const double value) {
        return isFinite(value) && value >= 0.0 && value <= 1.0;
    };
    if (!mode || !isUnit(config.material.ambient)
        || !isUnit(config.material.diffuse)
        || !isUnit(config.material.specular)
        || !isFinite(config.material.specularPower)
        || config.material.specularPower < 0.0
        || !isUnit(config.material.opacity)
        || (config.hasIso && !isFinite(config.isoThreshold))
        || (config.hasBackground
            && (!isUnit(config.background.r)
                || !isUnit(config.background.g)
                || !isUnit(config.background.b)))
        || (config.hasWindowLevel
            && (!isFinite(config.windowLevel.windowWidth)
                || config.windowLevel.windowWidth <= 0.0
                || !isFinite(config.windowLevel.windowCenter)))) {
        return std::nullopt;
    }

    PreInitConfig result;
    result.vizMode = *mode;
    result.material = {
        config.material.ambient,
        config.material.diffuse,
        config.material.specular,
        config.material.specularPower,
        config.material.opacity,
        config.material.isShadeOn
    };
    result.isoThreshold = config.isoThreshold;
    result.bgColor = {
        config.background.r,
        config.background.g,
        config.background.b
    };
    result.windowLevel = {
        config.windowLevel.windowWidth,
        config.windowLevel.windowCenter
    };
    result.hasVolumeTransferFunction =
        config.hasVolumeTransferFunction;
    result.hasIso = config.hasIso;
    result.hasBgColor = config.hasBackground;
    result.hasWindowLevel = config.hasWindowLevel;
    if (config.hasVolumeTransferFunction) {
        const auto function =
            HostTransferCodec::BuildVolumeTransferFunction(
                config.volumeTransferFunction);
        if (!function) return std::nullopt;
        result.volumeTransferFunction = *function;
    }
    return result;
}

bool HostViewRuntimeRegistry::Impl::Build(
    const HostCoreServices& core,
    const std::vector<HostRenderViewConfig>& configs,
    const NavigationBindings* bindings)
{
    std::vector<std::string> viewIds;
    std::map<std::string, HostViewSyncPolicy> policies;
    viewIds.reserve(configs.size());
    for (const auto& config : configs) {
        if (config.syncPolicy != HostViewSyncPolicy::SamePrimary
            && config.syncPolicy != HostViewSyncPolicy::ExplicitInputs) return false;
        const auto policy = policies.find(config.synchronizationGroup);
        if (policy != policies.end() && policy->second != config.syncPolicy) return false;
        policies[config.synchronizationGroup] = config.syncPolicy;
        if (config.id.empty()
            || std::find(viewIds.begin(), viewIds.end(), config.id)
                != viewIds.end()) {
            return false;
        }
        viewIds.push_back(config.id);
    }

    if (!m_directory
        || !m_directory->SetOwnerThread(std::this_thread::get_id())) {
        return false;
    }
    if (m_lease && !m_featureViews.empty()) {
        return false;
    }
    // 运行中重建拓扑会先销毁旧视图策略。provider 必须在旧策略销毁前排空，
    // 否则后台线程可能继续写旧缓冲。Stop 有界返回；重建后的新视图不再获得
    // provider（本次重建走原主线程上传），宿主需在新会话中重新 Attach。
    if (m_lease) {
        for (auto& entry : m_uploadContexts) {
            if (!entry.second) continue;
            try {
                entry.second->Stop();
            }
            catch (...) {
                // 宿主实现违反“不得抛异常”；保留其余流程可继续构建。
            }
        }
        m_uploadContexts.clear();
    }

    auto nextLease = std::make_shared<HostInternal::FeatureViewLease>(
        std::this_thread::get_id());
    std::shared_ptr<AppTaskExecutor> nextTaskExecutor;
    std::shared_ptr<HistogramConverter> nextHistogram;
    std::shared_ptr<RenderStrategyServices> nextRenderServices;
    try {
        if (!configs.empty()) {
            nextTaskExecutor = CreateAppTaskExecutor({}, core.onWorkAvailable);
            nextHistogram = std::make_shared<HistogramConverter>();
            const std::weak_ptr<AppTaskExecutor> weakExecutor =
                nextTaskExecutor;
            nextRenderServices =
                std::make_shared<RenderStrategyServices>();
            nextRenderServices->isHostDriven = core.isHostDriven;
            nextRenderServices->resources =
                std::make_shared<RenderResourceCoordinator>(
                    [weakExecutor](RenderLaneWork work) {
                        return SendRenderTask(
                            weakExecutor.lock(), std::move(work));
                    }, core.sharedDataMgr);
        }
    }
    catch (...) {
        return false;
    }
    std::vector<HostRenderViewRuntime> nextViews;
    std::vector<ViewLeasePorts> nextLeasePorts;
    nextViews.reserve(configs.size());
    nextLeasePorts.reserve(configs.size());

    for (const auto& requestedConfig : configs) {
        auto config = requestedConfig;
        const auto uploadContext = m_uploadContexts.find(config.id);
        std::shared_ptr<RenderStrategyServices> viewRenderServices =
            nextRenderServices;
        if (uploadContext != m_uploadContexts.end()
            && uploadContext->second) {
            // 每个视图持有自己的 provider 副本，但共享同一资源协调器；
            // 只有注入的视图启用共享上下文上传，其余视图行为不变。
            viewRenderServices =
                std::make_shared<RenderStrategyServices>(*nextRenderServices);
            viewRenderServices->uploadContext = uploadContext->second;
        }
        auto view = BuildView(
            core,
            std::move(config),
            nextTaskExecutor,
            nextHistogram,
            viewRenderServices,
            bindings);
        if (!view) return false;
        nextViews.push_back(std::move(*view));

        ViewLeasePorts leasePorts;
        leasePorts.feature = std::make_shared<FeatureLeasePort>(
            nextViews.back().featureView, nextLease);
        leasePorts.overlay = std::make_shared<OverlayLeasePort>(
            nextViews.back().overlay, nextLease);
        nextLeasePorts.push_back(std::move(leasePorts));
    }

    // 候选拓扑全部成功后才停止旧 lease；停止失败则候选在 owner thread 自动释放，旧拓扑保留。
    if (m_lease && !StopLease()) return false;
    m_featureViews.clear();
    m_views = std::move(nextViews);
    m_leasePorts = std::move(nextLeasePorts);
    m_lease = std::move(nextLease);
    m_taskExecutor = std::move(nextTaskExecutor);
    m_isHostDriven = core.isHostDriven;
    m_frameRuntime->SetDriveMode(core.isHostDriven
        ? HostDriveMode::HostDriven : HostDriveMode::Native);
    m_renderServices = std::move(nextRenderServices);
    if (m_renderServices && m_renderServices->resources) {
        (void)m_renderServices->resources->AdvanceTopologyRevision();
    }
    m_loadCommit = std::make_unique<LoadCommitCoordinator>(
        core.sharedDataMgr);
    m_transitionData = core.sharedDataMgr;
    m_transitionState = core.sharedState;
    m_frameRuntime->BuildSceneStates();
    m_frameRuntime->SetDataRead(core.sharedDataMgr);
    return true;
}

bool HostViewRuntimeRegistry::Impl::SetSharedUploadContexts(
    std::map<std::string, std::shared_ptr<HostInternal::SharedUploadContext>> contexts)
{
    // Build 之后拓扑已固定，不再接受注入，避免影响已创建的策略。
    if (m_renderServices) return false;
    m_uploadContexts = std::move(contexts);
    return true;
}

HostViewRuntimeRegistry::Impl::~Impl()
{
    // 外壳只在 StopLease 成功后删除 Impl；失败时保留完整 runtime，
    // 避免成员析构在错误线程触达 VTK。
}

const std::vector<HostRenderViewRuntime>&
HostViewRuntimeRegistry::Impl::GetViews() const
{
    return m_views;
}

const HostRenderViewRuntime*
HostViewRuntimeRegistry::Impl::GetViewById(
    const std::string& id) const
{
    for (const auto& view : m_views) {
        if (view.isAvailable && view.config.id == id) return &view;
    }
    return nullptr;
}

const HostRenderViewRuntime*
HostViewRuntimeRegistry::Impl::GetFirstViewByRole(
    const HostRenderViewRole role) const
{
    for (const auto& view : m_views) {
        if (view.isAvailable && view.config.role == role) {
            return &view;
        }
    }
    return nullptr;
}

const HostRenderViewRuntime*
HostViewRuntimeRegistry::Impl::GetViewBySelector(
    const HostViewTarget& target) const
{
    if (!target.viewId.empty()) return GetViewById(target.viewId);
    if (target.isViewRoleUsed) {
        return GetFirstViewByRole(target.viewRole);
    }
    return nullptr;
}

const HostRenderViewRuntime*
HostViewRuntimeRegistry::Impl::GetSceneViewBySelector(
    const HostViewTarget& target) const
{
    if (!target.viewId.empty()) {
        const auto view = std::find_if(
            m_views.begin(), m_views.end(),
            [&target](const HostRenderViewRuntime& current) {
                return current.config.id == target.viewId;
            });
        return view != m_views.end() ? &*view : nullptr;
    }
    if (!target.isViewRoleUsed) return nullptr;
    return GetFirstViewByRole(target.viewRole);
}

std::optional<HostRenderViewState>
HostViewRuntimeRegistry::Impl::GetViewState(
    const HostViewTarget& target) const
{
    const auto* view = GetViewBySelector(target);
    return view
        ? std::optional<HostRenderViewState>(view->BuildViewState())
        : std::nullopt;
}

std::vector<HostRenderViewState>
HostViewRuntimeRegistry::Impl::GetViewStates() const
{
    std::vector<HostRenderViewState> states;
    states.reserve(m_views.size());
    for (const auto& view : m_views) {
        if (view.isAvailable) states.push_back(view.BuildViewState());
    }
    return states;
}

std::optional<HostInternal::FrameSceneState>
HostViewRuntimeRegistry::Impl::GetFrameScene(
    const HostViewTarget& target)
{
    if (!m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return std::nullopt;
    }
    const auto* view = GetSceneViewBySelector(target);
    if (!view) {
        return std::nullopt;
    }
    const auto index = static_cast<std::size_t>(view - m_views.data());
    return m_frameRuntime->GetSceneState(index);
}

std::vector<HostInternal::FrameSceneState>
HostViewRuntimeRegistry::Impl::GetFrameScenes()
{
    if (!m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return {};
    }
    return m_frameRuntime->GetSceneStates();
}

std::optional<HostInternal::FrameTracking>
HostViewRuntimeRegistry::Impl::GetFrameTracking(const std::string& viewId)
{
    if (!m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return std::nullopt;
    }
    const auto frame = GetFrameScene(
        { viewId, false, HostRenderViewRole::Auxiliary });
    if (!frame) return std::nullopt;
    HostInternal::FrameTracking tracking;
    tracking.viewId = frame->scene.id;
    if (frame->scene.presentation) {
        tracking.dataRevision = frame->scene.presentation->dataRevision;
        tracking.bindingRevision = frame->scene.presentation->bindingRevision;
    }
    tracking.sceneEpoch = frame->sceneEpoch;
    tracking.renderedEpoch = frame->renderedEpoch;
    return tracking;
}

std::optional<HostDataRoute>
HostViewRuntimeRegistry::Impl::GetDataRoute(
    const HostViewTarget& target) const
{
    const bool hasTarget = !target.viewId.empty()
        || target.isViewRoleUsed;
    const auto* view = hasTarget
        ? GetViewBySelector(target)
        : GetPrimaryView();
    if (!view || !view->app.data || !view->app.view) {
        return std::nullopt;
    }

    const auto mode = HostRenderViewRuntime::GetHostViewMode(
        view->app.view->GetViewState().mode);
    if (!mode) return std::nullopt;

    HostDataRoute route;
    route.id = view->config.id;
    route.role = view->config.role;
    route.mode = *mode;
    route.data = view->app.data;
    return route;
}

std::optional<HostViewRoute>
HostViewRuntimeRegistry::Impl::GetViewRoute(
    const HostViewTarget& target) const
{
    const auto* view = GetViewBySelector(target);
    if (!view || !view->app.view
        || !view->interaction.update || !view->context) {
        return std::nullopt;
    }

    HostViewRoute route;
    route.id = view->config.id;
    route.role = view->config.role;
    route.view = view->app.view;
    route.update = view->interaction.update;
    route.context = view->context;
    const std::weak_ptr<IHostViewDirectory> directory = m_directory;
    const std::string viewId = view->config.id;
    route.stopView = [directory, viewId]() {
        const auto current = directory.lock();
        return current && current->StopView(viewId);
    };
    return route;
}

std::weak_ptr<AppSessionPort>
HostViewRuntimeRegistry::Impl::GetSessionPort() const
{
    const auto* view = GetPrimaryView();
    return view && view->isAvailable
        ? std::weak_ptr<AppSessionPort>(view->app.session)
        : std::weak_ptr<AppSessionPort>{};
}

bool HostViewRuntimeRegistry::Impl::StopView(
    const std::string_view viewId)
{
    const auto found = std::find_if(
        m_views.begin(),
        m_views.end(),
        [viewId](const HostRenderViewRuntime& view) {
            return view.config.id.size() == viewId.size()
                && std::equal(
                    view.config.id.begin(),
                    view.config.id.end(),
                    viewId.begin());
        });
    if (found == m_views.end() || !found->isAvailable) return false;

    if (found->context && !found->context->StopInput()) {
        return false;
    }
    found->isAvailable = false;
    const auto index = static_cast<std::size_t>(found - m_views.begin());
    m_frameRuntime->SetViewUnavailable(index);
    return true;
}

LoadCommitResult HostViewRuntimeRegistry::Impl::SetLoadCommit(
    const LoadEventKind loadKind,
    const std::uint64_t transactionRevision,
    const VtkImageGridSnapshot& pending)
{
    if (!m_loadCommit) {
        return {};
    }

    // 显式文件加载取消尚未发布的 Feature 输入候选；晚到的 Feature poll 不重新启动它。
    if (m_featureTransition) {
        (void)StopDataTransition(m_featureTransition->ownerId, m_featureTransition->request.requestId);
    }
    LoadCommitRequest request;
    request.loadKind = loadKind;
    request.transactionRevision = transactionRevision;
    request.sourceRevision = pending && pending->data
        ? pending->data->self : DataRevisionRef{};
    request.pending = pending;
    request.stages.reserve(m_views.size());
    for (const auto& view : m_views) {
        if (!view.isAvailable || !view.dataStage) {
            return {};
        }
        request.stages.push_back(view.dataStage);
    }
    request.stopViews = [this]() {
        bool isStopped = true;
        for (auto& view : m_views) {
            view.isAvailable = false;
            if (view.context) {
                isStopped = view.context->StopInput() && isStopped;
            }
        }
        return isStopped;
    };
    return m_loadCommit->SetLoadCommit(request);
}

bool HostViewRuntimeRegistry::Impl::UnloadData(const DataRevisionRef& ref)
{
    const auto data = m_transitionData.lock();
    const auto state = m_transitionState.lock();
    if (!GetDataRevisionRefValid(ref) || !m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread() || !data || !state || state->GetIsLoadActive()
        || m_featureTransition || (m_loadCommit && m_loadCommit->GetIsPending())) return false;
    const auto graph = data->GetDataGraph();
    if (!graph.view) return false;
    DataQuery query; query.entityId = ref.entityId;
    const auto revisions = data->GetDataQuery(graph, query).data;
    if (revisions.empty()) return false;
    DataGeneration head = 0;
    std::set<DataRevisionRef> affected;
    std::vector<DataRevisionRef> pending;
    for (const auto& revision : revisions) {
        if (!revision || revision->type != DataTypes::imageGrid3D
            || !revision->provenance || revision->provenance->producerId != "org.mvvcvtk.host"
            || !GetDataEntityIdValid(revision->lifetimeScope)
            || revision->lifetimePolicy != DataLifetimePolicy::ExplicitRetirement) return false;
        head = std::max(head, revision->self.generation);
        pending.push_back(revision->self);
    }
    if (head != ref.generation) return false;
    std::map<DataEntityId, DataLifetimeRetirement> scopes;
    std::set<DataEntityId> entities;
    while (!pending.empty()) {
        const auto revision = pending.back(); pending.pop_back();
        if (!affected.insert(revision).second) continue;
        const auto value = data->GetData(graph, revision);
        // 临时 Feature 输入由其 owner 先关闭；不夺取其退役职责。
        if (!value || !GetDataEntityIdValid(value->lifetimeScope)
            || value->lifetimePolicy != DataLifetimePolicy::ExplicitRetirement) return false;
        entities.insert(revision.entityId);
        const auto lifetime = FeatureInternal::GetLifetimeState(*data, value->lifetimeScope);
        if (lifetime.status != DataLifetimeStatus::Published) return false;
        scopes[value->lifetimeScope] = {value->lifetimeScope, lifetime.status, lifetime.ownedRevisions, true};
        for (const auto& derived : graph.view->GetDerivedData(revision))
            if (data->GetData(graph,derived)) pending.push_back(derived);
    }
    // 多输出 scope 必须全部属于这份数据的闭包，不能夹带其他独立结果。
    for (const auto& scope : scopes) for (const auto& owned : scope.second.expectedRevisions)
        if (!affected.count(owned)) return false;
    for (const auto& view : m_views) {
        if (view.isAvailable && (!view.dataStage || !view.dataStage->GetCanClearRenderInput())) return false;
    }
    DataTransaction transaction;
    for (const auto& scope : scopes) transaction.retireScopes.push_back(scope.second);
    const auto primary = data->GetDataBinding(graph, primaryVolumeBinding);
    const bool clearsPrimary = primary && primary->target && affected.count(*primary->target);
    if (clearsPrimary) transaction.bindings.push_back({std::string(primaryVolumeBinding), primary->revision, true, primary->target, {}});
    // ROI 目录属于 Host：移除这份数据的条目，保留其他数据集及其目录绑定。
    const auto roiBinding = data->GetDataBinding(graph, roiCatalogBinding);
    if (roiBinding && roiBinding->target && affected.count(*roiBinding->target)) {
        const auto catalogData = data->GetData(graph,*roiBinding->target);
        const auto* catalog = catalogData ? dynamic_cast<const RoiCatalogPayload*>(catalogData->payload.get()) : nullptr;
        if (!catalog || catalogData->self.generation == std::numeric_limits<DataGeneration>::max()) return false;
        std::vector<RoiCatalogEntry> entries;
        std::vector<DataInputRef> inputs;
        for (const auto& entry : catalog->GetEntries()) if (!affected.count(entry.geometry)) {
            inputs.push_back({"roi-"+std::to_string(entries.size()),entry.geometry});
            entries.push_back(entry);
        }
        if (entries.empty()) {
            // 最后一个 ROI 删除后直接解除目录绑定，避免制造不可达的空目录 scope。
            transaction.bindings.push_back({std::string(roiCatalogBinding),roiBinding->revision,true,roiBinding->target,{}});
        }
        else {
            DataRevisionDraft output{catalogData->self.entityId,catalogData->self.generation,DataTypes::roiCatalog,
                std::move(inputs),std::make_shared<const RoiCatalogPayload>(std::move(entries)),
                DataProvenance{"org.mvvcvtk.host","unload-roi-catalog","1","{}"}};
            output.lifetimeScope = data->CreateDataEntityId();
            output.lifetimePolicy = DataLifetimePolicy::ExplicitRetirement;
            transaction.outputs.push_back(std::move(output));
            transaction.bindings.push_back({std::string(roiCatalogBinding),roiBinding->revision,true,roiBinding->target,
                DataRevisionRef{catalogData->self.entityId,catalogData->self.generation+1}});
        }
    }
    // 同一事务清除 target 落在 affected 闭包内的其它 binding；只按 target 判定，
    // 不按名称通配；primary/ROI catalog 已在上方登记的名字不重复追加。
    {
        const auto project = data->GetProjectData();
        if (project.commitId != graph.commitId) return false;
        std::set<std::string> updated;
        for (const auto& update : transaction.bindings) updated.insert(update.binding);
        for (const auto& binding : project.bindings) {
            if (!binding.target || !affected.count(*binding.target)
                || updated.count(binding.name)) continue;
            const auto current = data->GetDataBinding(graph, binding.name);
            if (!current || current->revision != binding.revision
                || current->target != binding.target) return false;
            transaction.bindings.push_back(
                {binding.name, binding.revision, true, binding.target, {}});
            updated.insert(binding.name);
        }
    }
    // 仅退役未绑定实体也需要当前性保护，不制造无意义 binding revision。
    DataExpectation expectation; expectation.kind = DataExpectationKind::EntityHead;
    expectation.entityId = ref.entityId; expectation.expectedGeneration = ref.generation;
    transaction.expectations.push_back(expectation);
    auto notifications = data->StartDataChanges();
    if (!notifications) return false;
    const auto result = data->SetDataCommit(std::move(transaction));
    if (result.status != DataCommitStatus::Succeeded) return false;
    data->ClearRetiredLoad(ref.entityId);
    for (auto& view : m_views) {
        if (!view.isAvailable) continue;
        for (const auto& entity : entities) if (!view.dataStage->ClearRenderInput(entity)) {
            (void)StopView(view.config.id); break;
        }
    }
    if (clearsPrimary) {
        DataReadyState ready; ready.hasImageGeometry = false;
        ready.bindingRevision = primary->revision + 1;
        state->SetRenderDataReady(ready);
    }
    return true;
}

HostInternal::FeatureDataTransitionState HostViewRuntimeRegistry::Impl::StartDataTransition(
    const std::uint64_t ownerId, HostInternal::FeatureDataTransitionRequest request)
{
    if(request.input&&request.renderInput)return {};
    if(!request.renderInput)request.renderInput=VtkRenderInputView::FromImage(request.input);
    request.input.reset();
    const auto data = m_transitionData.lock();
    const auto state = m_transitionState.lock();
    if (!m_lease || !m_lease->GetIsOwnerThread() || !m_lease->GetIsActive()
        || !ownerId || !request.requestId || !request.renderInput || !request.renderInput->data
        || !request.renderInput->GetValid()
        || !request.renderInput->binding || !request.commit || !m_loadCommit || m_loadCommit->GetIsPending()
        || m_featureTransition || !data || !state || m_views.empty()) return {};
    // primary 是 Session 级输入，必须准备全部必要 View，不能只切 Feature 的局部目标。
    const auto primary = std::find_if(request.transaction.bindings.begin(), request.transaction.bindings.end(),
        [](const auto& binding) { return binding.binding == primaryVolumeBinding; });
    if (request.transaction.policy != DataPublishPolicy::RequireCurrentInputs
        || primary == request.transaction.bindings.end() || !primary->isTargetChecked
        || primary->target != std::optional<DataRevisionRef>{request.renderInput->data->self}
        || request.renderInput->binding->name != primaryVolumeBinding
        || request.renderInput->binding->target != primary->target
        || primary->expectedRevision == std::numeric_limits<DataBindingRevision>::max()
        || request.renderInput->binding->revision != primary->expectedRevision + 1) return {};
    for(std::size_t index=0;index<request.effects.size();++index) {
        const auto& effect=request.effects[index];
        if(effect.viewId.empty()||!GetViewById(effect.viewId)
            ||std::any_of(request.effects.begin(),request.effects.begin()+index,[&](const auto& prior){return prior.viewId==effect.viewId;}))return {};
    }
    auto transition = std::make_shared<FeatureTransition>();
    transition->ownerId = ownerId;
    transition->request = std::move(request);
    const auto canonical = data->GetData(data->GetDataGraph(), transition->request.renderInput->data->self);
    if (!canonical || canonical->payload != transition->request.renderInput->data->payload) return {};
    if (GetDataEntityIdValid(canonical->lifetimeScope)) {
        const auto lifetime = DataInternal::RevisionLifetime::Get(canonical);
        transition->sourceLease = lifetime ? lifetime->StartResourceUse(canonical->self, "input-transition") : nullptr;
        if (!transition->sourceLease) return {HostInternal::FeatureRunStatus::Failed, DataCommitFailure::ResultRetired, {}};
    }
    const auto& input=transition->request.renderInput;
    transition->ready.dataRevision=input->data->self;
    transition->ready.bindingRevision=input->binding->revision;
    transition->ready.cursorWorld=state->GetCursorWorld();
    if(input->image) {
        const auto payload=std::dynamic_pointer_cast<const ImageGrid3DPayload>(input->data->payload);
        if(!payload||!payload->GetValid()||!input->imageView)return {};
        transition->ready.scalarRange=payload->GetScalarRange();
        transition->ready.spacing=payload->GetGeometry().spacing;
    } else {
        const auto payload=std::dynamic_pointer_cast<const SurfaceMeshPayload>(input->data->payload);
        if(!payload||!payload->GetValid()||!input->meshView||input->mesh->GetNumberOfPoints()==0)return {};
        transition->ready.hasImageGeometry=false;
        input->mesh->GetCenter(transition->ready.cursorWorld.data());
    }
    transition->load.ownerId = ownerId;
    transition->load.transactionRevision = transition->request.requestId;
    transition->load.sourceRevision = transition->request.renderInput->data->self;
    transition->load.renderInput = transition->request.renderInput;
    for (const auto& view : m_views) {
        if (!view.isAvailable || !view.dataStage) return {};
        transition->load.stages.push_back(view.dataStage);
        const auto effect=std::find_if(transition->request.effects.begin(),transition->request.effects.end(),
            [&](const auto& item){return item.viewId==view.config.id;});
        transition->load.effects.push_back(effect==transition->request.effects.end()?std::optional<RenderEffectChange>{}:effect->change);
    }
    transition->load.stopViews = [this] {
        bool stopped = true;
        for (auto& view : m_views) {
            view.isAvailable = false;
            if (view.context) stopped = view.context->StopInput() && stopped;
        }
        return stopped;
    };
    const std::weak_ptr<FeatureTransition> weak = transition;
    transition->load.onPublish = [weak, data, state] {
        const auto active = weak.lock();
        if (!active) return false;
        auto result = data->SetDataCommit(std::move(active->request.transaction));
        active->state.commitFailure = result.failureReason;
        active->state.blockers = std::move(result.blockers);
        if (result.status != DataCommitStatus::Succeeded) return false;
        active->request.commit->SetDataCommitted(result);
        state->SetRenderDataReady(active->ready);
        return true;
    };
    transition->state = {HostInternal::FeatureRunStatus::Preparing, DataCommitFailure::None, {}};
    m_featureTransition = transition;
    transition->isAdvancing = true;
    const auto result = m_loadCommit->SetLoadCommit(transition->load);
    transition->isAdvancing = false;
    if (result.status != LoadCommitStatus::Preparing) {
        m_featureTransition.reset();
        HostInternal::FeatureDataTransitionState failure;
        failure.status=result.status==LoadCommitStatus::Cancelled?HostInternal::FeatureRunStatus::Cancelled:HostInternal::FeatureRunStatus::Failed;
        failure.commitFailure=DataCommitFailure::None;failure.effectFailure=result.effectFailure;
        return failure;
    }
    return transition->state;
}

HostInternal::FeatureDataTransitionState HostViewRuntimeRegistry::Impl::SetDataTransition(
    const std::uint64_t ownerId, const std::uint64_t requestId)
{
    if (!m_lease || !m_lease->GetIsOwnerThread() || !m_lease->GetIsActive() || !m_loadCommit || !m_featureTransition
        || m_featureTransition->ownerId != ownerId || m_featureTransition->request.requestId != requestId) {
        return {HostInternal::FeatureRunStatus::Cancelled, DataCommitFailure::None, {}};
    }
    const auto active = m_featureTransition;
    if (active->isAdvancing) return {HostInternal::FeatureRunStatus::Running, DataCommitFailure::None, {}};
    struct AdvanceGuard final {
        bool& value;
        explicit AdvanceGuard(bool& flag) : value(flag) { value = true; }
        ~AdvanceGuard() { value = false; }
    } guard(active->isAdvancing);
    const auto data = m_transitionData.lock();
    if (!data) return {};
    auto batch = data->StartDataChanges();
    if (!batch) return {};
    const auto result = m_loadCommit->SetLoadCommit(active->load);
    if (result.status == LoadCommitStatus::Preparing) return active->state;
    active->state.effectFailure=result.effectFailure;
    active->state.status = result.status == LoadCommitStatus::Succeeded ? HostInternal::FeatureRunStatus::Succeeded
        : result.status == LoadCommitStatus::Cancelled ? HostInternal::FeatureRunStatus::Cancelled : HostInternal::FeatureRunStatus::Failed;
    m_featureTransition.reset();
    // participant 已在 graph 交换之后、此 batch 的通知之前无失败接管状态。
    return std::move(active->state);
}

HostInternal::FeatureDataTransitionState HostViewRuntimeRegistry::Impl::StopDataTransition(
    const std::uint64_t ownerId, const std::uint64_t requestId)
{
    if (!m_lease || !m_lease->GetIsOwnerThread()) return {};
    if (!m_featureTransition || m_featureTransition->ownerId != ownerId
        || m_featureTransition->request.requestId != requestId) {
        return {HostInternal::FeatureRunStatus::Cancelled, DataCommitFailure::None, {}};
    }
    if (!m_loadCommit) return {};
    if (m_featureTransition->isAdvancing) return {HostInternal::FeatureRunStatus::Running, DataCommitFailure::None, {}};
    (void)m_loadCommit->SetLoadCancelled(requestId, LoadCommitFailure::Cancelled, ownerId);
    m_featureTransition.reset();
    return {HostInternal::FeatureRunStatus::Cancelled, DataCommitFailure::None, {}};
}

LoadCommitResult HostViewRuntimeRegistry::Impl::SetLoadCancelled(
    const std::uint64_t transactionRevision,
    const LoadCommitFailure failureReason)
{
    return m_loadCommit
        ? m_loadCommit->SetLoadCancelled(
            transactionRevision, failureReason)
        : LoadCommitResult{};
}

std::vector<HostInputRoute>
HostViewRuntimeRegistry::Impl::GetInputRouteValues(
    const HostViewTargets& targets) const
{
    std::vector<HostInputRoute> routes;
    const auto views = GetViewsByTargets(targets);
    routes.reserve(views.size());
    for (const auto* view : views) {
        if (!view || !view->context) continue;
        HostInputRoute route;
        route.id = view->config.id;
        route.role = view->config.role;
        route.inputMode = view->config.inputMode;
        route.context = view->context;
        routes.push_back(std::move(route));
    }
    return routes;
}

const HostRenderViewRuntime*
HostViewRuntimeRegistry::Impl::GetPrimaryView() const
{
    if (const auto* view = GetFirstViewByRole(
            HostRenderViewRole::Primary3D)) {
        return view;
    }
    for (const auto& view : m_views) {
        if (view.isAvailable
            && GetRoleIs3DView(view.config.role)) {
            return &view;
        }
    }
    for (const auto& view : m_views) {
        if (view.isAvailable) return &view;
    }
    return nullptr;
}

const HostRenderViewRuntime*
HostViewRuntimeRegistry::Impl::GetStandaloneStartView() const
{
    for (const auto& view : m_views) {
        if (view.isAvailable
            && view.config.isEventLoopEnabled) {
            return &view;
        }
    }
    return nullptr;
}

std::vector<const HostRenderViewRuntime*>
HostViewRuntimeRegistry::Impl::GetViewsByTargets(
    const HostViewTargets& targets) const
{
    std::vector<const HostRenderViewRuntime*> selected;
    selected.reserve(m_views.size());
    for (const auto& view : m_views) {
        if (!view.isAvailable) continue;
        const bool isIdSelected = !targets.viewIds.empty()
            && std::find(
                targets.viewIds.begin(),
                targets.viewIds.end(),
                view.config.id) != targets.viewIds.end();
        const bool isRoleSelected = !targets.viewRoles.empty()
            && std::find(
                targets.viewRoles.begin(),
                targets.viewRoles.end(),
                view.config.role) != targets.viewRoles.end();
        if (isIdSelected || isRoleSelected) {
            selected.push_back(&view);
        }
    }
    return selected;
}

const HostViewRuntimeRegistry::Impl::ViewLeasePorts*
HostViewRuntimeRegistry::Impl::GetLeasePorts(
    const HostRenderViewRuntime* view) const
{
    if (!view) return nullptr;
    for (std::size_t index = 0; index < m_views.size(); ++index) {
        if (&m_views[index] == view
            && index < m_leasePorts.size()) {
            return &m_leasePorts[index];
        }
    }
    return nullptr;
}

std::vector<HostFeatureView>
HostViewRuntimeRegistry::Impl::GetFeatureViews(
    const HostViewTargets& targets) const
{
    std::vector<HostFeatureView> result;
    if (!m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return result;
    }

    const auto views = GetViewsByTargets(targets);
    result.reserve(views.size());
    for (const auto* view : views) {
        if (!view || view->config.id.empty()) {
            continue;
        }
        HostFeatureView value;
        value.id = view->config.id;
        value.role = view->config.role;
        result.push_back(std::move(value));
    }
    return result;
}

std::shared_ptr<FeatureViewService>
HostViewRuntimeRegistry::Impl::GetFeaturePort(
    const std::string& viewId) const
{
    if (viewId.empty() || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return nullptr;
    }
    const auto* ports = GetLeasePorts(GetViewById(viewId));
    return ports ? ports->feature : nullptr;
}

std::weak_ptr<const HostInternal::FeatureViewLease>
HostViewRuntimeRegistry::Impl::GetViewLease(
    const std::string& viewId) const
{
    if (viewId.empty() || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return {};
    }
    // Exact view only: D-14 does not infer a lease from a role or a stale id.
    if (!GetViewById(viewId)) return {};
    return m_lease;
}

std::shared_ptr<OverlayService>
HostViewRuntimeRegistry::Impl::GetOverlayPort(
    const std::string& viewId) const
{
    if (viewId.empty() || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return nullptr;
    }
    const auto* ports = GetLeasePorts(GetViewById(viewId));
    return ports ? ports->overlay : nullptr;
}

std::optional<HostInputView>
HostViewRuntimeRegistry::Impl::GetInputView(
    const HostViewTarget& target) const
{
    if (!m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return std::nullopt;
    }
    const auto* view = GetViewBySelector(target);
    if (!view || !view->context || view->config.id.empty()) {
        return std::nullopt;
    }

    HostInputView input;
    input.view.id = view->config.id;
    input.view.role = view->config.role;
    input.renderer = view->context->GetRenderer();
    input.interactor = view->context->GetInteractor();
    if (!input.renderer || !input.interactor) {
        return std::nullopt;
    }
    return input;
}

bool HostViewRuntimeRegistry::Impl::SetFeatureViews(
    const std::string& featureId,
    const std::vector<std::string>& viewIds)
{
    if (featureId.empty() || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }

    std::vector<std::shared_ptr<AppFeaturePort>> nextViews;
    nextViews.reserve(viewIds.size());
    for (const auto& viewId : viewIds) {
        const auto* view = GetViewById(viewId);
        if (viewId.empty() || !view || !view->app.feature) {
            return false;
        }
        if (std::find(
                nextViews.begin(),
                nextViews.end(),
                view->app.feature) == nextViews.end()) {
            nextViews.push_back(view->app.feature);
        }
    }

    const auto current = m_featureViews.find(featureId);
    const auto currentViews = current == m_featureViews.end()
        ? std::vector<std::shared_ptr<AppFeaturePort>>{}
        : current->second;
    auto activeViews = currentViews;

    // 先取得所有受影响 View 的 frame admission，再改变 Feature active 状态。
    // 后续状态事务失败只会留下一个无害的额外 dirty，不会出现“返回 false
    // 但 active 状态已经部分提交且没有重绘门铃”。
    for (auto& view : m_views) {
        const bool wasActive = std::find(
            currentViews.begin(), currentViews.end(), view.app.feature)
            != currentViews.end();
        const bool willBeActive = std::find(
            nextViews.begin(), nextViews.end(), view.app.feature)
            != nextViews.end();
        if (wasActive != willBeActive
            && (!view.interaction.update
                || !view.interaction.update->SetRenderNeeded())) {
            return false;
        }
    }

    const FeatureSource source{ featureId };
    std::vector<std::shared_ptr<AppFeaturePort>> removedViews;
    std::vector<std::shared_ptr<AppFeaturePort>> addedViews;
    const auto setStoredViews = [this, &featureId](
        std::vector<std::shared_ptr<AppFeaturePort>> views) {
        if (views.empty()) {
            m_featureViews.erase(featureId);
        }
        else {
            m_featureViews[featureId] = std::move(views);
        }
    };

    for (const auto& port : currentViews) {
        if (!port
            || std::find(nextViews.begin(), nextViews.end(), port)
                != nextViews.end()) {
            continue;
        }
        if (!port->SetFeatureActive(source, false)) {
            // 回滚也可能被端口拒绝；只记录已确认成功的状态转换，
            // 保证注册表始终反映端口的最后已知状态，供后续重试。
            for (auto removed = removedViews.rbegin();
                removed != removedViews.rend(); ++removed) {
                if ((*removed)->SetFeatureActive(source, true)
                    && std::find(
                        activeViews.begin(),
                        activeViews.end(),
                        *removed) == activeViews.end()) {
                    activeViews.push_back(*removed);
                }
            }
            setStoredViews(std::move(activeViews));
            return false;
        }
        activeViews.erase(
            std::remove(activeViews.begin(), activeViews.end(), port),
            activeViews.end());
        removedViews.push_back(port);
    }
    for (const auto& port : nextViews) {
        if (!port
            || std::find(currentViews.begin(), currentViews.end(), port)
                != currentViews.end()) {
            continue;
        }
        if (!port->SetFeatureActive(source, true)) {
            for (auto added = addedViews.rbegin();
                added != addedViews.rend(); ++added) {
                if ((*added)->SetFeatureActive(source, false)) {
                    activeViews.erase(
                        std::remove(
                            activeViews.begin(),
                            activeViews.end(),
                            *added),
                        activeViews.end());
                }
            }
            for (auto removed = removedViews.rbegin();
                removed != removedViews.rend(); ++removed) {
                if ((*removed)->SetFeatureActive(source, true)
                    && std::find(
                        activeViews.begin(),
                        activeViews.end(),
                        *removed) == activeViews.end()) {
                    activeViews.push_back(*removed);
                }
            }
            setStoredViews(std::move(activeViews));
            return false;
        }
        activeViews.push_back(port);
        addedViews.push_back(port);
    }

    setStoredViews(std::move(nextViews));
    return true;
}

std::vector<std::string>
HostViewRuntimeRegistry::Impl::GetFeatureViewIds(
    const std::string& featureId) const
{
    std::vector<std::string> viewIds;
    if (featureId.empty() || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return viewIds;
    }
    const auto current = m_featureViews.find(featureId);
    if (current == m_featureViews.end()) return viewIds;

    viewIds.reserve(current->second.size());
    for (const auto& port : current->second) {
        const auto view = std::find_if(
            m_views.begin(), m_views.end(),
            [&port](const HostRenderViewRuntime& currentView) {
                return currentView.app.feature == port;
            });
        if (view != m_views.end()) {
            viewIds.push_back(view->config.id);
        }
    }
    return viewIds;
}

bool HostViewRuntimeRegistry::Impl::SetViewStatus(
    const std::vector<std::string>& viewIds,
    const std::string& status) const
{
    if (viewIds.empty() || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }

    std::vector<const HostRenderViewRuntime*> views;
    views.reserve(viewIds.size());
    for (const auto& viewId : viewIds) {
        const auto* view = GetViewById(viewId);
        if (viewId.empty() || !view || !view->context) {
            return false;
        }
        if (std::find(views.begin(), views.end(), view)
            == views.end()) {
            views.push_back(view);
        }
    }
    for (const auto* view : views) {
        if (m_isHostDriven && view->config.renderWindow) continue;
        std::string title = view->config.window.title;
        if (!status.empty()) {
            if (!title.empty()) title += " | ";
            title += status;
        }
        if (!view->context->SetWindowTitle(title)) return false;
    }
    return true;
}

bool HostViewRuntimeRegistry::Impl::SetViewWindow(
    const std::string& viewId,
    vtkSmartPointer<vtkRenderWindow> renderWindow)
{
    if (viewId.empty() || !renderWindow || !m_lease
        || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    for (auto& view : m_views) {
        if (view.config.id == viewId) {
            return view.interaction.update
                && view.interaction.update->SetRenderNeeded()
                && SetViewWindow(view, std::move(renderWindow));
        }
    }
    return false;
}

bool HostViewRuntimeRegistry::Impl::SetTimerHandler(
    const HostViewTarget& target,
    std::function<void()> handler) const
{
    if (!handler || !m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    const auto* view = GetViewBySelector(target);
    return view && view->isAvailable && view->context
        && view->context->SetTimerHandler(std::move(handler));
}

bool HostViewRuntimeRegistry::Impl::ClearTimerHandler(
    const HostViewTarget& target) const
{
    if (!m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    const auto* view = GetViewBySelector(target);
    return view && view->context
        && view->context->ClearTimerHandler();
}

bool HostViewRuntimeRegistry::Impl::SetFrameHandlers(
    std::function<void()> handler) const
{
    if (!handler || !m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }

    std::vector<const HostRenderViewRuntime*> installed;
    installed.reserve(m_views.size());
    try {
        for (const auto& view : m_views) {
            if (!view.isAvailable || !view.context
                || !view.context->SetTimerHandler(handler)) {
                for (auto current = installed.rbegin();
                    current != installed.rend(); ++current) {
                    (void)(*current)->context->ClearTimerHandler();
                }
                return false;
            }
            installed.push_back(&view);
        }
    }
    catch (...) {
        for (auto current = installed.rbegin();
            current != installed.rend(); ++current) {
            (void)(*current)->context->ClearTimerHandler();
        }
        return false;
    }
    return installed.size() == m_views.size();
}

bool HostViewRuntimeRegistry::Impl::GetInputsIdle() const
{
    if (!m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) return false;
    for (const auto& view : m_views) {
        if (view.isAvailable
            && (!view.context || !view.context->GetIsInputIdle())) {
            return false;
        }
    }
    return true;
}

bool HostViewRuntimeRegistry::Impl::SetInputsEnabled(
    const bool isEnabled) const
{
    if (!m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    bool isSet = true;
    for (const auto& view : m_views) {
        try {
            if (!view.context) {
                if (view.isAvailable) isSet = false;
                continue;
            }
            // unavailable View 已由 StopView 关闭业务输入；开启阶段跳过，
            // 关闭阶段仍重复关门以保持 Stop 幂等。
            if (!view.isAvailable && isEnabled) continue;
            if (!view.context->SetInputEnabled(isEnabled)) {
                isSet = false;
            }
        }
        catch (...) {
            isSet = false;
        }
    }
    if (!isSet && isEnabled) {
        // 任一 View 开启失败时，对全部 View 做补偿关闭；失败的实现也可能
        // 在返回 false/抛异常前发生了局部副作用，不能只回滚成功前缀。
        for (const auto& view : m_views) {
            try {
                if (view.context) {
                    (void)view.context->SetInputEnabled(false);
                }
            }
            catch (...) {
            }
        }
    }
    return isSet;
}

bool HostViewRuntimeRegistry::Impl::SetFrameGeneration(std::uint64_t generation)
{
    return m_frameRuntime->SetFrameGeneration(generation);
}

bool HostViewRuntimeRegistry::Impl::SetFrameIntents(const std::vector<HostFrameIntent>& intents)
{
    return m_frameRuntime->SetFrameIntents(intents);
}

bool HostViewRuntimeRegistry::Impl::CollectFrameUpdates()
{
    return m_frameRuntime->CollectFrameUpdates();
}

bool HostViewRuntimeRegistry::Impl::ApplyFrameUpdates()
{
    return m_frameRuntime->ApplyFrameUpdates();
}

HostFrameStageStatus HostViewRuntimeRegistry::Impl::BuildFrameStage(std::uint64_t epoch)
{
    return m_frameRuntime->BuildFrameStage(epoch);
}

void HostViewRuntimeRegistry::Impl::SetFrameCommit(std::uint64_t epoch) noexcept
{
    m_frameRuntime->SetFrameCommit(epoch);
}

bool HostViewRuntimeRegistry::Impl::SendFrameRender(std::uint64_t epoch)
{
    return m_frameRuntime->SendFrameRender(epoch);
}


std::vector<std::string>
HostViewRuntimeRegistry::Impl::GetRenderViewIds() const
{
    return m_frameRuntime->GetRenderViewIds();
}

HostInternal::RenderResult HostViewRuntimeRegistry::Impl::SendFrameRender(
    const HostInternal::RenderRequest& request,
    const std::function<bool()>& getIsRunning)
{
    return m_frameRuntime->SendFrameRender(request, getIsRunning);
}

bool HostViewRuntimeRegistry::Impl::GetFrameRenderPending() const noexcept
{
    return m_frameRuntime->GetFrameRenderPending();
}

void HostViewRuntimeRegistry::Impl::SendFrameCompletions() noexcept
{
    m_frameRuntime->SendFrameCompletions();
}

void HostViewRuntimeRegistry::Impl::ClearFrameStage() noexcept
{
    m_frameRuntime->ClearFrameStage();
}

bool HostViewRuntimeRegistry::Impl::SetModelMatrix(
    const HostViewTarget& target,
    const std::array<double, 16>& modelToWorld) const
{
    if (!m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    const auto* view = GetViewBySelector(target);
    return view && view->isAvailable && view->interaction.model
        && view->interaction.model->SetModelMatrix(modelToWorld);
}

bool HostViewRuntimeRegistry::Impl::SendViewUpdates(
    const HostViewTarget& target) const
{
    if (!m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    const auto* view = GetViewBySelector(target);
    return view && view->isAvailable && view->interaction.update
        && view->interaction.update->SendUpdates();
}

bool HostViewRuntimeRegistry::Impl::StartStandaloneView() const
{
    if (!m_lease || !m_lease->GetIsActive()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }
    const auto* view = GetStandaloneStartView();
    if (!view) return true;
    const auto context = view->context;
    return context && context->Start();
}

std::shared_ptr<AppTaskExecutor>
HostViewRuntimeRegistry::Impl::GetTaskExecutor() const
{
    return m_lease && m_lease->GetIsActive()
        && m_lease->GetIsOwnerThread()
        ? m_taskExecutor : nullptr;
}

bool HostViewRuntimeRegistry::Impl::SetDataTasksStopping()
{
    if (m_lease && !m_lease->GetIsOwnerThread()) return false;
    if (m_featureTransition) {
        const auto stopped=StopDataTransition(m_featureTransition->ownerId,m_featureTransition->request.requestId);
        if (stopped.status==HostInternal::FeatureRunStatus::Running) return false;
    }
    bool stopping=true;
    for (const auto& view:m_views)
        stopping=view.taskControl && view.taskControl->SetDataTaskStopping() && stopping;
    if (!stopping) return false;
    // primary 已切换时，显示镜像仍可能属于上一结果；只归还 Host 自己各视图
    // 的实际镜像，不按全局绑定猜测，也不清除外部 Reader 或普通消费绑定。
    for (auto& view:m_views) {
        if (!view.featureView || !view.dataStage) {if(view.isAvailable)return false;continue;}
        const auto stamp=view.featureView->GetRenderInputStamp();
        if (stamp && GetDataEntityIdValid(stamp->dataRevision.entityId)
            && !view.dataStage->ClearRenderInput(stamp->dataRevision.entityId)) return false;
    }
    const auto data=m_transitionData.lock();
    if (!data) return true;
    const auto graph=data->GetDataGraph();
    const auto binding=data->GetDataBinding(graph,primaryVolumeBinding);
    const auto input=binding&&binding->target?data->GetData(graph,*binding->target):nullptr;
    if (!input || !GetDataEntityIdValid(input->lifetimeScope)
        || input->lifetimePolicy!=DataLifetimePolicy::OwnerRetirement) return true;
    // 镜像已归还，再以原绑定版本清除当前 Owner 选择；原始普通输入仍保留绑定。
    DataTransaction transaction;
    transaction.bindings.push_back({std::string(primaryVolumeBinding),binding->revision,true,binding->target,{}});
    return data->SetDataCommit(std::move(transaction)).status==DataCommitStatus::Succeeded;
}

bool HostViewRuntimeRegistry::Impl::StopRenderTasks(
    const std::chrono::steady_clock::time_point deadline)
{
    if (m_lease && !m_lease->GetIsOwnerThread()) return false;
    if (m_frameRuntime->GetIsBusy()) return false;
    if (!m_lease) return true;

    // 与 StopLease 的停止相同序：所有 lane 先同时收到取消，再与共享
    // resources 共用同一个绝对 deadline。差异只在于不要求 Feature 已
    // 退休，使 Feature 退休检查前 render lane 请求（含输入租约）先释放。
    bool areTasksStopping = !m_renderServices
        || !m_renderServices->resources
        || m_renderServices->resources->StartStop();
    for (auto& view : m_views) {
        areTasksStopping = view.taskControl
            && view.taskControl->SetTaskStopping()
            && areTasksStopping;
    }
    if (!areTasksStopping) return false;
    bool areTasksStopped = true;
    for (auto& view : m_views) {
        areTasksStopped = view.taskControl->StopTasks(
            deadline) && areTasksStopped;
    }
    if (m_renderServices && m_renderServices->resources) {
        areTasksStopped = m_renderServices->resources->Stop(
            deadline) && areTasksStopped;
    }
    if (!areTasksStopped) return false;

    // StopTasks 已把未派发 completion 降级为取消终态；Feature 退休前
    // 完成一次 owner-thread drain，避免 completion 继续持有输入。
    SendFrameCompletions();
    return true;
}

bool HostViewRuntimeRegistry::Impl::StopLease()
{
    if (m_lease && !m_lease->GetIsOwnerThread()) return false;
    if (m_frameRuntime->GetIsBusy()) return false;
    if (!m_lease) {
        m_frameRuntime->Clear();
        m_leasePorts.clear();
        m_views.clear();
        m_loadCommit.reset();
        m_renderServices.reset();
        m_taskExecutor.reset();
        // 没有 lease 时注入的 provider 仍属于上一次失败的构建；会话已放弃
        // 对应策略，注册表不能继续持有 provider 引用。
        m_uploadContexts.clear();
        return true;
    }
    if (!m_featureViews.empty()
        || !m_lease->GetIsOwnerThread()) {
        return false;
    }

    if (m_featureTransition) {
        (void)StopDataTransition(m_featureTransition->ownerId, m_featureTransition->request.requestId);
    }
    // 所有 lane 先同时收到取消，再共用同一个绝对 deadline；超时保留整个 aggregate。
    constexpr auto taskStopLimit = std::chrono::seconds(2);
    const auto taskDeadline =
        std::chrono::steady_clock::now() + taskStopLimit;
    bool areTasksStopping = !m_renderServices
        || !m_renderServices->resources
        || m_renderServices->resources->StartStop();
    for (auto& view : m_views) {
        areTasksStopping = view.taskControl
            && view.taskControl->SetTaskStopping()
            && areTasksStopping;
    }
    if (!areTasksStopping) return false;
    bool areTasksStopped = true;
    for (auto& view : m_views) {
        areTasksStopped = view.taskControl->StopTasks(
            taskDeadline) && areTasksStopped;
    }
    if (m_renderServices && m_renderServices->resources) {
        areTasksStopped = m_renderServices->resources->Stop(
            taskDeadline) && areTasksStopped;
    }
    if (!areTasksStopped) return false;

    // StopTasks 已把所有未派发 completion 降级为取消终态；在 runtime
    // 与 callback 槽销毁前完成最后一次 owner-thread drain。
    SendFrameCompletions();

    bool areInputsStopped = true;
    for (auto& view : m_views) {
        areInputsStopped = view.context
            && view.context->StopInput()
            && areInputsStopped;
    }
    // StopPending 绝不恢复输入；全部 View 都已收到关闭 gate 与清理请求，
    // 失败项由同一 owner thread 重试完整 StopLease。
    if (!areInputsStopped) return false;

    // 先确认 lease 已停止，再提交 wrapper/runtime 释放；即使以后
    // StopLease 增加新的失败条件，也不会留下半清理状态。
    if (!m_lease->StopLease()) return false;
    m_frameRuntime->Clear();
    m_leasePorts.clear();
    m_lease.reset();

    // 释放顺序固定为 context → App/Interaction/Render/Feature adapters。
    for (auto& view : m_views) view.context.reset();
    for (auto& view : m_views) view.dataStage.reset();
    for (auto& view : m_views) view.app = {};
    for (auto& view : m_views) view.interaction = {};
    for (auto& view : m_views) view.renderBind.reset();
    for (auto& view : m_views) view.featureView.reset();
    for (auto& view : m_views) view.overlay.reset();
    for (auto& view : m_views) view.taskControl.reset();
    m_views.clear();
    m_loadCommit.reset();
    m_renderServices.reset();
    m_taskExecutor.reset();
    // 视图策略已全部销毁；释放注册表持有的 provider 引用。下一个会话必须
    // 重新 SetSharedUploadContexts/Attach，才能再次启用共享上传。
    m_uploadContexts.clear();

    return true;
}

bool HostViewRuntimeRegistry::Impl::StopRoutes()
{
    return !m_directory || m_directory->StopOwner();
}

bool HostViewRuntimeRegistry::Impl::SetInitialVisibility() const
{
    bool isSet = true;
    for (const auto& view : m_views) {
        if (!view.isAvailable || !view.app.view) {
            isSet = false;
            continue;
        }

        AppVisibilityUpdate visibility;
        if (GetRoleIs3DView(view.config.role)) {
            visibility.isPlanes3DVisible = false;
        }
        if (GetRoleIsSliceView(view.config.role)) {
            visibility.isCrosshairVisible = true;
        }
        AppViewUpdate update;
        update.visibility = visibility;
        if (!view.app.view->SendViewUpdate(update)) isSet = false;
    }
    return isSet;
}

bool HostViewRuntimeRegistry::Impl::SendRenderAll() const
{
    bool isSent = true;
    for (const auto& view : m_views) {
        if (!view.isAvailable || !view.context
            || !view.context->SendRender()) {
            isSent = false;
        }
    }
    return isSent;
}

bool HostViewRuntimeRegistry::Impl::SetInteractorsReady() const
{
    bool isReady = true;
    for (const auto& view : m_views) {
        if (!view.isAvailable || !view.context
            || !view.context->SetInteractorReady()) {
            isReady = false;
        }
    }
    return isReady;
}

std::vector<HostRenderViewEndpoint>
HostViewRuntimeRegistry::Impl::BuildEndpoints() const
{
    std::vector<HostRenderViewEndpoint> endpoints;
    endpoints.reserve(m_views.size());
    for (const auto& view : m_views) {
        if (!view.isAvailable || !view.context) continue;
        HostRenderViewEndpoint endpoint;
        endpoint.id = view.config.id;
        endpoint.role = view.config.role;
        endpoint.renderer = view.context->GetRenderer();
        endpoint.renderWindow = view.context->GetRenderWindow();
        endpoint.interactor = view.context->GetInteractor();
        if (endpoint.renderer && endpoint.renderWindow
            && endpoint.interactor) {
            endpoints.push_back(endpoint);
        }
    }
    return endpoints;
}

bool HostViewRuntimeRegistry::Impl::GetRoleIs3DView(
    const HostRenderViewRole role) const
{
    return role == HostRenderViewRole::Primary3D
        || role == HostRenderViewRole::Composite3D;
}

bool HostViewRuntimeRegistry::Impl::GetRoleIsSliceView(
    const HostRenderViewRole role) const
{
    return role == HostRenderViewRole::TopDownSlice
        || role == HostRenderViewRole::FrontBackSlice
        || role == HostRenderViewRole::LeftRightSlice;
}

HostViewRuntimeRegistry::HostViewRuntimeRegistry()
    : m_impl(std::make_unique<Impl>())
{
}

HostViewRuntimeRegistry::~HostViewRuntimeRegistry()
{
    if (!m_impl) return;
    (void)m_impl->StopRoutes();
    if (!m_impl->StopLease()) {
        std::cerr
            << "[Host] ViewSet destroyed without owner-thread StopLease.\n";
    }
}
HostViewRuntimeRegistry::HostViewRuntimeRegistry(
    HostViewRuntimeRegistry&&) noexcept = default;
HostViewRuntimeRegistry& HostViewRuntimeRegistry::operator=(
    HostViewRuntimeRegistry&& other) noexcept
{
    if (this == &other) return *this;
    if (m_impl) {
        (void)m_impl->StopRoutes();
        if (!m_impl->StopLease()) {
            std::cerr
                << "[Host] ViewSet move replaced a runtime before StopLease.\n";
        }
    }
    m_impl = std::move(other.m_impl);
    return *this;
}

bool HostViewRuntimeRegistry::Build(
    const HostCoreServices& core,
    const std::vector<HostRenderViewConfig>& configs,
    const NavigationBindings* bindings)
{
    return m_impl && m_impl->Build(core, configs, bindings);
}

bool HostViewRuntimeRegistry::SetSharedUploadContexts(
    std::map<std::string, std::shared_ptr<HostInternal::SharedUploadContext>> contexts)
{
    return m_impl && m_impl->SetSharedUploadContexts(std::move(contexts));
}

std::optional<HostRenderViewState>
HostViewRuntimeRegistry::GetViewState(
    const HostViewTarget& target) const
{
    return m_impl
        ? m_impl->GetViewState(target)
        : std::nullopt;
}

std::vector<HostRenderViewState>
HostViewRuntimeRegistry::GetViewStates() const
{
    return m_impl
        ? m_impl->GetViewStates()
        : std::vector<HostRenderViewState>{};
}

std::optional<HostSceneViewState>
HostViewRuntimeRegistry::GetSceneViewState(
    const HostViewTarget& target)
{
    auto frame = GetFrameScene(target);
    if (!frame) return std::nullopt;
    return std::move(frame->scene);
}

std::vector<HostSceneViewState>
HostViewRuntimeRegistry::GetSceneViewStates() const
{
    auto frames = GetFrameScenes();
    std::vector<HostSceneViewState> scenes;
    scenes.reserve(frames.size());
    for (auto& frame : frames) scenes.push_back(std::move(frame.scene));
    return scenes;
}

std::optional<HostInternal::FrameSceneState>
HostViewRuntimeRegistry::GetFrameScene(const HostViewTarget& target) const
{
    return m_impl ? m_impl->GetFrameScene(target) : std::nullopt;
}

std::vector<HostInternal::FrameSceneState>
HostViewRuntimeRegistry::GetFrameScenes() const
{
    return m_impl ? m_impl->GetFrameScenes() : std::vector<HostInternal::FrameSceneState>{};
}

std::optional<HostInternal::FrameTracking>
HostViewRuntimeRegistry::GetFrameTracking(const std::string& viewId) const
{
    return m_impl
        ? m_impl->GetFrameTracking(viewId)
        : std::nullopt;
}

std::weak_ptr<IHostViewDirectory>
HostViewRuntimeRegistry::GetViewDirectory() const
{
    return m_impl
        ? m_impl->GetViewDirectory()
        : std::weak_ptr<IHostViewDirectory>{};
}

std::vector<HostFeatureView>
HostViewRuntimeRegistry::GetFeatureViews(
    const HostViewTargets& targets) const
{
    return m_impl
        ? m_impl->GetFeatureViews(targets)
        : std::vector<HostFeatureView>{};
}

std::shared_ptr<FeatureViewService>
HostViewRuntimeRegistry::GetFeaturePort(
    const std::string& viewId) const
{
    return m_impl
        ? m_impl->GetFeaturePort(viewId)
        : nullptr;
}

std::shared_ptr<OverlayService>
HostViewRuntimeRegistry::GetOverlayPort(
    const std::string& viewId) const
{
    return m_impl
        ? m_impl->GetOverlayPort(viewId)
        : nullptr;
}

std::optional<HostInputView>
HostViewRuntimeRegistry::GetInputView(
    const HostViewTarget& target) const
{
    return m_impl
        ? m_impl->GetInputView(target)
        : std::nullopt;
}

std::weak_ptr<const HostInternal::FeatureViewLease>
HostViewRuntimeRegistry::GetViewLease(const std::string& viewId) const
{
    return m_impl
        ? m_impl->GetViewLease(viewId)
        : std::weak_ptr<const HostInternal::FeatureViewLease>{};
}

bool HostViewRuntimeRegistry::SetFeatureViews(
    const std::string& featureId,
    const std::vector<std::string>& viewIds)
{
    return m_impl
        && m_impl->SetFeatureViews(featureId, viewIds);
}

std::vector<std::string>
HostViewRuntimeRegistry::GetFeatureViewIds(
    const std::string& featureId) const
{
    return m_impl
        ? m_impl->GetFeatureViewIds(featureId)
        : std::vector<std::string>{};
}

bool HostViewRuntimeRegistry::SetViewStatus(
    const std::vector<std::string>& viewIds,
    const std::string& status) const
{
    return m_impl
        && m_impl->SetViewStatus(viewIds, status);
}

bool HostViewRuntimeRegistry::SetViewWindow(
    const std::string& viewId,
    vtkSmartPointer<vtkRenderWindow> renderWindow)
{
    return m_impl
        && m_impl->SetViewWindow(
            viewId, std::move(renderWindow));
}

bool HostViewRuntimeRegistry::SetTimerHandler(
    const HostViewTarget& target,
    std::function<void()> handler) const
{
    return m_impl
        && m_impl->SetTimerHandler(target, std::move(handler));
}

bool HostViewRuntimeRegistry::ClearTimerHandler(
    const HostViewTarget& target) const
{
    return m_impl && m_impl->ClearTimerHandler(target);
}

bool HostViewRuntimeRegistry::SetFrameHandlers(
    std::function<void()> handler) const
{
    return m_impl
        && m_impl->SetFrameHandlers(std::move(handler));
}

bool HostViewRuntimeRegistry::GetInputsIdle() const
{
    return m_impl && m_impl->GetInputsIdle();
}

bool HostViewRuntimeRegistry::SetInputsEnabled(
    const bool isEnabled) const
{
    return m_impl && m_impl->SetInputsEnabled(isEnabled);
}

bool HostViewRuntimeRegistry::SetFrameGeneration(
    const std::uint64_t sessionGeneration)
{
    return m_impl
        && m_impl->SetFrameGeneration(sessionGeneration);
}

bool HostViewRuntimeRegistry::SetFrameIntents(
    const std::vector<HostFrameIntent>& intents)
{
    return m_impl && m_impl->SetFrameIntents(intents);
}

HostFrameStageStatus HostViewRuntimeRegistry::BuildFrameStage(
    const std::uint64_t nextEpoch)
{
    return m_impl
        ? m_impl->BuildFrameStage(nextEpoch)
        : HostFrameStageStatus::Failed;
}

bool HostViewRuntimeRegistry::ApplyFrameUpdates()
{
    return m_impl && m_impl->ApplyFrameUpdates();
}

bool HostViewRuntimeRegistry::CollectFrameUpdates()
{
    return m_impl && m_impl->CollectFrameUpdates();
}

void HostViewRuntimeRegistry::SetFrameCommit(
    const std::uint64_t epoch) noexcept
{
    if (!m_impl) std::terminate();
    m_impl->SetFrameCommit(epoch);
}

bool HostViewRuntimeRegistry::SendFrameRender(
    const std::uint64_t epoch)
{
    return m_impl && m_impl->SendFrameRender(epoch);
}

bool HostViewRuntimeRegistry::GetFrameRenderPending() const noexcept
{
    return m_impl && m_impl->GetFrameRenderPending();
}

void HostViewRuntimeRegistry::SendFrameCompletions() noexcept
{
    if (m_impl) m_impl->SendFrameCompletions();
}

void HostViewRuntimeRegistry::ClearFrameStage() noexcept
{
    if (m_impl) m_impl->ClearFrameStage();
}

bool HostViewRuntimeRegistry::SetModelMatrix(
    const HostViewTarget& target,
    const std::array<double, 16>& modelToWorld) const
{
    return m_impl
        && m_impl->SetModelMatrix(target, modelToWorld);
}

bool HostViewRuntimeRegistry::SendViewUpdates(
    const HostViewTarget& target) const
{
    return m_impl && m_impl->SendViewUpdates(target);
}

bool HostViewRuntimeRegistry::StartStandaloneView() const
{
    return m_impl && m_impl->StartStandaloneView();
}

std::shared_ptr<AppTaskExecutor>
HostViewRuntimeRegistry::GetTaskExecutor() const
{
    return m_impl ? m_impl->GetTaskExecutor() : nullptr;
}

bool HostViewRuntimeRegistry::SetDataTasksStopping()
{
    return m_impl && m_impl->SetDataTasksStopping();
}

bool HostViewRuntimeRegistry::StopRenderTasks(
    const std::chrono::steady_clock::time_point deadline)
{
    return m_impl && m_impl->StopRenderTasks(deadline);
}

bool HostViewRuntimeRegistry::StopLease()
{
    return m_impl && m_impl->StopLease();
}

bool HostViewRuntimeRegistry::SetInitialVisibility() const
{
    return m_impl && m_impl->SetInitialVisibility();
}

bool HostViewRuntimeRegistry::SendRenderAll() const
{
    return m_impl && m_impl->SendRenderAll();
}

bool HostViewRuntimeRegistry::SetInteractorsReady() const
{
    return m_impl && m_impl->SetInteractorsReady();
}

std::vector<HostRenderViewEndpoint>
HostViewRuntimeRegistry::BuildEndpoints() const
{
    return m_impl
        ? m_impl->BuildEndpoints()
        : std::vector<HostRenderViewEndpoint>{};
}

bool HostViewRuntimeRegistry::GetRoleIs3DView(
    const HostRenderViewRole role) const
{
    return m_impl && m_impl->GetRoleIs3DView(role);
}

bool HostViewRuntimeRegistry::GetRoleIsSliceView(
    const HostRenderViewRole role) const
{
    return m_impl && m_impl->GetRoleIsSliceView(role);
}

HostInternal::RenderResult HostViewRuntimeRegistry::SendFrameRender(
    const HostInternal::RenderRequest& request,
    const std::function<bool()>& getIsRunning)
{
    return m_impl ? m_impl->SendFrameRender(request, getIsRunning) : HostInternal::RenderResult{};
}

std::vector<std::string> HostViewRuntimeRegistry::GetRenderViewIds() const
{
    return m_impl ? m_impl->GetRenderViewIds() : std::vector<std::string>{};
}

HostInternal::FeatureDataTransitionState HostViewRuntimeRegistry::StartDataTransition(
    std::uint64_t ownerId, HostInternal::FeatureDataTransitionRequest request)
{
    return m_impl ? m_impl->StartDataTransition(ownerId, std::move(request)) : HostInternal::FeatureDataTransitionState{};
}
HostInternal::FeatureDataTransitionState HostViewRuntimeRegistry::SetDataTransition(std::uint64_t ownerId, std::uint64_t requestId)
{
    return m_impl ? m_impl->SetDataTransition(ownerId, requestId) : HostInternal::FeatureDataTransitionState{};
}
HostInternal::FeatureDataTransitionState HostViewRuntimeRegistry::StopDataTransition(std::uint64_t ownerId, std::uint64_t requestId)
{
    return m_impl ? m_impl->StopDataTransition(ownerId, requestId) : HostInternal::FeatureDataTransitionState{};
}

bool HostViewRuntimeRegistry::Impl::FeatureLeasePort::PollRenderResources()
{
    // Stopping closes ordinary admissions but keeps owner cleanup available.
    const auto lease=m_lease.lock();const auto port=m_port.lock();
    return lease&&lease->GetIsOwnerThread()&&port&&HostInternal::PollFeatureRenderResources(*port);
}
