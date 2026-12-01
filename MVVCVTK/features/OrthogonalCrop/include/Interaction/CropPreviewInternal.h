#pragma once

#include "OrthogonalCropTypes.h"
#include "Render/Internal/RenderEffectStateInternal.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

class CropHostFeature;
class vtkPolyData;
struct CropDocumentAdmission;
struct CropDocumentOutcome;
struct CropDocumentRequest;
struct CropHostTarget;

// Source-only preview state used by in-tree tests/Manual. This header is not
// part of the installed/SDK header closure; CropBridge.h may include it for
// the optional<CropViewPreviewInternal> return type.
struct CropViewPreviewInternal final {
    std::string viewId;
    CropNodeId requestedHead = 0;
    CropNodeId appliedHead = 0;
    CropNodeId renderedHead = 0;
    RenderInternal::EffectState effect;
    CropCoordinatePrecision precision;
    bool isRenderPending = false;
};

enum class CropOpeningPhase { None, Pending, Active, Closing };

// 保留/占用绑定的原子释放描述：与结果退役同一 Data 事务清空，避免先解除保留
// 再退役失败导致保留丢失。
struct CropRetireBinding final {
    std::string name;
    DataRevisionRef target;
    std::uint64_t revision = 0;
};

class CropHostTestAccess final {
public:
    // In-tree workbench controls. Selection leaves navigation and the
    // published SDK request schema intact. On the owner thread, an empty
    // output restores the original document source.
    static bool SetInputSource(CropHostFeature& feature, CropDocumentId document,
        std::optional<DataRevisionRef> output);
    static std::optional<CropResultRecord> GetInputSource(const CropHostFeature& feature);
    static std::optional<DataRevisionRef> GetParentOutput(const CropHostFeature& feature,
        CropDocumentId document, CropNodeId nodeId);
    static std::optional<CropShape> GetNodeShape(const CropHostFeature& feature,
        CropDocumentId document, CropNodeId nodeId);
    static CropNodeId GetAppliedPageDraftAnchor(const CropHostFeature& feature);
    static CropEditAdmission SendPagePreview(CropHostFeature& feature, CropEditRequest request,
        std::function<void(CropEditOutcome)> onComplete);
    static CropEditAdmission DiscardPreview(CropHostFeature& feature, CropDocumentId document,
        CropNodeId node, std::function<void(CropEditOutcome)> onComplete);
    static void SetViewCancelHandler(CropHostFeature& feature, std::function<void()> handler);
    static CropDocumentAdmission StartInitialDocument(CropHostFeature& feature, CropDocumentRequest request,
        std::function<void(CropDocumentOutcome)> onComplete);
    static CropOpeningPhase GetOpeningPhase(const CropHostFeature& feature, CropDocumentId document);
    static void SetPendingViewCancelHandler(CropHostFeature& feature,
        std::function<bool(CropDocumentId,std::uint64_t)> handler);
    static std::vector<CropViewPreviewInternal> GetViewPreviews(
        const CropHostFeature& feature);
    // 当前文档已应用预览路径的节点身份（Root→appliedHead）；空表示没有可见文档。
    static std::vector<CropNodeId> GetAppliedPath(const CropHostFeature& feature);
    // 用户从历史节点继续裁切：结束页内草稿跟踪并保留节点，避免旧页草稿让下一次
    // 页面追加被 Busy 拒绝。
    static bool DetachPageDraft(CropHostFeature& feature);
    // 仓内工作台删除单个已发布裁切结果：只退役该结果的 Data 作用域（配方+输出），
    // 历史节点保留为可继续的预览分支；仍被下游、绑定或读取器占用时整体拒绝。
    // 不是 SDK 请求面：公开 SDK 消费者仍通过文档级清除/关闭管理裁切输出。
    static bool RetirePublishedResult(CropHostFeature& feature, DataRevisionRef output,
        const std::vector<CropRetireBinding>& clearBindings,
        std::vector<std::string>* blockers = nullptr);
    // Source-only test seam: reactivate two non-current documents on the same
    // view and drop the current document's match so the defensive ambiguity
    // branch can be exercised through the real controller/Host path. It only
    // rewrites test-constructed document state and never runs in production.
    static bool ForceAmbiguousViewForTest(
        CropHostFeature& feature, const std::string& viewId);
    // 仓内工作台控件：进入/恢复裁切 widget，可同时选择形状或移除模式。
    // 不是 SDK 请求面；文档创建/激活仍走公开 CropDocumentRequest。
    static bool StartWidget(CropHostFeature& feature, const CropHostTarget& target,
        std::optional<CropShape> shape = std::nullopt,
        std::optional<CropRemovalMode> removalMode = std::nullopt);
    static bool ExitWidget(CropHostFeature& feature);
    static bool SelectPreviousNode(CropHostFeature& feature);
    static bool SelectNextNode(CropHostFeature& feature);
    // 仓内工作台网格输入：只发布隔离网格修订并维护 feature.crop.input 绑定。
    // 公开 SDK 消费者使用 HostMeshImportRequest 导入网格数据。
    static bool SetMeshInput(CropHostFeature& feature, vtkPolyData* mesh);
    static bool ClearMeshInput(CropHostFeature& feature);
};
