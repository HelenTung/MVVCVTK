#include "Host/Internal/HostFeatureRuntime.h"
#include "Data/DataManager.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/FeatureViewLeaseAccess.h"
#include "Host/Internal/PartCaptureGuard.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/Internal/VtkPreparedDataView.h"
#include "Host/HostViewRuntimeRegistry.h"
#include "Host/HostFrameCoordinator.h"
#include "Host/HostWorkSignal.h"
#include "Host/FeatureModelTransformPort.h"
#include "App/Services/PrimaryDataActivation.h"
#include "App/AppState.h"
#include "Data/DataService.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

namespace {
// Process-lifetime storage: a StopPending session may be released from static
// teardown after ordinary function-local statics are destroyed.
std::mutex& TransitionPortMutex()
{
    static auto* mutex = new std::mutex;
    return *mutex;
}
std::map<FeatureHostControl*, FeatureInternal::HostDataTransitionPort*>& TransitionPorts()
{
    static auto* ports = new std::map<FeatureHostControl*, FeatureInternal::HostDataTransitionPort*>;
    return *ports;
}
std::mutex& PreparedPortMutex()
{
    static auto* mutex = new std::mutex;
    return *mutex;
}
std::map<TrustedDataWritePort*, FeatureInternal::PreparedDataViewPort*>& PreparedPorts()
{
    static auto* ports = new std::map<TrustedDataWritePort*, FeatureInternal::PreparedDataViewPort*>;
    return *ports;
}
}

#include <utility>
#include <vector>

class HostFeatureRuntime::Impl final {
public:
    struct FeatureCompleteEntry final {
        std::function<void()> complete;

        void Send() noexcept
        {
            // 仅 owner thread 消费；先取走终态，重入/本批旧槽位不能重放。
            auto callback = std::exchange(complete, {});
            if (!callback) return;
            try { callback(); }
            catch (...) {}
        }
    };

    struct FeatureLifetime final {
        std::uint64_t id = 0;
        std::atomic<bool> isActive{ true };
        std::weak_ptr<AbstractDataManager> data;
        // 仅 owner thread 修改；完成队列可跨线程读取 isActive。
        std::vector<DataObserverId> observers;
        std::mutex completeMutex;
        std::vector<std::weak_ptr<FeatureCompleteEntry>> completes;

        void Stop(const bool shouldComplete)
        {
            std::vector<std::weak_ptr<FeatureCompleteEntry>> pendingCompletes;
            {
                const std::lock_guard<std::mutex> lock(completeMutex);
                isActive.store(false);
                pendingCompletes.swap(completes);
            }
            const auto manager = data.lock();
            auto pending = std::move(observers);
            observers.clear();
            if (manager) {
                for (const auto observer : pending) {
                    // 具体 DataGraphStore 的 false 仅表示该订阅已不存在。
                    (void)manager->DetachDataChange(observer);
                }
            }
            for (const auto& pendingComplete : pendingCompletes) {
                const auto entry = pendingComplete.lock();
                if (!entry) continue;
                if (shouldComplete) entry->Send();
                else entry->complete = {};
            }
        }
    };

    struct FeatureEntry final {
        std::string id;
        // attached Feature 属于 Session aggregate；只有 Detach/Stop 成功后才释放，
        // 从而保证 Feature 内的 VTK 绑定始终在 owner thread 上确定性清理。
        std::shared_ptr<HostFeature> feature;
        // DetachHost 成功后单调置位；后置 input 门禁失败时不重放 Feature teardown。
        bool isHostDetached = false;
        std::shared_ptr<FeatureLifetime> lifetime;
    };

    // Feature 只持有窄能力对象；具体 RuntimeRegistry/HotkeyRouter 只在组合根内部可见，
    // StopOwner 后所有跨层调用稳定返回失败。
    class FeatureHostBridge final {
    public:
        bool GetIsOwnerActive() const noexcept
        { return GetOwnerPorts().views != nullptr; }

        bool StartOwner(
            HostViewRuntimeRegistry& views,
            HostInputPort& input,
            const std::shared_ptr<HostFrameCoordinator>& frames,
            const std::thread::id ownerThread)
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            if (m_isActive || !frames) return false;
            m_views = &views;
            m_input = &input;
            m_frames = frames;
            m_ownerThread = ownerThread;
            m_isActive = true;
            return true;
        }

