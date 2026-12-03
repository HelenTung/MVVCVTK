#include "Render/Support/BaseVisualStrategy.h"

#include "Data/ImageProcessor.h"
#include "Render/Internal/RenderEffectStateInternal.h"
#include "Render/Support/RenderFrameLifetime.h"

#include <vtkMatrix4x4.h>
#include <vtkProp3D.h>

#include <algorithm>
#include <atomic>
#include <utility>

namespace {
// Source-only D-05 adapter: one port per binding, fed by the renderer's frame
// lifetime. The legacy queueFrameCompletion hook and the internal
// EffectInternal entry share this same queue. BeginRetire only stops accepting
// new uses; uses already accepted before the fence are still closed by the
// fence callback, which also releases their resources.
class FrameLifetimeCompletionPort final
    : public RenderInternal::FrameCompletionPort
{
public:
    FrameLifetimeCompletionPort(
        std::weak_ptr<RenderFrameLifetime> frames,
        std::shared_ptr<std::atomic<bool>> isCandidate) noexcept
        : m_frames(std::move(frames))
        , m_isCandidate(std::move(isCandidate))
    {
    }

    bool Queue(std::function<void(RenderInternal::FrameOutcome)> callback) override
    {
        if (!callback || m_isRetired.load(std::memory_order_relaxed)) return false;
        const auto frames = m_frames.lock();
        if (!frames) return false;
        const bool isCandidate = m_isCandidate
            && m_isCandidate->load(std::memory_order_relaxed);
        try {
            return frames->QueueCompletion(
                [callback = std::move(callback), isCandidate](
                    RenderInternal::FrameOutcome outcome) {
                    // Candidate/back-buffer validation reports isPresented=false
                    // even when the window swapped this frame.
                    if (isCandidate) outcome.isPresented = false;
                    callback(std::move(outcome));
                });
        }
        catch (...) {
            return false;
        }
    }

    void BeginRetire() noexcept override
    {
        m_isRetired.store(true, std::memory_order_relaxed);
    }

private:
    std::weak_ptr<RenderFrameLifetime> m_frames;
    std::shared_ptr<std::atomic<bool>> m_isCandidate;
    std::atomic<bool> m_isRetired{ false };
};

} // namespace

void BaseVisualStrategy::AttachProp(
    vtkSmartPointer<vtkProp> prop)
{
    if (prop) m_managedProps.push_back(std::move(prop));
}

RenderEffectTarget
BaseVisualStrategy::GetRenderEffectTarget() const
{
    return {};
}

void BaseVisualStrategy::SetEffectBinding(
    RenderEffectBinding*)
{
}

bool BaseVisualStrategy::CreateRenderBinding()
{
    auto effect = m_renderEffect.lock();
    if (!effect || !m_effectRenderer) return false;
    auto target = GetRenderEffectTarget();
    target.inputStamp = m_renderInputStamp;
    auto isCandidate = std::make_shared<std::atomic<bool>>(
        m_bindingUse == RenderBindingUse::Candidate);
    auto completion = std::make_shared<FrameLifetimeCompletionPort>(
        m_frameLifetime, isCandidate);
    if (target.targetKind == RenderTargetKind::Unknown
        || !target.mapper || !target.shaderProperty) {
        completion->BeginRetire();
        return false;
    }
    std::shared_ptr<RenderEffectBinding> binding;
    auto* internal = RenderInternal::GetEffectInternal(*effect);
    if (!internal) {
        completion->BeginRetire();
        return false;
    }
    binding = internal->BuildEffectBindingInternal(
        target, m_bindingUse, completion);
    if (!binding
        || !binding->SetRenderInput(m_renderInputStamp)
        || !binding->SetLocalToInput(target.localToInput)) {
        completion->BeginRetire();
        return false;
    }
    SetEffectBinding(binding.get());
    m_renderBinding = std::move(binding);
    m_completion = std::move(completion);
    m_completionIsCandidate = std::move(isCandidate);
    return true;
}

void BaseVisualStrategy::ClearRenderBinding()
{
    if (m_renderBinding) {
        // This is binding teardown, not the normal per-frame OnRenderStop. The
        // final frame use may still be admitted here; retire afterwards so the
        // renderer fence remains the only owner that closes accepted uses.
        (void)m_renderBinding->OnRenderStop();
    }
    if (m_completion) {
        m_completion->BeginRetire();
        m_completion.reset();
    }
    m_completionIsCandidate.reset();
    SetEffectBinding(nullptr);
    m_renderBinding.reset();
}

bool BaseVisualStrategy::SetEffectLocalToInput(
    const std::array<double, 16>& localToInput)
{
    return !m_renderBinding
        || m_renderBinding->SetLocalToInput(localToInput);
}

void BaseVisualStrategy::Set3DPropsTransform(
    const std::array<double, 16>& modelToWorld)
{
    for (const auto& prop : m_managedProps) {
        auto* prop3D = vtkProp3D::SafeDownCast(prop);
        if (!prop3D) continue;
        auto* matrix = prop3D->GetUserMatrix();
        if (matrix) {
            matrix->DeepCopy(modelToWorld.data());
            continue;
        }
        auto nextMatrix = vtkSmartPointer<vtkMatrix4x4>::New();
        nextMatrix->DeepCopy(modelToWorld.data());
        prop3D->SetUserMatrix(nextMatrix);
    }
}

