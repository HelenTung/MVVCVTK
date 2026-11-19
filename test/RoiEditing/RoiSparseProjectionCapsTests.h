#pragma once
#include "RoiSparseProjectionTests.h"
#include "../../MVVCVTK/features/Support/include/Render/Support/RenderFrameLifetime.h"
#include <deque>
#include <vtkPNGWriter.h>
#include <filesystem>
#include <cstdlib>
#pragma push_macro("small")
#pragma push_macro("near")
#pragma push_macro("far")
#include <Windows.h>
#include <Psapi.h>
#pragma pop_macro("far")
#pragma pop_macro("near")
#pragma pop_macro("small")

inline void TestSparseProjectionCapFrames(const char* captureDirectory=nullptr){
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* message){if(!value)throw std::runtime_error(message);};
    const auto zero=GetCapProjectionLayout(0),one=GetCapProjectionLayout(1);
    require(zero.offsets==1 && zero.bytes==sizeof(vtkIdType) && one.points==16 && one.connections==48 && one.offsets==17 && one.bytes==16*3*sizeof(double)+65*sizeof(vtkIdType),"projected cap admission omitted its AllocateEstimate offset sentinel");
    for(auto count:{SIZE_MAX,std::size_t(VTK_ID_MAX)/48+1}){bool rejected=false;try{(void)GetCapProjectionLayout(count);}catch(RoiError e){rejected=e==RoiError::TooLarge;}require(rejected,"projected cap formula accepted size/vtkIdType overflow");}
    {auto& totals=DisplayBuffers();std::size_t originalCpu=0,originalTexture=0;{const std::lock_guard<std::mutex> lock(totals.mutex);originalCpu=totals.cpu;originalTexture=totals.textures;}
        {const auto large=GetCapProjectionLayout((3ull*1024*1024*1024)/(one.bytes-zero.bytes)+1);BufferReservation accounted;accounted.Resize(large.bytes,0);require(accounted.GetCpu()==large.bytes,"projected cap accounting kept a former hard byte threshold");}
        {const std::lock_guard<std::mutex> guard(totals.mutex);require(totals.cpu==originalCpu && totals.textures==originalTexture,"projected cap accounting did not retire");}}
    const auto build=[](bool hole){
        GeometryBuilder builder({},{},{},{});GridGeometry3D grid;grid.extent={-3,3,-3,3,-3,3};grid.dimensions={7,7,7};grid.spacing={1,1,1};builder.BeginVoxelSolid(grid,grid.extent);
        const auto selected=[&](int x,int y,int z){return z==0 && x>=-1 && x<=1 && y>=-1 && y<=1 && (!hole || x || y);};
        for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x)if(selected(x,y,0)){
            builder.AddSelectedVoxel({x,y,0});for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<int,3> neighbor{x,y,0};neighbor[axis]+=side?1:-1;if(selected(neighbor[0],neighbor[1],neighbor[2]))continue;
                std::array<RoiSparse::Point,4> q;for(int i=0;i<4;++i){q[i]={double(x),double(y),0};q[i][axis]+=side?.5:-.5;q[i][(axis+1)%3]+=(i==1 || i==2)?.5:-.5;q[i][(axis+2)%3]+=i>=2?.5:-.5;}if(!side)std::swap(q[1],q[3]);builder.AddQuad(q);}
        }return builder.Finish(false);
    };
    vtkNew<vtkRenderer> renderer;vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetMultiSamples(0);window->SetSize(64,64);window->AddRenderer(renderer);renderer->SetBackground(0,0,0);
    auto* camera=renderer->GetActiveCamera();camera->SetPosition(0,0,3);camera->SetFocalPoint(0,0,0);camera->SetViewUp(0,1,0);camera->SetParallelProjection(true);camera->SetParallelScale(2);camera->SetClippingRange(2.75,10);
    std::deque<CapWork> queue;Layer layer;layer.SetCapScheduler([&](CapWork work){const auto i=std::find_if(queue.begin(),queue.end(),[&](const CapWork& old){return old.lifetime==work.lifetime;});if(i==queue.end())queue.push_back(std::move(work));else *i=std::move(work);});renderer->AddViewProp(layer.GetOwnedProp());layer.Bind(renderer);
    unsigned prepared=0;const auto prepareOne=[&]{require(!queue.empty(),"cap request never reached scheduler");auto work=std::move(queue.front());queue.pop_front();std::shared_ptr<const PreparedCaps> result;RoiError error=RoiError::None;try{result=work.prepare([&]{if(work.lifetime->load())throw RoiError::Cancelled;});}catch(RoiError e){error=e;}++prepared;work.publish(std::move(result),error);};
    const auto render=[&]{window->Render();window->WaitForCompletion();Layer::PollFrames();require(vtkOpenGLRenderWindow::SafeDownCast(window)->IsCurrent(),"cap owner polling did not restore actual main context");
        FinishProjectionFrames({{window,&layer}});};
    auto ring=build(true);const auto oldTime=ring->surface->GetMTime();layer.SetInput(ring,roiIdentityMatrix,{1,.7,.15},true);render();require(layer.GetCapWaiting() && layer.GetPending() && queue.size()==1,"CPU cap was not separated from bitmap/frame completion");prepareOne();require(layer.GetPending(),"prepared cap falsely completed visible frame");render();
    require(layer.GetError()==RoiError::None && !layer.GetPending(),"near-cut annular frame failed");
    auto* actor=vtkTexturedActor2D::SafeDownCast(layer.GetOwnedProp());const auto image=[&]{return vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));};
    const auto capture=[&](const char* name){if(captureDirectory){std::filesystem::create_directories(captureDirectory);const auto path=(std::filesystem::path(captureDirectory)/(std::string(name)+".png")).string();vtkNew<vtkPNGWriter> writer;writer->SetFileName(path.c_str());writer->SetInputData(image());writer->Write();require(writer->GetErrorCode()==0,"cap evidence PNG failed");}};
    capture("orthographic-near-annulus");
    Mask reference;reference.width=reference.height=136;reference.values.resize(136*136);
    for(int y=0;y<136;++y)for(int x=0;x<136;++x){const double sx=(x+.5-4)/32-2,sy=(y+.5-4)/32-2;reference.values[y*136+x]=std::abs(sx)<1.5 && std::abs(sy)<1.5 && !(std::abs(sx)<.5 && std::abs(sy)<.5);}
    const auto expected=MakeStroke(reference,{1,.7,.15});const auto* actual=static_cast<unsigned char*>(image()->GetScalarPointer());std::size_t differences=0;
    for(int y=0;y<64;++y)for(int x=0;x<64;++x)for(int k=0;k<4;++k)differences+=actual[(y*64+x)*4+k]!=expected.rgba[((y+2)*68+x+2)*4+k];
    require(differences==0,"actual near-cap annular image differs from independent axis-ray occupancy/stroke reference");
    const auto mtime=image()->GetMTime();render();require(image()->GetMTime()==mtime && queue.empty() && prepared==1,"stationary cap rebuilt or requeued");
    // Independent analytic perspective rays against the eight unit boxes;
    // this reference does not consume the product camera matrix or cap mesh.
    const auto perspective=[&](double nearDistance,double farDistance){
        camera->SetParallelProjection(false);camera->SetViewAngle(60);camera->SetClippingRange(nearDistance,farDistance);render();prepareOne();render();require(!layer.GetPending() && layer.GetError()==RoiError::None,"perspective near/far annular cap failed");
        for(int y=0;y<136;++y)for(int x=0;x<136;++x){const double tangent=std::tan(3.14159265358979323846/6);const std::array<double,3> direction{((x+.5-4)/64-1)*tangent,((y+.5-4)/64-1)*tangent,-1};bool hit=false;
            for(int cy=-1;cy<=1;++cy)for(int cx=-1;cx<=1;++cx)if(cx || cy){double first=nearDistance,last=farDistance;const std::array<double,3> centre{double(cx),double(cy),0},eye{0,0,3};for(int k=0;k<3;++k){if(direction[k]==0){if(std::abs(eye[k]-centre[k])>.5){first=1;last=0;break;}}else{const double a=(centre[k]-.5-eye[k])/direction[k],b=(centre[k]+.5-eye[k])/direction[k];first=std::max(first,std::min(a,b));last=std::min(last,std::max(a,b));}}hit=hit || first<=last;}
            reference.values[y*136+x]=hit;
        }
        const auto truth=MakeStroke(reference,{1,.7,.15});const auto* pixels=static_cast<unsigned char*>(image()->GetScalarPointer());std::size_t mismatch=0;for(int y=0;y<64;++y)for(int x=0;x<64;++x)for(int k=0;k<4;++k)mismatch+=pixels[(y*64+x)*4+k]!=truth.rgba[((y+2)*68+x+2)*4+k];require(mismatch==0,"perspective cap image differs from independent ray-box occupancy");
    };
    perspective(2.75,10);capture("perspective-near-annulus");perspective(.1,3.1);capture("perspective-far-annulus");camera->SetParallelProjection(true);camera->SetClippingRange(2.75,10);render();prepareOne();render();
    // Several newer cameras coalesce without mutating or cancelling the
    // already-prepared immutable entity. The stale result cannot be presented.
    camera->SetClippingRange(2.8,10);render();require(queue.size()==1,"new near plane was not queued");auto stale=std::move(queue.front());queue.pop_front();
    camera->SetClippingRange(2.9,10);render();camera->SetClippingRange(2.95,10);render();require(queue.size()==1 && !stale.lifetime->load(),"camera update cancelled running lifetime or grew queued work");
    auto old=stale.prepare([]{});stale.publish(old,RoiError::None);require(layer.GetPending() && layer.GetCapWaiting(),"stale camera cap falsely became ready");prepareOne();render();require(!layer.GetPending() && layer.GetError()==RoiError::None,"latest coalesced camera did not complete");
    // Camera inside the solid, both near/far cutting it: every sample ray
    // occupies the viewport. There is no intrinsic boundary at the screen rim.
    auto solid=build(false);layer.SetInput(solid,roiIdentityMatrix,{1,.7,.15},true);camera->SetPosition(0,0,0);camera->SetFocalPoint(0,0,-1);camera->SetParallelScale(.125);camera->SetClippingRange(.05,.2);render();prepareOne();render();
    require(!layer.GetPending() && layer.GetError()==RoiError::None,"inside near/far capped frame failed");actual=static_cast<unsigned char*>(image()->GetScalarPointer());for(int i=0;i<64*64;++i)require(actual[i*4+3]==0,"full-viewport occupancy drew a false screen-border ROI edge");require(!solid->isEmpty,"cap visibility changed entity truth");
    camera->SetPosition(20,0,0);camera->SetFocalPoint(20,0,-1);render();require(!layer.GetPending() && layer.GetError()==RoiError::None,"certified OutOfView did not complete independently of entity Empty");
    camera->SetPosition(0,0,3);camera->SetFocalPoint(0,0,0);camera->SetParallelScale(2);camera->SetClippingRange(.1,10);
    GeometryBuilder distant({},{},{},{});for(double x:{-4.,3.})distant.AddQuad({{{x,-.5,0},{x+1,-.5,0},{x+1,.5,0},{x,.5,0}}});auto separated=distant.Finish(false,true);layer.SetInput(separated,roiIdentityMatrix,{1,.7,.15},true);render();require(layer.GetCapWaiting(),"zero mask was silently called Empty without a frustum certificate");prepareOne();render();require(!layer.GetPending() && layer.GetError()==RoiError::None && image()->GetFieldData()->GetArray("RoiSparseCapStats")->GetComponent(0,6)==1 && !separated->isEmpty,"worker-certified separated OutOfView lost its nonempty identity");
    GeometryBuilder tinyBuilder({},{},{},{});tinyBuilder.AddQuad({{{.01,.01,0},{.010001,.01,0},{.010001,.010001,0},{.01,.010001,0}}});auto tiny=tinyBuilder.Finish(false,true);layer.SetInput(tiny,roiIdentityMatrix,{1,.7,.15},true);render();prepareOne();render();require(layer.GetError()==RoiError::Unavailable && !layer.GetPending() && !actor->GetVisibility() && !tiny->isEmpty,"nonempty unresolved subpixel mask was falsely reported Empty/Displayed");
    GeometryBuilder emptyBuilder({},{},{},{});auto empty=emptyBuilder.Finish(true);layer.SetInput(empty,roiIdentityMatrix,{1,.7,.15},true);render();require(!layer.GetPending() && layer.GetError()==RoiError::None && image()->GetFieldData()->GetArray("RoiSparseCapStats")->GetComponent(0,6)==2,"entity Empty was confused with OutOfView or unresolved sampling");
    require(ring->surface->GetMTime()==oldTime,"cap camera work mutated published source faces");layer.SetInput({},roiIdentityMatrix,{1,1,1},false);renderer->RemoveViewProp(layer.GetOwnedProp());layer.Unbind();window->Finalize();Layer::PollFrames();
    std::cout<<"projection-cap-frames: actual annular near cap exact RGBA, static reuse, stale camera/coalesced successor, inside near/far/full viewport without false border and OutOfView passed\n";
}

