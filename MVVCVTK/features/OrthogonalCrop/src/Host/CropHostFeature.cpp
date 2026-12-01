#include "Host/CropHostFeature.h"
#include "Host/Internal/FeatureRenderResourcePoll.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Routing/CropRouter.h"
#include <stdexcept>

#include "App/Services/FeatureViewService.h"
#include "Data/DataPayloads.h"
#include "Data/Internal/VtkPreparedDataView.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/SdkFeatureAdapterRegistry.h"
#include "Host/Internal/FeatureViewLeaseAccess.h"
#include "Interaction/CropBridge.h"

namespace {
HostInternal::FeatureDataTransitionState StartHostDataTransition(
    FeatureHostControl* host, HostInternal::FeatureDataTransitionRequest request)
{
    auto* port = host ? FeatureInternal::GetHostDataTransitionPort(*host) : nullptr;
    return port ? port->StartDataTransition(std::move(request))
                : HostInternal::FeatureDataTransitionState{};
}
HostInternal::FeatureDataTransitionState SetHostDataTransition(
    FeatureHostControl* host, const std::uint64_t requestId)
{
    auto* port = host ? FeatureInternal::GetHostDataTransitionPort(*host) : nullptr;
    return port ? port->SetDataTransition(requestId)
                : HostInternal::FeatureDataTransitionState{};
}
HostInternal::FeatureDataTransitionState StopHostDataTransition(
    FeatureHostControl* host, const std::uint64_t requestId)
{
    auto* port = host ? FeatureInternal::GetHostDataTransitionPort(*host) : nullptr;
    return port ? port->StopDataTransition(requestId)
                : HostInternal::FeatureDataTransitionState{};
}
}

#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstring>
#include <cmath>
#include <exception>
#include <iostream>
#include <mutex>
#include <limits>
#include <map>
#include <deque>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
constexpr std::string_view kFeatureId = "OrthogonalCrop";
constexpr std::string_view cropResultBinding =
    "analysis.crop.active";
constexpr std::string_view cropInputBinding =
    "feature.crop.input";
CropFailure GetCropFailure(DataCommitFailure failure)
{
    if (failure==DataCommitFailure::ResultInUse) return CropFailure::ResultInUse;
    if (failure==DataCommitFailure::ResultRetired) return CropFailure::ResultRetired;
    if (failure==DataCommitFailure::OutOfMemory) return CropFailure::LowRam;
    return CropFailure::VersionMismatch;
}

VtkRenderInputSnapshot BuildRootRenderInput(const CropInputSnapshot& source,
    const DataGraphSnapshot& graph,const DataBinding& binding)
{
    if(source.image) {
        auto image=std::make_shared<VtkImageGridView>(*source.image);
        image->graph=graph;image->data=source.data;image->binding=binding;
        return VtkRenderInputView::FromImage(std::move(image));
    }
    if(source.mesh)return VtkRenderInputView::FromMesh(graph,binding,source.mesh);
    return {};
}

CropFailure GetCropPreviewFailure(RenderEffectFailure failure) {
    if(failure==RenderEffectFailure::PrecisionNotMet)return CropFailure::PrecisionNotMet;
    if(failure==RenderEffectFailure::ResourceLimit)return CropFailure::ResourceLimit;
    return CropFailure::PreviewNotReady;
}

bool GetFacetUsed(
    const DataGraphSnapshot& graph,
    const DataTypeId& type,
    const DataFacetId& facet)
{
    if (!graph.view) return false;
    const auto facets = graph.view->GetDataFacets(type);
    return std::find(facets.begin(), facets.end(), facet)
        != facets.end();
}

bool GetImageReady(vtkImageData* image)
{
    if (!image || !image->GetScalarPointer()) {
        return false;
    }
    int dimensions[3] = { 0, 0, 0 };
    image->GetDimensions(dimensions);
    return dimensions[0] > 0
        && dimensions[1] > 0
        && dimensions[2] > 0;
}

}

namespace {
bool GetTargetsSame(const std::optional<CropHostTarget>& a,const std::optional<CropHostTarget>& b) {
    if(bool(a)!=bool(b))return false;if(!a)return true;
    return a->inputBinding==b->inputBinding&&a->referenceView.viewId==b->referenceView.viewId
        &&a->referenceView.isViewRoleUsed==b->referenceView.isViewRoleUsed&&a->referenceView.viewRole==b->referenceView.viewRole
        &&a->targetViews.viewIds==b->targetViews.viewIds&&a->targetViews.viewRoles==b->targetViews.viewRoles;
}
bool GetRestoreOptionsDefault(const CropDocumentRequest& request) {
    // Non-restore commands do not consume a RAM budget. Accept the old header's
    // default as well as the new automatic value for existing callers.
    return request.restoreResult && (request.availableRamBytes==0 || request.availableRamBytes==512ULL*1024*1024);
}
bool GetPresentationSame(const std::optional<RoiPresentationSettings>& a,
    const std::optional<RoiPresentationSettings>& b) {
    if(bool(a)!=bool(b))return false;
    if(!a)return true;
    return a->volumeEnabled==b->volumeEnabled
        &&a->isColourByObject==b->isColourByObject
        &&a->hasExplicitColour==b->hasExplicitColour
        &&a->colour==b->colour&&a->opacityScale==b->opacityScale
        &&a->boundary==b->boundary;
}
bool GetDocumentRequestsSame(const CropDocumentRequest& a,const CropDocumentRequest& b) {
    const bool isMetadataSame=bool(a.roiMetadata)==bool(b.roiMetadata)
        &&(!a.roiMetadata||(a.roiMetadata->name==b.roiMetadata->name
            &&a.roiMetadata->group==b.roiMetadata->group
            &&a.roiMetadata->description==b.roiMetadata->description
            &&a.roiMetadata->isArchived==b.roiMetadata->isArchived
            &&GetPresentationSame(a.roiMetadata->presentation,b.roiMetadata->presentation)));
    return a.action==b.action&&a.documentId==b.documentId&&a.requestId==b.requestId&&a.expectedRevision==b.expectedRevision
        &&a.sourceRevision==b.sourceRevision&&GetTargetsSame(a.target,b.target)&&a.restoreResult==b.restoreResult
        &&a.availableRamBytes==b.availableRamBytes&&bool(a.archive)==bool(b.archive)
        &&(!a.archive||CropHistory::GetArchivesSame(*a.archive,*b.archive))
        &&isMetadataSame&&a.expectedCatalogRevision==b.expectedCatalogRevision;
}
}

// 公开头不再携带实现类型；本 TU 独占声明并定义私有实现。
namespace CropInternal { class HostFeatureImpl; }

class CropInternal::HostFeatureImpl : public FeatureInternal::OperationStateProvider
    , public HostFeature {
public:
    ~HostFeatureImpl()
    {
        HostInternal::UnregisterSdkFeatureAdapter(m_entryOwner);
        if (m_registeredFeature && m_attachmentId != 0) {
            FeatureInternal::UnregisterOperationStateProvider(m_registeredFeature, m_attachmentId);
        }
    }
    class Document;
    // SDK 适配器登记：只做一次，先于任何宿主挂接。
    bool RegisterOwner(CropHostFeature& owner)
    {
        m_entryOwner = &owner;
        return HostInternal::RegisterSdkFeatureAdapter(&owner, this);
    }
    std::string_view GetFeatureId() const noexcept override;
    FeatureDataContract GetDataContract() const override;
    bool AttachHost(const HostFeatureContext& context) override;
    bool DetachHost() override;
    bool OnHostTick() override;
    bool AttachHost(CropHostFeature& owner,const HostFeatureContext& context);
    bool DetachHostCore();
    // Fresh-attach failure rollback: clears attach-side documents/context
    // without host view callbacks or business completion delivery.
    void RollbackFreshAttach() noexcept;
    bool OnHostTickCore();
    bool StartWidget(const CropHostTarget& target,std::optional<CropShape> shape,
        std::optional<CropRemovalMode> removalMode);
    bool ExitWidget();
    bool SelectPreviousNode();
    bool SelectNextNode();
    bool SetMeshInput(vtkPolyData* mesh);
    bool ClearMeshInput();
    bool SetInputSource(CropDocumentId id, std::optional<DataRevisionRef> output);
    std::optional<CropResultRecord> GetInputSource() const;
    std::vector<CropNodeId> GetAppliedPath() const;
    bool DetachPageDraft();
    bool RetirePublishedResult(DataRevisionRef output, const std::vector<CropRetireBinding>& clearBindings,
        std::vector<std::string>* blockers);
    std::optional<DataRevisionRef> GetParentOutput(CropDocumentId document, CropNodeId nodeId) const;
    std::optional<CropShape> GetNodeShape(CropDocumentId document, CropNodeId nodeId) const;
    CropBuildAdmission SendRequest(CropBuildRequest request,CropBuildCallback callback);
    CropEditAdmission SendRequest(CropEditRequest request,CropEditCallback callback,bool discardDraft=false,bool pageDraft=false);
    std::vector<CropNodeId> GetDraftNodes(CropDocumentId id, CropNodeId anchor) const;
    CropNodeId GetAppliedPageDraftAnchor() const;
    CropDocumentAdmission SendRequest(CropDocumentRequest request,CropDocumentCallback callback);
    CropHostState GetState() const;
    CropHostState GetState(CropDocumentId id) const;
    std::vector<CropViewPreviewInternal> GetViewPreviewsForTest() const;
    bool ForceAmbiguousViewForTest(const std::string& viewId);
    std::vector<CropDocumentId> GetDocuments() const;
    std::optional<CropDocumentArchive> GetArchive(CropDocumentId id) const;
    CropHistorySnapshot GetHistory(CropDocumentId id,CropNodeId after,std::size_t limit) const;
    std::optional<CropEditOutcome> GetOutcome(CropDocumentId id,CropRequestId request) const;
    std::optional<CropBuildOutcome> GetBuildOutcome(CropDocumentId id,CropRequestId request) const;
    std::optional<CropDocumentOutcome> GetDocumentOutcome(CropDocumentId id,CropRequestId request) const;
    CropPruneImpact GetPruneImpact(CropDocumentId id,const CropPruneRequest& request) const;
    CropPreviewPrecision GetPreviewPrecision(CropDocumentId id,const std::string& viewId,const std::vector<CropVectorDouble3Array>& points) const;
    std::vector<HostInternal::FeatureOperationState> GetPublicOperationStates() const;
    std::vector<HostInternal::FeatureOperationState> GetOperationStates() const override
    {
        return GetPublicOperationStates();
    }
    const HostFeature* m_registeredFeature = nullptr;
    std::uint64_t m_attachmentId = 0;
    bool GetIsAttached() const noexcept { return m_isAttached; }
    void SetViewCancelHandler(std::function<void()> handler) { m_onViewCancel = std::move(handler); }
    void SetPendingViewCancelHandler(std::function<bool(CropDocumentId,std::uint64_t)> handler)
    { m_onPendingViewCancel = std::move(handler); }
    CropOpeningPhase GetOpeningPhase(CropDocumentId document) const;
    CropDocumentAdmission StartDocument(CropDocumentRequest request,CropDocumentCallback callback,bool deferView=false);
private:
    bool GetOwnerReady() const noexcept;
    std::shared_ptr<Document> GetDocument(CropDocumentId id) const;
    struct DocumentOpen;
    bool SendDocumentOpen(bool cancel=false);
    void StartDocumentView(const std::shared_ptr<DocumentOpen>& open);
    CropFailure GetRequestFailure(CropDocumentId id,CropRequestId request) const;
    std::shared_ptr<DocumentOpen> m_open;
    CropRequestId m_expiredRequest=0;
    bool m_isPublishing=false;
    std::vector<std::shared_ptr<Document>> m_documents;
    std::shared_ptr<Document> m_current;
    std::function<void()> m_onViewCancel;
    std::function<bool(CropDocumentId,std::uint64_t)> m_onPendingViewCancel;
    std::weak_ptr<Document> m_inputDocument;
    HostFeatureContext m_context;
    // D-14 dispatch-boundary lease capability shared by managed documents.
    FeatureInternal::ViewLeasePort* m_leasePort = nullptr;
    CropHostFeature* m_owner=nullptr;
    // 公开 entry 恒等指针；不随 Detach 清空，供适配器注销与保活使用。
    // 构造期不能取 weak_from_this()（shared_ptr 尚未建立），保活在每次调用内取。
    CropHostFeature* m_entryOwner=nullptr;
    std::shared_ptr<const std::thread::id> m_ownerThread;
    bool m_isAttached=false;
    // True only while this attach attempt may own the registered input binding;
    // a false AttachInput return clears it before rollback.
    bool m_hasInput=false;
    bool m_isStopping=false,m_isDetaching=false;
};

// 公开头声明的私有 Impl：只作为 SPI 适配器的具体载体。
class CropHostFeature::Impl final : public CropInternal::HostFeatureImpl {};

namespace {
// SDK 公开头只暴露 HostFeatureEntry；仓内实现经适配器注册表取回 SPI 适配器。
CropInternal::HostFeatureImpl* GetCropImpl(const CropHostFeature& feature) noexcept
{
    return static_cast<CropInternal::HostFeatureImpl*>(
        HostInternal::GetSdkFeatureAdapter(&feature));
}
}

class CropInternal::HostFeatureImpl::Document final {
    friend class CropInternal::HostFeatureImpl;
public:
    struct CompleteItem final {
        std::optional<CropBuildRequest> request;
        std::optional<DataBinding> primaryBinding;
        CropResultId resultId=0;
        bool isDelivered=false;
        CropBuildCallback onComplete;
        std::optional<CropBuildResult> result;
        std::optional<RenderInputStamp> waitInput;
        std::vector<std::string> waitViewIds;
        bool isQueued = false;
    };

    struct CompleteState final {
        std::mutex mutex;
        std::vector<std::shared_ptr<CompleteItem>> items;
        bool isActive = true;
    };

    struct PublishGuard final {
        explicit PublishGuard(bool& isPublishing)
            : m_isPublishing(isPublishing)
        {
            m_isPublishing = true;
        }

        ~PublishGuard()
        {
            m_isPublishing = false;
        }

    private:
        bool& m_isPublishing;
    };

    struct BuildPublication final {
        std::vector<CropResultRecord> records;
        std::shared_ptr<const DataInternal::VtkPreparedDataView> prepared;
        CropBuildResult result;
        CropHostState state;
        HostInternal::FeatureOperationState operation;
        HostInternal::FeatureOperationState resultOperation;
        std::shared_ptr<CompleteState> completeState;
        std::shared_ptr<CompleteItem> completeItem;
    };

    std::function<void(DataTransaction,std::shared_ptr<BuildPublication>)> m_publicationSink;
    struct SourceTransition final : DataCommitReceipt {
        CropBridge* bridge;
        CropBridge::SourceCommit prepared;
        std::uint64_t requestId;
        bool isCommitted=false;
        std::shared_ptr<BuildPublication> publication;
        bool isDocument=false;
        std::function<void(const DataCommitResult&)> onCommit;
        SourceTransition(CropBridge* value,CropBridge::SourceCommit token,std::uint64_t id)
            : bridge(value),prepared(std::move(token)),requestId(id) {}
        void SetDataCommitted(const DataCommitResult& committed) noexcept override {
            bridge->SetSourceCommit(std::move(prepared));
            if (onCommit) onCommit(committed);
            isCommitted=true;
        }
    };

    Document() = default;
    bool GetOwnerReady() const noexcept {
        const auto owner=std::atomic_load(&m_ownerThread);
        return owner && *owner==std::this_thread::get_id();
    }

    bool AttachHost(
        CropHostFeature& owner,
        const HostFeatureContext& context);
    bool DetachHost();
    // Fresh-attach failure rollback: releases only this document's local ports
    // and objects; no history cancel, completion delivery, or host view calls.
    void RollbackFreshAttach() noexcept;
    bool OnHostTick();
    bool StartWidget(const CropHostTarget& target,std::optional<CropShape> shape,
        std::optional<CropRemovalMode> removalMode);
    bool ExitWidget();
    bool SelectPreviousNode();
    bool SelectNextNode();
    bool SetMeshInput(vtkPolyData* mesh);
    bool ClearMeshInput();
    CropHostState GetState() const;
    std::vector<CropViewPreviewInternal> GetViewPreviewsForTest() const;
    CropPreviewPrecision GetPreviewPrecision(CropDocumentId documentId,const std::string& viewId,const std::vector<CropVectorDouble3Array>& points) const;
    std::vector<HostInternal::FeatureOperationState> GetOperationStates() const;

private:
    bool StartCrop(const CropHostTarget& target);
    bool StartSourcePreview(bool isDocument=false,bool isActivation=false);
    void SetBuildPublished(BuildPublication& publication, const DataCommitResult& commit) noexcept;
    void SetBuildFailed(const std::shared_ptr<CompleteState>& state,
        const std::shared_ptr<CompleteItem>& item, CropBuildResult result);
    bool SendDocumentRequest();
    void SetDocumentComplete(CropFailure failure,std::vector<DataLifetimeBlocker> blockers={},std::uint64_t completedRevision=0);
    void SendDocumentCompletes();
    bool SendResultReleases();
    void ClearBuildingResult();
    bool SendSourcePreview();
    bool CancelSourcePreview();
    bool ExitCropMode();
    std::optional<CropInputSnapshot> GetCropInput(
        const CropHostTarget& target) const;
    bool GetTargetsValid(
        const HostViewTargets& targets) const;
    bool SetActiveViews(
        const std::vector<std::string>& viewIds) const;
    bool SetCropInput(const CropHostTarget& target);
    std::optional<CropBuildResult> SetBuildResult(
        const CropInputSnapshot& source,
        const DataBinding& resultBinding,
        CropMaterializationCandidate candidate,
        const std::shared_ptr<CompleteState>& completeState,
        const std::shared_ptr<CompleteItem>& completeItem);
    bool ClearResultBinding();
    bool BuildCropResult(
        const CropHostTarget& target,
        CropBuildCallback onComplete,CropNodeId nodeId=0,CropBuildOptions options={},
        std::shared_ptr<CompleteItem> completeItem={},std::optional<DataRevisionRef> inputRoi={});
    bool SaveRoi(const CropDocumentRequest& request,CropDocumentCallback onComplete);
    static bool RemoveComplete(
        const std::shared_ptr<CompleteState>& state,
        const std::shared_ptr<CompleteItem>& item);
    static bool SetCompleteResult(
        const std::shared_ptr<CompleteState>& state,
        const std::shared_ptr<CompleteItem>& item,
        CropBuildResult result,
        std::optional<RenderInputStamp> waitInput,
        std::vector<std::string> waitViewIds);
    static bool SendComplete(
        const std::shared_ptr<CompleteState>& state,
        const std::shared_ptr<CompleteItem>& item);
    void CancelCompletes();
    bool SendReadyCompletes();
    std::optional<RenderInputStamp> GetActiveInputStamp() const;
    bool SendSceneDelta(
        FeatureScenePriority priority,
        std::optional<RenderInputStamp> inputStamp = {});
    std::uint64_t GetNextSceneRequestId() noexcept;
    void ClearBorrowed();

public:
    CropBuildAdmission SendRequest(CropBuildRequest request,CropBuildCallback onComplete);
    std::optional<CropBuildOutcome> GetBuildOutcome(CropDocumentId documentId,CropRequestId requestId) const;
    CropDocumentAdmission SendRequest(CropDocumentRequest request,CropDocumentCallback onComplete);
    std::optional<CropDocumentOutcome> GetDocumentOutcome(CropDocumentId documentId,CropRequestId requestId) const;
    CropEditAdmission SendRequest(CropEditRequest request,CropEditCallback onComplete,bool discardDraft=false,bool pageDraft=false);
    CropHistorySnapshot GetHistory(CropDocumentId documentId,CropNodeId after,std::size_t limit) const;
    std::optional<CropEditOutcome> GetOutcome(CropDocumentId documentId,CropRequestId requestId) const;
    CropPruneImpact GetPruneImpact(CropDocumentId documentId,const CropPruneRequest& request) const;

private:
    enum class RequestKind { Edit,Build,Document };
    struct RequestEntry final {CropDocumentId documentId=0;RequestKind kind=RequestKind::Edit;std::uint64_t order=0;};
    struct EditCommand final {CropEditRequest request;CropEditOutcome outcome;CropEditCallback callback;bool delivered=false;bool discardDraft=false;bool pageDraft=false;};
    CropFailure GetRequestFailure(CropDocumentId documentId,CropRequestId requestId,RequestKind kind) const;
    CropFailure ReserveRequest(CropDocumentId documentId,CropRequestId requestId,RequestKind kind);
    void ForgetRequest(CropRequestId requestId) noexcept;
    void CaptureEditOutcomes();
    bool TrimRequests(CropDocumentId documentId,std::size_t limit);
    void SendEditCompletes();
    struct RequestReservation final {
        Document* owner;CropRequestId id;bool committed=false;
        ~RequestReservation() {if(!committed)owner->ForgetRequest(id);}
    };
    std::map<CropRequestId,RequestEntry> m_requests;
    std::map<CropDocumentId,CropRequestId> m_expiredRequests;
    std::map<CropRequestId,EditCommand> m_editCommands;
    std::uint64_t m_requestOrder=1;
    std::unique_ptr<CropBridge> m_bridge;
    std::shared_ptr<SourceTransition> m_sourceTransition;
    struct DocumentCommand final {
        CropDocumentRequest request;
        CropDocumentOutcome outcome;
        CropDocumentCallback onComplete;
        bool isDelivered=false;
    };
    std::map<CropRequestId,std::shared_ptr<CompleteItem>> m_buildCommands;
    std::map<CropRequestId,DocumentCommand> m_documentCommands;
    CropRequestId m_pendingDocumentRequest=0;
    bool m_documentSourceCommitted=false;
    CropDocumentId m_lastClosedDocument=0;
    std::uint64_t m_lastClosedRevision=0;
    std::shared_ptr<FeatureViewDirectory> m_views;
    std::shared_ptr<TrustedDataPort> m_data;
    std::shared_ptr<FeatureHostControl> m_host;
    // D-14: attach-scoped source-only lease capability; a null port means the
    // host has no lease contract.
    FeatureInternal::ViewLeasePort* m_leasePort = nullptr;
    CropHostState m_dataState;
    std::shared_ptr<const DataInternal::VtkPreparedDataView> m_resultPrepared;
    HostInternal::FeatureOperationState m_operation;
    HostInternal::FeatureOperationState m_resultOperation;
    bool m_isBuildPending = false;
    std::optional<CropResultRecord> m_buildRecord;
    std::optional<CropHostTarget> m_activeTarget;
    std::vector<std::string> m_activeViewIds;
    std::shared_ptr<CompleteState> m_completeState;
    std::shared_ptr<const std::thread::id> m_ownerThread;
    bool m_isPublishing = false;
    bool m_isAttached = false;
    bool m_isEditingDocument=true;
    // 仅 DetachHost 停机路径置真：允许清理已不可读的 DerivedRevision 账本，正常交互仍按 ResultInUse 等待。
    bool m_isStopping=false;
    bool m_isVisible=true;
    bool m_allowInputRestore=false;
};

