#include "Interaction/RoiControlPointWidget.h"
#include "Data/RoiTypes.h"
#include "RoiHandleStyle.h"

#include <vtkActor.h>
#include "FeatureSupport/RoutedWidgets.h"
#include "FeatureSupport/WidgetBindings.h"

#include <vtkCallbackCommand.h>
#include <vtkCellArray.h>
#include <vtkCommand.h>
#include <vtkHandleRepresentation.h>
#include <vtkHandleWidget.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkObjectFactory.h>
#include <vtkPointHandleRepresentation3D.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPropCollection.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>
#include <vtkWeakPointer.h>
#include <vtkWidgetEvent.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
class RoiSphereHandleRepresentation final : public vtkPointHandleRepresentation3D {
public:
    static RoiSphereHandleRepresentation* New();
    vtkTypeMacro(RoiSphereHandleRepresentation, vtkPointHandleRepresentation3D);

    int RenderOpaqueGeometry(vtkViewport*) override { return 0; }

    // ApplyStyle() 同步：激活/拖拽态放大并切换到 active 配色。
    void SetActiveVisual(bool value)
    {
        if (m_activeVisual == value) return;
        m_activeVisual = value;
        Modified();
    }

    int RenderOverlay(vtkViewport* viewport) override
    {
        if (!GetVisibility() || !GetRenderer()) return 0;
        BuildRepresentation();
        double center[3]{};
        GetWorldPosition(center);
        const float pointSize = m_activeVisual ? RoiHandleStyle::activePointSize3D
                                               : RoiHandleStyle::pointSize3D;
        const float haloSize = m_activeVisual ? RoiHandleStyle::activePointHaloSize3D
                                              : RoiHandleStyle::pointHaloSize3D;
        const auto& colour = m_activeVisual ? RoiHandleStyle::active : RoiHandleStyle::normal;
        RoiHandleStyle::ApplyPointMaterial(m_pointActor->GetProperty(), pointSize, colour);
        m_haloActor->GetProperty()->SetPointSize(haloSize);
        m_pointActor->SetPosition(center);
        m_haloActor->SetPosition(center);
        return RoiHandleStyle::RenderOnTop(viewport, [&] {
            // 先暗边后核心：覆盖阶段深度关闭，按绘制顺序覆盖出细轮廓。
            int rendered = m_haloActor->RenderOpaqueGeometry(viewport);
            rendered += m_pointActor->RenderOpaqueGeometry(viewport);
            return rendered;
        });
    }

    void GetActors(vtkPropCollection* actors) override
    {
        if (!actors) return;
        actors->AddItem(m_haloActor);
        actors->AddItem(m_pointActor);
    }

    void ReleaseGraphicsResources(vtkWindow* window) override
    {
        m_haloActor->ReleaseGraphicsResources(window);
        m_pointActor->ReleaseGraphicsResources(window);
        Superclass::ReleaseGraphicsResources(window);
    }

protected:
    RoiSphereHandleRepresentation()
    {
        // 屏幕空间加粗点：单个原点顶点，actor 平移即控制点位置，零球体网格。
        vtkNew<vtkPoints> points;
        points->InsertNextPoint(0., 0., 0.);
        vtkNew<vtkCellArray> verts;
        verts->InsertNextCell(1);
        verts->InsertCellPoint(0);
        m_marker->SetPoints(points);
        m_marker->SetVerts(verts);
        m_pointMapper->SetInputData(m_marker);
        m_pointActor->SetMapper(m_pointMapper);
        m_pointActor->PickableOff();
        RoiHandleStyle::ApplyPointMaterial(m_pointActor->GetProperty(),
            RoiHandleStyle::pointSize3D, RoiHandleStyle::normal);
        m_haloMapper->SetInputData(m_marker);
        m_haloActor->SetMapper(m_haloMapper);
        m_haloActor->PickableOff();
        RoiHandleStyle::ApplyPointMaterial(m_haloActor->GetProperty(),
            RoiHandleStyle::pointHaloSize3D, RoiHandleStyle::halo);
    }

private:
    vtkNew<vtkPolyData> m_marker;
    vtkNew<vtkPolyDataMapper> m_pointMapper;
    vtkNew<vtkActor> m_pointActor;
    vtkNew<vtkPolyDataMapper> m_haloMapper;
    vtkNew<vtkActor> m_haloActor;
    bool m_activeVisual = false;
};
vtkStandardNewMacro(RoiSphereHandleRepresentation);

