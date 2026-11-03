#pragma once

#include "App/AppTypes.h"
#include "Render/Internal/RulerMetrics.h"
#include "App/Services/DataCommitTypes.h"
#include "Host/TrustedDataPort.h"
#include "Data/VolumeTypes.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

enum class TaskAdmissionResult : std::uint8_t {
    Accepted,
    InvalidRequest,
    Busy,
    QueueFull,
    Stopping,
    Unavailable
};

class AppDataPort {
public:
    virtual ~AppDataPort() = default;

    // callback 只属于 Accepted 请求；拒绝原因由返回值同步给出，不排入完成队列。
    virtual TaskAdmissionResult LoadFileAsync(
        std::string path,
        VolumeLayout layout,
        std::function<void(bool)> onComplete) = 0;
    virtual TaskAdmissionResult ReloadFromBufferAsync(
        VolumeBuffer buffer,
        std::function<void(bool)> onComplete) = 0;
    virtual TaskAdmissionResult StartDataActivation(const DataRevisionRef&, DataBindingRevision,
        std::function<void(bool)>) { return TaskAdmissionResult::Unavailable; }
    virtual TaskAdmissionResult ExportDataAsync(
        std::string outputDir,
        std::string extension,
        std::function<void(bool)> onComplete) = 0;
    virtual TaskAdmissionResult ExportSlicesAsync(
        std::string path,
        std::optional<double> rotationAngleDeg,
        std::function<void(bool)> onComplete) = 0;
};

// 组合根先广播取消，再用同一个绝对 deadline 等待所有固定 worker 退出。
class AppTaskControlPort {
public:
    virtual ~AppTaskControlPort() = default;

    // Stop ordinary data consumers before Feature cleanup; render preparation remains available.
    virtual bool SetDataTaskStopping() { return true; }
    virtual bool SetTaskStopping() = 0;
    virtual bool StopTasks(
        std::chrono::steady_clock::time_point deadline) = 0;
};

struct AppVisibilityUpdate final {
    std::optional<bool> isPlanes3DVisible;
    std::optional<bool> isCrosshairVisible;
    std::optional<bool> isRulerVisible;
    std::optional<bool> isGrayImageVisible;
};

// App 内部使用类型化轴语义；Qt/Host DTO 的既有 int 字段只在 Router 边界校验并转换。
enum class AppCursorAxis : int {
    Free = -1,
    X = 0,
    Y = 1,
    Z = 2
};

struct AppViewUpdate final {
    // 全部字段只修改当前 AppRuntime/Context 对应的渲染实例。
    std::optional<VizMode> mode;
    std::optional<MaterialParams> material;
    std::optional<double> opacity;
    std::optional<VolumeTransferFunction>
        volumeTransferFunction;
    std::optional<double> isoThreshold;
    std::optional<BackgroundColor> background;
    std::optional<WindowLevelParams> windowLevel;
    std::optional<WindowLevelMode> windowLevelMode;
    std::optional<VolumeQuality> volumeQuality;
    std::optional<std::vector<GradientOpacityNode>> gradientOpacity;
    std::optional<bool> isDenoiseOn;
    std::optional<AppVisibilityUpdate> visibility;
    std::optional<RulerParams> ruler;
    // 视图重置：除窗宽窗位回 Auto 外，把传递函数恢复为按当前数据计算的默认节点。
    bool resetTransfer = false;
    // 把 ISO 恢复为按当前数据自动推导的默认值；清除“用户显式阈值”来源。
    bool resetIso = false;
};

struct AppViewState final {
    VizMode mode = VizMode::Volume;
    MaterialParams material;
    VolumeTransferFunction volumeTransferFunction;
    bool isTransferAuto = true;
    double isoThreshold = 0.0;
    // 私有补偿快照保留阈值来源，避免回滚把默认值变成显式输入。
    bool hasExplicitIso = false;
    // 当前输入自动推导的展示默认值；未计算或输入不匹配时为空。只读，不参与写入。
    std::optional<double> autoIsoThreshold;
    std::optional<double> autoBackgroundValue;
    std::optional<double> autoMaterialValue;
    BackgroundColor background;
    std::array<double, 3> spacing{};
    WindowLevelParams windowLevel;
    WindowLevelMode windowLevelMode = WindowLevelMode::Auto;
    std::array<double, 2> scalarRange{};
    VolumeQuality volumeQuality = VolumeQuality::Low;
    std::vector<GradientOpacityNode> gradientOpacity;
    bool isFeatureActive = false;
    bool isDenoiseOn = false;
    bool isInteracting = false;
    std::array<double, 3> cursorWorld{};
    AppCursorAxis cursorAxis = AppCursorAxis::Free;
    std::uint32_t visibilityMask = 0;
    RulerParams ruler;
    RulerState rulerState;
    // 当前 View 已提交 Strategy 使用的数据版本；允许 Host 诊断发布顺序，不暴露 Strategy 对象。
    DataRevisionRef dataRevision;
    DataBindingRevision bindingRevision = 0;
    // 每次成功提交完整 View 事务后单调递增，用于拒绝陈旧补偿。
    std::uint64_t revision = 0;
    // 仅用于 Host 私有完成门禁；不进入公开展示 DTO，也不成为可写状态。
    bool isPresentationPending = false;
    bool hasPresentationFailed = false;
};

