#pragma once

#include "Data/RoiTypes.h"
#include "Interaction/Internal/InteractionPalette.h"
#include "OrthogonalCropTypes.h"
#include "Algorithms/CropGeometry.h"
#include "Host/Types/HostViewTypes.h"
#include "Render/Support/FeatureOverlayBase.h"
#include "Render/Support/RenderTextStyle.h"
#include "Render/Contracts/SlicePlaneState.h"
#include "Render/Support/SliceContourPlane.h"
#include "Render/CropSphereVisual.h"
#include "Render/CropCylinderVisual.h"
#include "Render/CropCurveProjection.h"
#include <vtkActor2D.h>
#include <vtkCoordinate.h>
#include <vtkCubeSource.h>
#include <vtkCutter.h>
#include <vtkCellArray.h>
#include <vtkCamera.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkFeatureEdges.h>
#include <vtkPlaneSource.h>
#include <vtkPolyData.h>
#include <vtkPlane.h>
#include <vtkPolyDataMapper2D.h>
#include <vtkProperty2D.h>
#include <vtkTextActor.h>
#include <vtkTextProperty.h>
#include <vtkTransform.h>
#include <vtkTransformPolyDataFilter.h>
#include <vtkNew.h>
#include <algorithm>
#include <cmath>
#include <optional>
#include <iomanip>
#include <memory>
#include <sstream>