using Point = std::array<double,3>;
using Matrix16 = std::array<double,16>;

Point MapPoint(vtkMatrix4x4* matrix,const Point& point)
{
    const double nan=std::numeric_limits<double>::quiet_NaN();
    if(!matrix)return {nan,nan,nan};
    double input[4]{point[0],point[1],point[2],1},output[4]{};
    matrix->MultiplyPoint(input,output);
    if(output[3]==0)return {nan,nan,nan};
    return {output[0]/output[3],output[1]/output[3],output[2]/output[3]};
}

bool GetMatrixValid(const Matrix16& value)
{
    if(!std::all_of(value.begin(),value.end(),[](double v){return std::isfinite(v);}))return false;
    if(value[12]!=0 || value[13]!=0 || value[14]!=0 || value[15]!=1)return false;
    vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(value.data());
    const double determinant=matrix->Determinant();
    return std::isfinite(determinant) && determinant!=0;
}

bool GetFinite(const Point& value)
{
    return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
}
}

class RoiControlPointWidget::Impl final {
public:
    struct Handle final {
        Impl* owner=nullptr;
        std::size_t visibleIndex=0;
        std::size_t controlIndex=0;
        vtkSmartPointer<FeatureSupport::RoutedHandleWidget> widget;
        vtkSmartPointer<RoiSphereHandleRepresentation> representation;
        vtkSmartPointer<vtkCallbackCommand> observer;
        std::array<unsigned long,3> tags{};
    };

    Impl()=default;
    ~Impl()
    {
        for(auto& handle:handles)DetachHandle(*handle);
        handles.clear();
    }
    Impl(const Impl&)=delete;
    Impl& operator=(const Impl&)=delete;

    void SetContext(vtkRenderWindowInteractor* value,vtkRenderer* target)
    {
        if(interactor==value && renderer.GetPointer()==target)return;
        SetEnabled(false);
        interactor=value;renderer=target;
        for(auto& handle:handles) {
            handle->widget->SetInteractor(value);
            handle->widget->SetDefaultRenderer(target);
            handle->widget->SetCurrentRenderer(target);
        }
    }

    bool SetGeometry(const std::vector<Point>& sourcePoints,const Matrix16& matrix)
    {
        if(sourcePoints.empty() || !GetMatrixValid(matrix)
            || !std::all_of(sourcePoints.begin(),sourcePoints.end(),GetFinite))return false;
        std::vector<std::size_t> nextIndices;
        if(sourcePoints.size()<=kMaxControlPoints) {
            nextIndices.resize(sourcePoints.size());
            for(std::size_t i=0;i<nextIndices.size();++i)nextIndices[i]=i;
        } else {
            // 稠密 Contour/Brush 只显示抽样手柄；回调仍使用原始控制点索引。
            const std::size_t stride=(sourcePoints.size()+kMaxControlPoints-1)/kMaxControlPoints;
            for(std::size_t i=0;i<sourcePoints.size();i+=stride)nextIndices.push_back(i);
            if(!nextIndices.empty() && nextIndices.back()!=sourcePoints.size()-1)nextIndices.push_back(sourcePoints.size()-1);
        }
        const bool rebuild=nextIndices!=visibleIndices;
        points=sourcePoints;
        visibleIndices=std::move(nextIndices);
        if(!modelToWorld)modelToWorld=vtkSmartPointer<vtkMatrix4x4>::New();
        if(!worldToModel)worldToModel=vtkSmartPointer<vtkMatrix4x4>::New();
        modelToWorld->DeepCopy(matrix.data());
        vtkMatrix4x4::Invert(modelToWorld,worldToModel);
        ready=true;
        if(rebuild) {
            active=kNoIndex;
            gesturePoints.clear();
            RebuildHandles();
        } else {
            SyncPositions();
        }
        if(renderCallback)renderCallback();
        return true;
    }