struct CropInternal::HostFeatureImpl::DocumentOpen final {
    std::shared_ptr<Document> previous,next;
    std::shared_ptr<Document::SourceTransition> transition;
    CropRequestId requestId=0;
    CropRequestId closeRequest=0;
    bool isNew=false;
    std::optional<HostInternal::FeatureDataTransitionState> terminal;
    std::optional<HostInternal::FeatureDataTransitionRequest> pendingView;
    CropFailure preparationFailure=CropFailure::None;
    struct RestoreWork final {
        std::future<CropMaterializationCandidate> result;
        std::thread worker;
        std::shared_ptr<std::atomic<bool>> cancelled;
        ~RestoreWork(){if(cancelled)cancelled->store(true);if(worker.joinable())worker.join();}
    };
    std::unique_ptr<RestoreWork> restore;
    std::shared_ptr<Document::CompleteItem> restoreItem;
    DataBinding resultBinding;
};

bool CropInternal::HostFeatureImpl::Document::AttachHost(
    CropHostFeature& owner,
    const HostFeatureContext& context)
{
    if (owner.weak_from_this().expired()
        || !context.views
        || !context.data
        || !context.host) {
        return false;
    }
    // 首次有效 Attach 固定 owner；无效请求不能占用线程身份。
    auto thread=std::atomic_load(&m_ownerThread);
    if (!thread) {
        auto candidate=std::make_shared<const std::thread::id>(std::this_thread::get_id());
        (void)std::atomic_compare_exchange_strong(&m_ownerThread,&thread,candidate);
    }
    if (!GetOwnerReady()) return false;
    if (m_isAttached) {
        return m_views == context.views
            && m_data == context.data
            && m_host == context.host
            && GetOwnerReady();
    }

    if (!m_bridge) m_bridge=std::make_unique<CropBridge>();
    m_views = context.views;
    m_data = context.data;
    m_host = context.host;
    m_leasePort = FeatureInternal::GetViewLeasePort(context);
    m_bridge->SetWorkAvailable(
        [weakHost = std::weak_ptr<FeatureHostControl>(context.host)] {
            if (const auto host = weakHost.lock())
                (void)host->SendWorkAvailable();
        });
    m_completeState = std::make_shared<CompleteState>();
    m_dataState = {};

    m_operation = {};
    m_resultOperation = {};
    m_isBuildPending = false;
    // 重新挂载必须清除上一轮 DetachHost 的停机标记，否则 SetDocumentComplete /
    // SendDocumentRequest 仍按停机语义清理账本，重挂载后的正常文档交互被误判。
    m_isStopping = false;
    m_isAttached = true;
    return true;
}

bool CropInternal::HostFeatureImpl::Document::DetachHost()
{
    if (!GetOwnerReady()) return !std::atomic_load(&m_ownerThread);
    if (!m_isAttached) {
        return true;
    }
    if (!GetOwnerReady() || m_isPublishing) {
        return false;
    }
    // 停机路径：首次仍按原语义排队关闭；已有待处理关闭请求（重试）时不再要求
    // 恢复编辑视图，并允许清理已不可读的 DerivedRevision 账本。
    m_isStopping = true;
    // 离线源提交失败（典型为停机期间数据阶段已停用）会在 SetDocumentComplete 中
    // 清空待处理关闭请求；此时仍需退出编辑模式，否则后续 Stop 重试永远回到
    // 在线转场并卡在 PreviewNotReady，文档无法释放。
    if (m_pendingDocumentRequest || m_dataState.failureReason == CropFailure::PreviewNotReady)
        m_isEditingDocument = false;

    if (m_bridge && m_bridge->GetCropHistory().documentId) {
        if (!m_pendingDocumentRequest) {
            // 占用未改变时不重复准备同一失败候选；消费者关闭/Reader 释放后再恢复。
            if (m_dataState.failureReason == CropFailure::ResultInUse) {
                const auto graph = m_data->GetDataGraph();
                const auto results = m_bridge->GetHistory(0, 1).results;
                for (const auto& blocker : m_dataState.blockers) {
                    if (blocker.owner == "DerivedRevision" && graph.view->GetData(blocker.revision)) return false;
                    for (const auto& result : results) {
                        const auto lifetime = FeatureInternal::GetLifetimeState(*m_data, result.scopeId);
                        if (std::any_of(lifetime.blockers.begin(), lifetime.blockers.end(), [&](const auto& live) {
                            return live.revision == blocker.revision && live.owner == blocker.owner;
                        })) return false;
                    }
                }
            }
            const auto history=m_bridge->GetCropHistory();
            CropDocumentRequest closing;closing.action=CropDocumentAction::CloseDocument;
            closing.documentId=history.documentId;closing.requestId=CropHistory::CreateNodeId();
            closing.expectedRevision=history.stateRevision;
            if (!SendRequest(closing,{})) return false;
        }
        // Detach/Stop retries pump the same close transaction even when ordinary frames are stopped.
        (void)OnHostTick();
        // 第一拍可能只完成源提交（retireScopes）并返回；停机路径没有后续帧，
        // 这里再补一拍让同一关闭事务执行 ClearDocument，避免 Document detach pending。
        if (m_bridge->GetCropHistory().documentId && m_documentSourceCommitted && !m_sourceTransition)
            (void)OnHostTick();
        if (m_bridge->GetCropHistory().documentId) {
            std::cerr << "[Crop] Document detach pending"
                << " editing=" << m_isEditingDocument
                << " transition=" << static_cast<bool>(m_sourceTransition)
                << " source_committed=" << m_documentSourceCommitted
                << " failure=" << static_cast<int>(m_dataState.failureReason)
                << " blockers=" << m_dataState.blockers.size() << '\n';
            for (const auto& blocker : m_dataState.blockers)
                std::cerr << "[Crop] Release blocker: " << blocker.owner << '\n';
            return false;
        }
    }
    const PublishGuard guard(m_isPublishing);
    if (!CancelSourcePreview()) return false;
    CancelCompletes();
    SendDocumentCompletes();
    bool isReleased = true;
    if (m_bridge && m_bridge->GetCropBound()) {
        if (m_bridge->GetCropActive()) {
            isReleased = m_bridge->ExitCrop();
        }
        isReleased = m_bridge->ClearBindings() && isReleased;
    }
    isReleased = ClearResultBinding() && isReleased;
    isReleased = SetActiveViews({}) && isReleased;
    if (!isReleased) return false;
    m_activeTarget.reset();
    m_activeViewIds.clear();
    m_dataState = {};m_resultPrepared.reset();
    m_isAttached = false;
    m_leasePort = nullptr;
    ClearBorrowed();
    return true;
}

void CropInternal::HostFeatureImpl::Document::RollbackFreshAttach() noexcept
{
    // Fresh attach created only this document's local bridge/ports; there is
    // no published history or completion ledger to cancel or deliver.
    m_sourceTransition.reset();
    m_requests.clear();
    m_expiredRequests.clear();
    m_editCommands.clear();
    m_buildCommands.clear();
    m_documentCommands.clear();
    m_pendingDocumentRequest = 0;
    m_documentSourceCommitted = false;
    m_isBuildPending = false;
    m_buildRecord.reset();
    m_activeTarget.reset();
    m_activeViewIds.clear();
    m_resultPrepared.reset();
    m_operation = {};
    m_resultOperation = {};
    m_bridge.reset();
    m_leasePort = nullptr;
    m_isAttached = false;
    m_isPublishing = false;
    ClearBorrowed();
}

void CropInternal::HostFeatureImpl::Document::ClearBorrowed()
{
    m_views.reset();
    m_data.reset();
    m_host.reset();
    m_completeState.reset();
    m_dataState = {};
}

bool CropInternal::HostFeatureImpl::Document::SetCropInput(
    const CropHostTarget& target)
{
    auto input = GetCropInput(target);
    if (!m_bridge || !input) {
        return false;
    }

    return m_bridge->SetCropInput(std::move(*input));
}

std::optional<CropInputSnapshot>
CropInternal::HostFeatureImpl::Document::GetCropInput(
    const CropHostTarget& target) const
{
    if (!m_data || target.inputBinding.empty()) return std::nullopt;
    const auto graph = m_data->GetDataGraph();
    if (!graph.view) return std::nullopt;

    const auto binding = m_data->GetDataBinding(graph, target.inputBinding);
    if (!binding || !binding->target) return std::nullopt;
    const auto data = m_data->GetData(graph, *binding->target);
    if (!data) return std::nullopt;

    CropInputSnapshot input;
    input.graph = graph;
    input.binding = binding;
    input.data = data;
    if (GetFacetUsed(
            graph, data->type, DataFacets::scalarGrid3D)) {
        input.image = m_data->GetImageGrid(graph, data->self);
        if (!input.image || !GetImageReady(input.image->image)) {
            return std::nullopt;
        }
        input.image->image->GetBounds(
            input.inputModelBounds.data());
    }
    else if (GetFacetUsed(
            graph, data->type, DataFacets::surfaceMesh)) {
        input.mesh = m_data->GetSurfaceMesh(graph, data->self);
        if (!input.mesh || !input.mesh->mesh) {
            return std::nullopt;
        }
        input.mesh->mesh->GetBounds(
            input.inputModelBounds.data());
    }
    else {
        return std::nullopt;
    }
    return input;
}

bool CropInternal::HostFeatureImpl::Document::GetTargetsValid(
    const HostViewTargets& targets) const
{
    if (!m_views
        || (targets.viewIds.empty()
            && targets.viewRoles.empty())) {
        return false;
    }
    const auto views = m_views->GetViews(targets);
    if (views.empty()) {
        return false;
    }
    for (const auto& viewId : targets.viewIds) {
        if (viewId.empty()
            || std::none_of(
                views.begin(), views.end(),
                [&viewId](const HostFeatureView& view) {
                    return view.id == viewId;
                })) {
            return false;
        }
    }
    for (const auto role : targets.viewRoles) {
        if (std::none_of(
                views.begin(), views.end(),
                [role](const HostFeatureView& view) {
                    return view.role == role;
                })) {
            return false;
        }
    }
    return true;
}

bool CropInternal::HostFeatureImpl::Document::SetActiveViews(
    const std::vector<std::string>& viewIds) const
{
    return !m_isEditingDocument||(m_host&&m_host->SetActiveViews(viewIds));
}

bool CropInternal::HostFeatureImpl::Document::StartCrop(
    const CropHostTarget& target)
{
    if (!m_isAttached
        || !m_views
        || !m_bridge
        || (target.referenceView.viewId.empty()
            && !target.referenceView.isViewRoleUsed)) {
        return false;
    }
    const auto referenceView =
        m_views->GetInputView(target.referenceView);
    if (!referenceView) {
        return false;
    }
    const auto referencePort =
        m_views->GetFeaturePort(referenceView->view.id);
    if (!referencePort) return false;

    const auto& requestedTargets = target.targetViews;
    if (!GetTargetsValid(requestedTargets)) {
        return false;
    }
    const auto targetViews = m_views->GetViews(requestedTargets);
    // Legacy widget commands resume the established target only. Cross-document
    // source/view changes use Create/Activate's atomic data/effect candidate.
    if(m_activeTarget&&!GetTargetsSame(m_activeTarget,target))return false;
    auto input = m_bridge->GetSource().data ? std::optional<CropInputSnapshot>{m_bridge->GetSource()} : GetCropInput(target);
    if (targetViews.empty() || !input || !input->binding || input->binding->name!=target.inputBinding) {
        return false;
    }

    CropViewRequest request;
    request.interactor = referenceView->interactor;
    request.renderer = referenceView->renderer;
    request.internalLease = m_leasePort
        ? m_leasePort->GetLease(referenceView->view.id)
        : std::weak_ptr<const HostInternal::FeatureViewLease>{};
    request.requiresInternalLease = m_leasePort != nullptr;
    request.referenceService = referencePort;
    std::vector<std::string> activeViewIds;
    activeViewIds.reserve(targetViews.size() + 1);
    for (const auto& view : targetViews) {
        const auto port = m_views->GetFeaturePort(view.id);
        if (port) {
            request.targetServices.push_back(port);
            const auto inputView=m_views->GetInputView({view.id});
            request.geometryTargets.push_back({view.role,port,m_views->GetOverlayPort(view.id),view.id,
                m_leasePort&&inputView ? m_leasePort->GetLease(view.id)
                    : std::weak_ptr<const HostInternal::FeatureViewLease>{},
                m_leasePort != nullptr});
            if (!view.id.empty()
                && std::find(
                    activeViewIds.begin(),
                    activeViewIds.end(),
                    view.id) == activeViewIds.end()) {
                activeViewIds.push_back(view.id);
            }
        }
    }
    if (request.targetServices.empty()) {
        return false;
    }
    if (std::find(
            activeViewIds.begin(),
            activeViewIds.end(),
            referenceView->view.id)
            == activeViewIds.end()) {
        activeViewIds.push_back(referenceView->view.id);
    }
    const auto referenceStamp=referencePort->GetRenderInputStamp();
    const bool needsRoot=!referenceStamp||referenceStamp->dataRevision!=input->data->self
        ||std::any_of(request.targetServices.begin(),request.targetServices.end(),[&](const auto& service) {
        const auto stamp=service->GetRenderInputStamp();return !stamp||stamp->dataRevision!=input->data->self;
    });
    // Widget admission never performs a data transition. Create/Activate or an
    // explicit node preview prepares Root and all required views beforehand.
    if(needsRoot)return false;
    const auto previousActive=m_bridge->GetCropActive()?m_activeViewIds:std::vector<std::string>{};
    if(!SetActiveViews(activeViewIds))return false;
    const bool hadDocument=m_bridge->GetCropHistory().documentId!=0;
    const bool isStarted = m_bridge->StartView(
        request, std::move(*input));
    if (isStarted) {
        m_activeTarget = target;
        m_activeViewIds = std::move(activeViewIds);
        if(m_host){m_bridge->SetInputBindings(m_host->GetInputBindings(referenceView->view.id));(void)m_host->SetInputOwner(kFeatureId,true,m_activeViewIds);}
    } else {
        (void)SetActiveViews(previousActive);
        if(!hadDocument){(void)m_bridge->ClearBindings();(void)m_bridge->ClearDocument();}
    }
    return isStarted;
}

bool CropInternal::HostFeatureImpl::Document::SetMeshInput(vtkPolyData* mesh)
{
    if (!m_data || !mesh || m_isPublishing || m_sourceTransition) return false;
    auto payload = DataInternal::VtkPreparedDataView::BuildMeshPayload(mesh);
    if (!payload || payload->GetPointValues().empty()) return false;

    const auto graph = m_data->GetDataGraph();
    DataBinding inputBinding;
    inputBinding.name = std::string(cropInputBinding);
    if (const auto current = m_data->GetDataBinding(
            graph, cropInputBinding)) {
        inputBinding = *current;
    }
    const auto entity = m_data->CreateDataEntityId();
    const DataRevisionRef inputRef{ entity, 1 };
    DataTransaction transaction;
    transaction.outputs.push_back(DataRevisionDraft{
        entity, 0, DataTypes::surfaceMesh, {}, std::move(payload),
        DataProvenance{
            std::string(kFeatureId), "register-mesh-input", "1", "{}" } });
    transaction.bindings.push_back(DataBindingUpdate{
        std::string(cropInputBinding),
        inputBinding.revision,
        true,
        inputBinding.target,
        inputRef });
    const PublishGuard guard(m_isPublishing);
    const auto commit = m_data->SetDataCommit(std::move(transaction));
    if (commit.status != DataCommitStatus::Succeeded) return false;

    return true;
}

bool CropInternal::HostFeatureImpl::Document::ClearMeshInput()
{
    if (!m_data || m_isPublishing || m_sourceTransition) return false;
    const auto graph = m_data->GetDataGraph();
    const auto inputBinding = m_data->GetDataBinding(
        graph, cropInputBinding);
    DataTransaction transaction;
    if (inputBinding && inputBinding->target) {
        transaction.bindings.push_back(DataBindingUpdate{
            std::string(cropInputBinding),
            inputBinding->revision,
            true,
            inputBinding->target,
            {} });
    }
    if (!transaction.bindings.empty()) {
        const PublishGuard guard(m_isPublishing);
        if (m_data->SetDataCommit(std::move(transaction)).status
            != DataCommitStatus::Succeeded) {
            return false;
        }
    }
    return true;
}

std::optional<CropBuildResult> CropInternal::HostFeatureImpl::Document::SetBuildResult(
    const CropInputSnapshot& source,
    const DataBinding& resultBinding,
    CropMaterializationCandidate candidate,
    const std::shared_ptr<CompleteState>& completeState,
    const std::shared_ptr<CompleteItem>& completeItem)
{
    CropBuildResult result;
    if (m_buildRecord) {
        result.documentId=m_bridge->GetCropHistory().documentId;
        result.nodeId=m_buildRecord->nodeId;result.resultId=m_buildRecord->resultId;result.scopeId=m_buildRecord->scopeId;
    }
    result.requestId=candidate.requestId;
    result.failureReason = candidate.failureReason;
    result.failureOperationIndex = candidate.failureOperationIndex;
    result.meshErrorBound=candidate.meshErrorBound;
    result.meshAreaErrorBound=candidate.meshAreaErrorBound;
    result.meshTriangleCount=candidate.meshTriangleCount;
    result.nodeCount = candidate.nodeCount;
    result.sourceRevision = candidate.sourceRevision;
    result.message = std::move(candidate.message);
    if (!candidate.isSucceeded) return result;
    if (!m_buildRecord || !m_data || m_isPublishing
        || !source.data
        || candidate.sourceRevision != source.data->self
        || candidate.documentId!=result.documentId || candidate.nodeId!=result.nodeId
        || (completeItem->request && candidate.requestId!=completeItem->request->requestId)
        || candidate.operations.size() != candidate.nodeCount
        || !source.binding) {
        if (result.failureReason == CropFailure::None) {
            result.failureReason = CropFailure::BadInput;
        }
        result.message = "Crop result candidate is invalid.";
        return result;
    }

    auto recipe = std::move(candidate.recipePayload);
    auto output = std::move(candidate.outputPayload);
    const auto outputType = output ? output->GetDataType() : DataTypeId{};
    if (!recipe || !output || !candidate.preparedView || !GetDataTypeIdValid(outputType)) {
        result.failureReason = CropFailure::BadInput;
        result.message = "Crop formal payload construction failed.";
        return result;
    }

    const auto recipeEntity = m_data->CreateDataEntityId();
    const auto outputEntity = m_data->CreateDataEntityId();
    const DataRevisionRef recipeRef{recipeEntity,1};
    const DataRevisionRef outputRef{ outputEntity, 1 };
    auto* preparedPort = m_data
        ? FeatureInternal::GetPreparedDataViewPort(*m_data) : nullptr;
    auto prepared = preparedPort
        ? preparedPort->SetPreparedDataView(outputRef, std::move(candidate.preparedView))
        : nullptr;
    if (!prepared) {
        result.failureReason = CropFailure::BadInput;
        result.message = "Crop prepared view registration failed.";
        return result;
    }
    DataTransaction transaction;
    if(completeItem->primaryBinding) {
        const auto& binding=*completeItem->primaryBinding;
        DataExpectation expected;expected.kind=DataExpectationKind::Binding;
        expected.binding=binding.name;expected.expectedBindingRevision=binding.revision;
        expected.isTargetChecked=true;expected.expectedTarget=binding.target;
        transaction.expectations.push_back(std::move(expected));
    }
    std::vector<DataInputRef> recipeInputs{{"source-data",recipe->GetDefinition().source}};
    std::vector<DataRevisionRef> masks;
    for(const auto& node:recipe->GetDefinition().nodes)if(node.kind==RoiNodeKind::Primitive&&node.primitive.mask)
        masks.push_back(*node.primitive.mask);
    std::sort(masks.begin(),masks.end());masks.erase(std::unique(masks.begin(),masks.end()),masks.end());
    for(const auto& mask:masks)recipeInputs.push_back({"mask-"+std::to_string(recipeInputs.size()-1),mask});
    if(candidate.inputRoi) recipeInputs.push_back({"copy-source",*candidate.inputRoi});
    transaction.outputs = {
        DataRevisionDraft{
            recipeEntity, 0, DataTypes::roiGeometry,
            std::move(recipeInputs),
            std::move(recipe),
            DataProvenance{
                std::string(kFeatureId), "capture-recipe", "2", "{}" } },
        DataRevisionDraft{
            outputEntity, 0, outputType,
            { DataInputRef{ "source-data", source.data->self },
              DataInputRef{ "crop-recipe", recipeRef } },
            std::move(output),
            DataProvenance{
                std::string(kFeatureId), "materialize-crop", "1", std::move(candidate.buildParameters) } }
    };
    transaction.bindings.push_back(DataBindingUpdate{
        std::string(cropResultBinding),
        resultBinding.revision,
        true,
        resultBinding.target,
        outputRef });

    if (candidate.inputRoi) transaction.outputs.back().inputs.push_back({"crop-roi",*candidate.inputRoi});
    for (auto& outputDraft:transaction.outputs) outputDraft.lifetimeScope=m_buildRecord->scopeId;
    auto records=m_bridge->GetHistory(0,1).results;
    const auto parentOutput = m_bridge->GetParentOutput(m_buildRecord->nodeId);
    if (parentOutput) transaction.outputs.back().inputs.push_back({"crop-parent-output",*parentOutput});
    bool hasBuilding=false;
    for (auto& record:records) {
        if (record.resultId==m_buildRecord->resultId && record.status==CropResultStatus::Building) {
            hasBuilding=true;record.status=CropResultStatus::Published;
            record.recipeRevision=recipeRef;record.outputRevision=outputRef;
            record.meshErrorBound=candidate.meshErrorBound;record.meshAreaErrorBound=candidate.meshAreaErrorBound;record.meshTriangleCount=candidate.meshTriangleCount;
        } else if (record.status==CropResultStatus::Published && completeItem->primaryBinding
            && completeItem->primaryBinding->target==std::optional<DataRevisionRef>{record.outputRevision}
            && record.nodeId == m_buildRecord->nodeId
            && record.inputRoi == m_buildRecord->inputRoi
            && record.outputRevision != source.data->self && record.outputRevision != parentOutput) {
            // Only rebuilding the adopted result can replace it. A published input
            // or parent is part of the new result's lineage and stays published.
            transaction.retireScopes.push_back({record.scopeId,DataLifetimeStatus::Published,
                {record.recipeRevision,record.outputRevision},true});
            record.status=CropResultStatus::Releasing;
        }
    }
    if (!hasBuilding || !m_bridge->GetResultsValid(records)) {
        result.failureReason=CropFailure::ResourceLimit;return result;
    }
    auto publication = std::make_shared<BuildPublication>();
    publication->records = std::move(records);
    publication->prepared = std::move(prepared);
    result.message = "Crop recipe and derived output committed.";
    result.isSucceeded = true; result.failureReason = CropFailure::None;
    result.recipeRevision = recipeRef; result.outputRevision = outputRef;
    publication->result = std::move(result);
    publication->state = m_dataState;
    publication->state.documentStatus = CropDocumentStatus::Ready;
    publication->state.sourceRevision = source.data->self;
    publication->state.recipeRevision = recipeRef;
    publication->state.outputRevision = outputRef;
    publication->state.failureReason = CropFailure::None;
    publication->state.blockers.clear();
    publication->operation = m_operation;
    publication->operation.status = HostInternal::FeatureRunStatus::Succeeded;
    publication->operation.stateRevision = 4;
    publication->operation.progress = 1.0;
    publication->operation.outputs = {recipeRef, outputRef};
    publication->resultOperation = publication->operation;
    publication->completeState = completeState; publication->completeItem = completeItem;
    const auto failed = [&](CropFailure failure) -> std::optional<CropBuildResult> {
        auto value = std::move(publication->result);
        value.isSucceeded = false; value.failureReason = failure;
        value.recipeRevision = {}; value.outputRevision = {};
        value.message = "Crop publication could not prepare all Root views.";
        return value;
    };
    if(m_publicationSink){m_publicationSink(std::move(transaction),publication);return std::nullopt;}
    if (!transaction.retireScopes.empty()) {
        // Source input, outputs and retirement share one coordinator transaction.
        // No observable Root binding change may precede the retirement checks.
        if ((!source.image&&!source.mesh) || m_sourceTransition) return failed(CropFailure::PreviewNotReady);
        const auto graph = m_data->GetDataGraph();
        const auto binding = completeItem->primaryBinding.value_or(DataBinding{std::string(primaryVolumeBinding)});
        const auto id = GetNextSceneRequestId();
        if (!id || binding.revision == std::numeric_limits<DataBindingRevision>::max())
            return failed(CropFailure::ResourceLimit);
        const auto history = m_bridge->GetCropHistory();
        if (history.stateRevision >= std::numeric_limits<std::uint64_t>::max()-1)
            return failed(CropFailure::ResourceLimit);
        auto token = m_bridge->BuildSourceCommit(history.appliedHead, false);
        if (!token) return failed(CropFailure::PreviewNotReady);
        auto participant = std::make_shared<SourceTransition>(m_bridge.get(), std::move(*token), id);
        participant->publication = publication;
        participant->onCommit = [this, publication](const DataCommitResult& committed) noexcept {
            SetBuildPublished(*publication, committed);
        };
        transaction.bindings.push_back({std::string(primaryVolumeBinding), binding.revision,
            true, binding.target, source.data->self});
        auto view=BuildRootRenderInput(source,graph,
            DataBinding{std::string(primaryVolumeBinding),source.data->self,binding.revision+1});
        HostInternal::FeatureDataTransitionRequest request;
        request.requestId = id; request.commit = participant;
        request.transaction = std::move(transaction); request.renderInput = std::move(view);
        m_sourceTransition = participant;
        const PublishGuard guard(m_isPublishing);
        const auto started = StartHostDataTransition(m_host.get(), std::move(request));
        if (started.status != HostInternal::FeatureRunStatus::Preparing && started.status != HostInternal::FeatureRunStatus::Running) {
            m_bridge->SetSourceCommitFailed(std::move(participant->prepared), CropFailure::PreviewNotReady);
            m_sourceTransition.reset();
            auto value = failed(started.commitFailure == DataCommitFailure::None
                ? CropFailure::PreviewNotReady : GetCropFailure(started.commitFailure));
            value->blockers = started.blockers;
            return value;
        }
        // 缓存命中的源视图没有 worker 完成事件，安排下一次 owner 更新推进发布。
        (void)m_host->SendWorkAvailable();
        return std::nullopt;
    }
    const PublishGuard publishGuard(m_isPublishing);
    auto batch = m_data->StartDataChanges();
    if (!batch) return failed(CropFailure::Busy);
    const auto commit = m_data->SetDataCommit(std::move(transaction));
    if (commit.status != DataCommitStatus::Succeeded) {
        auto value = failed(GetCropFailure(commit.failureReason));
        value->blockers = commit.blockers; value->message = commit.message;
        return value;
    }
    SetBuildPublished(*publication, commit);
    return std::nullopt;
}

