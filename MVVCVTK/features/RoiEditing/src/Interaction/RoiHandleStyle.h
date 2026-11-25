#pragma once

#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkProperty.h>
#include <vtkViewport.h>
#include <vtk_glad.h>

#include <array>

namespace RoiHandleStyle {
// 2D 切片控制点按点大小（显示像素）直接绘制，保持既有切片样式。
inline constexpr float size2D = 12.f;

// 3D 控制点用屏幕空间加粗圆点（GL point size = 直径像素），不建球体网格：
// 核心点 + 外圈细暗边，避免大控件遮挡实际三维效果。
inline constexpr float pointSize3D = 6.0f;
inline constexpr float pointHaloSize3D = 8.0f;
// Box 中心平移点（Handle[6]）略小，以区分面手柄。
inline constexpr float centerPointSize3D = 5.5f;
inline constexpr float centerPointHaloSize3D = 7.5f;
// 激活/拖拽态放大。
inline constexpr float activePointSize3D = 8.0f;
inline constexpr float activePointHaloSize3D = 10.0f;

// 工业配色：柔和亮琥珀香槟金、柔和冰蓝、高饱和明青、深炭灰描边。
inline constexpr std::array<double, 3> normal{0.98, 0.83, 0.38};
inline constexpr std::array<double, 3> centerNormal{0.48, 0.78, 1.00};
inline constexpr std::array<double, 3> active{0.25, 0.94, 1.00};
inline constexpr std::array<double, 3> halo{0.10, 0.12, 0.16};

// 点材质统一设置颜色、屏幕像素直径、球状点与无光照，保证抗锯齿圆点不被场景灯光染灰。
inline void ApplyPointMaterial(vtkProperty* property, float pointSize,
    const std::array<double, 3>& colour)
{
    if (!property) return;
    property->SetColor(colour[0], colour[1], colour[2]);
    property->SetPointSize(pointSize);
    property->SetRenderPointsAsSpheres(true);
    property->LightingOff();
}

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