        bool StopOwner()
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            if (m_isActive
                && m_ownerThread != std::this_thread::get_id()) {
                return false;
            }
            m_isActive = false;
            m_views = nullptr;
            m_input = nullptr;
            m_frames.reset();
            m_ownerThread = {};
            return true;
        }

        std::vector<HostFeatureView> GetViews(
            const HostViewTargets& targets) const
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views ? ports.views->GetFeatureViews(targets)
                : std::vector<HostFeatureView>{};
        }

        std::shared_ptr<FeatureViewService> GetFeaturePort(
            const std::string& viewId) const
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views ? ports.views->GetFeaturePort(viewId)
                : std::shared_ptr<FeatureViewService>{};
        }

        std::shared_ptr<OverlayService> GetOverlayPort(
            const std::string& viewId) const
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views ? ports.views->GetOverlayPort(viewId)
                : std::shared_ptr<OverlayService>{};
        }

        std::optional<HostInputView> GetInputView(
            const HostViewTarget& target) const
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views ? ports.views->GetInputView(target)
                : std::optional<HostInputView>{};
        }

        std::weak_ptr<const HostInternal::FeatureViewLease> GetViewLease(
            const std::string& viewId) const
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views ? ports.views->GetViewLease(viewId)
                : std::weak_ptr<const HostInternal::FeatureViewLease>{};
        }

        FeatureDataTransitionState StartDataTransition(std::uint64_t ownerId, FeatureDataTransitionRequest request)
        {
            const auto ports = GetOwnerPorts();
            return ports.views ? ports.views->StartDataTransition(ownerId, std::move(request)) : FeatureDataTransitionState{};
        }
        FeatureDataTransitionState SetDataTransition(std::uint64_t ownerId, std::uint64_t requestId)
        {
            const auto ports = GetOwnerPorts();
            return ports.views ? ports.views->SetDataTransition(ownerId, requestId) : FeatureDataTransitionState{};
        }
        FeatureDataTransitionState StopDataTransition(std::uint64_t ownerId, std::uint64_t requestId)
        {
            const auto ports = GetOwnerPorts();
            return ports.views ? ports.views->StopDataTransition(ownerId, requestId) : FeatureDataTransitionState{};
        }

        bool SetActiveViews(
            const std::string& featureId,
            const std::vector<std::string>& viewIds)
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views
                && ports.views->SetFeatureViews(featureId, viewIds);
        }

        bool SetViewStatus(
            const std::vector<std::string>& viewIds,
            const std::string& status)
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.views
                && ports.views->SetViewStatus(viewIds, status);
        }

        bool SendSceneDelta(
            const std::string& featureId,
            FeatureSceneDelta delta,
            const std::shared_ptr<FeatureLifetime>& lifetime)
        {
            std::shared_ptr<HostFrameCoordinator> frames;
            {
                const std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_isActive) return false;
                frames = m_frames.lock();
            }
            return frames
                && lifetime && lifetime->isActive.load()
                && frames->Enqueue(featureId, std::move(delta), lifetime->id,
                    std::shared_ptr<const std::atomic<bool>>(lifetime, &lifetime->isActive));
        }

        std::optional<HostSceneViewState> GetSceneViewState(const std::string& viewId) const
        {
            const auto ports = GetOwnerPorts();
            return ports.views ? ports.views->GetSceneViewState(
                { viewId, false, HostRenderViewRole::Auxiliary }) : std::nullopt;
        }

        std::optional<HostInternal::FrameTracking> GetFrameTracking(
            const std::string& viewId) const
        {
            const auto ports = GetOwnerPorts();
            return ports.views ? ports.views->GetFrameTracking(viewId)
                : std::nullopt;
        }

        bool AttachInput(HostInputBinding binding)
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.input
                && ports.input->AttachInput(std::move(binding));
        }

        bool SetInputOwner(std::string_view id,bool active,const std::vector<std::string>& viewIds) {
            const auto ports=GetOwnerPorts();return ports.input&&ports.input->SetInputOwner(id,active,viewIds);
        }
        std::vector<EffectiveBinding> GetInputBindings(const std::string& id) const {
            const auto ports=GetOwnerPorts();return ports.input?ports.input->GetInputBindings(id):std::vector<EffectiveBinding>{};
        }
        bool DetachInput(
            const std::string_view featureId)
        {
            const OwnerPorts ports = GetOwnerPorts();
            return ports.input
                && ports.input->DetachInput(featureId);
        }

    private:
        struct OwnerPorts final {
            HostViewRuntimeRegistry* views = nullptr;
            HostInputPort* input = nullptr;
        };

        OwnerPorts GetOwnerPorts() const noexcept
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_isActive || !m_views || !m_input
                || m_ownerThread != std::this_thread::get_id()) {
                return {};
            }

            // StopOwner 只能在同一 owner thread 执行；因此锁外调用期间，
            // Registry/Input 的借用生命周期稳定，同时避免跨层锁顺序反转。
            return { m_views, m_input };
        }

        mutable std::mutex m_mutex;
        HostViewRuntimeRegistry* m_views = nullptr;
        HostInputPort* m_input = nullptr;
        std::weak_ptr<HostFrameCoordinator> m_frames;
        std::thread::id m_ownerThread;
        bool m_isActive = false;
    };

    class FeatureViewDirectoryPort final
        : public FeatureViewDirectory
        , public FeatureInternal::ViewLeasePort {
    public:
        explicit FeatureViewDirectoryPort(
            std::weak_ptr<FeatureHostBridge> bridge,
            std::shared_ptr<FeatureLifetime> lifetime)
            : m_bridge(std::move(bridge))
            , m_lifetime(std::move(lifetime))
        {
        }

        std::vector<HostFeatureView> GetViews(
            const HostViewTargets& targets) const override
        {
            const auto bridge = GetBridge();
            return bridge
                ? bridge->GetViews(targets)
                : std::vector<HostFeatureView>{};
        }

        std::shared_ptr<FeatureViewService> GetFeaturePort(
            const std::string& viewId) const override
        {
            const auto bridge = GetBridge();
            return bridge
                ? bridge->GetFeaturePort(viewId)
                : std::shared_ptr<FeatureViewService>{};
        }

        std::shared_ptr<OverlayService> GetOverlayPort(
            const std::string& viewId) const override
        {
            const auto bridge = GetBridge();
            return bridge
                ? bridge->GetOverlayPort(viewId)
                : std::shared_ptr<OverlayService>{};
        }

        std::optional<HostInputView> GetInputView(
            const HostViewTarget& target) const override
        {
            const auto bridge = GetBridge();
            return bridge
                ? bridge->GetInputView(target)
                : std::optional<HostInputView>{};
        }

        std::weak_ptr<const HostInternal::FeatureViewLease> GetLease(
            std::string_view viewId) const override
        {
            const auto bridge = GetBridge();
            return bridge
                ? bridge->GetViewLease(std::string(viewId))
                : std::weak_ptr<const HostInternal::FeatureViewLease>{};
        }

    private:
        std::shared_ptr<FeatureHostBridge> GetBridge() const
        {
            return m_lifetime->isActive.load() ? m_bridge.lock() : nullptr;
        }

        std::weak_ptr<FeatureHostBridge> m_bridge;
        std::shared_ptr<FeatureLifetime> m_lifetime;
    };

    class PreparedDataViewAdapter final : public FeatureInternal::PreparedDataViewPort {
    public:
        explicit PreparedDataViewAdapter(TrustedDataWritePort& port) : m_port(port) {}
        std::shared_ptr<const DataInternal::VtkPreparedDataView> SetPreparedDataView(
            const DataRevisionRef& revision,
            std::shared_ptr<const DataInternal::VtkPreparedDataView> view) override
        {
            return DataInternal::ToInternal(
                m_port.SetPreparedDataView(revision, DataInternal::ToPublic(view)));
        }
    private:
        TrustedDataWritePort& m_port;
    };

    class FeatureDataPort final
        : public TrustedDataPort
        , public FeatureInternal::RoiOperationPort
        , public FeatureInternal::DataLifetimePort {
    public:
        FeatureDataPort(
            const Ports& ports,
            const std::thread::id ownerThread,
            std::shared_ptr<FeatureLifetime> lifetime)
            : m_data(ports.data)
            , m_state(ports.state)
            , m_ownerThread(ownerThread)
            , m_lifetime(std::move(lifetime))
            , m_preparedAdapter(*this)
        {
            const std::lock_guard<std::mutex> lock(PreparedPortMutex());
            PreparedPorts()[this] = &m_preparedAdapter;
        }
        ~FeatureDataPort() override
        {
            const std::lock_guard<std::mutex> lock(PreparedPortMutex());
            PreparedPorts().erase(this);
        }

        RoiReadResult GetRoi(const DataGraphSnapshot& graph,
            const DataRevisionRef& roiRef, const DataRevisionRef& sourceRef) const override
        {
            const auto data = GetReadData();
            return data ? data->GetRoi(graph, roiRef, sourceRef) : RoiReadResult{};
        }

        RoiResult SetRoi(const RoiRequest& request) override
        {
            if (m_ownerThread != std::this_thread::get_id()) return {RoiError::WrongThread};
            const auto data = GetWriteData();
            return data ? data->SetRoi(request) : RoiResult{};
        }

        RoiOperationResult GetRoiOperation(const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override
        {
            const auto data=GetReadData();return data ? data->GetRoiOperation(graph,request):RoiOperationResult{};
        }
        RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition) const override
        {
            const auto data=GetReadData();return data ? data->GetRoiPreview(graph,definition):RoiReadResult{};
        }
        RoiOperationResult SetRoiOperation(const RoiOperationRequest& request) override
        {
            if (m_ownerThread!=std::this_thread::get_id()) return {RoiError::WrongThread};
            const auto data=GetWriteData();return data ? data->SetRoiOperation(request):RoiOperationResult{};
        }
        RoiOperationResult SetRoiOperationCommit(const RoiOperationRequest& request,RoiOperationResult candidate) override
        {
            if (m_ownerThread!=std::this_thread::get_id()) return {RoiError::WrongThread};
            const auto data=GetWriteData();return data ? data->SetRoiOperationCommit(request,std::move(candidate)):RoiOperationResult{};
        }
        FeatureInternal::RoiPrepareResult PrepareRoiOperation(
            const DataGraphSnapshot& graph,
            const RoiOperationRequest& request) const override
        {
            // Read-only, callable from the Feature worker: the candidate pins the
            // prepared result instead of returning a public commit token.
            const auto data=GetReadData();
            auto* port=data?FeatureInternal::GetRoiOperationPort(*data):nullptr;
            return port?port->PrepareRoiOperation(graph,request)
                :FeatureInternal::RoiPrepareResult{};
        }
        RoiOperationResult CommitRoiOperation(
            const RoiOperationRequest& request,
            const std::shared_ptr<const RoiPreparedCandidate>& candidate) override
        {
            if (m_ownerThread!=std::this_thread::get_id()) return {RoiError::WrongThread};
            const auto data=GetWriteData();
            auto* port=data?FeatureInternal::GetRoiOperationPort(*data):nullptr;
            return port?port->CommitRoiOperation(request,candidate)
                :RoiOperationResult{};
        }

        DataGraphSnapshot GetDataGraph() const override
        {
            const auto data = GetReadData();
            return data ? data->GetDataGraph() : DataGraphSnapshot{};
        }

        DataSnapshot GetData(
            const DataGraphSnapshot& graph,
            const DataRevisionRef& ref) const override
        {
            const auto data = GetReadData();
            return data ? data->GetData(graph, ref) : DataSnapshot{};
        }

        DataQueryResult GetDataQuery(
            const DataGraphSnapshot& graph,
            const DataQuery& query) const override
        {
            const auto data = GetReadData();
            return data
                ? data->GetDataQuery(graph, query) : DataQueryResult{};
        }

        std::optional<DataBinding> GetDataBinding(
            const DataGraphSnapshot& graph,
            const std::string_view name) const override
        {
            const auto data = GetReadData();
            return data
                ? data->GetDataBinding(graph, name)
                : std::optional<DataBinding>{};
        }

        ProjectDataSnapshot GetProjectData() const override
        {
            const auto data = GetReadData();
            return data ? data->GetProjectData() : ProjectDataSnapshot{};
        }

        DataRelationStatus GetDataRelation(
            const DataGraphSnapshot& graph,
            const DataRevisionRef& ref,
            const std::string_view inputRole,
            const std::string_view binding) const override
        {
            const auto data = GetReadData();
            return data
                ? data->GetDataRelation(graph, ref, inputRole, binding)
                : DataRelationStatus::Unknown;
        }

        VtkImageGridSnapshot GetImageGrid(
            const DataGraphSnapshot& graph,
            const DataRevisionRef& ref) const override
        {
            const auto data = GetReadData();
            return data ? data->GetImageGrid(graph, ref) : nullptr;
        }

        VtkImageGridSnapshot GetPrimaryImage() const override
        {
            const auto data = GetReadData();
            return data ? data->GetPrimaryImage() : nullptr;
        }

        VtkLabelMapSnapshot GetLabelMap(
            const DataGraphSnapshot& graph,
            const DataRevisionRef& ref) const override
        {
            const auto data = GetReadData();
            return data ? data->GetLabelMap(graph, ref) : nullptr;
        }

        VtkSurfaceMeshSnapshot GetSurfaceMesh(
            const DataGraphSnapshot& graph,
            const DataRevisionRef& ref) const override
        {
            const auto data = GetReadData();
            return data ? data->GetSurfaceMesh(graph, ref) : nullptr;
        }

        DataLifetimeState GetDataLifetime(const DataEntityId& scopeId) const override
        {
            const auto data = GetReadData();
            return data ? data->GetDataLifetime(scopeId) : DataLifetimeState{};
        }

        DataLifetimeState SetDataRelease(const DataEntityId& scopeId) override
        {
            const auto data = GetWriteData();
            return data ? data->SetDataRelease(scopeId) : DataLifetimeState{};
        }

        DataReleaseResult ReleaseData(const DataEntityId& scopeId) override
        {
            const auto data = GetWriteData();
            if (!data) {
                DataReleaseResult result;
                result.outcome = DataReleaseOutcome::Rejected;
                result.message = "Data release requires the Session owner thread.";
                return result;
            }
            return data->ReleaseData(scopeId);
        }

        std::weak_ptr<DataInternal::DataLifetimeAccess> GetLifetimeAccess(
            const DataEntityId& scopeId) const override
        {
            const auto data = GetReadData();
            const auto* base = dynamic_cast<const BaseDataManager*>(data.get());
            return base
                ? base->GetLifetimeAccess(scopeId)
                : std::weak_ptr<DataInternal::DataLifetimeAccess>{};
        }

        DataInternal::ReleaseOutcome Release(
            const DataEntityId& scopeId) override
        {
            const auto data = GetWriteData();
            if (!data) return DataInternal::ReleaseOutcome::Rejected;
            const auto result = data->ReleaseData(scopeId);
            return static_cast<DataInternal::ReleaseOutcome>(
                static_cast<std::uint8_t>(result.outcome));
        }

        std::unique_ptr<DataChangeBatch> StartDataChanges() override
        {
            const auto data = GetWriteData();
            return data ? data->StartDataChanges() : nullptr;
        }

        std::shared_ptr<const VtkPreparedDataView> SetPreparedDataView(
            const DataRevisionRef& ref, std::shared_ptr<const VtkPreparedDataView> prepared) override
        {
            const auto data = GetWriteData();
            return data ? data->SetPreparedDataView(ref, std::move(prepared)) : nullptr;
        }

        DataEntityId CreateDataEntityId() override
        {
            const auto data = GetWriteData();
            return data ? data->CreateDataEntityId() : DataEntityId{};
        }

        bool SetDataType(DataTypeDescriptor descriptor) override
        {
            const auto data = GetWriteData();
            return data && data->SetDataType(std::move(descriptor));
        }

        DataCommitResult SetDataCommit(DataTransaction transaction, DataCommitReceipt* receipt = nullptr) override
        {
            const auto data = GetWriteData();
            if (!data) {
                DataCommitResult result;
                result.message = "Data write requires the Session owner thread.";
                return result;
            }
            const auto state = m_state.lock();
            return state
                ? PrimaryDataActivation(*data, *state).SetDataCommit(std::move(transaction), receipt)
                : data->SetDataCommit(std::move(transaction), receipt);
        }

        DataObserverId AttachDataChange(
            DataChangeCallback callback) override
        {
            const auto data = GetWriteData();
            if (!data || !callback) return 0;
            const std::weak_ptr<FeatureLifetime> weakLifetime = m_lifetime;
            const auto observer = data->AttachDataChange(
                [weakLifetime, callback = std::move(callback)](
                    const DataChangeSet& change) {
                    const auto lifetime = weakLifetime.lock();
                    if (lifetime && lifetime->isActive.load()) callback(change);
                });
            if (observer == 0) return 0;
            try {
                m_lifetime->observers.push_back(observer);
            }
            catch (...) {
                data->DetachDataChange(observer);
                return 0;
            }
            return observer;
        }

        bool DetachDataChange(const DataObserverId observerId) override
        {
            const auto data = GetWriteData();
            if (!data) return false;
            const auto found = std::find(m_lifetime->observers.begin(),
                m_lifetime->observers.end(), observerId);
            if (found == m_lifetime->observers.end()) return false;
            // 先移除本地记录，闭包析构重入 Detach 时不会重复操作该 ID。
            m_lifetime->observers.erase(found);
            return data->DetachDataChange(observerId);
        }

    private:
        std::shared_ptr<AbstractDataManager> GetReadData() const
        {
            return m_lifetime->isActive.load() ? m_data.lock() : nullptr;
        }

        std::shared_ptr<AbstractDataManager> GetWriteData() const
        {
            if (m_ownerThread == std::thread::id{}
                || m_ownerThread != std::this_thread::get_id()) {
                return {};
            }
            return GetReadData();
        }

        std::weak_ptr<AbstractDataManager> m_data;
        std::weak_ptr<SharedInteractionState> m_state;
        std::thread::id m_ownerThread;
        std::shared_ptr<FeatureLifetime> m_lifetime;
        PreparedDataViewAdapter m_preparedAdapter;
    };

    class FeatureReadPort final : public ImageReadPort {
    public:
        FeatureReadPort(const Ports& ports, std::shared_ptr<FeatureLifetime> lifetime)
            : m_data(ports.data), m_lifetime(std::move(lifetime)) {}
        std::optional<ImageDescriptor> GetImageDescriptor() const override {
            const auto data = m_lifetime->isActive.load() ? m_data.lock() : nullptr;
            return data ? data->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        }
        std::optional<ImageReadState> GetImageReadState() const override {
            const auto data = m_lifetime->isActive.load() ? m_data.lock() : nullptr;
            return data ? data->GetImageReadState() : std::optional<ImageReadState>{};
        }
        ImageReadResult GetImageReadResult(const ImageReadRequest& request) const override {
            const auto data = m_lifetime->isActive.load() ? m_data.lock() : nullptr;
            return data ? data->GetImageReadResult(request, TaskStopToken{}) : ImageReadResult{};
        }
        ImageReadChunkResult GetImageReadChunk(const ImageReadRequest& request,
            std::size_t voxelOffset) const override {
            const auto data = m_lifetime->isActive.load() ? m_data.lock() : nullptr;
            return data ? data->GetImageReadChunk(request, voxelOffset, TaskStopToken{})
                : ImageReadChunkResult{};
        }
    private:
        std::weak_ptr<AbstractDataManager> m_data;
        std::shared_ptr<FeatureLifetime> m_lifetime;
    };

    class FeatureHostTransitionPort final : public FeatureInternal::HostDataTransitionPort {
    public:
        explicit FeatureHostTransitionPort(FeatureHostControl& host) : m_host(host) {}
        HostInternal::FeatureDataTransitionState StartDataTransition(
            HostInternal::FeatureDataTransitionRequest request) override
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
            return HostInternal::ToInternal(
                m_host.StartDataTransition(HostInternal::ToPublic(request)));
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        }
        HostInternal::FeatureDataTransitionState SetDataTransition(
            const std::uint64_t requestId) override
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
            return HostInternal::ToInternal(m_host.SetDataTransition(requestId));
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        }
        HostInternal::FeatureDataTransitionState StopDataTransition(
            const std::uint64_t requestId) override
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
            return HostInternal::ToInternal(m_host.StopDataTransition(requestId));
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        }
    private:
        FeatureHostControl& m_host;
    };

    class FeatureHostControlPort final
        : public FeatureHostControl, public FeatureModelTransformPort {
    public:
        FeatureHostControlPort(
            std::weak_ptr<FeatureHostBridge> bridge,
            std::string featureId,
            std::function<bool(std::function<void()>)> onOwnerComplete,
            std::shared_ptr<FeatureLifetime> lifetime,
            std::weak_ptr<HostWorkSignal> workSignal,
            std::weak_ptr<SharedInteractionState> state)
            : m_bridge(std::move(bridge))
            , m_featureId(std::move(featureId))
            , m_onOwnerComplete(std::move(onOwnerComplete))
            , m_lifetime(std::move(lifetime))
            , m_workSignal(std::move(workSignal))
            , m_state(std::move(state))
            , m_transitionPort(std::make_unique<FeatureHostTransitionPort>(*this))
        {
            const std::lock_guard<std::mutex> lock(TransitionPortMutex());
            TransitionPorts()[this] = m_transitionPort.get();
        }
        ~FeatureHostControlPort() override
        {
            const std::lock_guard<std::mutex> lock(TransitionPortMutex());
            TransitionPorts().erase(this);
        }

        std::optional<ModelTransformSnapshot> GetTransformState() const override
        {
            const auto state = GetStateOwner();
            return state ? std::optional<ModelTransformSnapshot>(
                state->GetTransformState()) : std::nullopt;
        }

        std::optional<std::uint64_t> StartTransform(
            const ModelTransformSnapshot& expected) override
        {
            const auto state = GetStateOwner();
            const auto token = state ? state->StartTransform(m_featureId, expected) : std::nullopt;
            if (token) (void)SendWorkAvailable();
            return token;
        }

        bool SetTransformPreview(std::uint64_t token, std::uint64_t sequence,
            const std::array<double, 16>& matrix) override
        {
            const auto state = GetStateOwner();
            const bool isSet = state && state->SetTransformPreview(
                m_featureId, token, sequence, matrix);
            if (isSet) (void)SendWorkAvailable();
            return isSet;
        }

        bool SetTransformCommit(std::uint64_t token, std::uint64_t sequence,
            const std::array<double, 16>& matrix) override
        {
            const auto state = GetStateOwner();
            const bool isSet = state && state->SetTransformPreview(
                m_featureId, token, sequence, matrix, true);
            if (isSet) (void)SendWorkAvailable();
            return isSet;
        }

        bool StopTransform(std::uint64_t token) override
        {
            const auto state = GetStateOwner();
            const bool isSet = state && state->StopTransform(m_featureId, token);
            if (isSet) (void)SendWorkAvailable();
            return isSet;
        }

        FeatureDataTransitionState StartDataTransition(FeatureDataTransitionRequest request) override
        {
            const auto bridge = m_bridge.lock();
            return m_lifetime->isActive.load() && bridge
                ? bridge->StartDataTransition(m_lifetime->id, std::move(request)) : FeatureDataTransitionState{};
        }
        FeatureDataTransitionState SetDataTransition(std::uint64_t requestId) override
        {
            const auto bridge = m_bridge.lock();
            return m_lifetime->isActive.load() && bridge
                ? bridge->SetDataTransition(m_lifetime->id, requestId) : FeatureDataTransitionState{};
        }
        FeatureDataTransitionState StopDataTransition(std::uint64_t requestId) override
        {
            const auto bridge = m_bridge.lock();
            return bridge ? bridge->StopDataTransition(m_lifetime->id, requestId) : FeatureDataTransitionState{};
        }

        bool SetActiveViews(
            const std::vector<std::string>& viewIds) override
        {
            if (!m_lifetime->isActive.load()) return false;
            const auto bridge = m_bridge.lock();
            return bridge
                && bridge->SetActiveViews(m_featureId, viewIds);
        }

        bool SetViewStatus(
            const std::vector<std::string>& viewIds,
            const std::string& status) override
        {
            if (!m_lifetime->isActive.load()) return false;
            const auto bridge = m_bridge.lock();
            return bridge
                && bridge->SetViewStatus(viewIds, status);
        }

        bool SendSceneDelta(FeatureSceneDelta delta) override
        {
            if (!m_lifetime || !m_lifetime->isActive.load()) return false;
            for (auto& display : delta.displays) {
                if ((!display.featureId.empty() && display.featureId != m_featureId)
                    || (!display.operation.featureId.empty()
                        && display.operation.featureId != m_featureId)
                    || (display.operation.attachmentId != 0
                        && display.operation.attachmentId != m_lifetime->id)) return false;
                display.featureId = m_featureId;
                display.operation.featureId = m_featureId;
                display.operation.attachmentId = m_lifetime->id;
            }
            const auto bridge = m_bridge.lock();
            const bool isSent = bridge
                && bridge->SendSceneDelta(m_featureId, std::move(delta), m_lifetime);
            if (isSent) (void)SendWorkAvailable();
            return isSent;
        }

        std::uint64_t GetAttachmentId() const noexcept override
        {
            return m_lifetime && m_lifetime->isActive.load() ? m_lifetime->id : 0;
        }

        std::optional<HostSemanticTarget> GetDisplayTarget(
            const std::string& viewId, const std::string& localId) const override
        {
            const auto bridge = m_bridge.lock();
            const auto scene = GetAttachmentId() != 0 && bridge
                ? bridge->GetSceneViewState(viewId) : std::nullopt;
            const auto tracking = GetAttachmentId() != 0 && bridge
                ? bridge->GetFrameTracking(viewId) : std::nullopt;
            if (!scene || !scene->isAvailable || !tracking
                || tracking->sceneEpoch == 0
                || tracking->renderedEpoch < tracking->sceneEpoch)
                return std::nullopt;
            for (const auto& display : scene->displays) {
                if (display.featureId == m_featureId && display.localId == localId
                    && display.operation.attachmentId == GetAttachmentId()) {
                    // Deprecated public epoch projection, sourced from the
                    // internal frame tracking.
                    return HostSemanticTarget{ display, {}, tracking->sceneEpoch, 0 };
                }
            }
            return std::nullopt;
        }

        bool GetSemanticTargetValid(const HostSemanticTarget& target) const override
        {
            return GetTargetValid(m_bridge, m_lifetime, m_featureId, target);
        }

        bool AttachInput(HostInputBinding binding) override
        {
            if (GetAttachmentId() == 0 || binding.featureId != m_featureId) {
                return false;
            }
            if (binding.getTarget && binding.onTargetInput) {
                binding.onTargetInput = [callback = std::move(binding.onTargetInput),
                    bridge = m_bridge, lifetime = m_lifetime, id = m_featureId](
                    const InteractionEvent& event, const HostSemanticTarget& target) {
                    if (event.eventKind == InteractionEventKind::Cancel)
                        return callback(event, target);
                    if (!GetTargetValid(bridge, lifetime, id, target)) {
                        auto cancel = event;
                        cancel.eventKind = InteractionEventKind::Cancel;
                        (void)callback(cancel, target);
                        return InteractionResult{ true, true, false, InteractionFailureReason::StateRejected };
                    }
                    return callback(event, target);
                };
            }
            if(binding.onAction)binding.onAction=[callback=std::move(binding.onAction),bridge=m_bridge,lifetime=m_lifetime,id=m_featureId](
                std::string_view action,const InteractionEvent& event,const std::optional<HostSemanticTarget>& target) {
                if(target&&event.eventKind!=InteractionEventKind::Cancel&&!GetTargetValid(bridge,lifetime,id,*target)) {
                    auto cancel=event;cancel.eventKind=InteractionEventKind::Cancel;(void)callback(action,cancel,target);
                    return InteractionResult{true,true,false,InteractionFailureReason::StateRejected};
                }
                return callback(action,event,target);
            };
            const auto bridge = m_bridge.lock();
            return bridge
                && bridge->AttachInput(std::move(binding));
        }

        bool SetInputOwner(std::string_view id,bool active,const std::vector<std::string>& viewIds) override {
            if(GetAttachmentId()==0||id!=m_featureId)return false;
            const auto bridge=m_bridge.lock();return bridge&&bridge->SetInputOwner(id,active,viewIds);
        }
        std::vector<EffectiveBinding> GetInputBindings(const std::string& id) const override {
            const auto bridge=m_bridge.lock();return GetAttachmentId()!=0&&bridge?bridge->GetInputBindings(id):std::vector<EffectiveBinding>{};
        }
        bool DetachInput(
            const std::string_view featureId) override
        {
            if (!m_lifetime->isActive.load()) return false;
            if (featureId != std::string_view(m_featureId)) {
                return false;
            }
            const auto bridge = m_bridge.lock();
            return bridge
                && bridge->DetachInput(featureId);
        }

        bool SendOwnerComplete(
            std::function<void()> complete) override
        {
            if (!m_onOwnerComplete || !complete || !m_lifetime->isActive.load()) return false;
            const auto lifetime = m_lifetime;
            const auto entry = std::make_shared<FeatureCompleteEntry>();
            entry->complete = std::move(complete);
            std::function<void()> guarded = [lifetime, entry]() {
                if (lifetime->isActive.load()) entry->Send();
            };
            bool isSent = false;
            {
                // 私有投递器只入队；完成项接纳与本挂载 Stop 原子决定。
                const std::lock_guard<std::mutex> lock(lifetime->completeMutex);
                if (!lifetime->isActive.load()) return false;
                auto& pending = lifetime->completes;
                pending.erase(std::remove_if(pending.begin(), pending.end(),
                    [](const auto& value) { return value.expired(); }), pending.end());
                pending.push_back(entry);
                isSent = m_onOwnerComplete(std::move(guarded));
            }
            // 宿主工作通知可能执行外部代码，必须在完成队列锁外发出。
            if (isSent) (void)SendWorkAvailable();
            return isSent;
        }

        bool SendWorkAvailable() override
        {
            if (!m_lifetime->isActive.load()) return false;
            const auto signal = m_workSignal.lock();
            return signal && signal->SendWorkAvailable();
        }

    private:
        std::shared_ptr<SharedInteractionState> GetStateOwner() const
        {
            const auto bridge = m_bridge.lock();
            return bridge && bridge->GetIsOwnerActive()
                && m_lifetime && m_lifetime->isActive.load() ? m_state.lock() : nullptr;
        }

        static bool GetTargetValid(const std::weak_ptr<FeatureHostBridge>& weakBridge,
            const std::shared_ptr<FeatureLifetime>& lifetime, const std::string& id,
            const HostSemanticTarget& target)
        {
            if (!lifetime || !lifetime->isActive.load() || target.display.featureId != id
                || target.sceneEpoch == 0 || target.objectId.empty() || target.resultRevision == 0
                || target.display.operation.attachmentId != lifetime->id) return false;
            const auto bridge = weakBridge.lock();
            const auto scene = bridge ? bridge->GetSceneViewState(target.display.viewId) : std::nullopt;
            const auto tracking = bridge ? bridge->GetFrameTracking(target.display.viewId) : std::nullopt;
            return scene && tracking && scene->isAvailable
                && target.sceneEpoch <= tracking->sceneEpoch
                && std::find(scene->displays.begin(), scene->displays.end(), target.display)
                    != scene->displays.end();
        }
        std::weak_ptr<FeatureHostBridge> m_bridge;
        std::string m_featureId;
        std::function<bool(std::function<void()>)> m_onOwnerComplete;
        std::shared_ptr<FeatureLifetime> m_lifetime;
        std::weak_ptr<HostWorkSignal> m_workSignal;
        std::weak_ptr<SharedInteractionState> m_state;
        std::unique_ptr<FeatureHostTransitionPort> m_transitionPort;
    };

    static std::atomic<std::uint64_t> s_nextAttachmentId;
    std::optional<std::vector<FeatureOperationState>> GetOperationStates() const;
    bool AttachFeature(const std::shared_ptr<HostFeature>& feature);
    DetachResult DetachFeature(const HostFeature& feature);
    bool DetachFeatures();
    void SendFeatureTicks() noexcept;
    class MutationGuard final {
    public:
        explicit MutationGuard(bool& isChanging) : m_isChanging(isChanging) { m_isChanging = true; }
        ~MutationGuard() { m_isChanging = false; }
    private:
        bool& m_isChanging;
    };
    bool m_isChanging = false;
    Ports m_ports;
    std::vector<FeatureEntry> features;
    std::shared_ptr<FeatureHostBridge> featureBridge;
};