// 私有几何投影不参与裁切 predicate、物化或历史计算。
class CropGeometryOverlay final : public FeatureOverlayBase {
public:
    explicit CropGeometryOverlay(HostRenderViewRole role)
    {
        m_sectionObserver=vtkSmartPointer<vtkCallbackCommand>::New();m_sectionObserver->SetClientData(this);
        m_sectionObserver->SetCallback([](vtkObject*,unsigned long,void* self,void*){if(self)static_cast<CropGeometryOverlay*>(self)->UpdateCylinderSection();});
        m_axis = role == HostRenderViewRole::TopDownSlice ? 2
            : role == HostRenderViewRole::FrontBackSlice ? 1
            : role == HostRenderViewRole::LeftRightSlice ? 0 : -1;
        if(m_axis<0){m_sphereVisual=std::make_unique<CropSphereVisual>();m_cylinderVisual=std::make_unique<CropCylinderVisual>();}
        m_projection->SetCoordinateSystemToWorld();
        m_mapper->SetTransformCoordinate(m_projection);m_mapper->TransformCoordinateUseDoubleOn();
        m_mapper->SetInputConnection(m_displayGeometry->GetOutputPort());
        m_displayTransform->SetMatrix(m_modelToWorld);m_displayGeometry->SetTransform(m_displayTransform);
        m_planeEdges->SetInputData(m_mesh);m_planeEdges->BoundaryEdgesOn();
        m_planeEdges->FeatureEdgesOff();m_planeEdges->NonManifoldEdgesOff();m_planeEdges->ManifoldEdgesOff();
        m_mapper->ScalarVisibilityOff(); m_actor->SetMapper(m_mapper);
        m_actor->GetProperty()->SetColor(InteractionTheme::unselected[0], InteractionTheme::unselected[1], InteractionTheme::unselected[2]);
        m_actor->GetProperty()->SetLineWidth(1.5);
        m_actor->PickableOff();m_actor->UseBoundsOff();
        if (m_axis >= 0) {
            // 切片辅助线通过本 prop 的前景投影绘制，不修改 VTK 全局重合几何模式。
            m_actor->GetProperty()->SetDisplayLocationToForeground();
            std::array<double,3> normal{}; normal[m_axis] = 1;
            m_sliceNormal=normal;
            m_plane->SetNormal(normal.data()); m_cutter->SetCutFunction(m_plane);
            m_cutter->GenerateTrianglesOff();
            m_displayGeometry->SetInputConnection(m_cutter->GetOutputPort());
            m_actor->VisibilityOff();
            AttachProp(m_actor);
        }
        m_text->GetTextProperty()->SetFontSize(12);
        RenderTextStyle::SetFont(*m_text->GetTextProperty());
        m_text->GetTextProperty()->SetColor(InteractionTheme::interactive[0], InteractionTheme::interactive[1], InteractionTheme::interactive[2]);
        m_text->GetTextProperty()->ShadowOn();
        m_text->SetPosition(12, 12);
        m_text->PickableOff();m_text->UseBoundsOff(); AttachProp(m_text);
    }
    ~CropGeometryOverlay() override {
        if(m_renderer)DetachRenderer(m_renderer.GetPointer());
        m_sectionObserver->SetClientData(nullptr);
    }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override
    {
        if(!renderer)return;
        if(m_renderer.GetPointer()!=renderer.GetPointer())StopSectionObserver();
        FeatureOverlayBase::AttachRenderer(renderer);
        m_renderer=renderer;m_sectionDirty=true;UpdateCurveRenderer();UpdateCylinderSection();
    }
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override
    {
        StopSectionObserver();
        if(m_sphereVisual)m_sphereVisual->DetachRenderer();
        if(m_cylinderVisual)m_cylinderVisual->DetachRenderer();
        m_renderer=nullptr;
        FeatureOverlayBase::DetachRenderer(renderer);
    }
    std::optional<CropVectorDouble3Array> GetSlicePoint(int x, int y) const
    {
        if (m_axis < 0 || !m_renderer || !m_hasSlicePlane || !m_hasGeometry)
            return std::nullopt;
        vtkNew<vtkMatrix4x4> worldToModel;
        vtkMatrix4x4::Invert(m_modelToWorld, worldToModel);
        std::array<CropVectorDouble3Array, 2> ray{};
        for (int endpoint = 0; endpoint < 2; ++endpoint) {
            m_renderer->SetDisplayPoint(x, y, endpoint);
            m_renderer->DisplayToWorld();
            double local[4];
            worldToModel->MultiplyPoint(m_renderer->GetWorldPoint(), local);
            if (!std::isfinite(local[3]) || local[3] == 0.0) return std::nullopt;
            for (int axis = 0; axis < 3; ++axis) ray[endpoint][axis] = local[axis] / local[3];
        }
        const auto first = m_plane->EvaluateFunction(ray[0].data());
        const auto last = m_plane->EvaluateFunction(ray[1].data());
        const auto distance = first - last;
        if (!std::isfinite(distance) || std::abs(distance) < 1e-12) return std::nullopt;
        const auto t = first / distance;
        CropVectorDouble3Array point;
        for (int axis = 0; axis < 3; ++axis)
            point[axis] = ray[0][axis] + t * (ray[1][axis] - ray[0][axis]);
        return point;
    }