    bool SetEnabled(bool value)
    {
        if(value && (!ready || !interactor || !renderer.GetPointer() || handles.empty())) {
            enabled=false;
            return false;
        }
        if(enabled==value) {
            if(value)SyncPositions();
            return value;
        }
        enabled=false;
        active=kNoIndex;
        gesturePoints.clear();
        for(auto& handle:handles)if(handle->widget) {
            static_cast<FeatureSupport::RoutedHandleWidget*>(handle->widget.GetPointer())->ReleaseInputFocus();
            handle->widget->Off();
        }
        if(!value) {
            ApplyStyle();
            return true;
        }
        SyncPositions();
        enabled=true;
        for(auto& handle:handles)if(handle->widget)handle->widget->On();
        ApplyStyle();
        if(renderCallback)renderCallback();
        return true;
    }

    std::size_t GetPickedIndex(int x,int y) const
    {
        if(!enabled || !renderer.GetPointer())return kNoIndex;
        auto index=kNoIndex;
        double best=std::numeric_limits<double>::infinity();
        for(const auto& handle:handles) {
            if(!handle->representation
                || handle->representation->ComputeInteractionState(x,y)==vtkHandleRepresentation::Outside)continue;
            double position[3]{};
            handle->representation->GetWorldPosition(position);
            renderer->SetWorldPoint(position[0],position[1],position[2],1.);
            renderer->WorldToDisplay();
            const auto* display=renderer->GetDisplayPoint();
            const auto distance=std::hypot(display[0]-x,display[1]-y);
            if(distance<best){best=distance;index=handle->controlIndex;}
        }
        return index;
    }

    void StartGesture(){gesturePoints=points;}
    void CancelGesture()
    {
        if(!ready)return;
        active=kNoIndex;
        if(!gesturePoints.empty())points=gesturePoints;
        gesturePoints.clear();
        SyncPositions();
        for(auto& handle:handles)if(handle->widget && handle->widget->GetEnabled())
            static_cast<FeatureSupport::RoutedHandleWidget*>(handle->widget.GetPointer())->StopGesture();
        ApplyStyle();
        if(renderCallback)renderCallback();
    }

    void SetActiveIndex(std::size_t index)
    {
        if(activeControlIndex==index)return;
        activeControlIndex=index;
        ApplyStyle();
        if(renderCallback)renderCallback();
    }

    void SetInputBindings(const std::vector<EffectiveBinding>& values)
    {
        inputBindings=values;
        for(auto& handle:handles)if(handle->widget)
            FeatureSupport::SetWidgetBindings(handle->widget,values,{{"roi.control.select.drag",vtkWidgetEvent::Select}});
    }

    vtkHandleWidget* GetHandle(std::size_t visibleIndex) const
    {
        return visibleIndex<handles.size()?handles[visibleIndex]->widget.GetPointer():nullptr;
    }

    std::size_t GetHandleCount() const noexcept{return handles.size();}

    void DetachHandle(Handle& handle)
    {
        if(handle.widget) {
            if(handle.widget->GetEnabled())
                static_cast<FeatureSupport::RoutedHandleWidget*>(handle.widget.GetPointer())->StopGesture();
            handle.widget->Off();
            for(auto tag:handle.tags)if(tag)handle.widget->RemoveObserver(tag);
            handle.tags={};
            handle.widget->SetInteractor(nullptr);
            handle.widget->SetDefaultRenderer(nullptr);
            handle.widget->SetCurrentRenderer(nullptr);
        }
        if(handle.observer)handle.observer->SetClientData(nullptr);
    }

