#pragma once

#include "AppStateEvents.h"
#include "AppTypes.h"
#include "App/Services/DataCommitTypes.h"
#include "Host/FeatureModelTransformPort.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

// 单个 AppRuntime 独占的展示状态；不同 View 不共享材质、TF、背景、窗宽窗位或显隐。
// owner-thread 更新通过 shadow/commit 关闭事务，中途失败不会暴露半状态。
class ViewPresentationState {
public:
    explicit ViewPresentationState(
        std::shared_ptr<IStateEventSink> eventSink = nullptr);
    ~ViewPresentationState();

    ViewPresentationState(const ViewPresentationState&) = delete;
    ViewPresentationState& operator=(const ViewPresentationState&) = delete;
    ViewPresentationState(ViewPresentationState&&) = delete;
    ViewPresentationState& operator=(ViewPresentationState&&) = delete;

    bool StartUpdate();
    bool SetUpdateCommit(
        bool isCommitted,
        UpdateFlags& pendingFlags);
    void SendUpdateFlags(UpdateFlags flags) noexcept;
    void SetPreInitConfig(const PreInitConfig& config);
    bool SetVolumeTransferFunction(
        const VolumeTransferFunction& function);
    bool SetAutoTransfer(
        const VolumeTransferFunction& function);
    bool ResetTransfer(
        const VolumeTransferFunction& function);
    VolumeTransferFunction GetVolumeTransferFunction() const;
    bool GetTransferAuto() const;
    void SetIsoValue(double value);
    double GetIsoValue() const;
    void SetMaterial(const MaterialParams& material);
    MaterialParams GetMaterial() const;
    void SetBackground(const BackgroundColor& background);
    BackgroundColor GetBackground() const;
    void SetWindowLevel(double windowWidth, double windowCenter);
    bool SetAutoWindowLevel(const WindowLevelParams& windowLevel);
    bool ResetWindowLevel(const WindowLevelParams& windowLevel,
        WindowFieldSource windowWidthSource,
        WindowFieldSource windowCenterSource);
    void SetWindowFieldSources(
        WindowFieldSource windowWidthSource,
        WindowFieldSource windowCenterSource);
    WindowFieldSource GetWindowWidthSource() const;
    WindowFieldSource GetWindowCenterSource() const;
    WindowLevelParams GetWindowLevel() const;
    WindowLevelMode GetWindowLevelMode() const;
    void SetElementVisible(uint32_t flagBit, bool isVisible);
    uint32_t GetVisibilityMask() const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

// 跨视图共享的交互状态门面；实现细节收口在 cpp，避免状态锁与比较策略扩散到调用方。
class SharedInteractionState {
public:
    explicit SharedInteractionState(
        std::shared_ptr<IStateEventSink> eventSink = nullptr);
    ~SharedInteractionState();

    SharedInteractionState(const SharedInteractionState&) = delete;
    SharedInteractionState& operator=(const SharedInteractionState&) = delete;
    SharedInteractionState(SharedInteractionState&&) = delete;
    SharedInteractionState& operator=(SharedInteractionState&&) = delete;

