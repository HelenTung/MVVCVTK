#pragma once

#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkRenderer.h>

namespace InteractionInternal {

inline bool IsPickViewportReady(vtkRenderer* renderer)
{
    auto* window = renderer ? renderer->GetRenderWindow() : nullptr;
    if (!window) return false;
    const auto* size = renderer->GetSize();
    if (!size || size[0] <= 0 || size[1] <= 0) return false;
    if (auto* generic = vtkGenericOpenGLRenderWindow::SafeDownCast(window)) {
        return generic->GetReadyForRendering();
    }
    // Native hardware picking needs a context from a completed window setup.
    return window->GetGenericContext() != nullptr;
}

} // namespace InteractionInternal