void CropInternal::HostFeatureImpl::Document::SetBuildPublished(BuildPublication& publication, const DataCommitResult& commit) noexcept
{
    // Compile-time evidence for the no-allocation state/completion handoff after graph swap.
    static_assert(std::is_nothrow_move_assignable_v<CropHostState>);
    static_assert(std::is_nothrow_move_assignable_v<HostInternal::FeatureOperationState>);
    static_assert(std::is_nothrow_move_constructible_v<CropBuildResult>);
    static_assert(std::is_nothrow_move_assignable_v<std::optional<CropBuildResult>>);
    static_assert(std::is_nothrow_move_assignable_v<std::vector<std::string>>);
    m_bridge->SetResults(std::move(publication.records));
    m_resultPrepared = std::move(publication.prepared);
    publication.result.commitId = commit.commitId;
    publication.result.stateRevision=m_bridge->GetCropHistory().stateRevision;
    publication.state.commitId = commit.commitId;
    m_dataState = std::move(publication.state);
    m_operation = std::move(publication.operation);
    m_resultOperation = std::move(publication.resultOperation);
    m_buildRecord.reset(); m_isBuildPending = false;
    // Owner admission and the publication guard keep this accepted item registered.
    if (!SetCompleteResult(publication.completeState, publication.completeItem,
            std::move(publication.result), {}, {})) std::terminate();
}

void CropInternal::HostFeatureImpl::Document::SetBuildFailed(const std::shared_ptr<CompleteState>& state,
    const std::shared_ptr<CompleteItem>& item, CropBuildResult result)
{
    result.isSucceeded = false; result.commitId = 0;
    result.recipeRevision = {}; result.outputRevision = {};
    ClearBuildingResult();
    result.stateRevision=m_bridge->GetCropHistory().stateRevision;
    if (!m_pendingDocumentRequest) m_dataState.documentStatus = CropDocumentStatus::Ready;
    m_dataState.failureReason = result.failureReason; m_dataState.blockers = result.blockers;
    m_isBuildPending = false;
    m_operation.status = result.failureReason == CropFailure::Cancelled ? HostInternal::FeatureRunStatus::Cancelled : HostInternal::FeatureRunStatus::Failed;
    m_operation.stateRevision = 4; m_operation.progress = 0.0;
    (void)SetCompleteResult(state, item, std::move(result), {}, {});
}

bool CropInternal::HostFeatureImpl::Document::ClearResultBinding()
{
    if (!m_data) return false;
    const auto graph = m_data->GetDataGraph();
    const auto binding = m_data->GetDataBinding(graph, cropResultBinding);
    if (!binding || !binding->target) return true;
    if (!GetDataRevisionRefValid(m_dataState.outputRevision)
        || *binding->target != m_dataState.outputRevision) {
        return true;
    }
    DataTransaction transaction;
    transaction.bindings.push_back(DataBindingUpdate{
        std::string(cropResultBinding),
        binding->revision,
        true,
        binding->target,
        {} });
    return m_data->SetDataCommit(std::move(transaction)).status
        == DataCommitStatus::Succeeded;
}

bool CropInternal::HostFeatureImpl::Document::RemoveComplete(
    const std::shared_ptr<CompleteState>& state,
    const std::shared_ptr<CompleteItem>& item)
{
    if (!state || !item) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(state->mutex);
    const auto current = std::find(
        state->items.begin(), state->items.end(), item);
    if (current == state->items.end()) {
        return false;
    }
    state->items.erase(current);
    return true;
}

bool CropInternal::HostFeatureImpl::Document::SetCompleteResult(
    const std::shared_ptr<CompleteState>& state,
    const std::shared_ptr<CompleteItem>& item,
    CropBuildResult result,
    std::optional<RenderInputStamp> waitInput,
    std::vector<std::string> waitViewIds)
{
    if (!state || !item) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->isActive
        || std::find(
            state->items.begin(),
            state->items.end(),
            item) == state->items.end()) {
        return false;
    }
    if(item->request) {
        result.documentId=item->request->documentId;result.nodeId=item->request->nodeId;
        result.requestId=item->request->requestId;result.resultId=item->resultId;
    }
    item->result = std::move(result);
    item->waitInput = waitInput;
    item->waitViewIds = waitInput
        ? std::move(waitViewIds) : std::vector<std::string>{};
    return true;
}

bool CropInternal::HostFeatureImpl::Document::SendComplete(
    const std::shared_ptr<CompleteState>& state,
    const std::shared_ptr<CompleteItem>& item)
{
    if (!state || !item) {
        return false;
    }

    CropBuildCallback onComplete;
    CropBuildResult result;
    {
        const std::lock_guard<std::mutex> lock(state->mutex);
        const auto current = std::find(
            state->items.begin(), state->items.end(), item);
        if (!state->isActive
            || current == state->items.end()
            || !item->onComplete
            || !item->result) {
            return false;
        }
        result = item->request ? item->result.value() : std::move(item->result.value());
        onComplete = std::move(item->onComplete);
        item->isDelivered=true;
        state->items.erase(current);
    }
    try { onComplete(std::move(result)); }
    catch (...) {}
    return true;
}

void CropInternal::HostFeatureImpl::Document::CancelCompletes()
{
    if (!m_completeState) return;
    const auto state = m_completeState;
    std::vector<std::shared_ptr<CompleteItem>> toQueue;
    {
        const std::lock_guard<std::mutex> lock(state->mutex);
        for (const auto& item : state->items) {
            if (!item || !item->onComplete) continue;
            if (!item->result) {
                CropBuildResult result;result.failureReason=CropFailure::Cancelled;
                result.message="Crop request was cancelled while detaching.";
                if(item->request) {
                    result.requestId=item->request->requestId;result.documentId=item->request->documentId;
                    result.nodeId=item->request->nodeId;result.resultId=item->resultId;
                }
                item->result=std::move(result);
            }
            item->waitInput.reset();
            item->waitViewIds.clear();
            if (!item->isQueued) {
                item->isQueued = true;
                toQueue.push_back(item);
            }
        }
    }
    for (const auto& item : toQueue) {
        const auto send = [state, item]() {
            (void)Document::SendComplete(state, item);
        };
        if (!m_host || !m_host->SendOwnerComplete(send)) send();
    }
}

std::optional<RenderInputStamp>
CropInternal::HostFeatureImpl::Document::GetActiveInputStamp() const
{
    if (!m_views || m_activeViewIds.empty()) return std::nullopt;
    std::optional<RenderInputStamp> common;
    for (const auto& viewId : m_activeViewIds) {
        const auto port = m_views->GetFeaturePort(viewId);
        const auto stamp = port
            ? port->GetRenderInputStamp()
            : std::optional<RenderInputStamp>{};
        if (!stamp || !GetDataRevisionRefValid(stamp->dataRevision)
            || (common && *common != *stamp)) {
            return std::nullopt;
        }
        common = *stamp;
    }
    return common;
}

bool CropInternal::HostFeatureImpl::Document::SendSceneDelta(
    const FeatureScenePriority priority,
    std::optional<RenderInputStamp> inputStamp)
{
    if (!inputStamp) inputStamp = GetActiveInputStamp();
    if (!m_host || !inputStamp || m_activeViewIds.empty()) {
        return false;
    }
    FeatureSceneDelta delta;
    delta.viewIds = m_activeViewIds;
    delta.inputStamp = *inputStamp;
    delta.requestId = GetNextSceneRequestId();
    delta.priority = priority;
    delta.scope = FeatureSceneScope::RequiredAllViews;
    delta.hasDisplayUpdate = true;
    // shader 预览使用已采用主体；只有正式派生体真正成为主体时才报告结果展示。
    delta.inputs = { { "source-volume", inputStamp->dataRevision } };
    if (inputStamp->dataRevision == m_dataState.outputRevision
        && m_resultOperation.operation.requestId != 0) {
        delta.inputs = m_resultOperation.inputs;
        delta.inputs.push_back({ "crop-recipe", m_dataState.recipeRevision });
        delta.inputs.push_back({ "derived-image", m_dataState.outputRevision });
        for (const auto& viewId : m_activeViewIds)
            delta.displays.push_back({ viewId, std::string(kFeatureId), "crop-result",
                m_dataState.outputRevision, m_resultOperation.operation });
    }
    return m_host->SendSceneDelta(std::move(delta));
}

std::uint64_t CropInternal::HostFeatureImpl::Document::GetNextSceneRequestId() noexcept
{
    return CropHistory::CreateNodeId();
}

bool CropInternal::HostFeatureImpl::Document::SendReadyCompletes()
{
    if (!m_completeState
        || !m_host
        || !m_views) {
        return false;
    }

    std::vector<std::shared_ptr<CompleteItem>> readyItems;
    {
        const std::lock_guard<std::mutex> lock(
            m_completeState->mutex);
        if (!m_completeState->isActive) {
            return false;
        }
        for (const auto& item : m_completeState->items) {
            if (!item
                || !item->result
                || item->isQueued) {
                continue;
            }
            bool isReady = !item->waitInput.has_value();
            if (item->waitInput) {
                isReady = !item->waitViewIds.empty()
                    && std::all_of(
                        item->waitViewIds.begin(),
                        item->waitViewIds.end(),
                        [this, &item](const auto& viewId) {
                            const auto port =
                                m_views->GetFeaturePort(viewId);
                            if (!port) {
                                return false;
                            }
                            const auto stamp =
                                port->GetRenderInputStamp();
                            return stamp
                                && *stamp == *item->waitInput;
                        });
            }
            if (isReady) {
                item->isQueued = true;
                readyItems.push_back(item);
            }
        }
    }

    const auto state = m_completeState;
    bool isSent = false;
    for (const auto& item : readyItems) {
        if(m_host->SendOwnerComplete([state,item] { (void)Document::SendComplete(state,item); }))isSent=true;
        else (void)SendComplete(state,item);
    }
    return isSent;
}

bool CropInternal::HostFeatureImpl::Document::BuildCropResult(
    const CropHostTarget& target,
    CropBuildCallback onComplete,CropNodeId nodeId,CropBuildOptions options,std::shared_ptr<CompleteItem> completeItem,std::optional<DataRevisionRef> inputRoi)
{
    if (!onComplete
        || !m_bridge
        || !m_completeState
        || !m_host
        || !m_data || m_buildRecord || m_pendingDocumentRequest
        || m_dataState.documentStatus==CropDocumentStatus::Closing || m_dataState.documentStatus==CropDocumentStatus::Closed) {
        return false;
    }
    const auto history=m_bridge->GetHistory(0,1);
    if(!nodeId)nodeId=history.appliedHead;
    if (!history.documentId || (!inputRoi && nodeId==history.rootNodeId)
        || (inputRoi && nodeId!=history.rootNodeId) || !m_bridge->GetNode(nodeId)) return false;
    CropResultRecord building;building.options=options;building.inputRoi=inputRoi;
    building.resultId=CropHistory::CreateNodeId();building.nodeId=nodeId;
    building.scopeId=m_data->CreateDataEntityId();building.sourceRevision=history.sourceRevision;
    building.publicationGeneration=building.resultId;
    auto buildingRecords=history.results;buildingRecords.push_back(building);
    if (!building.resultId || !GetDataEntityIdValid(building.scopeId) || !m_bridge->GetResultsValid(buildingRecords)) return false;
    auto source = std::optional<CropInputSnapshot>{m_bridge->GetSource()};
    if (!source->binding || !source->data || source->binding->name!=target.inputBinding) {
        return false;
    }
    RoiReadSnapshot roi;
    if (inputRoi) {
        const auto result=m_data->GetRoi(m_data->GetDataGraph(),*inputRoi,source->data->self);
        if (result.error!=RoiError::None || !result.roi) return false;
        roi=result.roi;
    }
    DataBinding resultBinding;
    resultBinding.name = std::string(cropResultBinding);
    if (const auto current = m_data->GetDataBinding(
            m_data->GetDataGraph(), cropResultBinding)) {
        resultBinding = *current;
    }
    const auto state = m_completeState;
    const auto item = completeItem?std::move(completeItem):std::make_shared<CompleteItem>();
    item->resultId=building.resultId;
    item->primaryBinding=m_data->GetDataBinding(m_data->GetDataGraph(),primaryVolumeBinding)
        .value_or(DataBinding{std::string(primaryVolumeBinding)});
    item->onComplete = std::move(onComplete);
    {
        const std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->isActive) {
            return false;
        }
        state->items.push_back(item);
    }

    const std::weak_ptr<CompleteState> weakState = state;
    const std::weak_ptr<CompleteItem> weakItem = item;
    const auto previousOperation = m_operation;
    const bool wasBuildPending = m_isBuildPending;
    m_operation = {};
    m_operation.operation = { std::string(kFeatureId), m_host->GetAttachmentId(), GetNextSceneRequestId() };
    m_operation.stateRevision = 1;
    m_operation.status = HostInternal::FeatureRunStatus::Preparing;
    m_operation.inputs = { { source->image ? "source-volume" : "source-mesh", source->data->self } };
    if (roi) m_operation.inputs.push_back({"crop-roi",roi->GetRevision()});
    m_isBuildPending = true;
    m_buildRecord=building;
    auto onResult =
        [this, source = *source, resultBinding, resultId=building.resultId,
            weakState, weakItem](
            CropMaterializationCandidate candidate) mutable {
            const auto state = weakState.lock();
            const auto item = weakItem.lock();
            if (!m_isAttached || !m_buildRecord || m_buildRecord->resultId!=resultId) return;
            auto batch=m_data->StartDataChanges();
            if (!state || !item || !state->isActive) {
                // Detach already scheduled the accepted request's cancellation terminal.
                ClearBuildingResult();m_isBuildPending=false;return;
            }
            if (batch) {
                if (auto result = SetBuildResult(source,resultBinding,std::move(candidate),state,item))
                    SetBuildFailed(state,item,std::move(*result));
            } else {
                CropBuildResult result;
                result.documentId=m_bridge->GetCropHistory().documentId;
                result.nodeId=m_buildRecord->nodeId;result.resultId=m_buildRecord->resultId;
                result.scopeId=m_buildRecord->scopeId;result.sourceRevision=source.data->self;
                result.nodeCount=candidate.nodeCount;result.failureReason=CropFailure::Busy;
                result.message="Crop publication notification batch is unavailable.";
                SetBuildFailed(state,item,std::move(result));
            }
        };
    const bool isAccepted = m_bridge->BuildCropResult(building.nodeId,options,item->request?item->request->requestId:0,std::move(onResult),std::move(roi));
    if (isAccepted) {
        m_bridge->SetResults(std::move(buildingRecords));
        m_dataState.documentStatus=CropDocumentStatus::Building;
        m_dataState.failureReason=CropFailure::None;m_dataState.blockers.clear();
    }
    if (!isAccepted) {
        // Bridge 可以在同步校验失败时先回传内部结果；入口返回 false 时必须丢弃，
        // 保证未接纳请求的外部 callback 永远不会在后续 tick 泄漏。
        (void)RemoveComplete(state, item);
        m_operation = previousOperation;
        m_isBuildPending = wasBuildPending;
        m_buildRecord.reset();
    }
    return isAccepted;
}

bool CropInternal::HostFeatureImpl::Document::SaveRoi(
    const CropDocumentRequest& request,CropDocumentCallback onComplete)
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || !m_data || m_isPublishing
        || m_isBuildPending || m_pendingDocumentRequest
        || m_dataState.documentStatus==CropDocumentStatus::Closing
        || m_dataState.documentStatus==CropDocumentStatus::Closed) return false;
    const auto history=m_bridge->GetCropHistory();
    if (!request.roiMetadata || !request.target || !request.requestId
        || request.documentId!=history.documentId || request.target->inputBinding.empty()
        || request.sourceRevision || request.archive
        || !GetRestoreOptionsDefault(request)) return false;
    const auto source=m_bridge->GetSource();
    const auto operations=m_bridge->GetCropOperations();
    if (!source.data || !source.binding || !operations
        || source.binding->name!=request.target->inputBinding) return false;
    const auto binding=m_data->GetDataBinding(m_data->GetDataGraph(),request.target->inputBinding);
    if(!binding || binding->target!=source.data->self)return false;
    const auto payload=CropRouter::CreateRecipePayload(*operations,source.data->self);
    if (!payload) return false;
    if(const auto failure=GetRequestFailure(request.documentId,request.requestId,RequestKind::Document);failure!=CropFailure::None)
        return false;
    if(const auto failure=ReserveRequest(request.documentId,request.requestId,RequestKind::Document);failure!=CropFailure::None)
        return false;
    RequestReservation reservation{this,request.requestId};
    DocumentCommand command;command.request=request;command.onComplete=std::move(onComplete);
    command.outcome.documentId=request.documentId;command.outcome.requestId=request.requestId;
    command.outcome.rootNodeId=m_bridge->GetHistory(0,1).rootNodeId;
    command.outcome.stateRevision=history.stateRevision;
    auto inserted=m_documentCommands.emplace(request.requestId,std::move(command));
    RoiRequest write; write.definition=payload->GetDefinition(); write.metadata=*request.roiMetadata;
    write.expectedCatalogRevision=request.expectedCatalogRevision;write.expectedSourceBinding=binding;
    RoiResult saved;
    { const PublishGuard guard(m_isPublishing); saved=m_data->SetRoi(write); }
    auto& entry=inserted.first->second;
    entry.outcome.documentStatus=m_dataState.documentStatus;
    entry.outcome.status=saved.error==RoiError::None?CropEditStatus::Succeeded:CropEditStatus::Failed;
    entry.outcome.failureReason=saved.error==RoiError::None?CropFailure::None
        :saved.error==RoiError::RevisionConflict?CropFailure::VersionMismatch:CropFailure::BadInput;
    entry.outcome.sourceRevision=source.data->self;
    entry.outcome.nodeCount=operations->size();
    entry.outcome.commitId=saved.commitId;
    entry.outcome.message=saved.message;
    if (saved.roi) entry.outcome.roiRevision=entry.outcome.recipeRevision=saved.roi->revision;
    reservation.committed=true;
    // 公共 ROI 独立保存，发布门结束后再同步通知调用方；回调可重入目录查询。
    if(entry.onComplete) {
        auto callback=std::move(entry.onComplete);entry.onComplete={};entry.isDelivered=true;
        try { callback(entry.outcome); } catch (...) {}
    } else entry.isDelivered=true;
    return true;
}

