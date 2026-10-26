#pragma once
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseMaskStroke.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseProjectionGeometry.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseProjectionView.h"
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkCamera.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkTexturedActor2D.h>
#include <vtkTexture.h>
#include <vtkImageData.h>
#include <vtkFieldData.h>
#include <vtkDataArray.h>
#include <vtkCallbackCommand.h>
#include <chrono>
#include <cstring>
#include <thread>
#include <iostream>
#include <stdexcept>

inline void TestSparseProjectionMask(){
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    {BufferReservation active,candidate;active.Resize(BufferReservation::cpuLimit-64,0);bool denied=false;try{candidate.Resize(128,0);}catch(RoiError error){denied=error==RoiError::TooLarge;}require(denied,"simultaneous display candidates bypassed task buffer limit");active.Resize(0,0);candidate.Resize(128,0);}
    for(unsigned pattern=0;pattern<16;++pattern){
        Mask mask;mask.width=mask.height=4;mask.values.assign(16,0);for(unsigned bit=0;bit<4;++bit)mask.values[(bit/2)*4+bit%2]=std::uint8_t((pattern>>bit)&1);
        const auto result=MakeStroke(mask,{1,.7,.15},{},true);unsigned foreground=0;for(unsigned bit=0;bit<4;++bit)foreground+=(pattern>>bit)&1;
        require(result.rgba[3]==255*foreground/4,"2x2 occupancy coverage changed or hole background swallowed");
        for(std::size_t i=1;i<result.rgba.size()/4;++i)require(result.rgba[i*4+3]==0,"stroke painted an empty final pixel");
    }
    Mask full;full.width=full.height=8;full.values.assign(64,1);const auto clipped=MakeStroke(full,{1,.7,.15});
    require(clipped.viewportClipped && clipped.unitEdges==0,"viewport border was made into intrinsic ROI boundary");for(std::size_t i=3;i<clipped.rgba.size();i+=4)require(clipped.rgba[i]==0,"full viewport fabricated a box outline");
    Mask large;large.width=large.height=512;large.values.resize(512*512);for(int y=0;y<512;++y)for(int x=0;x<512;++x)large.values[y*512+x]=(x+y)%2;
    unsigned checks=0;bool cancelled=false;try{MakeStroke(large,{1,.7,.15},[&]{if(++checks==2)throw RoiError::Cancelled;});}catch(RoiError e){cancelled=e==RoiError::Cancelled;}require(cancelled && checks==2,"direct mask work has no real cancellation checkpoint");
    GeometryBuilder builder({},{},{},{});const std::array<RoiSparse::Point,4> quad{{{0,0,0},{1,0,0},{1,1,0},{0,1,0}}};builder.AddQuad(quad);const auto geometry=builder.Finish(false,true);const auto time=geometry->surface->GetMTime();
    require(geometry->surface->GetNumberOfPolys()==1 && geometry->surface->GetPoints()->GetDataType()==VTK_DOUBLE && geometry->version && geometry->cpuBytes,"face snapshot missing correct geometry/accounting");
    bool rejected=false;try{builder.AddQuad(quad);}catch(RoiError e){rejected=e==RoiError::InvalidRequest;}require(rejected && geometry->surface->GetMTime()==time,"published face snapshot remained writable");
    RoiSparse::Domain domain;domain.valid=true;domain.extent={-10,10,-10,10,-10,10};
    RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.contours={{{0,0},{2,0},{2,2},{0,2}},{{.75,.75},{1.25,.75},{1.25,1.25},{.75,1.25}}};
    const auto projected=[&](const GeometrySnapshot& input,double x,double y){
        auto* polygons=input->surface->GetPolys();polygons->InitTraversal();vtkIdType count=0;const vtkIdType* ids=nullptr;
        while(polygons->GetNextCell(count,ids))for(vtkIdType i=1;i+1<count;++i){RoiSparse::Point a,b,c;input->surface->GetPoint(ids[0],a.data());input->surface->GetPoint(ids[i],b.data());input->surface->GetPoint(ids[i+1],c.data());
            const double area=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);if(area==0)continue;
            const double p=(b[0]-a[0])*(y-a[1])-(b[1]-a[1])*(x-a[0]),q=(c[0]-b[0])*(y-b[1])-(c[1]-b[1])*(x-b[0]),r=(a[0]-c[0])*(y-c[1])-(a[1]-c[1])*(x-c[0]);if((p>=0 && q>=0 && r>=0)||(p<=0 && q<=0 && r<=0))return true;
        }return false;
    };
    const auto hole=BuildContourGeometry(contour,domain,{},{},{},{});require(projected(hole,.2,.3) && !projected(hole,1,1) && !projected(hole,3,3),"closed contour face cache filled its real hole");
    contour.contours={{{0,0},{2,0},{2,2},{0,2}},{{1,-1},{3,-1},{3,1},{1,1}}};const auto crossing=BuildContourGeometry(contour,domain,{},{},{},{});
    require(projected(crossing,.25,.25) && projected(crossing,2.5,.25) && !projected(crossing,1.5,.25) && projected(crossing,1.5,1.5),"face preparation did not preserve crossing-ring parity");
}

