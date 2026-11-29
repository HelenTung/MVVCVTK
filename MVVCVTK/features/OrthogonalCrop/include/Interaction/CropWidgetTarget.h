#pragma once

#include <vtkRenderer.h>
#include <vtkRendererCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>

inline bool IsCropWidgetTarget(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer)
{
    auto* window = interactor ? interactor->GetRenderWindow() : nullptr;
    return window && renderer && renderer->GetInteractive()
        && renderer->GetRenderWindow() == window
        && window->GetRenderers()->IsItemPresent(renderer);
}