bool CropInternal::HostFeatureImpl::Document::StartWidget(
    const CropHostTarget& target,std::optional<CropShape> shape,
    std::optional<CropRemovalMode> removalMode)
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || !m_views || m_isPublishing
        || m_pendingDocumentRequest
        || m_dataState.documentStatus==CropDocumentStatus::Closing
        || m_dataState.documentStatus==CropDocumentStatus::Closed) return false;
    // 形状与移除模式不能在同一请求里并存；非法模式在启动 Widget 前拒绝。
    if (shape && removalMode) return false;
    if (removalMode
        && *removalMode != CropRemovalMode::None
        && *removalMode != CropRemovalMode::KeepInside
        && *removalMode != CropRemovalMode::RemoveInside) return false;
    if (target.inputBinding.empty()
        || (target.referenceView.viewId.empty()
            && !target.referenceView.isViewRoleUsed)
        || !GetTargetsValid(target.targetViews)
        || !m_views->GetInputView(target.referenceView)) return false;
    if (!StartCrop(target)) return false;
    if (removalMode) return m_bridge->SetCropMode(*removalMode);
    if (shape) {
        switch (*shape) {
        case CropShape::Box: return m_bridge->SwitchCropBox();
        case CropShape::Plane: return m_bridge->SwitchCropPlane();
        case CropShape::Cylinder: return m_bridge->SwitchCropCylinder();
        case CropShape::Sphere: return m_bridge->SwitchCropSphere();
        }
        return false;
    }
    return true;
}

bool CropInternal::HostFeatureImpl::Document::ExitWidget()
{
    return GetOwnerReady() && m_isAttached && ExitCropMode();
}

bool CropInternal::HostFeatureImpl::Document::SelectPreviousNode()
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || m_isPublishing
        || m_pendingDocumentRequest
        || m_dataState.documentStatus==CropDocumentStatus::Closing
        || m_dataState.documentStatus==CropDocumentStatus::Closed) return false;
    const auto history=m_bridge->GetHistory(0,1);
    const auto current=m_bridge->GetNode(history.requestedHead);
    if (current && current->parentNodeId==history.rootNodeId) {
        CropDocumentRequest returning;returning.documentId=history.documentId;
        returning.requestId=CropHistory::CreateNodeId();returning.expectedRevision=history.stateRevision;
        return SendRequest(returning,{}).isAccepted;
    }
    return m_bridge->GetCropBound() && m_bridge->PreviousCrop();
}

bool CropInternal::HostFeatureImpl::Document::SelectNextNode()
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || m_isPublishing
        || m_pendingDocumentRequest
        || m_dataState.documentStatus==CropDocumentStatus::Closing
        || m_dataState.documentStatus==CropDocumentStatus::Closed) return false;
    return m_bridge->GetCropBound() && m_bridge->NextCrop();
}

bool CropInternal::HostFeatureImpl::Document::ExitCropMode()
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || !m_bridge->ExitCrop()) return false;
    if (m_host && !m_activeViewIds.empty()) (void)m_host->SetInputOwner(kFeatureId, false, m_activeViewIds);
    // Leave any accepted data transaction intact. The owner tick restores
    // view quality after the transaction or shader work finishes.
    if (!m_isPublishing && !m_sourceTransition && !m_bridge->GetShaderTickNeeded()) {
        const PublishGuard guard(m_isPublishing);
        (void)SetActiveViews({});
    }
    return true;
}

CropHostState CropInternal::HostFeatureImpl::Document::GetState() const
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge) return {};
    CropHostState state = m_dataState;

    // owner thread 上连续读取 history、active 和发布屏障，形成同一时刻的只读快照。
    state.history = m_bridge->GetCropHistory();
    state.isActive = m_activeTarget.has_value()
        && m_bridge->GetCropActive();
    state.isPublishing = m_isPublishing;
    return state;
}

std::vector<CropViewPreviewInternal>
CropInternal::HostFeatureImpl::Document::GetViewPreviewsForTest() const
{
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || !m_views) return {};
    std::vector<CropViewPreviewInternal> result;
    for (const auto& viewId : m_activeViewIds) {
        const auto port = m_views->GetFeaturePort(viewId);
        if (auto view = m_bridge->GetViewStateInternal(port.get())) {
            view->viewId = viewId;
            result.push_back(std::move(*view));
        }
    }
    return result;
}

std::vector<CropViewPreviewInternal>
CropInternal::HostFeatureImpl::GetViewPreviewsForTest() const
{
    const auto document = GetDocument(0);
    return document ? document->GetViewPreviewsForTest()
                    : std::vector<CropViewPreviewInternal>{};
}

bool CropInternal::HostFeatureImpl::ForceAmbiguousViewForTest(const std::string& viewId)
{
    if (!GetOwnerReady() || !m_isAttached || viewId.empty() || !m_context.views) {
        return false;
    }
    std::vector<std::shared_ptr<Document>> candidates;
    for (const auto& document : m_documents) {
        if (document && document != m_current && document->m_activeTarget
            && document->m_bridge) {
            candidates.push_back(document);
        }
    }
    if (candidates.size() < 2) return false;
    const auto activate = [&](const std::shared_ptr<Document>& document) {
        const auto& target = *document->m_activeTarget;
        const auto reference = m_context.views->GetInputView(target.referenceView);
        if (!reference) return false;
        CropViewRequest view;
        view.interactor = reference->interactor;
        view.renderer = reference->renderer;
        view.internalLease = m_leasePort
            ? m_leasePort->GetLease(reference->view.id)
            : std::weak_ptr<const HostInternal::FeatureViewLease>{};
        view.requiresInternalLease = m_leasePort != nullptr;
        view.referenceService = m_context.views->GetFeaturePort(reference->view.id);
        // Candidate-only keeps the seam from attaching a second render effect to
        // the visible strategy; the match only needs an active crop binding.
        view.isCandidateOnly = true;
        std::vector<std::string> ids;
        for (const auto& item : m_context.views->GetViews(target.targetViews)) {
            const auto port = m_context.views->GetFeaturePort(item.id);
            if (!port) return false;
            view.targetServices.push_back(port);
            ids.push_back(item.id);
            const auto inputView = m_context.views->GetInputView({ item.id });
            view.geometryTargets.push_back({ item.role, port,
                m_context.views->GetOverlayPort(item.id), item.id,
                m_leasePort && inputView
                    ? m_leasePort->GetLease(item.id)
                    : std::weak_ptr<const HostInternal::FeatureViewLease>{},
                m_leasePort != nullptr });
        }
        if (!view.referenceService || view.targetServices.empty()) return false;
        if (std::find(ids.begin(), ids.end(), reference->view.id) == ids.end()) {
            ids.push_back(reference->view.id);
        }
        if (!document->m_bridge->StartView(view)) return false;
        document->m_activeViewIds = { viewId };
        return true;
    };
    if (!activate(candidates[0]) || !activate(candidates[1])) return false;
    // The current document must not short-circuit the non-current scan.
    if (m_current) m_current->m_activeViewIds.clear();
    return true;
}

std::vector<CropViewPreviewInternal> CropHostTestAccess::GetViewPreviews(
    const CropHostFeature& feature)
{
    const auto* impl = GetCropImpl(feature);
    return impl ? impl->GetViewPreviewsForTest() : std::vector<CropViewPreviewInternal>{};
}

bool CropHostTestAccess::ForceAmbiguousViewForTest(
    CropHostFeature& feature, const std::string& viewId)
{
    auto* impl = GetCropImpl(feature);
    return impl && impl->ForceAmbiguousViewForTest(viewId);
}

std::vector<HostInternal::FeatureOperationState> CropInternal::HostFeatureImpl::Document::GetOperationStates() const
{
    if (!GetOwnerReady() || !m_isAttached) return {};
    std::vector<HostInternal::FeatureOperationState> states;
    if (m_operation.operation.requestId != 0) {
        auto state = m_operation;
        if (m_isBuildPending && m_bridge) {
            const auto execution = m_bridge->GetExecutionState();
            if (execution.status != HostInternal::FeatureRunStatus::Idle) {
                state.status = execution.status;
                state.progress = execution.progress;
                state.stateRevision = execution.stateRevision;
            }
        }
        states.push_back(std::move(state));
    }
    if (m_resultOperation.operation.requestId != 0
        && m_resultOperation.operation.requestId != m_operation.operation.requestId)
        states.push_back(m_resultOperation);
    return states;
}

bool CropInternal::HostFeatureImpl::Document::StartSourcePreview(bool isDocument,bool isActivation)
{
    if (m_sourceTransition || (!isDocument && !isActivation && !m_bridge->GetSourceTransitionNeeded())) return false;
    const auto source=m_bridge->GetSource();
    if ((!source.image&&!source.mesh) || !source.data) return false;
    const auto graph=m_data->GetDataGraph();
    auto binding=m_data->GetDataBinding(graph,primaryVolumeBinding).value_or(DataBinding{std::string(primaryVolumeBinding)});
    const auto id=GetNextSceneRequestId();
    if (!id || binding.revision==std::numeric_limits<DataBindingRevision>::max()) return false;
    const auto history=m_bridge->GetHistory(0,1);
    // Data.Select 等业务可以在编辑文档未切换时采用其他输入。关闭后台文档不能
    // 再把 primary 恢复成它的 Root，否则可能重新占用正等待卸载的上游结果。
    const bool ownsPrimary=binding.target==std::optional<DataRevisionRef>{source.data->self}
        || std::any_of(history.results.begin(),history.results.end(),[&](const auto& record) {
            return record.status==CropResultStatus::Published
                && binding.target==std::optional<DataRevisionRef>{record.outputRevision};
        });
    const bool closesDocument=isDocument
        && m_documentCommands.at(m_pendingDocumentRequest).request.action==CropDocumentAction::CloseDocument;
    // Stop 已归还视图镜像时，重建 Root 视图事务会在下次 Stop 被取消。
    // 必须确认文档原绑定的每个目标端口仍有效且输入已清空；未知状态不算归还。
    const bool closesClearedViews=closesDocument && m_allowInputRestore
        && binding.target==std::optional<DataRevisionRef>{source.data->self}
        && m_views && !m_activeViewIds.empty()
        && std::all_of(m_activeViewIds.begin(),m_activeViewIds.end(),[this](const auto& viewId) {
            const auto port=m_views->GetFeaturePort(viewId);
            const auto stamp=port?port->GetRenderInputStamp():std::optional<RenderInputStamp>{};
            return stamp && !GetDataRevisionRefValid(stamp->dataRevision);
        });
    // 20da1573 的关闭失败解绑已清空裁切绑定与已激活视图；停机重试时已无
    // 可恢复的视图镜像，同样必须按离线收口，避免向已停用的数据阶段发起
    // 在线转场而在 Stop 中反复得到 PreviewNotReady。
    const bool closesDetachedDocument=closesDocument && m_allowInputRestore
        && binding.target==std::optional<DataRevisionRef>{source.data->self}
        && m_views && !m_bridge->GetCropBound() && m_activeViewIds.empty();
    // 仅 DiscardPreview（discardDraft=true 的排队编辑）按“脱离 primary”收口：页面
    // 切走时只提交桥内 predicate/指令，不把 Data.UseData 采纳的 primary 改回文档
    // source、不替换视口输入，也不触发后续文档级释放。Select 等普通预览仍保留
    // “恢复文档 Root”的既有契约。
    const auto queuedEdit=std::find_if(m_editCommands.begin(),m_editCommands.end(),
        [](const auto& item){return !item.second.delivered;});
    const bool discardPreviewPending=queuedEdit!=m_editCommands.end()&&queuedEdit->second.discardDraft;
    const bool previewDetachedFromPrimary=!isDocument&&!isActivation&&discardPreviewPending
        &&binding.target!=std::optional<DataRevisionRef>{source.data->self};
    const bool offline=previewDetachedFromPrimary
        ||(isDocument&&(!m_isEditingDocument||(closesDocument&&!ownsPrimary)||closesClearedViews
            ||closesDetachedDocument));
    // During Feature/Session shutdown an already closed consumer document may
    // leave this producer's result as the primary input. Restore its Root through
    // the real view transaction; a still-live consumer Root Reader blocks it.
    // 该恢复只属于文档级关闭：预览脱离 primary 时 D1 恰好是 Published，不能据此
    // 重新压入 D1 -> D0 的绑定事务。
    const bool restoreViews=isDocument&&offline&&m_allowInputRestore&&std::any_of(history.results.begin(),history.results.end(),
        [&](const auto& record){return record.status==CropResultStatus::Published&&binding.target==std::optional<DataRevisionRef>{record.outputRevision};});
    if (history.stateRevision >= std::numeric_limits<std::uint64_t>::max()-1) return false;
    auto prepared=m_bridge->BuildSourceCommit(isDocument?history.rootNodeId:history.appliedHead,!isDocument&&!isActivation);
    if (!prepared) return false;
    auto participant=std::make_shared<SourceTransition>(m_bridge.get(),std::move(*prepared),id);
    participant->isDocument=isDocument;
    HostInternal::FeatureDataTransitionRequest request;
    request.requestId=id;request.commit=participant;
    if(!offline||restoreViews)request.transaction.bindings.push_back({std::string(primaryVolumeBinding),binding.revision,true,binding.target,source.data->self});
    if (isDocument) {
        auto records=history.results;
        const auto resultBinding=m_data->GetDataBinding(graph,cropResultBinding);
        for (auto& record:records) {
            if (record.status==CropResultStatus::Building) return false;
            if (record.status!=CropResultStatus::Published) continue;
            request.transaction.retireScopes.push_back({record.scopeId,DataLifetimeStatus::Published,
                {record.recipeRevision,record.outputRevision},true});
            if (resultBinding && resultBinding->target==std::optional<DataRevisionRef>{record.outputRevision})
                request.transaction.bindings.push_back({std::string(cropResultBinding),resultBinding->revision,true,resultBinding->target,{}});
            record.status=CropResultStatus::Releasing;
        }
        if (!m_bridge->GetResultsValid(records)) return false;
        const bool closing=m_documentCommands.at(m_pendingDocumentRequest).request.action==CropDocumentAction::CloseDocument;
        participant->onCommit=[this,records=std::move(records),closing](const DataCommitResult&) mutable {
            m_bridge->SetResults(std::move(records));
            m_resultPrepared.reset();m_resultOperation={};
            m_dataState.commitId=0;m_dataState.recipeRevision={};m_dataState.outputRevision={};
            m_dataState.documentStatus=closing?CropDocumentStatus::Closing:CropDocumentStatus::Releasing;
            m_dataState.failureReason=CropFailure::None;m_dataState.blockers.clear();
            m_documentSourceCommitted=true;
        };
    }
    request.renderInput=BuildRootRenderInput(source,graph,
        DataBinding{std::string(primaryVolumeBinding),source.data->self,binding.revision+1});
    m_sourceTransition=participant;
    const PublishGuard guard(m_isPublishing);
    if(offline&&!restoreViews) {
        auto batch=m_data->StartDataChanges();
        if(!batch){m_bridge->SetSourceCommitFailed(std::move(participant->prepared),CropFailure::PreviewNotReady);m_sourceTransition.reset();return false;}
        if(request.transaction.bindings.empty()&&request.transaction.retireScopes.empty())participant->SetDataCommitted({});
        else {
            const auto committed=m_data->SetDataCommit(std::move(request.transaction));
            if(committed.status==DataCommitStatus::Succeeded)participant->SetDataCommitted(committed);
            else {m_bridge->SetSourceCommitFailed(std::move(participant->prepared),GetCropFailure(committed.failureReason));
                SetDocumentComplete(GetCropFailure(committed.failureReason),committed.blockers);}
        }
        m_sourceTransition.reset();return true;
    }
    const auto state=StartHostDataTransition(m_host.get(), std::move(request));
    if (state.status!=HostInternal::FeatureRunStatus::Preparing && state.status!=HostInternal::FeatureRunStatus::Running) {
        m_bridge->SetSourceCommitFailed(std::move(participant->prepared),GetCropPreviewFailure(state.effectFailure));
        m_sourceTransition.reset();
        return false;
    }
    // 缓存命中的候选没有 worker 完成事件，仍须在下一次 owner 更新推进提交。
    (void)m_host->SendWorkAvailable();
    return true;
}

bool CropInternal::HostFeatureImpl::Document::SendSourcePreview()
{
    const auto participant=m_sourceTransition;
    if (!participant) return false;
    if (!m_bridge->GetSourceCommitReady(participant->prepared)) return CancelSourcePreview();
    const PublishGuard guard(m_isPublishing);
    const auto state=SetHostDataTransition(m_host.get(), participant->requestId);
    if (state.status==HostInternal::FeatureRunStatus::Preparing || state.status==HostInternal::FeatureRunStatus::Running) return false;
    // SetDocumentComplete 会清空 m_pendingDocumentRequest，失败后
    // m_sourceTransition 也会释放；先固定本次请求动作与提交失败原因。
    const bool isCloseDocument=participant->isDocument&&!participant->isCommitted
        &&m_pendingDocumentRequest
        &&m_documentCommands.at(m_pendingDocumentRequest).request.action==CropDocumentAction::CloseDocument;
    const bool isResultInUse=state.commitFailure==DataCommitFailure::ResultInUse;
    if (!participant->isCommitted)
        m_bridge->SetSourceCommitFailed(std::move(participant->prepared),
            state.status==HostInternal::FeatureRunStatus::Cancelled?CropFailure::Cancelled:GetCropPreviewFailure(state.effectFailure));
    if (participant->isDocument && !participant->isCommitted)
        SetDocumentComplete(state.commitFailure==DataCommitFailure::None?GetCropPreviewFailure(state.effectFailure):GetCropFailure(state.commitFailure),state.blockers);
    if (participant->publication && !participant->isCommitted) {
        auto& publication = *participant->publication;
        publication.result.failureReason = state.status==HostInternal::FeatureRunStatus::Cancelled ? CropFailure::Cancelled :
            state.commitFailure==DataCommitFailure::None ? GetCropPreviewFailure(state.effectFailure) : GetCropFailure(state.commitFailure);
        publication.result.blockers = state.blockers;
        publication.result.message = "Crop publication was rejected; previous binding and result are preserved.";
        SetBuildFailed(publication.completeState, publication.completeItem, std::move(publication.result));
    }
    m_sourceTransition.reset();
    // 关闭文档因 ResultInUse 失败、且 primary 已脱离本文件的裁切输出（例如
    // Data.UseData 已切回 D0）时，旧 CropShaderEffect 仍绑定在视口上并继续
    // 裁剪 D0。CloseDocument 契约仍返回 Failed+ResultInUse 且保留 D1，但必须
    // 立即解绑交互/着色器与已激活视图；读者释放后由重试关闭完成释放。
    if (isCloseDocument&&isResultInUse) {
        const auto graph=m_data->GetDataGraph();
        const auto binding=m_data->GetDataBinding(graph,primaryVolumeBinding);
        const auto history=m_bridge->GetHistory(0,1);
        const bool keepsPublishedPrimary=binding&&std::any_of(history.results.begin(),history.results.end(),
            [&](const auto& record) {
                return record.status==CropResultStatus::Published
                    &&binding->target==std::optional<DataRevisionRef>{record.outputRevision};
            });
        if (!keepsPublishedPrimary) {
            // 此时 sourceGate 已不再 pending，ClearBindings 能实际解绑目标视口。
            (void)m_bridge->ClearBindings();
            if (m_host) (void)m_host->SetActiveViews({});
            m_activeViewIds.clear();
        }
    }
    if (participant->isCommitted) (void)SendSceneDelta(FeatureScenePriority::Scene);
    return true;
}

bool CropInternal::HostFeatureImpl::Document::CancelSourcePreview()
{
    const auto participant=m_sourceTransition;
    if (!participant) return true;
    const auto state=StopHostDataTransition(m_host.get(), participant->requestId);
    if (state.status==HostInternal::FeatureRunStatus::Preparing || state.status==HostInternal::FeatureRunStatus::Running) return false;
    if (!participant->isCommitted)
        m_bridge->SetSourceCommitFailed(std::move(participant->prepared),CropFailure::Cancelled);
    if (participant->publication && !participant->isCommitted) {
        auto& publication = *participant->publication;
        publication.result.failureReason = CropFailure::Cancelled;
        publication.result.message = "Crop publication was cancelled before commit.";
        SetBuildFailed(publication.completeState, publication.completeItem, std::move(publication.result));
    }
    m_sourceTransition.reset();
    return true;
}

void CropInternal::HostFeatureImpl::Document::ClearBuildingResult()
{
    if (!m_buildRecord) return;
    auto records=m_bridge->GetHistory(0,1).results;
    const auto end=std::remove_if(records.begin(),records.end(),[&](const auto& record) {
        return record.resultId==m_buildRecord->resultId && record.status==CropResultStatus::Building;
    });
    if (end!=records.end()) {
        records.erase(end,records.end());m_bridge->SetResults(std::move(records));
    }
    m_buildRecord.reset();
}

bool CropInternal::HostFeatureImpl::Document::SendResultReleases()
{
    if (m_sourceTransition) return false;
    auto records=m_bridge->GetHistory(0,1).results;
    auto batch=m_data->StartDataChanges();
    if (!batch) return false;
    bool changed=false;
    for (auto record=records.begin();record!=records.end();) {
        const auto lifetime=FeatureInternal::GetLifetimeState(*m_data, record->scopeId).status;
        if(record->status==CropResultStatus::Published
            && (lifetime==DataLifetimeStatus::Releasing || lifetime==DataLifetimeStatus::Released)){
            record->status=CropResultStatus::Releasing;changed=true;
        }
        if (record->status==CropResultStatus::Releasing
            && (lifetime==DataLifetimeStatus::Released
                || m_data->ReleaseData(record->scopeId).outcome==DataReleaseOutcome::Released)) {
            record=records.erase(record);changed=true;
        } else ++record;
    }
    if (changed) m_bridge->SetResults(std::move(records));
    return changed;
}

