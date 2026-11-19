#pragma once
#include "RoiSparseProjectionGeometry.h"
#include <vtkSmartPointer.h>
#include <array>
#include <functional>
#include <memory>
#include <atomic>
#include <chrono>
#include <optional>

class vtkProp;class vtkRenderer;
namespace RoiSparseProjection {
inline constexpr vtkIdType denseProjectionFaceCount=500000;
struct PreparedCaps final {
    std::array<std::shared_ptr<const PlaneCap>,2> planes;
    std::shared_ptr<BufferReservation> projectedBuffers;
    vtkSmartPointer<vtkPolyData> projectedTriangles;
    std::size_t projectedBytes=0;
    bool frustumChecked=false,frustumExcluded=false;
};
struct CapWork final {
    // One lifetime per binding/geometry, not per camera. Camera changes only
    // replace this owner's queued work; they never cancel its running work.
    std::shared_ptr<std::atomic<bool>> lifetime;
    std::uint64_t serial=0;
    std::function<std::shared_ptr<const PreparedCaps>(const std::function<void()>&)> prepare;
    std::function<void(std::shared_ptr<const PreparedCaps>,RoiError)> publish;
};
// Private deterministic worker evidence. Captured on the calling owner thread
// when a request is made; an empty observer adds no worker callback or state.
// No installed header, Feature/public API or production scheduler dependency.
// Deterministic camera-settling evidence. GPU fences always use the real owner context.
struct ProjectionDemandProbe final {
    std::size_t settleChecks=0, settleDeferrals=0, transferChecks=0, waitingRenderRequests=0;
    std::size_t samples=0, asyncReadbacks=0, presentations=0, maximumFaces=0;
};
// The caller owns the probe and installs it on the render owner thread only.
void SetProjectionDemandProbeForTesting(ProjectionDemandProbe*) noexcept;
void SetProjectionTimeForTesting(std::optional<std::chrono::steady_clock::time_point>);
void SetCapPreparationObserverForTesting(std::function<void(std::uint64_t,std::uint64_t)>);
struct CapProjectionLayout final {std::size_t points=0,cells=0,connections=0,offsets=0,bytes=0;};
// Actual AllocateEstimate array upper bounds, including its one offset
// sentinel even for zero cells. Calculation performs no native allocation.
CapProjectionLayout GetCapProjectionLayout(std::size_t inputTriangles);
// One layer per ROI/view; the rendering target is shared by all layers bound to
// the same renderer on its owner thread. No public SDK or Host extension.
class Layer final {
public:
    Layer();~Layer();
    vtkSmartPointer<vtkProp> GetOwnedProp()const;
    void Bind(vtkRenderer*);
    void Unbind()noexcept;
    void SetInput(GeometrySnapshot,const std::array<double,16>& modelToWorld,
        const std::array<double,3>& colour,bool visible);
    void SetNotifier(std::function<void()>);
    void SetCapScheduler(std::function<void(CapWork)>);
    void SetMaskScheduler(std::function<void(CapWork)>);
    // Post a future owner tick without requesting a main view render.
    void SetWakeScheduler(std::function<void(std::chrono::steady_clock::time_point)>);
    // Registers an auxiliary draw only in the current open frame. The returned
    // closure owns no Layer/overlay; its snapshot pins the real slice arrays.
    std::function<bool(std::shared_ptr<const void>)> GetAuxiliaryFramePin()const;
    RoiError GetError()const noexcept;
    bool GetPending()const noexcept;
    bool GetHasInput()const noexcept;
    bool GetNeedsRender()const noexcept;
    bool GetCapWaiting()const noexcept;
    bool GetUsesFeedback()const noexcept;
    static void PollFrames();
private:
    class Impl;std::shared_ptr<Impl> m_impl;
};
} // namespace RoiSparseProjection