inline void TestSparseProjectionFrames(const DataSnapshot& source,std::shared_ptr<const void> readers,
    const std::function<bool()>& readerHeld={}){
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    vtkNew<vtkRenderer> renderer;vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetSize(128,128);window->AddRenderer(renderer);renderer->SetBackground(0,0,0);
    auto* camera=renderer->GetActiveCamera();camera->SetPosition(6,-7,6);camera->SetFocalPoint(1.5,1.5,1.5);camera->SetViewUp(0,0,1);camera->SetParallelProjection(true);camera->SetParallelScale(2.5);camera->SetClippingRange(.1,100);
    GeometryBuilder builder({},source,readers,{});for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> quad{};for(int k=0;k<4;++k){quad[k][axis]=side?2.5:.5;quad[k][(axis+1)%3]=(k==1 || k==2)?2.5:.5;quad[k][(axis+2)%3]=k>=2?2.5:.5;}if(!side)std::swap(quad[1],quad[3]);builder.AddQuad(quad);}
    auto geometry=builder.Finish(false);std::weak_ptr<const void> weakReaders=readers;readers.reset();
    Layer layer;renderer->AddViewProp(layer.GetOwnedProp());layer.Bind(renderer);unsigned notifications=0;layer.SetNotifier([&]{++notifications;});layer.SetInput(geometry,roiIdentityMatrix,{1,.7,.15},true);
    const auto finish=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(layer.GetPending() && std::chrono::steady_clock::now()<deadline){Layer::PollFrames();std::this_thread::yield();}require(!layer.GetPending() && layer.GetError()==RoiError::None,"2D overlay did not complete its actual frame");};
    require(layer.GetPending(),"CPU face installation falsely reported Displayed");window->Render();finish();require(notifications>0,"frame completion did not notify owner before state query");
    auto* actor=vtkTexturedActor2D::SafeDownCast(layer.GetOwnedProp());require(actor && actor->GetTexture(),"stock ROI texture actor missing");auto* image=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));require(image && image->GetDimensions()[0]==128,"actual frame did not install image");
    auto* stats=image->GetFieldData()->GetArray("RoiSparseProjectionStats");require(stats && stats->GetComponent(0,2)>0,"actual projected boundary absent");const double builds=stats->GetComponent(0,3);const auto imageTime=image->GetMTime();
    auto* gl=vtkOpenGLRenderWindow::SafeDownCast(window);require(gl && gl->IsCurrent(),"offscreen work did not restore main context");
    window->Render();finish();require(actor->GetTexture()->GetInputDataObject(0,0)==image && image->GetMTime()==imageTime && stats->GetComponent(0,3)==builds,"static frame rebuilt/mutated installed snapshot");
    window->SetSize(160,96);window->Render();finish();image=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));require(image && image->GetDimensions()[0]==160 && image->GetDimensions()[1]==96 && gl->IsCurrent(),"resize used stale target or failed main-context restore");
    window->SwapBuffersOff();layer.SetInput(geometry,roiIdentityMatrix,{.9,.7,.15},true);window->Render();window->WaitForCompletion();Layer::PollFrames();require(layer.GetPending() && layer.GetError()==RoiError::None,"candidate back-buffer frame falsely reported visible completion");window->SwapBuffersOn();window->Render();finish();
    vtkNew<vtkCallbackCommand> changeCamera;changeCamera->SetClientData(camera);changeCamera->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{static_cast<vtkCamera*>(client)->Azimuth(.5);});
    const auto cameraTag=window->AddObserver(vtkCommand::EndEvent,changeCamera,1);window->Render();window->RemoveObserver(cameraTag);window->WaitForCompletion();Layer::PollFrames();require(layer.GetPending(),"late old-camera completion accepted a newer pose");window->Render();finish();
    const auto notified=notifications;layer.SetInput(geometry,roiIdentityMatrix,{std::numeric_limits<double>::quiet_NaN(),.7,.15},true);window->Render();require(layer.GetError()==RoiError::InvalidGeometry && !layer.GetPending() && notifications>notified && gl->IsCurrent(),"projection failure crossed VTK boundary or lacked state/context recovery");
    layer.SetInput(geometry,roiIdentityMatrix,{1,.7,.15},true);window->Render();finish();const auto recoveredNotifications=notifications;for(int i=0;i<3;++i){(void)layer.GetError();(void)layer.GetPending();}require(notifications==recoveredNotifications,"read-only state drove notifications");
    struct Retirement{Layer* layer;vtkRenderer* renderer;GeometrySnapshot* geometry;std::weak_ptr<const void>* readers;const std::function<bool()>* held;bool observed=false,retained=false;} retirement{&layer,renderer,&geometry,&weakReaders,&readerHeld};
    vtkNew<vtkCallbackCommand> retire;retire->SetClientData(&retirement);retire->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{auto& r=*static_cast<Retirement*>(client);try{r.layer->SetInput({},roiIdentityMatrix,{1,.7,.15},false);r.renderer->RemoveViewProp(r.layer->GetOwnedProp());r.layer->Unbind();r.geometry->reset();r.retained=!r.readers->expired() && (!*r.held || (*r.held)());r.observed=true;}catch(...) {}});
    const auto endTag=window->AddObserver(vtkCommand::EndEvent,retire,1);window->Render();window->RemoveObserver(endTag);require(retirement.observed && retirement.retained,"2D frame did not pin geometry/readers across removal before its fence");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!weakReaders.expired() && std::chrono::steady_clock::now()<deadline){Layer::PollFrames();std::this_thread::yield();}
    require(weakReaders.expired() && (!readerHeld || !readerHeld()),"2D frame readers did not retire after GPU completion");window->Finalize();Layer::PollFrames();
    std::cout<<"projection-frame: no-effect actual completion, static, resize, failure/recovery, reader retirement passed\n";
}