CropDocumentAdmission CropInternal::HostFeatureImpl::Document::SendRequest(CropDocumentRequest request,CropDocumentCallback onComplete)
{
    CropDocumentAdmission admission;admission.requestId=request.requestId;
    if (!GetOwnerReady() || !m_isAttached || !m_bridge || m_isPublishing) {
        admission.failureReason=CropFailure::PreviewNotReady;return admission;
    }
    const auto history=m_bridge->GetCropHistory();admission.stateRevision=history.stateRevision;
    admission.documentId=request.documentId;admission.rootNodeId=m_bridge->GetHistory(0,1).rootNodeId;
    const auto found=m_documentCommands.find(request.requestId);
    if (found!=m_documentCommands.end()) {
        const auto& original=found->second.request;
        if (!GetDocumentRequestsSame(original,request)) {
            admission.failureReason=CropFailure::InvalidRequest;return admission;
        }
        admission.isAccepted=true;admission.isReplay=true;
        if (!history.documentId) admission.stateRevision=found->second.outcome.stateRevision;
        return admission;
    }
    if (request.action==CropDocumentAction::SaveRoi) {
        if(m_buildCommands.find(request.requestId)!=m_buildCommands.end()) {
            admission.failureReason=CropFailure::InvalidRequest;return admission;
        }
        // 非零版本是显式锁；过期状态不能被静默忽略。
        if(request.expectedRevision!=0&&request.expectedRevision!=history.stateRevision) {
            admission.failureReason=CropFailure::StateVersionMismatch;return admission;
        }
        // 不能复用已接纳的编辑请求 id，避免回放语义与保存混淆。
        if(const auto prior=m_bridge->GetOutcome(request.requestId);
            prior&&prior->failureReason!=CropFailure::RequestExpired) {
            admission.failureReason=CropFailure::InvalidRequest;return admission;
        }
        if (!SaveRoi(request,std::move(onComplete))) admission.failureReason=CropFailure::InvalidRequest;
        else { admission.isAccepted=true;admission.stateRevision=history.stateRevision;
            const auto saved=GetDocumentOutcome(request.documentId,request.requestId);
            admission.documentId=saved?saved->documentId:request.documentId;
            admission.rootNodeId=saved?saved->rootNodeId:m_bridge->GetHistory(0,1).rootNodeId; }
        return admission;
    }
    const bool isClosed=request.documentId==m_lastClosedDocument && request.documentId!=0
        && m_dataState.documentStatus==CropDocumentStatus::Closed && request.action==CropDocumentAction::CloseDocument;
    if (isClosed) admission.stateRevision=m_lastClosedRevision;
    if (request.target || request.sourceRevision || request.archive || request.roiMetadata
        || request.expectedCatalogRevision!=0 || !GetRestoreOptionsDefault(request) || !request.requestId || !request.documentId || (request.documentId!=history.documentId && !isClosed)
        || (request.action!=CropDocumentAction::ReturnToSource && request.action!=CropDocumentAction::CloseDocument)) {
        admission.failureReason=CropFailure::InvalidRequest;return admission;
    }
    if(m_buildCommands.find(request.requestId)!=m_buildCommands.end()) {admission.failureReason=CropFailure::InvalidRequest;return admission;}
    if(const auto failure=GetRequestFailure(request.documentId,request.requestId,RequestKind::Document);failure!=CropFailure::None) {
        admission.failureReason=failure;return admission;
    }
    if (request.expectedRevision!=admission.stateRevision) {admission.failureReason=CropFailure::StateVersionMismatch;return admission;}
    if (const auto prior=m_bridge->GetOutcome(request.requestId);prior && prior->failureReason!=CropFailure::RequestExpired) {
        admission.failureReason=CropFailure::InvalidRequest;return admission;
    }
    if (m_pendingDocumentRequest) {admission.failureReason=CropFailure::Busy;return admission;}
    if (m_dataState.documentStatus==CropDocumentStatus::Closing && request.action!=CropDocumentAction::CloseDocument) {
        admission.failureReason=CropFailure::ResultReleasing;return admission;
    }
    if(const auto failure=ReserveRequest(request.documentId,request.requestId,RequestKind::Document);failure!=CropFailure::None) {
        admission.failureReason=failure;return admission;
    }
    RequestReservation reservation{this,request.requestId};
    DocumentCommand command;command.request=request;command.onComplete=std::move(onComplete);
    command.outcome.documentId=request.documentId;command.outcome.requestId=request.requestId;
    command.outcome.rootNodeId=m_bridge->GetHistory(0,1).rootNodeId;
    command.outcome.stateRevision=admission.stateRevision;
    if (isClosed) {command.outcome.status=CropEditStatus::Succeeded;command.outcome.documentStatus=CropDocumentStatus::Closed;}
    m_documentCommands.emplace(request.requestId,std::move(command));
    reservation.committed=true;
    if (isClosed) {admission.isAccepted=true;(void)m_host->SendWorkAvailable();return admission;}
    m_pendingDocumentRequest=request.requestId;m_documentSourceCommitted=false;
    m_dataState.documentStatus=request.action==CropDocumentAction::CloseDocument?CropDocumentStatus::Closing:CropDocumentStatus::Returning;
    m_dataState.failureReason=CropFailure::None;m_dataState.blockers.clear();
    (void)ExitCropMode();
    if (!CancelSourcePreview() || !m_bridge->CancelPending()) SetDocumentComplete(CropFailure::Busy);
    admission.isAccepted=true;
    (void)m_host->SendWorkAvailable();
    return admission;
}

std::optional<CropDocumentOutcome> CropInternal::HostFeatureImpl::Document::GetDocumentOutcome(CropDocumentId documentId,CropRequestId requestId) const
{
    if (!GetOwnerReady()) return {};
    const auto found=m_documentCommands.find(requestId);
    if (found==m_documentCommands.end()) {
        const auto expired=m_expiredRequests.find(documentId);
        if (requestId && expired!=m_expiredRequests.end() && requestId<=expired->second) {
            CropDocumentOutcome expired;expired.documentId=documentId;expired.requestId=requestId;
            expired.status=CropEditStatus::Failed;expired.failureReason=CropFailure::RequestExpired;return expired;
        }
        return {};
    }
    if (found->second.outcome.documentId!=documentId) return {};
    auto outcome=found->second.outcome;
    if (outcome.status==CropEditStatus::Queued) {
        outcome.stateRevision=m_bridge->GetCropHistory().stateRevision;
        outcome.documentStatus=m_dataState.documentStatus;outcome.blockers=m_dataState.blockers;
    }
    return outcome;
}

void CropInternal::HostFeatureImpl::Document::SetDocumentComplete(CropFailure failure,std::vector<DataLifetimeBlocker> blockers,std::uint64_t completedRevision)
{
    if (!m_pendingDocumentRequest) return;
    auto& entry=m_documentCommands.at(m_pendingDocumentRequest);
    entry.outcome.failureReason=failure;entry.outcome.blockers=std::move(blockers);
    entry.outcome.stateRevision=completedRevision?completedRevision:m_bridge->GetCropHistory().stateRevision;
    entry.outcome.status=failure==CropFailure::None?CropEditStatus::Succeeded:
        failure==CropFailure::Cancelled?CropEditStatus::Cancelled:CropEditStatus::Failed;
    if (failure!=CropFailure::None && entry.request.action!=CropDocumentAction::CloseDocument)
        m_dataState.documentStatus=CropDocumentStatus::Ready;
    entry.outcome.documentStatus=m_dataState.documentStatus;
    m_dataState.failureReason=failure;m_dataState.blockers=entry.outcome.blockers;
    m_pendingDocumentRequest=0;
}

bool CropInternal::HostFeatureImpl::Document::SendDocumentRequest()
{
    if (!m_pendingDocumentRequest || m_sourceTransition) return false;
    if (m_isBuildPending) {
        if (m_bridge->GetBuildTickNeeded() && !m_bridge->SendBuildResult())
            (void)m_host->SendWorkAvailable();
        if (m_isBuildPending) return false;
    }
    if (!m_documentSourceCommitted) {
        if (!StartSourcePreview(true)) SetDocumentComplete(CropFailure::PreviewNotReady);
        return true;
    }
    (void)SendResultReleases();
    auto history=m_bridge->GetHistory(0,1);
    m_dataState.blockers.clear();
    for (const auto& record:history.results) {
        const auto state=FeatureInternal::GetLifetimeState(*m_data, record.scopeId);
        m_dataState.blockers.insert(m_dataState.blockers.end(),state.blockers.begin(),state.blockers.end());
    }
    // 停机路径：只清理“阻塞项全部是已从宿主图消失的 DerivedRevision”的账本记录；
    // 仍可读的 DerivedRevision 与其它占用者继续按 ResultInUse 等待，不破坏正常交互语义。
    if (!history.results.empty() && m_isStopping) {
        const auto graph=m_data->GetDataGraph();
        auto records=history.results;
        const auto removed=std::remove_if(records.begin(),records.end(),[&](const auto& record) {
            const auto state=FeatureInternal::GetLifetimeState(*m_data, record.scopeId);
            if (state.blockers.empty()) return false;
            for (const auto& blocker:state.blockers) {
                if (blocker.owner!="DerivedRevision") return false;
                if (!graph.view || graph.view->GetData(blocker.revision)) return false;
            }
            return true;
        });
        if (removed!=records.end()) {
            records.erase(removed,records.end());
            m_bridge->SetResults(std::move(records));
            history=m_bridge->GetHistory(0,1);
            m_dataState.blockers.clear();
            for (const auto& record:history.results) {
                const auto state=FeatureInternal::GetLifetimeState(*m_data, record.scopeId);
                m_dataState.blockers.insert(m_dataState.blockers.end(),state.blockers.begin(),state.blockers.end());
            }
        }
    }
    if (!history.results.empty()) return false;
    const bool closing=m_documentCommands.at(m_pendingDocumentRequest).request.action==CropDocumentAction::CloseDocument;
    if (closing) {
        if (!m_bridge->ClearDocument() || !SetActiveViews({})) return false;
        m_lastClosedDocument=history.documentId;m_lastClosedRevision=history.stateRevision;
        m_activeTarget.reset();m_activeViewIds.clear();m_dataState.documentStatus=CropDocumentStatus::Closed;
    } else m_dataState.documentStatus=CropDocumentStatus::Ready;
    SetDocumentComplete(CropFailure::None,{},history.stateRevision);
    return true;
}

void CropInternal::HostFeatureImpl::Document::SendDocumentCompletes()
{
    SendEditCompletes();
    std::vector<std::function<void()>> callbacks;
    for (auto& pair:m_documentCommands) {
        auto& entry=pair.second;
        if (entry.isDelivered || entry.outcome.status==CropEditStatus::Queued) continue;
        if (entry.onComplete) {
            callbacks.push_back([outcome=entry.outcome,callback=entry.onComplete]() mutable {
                try {callback(std::move(outcome));} catch (...) {}
            });
        }
        entry.onComplete={};entry.isDelivered=true;
    }
    const auto host=m_host;
    for (auto& callback:callbacks) if (!host || !host->SendOwnerComplete(callback)) callback();
    std::vector<CropDocumentId> documents;
    for(const auto& pair:m_requests)if(std::find(documents.begin(),documents.end(),pair.second.documentId)==documents.end())documents.push_back(pair.second.documentId);
    for(const auto id:documents)(void)TrimRequests(id,1024);
}

bool CropInternal::HostFeatureImpl::Document::OnHostTick()
{
    if (!GetOwnerReady()
        || !m_isAttached
        || !m_bridge
        || m_isPublishing) {
        return false;
    }
    if(!m_isEditingDocument) {
        if(m_sourceTransition)(void)SendSourcePreview();
        if(m_pendingDocumentRequest)(void)SendDocumentRequest();
        (void)SendResultReleases();(void)SendReadyCompletes();SendDocumentCompletes();return true;
    }
    for(const auto& view:m_activeViewIds) {
        const auto port=m_views->GetFeaturePort(view);if(port)(void)HostInternal::PollFeatureRenderResources(*port);
    }
    (void)m_bridge->RefreshWidgetTransform();
    if (m_sourceTransition) (void)SendSourcePreview();
    if (m_pendingDocumentRequest) {
        (void)SendDocumentRequest();
        (void)SendReadyCompletes();SendDocumentCompletes();
        return true;
    }
    if (!m_sourceTransition && m_bridge->GetShaderTickNeeded()
        && m_bridge->SendShaderCommit()) {
        (void)SendSceneDelta(FeatureScenePriority::Scene);
    }
    if (!m_sourceTransition && m_bridge->GetSourceTransitionNeeded()) (void)StartSourcePreview();
    // Drain accepted previews first, while the worker remains fixed to its captured node.
    if (!m_sourceTransition && !m_bridge->GetShaderTickNeeded() && m_bridge->GetBuildTickNeeded()
        && !m_bridge->SendBuildResult())
        (void)m_host->SendWorkAvailable();
    if (!m_sourceTransition) (void)SendResultReleases();
    if (!m_bridge->GetCropActive() && !m_bridge->GetShaderTickNeeded()) (void)SetActiveViews({});
    (void)SendReadyCompletes();SendDocumentCompletes();
    return true;
}

CropHostFeature::CropHostFeature()
    : m_impl(std::make_unique<CropHostFeature::Impl>())
{
    if (!m_impl->RegisterOwner(*this)) {
        throw std::bad_alloc();
    }
}

CropHostFeature::~CropHostFeature() noexcept = default;

std::string_view CropHostFeature::GetFeatureId() const noexcept
{
    return kFeatureId;
}

std::string_view CropInternal::HostFeatureImpl::GetFeatureId() const noexcept
{
    return kFeatureId;
}

FeatureDataContract CropInternal::HostFeatureImpl::GetDataContract() const
{
    return FeatureDataContract{
        {
            DataInputSpec{
                "source-image", DataFacets::scalarGrid3D, false },
            DataInputSpec{
                "source-mesh", DataFacets::surfaceMesh, false }
        },
        {
            DataOutputSpec{
                "crop-recipe", DataTypes::roiGeometry,
                { DataFacets::roiGeometry } },
            DataOutputSpec{
                "derived-image", DataTypes::imageGrid3D,
                { DataFacets::scalarGrid3D } },
            DataOutputSpec{
                "derived-mesh", DataTypes::surfaceMesh,
                { DataFacets::surfaceMesh } }
        } };
}