std::atomic<std::uint64_t> HostFeatureRuntime::Impl::s_nextAttachmentId{ 1 };

std::optional<std::vector<FeatureOperationState>> HostFeatureRuntime::Impl::GetOperationStates() const
{
    if (m_isChanging || !featureBridge || m_ports.ownerThread != std::this_thread::get_id())
        return std::nullopt;
    try {
        const auto bridge = featureBridge;
        std::vector<FeatureOperationState> result;
        const auto entries = features;
        for (const auto& entry : entries) {
            if (entry.isHostDetached || !entry.feature || !entry.lifetime
                || !entry.lifetime->isActive.load()) continue;
            std::vector<FeatureOperationState> operations;
            if (const auto* provider = FeatureInternal::GetOperationStateProvider(
                    entry.feature.get(), entry.lifetime->id)) {
                for (const auto& state : provider->GetOperationStates()) {
                    operations.push_back(HostInternal::ToPublic(state));
                }
            } else {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
                operations = entry.feature->GetOperationStates();
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
            }
            if (!entry.lifetime->isActive.load() || bridge != featureBridge) return std::nullopt;
            std::vector<std::uint64_t> requestIds;
            for (auto& state : operations) {
                if (state.operation.requestId == 0 || state.stateRevision == 0
                    || static_cast<unsigned>(state.status) > static_cast<unsigned>(FeatureRunStatus::Stopping)
                    || (!state.operation.featureId.empty() && state.operation.featureId != entry.id)
                    || (state.operation.attachmentId != 0
                        && state.operation.attachmentId != entry.lifetime->id)
                    || !std::isfinite(state.progress) || state.progress < 0.0 || state.progress > 1.0
                    || std::find(requestIds.begin(), requestIds.end(), state.operation.requestId)
                        != requestIds.end()) return std::nullopt;
                std::vector<std::string> roles;
                for (const auto& input : state.inputs) {
                    if (input.role.empty() || !GetDataRevisionRefValid(input.source)
                        || std::find(roles.begin(), roles.end(), input.role) != roles.end()) return std::nullopt;
                    roles.push_back(input.role);
                }
                if (std::any_of(state.outputs.begin(), state.outputs.end(),
                    [](const auto& output) { return !GetDataRevisionRefValid(output); })) return std::nullopt;
                requestIds.push_back(state.operation.requestId);
                state.operation.featureId = entry.id;
                state.operation.attachmentId = entry.lifetime->id;
                result.push_back(std::move(state));
            }
        }
        if (features.size() != entries.size()) return std::nullopt;
        return result;
    }
    catch (...) { return std::nullopt; }
}

