#pragma once

#include "Data/DataGraphTypes.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class vtkObject;
class vtkRenderer;
class vtkShaderProperty;

// 渲染输入只引用确定数据修订；Presentation revision 仍使用独立时钟。
struct RenderInputStamp final {
    DataRevisionRef dataRevision;
};

inline bool operator==(
    const RenderInputStamp& left,
    const RenderInputStamp& right) noexcept
{
    return left.dataRevision == right.dataRevision;
}

inline bool operator!=(
    const RenderInputStamp& left,
    const RenderInputStamp& right) noexcept
{
    return !(left == right);
}

enum class RenderTargetKind {
    Unknown,
    Volume,
    PolyData,
    Slice
};

enum class RenderBindingUse {
    Current,
    Candidate
};

// Deprecated (B4 removal): use RenderInternal::EffectStatus.
enum class RenderEffectStatus {
    Idle,
    Staged,
    Ready,
    Failed,
    Committed
};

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

// Deprecated (B4 removal): use RenderInternal::EffectState.
struct RenderEffectState final {
    RenderEffectStatus status = RenderEffectStatus::Idle;
    RenderEffectFailure failureReason = RenderEffectFailure::None;
    std::uint64_t stagedRevision = 0;
    std::uint64_t activeRevision = 0;
    std::string message;
    std::uint64_t renderedRevision = 0;
    bool isRenderPending = false;
};

// Deprecated (B4 removal): use RenderInternal::FrameOutcome.
struct RenderFrameOutcome final {
    std::uint64_t frameId = 0;
    bool isSucceeded = false;
    bool isPresented = false;
};

struct RenderEffectTarget final {
    RenderTargetKind targetKind = RenderTargetKind::Unknown;
    vtkObject* mapper = nullptr;
    vtkShaderProperty* shaderProperty = nullptr;
    RenderInputStamp inputStamp;
    std::array<double, 16> localToInput = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    };
    // Accepted completions run once after the real window frame and GPU fence.
    // Candidate/back-buffer validation reports isPresented=false.
    // B2 Phase 1 deprecated; removal in B4.
    std::function<bool(std::function<void(RenderFrameOutcome)>)> queueFrameCompletion;
};

// 一个 binding 只服务一个 mapper/context。context 或 window 替换时，
// Strategy 必须先停止并销毁旧 binding，再用新 target 构造全新 binding。
class RenderEffectBinding {
public:
    virtual ~RenderEffectBinding() = default;

    virtual RenderInputStamp GetInputStamp() const = 0;
    virtual RenderBindingUse GetBindingUse() const = 0;
    // B2 Phase 1 deprecated; removal in B4.
    virtual RenderEffectState GetEffectState() const = 0;
    virtual bool SetBindingUse(RenderBindingUse bindingUse) = 0;
    virtual bool SetEffectCommit(std::uint64_t revision) = 0;
    virtual bool ClearEffectStage(std::uint64_t revision) = 0;
    virtual bool ResetEffect() = 0;
    virtual bool SetLocalToInput(
        const std::array<double, 16>& localToInput) = 0;
    virtual bool SetRenderInput(RenderInputStamp inputStamp) = 0;
    virtual bool OnRenderStart(vtkRenderer* renderer) = 0;
    virtual bool OnRenderStop() = 0;
};

// Feature 级 effect root 只负责按目标创建 binding；具体业务参数和事务
// 留在 Feature 自己的派生类型中，主体 Render 不认识任何可选 Feature。
class RenderEffect {
public:
    virtual ~RenderEffect() = default;
    // Business picks follow the last presented predicate for this input.
    // A temporarily unproven/mixed preview may reject a pick until rendered.
    virtual bool GetPointVisible(RenderInputStamp,const std::array<double,3>&) const { return true; }

    virtual std::shared_ptr<RenderEffectBinding> BuildEffectBinding(
        const RenderEffectTarget& target,
        RenderBindingUse bindingUse) = 0;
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
