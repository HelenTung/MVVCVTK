#pragma once
#include "RoiSparseProjectionGeometry.h"
#include <vtkSmartPointer.h>
#include <array>
#include <functional>
#include <memory>

class vtkProp;class vtkRenderer;
namespace RoiSparseProjection {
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
    // Registers an auxiliary draw only in the current open frame. The returned
    // closure owns no Layer/overlay; its snapshot pins the real slice arrays.
    std::function<bool(std::shared_ptr<const void>)> GetAuxiliaryFramePin()const;
    RoiError GetError()const noexcept;
    bool GetPending()const noexcept;
    bool GetHasInput()const noexcept;
    bool GetNeedsRender()const noexcept;
    static void PollFrames();
private:
    class Impl;std::shared_ptr<Impl> m_impl;
};
} // namespace RoiSparseProjection
