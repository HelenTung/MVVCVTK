#pragma once

#include "Data/DataGraphTypes.h"

#include "Host/Types/HostValueTypes.h"
#include "Host/Types/HostViewTypes.h"

#include <vtkRenderWindow.h>
#include <vtkSmartPointer.h>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class vtkRenderer;
class vtkRenderWindowInteractor;

// B3 Phase 1 deprecated; HostInternal::TimerConfig owns the policy rate; removal in B5.
struct HostTimerConfig {
    bool isTimerEnabled = false; // false 表示卸载当前 host timer handler。
    HostViewTarget targetView{ "", false, HostRenderViewRole::Primary3D };
};

struct HostViewInitConfig {
    // has* 是显式写入位：字段本身保留可用默认值，但只有对应 has* 为 true 时才覆盖策略状态。
    HostRenderMode viewMode = HostRenderMode::IsoSurface; // 首次构建的主策略模式。
    HostMaterialParams material; // 始终作为预初始化材质写入。
    HostVolumeTransferFunction volumeTransferFunction;
    double isoThreshold = 0.0; // hasIso=true 时使用的数据标量阈值。
    HostBackgroundColor background;
    HostWindowLevelParams windowLevel;
    bool hasVolumeTransferFunction = false;
    bool hasIso = false;
    bool hasBackground = false;
    bool hasWindowLevel = false;
};

struct HostWindowConfig {
    std::string title; // Native/自建窗口应用；HostDriven 外部窗口由宿主管理布局和标题。
    int width = 600;
    int height = 600;
    int posX = 0;
    int posY = 0;
    bool isAxesVisible = false; // 控制方向轴 overlay 的初始可见性。
    HostViewInitConfig viewInit;
};

enum class HostInputMode : std::uint8_t {
    NativeInteractor,
    HostInjected
};

struct HostRenderViewConfig {
    std::string id; // 会话内唯一稳定标识；HostViewTarget 优先按此值查找。
    HostRenderViewRole role = HostRenderViewRole::Auxiliary; // 允许同 role 多窗口，集合查询按拓扑顺序返回。
    HostWindowConfig window; // 窗口尺寸、位置与初始渲染状态。
    vtkSmartPointer<vtkRenderWindow> renderWindow; // 可选外部窗口；为空时 session 自建并拥有窗口。
    bool isEventLoopEnabled = false; // standalone Start 候选；一个会话必须能解析出唯一启动窗口。
    HostInputMode inputMode = HostInputMode::NativeInteractor; // 构建时冻结；默认由 VTK interactor 接收原生输入。
    // 空组沿用默认同源组；不同组分别核验，不能据此放宽组内来源约束。
    std::string synchronizationGroup;
    HostViewSyncPolicy syncPolicy = HostViewSyncPolicy::SamePrimary;
};

// 上位机读取单视图当前状态的值快照；所有容器均为独立副本，不暴露 VizService/SharedState。
// 单视图查询读取最近一次 draw 结果；Scene 快照在 Session 完成绘制后冻结该值。
// 外部直接 VTK 截图的即时结果通过 GetRenderViewState 读取；Visible 不替代 renderedEpoch。
struct HostRenderViewState final {
    std::string id;
    HostRenderViewRole role = HostRenderViewRole::Auxiliary;
    HostRenderMode viewMode = HostRenderMode::IsoSurface;
    HostMaterialParams material;
    HostVolumeTransferFunction volumeTransferFunction;
    double isoThreshold = 0.0;
    // 后端按当前输入自动推导的默认值（只读）；自动峰值尚未计算或输入不匹配时为空。
    // 仅供宿主恢复“自动”语义与绘制背景/材料标线，不改变已应用的 isoThreshold/transfer。
    std::optional<double> autoIsoThreshold;
    std::optional<double> autoBackgroundValue;
    std::optional<double> autoMaterialValue;
    HostBackgroundColor background;
    std::array<double, 3> spacing{ 1.0, 1.0, 1.0 };
    HostWindowLevelParams windowLevel;
    std::array<double, 2> scalarRange{ 0.0, 0.0 };
    HostVolumeQuality volumeQuality = HostVolumeQuality::Low;
    HostVolumeQuality isoQuality = HostVolumeQuality::Low;
    bool isFeatureActive = false;
    bool isInteracting = false;
    std::array<double, 3> cursorWorld{ 0.0, 0.0, 0.0 };
    uint32_t visibilityMask = 0;
    bool isAxesVisible = false;
    // View 当前渲染输入的确定修订与 primary Binding 时钟。
    DataRevisionRef dataRevision;
    DataBindingRevision bindingRevision = 0;
};

// Camera 的只读值快照；不携带 vtkCamera identity 或可写能力。
struct HostCameraState final {
    std::array<double, 3> position{ 0.0, 0.0, 1.0 };
    std::array<double, 3> focalPoint{ 0.0, 0.0, 0.0 };
    std::array<double, 3> viewUp{ 0.0, 1.0, 0.0 };
    std::array<double, 2> clippingRange{ 0.1, 1000.0 };
    double parallelScale = 1.0;
    double viewAngle = 30.0;
    bool isParallel = false;
};