inline void TestSparseProjectionViews(){
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    std::size_t initialCpu=0,initialTextures=0;{auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);initialCpu=totals.cpu;initialTextures=totals.textures;}
    for(int retirement=0;retirement<20;++retirement){
        vtkNew<vtkRenderer> a,b;vtkNew<vtkRenderWindow> first,second;
        for(auto* window:{first.GetPointer(),second.GetPointer()}){window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetSize(96,80);}
        first->AddRenderer(a);second->AddRenderer(b);
        for(auto* renderer:{a.GetPointer(),b.GetPointer()}){auto* camera=renderer->GetActiveCamera();camera->SetPosition(6,-8,7);camera->SetFocalPoint(0,0,0);camera->SetViewUp(0,0,1);camera->SetParallelProjection(true);camera->SetParallelScale(4);camera->SetClippingRange(.1,100);}
        b->GetActiveCamera()->Azimuth(65);
        GeometryBuilder builder({},{},{},{});builder.AddQuad({{{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0}}});auto geometry=builder.Finish(false,true);
        Layer left,right,other;for(auto* layer:{&left,&right}){a->AddViewProp(layer->GetOwnedProp());layer->Bind(a);}b->AddViewProp(other.GetOwnedProp());other.Bind(b);
        auto shifted=roiIdentityMatrix;shifted[3]=2;
        left.SetInput(geometry,roiIdentityMatrix,{1,0,0},true);right.SetInput(geometry,shifted,{0,1,0},true);other.SetInput(geometry,roiIdentityMatrix,{0,0,1},true);
        const auto finish=[&]{const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);while((left.GetPending()||right.GetPending()||other.GetPending()) && std::chrono::steady_clock::now()<until){Layer::PollFrames();std::this_thread::yield();}require(!left.GetPending() && !right.GetPending() && !other.GetPending() && left.GetError()==RoiError::None && right.GetError()==RoiError::None && other.GetError()==RoiError::None,"multi-ROI/view frame failed");};
        first->Render();second->Render();finish();
        const auto image=[](Layer& layer){auto* actor=vtkTexturedActor2D::SafeDownCast(layer.GetOwnedProp());return vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));};
        vtkSmartPointer<vtkImageData> oldLeft=image(left),oldRight=image(right),oldOther=image(other);require(oldLeft && oldRight && oldOther && oldLeft!=oldRight && oldLeft!=oldOther,"ROI images aliased shared target storage");
        require(std::memcmp(oldLeft->GetScalarPointer(),oldRight->GetScalarPointer(),96*80*4)!=0 && std::memcmp(oldLeft->GetScalarPointer(),oldOther->GetScalarPointer(),96*80*4)!=0,"independent transforms/cameras/colours reused wrong image");
        const auto leftTime=oldLeft->GetMTime(),rightTime=oldRight->GetMTime();
        second->SetSize(112,72);b->GetActiveCamera()->Azimuth(.5);second->Render();finish();require(image(left)==oldLeft && image(right)==oldRight && oldLeft->GetMTime()==leftTime && oldRight->GetMTime()==rightTime,"one view update mutated other view/old snapshot");
        left.SetInput(geometry,roiIdentityMatrix,{1,0,0},false);first->Render();finish();require(!left.GetOwnedProp()->GetVisibility() && right.GetOwnedProp()->GetVisibility() && image(right)==oldRight,"hiding one ROI changed another result");
        // Replace a binding with a distinct live context, preserving old image.
        a->RemoveViewProp(right.GetOwnedProp());right.Unbind();b->AddViewProp(right.GetOwnedProp());right.Bind(b);right.SetInput(geometry,shifted,{0,1,0},true);second->Render();finish();require(image(right)!=oldRight && oldRight->GetMTime()==rightTime,"renderer replacement reused context-bound result or mutated retired image");
        for(auto* layer:{&left,&right,&other}){a->RemoveViewProp(layer->GetOwnedProp());b->RemoveViewProp(layer->GetOwnedProp());layer->SetInput({},roiIdentityMatrix,{1,1,1},false);layer->Unbind();}
        first->Finalize();second->Finalize();Layer::PollFrames();
    }
    Layer::PollFrames();auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);
    require(totals.cpu==initialCpu && totals.textures==initialTextures,"display task buffers did not retire after twenty view/ROI/context cycles");
    std::cout<<"projection-views: 20 multi-ROI/view, resize, hide, context-replacement cycles; tracked CPU/texture reservations retired; peaks="<<totals.cpuPeak<<","<<totals.texturePeak<<" bytes\n";
}

