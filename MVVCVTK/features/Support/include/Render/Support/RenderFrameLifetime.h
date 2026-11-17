#pragma once
#include "Render/Internal/RenderEffectStateInternal.h"
#include <functional>
#include <memory>

class vtkRenderer;
class vtkRenderWindow;

// Owner-thread, repository-internal shared support. The single implementation
// is compiled by Host; FeatureSupport exposes this header only in the build
// tree. One tracker per renderer, not a separate registry per consumer.
class RenderFrameLifetime final {
public:
    static std::shared_ptr<RenderFrameLifetime> Create(vtkRenderer* renderer);
    static bool PollAll();
    static bool GetHasPending(vtkRenderWindow* window);
    ~RenderFrameLifetime();
    bool QueueCompletion(
        std::function<void(RenderInternal::FrameOutcome)> callback);
private:
    class Impl;
    explicit RenderFrameLifetime(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