// Session 中单个 View 的只读场景投影；缺失项由 optional 明确表达。
struct HostSceneViewState final {
    std::string id;
    HostRenderViewRole role = HostRenderViewRole::Auxiliary;
    bool isAvailable = false;
    std::optional<HostRenderViewState> presentation;
    std::optional<HostCameraState> camera;
    // 仅表示 App presentation 事务，不覆盖 Camera、Feature 或 Overlay。
    std::uint64_t presentationRevision = 0;
    std::vector<std::string> activeFeatureIds;
    // sceneEpoch 是该值快照的 Session 逻辑提交。
    // renderedEpoch 表示画面已覆盖该提交的变化；无 dirty 时也可推进，不是 Render 调用次数。
    // B3 Phase 1 deprecated; HostInternal::FrameTracking owns these values; removal in B5.
    std::uint64_t sceneEpoch = 0;
    std::uint64_t renderedEpoch = 0;
    DataCommitId graphCommitId = 0;
    std::vector<DataInputRef> inputs;
    std::vector<HostDisplayRef> displays;
};

// 每域保持自己的版本依据；最新运行状态不被解释为旧场景提交的一部分。
// B3 Phase 1 deprecated; HostInternal::StateSnapshot is the internal source; removal in B5.
struct HostStateSnapshot final {
    DataLoadState load;
    std::uint64_t sessionGeneration = 0;
    DataCommitId graphCommitId = 0;
    std::vector<HostSceneViewState> scenes;
    std::vector<FeatureOperationState> operations;
};

struct HostDataDescriptor final {
    DataRevisionRef revision;
    DataTypeId type;
    std::vector<DataInputRef> inputs;
    std::optional<DataProvenance> provenance;
};
struct HostDataCatalog final {
    DataCommitId commitId = 0;
    std::vector<HostDataDescriptor> data;
};

struct HostRenderViewEndpoint {
    // endpoint 是对 session 内 VTK 对象的非拥有观察视图，不得跨 session 重建或析构缓存。
    std::string id;
    HostRenderViewRole role = HostRenderViewRole::Auxiliary;
    vtkRenderer* renderer = nullptr;
    vtkRenderWindow* renderWindow = nullptr;
    vtkRenderWindowInteractor* interactor = nullptr;
};

// B3 Phase 1 deprecated; internal HostInternal::StopState/StopControl; removal in B5.
enum class HostStopState : std::uint8_t {
    Stopped,
    Building,
    Running,
    StopRequested,
    Stopping,
    StopPending
};

enum class HostDriveMode : std::uint8_t { Native, HostDriven };
// B3 Phase 1 deprecated; HostInternal::UpdateStatus is the internal value; removal in B5.
enum class HostUpdateStatus : std::uint8_t {
    Completed, Deferred, Failed, Stopped
};
// B3 Phase 1 deprecated; HostInternal::RenderStatus is the internal value; removal in B5.
enum class HostRenderStatus : std::uint8_t {
    Unchanged, Rendered, Deferred, Failed, Stopped
};

// B3 Phase 1 deprecated projection of HostInternal::UpdateResult; removal in B5.
struct HostUpdateResult final {
    HostUpdateStatus status = HostUpdateStatus::Failed;
    std::uint64_t sceneEpoch = 0;
    std::vector<std::string> renderViewIds;
};

struct HostRenderRequest final {
    // 精确 ID 集合；空集合不绘制，未知/重复 ID 整批拒绝。
    std::vector<std::string> viewIds;
    // B3 Phase 1 deprecated; host-internal TimerConfig/RenderRequest uses 30.0; removal in B5.
    double desiredUpdateRate = 0.001; // VTK 时间预算率，不是 FPS。
};

struct HostViewRenderResult final {
    std::string viewId;
    HostRenderStatus status = HostRenderStatus::Failed;
    std::uint64_t sceneEpoch = 0;
    // B2 Phase 1 deprecated; removal in B4.
    std::uint64_t durationUs = 0;
};

// B3 Phase 1 deprecated projection of HostInternal::RenderResult; removal in B5.
struct HostRenderResult final {
    HostRenderStatus status = HostRenderStatus::Failed;
    std::vector<HostViewRenderResult> views;
};

struct HostSessionConfig {
    std::vector<HostRenderViewConfig> renderViews; // 声明顺序即 topology 顺序，也决定多目标返回与首选窗口顺序。
    // 可选的 owner-thread 投递器。Qt 宿主可映射到自己的事件循环；
    // session 在错误线程最终释放时只投递 Stop，不直接访问 VTK。
    std::function<bool(std::function<void()>)> sendOwnerTask;
    // 立即消费的生命周期诊断；回调不得抛异常或缓存 message 引用。
    // B2 Phase 1 deprecated; removal in B4.
    std::function<void(const std::string& message)> sendDiagnostic;
    // 构建时冻结；HostDriven 不创建周期 timer，也不由 style 即时 Render。
    HostDriveMode driveMode = HostDriveMode::Native;
    // 仅 HostDriven 使用。任意线程的可合并门铃；可能在发送函数返回前调用。只能线程安全地排队，
    // 不得同步调用 Session 或抛异常。接收对象须活到 Stop；已排队任务自行
    // 检查 Session 生命周期。Stop 前接纳的在途通知允许晚到。
    std::function<void()> onWorkAvailable;
};