void HostFeatureRuntime::Impl::SendFeatureTicks() noexcept
{
    if (m_isChanging) return;
    // 用户 tick 可重入 Detach/Stop；遍历固定批次，并在每次调用前核验仍挂载。
    std::vector<FeatureEntry> tickEntries;
    try { tickEntries = features; }
    catch (...) { return; }
    const auto bridge = featureBridge;
    for (const auto& entry : tickEntries) {
        if (bridge != featureBridge) break;
        const auto current = std::find_if(features.begin(), features.end(),
            [&entry](const FeatureEntry& value) {
                return value.feature == entry.feature && value.id == entry.id
                    && value.lifetime == entry.lifetime;
            });
        if (current == features.end() || current->isHostDetached || !entry.feature) continue;
        try { (void)entry.feature->OnHostTick(); }
        catch (...) {
            try { std::cerr << "[Host] Feature tick failed: " << entry.id << '\n'; }
            catch (...) {}
        }
    }
}

bool HostFeatureRuntime::Impl::AttachFeature(
    const std::shared_ptr<HostFeature>& feature)
{
    if (m_isChanging) return false;
    const MutationGuard mutation(m_isChanging);
    if (!featureBridge
        || m_ports.ownerThread != std::this_thread::get_id()
        || !feature
        || !m_ports.input) {
        return false;
    }

    std::string id;
    try {
        id = feature->GetFeatureId();
    }
    catch (...) {
        return false;
    }
    if (id.empty()) {
        return false;
    }
    for (const auto& entry : features) {
        const auto& current = entry.feature;
        if (entry.id == id
            || (current && current.get() == feature.get())) {
            return false;
        }
    }

    if (!featureBridge) return false;
    const std::weak_ptr<FeatureHostBridge> weakBridge =
        featureBridge;
    HostFeatureContext context;
    std::shared_ptr<FeatureLifetime> lifetime;
    auto attachmentId = s_nextAttachmentId.load();
    do {
        if (attachmentId == std::numeric_limits<std::uint64_t>::max()) return false;
    } while (!s_nextAttachmentId.compare_exchange_weak(attachmentId, attachmentId + 1));
    try {
        lifetime = std::make_shared<FeatureLifetime>();
        lifetime->id = attachmentId;
        lifetime->data = m_ports.data;
        context.views =
            std::make_shared<FeatureViewDirectoryPort>(weakBridge, lifetime);
        context.read = std::make_shared<FeatureReadPort>(m_ports, lifetime);
        context.data = std::make_shared<FeatureDataPort>(m_ports, m_ports.ownerThread, lifetime);
        context.host = std::make_shared<FeatureHostControlPort>(
            weakBridge,
            id,
            m_ports.onOwnerComplete, lifetime, m_ports.workSignal, m_ports.state);
    }
    catch (...) {
        return false;
    }

    const auto clearRejectedAttach = [&]() noexcept {
        try {
            (void)feature->DetachHost();
        }
        catch (...) {
        }
        // Idempotent: also covers a partial attach that installed the guard and
        // then failed before the FeatureEntry was published.
        try {
            if (auto* directory =
                    FeatureInternal::GetPartCaptureGuardDirectory(*m_ports.input)) {
                directory->RemovePartCaptureGuard(id, attachmentId);
            }
        }
        catch (...) {
        }
        lifetime->Stop(false);
        try {
            (void)m_ports.input->DetachInput(id);
        }
        catch (...) {
        }
        try {
            (void)m_ports.views->SetFeatureViews(
                id, {});
        }
        catch (...) {
        }
    };
    try {
        if (!feature->AttachHost(context)) {
            clearRejectedAttach();
            return false;
        }
        // The Feature already registered its attach-scoped capture guard; this
        // registry instance owns the directory that the input route consults.
        // Installation failure rolls the whole attach back.
        auto* captureGuard = FeatureInternal::GetAttachedPartCaptureGuard(
            feature.get(), attachmentId);
        if (captureGuard) {
            auto* directory = FeatureInternal::GetPartCaptureGuardDirectory(
                *m_ports.input);
            if (!directory
                || !directory->InstallPartCaptureGuard(
                    id, attachmentId, captureGuard)) {
                clearRejectedAttach();
                return false;
            }
        }
        const auto insertAt = std::lower_bound(
            features.begin(), features.end(), id,
            [](const FeatureEntry& entry, const std::string& value) {
                return entry.id < value;
            });
        features.insert(insertAt, FeatureEntry{ id, feature, false, lifetime });
    }
    catch (...) {
        clearRejectedAttach();
        return false;
    }
    return true;
}