    // Match the actual polygon edges drawn by the cutter in this slice.
    // The midpoint of each segment belongs to one of the unit box faces.
    std::optional<std::array<int, 2>> GetBoxSliceFace(int x, int y, double tolerance) const
    {
        if (m_shape != CropShape::Box || !GetSlicePoint(x, y)) return std::nullopt;
        m_cutter->Update();
        auto* contour = m_cutter->GetOutput();
        auto* lines = contour->GetLines();
        vtkNew<vtkMatrix4x4> boxToModel;
        boxToModel->DeepCopy(m_operation.boxToInputModelMatrix.data());
        vtkNew<vtkMatrix4x4> modelToBox;
        vtkMatrix4x4::Invert(boxToModel, modelToBox);
        double best = tolerance * tolerance;
        std::optional<std::array<int, 2>> face;
        vtkIdType count = 0;
        const vtkIdType* ids = nullptr;
        for (lines->InitTraversal(); lines->GetNextCell(count, ids);) {
            for (vtkIdType index = 1; index < count; ++index) {
                double model[2][4]{}, screen[2][2]{};
                for (int end = 0; end < 2; ++end) {
                    contour->GetPoint(ids[index - 1 + end], model[end]);
                    model[end][3] = 1.0;
                    double world[4];
                    m_modelToWorld->MultiplyPoint(model[end], world);
                    m_renderer->SetWorldPoint(world);
                    m_renderer->WorldToDisplay();
                    const auto* p = m_renderer->GetDisplayPoint();
                    screen[end][0] = p[0];
                    screen[end][1] = p[1];
                }
                const double dx = screen[1][0] - screen[0][0], dy = screen[1][1] - screen[0][1];
                const double length = dx * dx + dy * dy;
                if (!(length > 0.0)) continue;
                const double rx = x - screen[0][0], ry = y - screen[0][1];
                const double t = std::clamp((rx * dx + ry * dy) / length, 0.0, 1.0);
                const double distance = std::pow(rx - t * dx, 2) + std::pow(ry - t * dy, 2);
                if (!(distance < best)) continue;
                double midpoint[4]{}, local[4]{};
                for (int axis = 0; axis < 4; ++axis)
                    midpoint[axis] = (model[0][axis] + model[1][axis]) * .5;
                modelToBox->MultiplyPoint(midpoint, local);
                int axis = 0;
                for (int dimension = 1; dimension < 3; ++dimension)
                    if (std::abs(local[dimension]) > std::abs(local[axis])) axis = dimension;
                if (std::abs(std::abs(local[axis]) - 1.0) > 1e-4) continue;
                best = distance;
                face = std::array<int, 2>{axis, local[axis] > 0.0 ? 1 : -1};
            }
        }
        return face;
    }

    // 0 selects the radius. -1 and +1 select the corresponding cylinder cap.
    std::optional<int> PickCurveSlice(int x, int y, double tolerance)
    {
        if (m_shape != CropShape::Sphere && m_shape != CropShape::Cylinder) return std::nullopt;
        if (!GetSlicePoint(x, y)) return std::nullopt;
        if (m_shape == CropShape::Cylinder) UpdateCylinderSection();
        const auto hit = CropCurveProjection::PickOutline(m_renderer, m_modelToWorld, *m_mesh, x, y, tolerance);
        if (!hit) return std::nullopt;
        if (m_shape == CropShape::Sphere) return 0;
        const auto& axis = m_operation.axisInInputModel;
        const auto* normal = m_plane->GetNormal();
        if (std::abs(axis[0] * normal[0] + axis[1] * normal[1] + axis[2] * normal[2]) >= 1.0 - 1e-8)
            return 0;
        const auto axial = [&](const CropVectorDouble3Array& point) {
            const auto& center = m_operation.centerInInputModel;
            return (point[0] - center[0]) * axis[0] + (point[1] - center[1]) * axis[1]
                + (point[2] - center[2]) * axis[2];
        };
        const double half = m_operation.height * 0.5;
        const double first = axial(hit->first), last = axial(hit->last);
        const double epsilon = std::max(1.0, half) * 1e-8;
        const int cap = first < 0.0 ? -1 : 1;
        return std::abs(first - cap * half) <= epsilon && std::abs(last - cap * half) <= epsilon ? cap : 0;
    }

