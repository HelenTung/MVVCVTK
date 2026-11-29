#pragma once

#include <vtkActor.h>
#include <vtkOpenGLActor.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkProperty.h>
#include <vtkShaderProperty.h>
#include <vtkSmartPointer.h>
#include <vtkViewport.h>
#ifndef GLAD_API_CALL_EXPORT
#define GLAD_API_CALL_EXPORT
#endif
#include <vtk_glad.h>

// 裁切控件的透视遍：与实线 actor 共用 mapper，在覆盖阶段只画被场景深度判定为
// “更远”的片元（GL_GREATER），并用屏幕空间片元丢弃形成虚线；可见段仍由实线
// actor 负责，前后关系不变。仅显示层使用，不读写裁切业务参数。
class CropXrayActor final : public vtkOpenGLActor {
public:
    static CropXrayActor* New()
    {
        auto* instance = new CropXrayActor;
        instance->InitializeObjectBase();
        return instance;
    }
    vtkTypeMacro(CropXrayActor, vtkOpenGLActor);

    bool enabled = true;
    vtkActor* source = nullptr;

    int RenderOpaqueGeometry(vtkViewport*) override { return 0; }
    int RenderTranslucentPolygonalGeometry(vtkViewport*) override { return 0; }
    int RenderOverlay(vtkViewport* viewport) override
    {
        if (!enabled || !source || !source->GetVisibility()) return 0;
        auto* window = vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        if (!window) return 0;
        auto* gl = window->GetState();
        vtkOpenGLState::ScopedglDepthFunc depthFunc(gl);
        vtkOpenGLState::ScopedglDepthMask depthMask(gl);
        vtkOpenGLState::ScopedglEnableDisable test(gl, GL_DEPTH_TEST);
        gl->vtkglEnable(GL_DEPTH_TEST);
        gl->vtkglDepthFunc(GL_GREATER);
        gl->vtkglDepthMask(GL_FALSE);
        return this->Superclass::RenderOpaqueGeometry(viewport);
    }
    // 覆盖阶段的 Superclass 绘制要求 actor 视为不透明；虚线由片元丢弃形成。
    static void ApplyDashStyle(vtkOpenGLActor* actor)
    {
        actor->GetProperty()->SetOpacity(1.0);
        auto shader = vtkSmartPointer<vtkShaderProperty>::New();
        shader->AddFragmentShaderReplacement("//VTK::Color::Impl", true,
            "//VTK::Color::Impl\n  if (fract((gl_FragCoord.x+gl_FragCoord.y)/12.0)>0.5) discard;\n", false);
        actor->SetShaderProperty(shader);
    }
};