HostFeatureRuntime::DetachResult HostFeatureRuntime::Impl::DetachFeature(
    const HostFeature& feature)
{
    if (m_isChanging) return DetachResult::Rejected;
    const MutationGuard mutation(m_isChanging);
    if (!featureBridge
        || m_ports.ownerThread != std::this_thread::get_id()) {
        return DetachResult::Rejected;
    }
    const auto entry = std::find_if(
        features.begin(),
        features.end(),
        [&feature](const FeatureEntry& current) {
            const auto& value = current.feature;
            return value && value.get() == &feature;
        });
    if (entry == features.end()) {
        return DetachResult::Rejected;
    }
    if (!entry->isHostDetached) {
        // 先由组合根收回跨视图状态，再允许 Feature 丢弃宿主回调。
        const auto oldViewIds =
            m_ports.views->GetFeatureViewIds(entry->id);
        if (!m_ports.views->SetFeatureViews(entry->id, {})) {
            return DetachResult::Rejected;
        }
        bool isDetached = false;
        try {
            isDetached = const_cast<HostFeature&>(feature).DetachHost();
        }
        catch (...) {
            isDetached = false;
        }
        if (!isDetached) {
            if (!m_ports.views->SetFeatureViews(entry->id, oldViewIds)) {
                std::cerr
                    << "[Host] Feature detach rollback did not restore all views.\n";
                return DetachResult::StopPending;
            }
            return DetachResult::Rejected;
        }
        entry->isHostDetached = true;
        entry->lifetime->Stop(true);
        // Detach success point: the Feature implementation is about to be
        // released, so its non-owning guard must leave this registry's
        // directory before a same-id attachment can be installed.
        if (m_ports.input) {
            if (auto* directory =
                    FeatureInternal::GetPartCaptureGuardDirectory(*m_ports.input)) {
                directory->RemovePartCaptureGuard(entry->id,
                    entry->lifetime ? entry->lifetime->id : 0);
            }
        }
    }
    if (!m_ports.input
        || !m_ports.input->DetachInput(entry->id)) {
        return DetachResult::Rejected;
    }
    features.erase(entry);
    return DetachResult::Detached;
}

