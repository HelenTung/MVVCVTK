#pragma once

#include "Render/CropXrayActor.h"
#include <vtkBoxRepresentation.h>
#include <vtkImplicitPlaneRepresentation.h>
#include <vtkPolyDataMapper.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>
#include <array>

// 裁切 Box/Plane 控件的两遍绘制：在 stock representation 的轮廓与手柄 actor 上
// 挂共用 mapper 的透视 actor（GL_GREATER + 屏幕空间虚线），可见段仍由 stock actor
// 负责；不改 widget 交互、裁切参数与几何。
namespace CropWidgetXray {

inline void CopyTransform(vtkActor* source, vtkActor* twin)
{
    if (!source || !twin) return;
    twin->SetUserMatrix(source->GetUserMatrix());
    twin->SetPosition(source->GetPosition());
    twin->SetOrientation(source->GetOrientation());
    twin->SetScale(source->GetScale());
}

class BoxRepresentation final : public vtkBoxRepresentation {
public:
    static BoxRepresentation* New()
    {
        auto* instance = new BoxRepresentation;
        instance->InitializeObjectBase();
        return instance;
    }
    vtkTypeMacro(BoxRepresentation, vtkBoxRepresentation);

    BoxRepresentation()
    {
        m_xrayOutline = vtkSmartPointer<CropXrayActor>::New();
        m_xrayOutline->SetMapper(this->OutlineMapper);m_xrayOutline->PickableOff();
        CropXrayActor::ApplyDashStyle(m_xrayOutline);
        for (int i = 0; i < 6; ++i) {
            m_xrayHandles[i] = vtkSmartPointer<CropXrayActor>::New();
            m_xrayHandles[i]->SetMapper(this->HandleMapper[i]);m_xrayHandles[i]->PickableOff();
            CropXrayActor::ApplyDashStyle(m_xrayHandles[i]);
        }
    }
    void SetRenderer(vtkRenderer* renderer) override
    {
        if (renderer == this->Renderer.GetPointer()) return;
        if (auto* previous = this->Renderer.GetPointer()) {
            previous->RemoveActor(m_xrayOutline);
            for (auto& actor : m_xrayHandles) previous->RemoveActor(actor);
        }
        vtkBoxRepresentation::SetRenderer(renderer);
        if (renderer) {
            renderer->AddActor(m_xrayOutline);
            for (auto& actor : m_xrayHandles) renderer->AddActor(actor);
        }
    }
    void BuildRepresentation() override
    {
        vtkBoxRepresentation::BuildRepresentation();
        m_xrayOutline->source = this->HexOutline;
        CopyTransform(this->HexOutline, m_xrayOutline);
        for (int i = 0; i < 6; ++i) {
            vtkActor* source = this->Handle ? this->Handle[i] : nullptr;
            m_xrayHandles[i]->source = source;
            CopyTransform(source, m_xrayHandles[i]);
        }
    }

private:
    vtkSmartPointer<CropXrayActor> m_xrayOutline;
    std::array<vtkSmartPointer<CropXrayActor>, 6> m_xrayHandles;
};

class PlaneRepresentation final : public vtkImplicitPlaneRepresentation {
public:
    static PlaneRepresentation* New()
    {
        auto* instance = new PlaneRepresentation;
        instance->InitializeObjectBase();
        return instance;
    }
    vtkTypeMacro(PlaneRepresentation, vtkImplicitPlaneRepresentation);

    PlaneRepresentation()
    {
        AddTwin(m_xrayOutline, this->OutlineMapper);
        AddTwin(m_xrayEdges, this->EdgesMapper);
        AddTwin(m_xrayLine, this->LineMapper);
        AddTwin(m_xrayCone, this->ConeMapper);
        AddTwin(m_xrayCone2, this->ConeMapper2);
        AddTwin(m_xraySphere, this->SphereMapper);
    }
    void SetRenderer(vtkRenderer* renderer) override
    {
        if (renderer == this->Renderer.GetPointer()) return;
        if (auto* previous = this->Renderer.GetPointer()) {
            for (auto& actor : m_twins) previous->RemoveActor(actor);
        }
        vtkImplicitPlaneRepresentation::SetRenderer(renderer);
        if (renderer) {
            for (auto& actor : m_twins) renderer->AddActor(actor);
        }
    }
    void BuildRepresentation() override
    {
        vtkImplicitPlaneRepresentation::BuildRepresentation();
        Sync(m_xrayOutline, this->OutlineActor);
        Sync(m_xrayEdges, this->EdgesActor);
        Sync(m_xrayLine, this->LineActor);
        Sync(m_xrayCone, this->ConeActor);
        Sync(m_xrayCone2, this->ConeActor2);
        Sync(m_xraySphere, this->SphereActor);
    }

private:
    void AddTwin(vtkSmartPointer<CropXrayActor>& twin, vtkPolyDataMapper* mapper)
    {
        twin = vtkSmartPointer<CropXrayActor>::New();
        twin->SetMapper(mapper);twin->PickableOff();
        CropXrayActor::ApplyDashStyle(twin);
        m_twins.push_back(twin);
    }
    static void Sync(vtkSmartPointer<CropXrayActor>& twin, vtkActor* source)
    {
        twin->source = source;
        CopyTransform(source, twin);
    }
    vtkSmartPointer<CropXrayActor> m_xrayOutline, m_xrayEdges, m_xrayLine, m_xrayCone, m_xrayCone2, m_xraySphere;
    std::vector<vtkSmartPointer<CropXrayActor>> m_twins;
};

} // namespace CropWidgetXray