vtkAlgorithmOutput* BaseVisualStrategy::GetScaledOutputPort(
    vtkImageData* input,
    const double dimensionRatio)
{
    if (!input) return nullptr;
    m_resampleFilter = ImageProcessor::CreateScaledImage(
        input, dimensionRatio);
    return m_resampleFilter
        ? m_resampleFilter->GetOutputPort() : nullptr;
}

void BaseVisualStrategy::ClampImageBounds(
    int& x,
    int& y,
    int& z,
    const int dims[3])
{
    if (!dims) return;
    x = std::max(0, std::min(x, dims[0] - 1));
    y = std::max(0, std::min(y, dims[1] - 1));
    z = std::max(0, std::min(z, dims[2] - 1));
}

BaseVisualStrategy::~BaseVisualStrategy()
{
    ClearRenderBinding();
}

bool BaseVisualStrategy::SetProductCommit()
{
    return true;
}

RenderTransitionState
BaseVisualStrategy::GetTransitionState() const
{
    return {};
}

bool BaseVisualStrategy::AttachRenderEffect(
    std::shared_ptr<RenderEffect> effect,
    const RenderBindingUse bindingUse)
{
    if (!effect || !m_renderEffect.expired()) return false;
    m_renderEffect = effect;
    m_bindingUse = bindingUse;
    if (!m_effectRenderer) return true;
    if (CreateRenderBinding()) return true;
    m_renderEffect.reset();
    return false;
}

bool BaseVisualStrategy::DetachRenderEffect(
    const RenderEffect* effect)
{
    const auto currentEffect = m_renderEffect.lock();
    if (!effect || currentEffect.get() != effect) return false;
    ClearRenderBinding();
    m_renderEffect.reset();
    return true;
}

bool BaseVisualStrategy::SetRenderInputStamp(
    const RenderInputStamp inputStamp)
{
    if (m_renderInputStamp == inputStamp) return true;
    if (m_renderBinding
        && !m_renderBinding->SetRenderInput(inputStamp)) {
        return false;
    }
    m_renderInputStamp = inputStamp;
    return true;
}

RenderInputStamp
BaseVisualStrategy::GetRenderInputStamp() const
{
    return m_renderInputStamp;
}

bool BaseVisualStrategy::SetRenderEffectUse(
    const RenderBindingUse bindingUse)
{
    if (m_bindingUse == bindingUse) return true;
    if (m_renderBinding
        && !m_renderBinding->SetBindingUse(bindingUse)) {
        return false;
    }
    m_bindingUse = bindingUse;
    // Keep the completion policy in step with late Current/Candidate switches.
    if (m_completionIsCandidate) {
        m_completionIsCandidate->store(
            bindingUse == RenderBindingUse::Candidate,
            std::memory_order_relaxed);
    }
    return true;
}

RenderBindingUse BaseVisualStrategy::GetRenderEffectUse() const
{
    return m_bindingUse;
}

RenderInternal::EffectState
BaseVisualStrategy::GetEffectStateInternal() const
{
    if (m_renderBinding) {
        if (auto* provider =
                RenderInternal::GetEffectStateProvider(*m_renderBinding)) {
            return provider->GetEffectStateInternal();
        }
    }
    RenderInternal::EffectState state;
    state.status = RenderInternal::EffectStatus::Failed;
    state.failureReason = RenderEffectFailure::Unsupported;
    state.message =
        "The current visual strategy has no render-effect binding.";
    return state;
}

bool BaseVisualStrategy::SetRenderEffectCommit(
    const std::uint64_t revision)
{
    return m_renderBinding
        && m_renderBinding->SetEffectCommit(revision);
}

bool BaseVisualStrategy::ClearRenderEffectStage(
    const std::uint64_t revision)
{
    return !m_renderBinding
        || m_renderBinding->ClearEffectStage(revision);
}

void BaseVisualStrategy::AttachRenderer(
    vtkSmartPointer<vtkRenderer> renderer)
{
    if (!renderer) return;
    if (m_effectRenderer
        && m_effectRenderer.GetPointer()
            != renderer.GetPointer()) {
        ClearRenderBinding();
        for (const auto& prop : m_managedProps) {
            m_effectRenderer->RemoveViewProp(prop);
        }
    }
    for (const auto& prop : m_managedProps) {
        renderer->AddViewProp(prop);
    }
    m_effectRenderer = renderer;
    m_frameLifetime=RenderFrameLifetime::Create(renderer);
    if (!m_renderEffect.expired() && !m_renderBinding) {
        (void)CreateRenderBinding();
    }
}

void BaseVisualStrategy::DetachRendererForStage(vtkSmartPointer<vtkRenderer> renderer)
{
    if (!renderer) return;
    for (const auto& prop:m_managedProps) renderer->RemoveViewProp(prop);
}

void BaseVisualStrategy::DetachRenderer(
    vtkSmartPointer<vtkRenderer> renderer)
{
    if (!renderer) return;
    if (m_effectRenderer.GetPointer()
        == renderer.GetPointer()) {
        ClearRenderBinding();
        m_effectRenderer = nullptr;
        m_frameLifetime.reset();
    }
    for (const auto& prop : m_managedProps) {
        renderer->RemoveViewProp(prop);
    }
}