bool HostFeatureRuntime::Impl::DetachFeatures()
{
    if (m_isChanging) return false;
    if (features.empty()) return true;
    if (m_ports.ownerThread!=std::this_thread::get_id()) return false;
    const MutationGuard mutation(m_isChanging);
    bool progressed=true;
    while (!features.empty() && progressed) {
        progressed=false;
        // A producer may be blocked by a consumer later in this pass. Attempt every Feature;
        // retry producers only after another cleanup actually advanced, never spin on blockers.
        for (std::size_t index=features.size();index>0;--index) {
            auto& entry=features[index-1];
            if (!entry.isHostDetached) {
                if (!m_ports.views || !m_ports.views->SetFeatureViews(entry.id,{}) || !entry.feature) continue;
                bool detached=false;
                try {detached=entry.feature->DetachHost();} catch (...) {}
                if (!detached) {
                    std::cerr << "[Host] Feature detach pending: " << entry.id << '\n';
                    continue;
                }
                entry.isHostDetached=true;entry.lifetime->Stop(true);
                if (m_ports.input) {
                    if (auto* directory =
                            FeatureInternal::GetPartCaptureGuardDirectory(*m_ports.input)) {
                        directory->RemovePartCaptureGuard(entry.id,
                            entry.lifetime ? entry.lifetime->id : 0);
                    }
                }
                progressed=true;
            }
            if (!m_ports.input || !m_ports.input->DetachInput(entry.id)) continue;
            features.erase(features.begin()+static_cast<std::ptrdiff_t>(index-1));
            progressed=true;
        }
    }
    return features.empty();
}