    void RebuildHandles()
    {
        for(auto& handle:handles)DetachHandle(*handle);
        handles.clear();
        for(std::size_t i=0;i<visibleIndices.size();++i) {
            auto handle=std::make_unique<Handle>();
            handle->owner=this;
            handle->visibleIndex=i;
            handle->controlIndex=visibleIndices[i];
            handle->widget=vtkSmartPointer<FeatureSupport::RoutedHandleWidget>::New();
            handle->representation=vtkSmartPointer<RoiSphereHandleRepresentation>::New();
            handle->representation->UseBoundsOff();
            // The point representation retains its original gesture and hit-test geometry.
            handle->representation->AllOff();
            handle->representation->TranslationModeOn();
            handle->representation->SetHandleSize(7);
            RoiHandleStyle::ApplyPointMaterial(handle->representation->GetProperty(),
                RoiHandleStyle::pointSize3D, RoiHandleStyle::normal);
            RoiHandleStyle::ApplyPointMaterial(handle->representation->GetSelectedProperty(),
                RoiHandleStyle::activePointSize3D, RoiHandleStyle::active);
            handle->widget->AllowHandleResizeOff();
            handle->widget->EnableAxisConstraintOff();
            handle->widget->SetRepresentation(handle->representation);
            handle->observer=vtkSmartPointer<vtkCallbackCommand>::New();
            handle->observer->SetClientData(handle.get());
            handle->observer->SetCallback([](vtkObject*,unsigned long event,void* data,void*){
                auto* handle=static_cast<Handle*>(data);
                if(handle && handle->owner)handle->owner->OnEvent(handle->visibleIndex,event);
            });
            const std::array<unsigned long,3> events{vtkCommand::StartInteractionEvent,
                vtkCommand::InteractionEvent,vtkCommand::EndInteractionEvent};
            for(std::size_t event=0;event<events.size();++event)
                handle->tags[event]=handle->widget->AddObserver(events[event],handle->observer);
            if(interactor) {
                handle->widget->SetInteractor(interactor);
                handle->widget->SetDefaultRenderer(renderer);
                handle->widget->SetCurrentRenderer(renderer);
            }
            FeatureSupport::SetWidgetBindings(handle->widget,inputBindings,{{"roi.control.select.drag",vtkWidgetEvent::Select}});
            handles.push_back(std::move(handle));
        }
        SyncPositions();
        ApplyStyle();
        if(enabled)for(auto& handle:handles)handle->widget->On();
    }

    void SyncPositions(std::size_t skipVisible=kNoIndex)
    {
        if(!ready || !modelToWorld)return;
        for(auto& handle:handles) {
            if(handle->visibleIndex==skipVisible || handle->controlIndex>=points.size())continue;
            const auto world=MapPoint(modelToWorld,points[handle->controlIndex]);
            if(GetFinite(world))
            {
                double position[3]{world[0],world[1],world[2]};
                handle->representation->SetWorldPosition(position);
            }
        }
    }

    Point SourcePosition(const Handle& handle) const
    {
        // 世界坐标→源坐标全程 double；不读取界面显示值或日志格式化值。
        Point world{};
        if(handle.representation)handle.representation->GetWorldPosition(world.data());
        return MapPoint(worldToModel,world);
    }

    void ApplyStyle()
    {
        for(auto& handle:handles) {
            if(!handle->representation)continue;
            const bool isActive=(active!=kNoIndex && handle->visibleIndex==active)
                || (activeControlIndex!=kNoIndex && handle->controlIndex==activeControlIndex);
            const auto& colour = isActive ? RoiHandleStyle::active : RoiHandleStyle::normal;
            handle->representation->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
            handle->representation->SetActiveVisual(isActive);
        }
    }

