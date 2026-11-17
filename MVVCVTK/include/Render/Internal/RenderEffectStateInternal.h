#pragma once

#include "Render/Contracts/RenderEffect.h"
#include "Render/Contracts/VisualStrategy.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Source-only effect state/completion surface. The public RenderEffect types
// stay untouched in B1 and are bridged in B2/B4.
namespace RenderInternal {

enum class EffectStatus : std::uint8_t { Idle, Staged, Ready, Failed, Committed };

struct EffectState final {
    EffectStatus status = EffectStatus::Idle;
    RenderEffectFailure failureReason = RenderEffectFailure::None;
    std::string message;
    std::uint64_t stagedRevision = 0;
    std::uint64_t activeRevision = 0;
    std::uint64_t renderedRevision = 0;
    bool isRenderPending = false;
};

struct FrameOutcome final {
    std::uint64_t frameId = 0;
    bool isSucceeded = false;
    bool isPresented = false;
};

class FrameCompletionPort {
public:
    virtual ~FrameCompletionPort() = default;
    virtual bool Queue(std::function<void(FrameOutcome)>) = 0;
    virtual void BeginRetire() noexcept = 0;
};

class EffectStateProvider {
public:
    virtual ~EffectStateProvider() = default;
    virtual EffectState GetEffectStateInternal() const = 0;
};

class EffectInternal {
public:
    virtual ~EffectInternal() = default;
    virtual std::shared_ptr<RenderEffectBinding> BuildEffectBindingInternal(
        const RenderEffectTarget& target, RenderBindingUse use,
        std::shared_ptr<FrameCompletionPort> completion) = 0;
};

// Source-only downcasts: B2 Phase 1 keeps the public RenderEffect contract as
// the entry point while migrated effects/bindings expose the internal state and
// completion surfaces for B4. Non-migrated implementations simply return null.
inline EffectStateProvider* GetEffectStateProvider(RenderEffectBinding& binding)
{
    return dynamic_cast<EffectStateProvider*>(&binding);
}

inline const EffectStateProvider* GetEffectStateProvider(
    const RenderEffectBinding& binding)
{
    return dynamic_cast<const EffectStateProvider*>(&binding);
}

inline EffectStateProvider* GetEffectStateProvider(AbstractVisualStrategy& strategy)
{
    return dynamic_cast<EffectStateProvider*>(&strategy);
}

inline const EffectStateProvider* GetEffectStateProvider(
    const AbstractVisualStrategy& strategy)
{
    return dynamic_cast<const EffectStateProvider*>(&strategy);
}

inline EffectInternal* GetEffectInternal(RenderEffect& effect)
{
    return dynamic_cast<EffectInternal*>(&effect);
}

} // namespace RenderInternal