HostFeatureRuntime::HostFeatureRuntime() : m_impl(std::make_unique<Impl>()) {}
HostFeatureRuntime::~HostFeatureRuntime() = default;

bool HostFeatureRuntime::StartOwner(Ports ports)
{
    if (m_impl->featureBridge || !m_impl->features.empty() || !ports.views
        || !ports.input || !ports.frames || ports.data.expired() || ports.state.expired()
        || ports.ownerThread != std::this_thread::get_id()) return false;
    auto bridge = std::make_shared<Impl::FeatureHostBridge>();
    if (!bridge->StartOwner(*ports.views, *ports.input, ports.frames, ports.ownerThread)) return false;
    m_impl->m_ports = std::move(ports);
    m_impl->featureBridge = std::move(bridge);
    return true;
}

bool HostFeatureRuntime::StopOwner()
{
    if (m_impl->m_isChanging || !m_impl->features.empty()) return false;
    if (m_impl->featureBridge && !m_impl->featureBridge->StopOwner()) return false;
    // 旧端口只持有旧 bridge 的 weak_ptr；重建永远分配新 bridge。
    m_impl->featureBridge.reset();
    m_impl->m_ports = {};
    return true;
}
bool HostFeatureRuntime::AttachFeature(const std::shared_ptr<HostFeature>& feature)
{ return m_impl->AttachFeature(feature); }
HostFeatureRuntime::DetachResult HostFeatureRuntime::DetachFeature(const HostFeature& feature)
{ return m_impl->DetachFeature(feature); }
bool HostFeatureRuntime::DetachFeatures() { return m_impl->DetachFeatures(); }
void HostFeatureRuntime::SendFeatureTicks() noexcept { m_impl->SendFeatureTicks(); }
bool HostFeatureRuntime::GetIsEmpty() const noexcept { return m_impl->features.empty(); }
bool HostFeatureRuntime::GetIsChanging() const noexcept { return m_impl->m_isChanging; }