    void SetEventSink(std::shared_ptr<IStateEventSink> eventSink);
    // owner-thread View 补偿事务的事件屏障：事务期间暂缓所有通知，
    // 成功时合并 owner/external flags，失败时仅保留并发线程产生的 flags。
    bool StartViewUpdate();
    bool SetViewUpdateCommit(bool isCommitted);
    // 新事务路径先关闭屏障并取走 flags，再由调用方释放自身锁后广播。
    bool SetViewUpdateCommit(
        bool isCommitted,
        UpdateFlags& pendingFlags);
    void SendViewUpdateFlags(UpdateFlags flags) noexcept;
    LoadState GetFileLoadState() const;
    LoadState GetReloadLoadState() const;
    LoadState GetDataTrustedState() const;
    bool GetIsLoadActive() const;
    // 在同一锁区内检查并发布唯一 load 事务，避免 File/Reload 并发穿透状态检查。
    bool StartLoad(LoadEventKind loadEventKind);
    // 终态消费、任务构造失败或服务销毁兜底时释放对应事务；释放前不会开放下一次接纳。
    bool ResetLoad(LoadEventKind loadEventKind);
    bool SetFileDataReady(
        double rangeMin,
        double rangeMax,
        const std::array<double, 3>& spacing);
    bool SetReloadDataReady(
        double rangeMin,
        double rangeMax,
        const std::array<double, 3>& spacing);
    // 非 load 的数据版本替换：只广播结构刷新，不占用 File/Reload admission。
    bool SetImageDataReady(
        double rangeMin,
        double rangeMax,
        const std::array<double, 3>& spacing);
    // DataManager current 已最终发布后的无失败入口；一次锁内同步提交
    // data ref/binding revision/range/spacing/cursor/load state，锁外仅广播一个聚合事件。
    void SetDataReady(const DataReadyState& state) noexcept;
    // 非加载的绑定发布；不结束重入启动的 File/Reload，不覆盖更新的绑定状态。
    void SetImageDataReady(const DataReadyState& state) noexcept;
    void SetRenderDataReady(const DataReadyState& state) noexcept;
    DataRevisionRef GetDataRevision() const;
    DataBindingRevision GetDataBindingRevision() const;
    bool SetFileLoadFailed();
    bool SetReloadLoadFailed();
    void SetPreInitConfig(const PreInitConfig& config);
    bool SetModelMatrix(const std::array<double, 16>& modelToWorldMatrix);
    std::array<double, 16> GetModelMatrix() const;
    ModelTransformSnapshot GetTransformState() const;
    void SetTransformGeneration(std::uint64_t generation);
    std::optional<std::uint64_t> StartTransform(
        const std::string& owner, const ModelTransformSnapshot& expected);
    bool SetTransformPreview(const std::string& owner, std::uint64_t token,
        std::uint64_t sequence, const std::array<double, 16>& matrix,
        bool isCommit = false);
    bool StopTransform(const std::string& owner, std::uint64_t token);
    bool StartTransformFrame();
    bool GetTransformFrameValid() const;
    bool SetTransformFrameCommit() noexcept;
    // 提交帧只登记一次待刷新；由宿主在下一帧 collect 之前消费并广播 Transform。
    // 在提交帧末尾直接广播会让调用方紧随的 SendRender 先看到未消费的 dirty。
    bool ConsumeTransformRefresh();
    bool HasTransformRefreshPending() const;
    bool ClearTransformFrame() noexcept;
    bool GetTransformBusy() const;
    void SetScalarRange(double rangeMin, double rangeMax);
    std::array<double, 2> GetScalarRange() const;
    // 兼容既有调用方；新代码应使用与 SetScalarRange 对称的 GetScalarRange。
    std::array<double, 2> GetDataRange() const;
    bool SetVolumeTransferFunction(
        const VolumeTransferFunction& function);
    VolumeTransferFunction GetVolumeTransferFunction() const;
    void SetIsoValue(double value);
    double GetIsoValue() const;
    void SetMaterial(const MaterialParams& material);
    MaterialParams GetMaterial() const;
    void SetBackground(const BackgroundColor& background);
    BackgroundColor GetBackground() const;
    void SetSpacing(double spacingX, double spacingY, double spacingZ);
    // spacing 同时属于 DataManager 物理元信息与 Session 共享状态；
    // callback 返回已提交的数据身份，随后以原 primary 身份/Binding 做 CAS；
    // 空 optional 表示失败，无 primary 时以零身份的 ready state 表示纯状态成功；
    // 重入的数据写入会被拒绝，普通状态写线性化在最终数据提交之前，callback 不持锁。
    bool SetSpacingData(
        const std::array<double, 3>& spacing,
        const std::function<std::optional<DataReadyState>(
            const std::array<double, 3>&)>& setData);
    std::array<double, 3> GetSpacing() const;
    void SetWindowLevel(double windowWidth, double windowCenter);
    WindowLevelParams GetWindowLevel() const;
    bool SetInteracting(
        const InteractionSource& source,
        bool isInteracting);
    bool GetIsInteracting() const;
    void SetCursorWorld(double worldX, double worldY, double worldZ);
    void SetCursorRawWorld(double worldX, double worldY, double worldZ);
    std::array<double, 3> GetCursorRawWorld() const;
    void SetCursorAxis(int axis);
    int GetCursorAxis() const;
    std::array<double, 3> GetCursorWorld() const;
    void SetElementVisible(uint32_t flagBit, bool isVisible);
    uint32_t GetVisibilityMask() const;

private:
    friend class ViewPresentationState;

    bool SetAutoWindowLevel(const WindowLevelParams& windowLevel);
    bool SetAutoTransfer(
        const VolumeTransferFunction& function);
    bool ResetTransfer(
        const VolumeTransferFunction& function);
    bool ResetWindowLevel(const WindowLevelParams& windowLevel,
        WindowFieldSource windowWidthSource,
        WindowFieldSource windowCenterSource);
    void SetWindowFieldSources(
        WindowFieldSource windowWidthSource,
        WindowFieldSource windowCenterSource);
    WindowFieldSource GetWindowWidthSource() const;
    WindowFieldSource GetWindowCenterSource() const;
    bool GetTransferAuto() const;
    WindowLevelMode GetWindowLevelMode() const;

    class Impl;
    std::unique_ptr<Impl> m_impl;
};