    void OnEvent(std::size_t visibleIndex,unsigned long event)
    {
        if(!enabled || visibleIndex>=handles.size())return;
        auto& handle=*handles[visibleIndex];
        bool allowed=true;
        try { if(gate)allowed=gate(); } catch(...) { allowed=false; }
        if(!allowed) {
            const bool wasActive=active==visibleIndex;
            active=kNoIndex;
            for(auto& item:handles)if(item->widget && item->widget->GetEnabled())
                static_cast<FeatureSupport::RoutedHandleWidget*>(item->widget.GetPointer())->StopGesture();
            SyncPositions();
            ApplyStyle();
            if(wasActive && callback) {
                try { (void)callback(RoiControlPointWidget::Phase::Cancelled,handle.controlIndex,SourcePosition(handle)); } catch(...) {}
            }
            if(renderCallback)renderCallback();
            return;
        }
        if(event==vtkCommand::StartInteractionEvent) {
            static_cast<FeatureSupport::RoutedHandleWidget*>(handle.widget.GetPointer())->ReleaseInputFocus();
            if(active!=kNoIndex && active!=visibleIndex) {
                SyncPositions();
                return;
            }
            active=visibleIndex;
            if(gesturePoints.empty())gesturePoints=points;
            ApplyStyle();
            bool accepted=true;
            if(callback) {
                try { accepted=callback(RoiControlPointWidget::Phase::Started,handle.controlIndex,SourcePosition(handle)); } catch(...) { accepted=false; }
            }
            if(!accepted) {
                active=kNoIndex;
                gesturePoints.clear();
                static_cast<FeatureSupport::RoutedHandleWidget*>(handle.widget.GetPointer())->StopGesture();
                SyncPositions();
                ApplyStyle();
            }
            if(renderCallback)renderCallback();
            return;
        }
        if(active!=visibleIndex) {
            SyncPositions();
            return;
        }
        if(event==vtkCommand::InteractionEvent) {
            bool accepted=true;
            if(callback) {
                try { accepted=callback(RoiControlPointWidget::Phase::Moved,handle.controlIndex,SourcePosition(handle)); } catch(...) { accepted=false; }
            }
            if(!accepted)SyncPositions();
            if(renderCallback)renderCallback();
            return;
        }
        if(event==vtkCommand::EndInteractionEvent) {
            bool accepted=true;
            if(callback) {
                try { accepted=callback(RoiControlPointWidget::Phase::Released,handle.controlIndex,SourcePosition(handle)); } catch(...) { accepted=false; }
            }
            active=kNoIndex;
            gesturePoints.clear();
            if(!accepted)SyncPositions();
            ApplyStyle();
            if(renderCallback)renderCallback();
        }
    }

    std::vector<Point> points;
    std::vector<Point> gesturePoints;
    std::vector<std::size_t> visibleIndices;
    std::vector<std::unique_ptr<Handle>> handles;
    std::vector<EffectiveBinding> inputBindings;
    std::size_t active=kNoIndex;
    std::size_t activeControlIndex=kNoIndex;
    bool ready=false,enabled=false;
    vtkRenderWindowInteractor* interactor=nullptr;
    vtkWeakPointer<vtkRenderer> renderer;
    vtkSmartPointer<vtkMatrix4x4> modelToWorld;
    vtkSmartPointer<vtkMatrix4x4> worldToModel;
    std::function<bool()> gate;
    Callback callback;
    std::function<void()> renderCallback;
};

RoiControlPointWidget::RoiControlPointWidget():m_impl(std::make_unique<Impl>()){}
RoiControlPointWidget::~RoiControlPointWidget()=default;
void RoiControlPointWidget::SetContext(vtkRenderWindowInteractor* interactor,vtkRenderer* renderer){m_impl->SetContext(interactor,renderer);}
bool RoiControlPointWidget::SetGeometry(const std::vector<Point>& sourcePoints,const Matrix16& modelToWorld){return m_impl->SetGeometry(sourcePoints,modelToWorld);}
std::size_t RoiControlPointWidget::GetHandleCount() const{return m_impl->GetHandleCount();}
void RoiControlPointWidget::SetActiveIndex(std::size_t index){m_impl->SetActiveIndex(index);}
bool RoiControlPointWidget::SetEnabled(bool enabled){return m_impl->SetEnabled(enabled);}
bool RoiControlPointWidget::GetEnabled() const{return m_impl->enabled;}
bool RoiControlPointWidget::GetInputAccepted(int x,int y) const{return GetPickedIndex(x,y)!=kNoIndex;}
std::size_t RoiControlPointWidget::GetPickedIndex(int x,int y) const{return m_impl->GetPickedIndex(x,y);}
void RoiControlPointWidget::StartGesture(){m_impl->StartGesture();}
void RoiControlPointWidget::CancelGesture(){m_impl->CancelGesture();}
void RoiControlPointWidget::SetContextGate(std::function<bool()> gate){m_impl->gate=std::move(gate);}
void RoiControlPointWidget::SetCallback(Callback callback){m_impl->callback=std::move(callback);}
void RoiControlPointWidget::SetRenderCallback(std::function<void()> callback){m_impl->renderCallback=std::move(callback);}
void RoiControlPointWidget::SetInputBindings(const std::vector<EffectiveBinding>& bindings){m_impl->SetInputBindings(bindings);}
vtkHandleWidget* RoiControlPointWidget::GetHandle(std::size_t visibleIndex) const{return m_impl->GetHandle(visibleIndex);}
