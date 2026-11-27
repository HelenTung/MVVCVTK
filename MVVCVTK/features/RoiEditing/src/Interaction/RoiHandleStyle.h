#pragma once

#include "Interaction/RoiEditingTheme.h"

#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkProperty.h>
#include <vtkViewport.h>
#include <vtk_glad.h>

#include <array>

namespace RoiHandleStyle {
// 2D 切片控制点与 3D 共用两遍绘制：深炭灰细描边外环 + 抗锯齿球状彩色核心点。
// 视觉层级（工业 CAD 惯例）：边中点 > 角点 > 中心；激活/拖拽态统一放大并转高饱和明青。
// 点径均为屏幕像素（GL point size = 直径），不建球体网格、不改变拾取半径。
inline constexpr float edge2DCoreSize = 5.5f;
inline constexpr float edge2DHaloSize = 7.5f;
inline constexpr float corner2DCoreSize = 4.9f;
inline constexpr float corner2DHaloSize = 6.9f;
inline constexpr float center2DCoreSize = 4.5f;
inline constexpr float center2DHaloSize = 6.5f;
inline constexpr float active2DCoreSize = 7.5f;
inline constexpr float active2DHaloSize = 9.5f;
inline constexpr float active2DCornerCoreSize = 6.9f;
inline constexpr float active2DCornerHaloSize = 8.9f;
inline constexpr float active2DCenterCoreSize = 6.5f;
inline constexpr float active2DCenterHaloSize = 8.5f;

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

// 统一色板：全部由 InteractionTheme 派生，不再维护第二套字面色。
inline constexpr RoiEditingInternal::ThemePalette theme =
    RoiEditingInternal::GetThemePalette();
inline constexpr std::array<double, 3> normal = theme.handle;
inline constexpr std::array<double, 3> cornerNormal = theme.handleCorner;
inline constexpr std::array<double, 3> centerNormal = theme.handleCenter;
inline constexpr std::array<double, 3> active = theme.handleActive;
inline constexpr std::array<double, 3> halo = theme.handleHalo;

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
