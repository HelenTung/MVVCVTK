#pragma once
#include "Interaction/InteractionTypes.h"

#include "OrthogonalCropTypes.h"
#include "Interaction/CropPreviewInternal.h"
#include "Interaction/CropHistoryQueue.h"
#include "Algorithms/CropAlgorithm.h"
#include "App/Services/FeatureViewService.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Types/HostViewTypes.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class vtkRenderWindowInteractor;
class vtkRenderer;
class OverlayService;
namespace HostInternal { class FeatureViewLease; }
struct CropOverlayTarget final {
    HostRenderViewRole role;
    std::shared_ptr<FeatureViewService> view;
    std::shared_ptr<OverlayService> overlays;
    std::string viewId;
    // D-14 source-only lease obtained from the Host dispatch boundary. When the
    // Host exposed a ViewLeasePort (requiresInternalLease), an empty or expired
    // internal lease must fail closed; hosts without a port have no lease
    // contract.
    std::weak_ptr<const HostInternal::FeatureViewLease> internalLease;
    bool requiresInternalLease=false;
};

struct CropViewRequest final {
    vtkRenderWindowInteractor* interactor = nullptr;
    vtkRenderer* renderer = nullptr;
    std::shared_ptr<FeatureViewService> referenceService;
    std::vector<std::shared_ptr<FeatureViewService>> targetServices;
    std::vector<CropOverlayTarget> geometryTargets;
    // Build effects for an explicit Host data candidate without attaching them
    // to the currently visible strategies. Only valid with no existing bindings.
    bool isCandidateOnly=false;
    // D-14 source-only lease for the reference view; required when the Host
    // exposed a ViewLeasePort. Appended last to keep aggregate initialization
    // stable.
    std::weak_ptr<const HostInternal::FeatureViewLease> internalLease;
    // True when this request came from a Host with a lease port; an empty or
    // expired internal lease is then a rejection.
    bool requiresInternalLease=false;
};

using CropCandidateCallback =
    std::function<void(CropMaterializationCandidate)>;

class CropBridge final {
public:
    bool GetInputAccepted(const InteractionEvent&) const;
    bool GetSliceInputAccepted(const InteractionEvent&) const;
    bool GetInputGestureActive() const;
    InteractionResult SendWidgetInput(const InteractionEvent&);
    void SetInputBindings(const std::vector<EffectiveBinding>&);
private:
    class Impl;

public:
    class SourceCommit final {
    public:
        ~SourceCommit();
        SourceCommit(SourceCommit&&) noexcept;
        SourceCommit& operator=(SourceCommit&&) noexcept;
        SourceCommit(const SourceCommit&) = delete;
        SourceCommit& operator=(const SourceCommit&) = delete;
    private:
        friend class CropBridge;
        friend class CropBridge::Impl;
        class Impl;
        explicit SourceCommit(std::unique_ptr<Impl> impl) noexcept;
        std::unique_ptr<Impl> m_impl;
    };
    CropBridge();
    void SetWorkAvailable(std::function<void()> onWorkAvailable);
    ~CropBridge();

    CropBridge(const CropBridge&) = delete;
    CropBridge& operator=(const CropBridge&) = delete;

