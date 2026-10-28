#pragma once
// Existing Host RenderEffect extension; no volume actor/mapper of its own.
#include "Data/DataPayloads.h"
#include "Host/RoiReadTypes.h"
#include "Render/Contracts/RenderEffect.h"
#include "RoiSparseMaskStroke.h"
namespace RoiVolume {
// Private deterministic test gate; no installed API or production scheduler hook.
void SetPreparationObserverForTesting(std::function<void()>);
struct Input final {RoiReadSnapshot read;RoiPresentationSettings settings;};
struct Product final {
    DataRevisionRef source;std::uint64_t version=0;
    std::array<int,3> size{1,1,1};std::array<float,16> sourceToTexture{};
    std::vector<std::uint8_t> rgba;
    DataSnapshot sourceData;std::vector<Input> inputs;std::shared_ptr<const void> readers;
    std::shared_ptr<RoiSparseProjection::BufferReservation> buffers;
};
std::shared_ptr<const Product> Prepare(const DataSnapshot&,const std::vector<Input>&,
    std::shared_ptr<const void>,std::uint64_t,const std::function<void()>&);
class Effect final:public RenderEffect {
public:
    Effect();~Effect() override;
    void SetProduct(std::shared_ptr<const Product>);
    RenderEffectState GetState()const;
    std::shared_ptr<RenderEffectBinding> BuildEffectBinding(const RenderEffectTarget&,RenderBindingUse) override;
private:class Impl;std::unique_ptr<Impl> m_impl;
};
}
