#pragma once

#include "Render/Contracts/VisualStrategy.h"
#include "Render/Internal/RenderEffectStateInternal.h"
#include <memory>

// Source-only test helper: the public GetRenderEffectState surface is removed in
// B4/D-05. Tests read the strategy's internal provider without static_cast.
inline RenderInternal::EffectState GetInternalEffectState(
    const AbstractVisualStrategy* strategy)
{
    if (!strategy) return {};
    const auto* provider =
        dynamic_cast<const RenderInternal::EffectStateProvider*>(strategy);
    return provider ? provider->GetEffectStateInternal()
                    : RenderInternal::EffectState{};
}

inline RenderInternal::EffectState GetInternalEffectState(
    const AbstractVisualStrategy& strategy)
{
    return GetInternalEffectState(&strategy);
}

template <typename T>
inline RenderInternal::EffectState GetInternalEffectState(
    const std::shared_ptr<T>& strategy)
{
    return GetInternalEffectState(strategy.get());
}
