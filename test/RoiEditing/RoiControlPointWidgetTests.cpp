#include "Interaction/RoiControlPointWidget.h"

#include <vtkActorCollection.h>
#include <vtkCamera.h>
#include <vtkCommand.h>
#include <vtkHandleRepresentation.h>
#include <vtkHandleWidget.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>
#include <vtkWindowToImageFilter.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

namespace {
using Point=std::array<double,3>;
using Matrix16=std::array<double,16>;

Point GetWorld(vtkHandleWidget* handle)
{
    Point value{};
    if(handle && handle->GetHandleRepresentation())
        handle->GetHandleRepresentation()->GetWorldPosition(value.data());
    return value;
}

bool Near(const Point& a,const Point& b,double tolerance=1e-9)
{
    for(int i=0;i<3;++i)if(std::abs(a[i]-b[i])>tolerance)return false;
    return true;
}
}

int GetRoiControlPointWidgetFailures()
{
    int failures=0;
    const auto check=[&](bool value,const char* message){
        if(!value){++failures;std::cerr<<"ROI control widget: "<<message<<'\n';}
    };
    auto renderer=vtkSmartPointer<vtkRenderer>::New();
    auto window=vtkSmartPointer<vtkRenderWindow>::New();
    auto interactor=vtkSmartPointer<vtkRenderWindowInteractor>::New();
    window->SetOffScreenRendering(1);
    window->SetSize(200,200);
    window->AddRenderer(renderer);
    interactor->SetRenderWindow(window);
    renderer->GetActiveCamera()->SetPosition(0,0,50);
    renderer->GetActiveCamera()->SetFocalPoint(0,0,0);
    renderer->GetActiveCamera()->SetViewUp(0,1,0);
    renderer->GetActiveCamera()->ParallelProjectionOn();
    renderer->GetActiveCamera()->SetParallelScale(10);
    window->Render();

    RoiControlPointWidget widget;
    widget.SetContext(interactor,renderer);
    const Matrix16 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

    std::vector<std::pair<std::size_t,Point>> moves;
    bool rejectMoved=false;
    widget.SetCallback([&](RoiControlPointWidget::Phase phase,std::size_t index,const Point& point){
        if(phase==RoiControlPointWidget::Phase::Moved) {
            if(rejectMoved)return false;
            moves.emplace_back(index,point);
        }
        return true;
    });

    // 稠密 300 点：可见手柄按步长抽样，回调仍报告真实控制点索引。
    std::vector<Point> dense;
    for(int i=0;i<300;++i) {
        const double angle=6.283185307179586*double(i)/300.0;
        dense.push_back({3*std::cos(angle),2*std::sin(angle),0});
    }
    check(widget.SetGeometry(dense,identity),"dense geometry accepted");
    const auto denseHandles=widget.GetHandleCount();
    check(denseHandles>0 && denseHandles<=RoiControlPointWidget::kMaxControlPoints,"dense handles sampled");
    check(widget.SetEnabled(true) && widget.GetEnabled(),"widget enabled");
    const auto baselineActors=renderer->GetActors()->GetNumberOfItems();
    check(baselineActors>0,"enabled widget registered its handle actors");

    auto* first=widget.GetHandle(0);
    check(first && Near(GetWorld(first),dense.front()),"first dense handle follows source point");
    if(first) {
        widget.StartGesture();
        first->InvokeEvent(vtkCommand::StartInteractionEvent);
        Point moved{dense.front()[0]+1,dense.front()[1],dense.front()[2]};
        first->GetHandleRepresentation()->SetWorldPosition(moved.data());
        first->InvokeEvent(vtkCommand::InteractionEvent);
        check(!moves.empty() && moves.back().first==0,"dense callback reports the real first index");
        check(Near(moves.back().second,moved),"dense callback maps world back to source");
        first->InvokeEvent(vtkCommand::EndInteractionEvent);
        auto accepted=dense;
        accepted[0]=moved;
        check(widget.SetGeometry(accepted,identity),"accepted geometry is stored");
    }
    const auto lastVisible=denseHandles-1;
    auto* last=widget.GetHandle(lastVisible);
    check(last && Near(GetWorld(last),dense.back()),"last sampled handle is the real last point");
    if(last) {
        moves.clear();
        last->InvokeEvent(vtkCommand::StartInteractionEvent);
        Point moved{dense.back()[0],dense.back()[1]+1,dense.back()[2]};
        last->GetHandleRepresentation()->SetWorldPosition(moved.data());
        last->InvokeEvent(vtkCommand::InteractionEvent);
        check(!moves.empty() && moves.back().first==299,"dense callback reports the real last index");
        last->InvokeEvent(vtkCommand::EndInteractionEvent);
        check(Near(GetWorld(last),moved),"accepted move keeps the released handle position");
    }
    auto* second=widget.GetHandle(1);
    if(second) {
        moves.clear();
        second->InvokeEvent(vtkCommand::StartInteractionEvent);
        Point moved{dense[2][0],dense[2][1],dense[2][2]};
        second->GetHandleRepresentation()->SetWorldPosition(moved.data());
        second->InvokeEvent(vtkCommand::InteractionEvent);
        check(!moves.empty() && moves.back().first==2,"sampled handle reports its stride index");
        second->InvokeEvent(vtkCommand::EndInteractionEvent);
    }

    // 拒绝帧必须把手柄复位到最后一次接受的几何。
    rejectMoved=true;
    auto* rejected=widget.GetHandle(0);
    if(rejected) {
        widget.StartGesture();
        rejected->InvokeEvent(vtkCommand::StartInteractionEvent);
        const auto accepted=GetWorld(rejected);
        Point moved{accepted[0]+5,accepted[1],accepted[2]};
        rejected->GetHandleRepresentation()->SetWorldPosition(moved.data());
        rejected->InvokeEvent(vtkCommand::InteractionEvent);
        check(Near(GetWorld(rejected),accepted),"rejected move resets the handle");
        rejected->InvokeEvent(vtkCommand::EndInteractionEvent);
    }
    rejectMoved=false;

    // 取消恢复手势开始时的快照。
    auto* cancelled=widget.GetHandle(0);
    if(cancelled) {
        const auto before=GetWorld(cancelled);
        widget.StartGesture();
        cancelled->InvokeEvent(vtkCommand::StartInteractionEvent);
        Point moved{before[0]+2,before[1],before[2]};
        cancelled->GetHandleRepresentation()->SetWorldPosition(moved.data());
        cancelled->InvokeEvent(vtkCommand::InteractionEvent);
        widget.CancelGesture();
        check(Near(GetWorld(cancelled),before),"cancel restores the gesture snapshot");
    }

    // 非法输入和禁用状态。
    check(!widget.SetGeometry({},identity),"empty geometry rejected");
    check(!widget.SetGeometry(dense,{0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0}),"singular matrix rejected");
    std::vector<Point> invalid=dense;
    invalid[3]={std::numeric_limits<double>::infinity(),0,0};
    check(!widget.SetGeometry(invalid,identity),"non-finite point rejected");
    check(widget.SetEnabled(false) && !widget.GetEnabled(),"widget disabled");
    check(!widget.GetInputAccepted(100,100),"disabled widget rejects hit testing");

    // 小集合手柄位置和命中。
    std::vector<Point> six{{-1,0,0},{1,0,0},{0,-1,0},{0,1,0},{0,0,-.5},{0,0,.5}};
    check(widget.SetGeometry(six,identity) && widget.GetHandleCount()==6,"six control points create six handles");
    check(widget.SetEnabled(true),"six-point widget enabled");
    window->Render();
    auto* probe=widget.GetHandle(1);
    if(probe) {
        const auto world=GetWorld(probe);
        renderer->SetWorldPoint(world[0],world[1],world[2],1);
        renderer->WorldToDisplay();
        const auto* display=renderer->GetDisplayPoint();
        check(widget.GetInputAccepted(int(std::lround(display[0])),int(std::lround(display[1]))),"handle hit test accepts the projected point");
        check(!widget.GetInputAccepted(0,0),"handle hit test rejects far points");
    }
    widget.SetActiveIndex(1);
    widget.SetActiveIndex(RoiControlPointWidget::kNoIndex);
    widget.SetEnabled(false);
    window->Render();
    const auto beforeCleanup=renderer->GetActors()->GetNumberOfItems();
    {
        RoiControlPointWidget scoped;
        scoped.SetContext(interactor,renderer);
        check(scoped.SetGeometry(six,identity),"scoped geometry accepted");
        check(scoped.SetEnabled(true),"scoped widget enabled");
        window->Render();
        check(renderer->GetActors()->GetNumberOfItems()>beforeCleanup,"scoped widget registered handle actors");
    }
    window->Render();
    check(renderer->GetActors()->GetNumberOfItems()==beforeCleanup,"destroyed widget removes its handle actors");

    // 样式回归（纯追加）：3D 控制点为紧凑加粗点，核心约 6 px、深炭灰描边
    // 约 8 px，激活态核心约 8 px；禁用/销毁后 halo+point 的 actor 零残留。
    // 屏幕像素取景：平行投影 200 px / 20 世界单位 = 10 px/world，单手柄放在原点。
    {
        const auto capture=[&]{
            vtkNew<vtkWindowToImageFilter> filter;
            filter->SetInput(window);
            filter->SetInputBufferTypeToRGBA();
            filter->ReadFrontBufferOff();
            filter->Update();
            auto* image=filter->GetOutput();
            int dims[3]{};
            image->GetDimensions(dims);
            const int width=dims[0],height=dims[1];
            std::vector<unsigned char> pixels(static_cast<std::size_t>(width)*height*4,0);
            std::copy_n(static_cast<const unsigned char*>(image->GetScalarPointer()),pixels.size(),pixels.begin());
            return std::make_pair(std::move(pixels),std::make_pair(width,height));
        };
        // 描边（0.10/0.12/0.16）RGB 合计 98，与黑色/0.2 灰背景都可区分；
        // 核心点无光照平色合计 ≥ 500。按亮度区间量取最大屏幕跨度。
        const auto extent=[&](const std::vector<unsigned char>& pixels,int width,int height,int minimum,int maximum){
            int minX=width,minY=height,maxX=-1,maxY=-1;
            for(int y=0;y<height;++y)for(int x=0;x<width;++x){
                const auto at=(static_cast<std::size_t>(y)*width+x)*4;
                const int sum=int(pixels[at])+int(pixels[at+1])+int(pixels[at+2]);
                if(sum<minimum || sum>maximum)continue;
                minX=std::min(minX,x);maxX=std::max(maxX,x);
                minY=std::min(minY,y);maxY=std::max(maxY,y);
            }
            return maxX<0?0:std::max(maxX-minX+1,maxY-minY+1);
        };
        const int styleBase=renderer->GetActors()->GetNumberOfItems();
        {
            RoiControlPointWidget styled;
            styled.SetContext(interactor,renderer);
            check(styled.SetGeometry(std::vector<Point>{{0,0,0}},identity),"styled geometry accepted");
            check(styled.SetEnabled(true)&&styled.GetEnabled(),"styled widget enabled");
            window->Render();
            check(renderer->GetActors()->GetNumberOfItems()>=styleBase+2,"styled widget registers halo and core actors");
            auto shot=capture();
            const int core=extent(shot.first,shot.second.first,shot.second.second,251,100000);
            const int halo=extent(shot.first,shot.second.first,shot.second.second,30,140);
            check(core>=4&&core<=7,"inactive 3D handle core renders about 6 px");
            check(halo>=core+1,"halo point extends beyond the core point");
            auto* styledHandle=styled.GetHandle(0);
            check(styledHandle!=nullptr,"styled handle is addressable");
            if(styledHandle) {
                styledHandle->InvokeEvent(vtkCommand::StartInteractionEvent);
                window->Render();
                auto activeShot=capture();
                const int activeCore=extent(activeShot.first,activeShot.second.first,activeShot.second.second,251,100000);
                check(activeCore>=6&&activeCore<=9,"active 3D handle grows to about 8 px");
                check(activeCore>=core+1,"active handle is visibly larger than inactive");
                styledHandle->InvokeEvent(vtkCommand::EndInteractionEvent);
                window->Render();
            }
            styled.SetEnabled(false);
            window->Render();
            check(renderer->GetActors()->GetNumberOfItems()==styleBase,"disabled styled widget releases halo and core actors");
        }
        window->Render();
        check(renderer->GetActors()->GetNumberOfItems()==styleBase,"destroyed styled widget leaves no actors");
    }
    (void)interactor;
    (void)baselineActors;
    return failures;
}