// Session 级命令只承载数据坐标与跨视图联动状态，不包含任一 View 的展示参数。
struct AppSessionUpdate final {
    std::optional<std::array<double, 3>> spacing;
    std::optional<std::array<double, 3>> cursorWorld;
    AppCursorAxis cursorAxis = AppCursorAxis::Free;
};

class AppSessionPort {
public:
    virtual ~AppSessionPort() = default;
    virtual bool SetPrimaryData(
        const DataRevisionRef& dataRevision,
        DataBindingRevision expectedBindingRevision) = 0;
    virtual bool SendSessionUpdate(
        const AppSessionUpdate& update) = 0;
};

class AppViewPort {
public:
    virtual ~AppViewPort() = default;

    virtual bool SetViewConfig(const PreInitConfig& config) = 0;
    virtual bool SendViewUpdate(const AppViewUpdate& update) = 0;
    // 仅在 expectedRevision 仍为当前版本时恢复完整值快照。
    virtual bool SetViewState(
        const AppViewState& state,
        std::uint64_t expectedRevision) = 0;
    virtual AppViewState GetViewState() const = 0;
    // draw 完成阶段只读取有界标尺值，避免为标尺复制整组传输函数。
    // 未提供标尺的内部 View 实现返回 NoData。
    virtual RulerState GetRulerState() const { return {}; }
};

class AppFeaturePort {
public:
    virtual ~AppFeaturePort() = default;

    virtual bool SetFeatureActive(
        const FeatureSource& source,
        bool isActive) = 0;
};

// Host 组合根只编排候选数据事务，不取得 AppRuntime 或 Strategy identity。
class AppDataStagePort {
public:
    virtual ~AppDataStagePort() = default;
    // 空输入准备只验证 owner/事务状态，不改变可见对象；提交后释放该实体的显示。
    virtual bool GetCanClearRenderInput() const { return false; }
    virtual bool ClearRenderInput(const DataEntityId&) noexcept { return false; }
    // Existing image participants remain source-compatible and reject mesh
    // explicitly until they implement the generic candidate protocol.
    virtual DataStageStatus StartRenderInputStage(const VtkRenderInputSnapshot& input,std::uint64_t revision) {
        return input&&input->imageView?StartDataStage(input->imageView,revision):DataStageStatus::Failed;
    }
    virtual DataStageStatus StartRenderInputStage(const VtkRenderInputSnapshot& input,std::uint64_t revision,
        const std::optional<RenderEffectChange>& effect) {
        return effect?DataStageStatus::Failed:StartRenderInputStage(input,revision);
    }
    virtual DataStageStatus SetRenderInputStageReady(const VtkRenderInputSnapshot& input,std::uint64_t revision) {
        return input&&input->imageView?SetDataStageReady(input->imageView,revision):DataStageStatus::Failed;
    }
    virtual bool SetRenderInputViewStage(const VtkRenderInputSnapshot& input,std::uint64_t revision) {
        return input&&input->imageView&&SetViewStage(input->imageView,revision);
    }

    virtual DataStageStatus StartDataStage(
        const VtkImageGridSnapshot& snapshot,
        std::uint64_t transactionRevision) = 0;
    virtual DataStageStatus SetDataStageReady(
        const VtkImageGridSnapshot& snapshot,
        std::uint64_t transactionRevision) = 0;
    virtual DataStageStatus GetDataStageStatus(
        std::uint64_t transactionRevision) const = 0;
    virtual RenderEffectFailure GetDataStageFailure(std::uint64_t) const {return RenderEffectFailure::None;}
    virtual bool SetViewStage(
        const VtkImageGridSnapshot& snapshot,
        std::uint64_t transactionRevision) = 0;
    virtual bool ResetViewStage(
        std::uint64_t transactionRevision) = 0;
    virtual bool ClearDataStage(
        std::uint64_t transactionRevision) = 0;
    virtual void SetDataStageComplete(
        std::uint64_t transactionRevision) noexcept = 0;
};

struct AppPorts final {
    std::shared_ptr<AppDataPort> data;
    std::shared_ptr<AppViewPort> view;
    std::shared_ptr<AppSessionPort> session;
    std::shared_ptr<AppFeaturePort> feature;
};