std::optional<std::vector<FeatureOperationState>> HostFeatureRuntime::GetOperationStates() const
{ return m_impl->GetOperationStates(); }

FeatureInternal::HostDataTransitionPort* FeatureInternal::GetHostDataTransitionPort(
    FeatureHostControl& host)
{
    const std::lock_guard<std::mutex> lock(TransitionPortMutex());
    const auto found = TransitionPorts().find(&host);
    return found == TransitionPorts().end() ? nullptr : found->second;
}

FeatureInternal::PreparedDataViewPort* FeatureInternal::GetPreparedDataViewPort(
    TrustedDataWritePort& port)
{
    const std::lock_guard<std::mutex> lock(PreparedPortMutex());
    const auto found = PreparedPorts().find(&port);
    return found == PreparedPorts().end() ? nullptr : found->second;
}

FeatureInternal::ViewLeasePort* FeatureInternal::GetViewLeasePort(
    const HostFeatureContext& context)
{
    // The per-attachment view directory owns the lease capability; a plain
    // FeatureViewDirectory (tests, independent hosts) has none and features
    // fall back to the Phase 1 public lease.
    return dynamic_cast<ViewLeasePort*>(context.views.get());
}

FeatureInternal::DataLifetimePort* FeatureInternal::GetDataLifetimePort(
    TrustedDataPort& data)
{
    // B3 (D-03a/c): source-only capability; ports that do not expose it keep
    // the deprecated public release path.
    return dynamic_cast<DataLifetimePort*>(&data);
}