    bool StartView(const CropViewRequest& request);
    // Host 已冻结输入候选时，把 input 与 view binding 作为一次事务提交。
    bool StartView(
        const CropViewRequest& request,
        CropInputSnapshot input);
    bool ClearBindings();
    bool SetCropInput(CropInputSnapshot input);
    CropEditAdmission SendRequest(CropEditRequest request, bool discardDraft = false, bool pageDraft = false);
    std::vector<CropNodeId> GetDraftNodes(CropNodeId anchor) const;
    CropNodeId GetAppliedPageDraftAnchor() const;
    CropHistorySnapshot GetHistory(CropNodeId after = 0,std::size_t limit = 1000) const;
    CropPruneImpact GetPruneImpact(const CropPruneRequest& request) const;
    std::optional<CropNodeSnapshot> GetNode(CropNodeId node) const;
    std::optional<CropEditOutcome> GetOutcome(CropRequestId id) const;
    CropInputSnapshot GetSource() const;
    std::shared_ptr<RenderEffect> GetViewEffect(const FeatureViewService* service) const;
    std::optional<CropViewPreviewInternal> GetViewStateInternal(
        const FeatureViewService* service) const;
    CropPreviewPrecision GetPreviewPrecision(const FeatureViewService* service,const std::vector<CropVectorDouble3Array>& points) const;
    void ForgetOutcome(CropRequestId requestId);
    // Owner thread. An empty output restores Root. A nonempty output must be
    // a published result of this document's crop path.
    bool SetInputSource(std::optional<DataRevisionRef> output);
    std::optional<CropResultRecord> GetInputSourceResult() const;
    std::optional<DataRevisionRef> GetParentOutput(CropNodeId nodeId) const;
    CropNodeId GetInputSourceNode() const;
    bool GetResultsValid(const std::vector<CropResultRecord>& results) const;
    void SetResults(std::vector<CropResultRecord>&& results) noexcept;
    CropDocumentArchive GetArchive() const;
    // Restore only into a fresh, unbound Root; publication/activation remains a
    // separate Host candidate transaction. No result authority is inferred here.
    CropFailure SetArchive(const CropDocumentArchive& archive,std::vector<CropNodeMapping>& mappings);
    bool CancelPending();
    bool ClearDocument();
    bool GetSourceTransitionNeeded() const;
    // isQueued=true 时准备队首命令；否则为显式 Root 返回/已有节点选择。
    std::optional<SourceCommit> BuildSourceCommit(CropNodeId nodeId,bool isQueued);
    CropFailure GetPreparationFailure() const;
    bool GetSourceCommitReady(const SourceCommit& prepared) const noexcept;
    void SetSourceCommit(SourceCommit&& prepared) noexcept;
    void SetSourceCommitFailed(SourceCommit&& prepared,CropFailure failure);
    bool SwitchCropBox();
    bool SwitchCropPlane();
    bool SwitchCropCylinder();
    bool SwitchCropSphere();
    bool SetCropMode(CropRemovalMode removalMode);
    bool PreviousCrop();
    bool NextCrop();
    bool SetCropNode(CropNodeId nodeId);
    bool ExitCrop();
    bool GetCropActive() const;
    // binding 生命周期独立于 widget 编辑态；Exit 后仍可导航 committed history。
    bool GetCropBound() const;
    CropHistoryState GetCropHistory() const;
    std::optional<std::vector<CropOpItem>> GetCropOperations() const;
    // 当前已应用预览路径（Root→appliedHead）的节点身份；工作台预览树用它区分
    // 已叠加与未叠加的裁切步骤，不暴露到公开 SDK。
    std::vector<CropNodeId> GetAppliedPathIds() const;
    // 结束页内草稿跟踪但保留节点：用户显式从历史节点继续裁切时，旧页草稿转为
    // 普通历史分支，新的页面追加不受旧草稿 Busy 限制。
    void DetachPageDraft();

    bool RefreshWidgetTransform();
    bool GetShaderTickNeeded() const;
    bool SendShaderCommit();
    // 从固定 Root 的明确节点路径做融合物化，不生成节点级中间 mask。
    bool BuildCropResult(
        CropInputSnapshot rootInput,
        CropCandidateCallback onComplete);
    bool BuildCropResult(CropNodeId nodeId,CropCandidateCallback onComplete);
    bool BuildCropResult(CropNodeId nodeId,CropBuildOptions options,CropRequestId requestId,CropCandidateCallback onComplete,RoiReadSnapshot roi={});
    bool GetBuildTickNeeded() const;
    HostInternal::FeatureOperationState GetExecutionState() const;
    bool SendBuildResult();

private:
    std::unique_ptr<Impl> m_impl;
};
