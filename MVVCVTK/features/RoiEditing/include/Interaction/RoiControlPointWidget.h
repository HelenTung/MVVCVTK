#pragma once
#include "Interaction/InputBindings.h"
#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

class vtkHandleWidget;
class vtkRenderer;
class vtkRenderWindowInteractor;

// ROI 三维控制点手柄（Feature 私有；所有方法仅在 owner thread 调用）。
// 控制点集合由 RoiEditingHostFeature::GetControlPoints 生成，以源坐标传入；
// 本类只负责显示、命中与手势，几何写回由 Callback 完成，不进公共 API。
class RoiControlPointWidget final {
public:
    enum class Phase : unsigned char { Started, Moved, Released, Cancelled };
    // point 已由 modelToWorld 反变换回源坐标；index 始终是真实控制点索引。
    // 返回 false 表示本帧被拒绝：手柄立即复位到上次接受的几何。
    using Callback = std::function<bool(Phase phase, std::size_t index,
        const std::array<double,3>& sourcePoint)>;
    static constexpr std::size_t kMaxControlPoints = 256;
    static constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);

    RoiControlPointWidget();
    ~RoiControlPointWidget();
    RoiControlPointWidget(const RoiControlPointWidget&) = delete;
    RoiControlPointWidget& operator=(const RoiControlPointWidget&) = delete;

    void SetContext(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer);
    // 返回 false：矩阵不可逆/非有限或点非有限；调用方保留 overlay 显示。
    // 控制点数超过 kMaxControlPoints 时按步长抽样可见手柄，回调仍报真实索引。
    bool SetGeometry(const std::vector<std::array<double,3>>& sourcePoints,
        const std::array<double,16>& modelToWorld);
    std::size_t GetHandleCount() const;
    // index 为真实控制点索引；kNoIndex 清除高亮。
    void SetActiveIndex(std::size_t index);
    bool SetEnabled(bool enabled);
    bool GetEnabled() const;

    bool GetInputAccepted(int x, int y) const;
    std::size_t GetPickedIndex(int x, int y) const;
    void StartGesture();
    void CancelGesture();
    void SetContextGate(std::function<bool()> gate);
    void SetCallback(Callback callback);
    void SetRenderCallback(std::function<void()> callback);
    void SetInputBindings(const std::vector<EffectiveBinding>& bindings);
    // 仅 Feature 私有集成与测试使用；不属于 SDK/公开头。
    vtkHandleWidget* GetHandle(std::size_t visibleIndex) const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
