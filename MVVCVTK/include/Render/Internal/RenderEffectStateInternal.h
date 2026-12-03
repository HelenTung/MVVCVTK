#pragma once

#include "Render/Contracts/RenderEffect.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

enum class RenderEffectFailure {
    None,
    Unsupported,
    InputMismatch,
    ContextLost,
    CompileFailed,
    TextureFailed,
    PrecisionNotMet,
    ResourceLimit
};

// Conditional replacement carried by one data transaction. Null replacement
// removes the effect; null expected requires a view with no current effect.
struct RenderEffectChange final {
    std::shared_ptr<RenderEffect> expected;
    std::shared_ptr<RenderEffect> replacement;
    bool operator==(const RenderEffectChange& other) const noexcept {
        return expected==other.expected&&replacement==other.replacement;
    }
    bool operator!=(const RenderEffectChange& other) const noexcept {return !(*this==other);}
};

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

// Picks follow the predicate of the last presented effect for this input.
class PickVisibility {
public:
    virtual ~PickVisibility() = default;
    virtual bool GetPointVisible(RenderInputStamp input, const std::array<double, 3>& point) const = 0;
};

inline EffectStateProvider* GetEffectStateProvider(RenderEffectBinding& binding)
{
    return dynamic_cast<EffectStateProvider*>(&binding);
}

inline const EffectStateProvider* GetEffectStateProvider(
    const RenderEffectBinding& binding)
{
    return dynamic_cast<const EffectStateProvider*>(&binding);
}

inline EffectInternal* GetEffectInternal(RenderEffect& effect)
{
    return dynamic_cast<EffectInternal*>(&effect);
}

} // namespace RenderInternal
