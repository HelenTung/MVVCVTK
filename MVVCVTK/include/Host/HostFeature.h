#pragma once

#include "Data/ImageReadTypes.h"
#include "Host/TrustedDataPort.h"
#include "Host/Types/HostViewTypes.h"
#include "Interaction/InteractionTypes.h"
#include "Interaction/InteractionController.h"
#include "Render/Contracts/RenderEffect.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class FeatureViewService;
class FeatureViewLease;
class OverlayService;
class vtkRenderer;
class vtkRenderWindowInteractor;

struct HostFeatureView final {
    std::string id;
    HostRenderViewRole role = HostRenderViewRole::Auxiliary;
};

struct HostInputView final {
    HostFeatureView view;
    vtkRenderer* renderer = nullptr;
    vtkRenderWindowInteractor* interactor = nullptr;
    // B2 Phase 1 deprecated; removal in B4.
    std::weak_ptr<const FeatureViewLease> lease;
};

// 所有 Feature 共用一份输入基元；具体 Feature 的按键集合留在各自模块。
struct HostKeyChord {
    char keyCode = 0;
    std::string keySym;
    bool isCtrlDown = false;
    bool isAltDown = false;
    bool isShiftDown = false;
};

struct HostInputBinding final {
    std::string featureId;
    HostViewTargets targetViews;
    std::function<InteractionResult(const InteractionEvent&)> onInput;
    // 成对提供；Press 命中一次，捕获期保留同一纯值目标；Cancel 必须能清预览。
    std::function<std::optional<HostSemanticTarget>(const InteractionEvent&)> getTarget;
    std::function<InteractionResult(const InteractionEvent&,
        const HostSemanticTarget&)> onTargetInput;
    std::vector<InteractionActionInfo> actions;
    std::function<InteractionResult(std::string_view,const InteractionEvent&,
        const std::optional<HostSemanticTarget>&)> onAction;
    // owner thread 同步通知；可查询，配置写入重入返回 Busy。
    std::function<void(const std::vector<EffectiveBinding>&)> onBindingsChanged;
    // 纯查询；不能请求/修改 SDK 状态。
    std::function<bool(std::string_view,const InteractionEvent&)> getIsActionAvailable;
    std::function<ActionTriggerResult(std::string_view,const ActionContext&)> onTrigger;
    // false 仅表示手势及清理已结束，不把后台任务当作鼠标捕获。
    std::function<bool(std::string_view)> getIsCaptureActive;
};

class HostInputPort {
public:
    virtual ~HostInputPort() noexcept = default;

    virtual bool AttachInput(HostInputBinding binding) = 0;
    virtual bool DetachInput(std::string_view featureId) = 0;
    // 显式设置当前编辑工具；清除只影响本 owner，不猜测后台任务归属。
    virtual bool SetInputOwner(std::string_view,bool,const std::vector<std::string>& = {}) { return false; }
    virtual std::vector<EffectiveBinding> GetInputBindings(const std::string&) const { return {}; }
};

class FeatureViewDirectory {
public:
    virtual ~FeatureViewDirectory() noexcept = default;

    virtual std::vector<HostFeatureView> GetViews(
        const HostViewTargets& targets) const = 0;
    // 视图 DTO 只描述身份；可调用能力按稳定 id 单独发放。
    virtual std::shared_ptr<FeatureViewService> GetFeaturePort(
        const std::string& viewId) const = 0;
    virtual std::shared_ptr<OverlayService> GetOverlayPort(
        const std::string& viewId) const = 0;
    virtual std::optional<HostInputView> GetInputView(
        const HostViewTarget& target) const = 0;
};

// 普通只读端口不暴露 VTK identity；可信 Feature 也通过同一值语义读取边界。
class ImageReadPort {
public:
    virtual ~ImageReadPort() noexcept = default;
    virtual std::optional<ImageDescriptor> GetImageDescriptor() const = 0;

    virtual std::optional<ImageReadState> GetImageReadState() const = 0;
    virtual ImageReadResult GetImageReadResult(
        const ImageReadRequest& request) const = 0;
    virtual ImageReadChunkResult GetImageReadChunk(
        const ImageReadRequest& request,
        std::size_t voxelOffset) const = 0;
};

// Feature 只提交已经准备完成的场景变化意图；Host 在 owner frame 中重新校验
// 输入戳、统一置脏并决定提交与渲染时机。priority 只决定本轮处理资格，
// 不改变 Host 固定的 Geometry -> Camera -> Overlay 依赖顺序。
enum class FeatureScenePriority : std::uint8_t {
    Scene,
    Overlay,
    Refinement
};

enum class FeatureSceneScope : std::uint8_t {
    RequiredAllViews,
    TargetViewOnly,
    BestEffort
};