    void SetCurveEditing(bool editing)
    {
        m_curveEditing=editing;
        if(m_sphereVisual)m_sphereVisual->SetVisible(m_hasGeometry&&m_shape==CropShape::Sphere&&!editing);
        if(m_cylinderVisual)m_cylinderVisual->SetVisible(m_hasGeometry&&m_shape==CropShape::Cylinder&&!editing);
    }
    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}
    void SetOverlayState(const FeatureOverlayState& state) override
    {
        m_hasSlicePlane = SliceContourPlane::SetPlane(*m_plane, state.cursor, m_sliceNormal, state.modelToWorld);
        m_actor->SetVisibility(m_hasGeometry && m_hasSlicePlane);
        if (!m_hasSlicePlane) return;
        m_modelToWorld->DeepCopy(state.modelToWorld.data());
        m_displayTransform->SetMatrix(m_modelToWorld);
        if(!m_hasGeometry) return;
        if(m_shape==CropShape::Sphere) {
            UpdateSphere();Set3DPropsTransform(state.modelToWorld);return;
        }
        if(m_shape==CropShape::Cylinder&&m_cylinderVisual)m_cylinderVisual->SetGeometry(m_operation,m_modelToWorld);
        if(m_shape==CropShape::Cylinder) {UpdateCylinderSection();Set3DPropsTransform(state.modelToWorld);return;}
        double n[3];m_plane->GetNormal(n);
        const double dot=n[0]*m_normal[0]+n[1]*m_normal[1]+n[2]*m_normal[2];
        const double length=std::hypot(n[0],n[1],n[2])*std::hypot(m_normal[0],m_normal[1],m_normal[2]);
        const bool isCoplanar=m_shape==CropShape::Plane && length>0 && std::abs(dot)/length>1-1e-8
            && std::abs(m_plane->EvaluateFunction(m_center.data()))<1e-6;
        if(isCoplanar)m_displayGeometry->SetInputConnection(m_planeEdges->GetOutputPort());
        else m_displayGeometry->SetInputConnection(m_cutter->GetOutputPort());
        Set3DPropsTransform(state.modelToWorld);
    }
    void SetOperation(const CropOpItem& op, const CropBoundsDouble6Array& bounds)
    {
        m_shape=op.geometryType;m_operation=op;UpdateCurveRenderer();
        m_hasGeometry = CropGeometry::Build(op).has_value();
        m_actor->SetVisibility(m_hasGeometry && m_hasSlicePlane);
        if (!m_hasGeometry) {
            if (m_sphereVisual) m_sphereVisual->SetVisible(false);
            if (m_cylinderVisual) m_cylinderVisual->SetVisible(false);
            m_text->VisibilityOff();
            return;
        }
        if(m_cylinderVisual){m_cylinderVisual->SetGeometry(op,m_modelToWorld);m_cylinderVisual->SetVisible(m_shape==CropShape::Cylinder&&!m_curveEditing);}
        if(m_sphereVisual)m_sphereVisual->SetVisible(false);m_text->SetVisibility(true);
        m_center=op.planeCenterInInputModel;
        m_normal=op.planeNormalInInputModel;
        if(op.geometryType==CropShape::Cylinder) {
            m_sectionDirty=true;UpdateCylinderSection();
            std::ostringstream text;text<<std::fixed<<std::setprecision(2)<<u8"半径："<<op.radius<<u8" mm  长度："<<op.height<<" mm";
            const auto& axis = op.axisInInputModel;
            text << u8"\n轴向：(" << axis[0] << ", " << axis[1] << ", " << axis[2] << ")";
            m_text->SetInput(text.str().c_str());
            return;
        }
        auto mesh = vtkSmartPointer<vtkPolyData>::New();
        std::ostringstream text; text << std::fixed << std::setprecision(2);
        vtkNew<vtkMatrix4x4> matrix; matrix->Identity();
        if (op.geometryType == CropShape::Box) {
            vtkNew<vtkCubeSource> source; source->SetBounds(-1,1,-1,1,-1,1); source->Update();
            mesh->ShallowCopy(source->GetOutput()); matrix->DeepCopy(op.boxToInputModelMatrix.data());
            text << u8"尺寸：";
            for (int axis=0;axis<3;++axis) {
                double squared=0;for(int row=0;row<3;++row) squared+=std::pow(matrix->GetElement(row,axis),2);
                if(axis)text<<u8" × ";text<<2*std::sqrt(squared);
            }
            text << " mm";
        } else if (op.geometryType == CropShape::Sphere) {
            m_center=op.centerInInputModel;m_radius=op.radius;UpdateSphere();
            text << u8"半径：" << op.radius << " mm";m_text->SetInput(text.str().c_str());
            return;
        } else {
            const auto& n=op.planeNormalInInputModel;
            const double radius = bounds[0] <= bounds[1] && bounds[2] <= bounds[3] && bounds[4] <= bounds[5]
                ? std::hypot(bounds[1]-bounds[0], bounds[3]-bounds[2], bounds[5]-bounds[4]) * 0.5
                : 0.0;
            std::array<double,3> a{n[1],-n[0],0};
            if(std::hypot(a[0],a[1])<1e-12)a={1,0,0};
            const double length=std::hypot(a[0],a[1],a[2]);for(auto& value:a)value*=radius/length;
            const std::array<double,3> c{n[1]*a[2]-n[2]*a[1],n[2]*a[0]-n[0]*a[2],n[0]*a[1]-n[1]*a[0]};
            std::array<double,3> p{},q{},r{};
            for(int i=0;i<3;++i){p[i]=op.planeCenterInInputModel[i]-a[i]-c[i];q[i]=p[i]+2*a[i];r[i]=p[i]+2*c[i];}
            // Collinearity can also come from coincident input bounds or
            // floating-point rounding when the center is far from the bounds.
            const std::array<double, 3> u{q[0]-p[0], q[1]-p[1], q[2]-p[2]};
            const std::array<double, 3> v{r[0]-p[0], r[1]-p[1], r[2]-p[2]};
            const double area = std::hypot(u[1]*v[2]-u[2]*v[1],
                u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]);
            if (!std::isfinite(area) || !(area > 0)) {
                m_hasGeometry = false;
                m_actor->VisibilityOff();
                m_text->VisibilityOff();
                return;
            }
            vtkNew<vtkPlaneSource> source;source->SetOrigin(p.data());source->SetPoint1(q.data());source->SetPoint2(r.data());
            source->Update();mesh->ShallowCopy(source->GetOutput());
            text<<u8"法线：("<<n[0]<<", "<<n[1]<<", "<<n[2]<<")";
        }
        vtkNew<vtkTransform> transform;transform->SetMatrix(matrix);
        vtkNew<vtkTransformPolyDataFilter> filter;filter->SetTransform(transform);filter->SetInputData(mesh);
        filter->Update();m_mesh->ShallowCopy(filter->GetOutput());
        m_cutter->SetInputData(m_mesh);m_displayGeometry->SetInputConnection(m_cutter->GetOutputPort());
        m_text->SetInput(text.str().c_str());
        if(m_shape==CropShape::Cylinder)m_text->SetVisibility(m_axis>=0);
    }