bool CropInternal::HostFeatureImpl::AttachHost(
    const HostFeatureContext& context)
{
    [[maybe_unused]] const auto keepAlive = m_entryOwner
        ? m_entryOwner->weak_from_this().lock()
        : std::shared_ptr<CropHostFeature>{};
    const auto attachmentId = context.host ? context.host->GetAttachmentId() : 0;
    // B5 attach transaction: zero id is rejected before any attach-side effect.
    if (attachmentId == 0) {
        std::cerr << "[OrthogonalCrop] Attach rejected: attachment id is 0.\n";
        return false;
    }
    // An active mount owns the provider/input/business state. Only the same
    // attachment may follow the reentry contract; a different ID is rejected
    // before reserving B or rolling back A.
    if (GetIsAttached()
        || (m_registeredFeature == this && m_attachmentId != 0)) {
        if (m_registeredFeature == this
            && m_attachmentId == attachmentId) {
            return m_entryOwner && AttachHost(*m_entryOwner, context);
        }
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
    if (!FeatureInternal::RegisterOperationStateProvider(this, attachmentId, this)) {
        std::cerr << "[OrthogonalCrop] Attach rejected: operation-state provider registration failed.\n";
        return false;
    }
    reservation.hasProvider = true;
    bool isAttached = false;
    try {
        isAttached = m_entryOwner && AttachHost(*m_entryOwner, context);
    }
    catch (...) {
        std::cerr << "[OrthogonalCrop] Attach rejected: exception during fresh attach; rolled back.\n";
        isAttached = false;
    }
    if (!isAttached) {
        RollbackFreshAttach();
        return false;
    }
    m_registeredFeature = this;
    m_attachmentId = attachmentId;
    reservation.committed = true;
    return true;
}

bool CropInternal::HostFeatureImpl::DetachHost()
{
    [[maybe_unused]] const auto keepAlive = m_entryOwner
        ? m_entryOwner->weak_from_this().lock()
        : std::shared_ptr<CropHostFeature>{};
    const bool result = DetachHostCore();
    if (result) {
        if (m_registeredFeature && m_attachmentId != 0) {
            FeatureInternal::UnregisterOperationStateProvider(
                m_registeredFeature, m_attachmentId);
        }
        m_registeredFeature = nullptr;
        m_attachmentId = 0;
    }
    return result;
}

bool CropInternal::HostFeatureImpl::OnHostTick()
{
    [[maybe_unused]] const auto keepAlive = m_entryOwner
        ? m_entryOwner->weak_from_this().lock()
        : std::shared_ptr<CropHostFeature>{};
    return OnHostTickCore();
}

bool CropHostTestAccess::StartWidget(CropHostFeature& feature,
    const CropHostTarget& target,std::optional<CropShape> shape,
    std::optional<CropRemovalMode> removalMode)
{
    const auto keepAlive=feature.weak_from_this().lock();
    auto* impl=GetCropImpl(feature);
    return impl&&impl->StartWidget(target,shape,removalMode);
}

bool CropHostTestAccess::ExitWidget(CropHostFeature& feature)
{
    const auto keepAlive=feature.weak_from_this().lock();
    auto* impl=GetCropImpl(feature);
    return impl&&impl->ExitWidget();
}

bool CropHostTestAccess::SelectPreviousNode(CropHostFeature& feature)
{
    const auto keepAlive=feature.weak_from_this().lock();
    auto* impl=GetCropImpl(feature);
    return impl&&impl->SelectPreviousNode();
}

bool CropHostTestAccess::SelectNextNode(CropHostFeature& feature)
{
    const auto keepAlive=feature.weak_from_this().lock();
    auto* impl=GetCropImpl(feature);
    return impl&&impl->SelectNextNode();
}

bool CropHostTestAccess::SetMeshInput(CropHostFeature& feature,vtkPolyData* mesh)
{
    const auto keepAlive=feature.weak_from_this().lock();
    auto* impl=GetCropImpl(feature);
    return impl&&impl->SetMeshInput(mesh);
}

bool CropHostTestAccess::ClearMeshInput(CropHostFeature& feature)
{
    const auto keepAlive=feature.weak_from_this().lock();
    auto* impl=GetCropImpl(feature);
    return impl&&impl->ClearMeshInput();
}

bool CropHostTestAccess::SetInputSource(CropHostFeature& feature, CropDocumentId id, std::optional<DataRevisionRef> output)
{
    return GetCropImpl(feature)->SetInputSource(id, output);
}

std::optional<CropResultRecord> CropHostTestAccess::GetInputSource(const CropHostFeature& feature)
{
    return GetCropImpl(feature)->GetInputSource();
}

std::vector<CropNodeId> CropHostTestAccess::GetAppliedPath(const CropHostFeature& feature)
{
    const auto* impl = GetCropImpl(feature);
    return impl ? impl->GetAppliedPath() : std::vector<CropNodeId>{};
}

bool CropHostTestAccess::DetachPageDraft(CropHostFeature& feature)
{
    auto* impl = GetCropImpl(feature);
    return impl && impl->DetachPageDraft();
}

std::optional<CropShape> CropHostTestAccess::GetNodeShape(const CropHostFeature& feature,
    CropDocumentId document, CropNodeId nodeId)
{
    return GetCropImpl(feature)->GetNodeShape(document, nodeId);
}

std::optional<DataRevisionRef> CropHostTestAccess::GetParentOutput(const CropHostFeature& feature,
    CropDocumentId document, CropNodeId nodeId)
{
    return GetCropImpl(feature)->GetParentOutput(document, nodeId);
}

CropNodeId CropHostTestAccess::GetAppliedPageDraftAnchor(const CropHostFeature& feature)
{
    const auto* impl = GetCropImpl(feature);
    return impl ? impl->GetAppliedPageDraftAnchor() : 0;
}

CropEditAdmission CropHostTestAccess::SendPagePreview(CropHostFeature& feature, CropEditRequest request,
    std::function<void(CropEditOutcome)> onComplete)
{
    const auto keepAlive = feature.weak_from_this().lock();
    return GetCropImpl(feature)->SendRequest(std::move(request), std::move(onComplete), false, true);
}

CropNodeId CropInternal::HostFeatureImpl::GetAppliedPageDraftAnchor() const
{
    if (!GetOwnerReady() || !m_current || !m_current->m_bridge) return 0;
    return m_current->m_bridge->GetAppliedPageDraftAnchor();
}

std::vector<CropNodeId> CropInternal::HostFeatureImpl::GetDraftNodes(CropDocumentId id, CropNodeId anchor) const
{
    const auto document = GetDocument(id);
    return document && document == m_current ? document->m_bridge->GetDraftNodes(anchor) : std::vector<CropNodeId>{};
}

CropEditAdmission CropHostTestAccess::DiscardPreview(CropHostFeature& feature, CropDocumentId document,
    CropNodeId node, std::function<void(CropEditOutcome)> onComplete)
{
    const auto keepAlive = feature.weak_from_this().lock();
    const auto history = feature.GetHistory(document, 0, 1);
    CropEditRequest request;
    request.documentId = document;
    request.requestId = CropHostFeature::CreateRequestId();
    request.expectedRevision = history.stateRevision;
    request.kind = CropEditKind::Prune;
    request.prune.scope = CropPruneScope::Subtrees;
    request.prune.nodeIds = GetCropImpl(feature)->GetDraftNodes(document, node);
    if (request.prune.nodeIds.empty()) {
        CropEditAdmission absent;
        absent.failureReason = CropFailure::NodeNotFound;
        return absent;
    }
    request.prune.fallback = CropPruneFallback::NearestSurvivingAncestor;
    return GetCropImpl(feature)->SendRequest(std::move(request), std::move(onComplete), true);
}

void CropHostTestAccess::SetViewCancelHandler(CropHostFeature& feature, std::function<void()> handler)
{
    GetCropImpl(feature)->SetViewCancelHandler(std::move(handler));
}

CropDocumentAdmission CropHostTestAccess::StartInitialDocument(CropHostFeature& feature, CropDocumentRequest request,
    std::function<void(CropDocumentOutcome)> onComplete)
{
    const auto keepAlive = feature.weak_from_this().lock();
    return GetCropImpl(feature)->StartDocument(std::move(request), std::move(onComplete), true);
}

CropOpeningPhase CropInternal::HostFeatureImpl::GetOpeningPhase(CropDocumentId document) const
{
    if (!GetOwnerReady() || !m_open || !document
        || m_open->next->m_bridge->GetCropHistory().documentId != document) return CropOpeningPhase::None;
    if (m_open->closeRequest) return CropOpeningPhase::Closing;
    if (m_open->terminal || m_open->transition->isCommitted) return CropOpeningPhase::None;
    return m_open->pendingView ? CropOpeningPhase::Pending : CropOpeningPhase::Active;
}

CropOpeningPhase CropHostTestAccess::GetOpeningPhase(const CropHostFeature& feature, CropDocumentId document)
{
    return GetCropImpl(feature)->GetOpeningPhase(document);
}

void CropHostTestAccess::SetPendingViewCancelHandler(CropHostFeature& feature,
    std::function<bool(CropDocumentId,std::uint64_t)> handler)
{
    GetCropImpl(feature)->SetPendingViewCancelHandler(std::move(handler));
}

bool CropInternal::HostFeatureImpl::SetInputSource(CropDocumentId id, std::optional<DataRevisionRef> output)
{
    const auto document = GetDocument(id);
    return id && document && document == m_current && !m_isStopping
        && !m_open && !m_isPublishing && !document->m_isPublishing
        && !document->m_pendingDocumentRequest && !document->m_sourceTransition
        && document->m_bridge->SetInputSource(output);
}

std::optional<CropResultRecord> CropInternal::HostFeatureImpl::GetInputSource() const
{
    const auto document = GetDocument(0);
    return document ? document->m_bridge->GetInputSourceResult() : std::nullopt;
}

std::vector<CropNodeId> CropInternal::HostFeatureImpl::GetAppliedPath() const
{
    const auto document = GetDocument(0);
    return document && document->m_bridge ? document->m_bridge->GetAppliedPathIds() : std::vector<CropNodeId>{};
}

bool CropInternal::HostFeatureImpl::DetachPageDraft()
{
    const auto document = GetDocument(0);
    if (!document || !document->m_bridge) return false;
    document->m_bridge->DetachPageDraft();
    return true;
}

bool CropInternal::HostFeatureImpl::RetirePublishedResult(DataRevisionRef output,
    const std::vector<CropRetireBinding>& clearBindings, std::vector<std::string>* blockers)
{
    // 仓内工作台单结果删除：结果由裁切文档的作用域持有，只有本特性能在同一事务
    // 里退役该作用域、清掉输出绑定与用户保留绑定；历史节点保留为预览分支。
    if (!GetOwnerReady() || !m_isAttached || m_isPublishing || m_isStopping || m_isDetaching || m_open)
        return false;
    std::shared_ptr<Document> owner;
    CropResultRecord record;
    for (const auto& document : m_documents) {
        if (!document || !document->m_isVisible || !document->m_bridge) continue;
        for (const auto& candidate : document->m_bridge->GetHistory(0, 1).results) {
            if (candidate.status != CropResultStatus::Published
                || !(candidate.outputRevision == output)) continue;
            owner = document; record = candidate; break;
        }
        if (owner) break;
    }
    if (!owner || !m_context.data || !GetDataEntityIdValid(record.scopeId)) return false;
    if (owner->m_isPublishing || owner->m_pendingDocumentRequest
        || owner->m_sourceTransition || owner->m_buildRecord) return false;
    DataTransaction transaction;
    transaction.retireScopes.push_back({record.scopeId, DataLifetimeStatus::Published,
        {record.recipeRevision, record.outputRevision}, true});
    const auto graph = m_context.data->GetDataGraph();
    const auto resultBinding = m_context.data->GetDataBinding(graph, cropResultBinding);
    if (resultBinding && resultBinding->target == std::optional<DataRevisionRef>{output})
        transaction.bindings.push_back({std::string(cropResultBinding), resultBinding->revision,
            true, resultBinding->target, std::nullopt});
    for (const auto& retained : clearBindings) {
        if (!(retained.target == output)) continue;
        transaction.bindings.push_back({retained.name, retained.revision, true,
            retained.target, std::nullopt});
    }
    const auto adopted = owner->m_bridge->GetInputSourceResult();
    const bool clearsInput = adopted && adopted->outputRevision == output;
    auto batch = m_context.data->StartDataChanges();
    if (!batch) return false;
    const auto commit = m_context.data->SetDataCommit(std::move(transaction));
    if (commit.status != DataCommitStatus::Succeeded) {
        if (blockers)
            for (const auto& blocker : commit.blockers) blockers->push_back(blocker.owner);
        return false;
    }
    auto records = owner->m_bridge->GetHistory(0, 1).results;
    records.erase(std::remove_if(records.begin(), records.end(),
        [&](const CropResultRecord& value) { return value.resultId == record.resultId; }), records.end());
    owner->m_bridge->SetResults(std::move(records));
    if (clearsInput) owner->m_bridge->SetInputSource(std::nullopt);
    if (owner->m_dataState.outputRevision == output) {
        owner->m_dataState.outputRevision = {};
        owner->m_dataState.recipeRevision = {};
        owner->m_resultPrepared.reset();
        owner->m_dataState.documentStatus = CropDocumentStatus::Ready;
    }
    return true;
}

bool CropHostTestAccess::RetirePublishedResult(CropHostFeature& feature, DataRevisionRef output,
    const std::vector<CropRetireBinding>& clearBindings, std::vector<std::string>* blockers)
{
    const auto keepAlive = feature.weak_from_this().lock();
    auto* impl = GetCropImpl(feature);
    return impl && impl->RetirePublishedResult(output, clearBindings, blockers);
}

std::optional<DataRevisionRef> CropInternal::HostFeatureImpl::GetParentOutput(CropDocumentId id, CropNodeId nodeId) const
{
    const auto document = GetDocument(id);
    return document && document->m_isVisible ? document->m_bridge->GetParentOutput(nodeId) : std::nullopt;
}

std::optional<CropShape> CropInternal::HostFeatureImpl::GetNodeShape(CropDocumentId id, CropNodeId nodeId) const
{
    const auto document = GetDocument(id);
    if (!document || !document->m_isVisible) return std::nullopt;
    const auto node = document->m_bridge->GetNode(nodeId);
    return node && node->operation ? std::optional{node->operation->geometryType} : std::nullopt;
}

CropHostState CropHostFeature::GetState() const
{
    return m_impl ? m_impl->GetState() : CropHostState{};
}

CropDocumentAdmission CropHostFeature::SendRequest(CropDocumentRequest request,CropDocumentCallback onComplete)
{
    const auto keepAlive=weak_from_this().lock();
    return m_impl->SendRequest(std::move(request),std::move(onComplete));
}
std::optional<CropDocumentOutcome> CropHostFeature::GetDocumentOutcome(CropDocumentId documentId,CropRequestId requestId) const
{ return m_impl->GetDocumentOutcome(documentId,requestId); }

CropRequestId CropHostFeature::CreateRequestId() noexcept { return CropHistory::CreateNodeId(); }
CropEditAdmission CropInternal::HostFeatureImpl::Document::SendRequest(CropEditRequest request,CropEditCallback onComplete,bool discardDraft,bool pageDraft)
{
    CropEditAdmission rejected;rejected.requestId=request.requestId;rejected.failureReason=CropFailure::PreviewNotReady;
    if(!GetOwnerReady() || !m_isAttached || m_isPublishing || !m_bridge) return rejected;
    const auto history=m_bridge->GetHistory(0,1);
    if(const auto found=m_editCommands.find(request.requestId);found!=m_editCommands.end()) {
        if(found->second.discardDraft!=discardDraft||found->second.pageDraft!=pageDraft||!CropHistoryQueue::GetRequestsSame(found->second.request,request)) {rejected.failureReason=CropFailure::InvalidRequest;return rejected;}
        rejected.isAccepted=rejected.isReplay=true;rejected.nodeId=found->second.outcome.nodeId;
        rejected.stateRevision=found->second.outcome.stateRevision;rejected.failureReason=CropFailure::None;return rejected;
    }
    if(m_buildCommands.find(request.requestId)!=m_buildCommands.end()) {rejected.failureReason=CropFailure::InvalidRequest;return rejected;}
    const auto document=m_documentCommands.find(request.requestId);
    const bool isRoot=request.kind==CropEditKind::Select && request.documentId==history.documentId && request.nodeId==history.rootNodeId;
    const bool isRootReplay=request.kind==CropEditKind::Select && document!=m_documentCommands.end()
        && document->second.request.action==CropDocumentAction::ReturnToSource
        && request.documentId==document->second.request.documentId && request.nodeId==document->second.outcome.rootNodeId;
    if (isRoot || isRootReplay) {
        CropDocumentRequest returning;returning.documentId=request.documentId;returning.requestId=request.requestId;
        returning.expectedRevision=request.expectedRevision;
        CropDocumentCallback callback;
        if(onComplete)callback=[callback=std::move(onComplete)](CropDocumentOutcome value) mutable {
            CropEditOutcome result;result.requestId=value.requestId;result.nodeId=value.rootNodeId;
            result.stateRevision=value.stateRevision;result.status=value.status;result.failureReason=value.failureReason;
            callback(std::move(result));
        };
        const auto admitted=SendRequest(returning,std::move(callback));
        CropEditAdmission result;result.isAccepted=admitted.isAccepted;result.isReplay=admitted.isReplay;
        result.failureReason=admitted.failureReason;result.requestId=admitted.requestId;result.stateRevision=admitted.stateRevision;
        result.nodeId=request.nodeId;return result;
    }
    if (document!=m_documentCommands.end()) {rejected.failureReason=CropFailure::InvalidRequest;return rejected;}
    if (m_pendingDocumentRequest || m_dataState.documentStatus==CropDocumentStatus::Closing || m_dataState.documentStatus==CropDocumentStatus::Closed)
        return rejected;
    if(!request.requestId||request.documentId!=history.documentId) {rejected.failureReason=CropFailure::InvalidRequest;return rejected;}
    if(const auto failure=GetRequestFailure(request.documentId,request.requestId,RequestKind::Edit);failure!=CropFailure::None) {
        rejected.failureReason=failure;return rejected;
    }
    if(m_buildRecord) {rejected.failureReason=CropFailure::Busy;return rejected;}
    if(const auto failure=ReserveRequest(request.documentId,request.requestId,RequestKind::Edit);failure!=CropFailure::None) {
        rejected.failureReason=failure;return rejected;
    }
    RequestReservation reservation{this,request.requestId};
    EditCommand command;command.request=request;command.callback=std::move(onComplete);command.discardDraft=discardDraft;command.pageDraft=pageDraft;
    auto inserted=m_editCommands.emplace(request.requestId,std::move(command));
    const auto admitted=m_bridge->SendRequest(request,discardDraft,pageDraft);
    if(!admitted)return admitted;
    reservation.committed=true;
    inserted.first->second.outcome.requestId=admitted.requestId;inserted.first->second.outcome.nodeId=admitted.nodeId;
    inserted.first->second.outcome.stateRevision=admitted.stateRevision;
    return admitted;
}
CropEditAdmission CropHostFeature::SendRequest(CropEditRequest request,CropEditCallback onComplete) {
    const auto keepAlive=weak_from_this().lock();return m_impl->SendRequest(std::move(request),std::move(onComplete));
}
CropHistorySnapshot CropInternal::HostFeatureImpl::Document::GetHistory(CropDocumentId documentId,CropNodeId after,std::size_t limit) const
{
    if(!GetOwnerReady() || !m_isAttached || !m_bridge) return {};
    if(documentId && documentId!=m_bridge->GetCropHistory().documentId)return {};
    return m_bridge->GetHistory(after,limit);
}
CropHistorySnapshot CropHostFeature::GetHistory(CropDocumentId documentId,CropNodeId after,std::size_t limit) const
{ return m_impl->GetHistory(documentId,after,limit); }
std::optional<CropEditOutcome> CropInternal::HostFeatureImpl::Document::GetOutcome(CropDocumentId documentId,CropRequestId requestId) const
{
    if(!GetOwnerReady() || !m_isAttached || !m_bridge)return std::nullopt;
    if(const auto found=m_editCommands.find(requestId);found!=m_editCommands.end()&&found->second.request.documentId==documentId) {
        if(found->second.outcome.status!=CropEditStatus::Queued)return found->second.outcome;
        const auto live=m_bridge->GetOutcome(requestId);return live?live:std::optional<CropEditOutcome>{found->second.outcome};
    }
    const auto edit=documentId==m_bridge->GetCropHistory().documentId?m_bridge->GetOutcome(requestId):std::optional<CropEditOutcome>{};
    if (edit && edit->failureReason!=CropFailure::RequestExpired) return edit;
    if (const auto document=GetDocumentOutcome(documentId,requestId)) {
        CropEditOutcome result;result.requestId=requestId;result.nodeId=document->rootNodeId;
        result.stateRevision=document->stateRevision;result.status=document->status;result.failureReason=document->failureReason;
        return result;
    }
    const auto expired=m_expiredRequests.find(documentId);
    if(requestId&&expired!=m_expiredRequests.end()&&requestId<=expired->second) {
        CropEditOutcome value;value.requestId=requestId;value.status=CropEditStatus::Failed;value.failureReason=CropFailure::RequestExpired;return value;
    }
    if(documentId!=m_bridge->GetCropHistory().documentId)return std::nullopt;
    return m_bridge->GetOutcome(requestId);
}
std::optional<CropEditOutcome> CropHostFeature::GetOutcome(CropDocumentId documentId,CropRequestId requestId) const
{ return m_impl->GetOutcome(documentId,requestId); }
CropPruneImpact CropInternal::HostFeatureImpl::Document::GetPruneImpact(CropDocumentId documentId,const CropPruneRequest& request) const
{
    if(!GetOwnerReady() || !m_isAttached || !m_bridge
        || documentId!=m_bridge->GetCropHistory().documentId) {
        CropPruneImpact rejected;rejected.failureReason=CropFailure::InvalidRequest;return rejected;
    }
    return m_bridge->GetPruneImpact(request);
}
CropPruneImpact CropHostFeature::GetPruneImpact(CropDocumentId documentId,const CropPruneRequest& request) const
{ return m_impl->GetPruneImpact(documentId,request); }

CropBuildAdmission CropInternal::HostFeatureImpl::Document::SendRequest(CropBuildRequest request,CropBuildCallback onComplete)
{
    CropBuildAdmission admission;admission.requestId=request.requestId;
    const auto reject=[&](CropFailure reason){admission.failureReason=reason;return admission;};
    if(!GetOwnerReady()||!m_isAttached||!m_bridge||m_isPublishing)return reject(CropFailure::PreviewNotReady);
    const auto history=m_bridge->GetCropHistory();admission.stateRevision=history.stateRevision;
    if(const auto found=m_buildCommands.find(request.requestId);found!=m_buildCommands.end()) {
        if(!found->second->request||!(*found->second->request==request))return reject(CropFailure::InvalidRequest);
        admission.isAccepted=admission.isReplay=true;admission.resultId=found->second->resultId;
        if(found->second->result)admission.stateRevision=found->second->result->stateRevision;
        return admission;
    }
    if(!request.requestId||!request.documentId||request.documentId!=history.documentId)return reject(CropFailure::InvalidRequest);
    if(m_documentCommands.find(request.requestId)!=m_documentCommands.end())return reject(CropFailure::InvalidRequest);
    if(const auto edit=m_bridge->GetOutcome(request.requestId);edit&&edit->failureReason!=CropFailure::RequestExpired)return reject(CropFailure::InvalidRequest);
    if(const auto failure=GetRequestFailure(request.documentId,request.requestId,RequestKind::Build);failure!=CropFailure::None)return reject(failure);
    if(request.expectedRevision!=history.stateRevision)return reject(CropFailure::StateVersionMismatch);
    if(m_buildRecord||m_pendingDocumentRequest||m_sourceTransition||history.hasPendingEdits||history.isDragging)return reject(CropFailure::Busy);
    if(m_dataState.documentStatus!=CropDocumentStatus::Ready)return reject(CropFailure::ResultReleasing);
    const auto node=m_bridge->GetNode(request.nodeId);
    if(!node)return reject(CropFailure::NodeNotFound);
    if(!node->operation && !request.inputRoi)return reject(CropFailure::NoCropOperations);
    if(request.inputRoi && (!GetDataRevisionRefValid(*request.inputRoi) || node->operation))return reject(CropFailure::InvalidRequest);
    if(!std::isfinite(request.options.meshTolerance)||request.options.meshTolerance<=0
        ||!request.options.maxDepth||request.options.maxDepth>128)return reject(CropFailure::BadInput);
    const auto source=m_bridge->GetSource();if(!source.binding)return reject(CropFailure::SourceMismatch);
    if(const auto failure=ReserveRequest(request.documentId,request.requestId,RequestKind::Build);failure!=CropFailure::None)return reject(failure);
    RequestReservation reservation{this,request.requestId};
    auto item=std::make_shared<CompleteItem>();item->request=request;
    m_buildCommands.emplace(request.requestId,item);
    CropHostTarget target;target.inputBinding=source.binding->name;
    if(!onComplete)onComplete=[](CropBuildResult){};
    if(!BuildCropResult(target,std::move(onComplete),request.nodeId,request.options,item,request.inputRoi)) {
        const auto reason=item->result?item->result->failureReason:CropFailure::PreviewNotReady;
        return reject(reason);
    }
    reservation.committed=true;
    admission.isAccepted=true;admission.resultId=item->resultId;admission.stateRevision=m_bridge->GetCropHistory().stateRevision;
    (void)m_host->SendWorkAvailable();return admission;
}

std::optional<CropBuildOutcome> CropInternal::HostFeatureImpl::Document::GetBuildOutcome(CropDocumentId documentId,CropRequestId requestId) const
{
    if(!GetOwnerReady())return {};
    const auto found=m_buildCommands.find(requestId);
    if(found==m_buildCommands.end()) {
        const auto expired=m_expiredRequests.find(documentId);
        if(requestId&&expired!=m_expiredRequests.end()&&requestId<=expired->second) {
            CropBuildOutcome outcome;outcome.status=CropEditStatus::Failed;outcome.result.documentId=documentId;
            outcome.result.requestId=requestId;outcome.result.failureReason=CropFailure::RequestExpired;return outcome;
        }
        return {};
    }
    const auto& item=*found->second;if(!item.request||item.request->documentId!=documentId)return {};
    CropBuildOutcome outcome;
    if(item.result) {
        outcome.result=*item.result;
        outcome.status=outcome.result.isSucceeded?CropEditStatus::Succeeded:
            outcome.result.failureReason==CropFailure::Cancelled?CropEditStatus::Cancelled:CropEditStatus::Failed;
    } else {
        outcome.result.documentId=documentId;outcome.result.nodeId=item.request->nodeId;outcome.result.requestId=requestId;
        outcome.result.resultId=item.resultId;outcome.result.stateRevision=item.request->expectedRevision;
    }
    return outcome;
}
CropBuildAdmission CropHostFeature::SendRequest(CropBuildRequest request,CropBuildCallback onComplete)
{
    const auto keepAlive=weak_from_this().lock();return m_impl->SendRequest(std::move(request),std::move(onComplete));
}
std::optional<CropBuildOutcome> CropHostFeature::GetBuildOutcome(CropDocumentId documentId,CropRequestId requestId) const
{ return m_impl->GetBuildOutcome(documentId,requestId); }

CropFailure CropInternal::HostFeatureImpl::Document::ReserveRequest(CropDocumentId documentId,CropRequestId requestId,RequestKind kind)
{
    if(const auto failure=GetRequestFailure(documentId,requestId,kind);failure!=CropFailure::None)return failure;
    if(!m_requestOrder)return CropFailure::ResourceLimit;
    CaptureEditOutcomes();
    // 只回收已投递的终态记录。未消费的完成结果必须保留，不能反向限制新请求。
    (void)TrimRequests(documentId,1023);
    m_requests.emplace(requestId,RequestEntry{documentId,kind,m_requestOrder});
    m_requestOrder=m_requestOrder==std::numeric_limits<std::uint64_t>::max()?0:m_requestOrder+1;
    return CropFailure::None;
}
bool CropInternal::HostFeatureImpl::Document::TrimRequests(CropDocumentId documentId,std::size_t limit)
{
    for(;;) {
        std::size_t terminals=0;auto oldest=m_requests.end();
        for(auto it=m_requests.begin();it!=m_requests.end();++it) {
            if(it->second.documentId!=documentId)continue;
            bool terminal=false,delivered=false;
            if(it->second.kind==RequestKind::Edit) {
                const auto item=m_editCommands.find(it->first);
                if(item!=m_editCommands.end()){terminal=item->second.outcome.status!=CropEditStatus::Queued;delivered=item->second.delivered;}
            } else if(it->second.kind==RequestKind::Build) {
                const auto item=m_buildCommands.find(it->first);
                if(item!=m_buildCommands.end()){terminal=item->second->result.has_value();delivered=item->second->isDelivered;}
            } else {
                const auto item=m_documentCommands.find(it->first);
                if(item!=m_documentCommands.end()){terminal=item->second.outcome.status!=CropEditStatus::Queued;delivered=item->second.isDelivered;}
            }
            if(terminal) {
                ++terminals;
                if(delivered&&(oldest==m_requests.end()||it->second.order<oldest->second.order))oldest=it;
            }
        }
        if(terminals<=limit)return true;
        if(oldest==m_requests.end())return false;
        auto& watermark=m_expiredRequests[documentId];watermark=std::max(watermark,oldest->first);
        ForgetRequest(oldest->first);
    }
}
void CropInternal::HostFeatureImpl::Document::CaptureEditOutcomes()
{
    for(auto& pair:m_editCommands) {
        auto& item=pair.second;if(item.outcome.status!=CropEditStatus::Queued)continue;
        const auto live=m_bridge->GetOutcome(pair.first);
        if(live&&live->status!=CropEditStatus::Queued)item.outcome=*live;
    }
}
void CropInternal::HostFeatureImpl::Document::ForgetRequest(CropRequestId id) noexcept
{
    m_buildCommands.erase(id);m_documentCommands.erase(id);m_editCommands.erase(id);
    if(m_bridge)m_bridge->ForgetOutcome(id);m_requests.erase(id);
}
void CropInternal::HostFeatureImpl::Document::SendEditCompletes()
{
    CaptureEditOutcomes();
    std::vector<std::function<void()>> callbacks;
    for(auto& pair:m_editCommands) {
        auto& item=pair.second;if(item.delivered)continue;
        if(item.outcome.status==CropEditStatus::Queued) {
            const auto live=m_bridge->GetOutcome(pair.first);
            if(!live||live->status==CropEditStatus::Queued)continue;
            item.outcome=*live;
        }
        if(item.callback)callbacks.push_back([value=item.outcome,callback=item.callback]() mutable {
            try {callback(std::move(value));}catch(...){}
        });
        item.callback={};item.delivered=true;
    }
    const auto host=m_host;
    for(auto& callback:callbacks)if(!host||!host->SendOwnerComplete(callback))callback();
}

CropFailure CropInternal::HostFeatureImpl::Document::GetRequestFailure(CropDocumentId documentId,CropRequestId requestId,RequestKind kind) const
{
    if(const auto found=m_requests.find(requestId);found!=m_requests.end())
        return found->second.documentId==documentId&&found->second.kind==kind?CropFailure::None:CropFailure::InvalidRequest;
    const auto expired=m_expiredRequests.find(documentId);
    return expired!=m_expiredRequests.end()&&requestId<=expired->second?CropFailure::RequestExpired:CropFailure::None;
}

CropPreviewPrecision CropInternal::HostFeatureImpl::Document::GetPreviewPrecision(CropDocumentId documentId,const std::string& viewId,
    const std::vector<CropVectorDouble3Array>& points) const {
    CropPreviewPrecision result;
    if(!GetOwnerReady()||!m_isAttached||!m_bridge||!m_views)return result;
    if(points.size()>256){result.failureReason=CropFailure::ResourceLimit;return result;}
    if(documentId!=m_bridge->GetCropHistory().documentId){result.failureReason=CropFailure::SourceMismatch;return result;}
    const auto port=m_views->GetFeaturePort(viewId);result=m_bridge->GetPreviewPrecision(port.get(),points);result.viewId=viewId;return result;
}
CropPreviewPrecision CropHostFeature::GetPreviewPrecision(CropDocumentId documentId,const std::string& viewId,
    const std::vector<CropVectorDouble3Array>& points) const {return m_impl->GetPreviewPrecision(documentId,viewId,points);}

bool CropInternal::HostFeatureImpl::GetOwnerReady() const noexcept {
    const auto owner=std::atomic_load(&m_ownerThread);return owner&&*owner==std::this_thread::get_id();
}
std::shared_ptr<CropInternal::HostFeatureImpl::Document> CropInternal::HostFeatureImpl::GetDocument(CropDocumentId id) const {
    if(!GetOwnerReady()||!m_isAttached)return {};
    if(!id)return m_current;
    for(const auto& document:m_documents)if(document->m_bridge&&
        (document->m_bridge->GetCropHistory().documentId==id||document->m_lastClosedDocument==id))return document;
    return {};
}
bool CropInternal::HostFeatureImpl::AttachHost(CropHostFeature& owner,const HostFeatureContext& context) {
    if(owner.weak_from_this().expired()||!context.views||!context.data||!context.host)return false;
    auto thread=std::atomic_load(&m_ownerThread);
    if(!thread){auto next=std::make_shared<const std::thread::id>(std::this_thread::get_id());
        (void)std::atomic_compare_exchange_strong(&m_ownerThread,&thread,next);}
    if(!GetOwnerReady())return false;
    if(m_isAttached)return m_context.views==context.views&&m_context.data==context.data&&m_context.host==context.host;
    auto document=std::make_shared<Document>();if(!document->AttachHost(owner,context))return false;
    m_documents.push_back(document);m_current=std::move(document);m_context=context;m_owner=&owner;m_isAttached=true;m_isStopping=false;
    m_leasePort=FeatureInternal::GetViewLeasePort(context);
    HostInputBinding binding;binding.featureId=std::string(kFeatureId);
    binding.targetViews.viewRoles={HostRenderViewRole::Primary3D,HostRenderViewRole::Composite3D,HostRenderViewRole::TopDownSlice,HostRenderViewRole::FrontBackSlice,HostRenderViewRole::LeftRightSlice,HostRenderViewRole::Auxiliary};
    InteractionActionInfo widget;widget.actionId="crop.widget.edit";widget.ownerId=binding.featureId;
    const auto add=[&](const char* key,InputMouseButton button,std::uint8_t required,std::uint8_t forbidden){
        BindingScope scope;scope.viewClass=InteractionViewClass::ThreeD;
        widget.bindings.push_back({key,{InputTriggerKind::Drag,button,required,forbidden},true,scope,"widget:crop",{InputTriggerKind::Drag}});
    };
    add("crop.widget.select.drag",InputMouseButton::Primary,0,3);add("crop.widget.translate.drag",InputMouseButton::Middle,0,0);
    add("crop.widget.translate.shift",InputMouseButton::Primary,1,2);add("crop.widget.scale.drag",InputMouseButton::Secondary,0,0);add("crop.widget.translate.ctrl",InputMouseButton::Primary,2,1);
    BindingScope sliceScope; sliceScope.viewClass = InteractionViewClass::Slice;
    widget.bindings.push_back({"crop.widget.slice.resize", {InputTriggerKind::Drag, InputMouseButton::Primary, 0, 7},
        true, sliceScope, "widget:crop", {InputTriggerKind::Drag}});
    binding.actions.push_back(std::move(widget));
    for(const auto* id:{"interaction.confirm","interaction.cancel","interaction.undo","interaction.redo"}) {
        InteractionActionInfo info;info.actionId=id;info.ownerId=binding.featureId;info.isTriggerable=true;info.isCurrentToolCommand=true;binding.actions.push_back(std::move(info));
    }
    const auto weak=owner.weak_from_this();
    binding.getIsActionAvailable=[weak, this](std::string_view id,const InteractionEvent& event){
        const auto f=weak.lock();if(!f)return false;if(id!="crop.widget.edit")return true;
        for(const auto& d:m_documents)if(d->m_activeTarget&&d->m_bridge) {
            const auto view=d->m_views->GetInputView(d->m_activeTarget->referenceView);
            if ((view && view->view.id == event.viewId && d->m_bridge->GetInputAccepted(event))
                || d->m_bridge->GetSliceInputAccepted(event)) return true;
        }
        return false;
    };
    binding.onBindingsChanged=[weak, this](const std::vector<EffectiveBinding>& values){
        const auto f=weak.lock();if(!f||values.empty())return;
        for(const auto& d:m_documents)if(d->m_activeTarget&&d->m_bridge) {
            const auto view=d->m_views->GetInputView(d->m_activeTarget->referenceView);
            if(view&&view->view.id==values.front().viewId)d->m_bridge->SetInputBindings(values);
        }
    };
    const auto writeDisposition=[weak, this](const ActionContext& context,
        const InteractionInternal::ActionTriggerDisposition disposition,
        const bool isBoundary) {
        const auto f=weak.lock();if(!f)return;
        auto* port=m_context.host
            ?FeatureInternal::GetHostTriggerDispositionPort(*m_context.host)
            :nullptr;
        const auto delivery=port
            ?port->SetTriggerDisposition(context,disposition)
            :InteractionInternal::TriggerDispositionDelivery::NoPort;
        if(isBoundary&&delivery!=InteractionInternal::TriggerDispositionDelivery::Delivered)
            throw InteractionInternal::TriggerDispositionDeliveryFailure{delivery};
    };
    const auto trigger=[weak,this,writeDisposition](std::string_view id,const ActionContext& context,
        const bool isBoundary)->ActionTriggerResult {
        const auto f=weak.lock();if(!f)return {};
        const auto matches=[&](const std::shared_ptr<Document>& candidate){return candidate&&candidate->m_activeTarget&&candidate->m_bridge&&candidate->m_bridge->GetCropActive()
            &&std::find(candidate->m_activeViewIds.begin(),candidate->m_activeViewIds.end(),context.viewId)!=candidate->m_activeViewIds.end();};
        std::shared_ptr<Document> d;
        if(matches(m_current))d=m_current;
        else for(const auto& candidate:m_documents)if(matches(candidate)){if(d){writeDisposition(context,InteractionInternal::ActionTriggerDisposition::Invalid,isBoundary);return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);}d=candidate;}
        if(!d)return {};
        // confirm 没有无完成回调的构建入口；保持既有 fail-closed 行为。
        bool ok=false;
        if(id=="interaction.undo")ok=d->SelectPreviousNode();
        else if(id=="interaction.redo")ok=d->SelectNextNode();
        else if(id=="interaction.cancel")ok=d->ExitWidget();
        else if(id!="interaction.confirm")return {};
        if(!ok) {
            writeDisposition(context,InteractionInternal::ActionTriggerDisposition::Failed,isBoundary);
            return MakeActionTriggerResult(ActionAdmissionStatus::Rejected,std::nullopt,0);
        }
        if (id == "interaction.cancel" && d == m_current && m_onViewCancel)
            m_onViewCancel();
        return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,
            id=="interaction.confirm"?std::nullopt
                :std::optional<ActionFinalStatus>(ActionFinalStatus::Completed),0);
    };
    binding.onTrigger=[trigger](std::string_view id,const ActionContext& context){return trigger(id,context,true);};
    binding.getIsCaptureActive=[weak, this](std::string_view){const auto f=weak.lock();const auto d=f?m_inputDocument.lock():nullptr;return d&&d->m_bridge&&d->m_bridge->GetInputGestureActive();};
    binding.onAction=[weak,this,trigger](std::string_view id,const InteractionEvent& event,const std::optional<HostSemanticTarget>&){
        const auto f=weak.lock();if(!f)return InteractionResult{};
        if(id=="crop.widget.edit") {
            auto d=m_inputDocument.lock();
            if(event.eventKind==InteractionEventKind::PrimaryPress||event.eventKind==InteractionEventKind::SecondaryPress||event.eventKind==InteractionEventKind::MiddlePress)
                for(const auto& candidate:m_documents)if(candidate->m_activeTarget&&candidate->m_bridge){const auto view=candidate->m_views->GetInputView(candidate->m_activeTarget->referenceView);if ((view && view->view.id == event.viewId && candidate->m_bridge->GetInputAccepted(event))
                    || candidate->m_bridge->GetSliceInputAccepted(event)) {d=candidate;m_inputDocument=d;break;}}
            return d&&d->m_bridge?d->m_bridge->SendWidgetInput(event):InteractionResult{true,true,true};
        }
        if(event.eventKind==InteractionEventKind::Cancel){if(const auto d=m_inputDocument.lock())if(d->m_bridge)return d->m_bridge->SendWidgetInput(event);return InteractionResult{};}
        ActionContext c;c.viewId=event.viewId;c.area=event.area;const auto result=trigger(id,c,false);
        const bool success=result.GetAdmission()==ActionAdmissionStatus::Accepted
            &&(!result.GetFinalStatus()||*result.GetFinalStatus()==ActionFinalStatus::Completed);
        return InteractionResult{true,true,success};
    };
    // Mark the attempt before the call: a host that stores the binding and then
    // throws must still be unbound by RollbackFreshAttach.
    m_hasInput = true;
    if(!context.host->AttachInput(std::move(binding))){
        // False means the host did not publish this binding; keep any same-id
        // owner's binding intact.
        m_hasInput = false;
        RollbackFreshAttach();
        return false;
    }
    if (auto* port = dynamic_cast<FeatureInternal::HostPendingCancelPort*>(context.host.get())) {
        if (!port->SetPendingCancelHandler([weak, this](const ActionContext& action) {
            const auto f = weak.lock();
            if (!f) return false;
            const auto open = m_open;
            if (!open || !open->isNew || open->terminal || open->transition->isCommitted
                || action.area != InputArea::View || GetState().history.documentId
                || !m_onPendingViewCancel
                || std::find(open->next->m_activeViewIds.begin(),open->next->m_activeViewIds.end(),action.viewId)
                    == open->next->m_activeViewIds.end()) return false;
            const auto history = open->next->m_bridge->GetHistory(0,1);
            return m_onPendingViewCancel(history.documentId,history.stateRevision);
        })) {
            RollbackFreshAttach();
            return false;
        }
    }
    return true;
}
void CropInternal::HostFeatureImpl::RollbackFreshAttach() noexcept
{
    if (m_hasInput && m_context.host) {
        try { (void)m_context.host->DetachInput(kFeatureId); } catch (...) {}
    }
    for (const auto& document : m_documents) {
        try { document->RollbackFreshAttach(); } catch (...) {}
    }
    m_inputDocument.reset();
    m_documents.clear();
    m_current.reset();
    m_context = {};
    m_leasePort = nullptr;
    m_owner = nullptr;
    m_isAttached = false;
    m_hasInput = false;
    m_isStopping = false;
    m_isPublishing = false;
    m_isDetaching = false;
}
bool CropInternal::HostFeatureImpl::DetachHostCore() {
    if(!GetOwnerReady())return !std::atomic_load(&m_ownerThread);
    if(!m_isAttached)return true;
    if(m_isPublishing||m_isDetaching)return false;
    Document::PublishGuard detaching(m_isDetaching);m_isStopping=true;
    if(m_open&&!SendDocumentOpen(true))return false;
    const auto documents=m_documents;
    bool complete=true;for(const auto& document:documents){document->m_allowInputRestore=true;complete=document->DetachHost()&&complete;}
    if(!complete)return false;
    if(m_context.host&&!m_context.host->DetachInput(kFeatureId))return false;
    m_inputDocument.reset();m_documents.clear();m_current.reset();m_context={};m_leasePort=nullptr;m_owner=nullptr;m_isAttached=false;m_hasInput=false;return true;
}
bool CropInternal::HostFeatureImpl::OnHostTickCore() {
    if(!GetOwnerReady()||!m_isAttached)return false;
    if(m_isPublishing)return false;
    if(m_open){(void)SendDocumentOpen();if(m_open)return true;}
    const auto documents=m_documents;
    bool worked=false;for(const auto& document:documents)worked=document->OnHostTick()||worked;
    // Retain a bounded set of closed outcome ledgers, then carry a monotone
    // request watermark so evicted identities can never execute as new work.
    std::size_t closed=0;for(const auto& document:m_documents)if(!document->m_bridge->GetCropHistory().documentId)++closed;
    for(auto document=m_documents.begin();document!=m_documents.end()&&closed>16;) {
        const auto& value=*document;
        const bool delivered=std::all_of(value->m_documentCommands.begin(),value->m_documentCommands.end(),[](const auto& item){return item.second.isDelivered;})
            &&std::all_of(value->m_editCommands.begin(),value->m_editCommands.end(),[](const auto& item){return item.second.delivered;})
            &&std::all_of(value->m_buildCommands.begin(),value->m_buildCommands.end(),[](const auto& item){return item.second->isDelivered;});
        if(value!=m_current&&!value->m_bridge->GetCropHistory().documentId&&delivered) {
            for(const auto& item:value->m_requests)m_expiredRequest=std::max(m_expiredRequest,item.first);
            for(const auto& item:value->m_expiredRequests)m_expiredRequest=std::max(m_expiredRequest,item.second);
            document=m_documents.erase(document);--closed;
        } else ++document;
    }
    return worked;
}
bool CropInternal::HostFeatureImpl::StartWidget(const CropHostTarget& target,
    std::optional<CropShape> shape,std::optional<CropRemovalMode> removalMode) {
    const auto document = GetDocument(0);
    if (!document) return false;
    if (m_isStopping || m_open || m_isPublishing) return false;
    return document->StartWidget(target,shape,removalMode);
}
bool CropInternal::HostFeatureImpl::ExitWidget() {
    const auto document = GetDocument(0);
    return document && document->ExitWidget();
}
bool CropInternal::HostFeatureImpl::SelectPreviousNode() {
    const auto document = GetDocument(0);
    if (!document || m_isStopping || m_open || m_isPublishing) return false;
    return document->SelectPreviousNode();
}
bool CropInternal::HostFeatureImpl::SelectNextNode() {
    const auto document = GetDocument(0);
    if (!document || m_isStopping || m_open || m_isPublishing) return false;
    return document->SelectNextNode();
}
bool CropInternal::HostFeatureImpl::SetMeshInput(vtkPolyData* mesh) {
    const auto document = GetDocument(0);
    if (!document || m_isStopping || m_open || m_isPublishing) return false;
    return document->SetMeshInput(mesh);
}
bool CropInternal::HostFeatureImpl::ClearMeshInput() {
    const auto document = GetDocument(0);
    if (!document || m_isStopping || m_open || m_isPublishing) return false;
    return document->ClearMeshInput();
}
CropBuildAdmission CropInternal::HostFeatureImpl::SendRequest(CropBuildRequest request,CropBuildCallback callback) {
    const auto document=GetDocument(request.documentId);
    const auto failure=GetRequestFailure(request.documentId,request.requestId);
    const bool replay=document&&document->m_requests.count(request.requestId)!=0;
    if(document&&failure==CropFailure::None&&!m_isPublishing&&(replay||(!m_isStopping&&!m_open&&document==m_current)))
        return document->SendRequest(std::move(request),std::move(callback));
    CropBuildAdmission result;result.requestId=request.requestId;
    result.failureReason=failure!=CropFailure::None?failure:document?CropFailure::Busy:CropFailure::InvalidRequest;return result;
}
CropEditAdmission CropInternal::HostFeatureImpl::SendRequest(CropEditRequest request,CropEditCallback callback,bool discardDraft,bool pageDraft) {
    const auto document=GetDocument(request.documentId);
    const auto failure=GetRequestFailure(request.documentId,request.requestId);
    const bool replay=document&&document->m_requests.count(request.requestId)!=0;
    if(document&&failure==CropFailure::None&&!m_isPublishing&&(replay||(!m_isStopping&&!m_open&&document==m_current)))
        return document->SendRequest(std::move(request),std::move(callback),discardDraft,pageDraft);
    CropEditAdmission result;result.requestId=request.requestId;
    result.failureReason=failure!=CropFailure::None?failure:document?CropFailure::Busy:CropFailure::InvalidRequest;return result;
}
CropDocumentAdmission CropInternal::HostFeatureImpl::SendRequest(CropDocumentRequest request,CropDocumentCallback callback) {
    if(request.action==CropDocumentAction::CreateDocument||request.action==CropDocumentAction::ActivateDocument||request.action==CropDocumentAction::RestoreDocument)
        return StartDocument(std::move(request),std::move(callback));
    const auto document=GetDocument(request.documentId);
    const auto failure=GetRequestFailure(request.documentId,request.requestId);
    const bool replay=document&&document->m_requests.count(request.requestId)!=0;
    // 停机途中只允许既有请求回放；新的 SaveRoi 不得再触发 SetRoi。
    if(request.action==CropDocumentAction::SaveRoi&&!replay&&m_isStopping) {
        CropDocumentAdmission result;result.requestId=request.requestId;result.documentId=request.documentId;
        result.failureReason=CropFailure::Busy;return result;
    }
    // A new document under restoration has no published tree yet. Closing its
    // admitted identity cancels that candidate through the same request ledger.
    if(document&&failure==CropFailure::None&&!m_isPublishing&&m_open&&m_open->isNew
        &&m_open->next==document&&!replay&&request.action==CropDocumentAction::CloseDocument) {
        CropDocumentAdmission result;result.requestId=request.requestId;result.documentId=request.documentId;
        const auto history=document->m_bridge->GetHistory(0,1);
        result.rootNodeId=history.rootNodeId;result.stateRevision=history.stateRevision;
        if(request.target||request.sourceRevision||request.archive||request.roiMetadata
            ||request.expectedCatalogRevision!=0||!GetRestoreOptionsDefault(request))result.failureReason=CropFailure::InvalidRequest;
        else if(request.expectedRevision!=history.stateRevision)result.failureReason=CropFailure::StateVersionMismatch;
        else if(m_open->closeRequest)result.failureReason=CropFailure::Busy;
        else result.failureReason=document->ReserveRequest(request.documentId,request.requestId,Document::RequestKind::Document);
        if(result.failureReason!=CropFailure::None)return result;
        Document::RequestReservation reservation{document.get(),request.requestId};
        Document::DocumentCommand command;command.request=request;command.onComplete=std::move(callback);
        command.outcome.documentId=request.documentId;command.outcome.requestId=request.requestId;
        command.outcome.rootNodeId=history.rootNodeId;command.outcome.stateRevision=history.stateRevision;
        command.outcome.documentStatus=CropDocumentStatus::Closing;
        document->m_documentCommands.emplace(request.requestId,std::move(command));
        reservation.committed=true;m_open->closeRequest=request.requestId;
        document->m_dataState.documentStatus=CropDocumentStatus::Closing;result.isAccepted=true;
        (void)SendDocumentOpen(true);(void)m_context.host->SendWorkAvailable();return result;
    }
    if(document&&failure==CropFailure::None&&!m_isPublishing&&(!m_open||replay))return document->SendRequest(std::move(request),std::move(callback));
    CropDocumentAdmission result;result.requestId=request.requestId;
    result.failureReason=failure!=CropFailure::None?failure:document?CropFailure::Busy:CropFailure::InvalidRequest;return result;
}
CropHostState CropInternal::HostFeatureImpl::GetState() const {
    const auto document=GetDocument(0);auto state=document?document->GetState():CropHostState{};
    state.isPublishing=state.isPublishing||m_isPublishing;return state;
}
CropHistorySnapshot CropInternal::HostFeatureImpl::GetHistory(CropDocumentId id,CropNodeId after,std::size_t limit) const {
    const auto document=GetDocument(id);return document&&document->m_isVisible?document->GetHistory(id,after,limit):CropHistorySnapshot{};
}
std::optional<CropEditOutcome> CropInternal::HostFeatureImpl::GetOutcome(CropDocumentId id,CropRequestId request) const {
    const auto document=GetDocument(id);if(document)return document->GetOutcome(id,request);
    if(GetOwnerReady()&&request&&request<=m_expiredRequest){CropEditOutcome result;result.requestId=request;
        result.status=CropEditStatus::Failed;result.failureReason=CropFailure::RequestExpired;return result;}
    return std::nullopt;
}
std::optional<CropBuildOutcome> CropInternal::HostFeatureImpl::GetBuildOutcome(CropDocumentId id,CropRequestId request) const {
    const auto document=GetDocument(id);if(document)return document->GetBuildOutcome(id,request);
    if(GetOwnerReady()&&request&&request<=m_expiredRequest){CropBuildOutcome result;result.result.documentId=id;result.result.requestId=request;
        result.status=CropEditStatus::Failed;result.result.failureReason=CropFailure::RequestExpired;return result;}
    return std::nullopt;
}
std::optional<CropDocumentOutcome> CropInternal::HostFeatureImpl::GetDocumentOutcome(CropDocumentId id,CropRequestId request) const {
    const auto document=GetDocument(id);if(document)return document->GetDocumentOutcome(id,request);
    if(GetOwnerReady()&&request&&request<=m_expiredRequest){CropDocumentOutcome result;result.documentId=id;result.requestId=request;
        result.status=CropEditStatus::Failed;result.failureReason=CropFailure::RequestExpired;return result;}
    return std::nullopt;
}
CropPruneImpact CropInternal::HostFeatureImpl::GetPruneImpact(CropDocumentId id,const CropPruneRequest& request) const {
    const auto document=GetDocument(id);if(document)return document->GetPruneImpact(id,request);
    CropPruneImpact result;result.failureReason=CropFailure::InvalidRequest;return result;
}
CropPreviewPrecision CropInternal::HostFeatureImpl::GetPreviewPrecision(CropDocumentId id,const std::string& viewId,
    const std::vector<CropVectorDouble3Array>& points) const {
    const auto document=GetDocument(id);return document?document->GetPreviewPrecision(id,viewId,points):CropPreviewPrecision{};
}
std::vector<HostInternal::FeatureOperationState> CropInternal::HostFeatureImpl::GetPublicOperationStates() const {
    if(!GetOwnerReady()||!m_isAttached)return {};
    std::vector<HostInternal::FeatureOperationState> result;
    for(const auto& document:m_documents){const auto states=document->GetOperationStates();result.insert(result.end(),states.begin(),states.end());}
    return result;
}