struct FeatureSceneDelta final {
    std::vector<std::string> viewIds;
    RenderInputStamp inputStamp;
    std::uint64_t requestId = 0;
    FeatureScenePriority priority = FeatureScenePriority::Scene;
    FeatureSceneScope scope = FeatureSceneScope::RequiredAllViews;
    std::vector<DataInputRef> inputs;
    std::vector<DataExpectation> expectations;
    // true 替换该 Feature 在目标 View 的完整描述，空 displays 表示移除。
    bool hasDisplayUpdate = false;
    std::vector<HostDisplayRef> displays;
};

// 仅保存已经完成全部分配/校验的 Feature 状态；Host 发布成功后无失败接管。
class FeatureDataCommit {
public:
    virtual ~FeatureDataCommit() noexcept = default;
    virtual void SetCommit() noexcept = 0;
    // Receives the actual commit identity without a post-publication allocation/query.
    virtual void SetDataCommitted(const DataCommitResult&) noexcept { SetCommit(); }
};

struct FeatureRenderEffectChange final {
    std::string viewId;
    RenderEffectChange change;
};
struct FeatureDataTransitionRequest final {
    std::uint64_t requestId = 0;
    VtkImageGridSnapshot input;
    DataTransaction transaction;
    std::shared_ptr<FeatureDataCommit> commit;
    // Use either the legacy image input or this generic render input, never both.
    VtkRenderInputSnapshot renderInput;
    std::vector<FeatureRenderEffectChange> effects;
};

// Deprecated (B4 removal): HostInternal::FeatureDataTransitionState.
struct FeatureDataTransitionState final {
    FeatureRunStatus status = FeatureRunStatus::Failed;
    DataCommitFailure commitFailure = DataCommitFailure::InvalidTransaction;
    std::vector<DataLifetimeBlocker> blockers;
    RenderEffectFailure effectFailure=RenderEffectFailure::None;
};

class FeatureHostControl : public HostInputPort {
public:
    ~FeatureHostControl() noexcept override = default;

    // 全部 Session View 的候选输入事务；不取得 AppRuntime/Strategy identity。
    // 首次 Start 冻结请求；后续 Set 只推进同一身份。未支持的端口明确拒绝。
    // B2 Phase 1 deprecated; removal in B4.
    virtual FeatureDataTransitionState StartDataTransition(FeatureDataTransitionRequest)
    { return {}; }
    // B2 Phase 1 deprecated; removal in B4.
    virtual FeatureDataTransitionState SetDataTransition(std::uint64_t)
    { return {}; }
    // B2 Phase 1 deprecated; removal in B4.
    virtual FeatureDataTransitionState StopDataTransition(std::uint64_t)
    { return {}; }

    // Feature 只提交稳定 view id；Host 验证归属并维护活动来源事务。
    virtual bool SetActiveViews(
        const std::vector<std::string>& viewIds) = 0;
    // 状态文本由 Host 映射到窗口；Feature 不获得 context/window 具体对象。
    virtual bool SetViewStatus(
        const std::vector<std::string>& viewIds,
        const std::string& status) = 0;
    virtual bool SendSceneDelta(FeatureSceneDelta delta) = 0;
    virtual bool SendOwnerComplete(std::function<void()> complete) = 0;
    // worker 可以通知 owner 有待消费工作；不执行业务 callback、不触碰 VTK。
    // Session/Feature 失效后拒绝；独立测试端口可明确不支持通知。
    virtual bool SendWorkAvailable() { return false; }
    virtual std::uint64_t GetAttachmentId() const noexcept { return 0; }
    virtual std::optional<HostSemanticTarget> GetDisplayTarget(
        const std::string&, const std::string&) const { return {}; }
    // 只检查通用展示身份；objectId/resultRevision 仍由对应 Feature 核验。
    virtual bool GetSemanticTargetValid(const HostSemanticTarget&) const { return false; }
};

struct HostFeatureContext final {
    std::shared_ptr<FeatureViewDirectory> views;
    std::shared_ptr<ImageReadPort> read;
    std::shared_ptr<TrustedDataPort> data;
    std::shared_ptr<FeatureHostControl> host;
};

class HostFeature {
public:
    virtual ~HostFeature() noexcept = default;

    virtual std::string_view GetFeatureId() const noexcept = 0;
    // 纯控制/展示 Feature 可以没有数据契约；产生或消费正式数据的 Feature 显式覆盖。
    virtual FeatureDataContract GetDataContract() const { return {}; }
    // 只投影实际执行事实；不得 tick、发布数据、执行回调或修改 VTK。
    // B2 Phase 1 deprecated; removal in B4.
    virtual std::vector<FeatureOperationState> GetOperationStates() const { return {}; }
    virtual bool AttachHost(const HostFeatureContext& context) = 0;
    virtual bool DetachHost() = 0;
    virtual bool OnHostTick() = 0;
};
