#pragma once

#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkViewport.h>
#include <vtk_glad.h>

#include <array>

namespace RoiHandleStyle {
inline constexpr std::array<double, 3> normal{1.0, .82, .21};
inline constexpr std::array<double, 3> active{.25, 1.0, 1.0};
inline constexpr float size = 12.f;

template<class Draw>
int RenderOnTop(vtkViewport* viewport, Draw draw)
{
    auto* window = vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
    if (!window) return 0;
    auto* state = window->GetState();
    vtkOpenGLState::ScopedglDepthMask depthMask(state);
    vtkOpenGLState::ScopedglEnableDisable depthTest(state, GL_DEPTH_TEST);
    state->vtkglDepthMask(GL_FALSE);
    state->vtkglDisable(GL_DEPTH_TEST);
    return draw();
}
}
