#pragma once
// Existing Host RenderEffect extension; no volume actor/mapper of its own.
#include "Data/DataPayloads.h"
#include "Host/RoiReadTypes.h"
#include "Render/Contracts/RenderEffect.h"
#include "Render/Internal/RenderEffectStateInternal.h"
#include "RoiSparseMaskStroke.h"
namespace RoiVolume {
// Private deterministic test gate; no installed API or production scheduler hook.
void SetPreparationObserverForTesting(std::function<void()>);
struct Input final {RoiReadSnapshot read;RoiPresentationSettings settings;};
// 体积显示调色板槽数：0=空，槽 k 对应 inputs[k-1]。uniform 数组避免额外采样器
// （附加 2D 采样器会与 VTK 自身的纹理单元冲突并让整帧绘制失败）。
constexpr std::size_t paletteSlotCount=64;
struct Product final {
    DataRevisionRef source;std::uint64_t version=0;
    std::array<int,3> size{1,1,1};std::array<float,16> sourceToTexture{};
    // 调色板索引逐体素 1 B（0=空，k+1=inputs[k]）；palette 保存原先 RGBA 纹理的
    // 量化值，着色结果与 4 B/voxel 相同。输入超过调色板容量时回退为 RGBA（isRgba），
    // 不限制参与体积显示的 ROI 数量。
    std::vector<std::uint8_t> mask;std::vector<std::uint8_t> rgba;bool isRgba=false;
    std::array<float,paletteSlotCount*4> palette{};
    DataSnapshot sourceData;std::vector<Input> inputs;std::shared_ptr<const void> readers;
    std::shared_ptr<RoiSparseProjection::BufferReservation> buffers;
};
std::shared_ptr<const Product> Prepare(const DataSnapshot&,const std::vector<Input>&,
    std::shared_ptr<const void>,std::uint64_t,const std::function<void()>&);
class Effect final:public RenderEffect,public RenderInternal::EffectInternal {
public:
    Effect();~Effect() override;
    void SetProduct(std::shared_ptr<const Product>);
    RenderInternal::EffectState GetState()const;
    std::shared_ptr<RenderEffectBinding> BuildEffectBinding(const RenderEffectTarget&,RenderBindingUse) override;
    std::shared_ptr<RenderEffectBinding> BuildEffectBindingInternal(const RenderEffectTarget&,RenderBindingUse,
        std::shared_ptr<RenderInternal::FrameCompletionPort>) override;
private:class Impl;std::unique_ptr<Impl> m_impl;
};
}