inline void TestSparseProjectionCapRetirement(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* message){if(!value)throw std::runtime_error(message);};
    const auto totals=[](){auto& t=DisplayBuffers();const std::lock_guard<std::mutex> lock(t.mutex);return std::array<std::size_t,2>{t.cpu,t.textures};};const auto initial=totals();
    std::vector<std::array<std::size_t,2>> memory;
    for(int cycle=0;cycle<20;++cycle){
      {
        GeometryBuilder builder({},{},{},{});GridGeometry3D grid;grid.extent={-2,2,-2,2,-2,2};grid.dimensions={5,5,5};grid.spacing={1,1,1};builder.BeginVoxelSolid(grid,grid.extent);builder.AddSelectedVoxel({0,0,0});
        for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> q{};for(int i=0;i<4;++i){q[i][axis]=side?.5:-.5;q[i][(axis+1)%3]=(i==1 || i==2)?.5:-.5;q[i][(axis+2)%3]=i>=2?.5:-.5;}if(!side)std::swap(q[1],q[3]);builder.AddQuad(q);}auto geometry=builder.Finish(false);std::weak_ptr<const Geometry> weak=geometry;
        vtkNew<vtkRenderer> a,b;vtkNew<vtkRenderWindow> first,second;for(auto* window:{first.GetPointer(),second.GetPointer()}){window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetMultiSamples(0);window->SetSize(64,64);}first->AddRenderer(a);second->AddRenderer(b);
        for(auto* renderer:{a.GetPointer(),b.GetPointer()}){auto* c=renderer->GetActiveCamera();c->SetPosition(0,0,3);c->SetFocalPoint(0,0,0);c->SetViewUp(0,1,0);c->SetParallelProjection(true);c->SetParallelScale(2);c->SetClippingRange(3,10);}b->GetActiveCamera()->SetPosition(3,0,0);
        std::deque<CapWork> jobs;const auto schedule=[&](CapWork work){const auto i=std::find_if(jobs.begin(),jobs.end(),[&](const auto& old){return old.lifetime==work.lifetime;});if(i==jobs.end())jobs.push_back(std::move(work));else *i=std::move(work);};
        Layer left,right,other;for(auto* layer:{&left,&right,&other})layer->SetCapScheduler(schedule);for(auto* layer:{&left,&right}){a->AddViewProp(layer->GetOwnedProp());layer->Bind(a);}b->AddViewProp(other.GetOwnedProp());other.Bind(b);auto shifted=roiIdentityMatrix;shifted[3]=1;
        left.SetInput(geometry,roiIdentityMatrix,{1,0,0},true);right.SetInput(geometry,shifted,{0,1,0},true);other.SetInput(geometry,roiIdentityMatrix,{0,0,1},true);
        const auto render=[&]{
            first->Render();require(vtkOpenGLRenderWindow::SafeDownCast(first)->IsCurrent(),"multi-view cap failed to restore the first actual context on Render return");
            second->Render();require(vtkOpenGLRenderWindow::SafeDownCast(second)->IsCurrent(),"multi-view cap failed to restore the second actual context on Render return");
            // Global frame collection may activate another owned context.
            // Test private mask-render restoration at its own return boundary;
            // synchronize each window separately before testing retirement.
            first->MakeCurrent();first->WaitForCompletion();second->MakeCurrent();second->WaitForCompletion();Layer::PollFrames();
            require(!RenderFrameLifetime::GetHasPending(first) && !RenderFrameLifetime::GetHasPending(second),"multi-view submitted frames remained pending after actual GPU completion/Poll");
        };
        const auto prepare=[&]{while(!jobs.empty()){auto work=std::move(jobs.front());jobs.pop_front();if(work.lifetime->load())continue;try{auto result=work.prepare([&]{if(work.lifetime->load())throw RoiError::Cancelled;});work.publish(std::move(result),RoiError::None);}catch(RoiError e){work.publish({},e);}}};
        vtkRenderWindow* rightWindow=first;
        const auto finish=[&]{FinishProjectionFrames({{first,&left},{rightWindow,&right},{second,&other}});require(!left.GetPending() && !right.GetPending() && !other.GetPending() && left.GetError()==RoiError::None && right.GetError()==RoiError::None && other.GetError()==RoiError::None,"multi-ROI/multi-camera cap image did not complete");};
        render();require(jobs.size()==3,"multi-ROI/view cap requests were lost or merged across bindings");prepare();render();finish();
        const auto image=[](Layer& layer){auto* actor=vtkTexturedActor2D::SafeDownCast(layer.GetOwnedProp());return vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));};
        vtkSmartPointer<vtkImageData> oldLeft=image(left),oldRight=image(right),oldOther=image(other);const auto leftTime=oldLeft->GetMTime(),rightTime=oldRight->GetMTime(),otherTime=oldOther->GetMTime();
        require(oldLeft!=oldRight && oldLeft!=oldOther && std::memcmp(oldLeft->GetScalarPointer(),oldRight->GetScalarPointer(),64*64*4)!=0 && std::memcmp(oldLeft->GetScalarPointer(),oldOther->GetScalarPointer(),64*64*4)!=0,"shared cap target aliased different ROI/view results");
        first->SetSize(80,48);render();require(jobs.size()==2,"one viewport resize invalidated the wrong number of independent cap results");prepare();render();finish();require(image(other)==oldOther && oldOther->GetMTime()==otherTime && oldLeft->GetMTime()==leftTime && oldRight->GetMTime()==rightTime,"cap resize mutated an old image or the other view result");
        a->RemoveViewProp(right.GetOwnedProp());right.Unbind();b->AddViewProp(right.GetOwnedProp());right.Bind(b);rightWindow=second;right.SetInput(geometry,roiIdentityMatrix,{0,1,0},true);render();prepare();render();finish();require(image(right)!=oldRight && oldRight->GetMTime()==rightTime,"cap renderer/context replacement reused or mutated a retired result");
        // A queued request owns no source/read cache after all bindings leave.
        b->GetActiveCamera()->SetClippingRange(2.9,10);render();require(!jobs.empty(),"queued retirement witness absent");
        for(auto* layer:{&left,&right,&other}){a->RemoveViewProp(layer->GetOwnedProp());b->RemoveViewProp(layer->GetOwnedProp());layer->SetInput({},roiIdentityMatrix,{1,1,1},false);layer->Unbind();}geometry.reset();first->Finalize();second->Finalize();Layer::PollFrames();require(weak.expired(),"unstarted cancelled cap queue retained hidden source geometry");jobs.clear();
      }
      Layer::PollFrames();require(totals()==initial,"known cap working/texture reservations failed to retire between cycles");PROCESS_MEMORY_COUNTERS_EX counters{};counters.cb=sizeof(counters);if(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),sizeof(counters)))memory.push_back({counters.WorkingSetSize,counters.PrivateUsage});
    }
    require(memory.size()==20,"twenty cap cycles did not all record process memory");
    for(std::size_t i=0;i<memory.size();++i)std::cout<<"cap-retire-memory cycle="<<i<<" working_set="<<memory[i][0]<<" private_bytes="<<memory[i][1]<<"\n";
    std::cout<<"projection-cap-retirement: 20 multi-ROI/two-camera cap/resize/context-rebind/queued-cancel cycles; old snapshots unchanged, tracked arrays/textures returned to starting totals (not complete device memory release)\n";
}