private:
    void StopSectionObserver(){if(m_renderer&&m_sectionTag)m_renderer->RemoveObserver(m_sectionTag);m_sectionTag=0;}
    void UpdateCurveRenderer(){
        if(!m_renderer)return;
        if(m_axis>=0){
            if(m_shape==CropShape::Cylinder){if(!m_sectionTag)m_sectionTag=m_renderer->AddObserver(vtkCommand::StartEvent,m_sectionObserver,1.f);}
            else StopSectionObserver();
            return;
        }
        if(m_shape==CropShape::Sphere)m_sphereVisual->AttachRenderer(m_renderer);else m_sphereVisual->DetachRenderer();
        if(m_shape==CropShape::Cylinder)m_cylinderVisual->AttachRenderer(m_renderer);else m_cylinderVisual->DetachRenderer();
    }
    void UpdateCylinderSection(){
        if(m_axis<0||m_shape!=CropShape::Cylinder||!m_renderer||!m_actor->GetVisibility())return;
        auto* camera=m_renderer->GetActiveCamera();const auto* size=m_renderer->GetSize();const auto* viewport=m_renderer->GetViewport();
        if(size[0]<=0||size[1]<=0)return;
        const std::array<int,2> dimensions{size[0],size[1]};const std::array<double,4> area{viewport[0],viewport[1],viewport[2],viewport[3]};
        if(!m_sectionDirty&&m_sectionCamera==camera&&m_sectionCameraTime==camera->GetMTime()
            &&m_sectionPlaneTime==m_plane->GetMTime()&&m_sectionTransformTime==m_modelToWorld->GetMTime()
            &&m_sectionSize==dimensions&&m_sectionViewport==area)return;
        CropCylinderVisual::BuildSection(*m_mesh,m_operation,*m_plane,m_renderer,m_modelToWorld);
        m_displayGeometry->SetInputData(m_mesh);m_actor->GetProperty()->SetPointSize(4);
        m_sectionDirty=false;m_sectionCamera=camera;m_sectionCameraTime=camera->GetMTime();
        m_sectionPlaneTime=m_plane->GetMTime();m_sectionTransformTime=m_modelToWorld->GetMTime();m_sectionSize=dimensions;m_sectionViewport=area;
    }
    void UpdateSphere()
    {
        if(m_axis>=0) {
            CropSphereVisual::BuildSection(*m_mesh,m_center,m_radius,*m_plane);
            m_displayGeometry->SetInputData(m_mesh);m_actor->GetProperty()->SetPointSize(4);
        } else {
            m_sphereVisual->SetGeometry(m_center,m_radius,m_modelToWorld);
            m_sphereVisual->SetState(CropSphereVisual::State::Passive);
            m_sphereVisual->SetVisible(!m_curveEditing);
        }
    }
    CropShape m_shape=CropShape::Box;
    std::unique_ptr<CropSphereVisual> m_sphereVisual;
    std::unique_ptr<CropCylinderVisual> m_cylinderVisual;
    vtkWeakPointer<vtkRenderer> m_renderer;CropOpItem m_operation;
    vtkSmartPointer<vtkCallbackCommand> m_sectionObserver;vtkWeakPointer<vtkCamera> m_sectionCamera;unsigned long m_sectionTag=0;
    bool m_sectionDirty=true;unsigned long long m_sectionCameraTime=0,m_sectionPlaneTime=0,m_sectionTransformTime=0;
    std::array<int,2> m_sectionSize{};std::array<double,4> m_sectionViewport{};
    bool m_curveEditing=false;
    bool m_hasGeometry=false;
    bool m_hasSlicePlane=true;
    double m_radius=1;
    vtkSmartPointer<vtkMatrix4x4> m_modelToWorld=vtkSmartPointer<vtkMatrix4x4>::New();
    std::array<double,3> m_center{},m_normal{};
    std::array<double,3> m_sliceNormal{0,0,1};
    int m_axis=-1;
    vtkSmartPointer<vtkPolyData> m_mesh=vtkSmartPointer<vtkPolyData>::New();
    vtkSmartPointer<vtkPlane> m_plane=vtkSmartPointer<vtkPlane>::New();
    vtkSmartPointer<vtkCutter> m_cutter=vtkSmartPointer<vtkCutter>::New();
    vtkSmartPointer<vtkFeatureEdges> m_planeEdges=vtkSmartPointer<vtkFeatureEdges>::New();
    vtkSmartPointer<vtkTransform> m_displayTransform=vtkSmartPointer<vtkTransform>::New();
    vtkSmartPointer<vtkTransformPolyDataFilter> m_displayGeometry=vtkSmartPointer<vtkTransformPolyDataFilter>::New();
    vtkSmartPointer<vtkCoordinate> m_projection=vtkSmartPointer<vtkCoordinate>::New();
    vtkSmartPointer<vtkPolyDataMapper2D> m_mapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();
    vtkSmartPointer<vtkActor2D> m_actor=vtkSmartPointer<vtkActor2D>::New();
    vtkSmartPointer<vtkTextActor> m_text=vtkSmartPointer<vtkTextActor>::New();
};