CropHostState CropInternal::HostFeatureImpl::GetState(CropDocumentId id) const {
    const auto document=GetDocument(id);auto state=document&&document->m_isVisible?document->GetState():CropHostState{};
    state.isPublishing=state.isPublishing||m_isPublishing;return state;
}
CropHostState CropHostFeature::GetState(CropDocumentId id) const {return m_impl->GetState(id);}
std::vector<CropDocumentId> CropInternal::HostFeatureImpl::GetDocuments() const {
    std::vector<CropDocumentId> result;if(!GetOwnerReady()||!m_isAttached)return result;
    for(const auto& document:m_documents)if(document->m_isVisible&&document->m_bridge) {
        const auto id=document->m_bridge->GetCropHistory().documentId;if(id)result.push_back(id);
    }
    return result;
}
std::vector<CropDocumentId> CropHostFeature::GetDocuments() const {return m_impl->GetDocuments();}
CropFailure CropInternal::HostFeatureImpl::GetRequestFailure(CropDocumentId id,CropRequestId request) const {
    if(!GetOwnerReady()||!m_isAttached||!request)return CropFailure::InvalidRequest;
    CropRequestId expired=m_expiredRequest;
    for(const auto& document:m_documents) {
        if(const auto found=document->m_requests.find(request);found!=document->m_requests.end())
            return found->second.documentId==id?CropFailure::None:CropFailure::InvalidRequest;
        for(const auto& item:document->m_expiredRequests)expired=std::max(expired,item.second);
    }
    return request<=expired?CropFailure::RequestExpired:CropFailure::None;
}