inline void TestSparseProjectionViewport(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetMultiSamples(0);window->SetSize(160,120);
    vtkNew<vtkRenderer> left,right;left->SetViewport(0,.5,.5,1);right->SetViewport(.5,.25,1,.75);window->AddRenderer(left);window->AddRenderer(right);
    for(auto* renderer:{left.GetPointer(),right.GetPointer()}){renderer->SetBackground(0,0,0);auto* camera=renderer->GetActiveCamera();camera->SetPosition(0,0,8);camera->SetFocalPoint(0,0,0);camera->SetParallelProjection(true);camera->SetParallelScale(2);camera->SetClippingRange(.1,100);}
    right->GetActiveCamera()->Azimuth(20);
    GeometryBuilder builder({},{},{},{});builder.AddQuad({{{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0}}});const auto geometry=builder.Finish(false,true);
    Layer a,b;left->AddViewProp(a.GetOwnedProp());right->AddViewProp(b.GetOwnedProp());a.Bind(left);b.Bind(right);a.SetInput(geometry,roiIdentityMatrix,{1,0,0},true);b.SetInput(geometry,roiIdentityMatrix,{0,1,0},true);
    for(int resize=0;resize<2;++resize){
        if(resize)window->SetSize(248,136);window->Render();window->WaitForCompletion();Layer::PollFrames();require(!a.GetPending() && !b.GetPending() && a.GetError()==RoiError::None && b.GetError()==RoiError::None,"subviewport did not complete its actual frame");
        std::unique_ptr<unsigned char[]> actual(window->GetRGBACharPixelData(0,0,window->GetSize()[0]-1,window->GetSize()[1]-1,0));require(bool(actual),"subviewport RGBA readback failed");
        for(const auto& entry:{std::make_pair(left.GetPointer(),&a),std::make_pair(right.GetPointer(),&b)}){
            int width=0,height=0,x=0,y=0;entry.first->GetTiledSizeAndOrigin(&width,&height,&x,&y);auto* actor=vtkTexturedActor2D::SafeDownCast(entry.second->GetOwnedProp());auto* image=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));require(image && image->GetDimensions()[0]==width && image->GetDimensions()[1]==height,"subviewport bitmap dimensions incorrect");
            auto* rgba=static_cast<unsigned char*>(image->GetScalarPointer());unsigned ink=0;int maximum=0;
            for(int py=0;py<height;++py)for(int px=0;px<width;++px){const auto i=(std::size_t(py)*width+px)*4,j=(std::size_t(y+py)*window->GetSize()[0]+x+px)*4;ink+=rgba[i+3]!=0;for(int c=0;c<3;++c){const auto expected=(unsigned(rgba[i+c])*rgba[i+3]+127)/255;maximum=std::max(maximum,std::abs(int(actual[j+c])-int(expected)));}}
            require(ink>0 && maximum<=1,"actual subviewport overlay shifted, crossed view ownership or changed stock alpha");
        }
    }
    for(auto* layer:{&a,&b}){left->RemoveViewProp(layer->GetOwnedProp());right->RemoveViewProp(layer->GetOwnedProp());layer->SetInput({},roiIdentityMatrix,{1,1,1},false);layer->Unbind();}window->Finalize();Layer::PollFrames();
    std::cout<<"projection-viewport: two nonzero-origin subviewports, independent cameras, resize and actual RGBA alignment passed\n";
}
