#pragma once

#include "Internal/CropPipelineTypes.h"
#include "Render/Contracts/RenderEffect.h"
#include "Render/Internal/RenderEffectStateInternal.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

class vtkObject;
class vtkRenderer;
class vtkShaderProperty;

// 每个 Strategy/context 独占一个 controller；公共接口只交换值对象，GL 资源只在 Render hook 内访问。
class CropShaderController final {
public:
    explicit CropShaderController(RenderTargetKind targetKind);
    ~CropShaderController();

    CropShaderController(const CropShaderController&) = delete;
    CropShaderController& operator=(const CropShaderController&) = delete;

    bool SetShaderTarget(vtkObject* mapper, vtkShaderProperty* shaderProperty);
    bool SetCropParams(CropShaderPayload payload);
    RenderInternal::EffectState GetState() const;
    bool SetCropCommit(std::uint64_t revision);
    bool GetCropCommitReady(std::uint64_t revision) const;
    bool SetCropComplete(std::uint64_t revision);
    bool ClearCropCommit(std::uint64_t revision);
    bool ClearCropStage(std::uint64_t revision);
    bool ClearCropParams();
    bool SetLocalToInput(
        const std::array<double, 16>& localToInput);
    void SetFrameCompletionPort(
        std::shared_ptr<RenderInternal::FrameCompletionPort> completion);
    CropNodeId GetRenderedNode() const;
    CropCoordinatePrecision GetCoordinatePrecision() const;
    CropPreviewPrecision GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const;
    bool GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const;
    bool StartRender(vtkRenderer* renderer,bool isCurrent=true);
    bool StopRender();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

// Feature 级效果根保存业务事务，只弱观察各 Strategy binding。
// GPU observer、texture 与 context 均由单目标 binding/controller 独占。
class CropShaderEffect final
    : public RenderEffect
    , public RenderInternal::EffectInternal
    , public RenderInternal::PickVisibility
    , public std::enable_shared_from_this<CropShaderEffect> {
public:
    CropShaderEffect();
    ~CropShaderEffect() override;

    CropShaderEffect(const CropShaderEffect&) = delete;
    CropShaderEffect& operator=(const CropShaderEffect&) = delete;

    bool SetCropParams(CropShaderPayload payload);
    RenderInternal::EffectState GetState() const;
    bool StartCropCommit(std::uint64_t revision);
    bool GetCropCommitReady(std::uint64_t revision) const;
    bool SetCropCommit(std::uint64_t revision);
    bool SetCropComplete(std::uint64_t revision);
    bool ClearCropCommit(std::uint64_t revision);
    bool ClearCropStage(std::uint64_t revision);
    bool ClearCropParams();

    CropNodeId GetRenderedNode() const;
    // 换源后新 binding 尚未提升为 Current、或仍绑定旧输入戳时，裁切暂存是
    // 瞬态失败而非终态。
    bool GetHasCurrentBindingsForInput(RenderInputStamp input) const;
    // 暂存后目标 binding 被换源替换：需要在新 binding 上重新暂存。
    bool GetStageReplaced() const;
    CropCoordinatePrecision GetCoordinatePrecision() const;
    CropPreviewPrecision GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const;
    bool GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const override;

    // 仅为 Host 候选 View 准备重放；当前 binding 继续显示旧已应用状态。
    bool SetSourcePreview(CropShaderPayload payload);
    void SetSourcePreviewComplete(std::uint64_t revision) noexcept;
    void ClearSourcePreview(std::uint64_t revision) noexcept;

    std::shared_ptr<RenderEffectBinding> BuildEffectBinding(
        const RenderEffectTarget& target,
        RenderBindingUse bindingUse) override;
    std::shared_ptr<RenderEffectBinding> BuildEffectBindingInternal(
        const RenderEffectTarget& target, RenderBindingUse bindingUse,
        std::shared_ptr<RenderInternal::FrameCompletionPort> completion) override;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