CropDocumentAdmission CropInternal::HostFeatureImpl::StartDocument(CropDocumentRequest request,CropDocumentCallback callback,bool deferView) {
    CropDocumentAdmission admission;admission.requestId=request.requestId;
    const auto reject=[&](CropFailure failure){admission.failureReason=failure;return admission;};
    if(!GetOwnerReady()||!m_isAttached||!m_owner||m_isPublishing)return reject(CropFailure::PreviewNotReady);
    if(m_isStopping)return reject(CropFailure::Busy);
    // Open commands use the same per-document ledger and terminal quota.
    for(const auto& document:m_documents)if(const auto found=document->m_documentCommands.find(request.requestId);found!=document->m_documentCommands.end()) {
        if(!GetDocumentRequestsSame(found->second.request,request))return reject(CropFailure::InvalidRequest);
        admission.isAccepted=admission.isReplay=true;admission.documentId=found->second.outcome.documentId;
        admission.rootNodeId=found->second.outcome.rootNodeId;admission.stateRevision=found->second.outcome.stateRevision;return admission;
    }
    if(const auto failure=GetRequestFailure(request.documentId,request.requestId);failure!=CropFailure::None)return reject(failure);
    if(m_open)return reject(CropFailure::Busy);
    for(const auto& document:m_documents)if(document->m_isPublishing||document->m_isBuildPending||document->m_buildRecord
        ||document->m_sourceTransition||document->m_pendingDocumentRequest||document->m_bridge->GetShaderTickNeeded())return reject(CropFailure::Busy);
    if(!request.target)return reject(CropFailure::InvalidRequest);
    // SaveRoi 是文档级同步保存，不经过打开/激活/恢复事务。
    if(request.roiMetadata||request.expectedCatalogRevision!=0
        ||request.action==CropDocumentAction::SaveRoi)return reject(CropFailure::InvalidRequest);
    const bool restoring=request.action==CropDocumentAction::RestoreDocument;
    const bool create=request.action==CropDocumentAction::CreateDocument||restoring;
    if(bool(request.archive)!=restoring||(!restoring&&!GetRestoreOptionsDefault(request)))return reject(CropFailure::InvalidRequest);
    std::vector<CropNodeMapping> mappings;
    auto next=create?std::make_shared<Document>():GetDocument(request.documentId);
    if(!next)return reject(CropFailure::InvalidRequest);
    if(create) {
        if(request.documentId||request.expectedRevision||!request.sourceRevision||!GetDataRevisionRefValid(*request.sourceRevision))return reject(CropFailure::InvalidRequest);
        if(GetDocuments().size()>=32)return reject(CropFailure::ResourceLimit);
        if(!next->AttachHost(*m_owner,m_context))return reject(CropFailure::PreviewNotReady);
        next->m_isEditingDocument=false;next->m_isVisible=false;
        auto input=next->GetCropInput(*request.target);
        if(!input||input->data->self!=*request.sourceRevision)return reject(CropFailure::SourceMismatch);
        if(!next->m_bridge->SetCropInput(std::move(*input)))return reject(CropFailure::BadInput);
        if(restoring) {
            const auto failure=next->m_bridge->SetArchive(*request.archive,mappings);
            if(failure!=CropFailure::None)return reject(failure);
        }
    } else {
        const auto history=next->m_bridge->GetCropHistory();admission.stateRevision=history.stateRevision;
        if(!history.documentId||request.sourceRevision)return reject(CropFailure::InvalidRequest);
        if(request.expectedRevision!=history.stateRevision)return reject(CropFailure::StateVersionMismatch);
        if(next==m_current&&!GetTargetsSame(next->m_activeTarget,request.target))return reject(CropFailure::Busy);
    }
    const auto history=next->m_bridge->GetHistory(0,1);
    admission.documentId=history.documentId;admission.rootNodeId=history.rootNodeId;admission.stateRevision=history.stateRevision;
    const auto& target=*request.target;const auto reference=m_context.views->GetInputView(target.referenceView);
    if(!reference||!next->GetTargetsValid(target.targetViews))return reject(CropFailure::PreviewNotReady);
    CropViewRequest view;view.interactor=reference->interactor;view.renderer=reference->renderer;
    view.internalLease=m_leasePort?m_leasePort->GetLease(reference->view.id):std::weak_ptr<const HostInternal::FeatureViewLease>{};
    view.requiresInternalLease=m_leasePort!=nullptr;
    view.referenceService=m_context.views->GetFeaturePort(reference->view.id);view.isCandidateOnly=true;
    std::vector<std::string> ids;
    for(const auto& item:m_context.views->GetViews(target.targetViews)) {
        const auto port=m_context.views->GetFeaturePort(item.id);if(!port)return reject(CropFailure::PreviewNotReady);
        view.targetServices.push_back(port);ids.push_back(item.id);
        const auto inputView=m_context.views->GetInputView({item.id});
        view.geometryTargets.push_back({item.role,port,m_context.views->GetOverlayPort(item.id),item.id,
            m_leasePort&&inputView ? m_leasePort->GetLease(item.id)
                : std::weak_ptr<const HostInternal::FeatureViewLease>{},
            m_leasePort != nullptr});
    }
    if(!view.referenceService||view.targetServices.empty())return reject(CropFailure::PreviewNotReady);
    if(std::find(ids.begin(),ids.end(),reference->view.id)==ids.end())ids.push_back(reference->view.id);
    if(const auto failure=next->ReserveRequest(history.documentId,request.requestId,Document::RequestKind::Document);failure!=CropFailure::None)return reject(failure);
    Document::RequestReservation reservation{next.get(),request.requestId};
    Document::DocumentCommand command;command.request=request;command.onComplete=std::move(callback);
    command.outcome.documentId=history.documentId;command.outcome.rootNodeId=history.rootNodeId;
    command.outcome.requestId=request.requestId;command.outcome.stateRevision=history.stateRevision;
    command.outcome.nodeMappings=std::move(mappings);
    if(restoring)command.outcome.restoreStatus=CropRestoreStatus::HistoryOnly;
    next->m_documentCommands.emplace(request.requestId,std::move(command));
    if(next==m_current) {
        auto& value=next->m_documentCommands.at(request.requestId).outcome;value.status=CropEditStatus::Succeeded;
        reservation.committed=true;admission.isAccepted=true;(void)m_context.host->SendWorkAvailable();return admission;
    }
    struct ViewReservation final {
        Document* document;std::optional<CropHostTarget> target;std::vector<std::string> viewIds;bool committed=false;
        ~ViewReservation(){if(!committed){(void)document->m_bridge->ClearBindings();
            document->m_activeTarget=std::move(target);document->m_activeViewIds=std::move(viewIds);}}
    } viewReservation{next.get(),next->m_activeTarget,next->m_activeViewIds};
    if(!next->m_bridge->StartView(view))return reject(CropFailure::PreviewNotReady);
    DataSnapshot restoreOutput;std::shared_ptr<const DataInternal::DataResourceLease> restoreReader;
    std::shared_ptr<const RoiGeometryPayload> restoreRecipe;
    CropResultRecord archivedResult;CropBuildParams restoreParams;
    if(restoring&&request.restoreResult&&request.archive->result) {
        archivedResult=*request.archive->result;
        bool owned=false;
        for(const auto& document:m_documents)for(const auto& record:document->m_bridge->GetHistory(0,1).results)
            owned=owned||(record.status==CropResultStatus::Published&&CropHistory::GetRecordsSame(record,archivedResult));
        const auto& map=next->m_documentCommands.at(request.requestId).outcome.nodeMappings;
        const auto mapped=std::find_if(map.begin(),map.end(),[&](const auto& item){return item.archivedNodeId==archivedResult.nodeId;});
        if(owned&&mapped!=map.end()&&FeatureInternal::GetLifetimeState(*m_context.data, archivedResult.scopeId).status==DataLifetimeStatus::Published) {
            const auto graph=m_context.data->GetDataGraph();
            auto output=m_context.data->GetData(graph,archivedResult.outputRevision);const auto recipe=m_context.data->GetData(graph,archivedResult.recipeRevision);
            std::vector<CropOpItem> operations;
            auto node=next->m_bridge->GetNode(mapped->nodeId);
            while(node&&node->operation){operations.push_back(*node->operation);node=next->m_bridge->GetNode(node->parentNodeId);}
            std::reverse(operations.begin(),operations.end());
            const auto roi=recipe?std::dynamic_pointer_cast<const RoiGeometryPayload>(recipe->payload):nullptr;
            const auto hasInput=[](const DataSnapshot& data,std::string_view role,DataRevisionRef ref) {
                return data&&std::any_of(data->inputs.begin(),data->inputs.end(),[&](const auto& input){return input.role==role&&input.source==ref;});
            };
            if(output&&roi&&output->lifetimeScope==archivedResult.scopeId&&recipe->lifetimeScope==archivedResult.scopeId
                &&hasInput(output,"source-data",history.sourceRevision)&&hasInput(output,"crop-recipe",recipe->self)
                &&hasInput(recipe,"source-data",history.sourceRevision)
                && (archivedResult.inputRoi ? hasInput(recipe,"copy-source",*archivedResult.inputRoi)
                    : CropRouter::GetRecipeSame(*roi,operations))) {
                const auto access=DataInternal::RevisionLifetime::Get(output);restoreReader=access?access->StartResourceUse(output->self,"crop-archive-restore"):nullptr;
                if(restoreReader) {
                    restoreRecipe=roi;restoreOutput=std::move(output);restoreParams.documentId=history.documentId;restoreParams.nodeId=mapped->nodeId;
                    restoreParams.requestId=request.requestId;restoreParams.sourceRevision=history.sourceRevision;
                    restoreParams.operations=std::move(operations);restoreParams.nodeCount=restoreParams.operations.size();restoreParams.availableRamBytes=request.availableRamBytes;
                    restoreParams.meshTolerance=archivedResult.options.meshTolerance;restoreParams.maxCells=archivedResult.options.maxCells;restoreParams.maxDepth=archivedResult.options.maxDepth;
                    CropResultRecord building=archivedResult;building.resultId=CropHistory::CreateNodeId();building.nodeId=mapped->nodeId;
                    building.scopeId=m_context.data->CreateDataEntityId();building.status=CropResultStatus::Building;
                    building.recipeRevision={};building.outputRevision={};building.publicationGeneration=history.stateRevision+1;
                    if(!building.resultId||!GetDataEntityIdValid(building.scopeId))return reject(CropFailure::ResourceLimit);
                    next->m_buildRecord=building;next->m_bridge->SetResults({building});next->m_isBuildPending=true;
                    next->m_dataState.documentStatus=CropDocumentStatus::Building;
                }
            }
        }
    }
    auto prepared=next->m_bridge->BuildSourceCommit(history.appliedHead,false);
    if(!prepared){const auto failure=next->m_bridge->GetPreparationFailure();(void)next->m_bridge->ClearBindings();return reject(failure);}
    const auto transitionId=next->GetNextSceneRequestId();
    const auto graph=m_context.data->GetDataGraph();
    const auto binding=m_context.data->GetDataBinding(graph,primaryVolumeBinding).value_or(DataBinding{std::string(primaryVolumeBinding)});
    if(!transitionId||binding.revision==std::numeric_limits<DataBindingRevision>::max())return reject(CropFailure::ResourceLimit);
    auto open=std::make_shared<DocumentOpen>();open->previous=m_current;open->next=next;open->requestId=request.requestId;open->isNew=create;
    open->transition=std::make_shared<Document::SourceTransition>(next->m_bridge.get(),std::move(*prepared),transitionId);
    next->m_activeTarget=request.target;next->m_activeViewIds=std::move(ids);
    HostInternal::FeatureDataTransitionRequest transition;transition.requestId=transitionId;transition.commit=open->transition;
    const auto source=next->m_bridge->GetSource();
    transition.transaction.bindings.push_back({std::string(primaryVolumeBinding),binding.revision,true,binding.target,source.data->self});
    transition.renderInput=BuildRootRenderInput(source,graph,DataBinding{std::string(primaryVolumeBinding),source.data->self,binding.revision+1});
    const auto resultBinding=m_context.data->GetDataBinding(graph,cropResultBinding).value_or(DataBinding{std::string(cropResultBinding)});
    open->resultBinding=resultBinding;
    std::optional<DataRevisionRef> selectedResult;
    for(const auto& result:history.results)if(result.status==CropResultStatus::Published)selectedResult=result.outputRevision;
    if(resultBinding.target!=selectedResult)
        transition.transaction.bindings.push_back({std::string(cropResultBinding),resultBinding.revision,true,resultBinding.target,selectedResult});
    std::vector<std::string> effectViews=open->previous?open->previous->m_activeViewIds:std::vector<std::string>{};
    for(const auto& id:next->m_activeViewIds)if(std::find(effectViews.begin(),effectViews.end(),id)==effectViews.end())effectViews.push_back(id);
    for(const auto& id:effectViews) {
        const auto port=m_context.views->GetFeaturePort(id);if(!port)return reject(CropFailure::PreviewNotReady);
        const auto oldEffect=open->previous?open->previous->m_bridge->GetViewEffect(port.get()):nullptr;
        const auto newEffect=next->m_bridge->GetViewEffect(port.get());
        if(oldEffect||newEffect)transition.effects.push_back({id,{oldEffect,newEffect}});
    }
    const std::weak_ptr<DocumentOpen> weakOpen=open;
    open->transition->onCommit=[this,next,previous=open->previous,weakOpen](const DataCommitResult& committed) noexcept {
        const auto value=weakOpen.lock();if(!value)std::terminate();
        if(value->transition->publication)next->SetBuildPublished(*value->transition->publication,committed);
        if(previous){previous->m_isEditingDocument=false;previous->m_activeViewIds.clear();}
        next->m_isEditingDocument=true;next->m_isVisible=true;m_current=next;
    };
    if(create)m_documents.push_back(next);
    m_open=open;reservation.committed=true;viewReservation.committed=true;admission.isAccepted=true;
    // Accepting the explicit switch ends the old gesture; no old predicate or
    // result is removed until the full data/effect candidate commits.
    if(open->previous)(void)open->previous->m_bridge->ExitCrop();
    open->pendingView=std::move(transition);
    if(restoreOutput) {
        try {
            open->restoreItem=std::make_shared<Document::CompleteItem>();open->restoreItem->resultId=next->m_buildRecord->resultId;
            next->m_completeState->items.push_back(open->restoreItem);
            next->m_operation.operation={std::string(kFeatureId),m_context.host->GetAttachmentId(),request.requestId};
            next->m_operation.status=HostInternal::FeatureRunStatus::Running;next->m_operation.stateRevision=1;
            next->m_operation.inputs={{"source-data",history.sourceRevision}};
            open->restore=std::make_unique<DocumentOpen::RestoreWork>();open->restore->cancelled=std::make_shared<std::atomic<bool>>(false);
            const auto cancelled=open->restore->cancelled;
            auto task=CropRouter{}.BuildRestoreTask(source,std::move(restoreParams),std::move(restoreOutput),std::move(restoreReader),archivedResult,std::move(restoreRecipe),
                [cancelled]{return cancelled->load(std::memory_order_acquire);});
            open->restore->result=task.get_future();
            const std::weak_ptr<FeatureHostControl> host=m_context.host;
            open->restore->worker=std::thread([task=std::move(task),host]() mutable {task();try{if(const auto value=host.lock())(void)value->SendWorkAvailable();}catch(...){}});
        }catch(...) {open->restore.reset();open->preparationFailure=CropFailure::WorkerStartFailed;open->terminal=HostInternal::FeatureDataTransitionState{};}
    } else if (!deferView) StartDocumentView(open);
    admission.stateRevision=next->m_bridge->GetCropHistory().stateRevision;
    next->m_documentCommands.at(request.requestId).outcome.stateRevision=admission.stateRevision;
    if(open->terminal)(void)SendDocumentOpen();
    (void)m_context.host->SendWorkAvailable();return admission;
}

bool CropInternal::HostFeatureImpl::SendDocumentOpen(bool cancel) {
    const auto open=m_open;if(!open)return true;
    cancel=cancel||open->closeRequest!=0;
    if(open->restore) {
        if(cancel)open->restore->cancelled->store(true,std::memory_order_release);
        if(open->restore->result.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready)return false;
        const bool cancelled=open->restore->cancelled->load(std::memory_order_acquire);
        CropMaterializationCandidate candidate;
        try {candidate=open->restore->result.get();}catch(...){candidate.failureReason=CropFailure::WorkerFailed;}
        open->restore.reset();
        if(cancelled||!candidate.isSucceeded) {
            open->preparationFailure=cancelled?CropFailure::Cancelled:candidate.failureReason;open->terminal=HostInternal::FeatureDataTransitionState{};
        } else {
            const std::weak_ptr<DocumentOpen> weak=open;
            open->next->m_publicationSink=[weak](DataTransaction transaction,std::shared_ptr<Document::BuildPublication> publication) {
                const auto value=weak.lock();if(!value||!value->pendingView)throw std::runtime_error("Restore publication lost its candidate.");
                auto& target=value->pendingView->transaction;target.outputs=std::move(transaction.outputs);
                for(auto& binding:transaction.bindings) {
                    const auto found=std::find_if(target.bindings.begin(),target.bindings.end(),[&](const auto& item){return item.binding==binding.binding;});
                    if(found==target.bindings.end())target.bindings.push_back(std::move(binding));else *found=std::move(binding);
                }
                target.retireScopes=std::move(transaction.retireScopes);value->transition->publication=std::move(publication);
            };
            try {
                const auto failed=open->next->SetBuildResult(open->next->m_bridge->GetSource(),open->resultBinding,std::move(candidate),
                    open->next->m_completeState,open->restoreItem);
                if(failed){open->preparationFailure=failed->failureReason;open->terminal=HostInternal::FeatureDataTransitionState{};}
            }catch(...){open->preparationFailure=CropFailure::WorkerFailed;open->terminal=HostInternal::FeatureDataTransitionState{};}
            open->next->m_publicationSink={};
            if(!open->terminal)StartDocumentView(open);
        }
    }
    if (open->pendingView && !open->terminal) {
        if (cancel) {
            open->preparationFailure = CropFailure::Cancelled;
            open->terminal = HostInternal::FeatureDataTransitionState{};
        } else {
            StartDocumentView(open);
            if (!open->terminal) return false;
        }
    }
    if(!open->terminal) {
        HostInternal::FeatureDataTransitionState state;
        try {Document::PublishGuard guard(m_isPublishing);state=cancel?StopHostDataTransition(m_context.host.get(), open->transition->requestId)
            :SetHostDataTransition(m_context.host.get(), open->transition->requestId);}catch(...) {return false;}
        if(state.status==HostInternal::FeatureRunStatus::Preparing||state.status==HostInternal::FeatureRunStatus::Running)return false;
        open->terminal=std::move(state);
    }
    auto& state=*open->terminal;
    if(!open->transition->isCommitted) {
        try {Document::PublishGuard guard(m_isPublishing);
            if(!m_context.host->SetActiveViews(open->previous?open->previous->m_activeViewIds:std::vector<std::string>{}))return false;
        }catch(...) {return false;}
    }
    auto& result=open->next->m_documentCommands.at(open->requestId).outcome;
    if(open->transition->isCommitted) {
        if(open->previous){(void)open->previous->m_bridge->ClearBindings();open->previous->m_activeViewIds.clear();}
        result.status=CropEditStatus::Succeeded;result.stateRevision=open->next->m_bridge->GetCropHistory().stateRevision;
        if(open->transition->publication)result.restoreStatus=CropRestoreStatus::ResultRestored;
    } else {
        const auto failure=open->preparationFailure!=CropFailure::None?open->preparationFailure:state.status==HostInternal::FeatureRunStatus::Cancelled?CropFailure::Cancelled:
            state.commitFailure==DataCommitFailure::None?GetCropPreviewFailure(state.effectFailure):GetCropFailure(state.commitFailure);
        open->next->m_bridge->SetSourceCommitFailed(std::move(open->transition->prepared),failure);
        open->next->ClearBuildingResult();open->next->m_isBuildPending=false;
        if(open->restoreItem){open->next->m_operation.status=failure==CropFailure::Cancelled?HostInternal::FeatureRunStatus::Cancelled:HostInternal::FeatureRunStatus::Failed;
            open->next->m_operation.stateRevision=4;open->next->m_operation.progress=0;}
        if(open->restoreItem)(void)Document::RemoveComplete(open->next->m_completeState,open->restoreItem);
        (void)open->next->m_bridge->ClearBindings();open->next->m_activeViewIds.clear();open->next->m_activeTarget.reset();
        result.status=failure==CropFailure::Cancelled?CropEditStatus::Cancelled:CropEditStatus::Failed;
        result.failureReason=failure;result.blockers=std::move(state.blockers);result.restoreStatus=CropRestoreStatus::None;
        result.stateRevision=open->next->m_bridge->GetCropHistory().stateRevision;
        if(open->isNew){open->next->m_lastClosedDocument=result.documentId;open->next->m_lastClosedRevision=result.stateRevision;
            (void)open->next->m_bridge->ClearDocument();open->next->m_dataState.documentStatus=CropDocumentStatus::Closed;open->next->m_isVisible=true;}
    }
    result.documentStatus=open->next->m_dataState.documentStatus;
    if(open->closeRequest) {
        auto& closed=open->next->m_documentCommands.at(open->closeRequest).outcome;
        closed.status=CropEditStatus::Succeeded;closed.documentStatus=CropDocumentStatus::Closed;
        closed.stateRevision=result.stateRevision;
    }
    m_open.reset();return true;
}

std::optional<CropDocumentArchive> CropInternal::HostFeatureImpl::GetArchive(CropDocumentId id) const {
    const auto document=GetDocument(id);
    if(!document||!document->m_isVisible||!document->m_bridge->GetCropHistory().documentId||document->m_isBuildPending
        ||document->m_pendingDocumentRequest||document->m_sourceTransition||document->m_bridge->GetShaderTickNeeded())return {};
    auto archive=document->m_bridge->GetArchive();
    if(archive.result) {
        const auto& result=*archive.result;const auto graph=m_context.data->GetDataGraph();
        if(FeatureInternal::GetLifetimeState(*m_context.data, result.scopeId).status!=DataLifetimeStatus::Published
            ||!m_context.data->GetData(graph,result.recipeRevision)||!m_context.data->GetData(graph,result.outputRevision))archive.result.reset();
    }
    return archive;
}
std::optional<CropDocumentArchive> CropHostFeature::GetArchive(CropDocumentId id) const {return m_impl->GetArchive(id);}

void CropInternal::HostFeatureImpl::StartDocumentView(const std::shared_ptr<DocumentOpen>& open) {
    HostInternal::FeatureDataTransitionState started;started.commitFailure=DataCommitFailure::None;
    try {
        Document::PublishGuard guard(m_isPublishing);
        if(open->pendingView&&m_context.host->SetActiveViews(open->next->m_activeViewIds)) {
            auto request=std::move(*open->pendingView);open->pendingView.reset();started=StartHostDataTransition(m_context.host.get(), std::move(request));
        }
    }catch(...) {}
    if(started.status!=HostInternal::FeatureRunStatus::Preparing&&started.status!=HostInternal::FeatureRunStatus::Running)open->terminal=std::move(started);
}
