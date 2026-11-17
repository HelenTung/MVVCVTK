#include "RoiSparseProjectionView.h"
#include "Data/RoiTypes.h"
#include "RoiSparseMaskStroke.h"
#include "Render/Support/RenderFrameLifetime.h"
#include <vtkActor.h>
#include <vtkActor2D.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#include <vtkCommand.h>
#include <vtkCoordinate.h>
#include <vtkDoubleArray.h>
#include <vtkFieldData.h>
#include <vtkFloatArray.h>
#include <vtkImageData.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPolyDataMapper2D.h>
#include <vtkProperty.h>
#include <vtkProperty2D.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkTexture.h>
#include <vtkTexturedActor2D.h>
#include <vtkWeakPointer.h>
#ifndef GLAD_API_CALL_EXPORT
#define GLAD_API_CALL_EXPORT
#endif
#include <vtk_glad.h>
#include <chrono>
#include <cstring>
#include <map>
#include <thread>

namespace RoiSparseProjection {
namespace {
double Now(){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}
thread_local std::function<void(std::uint64_t,std::uint64_t)> capPreparationObserver;
struct Key final {
    std::uint64_t geometry=0;const vtkCamera* camera=nullptr;vtkMTimeType context=0;
    int width=0,height=0,x=0,y=0,dpi=0;
    std::array<double,16> model{},view{},projection{};std::array<double,3> colour{};
    bool operator==(const Key& b)const{return geometry==b.geometry && camera==b.camera && context==b.context && width==b.width && height==b.height && x==b.x && y==b.y && dpi==b.dpi && model==b.model && view==b.view && projection==b.projection && colour==b.colour;}
};
struct FrameUse final {
    GeometrySnapshot geometry;vtkSmartPointer<vtkImageData> image;
    vtkSmartPointer<vtkTexture> texture;vtkSmartPointer<vtkPolyDataMapper2D> mapper;
    // Keep the shared offscreen context owner alive until this submitted use
    // completes, including removal/rebinding before the window EndEvent.
    std::shared_ptr<void> resource;
    std::shared_ptr<BufferReservation> buffers;
    std::shared_ptr<const void> auxiliary;
    std::shared_ptr<const PreparedCaps> caps;
};
class ViewResource;
struct State final {
    GeometrySnapshot geometry;std::array<double,16> model=roiIdentityMatrix;std::array<double,3> colour=InteractionTheme::unselected;
    vtkWeakPointer<vtkRenderer> renderer;std::shared_ptr<ViewResource> resource;
    std::shared_ptr<RenderFrameLifetime> frames;vtkSmartPointer<vtkImageData> image;
    std::shared_ptr<BufferReservation> imageBuffers;
    vtkSmartPointer<vtkTexture> texture=vtkSmartPointer<vtkTexture>::New();
    vtkSmartPointer<vtkPolyDataMapper2D> mapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();
    vtkSmartPointer<vtkTexturedActor2D> actor;
    std::function<void()> notify;std::function<void(CapWork)> schedule;
    std::shared_ptr<std::atomic<bool>> capLifetime;
    std::shared_ptr<const PreparedCaps> caps;
    bool capWaiting=false,hasCapKey=false,hasRequestedCap=false;Key capKey,requestedCapKey;
    std::uint64_t capSerial=0;
    void CancelCaps(){if(capLifetime)capLifetime->store(true);capLifetime.reset();caps.reset();capWaiting=false;hasCapKey=false;hasRequestedCap=false;}
    RoiError error=RoiError::None;
    bool visible=false,pending=false,bound=false,hasKey=false;Key key;
    std::uint64_t generation=0,builds=0;std::thread::id owner=std::this_thread::get_id();
    void Changed()noexcept{try{if(notify)notify();}catch(...) {}}
    void Fail(RoiError e)noexcept{const bool changed=error!=e || pending;++generation;error=e;pending=false;hasKey=false;if(actor)actor->SetVisibility(false);if(changed)Changed();}
};
Key MakeKey(const State&,vtkRenderer*);
RoiSparse::Matrix Multiply(const RoiSparse::Matrix& a,const RoiSparse::Matrix& b){RoiSparse::Matrix out{};vtkMatrix4x4::Multiply4x4(a.data(),b.data(),out.data());return out;}
RoiSparse::Matrix SourceToClip(const Key& key){return Multiply(key.projection,Multiply(key.view,key.model));}
// The opaque source faces supply depth-independent occupancy. Cap triangles
// are already CPU-clipped to the other five halfspaces and drawn in sample
// coordinates, so floating near-plane rounding cannot remove a closure face.
class CapActor final:public vtkActor2D {
public:
    static CapActor* New();vtkTypeMacro(CapActor,vtkActor2D);
    int RenderOpaqueGeometry(vtkViewport*)override{return 0;}
    int RenderOverlay(vtkViewport* viewport)override{
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());if(!window)throw RoiError::Unavailable;
        auto* gl=window->GetState();vtkOpenGLState::ScopedglDepthMask mask(gl);vtkOpenGLState::ScopedglEnableDisable test(gl,GL_DEPTH_TEST),blend(gl,GL_BLEND);
        gl->vtkglDepthMask(GL_FALSE);gl->vtkglDisable(GL_DEPTH_TEST);gl->vtkglDisable(GL_BLEND);
        return this->Superclass::RenderOverlay(viewport);
    }
};
vtkStandardNewMacro(CapActor);
class ImageActor final:public vtkTexturedActor2D {
public:
    static ImageActor* New();vtkTypeMacro(ImageActor,vtkTexturedActor2D);
    std::weak_ptr<State> state;
    int RenderOpaqueGeometry(vtkViewport*)override{return 0;}
    int RenderTranslucentPolygonalGeometry(vtkViewport*)override{return 0;}
    int RenderOverlay(vtkViewport* viewport)override{
        const auto s=state.lock();if(!s || !s->bound || !s->visible || !s->image || !s->hasKey)return 0;
        try{
            if(s->owner!=std::this_thread::get_id())throw RoiError::WrongThread;
            auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());if(!window)throw RoiError::Unavailable;window->MakeCurrent();if(!window->IsCurrent())throw RoiError::Unavailable;
            if(!s->renderer || !(MakeKey(*s,s->renderer)==s->key)){s->hasKey=false;s->pending=true;s->actor->SetVisibility(false);s->Changed();return 0;}
            const auto generation=s->generation;auto use=std::make_shared<FrameUse>(FrameUse{s->geometry,s->image,s->texture,s->mapper,s->resource,s->imageBuffers,{},s->caps});
            const std::weak_ptr<State> weak=s;
            // Explicitly pin 2D arrays/texture and ROI readers; the Host tracker
            // does not automatically traverse a vtkTexturedActor2D pipeline.
            if(!s->frames || !s->frames->QueueCompletion([weak,generation,use](RenderInternal::FrameOutcome outcome){
                const auto current=weak.lock();if(!current || !current->bound || current->generation!=generation)return;
                if(!outcome.isSucceeded || !outcome.frameId){current->Fail(RoiError::Unavailable);return;}
                // Back-buffer/candidate validation is not an accepted visible
                // frame. Keep pending until the real presented frame finishes.
                if(!outcome.isPresented)return;
                try{if(!current->renderer || !(MakeKey(*current,current->renderer)==current->key)){
                    current->hasKey=false;current->pending=true;current->actor->SetVisibility(false);current->Changed();return;
                }}catch(...){current->Fail(RoiError::Unavailable);return;}
                if(current->pending){current->pending=false;current->error=RoiError::None;current->Changed();}
            }))throw RoiError::Unavailable;
            auto* gl=window->GetState();vtkOpenGLState::ScopedglDepthMask depth(gl);vtkOpenGLState::ScopedglEnableDisable depthTest(gl,GL_DEPTH_TEST),blend(gl,GL_BLEND);vtkOpenGLState::ScopedglBlendFuncSeparate function(gl);
            gl->vtkglDepthMask(GL_FALSE);gl->vtkglDisable(GL_DEPTH_TEST);gl->vtkglEnable(GL_BLEND);gl->vtkglBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
            const int rendered=this->Superclass::RenderOverlay(viewport);if(rendered<=0 || glGetError()!=GL_NO_ERROR)throw RoiError::Unavailable;return rendered;
        }catch(RoiError e){s->Fail(e);}catch(const std::bad_alloc&){s->Fail(RoiError::TooLarge);}catch(...){s->Fail(RoiError::Unavailable);}return 0;
    }
};
vtkStandardNewMacro(ImageActor);
Key MakeKey(const State& state,vtkRenderer* renderer){
    Key key;auto* window=vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow());auto* camera=renderer->GetActiveCamera();if(!window || !camera)throw RoiError::Unavailable;
    renderer->GetTiledSizeAndOrigin(&key.width,&key.height,&key.x,&key.y);key.dpi=window->GetDPI();key.context=window->GetContextCreationTime();key.camera=camera;key.geometry=state.geometry->version;key.model=state.model;key.colour=state.colour;
    if(key.width<=0 || key.height<=0 || key.width>(INT_MAX-8)/2 || key.height>(INT_MAX-8)/2)throw RoiError::TooLarge;
    std::copy_n(camera->GetModelViewTransformMatrix()->GetData(),16,key.view.begin());std::copy_n(camera->GetProjectionTransformMatrix(renderer->GetTiledAspectRatio(),-1,1)->GetData(),16,key.projection.begin());
    if(!std::all_of(key.view.begin(),key.view.end(),[](double value){return std::isfinite(value);}) || !std::all_of(key.projection.begin(),key.projection.end(),[](double value){return std::isfinite(value);}))throw RoiError::InvalidGeometry;return key;
}
struct CapPixels final {std::shared_ptr<BufferReservation> buffers;vtkSmartPointer<vtkPolyData> data;std::size_t bytes=0;};
CapPixels ProjectCaps(const PreparedCaps& caps,const RoiSparse::Matrix& matrix,int width,int height,const std::function<void()>& check){
    std::size_t work=0;const auto tick=[&]{if(check && (++work&4095)==0)check();};if(check)check();
    std::size_t triangles=0;for(const auto& cap:caps.planes)if(cap)triangles=Sum(triangles,std::size_t(cap->triangles->GetNumberOfPolys()));
    CapPixels result;result.buffers=std::make_shared<BufferReservation>();
    // Five homogeneous clipping planes add at most five vertices per source
    // triangle. Sixteen is a checked conservative storage bound, not growth.
    const auto layout=GetCapProjectionLayout(triangles);result.bytes=layout.bytes;result.buffers->Resize(result.bytes,0);
    vtkNew<vtkPoints> points;points->SetDataTypeToDouble();points->Allocate(vtkIdType(layout.points));
    vtkNew<vtkCellArray> cells;cells->AllocateEstimate(vtkIdType(layout.cells),3);
    using H=std::array<double,4>;
    for(int depth=0;depth<2;++depth)if(const auto& cap=caps.planes[depth]){
        auto* mesh=cap->triangles.GetPointer();vtkIdType n=0;const vtkIdType* ids=nullptr;vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(mesh->GetPolys()->NewIterator());
        for(iterator->GoToFirstCell();!iterator->IsDoneWithTraversal();iterator->GoToNextCell()){iterator->GetCurrentCell(n,ids);
            tick();if(n!=3)throw RoiError::InvalidGeometry;std::array<H,16> a{},b{};std::size_t count=3;
            for(int i=0;i<3;++i){double uv[3];mesh->GetPoint(ids[i],uv);const auto source=RoiSparse::Add(cap->origin,RoiSparse::Add(RoiSparse::Scale(cap->u,uv[0]),RoiSparse::Scale(cap->v,uv[1])));
                for(int row=0;row<4;++row){a[i][row]=matrix[row*4+3];for(int k=0;k<3;++k)a[i][row]=std::fma(matrix[row*4+k],source[k],a[i][row]);if(!std::isfinite(a[i][row]))throw RoiError::Unavailable;}}
            for(int plane=0;plane<6 && count;++plane){if(plane==4+depth)continue;
                // Clip X/Y to the expanded mask, not to the final viewport.
                // Otherwise a full-viewport cap invents an ROI screen rim.
                const double expansion=plane<4?1.+4./(plane<2?width:height):1.;
                const auto value=[&](const H& p){return p[3]*expansion+(plane%2?-p[plane/2]:p[plane/2]);};std::size_t next=0;
                const auto push=[&](const H& p){if(next>=b.size())throw RoiError::Unavailable;b[next++]=p;};
                for(std::size_t i=0;i<count;++i){const auto& p=a[i];const auto& q=a[(i+1)%count];const double dp=value(p),dq=value(q);if(!std::isfinite(dp) || !std::isfinite(dq))throw RoiError::Unavailable;
                    if(dp>=0)push(p);if((dp<0 && dq>0)||(dp>0 && dq<0)){const double t=dp/(dp-dq);H cross;for(int k=0;k<4;++k)cross[k]=p[k]+(q[k]-p[k])*t;push(cross);}}
                count=next;a=b;
            }
            if(count<3)continue;std::array<vtkIdType,16> polygon{};
            for(std::size_t i=0;i<count;++i){if(!(a[i][3]>0))throw RoiError::Unavailable;polygon[i]=points->InsertNextPoint((a[i][0]/a[i][3]+1)*width+4,(a[i][1]/a[i][3]+1)*height+4,0);}
            for(std::size_t i=1;i+1<count;++i){const vtkIdType triangle[]{polygon[0],polygon[i],polygon[i+1]};cells->InsertNextCell(3,triangle);}
        }
    }
    result.data=vtkSmartPointer<vtkPolyData>::New();result.data->SetPoints(points);result.data->SetPolys(cells);return result;
}
void RequestCaps(const std::shared_ptr<State>& state,const Key& key,const DepthClipPlan& plan,bool verifyFrustum){
    if(state->hasRequestedCap && state->requestedCapKey==key)return;
    if(!state->schedule || !state->capLifetime)throw RoiError::Unavailable;
    if(state->capSerial==UINT64_MAX)throw RoiError::TooLarge;
    const auto geometry=state->geometry;const auto lifetime=state->capLifetime;const auto matrix=SourceToClip(key);
    CapWork work;work.lifetime=lifetime;work.serial=++state->capSerial;
    // Queued work owns no display read lease: the visible State pins it until
    // execution starts. Hide/source exit can retire an unstarted request
    // immediately; an executing request locks and pins its own immutable use.
    work.prepare=[weakGeometry=std::weak_ptr<const Geometry>(geometry),plan,matrix,key,verifyFrustum,serial=work.serial,observer=capPreparationObserver](const std::function<void()>& check){
        const auto geometry=weakGeometry.lock();if(!geometry)throw RoiError::Cancelled;
        if(observer)observer(geometry->version,serial);if(check)check();
        auto result=std::make_shared<PreparedCaps>();
        for(int depth=0;depth<2;++depth)if(plan.needed[depth]){
            if(check)check();const auto cut=CutSurfacePlane(*geometry,plan.origins[depth],plan.normals[depth],check);
            result->planes[depth]=std::make_shared<const PlaneCap>(PreparePlaneCap(*geometry,cut,check));
        }
        auto projected=ProjectCaps(*result,matrix,key.width,key.height,check);result->projectedBuffers=std::move(projected.buffers);result->projectedTriangles=std::move(projected.data);result->projectedBytes=projected.bytes;
        if(verifyFrustum){result->frustumExcluded=GetFrustumExcluded(*geometry,matrix,result->planes,check);result->frustumChecked=true;}
        return result;
    };
    work.publish=[weak=std::weak_ptr<State>(state),key,lifetime](std::shared_ptr<const PreparedCaps> result,RoiError error){
        const auto current=weak.lock();if(!current || !current->bound || !current->visible || lifetime->load() || current->capLifetime!=lifetime)return;
        if(current->owner!=std::this_thread::get_id())throw RoiError::WrongThread;
        // A stale completed camera is never installed. Its queued successor
        // keeps its position in the shared worker FIFO and remains pending.
        try{if(!current->renderer || !(MakeKey(*current,current->renderer)==key))return;}
        catch(RoiError e){current->hasRequestedCap=false;current->capWaiting=false;current->Fail(e);return;}
        catch(...){current->hasRequestedCap=false;current->capWaiting=false;current->Fail(RoiError::Unavailable);return;}
        current->hasRequestedCap=false;current->capWaiting=false;
        if(error!=RoiError::None || !result){current->Fail(error==RoiError::None?RoiError::Unavailable:error);return;}
        current->caps=std::move(result);current->capKey=key;current->hasCapKey=true;current->hasKey=false;current->pending=true;current->error=RoiError::None;current->Changed();
    };
    state->requestedCapKey=key;state->hasRequestedCap=true;state->capWaiting=true;state->hasKey=false;state->pending=true;
    state->actor->SetVisibility(false);++state->generation;state->Changed();
    try{state->schedule(std::move(work));}catch(...){state->hasRequestedCap=false;state->capWaiting=false;throw;}
}
class ViewResource final:public std::enable_shared_from_this<ViewResource> {
public:
    vtkWeakPointer<vtkRenderer> renderer;vtkSmartPointer<vtkCallbackCommand> callback=vtkSmartPointer<vtkCallbackCommand>::New();unsigned long tag=0;
    std::vector<std::weak_ptr<State>> layers;std::thread::id owner=std::this_thread::get_id();bool rendering=false;
    vtkSmartPointer<vtkRenderWindow> offscreen;vtkSmartPointer<vtkRenderer> scene;
    vtkSmartPointer<vtkActor> surface;vtkSmartPointer<vtkPolyDataMapper> surfaceMapper;
    vtkSmartPointer<CapActor> capActor;vtkSmartPointer<vtkPolyDataMapper2D> capMapper;
    vtkSmartPointer<vtkCamera> camera;vtkSmartPointer<vtkMatrix4x4> matrix;
    vtkSmartPointer<vtkCallbackCommand> targetErrors=vtkSmartPointer<vtkCallbackCommand>::New();bool targetError=false;
    BufferReservation targetBuffers,geometryBuffers;std::size_t targetPixels=0,geometryCapacity=0;
    explicit ViewResource(vtkRenderer* target):renderer(target){
        callback->SetClientData(this);callback->SetCallback([](vtkObject*,unsigned long,void* value,void*)noexcept{
            auto* self=static_cast<ViewResource*>(value);try{const auto hold=self->shared_from_this();hold->Start();}catch(const std::bad_alloc&){self->FailAll(RoiError::TooLarge);}catch(...){self->FailAll(RoiError::Unavailable);}});
        tag=target->AddObserver(vtkCommand::StartEvent,callback,-.1f);
    }
    ~ViewResource(){if(renderer && tag)renderer->RemoveObserver(tag);Close();}
    void FailAll(RoiError error)noexcept{for(const auto& weak:layers)if(auto state=weak.lock())state->Fail(error);}
    void Close()noexcept{
        try{if(offscreen){
            auto* gl=vtkOpenGLRenderWindow::SafeDownCast(offscreen);const bool preserve=gl && !gl->IsCurrent();if(preserve)gl->PushContext();
            try{offscreen->MakeCurrent();if(surfaceMapper)surfaceMapper->ReleaseGraphicsResources(offscreen);if(capMapper)capMapper->ReleaseGraphicsResources(offscreen);if(scene)scene->RemoveAllViewProps();offscreen->Finalize();}catch(...){if(preserve)gl->PopContext();throw;}
            if(preserve)gl->PopContext();offscreen=nullptr;scene=nullptr;surface=nullptr;surfaceMapper=nullptr;capMapper=nullptr;capActor=nullptr;camera=nullptr;matrix=nullptr;
        }}catch(...) {offscreen=nullptr;scene=nullptr;surface=nullptr;surfaceMapper=nullptr;capMapper=nullptr;capActor=nullptr;camera=nullptr;matrix=nullptr;}
        targetBuffers.Resize(0,0);geometryBuffers.Resize(0,0);geometryCapacity=0;targetPixels=0;
    }
    void Remove(State* state)noexcept{
        layers.erase(std::remove_if(layers.begin(),layers.end(),[&](const auto& weak){const auto alive=weak.lock();return !alive || alive.get()==state;}),layers.end());
        if(layers.empty() && renderer && tag){renderer->RemoveObserver(tag);tag=0;}
    }
    void EnsureTarget(int width,int height){
        const auto count=Product(Sum(Product(std::size_t(width),2),8),Sum(Product(std::size_t(height),2),8));
        // Estimate known overlapping arrays without imposing a byte quota.
        (void)Product(count,10);
        // Two single-sample RGBA/depth framebuffers, plus equal resize staging
        // allowance. Driver-owned overhead is not claimed as measured VRAM.
        // Resize keeps both old and requested capacities admitted until Render.
        targetPixels=std::max(targetPixels,count);targetBuffers.Resize(0,Product(targetPixels,32));
        if(!offscreen){
            offscreen=vtkSmartPointer<vtkRenderWindow>::New();offscreen->SetOffScreenRendering(1);offscreen->SetShowWindow(false);offscreen->SetMultiSamples(0);offscreen->SetSize(1,1);
            targetErrors->SetClientData(&targetError);targetErrors->SetCallback([](vtkObject*,unsigned long,void* value,void*)noexcept{*static_cast<bool*>(value)=true;});offscreen->AddObserver(vtkCommand::ErrorEvent,targetErrors);
            scene=vtkSmartPointer<vtkRenderer>::New();camera=vtkSmartPointer<vtkCamera>::New();scene->SetActiveCamera(camera);scene->SetBackground(0,0,0);scene->SetUseFXAA(false);offscreen->AddRenderer(scene);
            surface=vtkSmartPointer<vtkActor>::New();surfaceMapper=vtkSmartPointer<vtkPolyDataMapper>::New();surfaceMapper->AddObserver(vtkCommand::ErrorEvent,targetErrors);surfaceMapper->ScalarVisibilityOff();surface->SetMapper(surfaceMapper);surface->GetProperty()->LightingOff();surface->GetProperty()->SetColor(1,1,1);surface->PickableOff();matrix=vtkSmartPointer<vtkMatrix4x4>::New();surface->SetUserMatrix(matrix);scene->AddActor(surface);
            capActor=vtkSmartPointer<CapActor>::New();capMapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();capMapper->ScalarVisibilityOff();capMapper->AddObserver(vtkCommand::ErrorEvent,targetErrors);capActor->SetMapper(capMapper);capActor->GetPositionCoordinate()->SetCoordinateSystemToDisplay();capActor->SetPosition(0,0);capActor->GetProperty()->SetColor(1,1,1);capActor->GetProperty()->SetOpacity(1);capActor->PickableOff();scene->AddActor2D(capActor);capActor->SetVisibility(false);offscreen->Render();
        }
        offscreen->MakeCurrent();GLint maximum=0;glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE,&maximum);if(width*2+8>maximum || height*2+8>maximum)throw RoiError::TooLarge;offscreen->SetSize(width*2+8,height*2+8);
    }
    void Update(const std::shared_ptr<State>& state,vtkRenderer* target){
        if(!state->bound || !state->visible || !state->geometry || !state->geometry->surface)return;
        const auto key=MakeKey(*state,target);if(state->hasKey && key==state->key){state->actor->SetVisibility(true);return;}
        if(!state->pending){state->pending=true;state->Changed();}const double began=Now();
        const auto sourceToClip=SourceToClip(key);const auto plan=GetDepthClipPlan(*state->geometry,sourceToClip);
        if(state->capWaiting && state->hasRequestedCap && state->requestedCapKey==key)return;
        const bool requiresCap=!plan.outside && !plan.entityEmpty && (plan.needed[0] || plan.needed[1]);
        if(requiresCap && (!state->hasCapKey || !(state->capKey==key))){RequestCaps(state,key,plan,false);return;}
        if(state->capWaiting){state->capWaiting=false;state->hasRequestedCap=false;state->Changed();}
        const int sampleWidth=key.width*2+8,sampleHeight=key.height*2+8;
        const auto count=Product(std::size_t(sampleWidth),std::size_t(sampleHeight));
        const auto finalBytes=Product(Product(std::size_t(key.width),std::size_t(key.height)),4);
        BufferReservation temporary;temporary.Resize(Product(count,7),0);
        auto installed=std::make_shared<BufferReservation>();installed->Resize(finalBytes,finalBytes);
        Mask mask;mask.width=sampleWidth;mask.height=sampleHeight;mask.values.resize(count,0);std::size_t occupied=0;
        if(!plan.outside && !plan.entityEmpty){
            targetError=false;EnsureTarget(key.width,key.height);if(targetError)throw RoiError::Unavailable;
            const auto surfaceBytes=Sum(Product(std::size_t(state->geometry->surface->GetNumberOfPoints()),3*sizeof(double)),Product(std::size_t(state->geometry->surface->GetPolys()->GetNumberOfConnectivityIds()),sizeof(vtkIdType)));
            const bool currentCaps=state->hasCapKey && state->capKey==key && bool(state->caps);
            const auto capBytes=currentCaps?state->caps->projectedBytes:0;
            geometryCapacity=std::max(geometryCapacity,Product(Sum(surfaceBytes,capBytes),3));geometryBuffers.Resize(0,geometryCapacity);
            surfaceMapper->SetInputData(state->geometry->surface);matrix->DeepCopy(state->model.data());
            capMapper->SetInputData(currentCaps?state->caps->projectedTriangles.GetPointer():nullptr);capActor->SetVisibility(currentCaps && state->caps->projectedTriangles && state->caps->projectedTriangles->GetNumberOfPolys()>0);
            camera->DeepCopy(target->GetActiveCamera());
            // The copied GL projection includes the main camera UserTransform.
            // Clear it before installing that baked matrix to avoid applying it
            // twice. Halo expansion scales X/Y only: central sample rays match.
            camera->SetUserTransform(nullptr);vtkNew<vtkMatrix4x4> projection;projection->DeepCopy(key.projection.data());
            for(int k=0;k<4;++k){projection->SetElement(0,k,key.projection[k]*(double(key.width)*2/sampleWidth));projection->SetElement(1,k,key.projection[4+k]*(double(key.height)*2/sampleHeight));}
            camera->SetExplicitProjectionTransformMatrix(projection);camera->SetUseExplicitProjectionTransformMatrix(true);camera->Modified();
            // No Query, worker wait, recursive main Render or production frame
            // completion wait. Readback completes only this private mask use.
            offscreen->Render();offscreen->MakeCurrent();if(targetError || glGetError()!=GL_NO_ERROR)throw RoiError::Unavailable;
            std::unique_ptr<unsigned char[]> pixels(offscreen->GetRGBACharPixelData(0,0,sampleWidth-1,sampleHeight-1,0));if(!pixels)throw RoiError::Unavailable;
            surfaceMapper->SetInputData(nullptr);capMapper->SetInputData(nullptr);capActor->SetVisibility(false);
            for(std::size_t i=0;i<count;++i){const auto value=pixels[i*4];if((value!=0 && value!=255) || pixels[i*4+1]!=value || pixels[i*4+2]!=value)throw RoiError::Unavailable;occupied+=mask.values[i]=value!=0;}
            if(!occupied){
                if(!currentCaps || !state->caps->frustumChecked){state->hasRequestedCap=false;RequestCaps(state,key,plan,true);return;}
                if(!state->caps->frustumExcluded)throw RoiError::Unavailable;
            }
        }
        auto stroke=MakeStroke(mask,state->colour);auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(key.width,key.height,1);image->AllocateScalars(VTK_UNSIGNED_CHAR,4);if(!image->GetScalarPointer())throw RoiError::TooLarge;
        auto* rgba=static_cast<unsigned char*>(image->GetScalarPointer());const std::size_t haloRow=std::size_t(key.width+4)*4;
        for(int y=0;y<key.height;++y)std::memcpy(rgba+std::size_t(y)*key.width*4,stroke.rgba.data()+std::size_t(y+2)*haloRow+8,std::size_t(key.width)*4);
        vtkNew<vtkDoubleArray> stats;stats->SetName("RoiSparseProjectionStats");stats->SetNumberOfComponents(7);const double values[]{double(key.width),double(key.height),double(stroke.unitEdges),double(++state->builds),Now()-began,double(occupied),double(stroke.partialPixels)};stats->InsertNextTuple(values);image->GetFieldData()->AddArray(stats);
        vtkNew<vtkDoubleArray> capStats;capStats->SetName("RoiSparseCapStats");capStats->SetNumberOfComponents(7);const bool currentCaps=state->hasCapKey && state->capKey==key && state->caps;
        // Last component: 0 sampled occupancy, 1 certified OutOfView, 2 entity
        // Empty. Nonempty unresolved sampling fails before image installation.
        const double capValues[]{double(key.geometry),double(state->capSerial),currentCaps && state->caps->planes[0]?double(state->caps->planes[0]->outputTriangles):0.,currentCaps && state->caps->planes[1]?double(state->caps->planes[1]->outputTriangles):0.,double(plan.outside),double(plan.entityEmpty),double(plan.entityEmpty?2:occupied==0?1:0)};capStats->InsertNextTuple(capValues);image->GetFieldData()->AddArray(capStats);
        vtkNew<vtkPoints> points;points->InsertNextPoint(0,0,0);points->InsertNextPoint(key.width,0,0);points->InsertNextPoint(key.width,key.height,0);points->InsertNextPoint(0,key.height,0);
        vtkNew<vtkCellArray> triangles;vtkIdType a[]{0,1,2},b[]{0,2,3};triangles->InsertNextCell(3,a);triangles->InsertNextCell(3,b);vtkNew<vtkFloatArray> uv;uv->SetNumberOfComponents(2);const float coordinates[][2]{{0,0},{1,0},{1,1},{0,1}};for(const auto& value:coordinates)uv->InsertNextTypedTuple(value);
        vtkNew<vtkPolyData> quad;quad->SetPoints(points);quad->SetPolys(triangles);quad->GetPointData()->SetTCoords(uv);
        state->mapper->SetInputData(quad);state->texture->SetInputData(image);state->image=image;state->imageBuffers=std::move(installed);state->key=key;state->hasKey=true;state->error=RoiError::None;++state->generation;
        // Quad coordinates are viewport-local; vtkActor2D's Display position
        // is window-absolute and must compensate the viewport origin once.
        state->actor->SetPosition(key.x,key.y);state->actor->SetVisibility(true);
    }
    void Start(){
        if(rendering || owner!=std::this_thread::get_id())return;rendering=true;
        struct Guard{ViewResource& self;~Guard(){self.rendering=false;}} guard{*this};auto* target=renderer.GetPointer();if(!target)return;
        vtkSmartPointer<vtkOpenGLRenderWindow> main=vtkOpenGLRenderWindow::SafeDownCast(target->GetRenderWindow());if(!main)return;const auto creation=main->GetContextCreationTime();
        std::vector<std::shared_ptr<State>> current;for(const auto& weak:layers)if(auto layer=weak.lock())current.push_back(std::move(layer));
        for(const auto& state:current){try{Update(state,target);}catch(RoiError e){Close();state->Fail(e);}catch(const std::bad_alloc&){Close();state->Fail(RoiError::TooLarge);}catch(...){Close();state->Fail(RoiError::Unavailable);}}
        // Restore the actual main context on success, failure and resize, before
        // returning to the already-running main renderer (not a later Render).
        try{main->MakeCurrent();if(!main->IsCurrent() || main->GetContextCreationTime()!=creation)throw RoiError::Unavailable;}catch(...){for(const auto& state:current)state->Fail(RoiError::Unavailable);}
    }
};
thread_local std::map<vtkRenderer*,std::weak_ptr<ViewResource>> resources;
std::shared_ptr<ViewResource> Acquire(vtkRenderer* renderer){
    for(auto i=resources.begin();i!=resources.end();)if(i->second.expired())i=resources.erase(i);else ++i;
    auto& weak=resources[renderer];if(auto live=weak.lock())if(live->renderer.GetPointer()==renderer && live->tag)return live;
    auto next=std::make_shared<ViewResource>(renderer);weak=next;return next;
}
} // namespace
CapProjectionLayout GetCapProjectionLayout(std::size_t triangles){
    CapProjectionLayout result;result.points=result.cells=Product(triangles,16);result.connections=Product(result.cells,3);result.offsets=Sum(result.cells,1);
    for(auto count:{result.points,result.cells,result.connections,result.offsets})if(count>std::size_t(VTK_ID_MAX))throw RoiError::TooLarge;
    result.bytes=Sum(Product(result.points,3*sizeof(double)),Product(Sum(result.connections,result.offsets),sizeof(vtkIdType)));return result;
}
void SetCapPreparationObserverForTesting(std::function<void(std::uint64_t,std::uint64_t)> observer){capPreparationObserver=std::move(observer);}
class Layer::Impl final {public:std::shared_ptr<State> state=std::make_shared<State>();};
Layer::Layer():m_impl(std::make_shared<Impl>()){
    auto& s=*m_impl->state;auto actor=vtkSmartPointer<ImageActor>::New();actor->state=m_impl->state;s.actor=actor;s.actor->SetMapper(s.mapper);s.actor->SetTexture(s.texture);s.actor->PickableOff();s.actor->GetProperty()->SetColor(1,1,1);s.actor->GetProperty()->SetOpacity(1);s.actor->GetProperty()->SetDisplayLocationToForeground();s.actor->GetPositionCoordinate()->SetCoordinateSystemToDisplay();s.actor->SetPosition(0,0);s.actor->SetVisibility(false);s.texture->SetColorModeToDirectScalars();s.texture->PremultipliedAlphaOff();s.texture->InterpolateOff();s.texture->RepeatOff();s.texture->EdgeClampOn();
}
Layer::~Layer(){m_impl->state->schedule={};Unbind();m_impl->state->notify={};}
vtkSmartPointer<vtkProp> Layer::GetOwnedProp()const{return m_impl->state->actor;}
void Layer::Bind(vtkRenderer* renderer){
    auto& s=*m_impl->state;if(s.owner!=std::this_thread::get_id())throw RoiError::WrongThread;if(s.bound && s.renderer.GetPointer()==renderer)return;Unbind();if(!renderer)return;
    // A texture/mapper belongs to this binding. Old submitted frames retain
    // their objects instead of reusing a GL object across renderer contexts.
    s.texture=vtkSmartPointer<vtkTexture>::New();s.texture->SetColorModeToDirectScalars();s.texture->PremultipliedAlphaOff();s.texture->InterpolateOff();s.texture->RepeatOff();s.texture->EdgeClampOn();
    s.mapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();s.actor->SetMapper(s.mapper);s.actor->SetTexture(s.texture);
    s.renderer=renderer;s.capLifetime=std::make_shared<std::atomic<bool>>(false);s.frames=RenderFrameLifetime::Create(renderer);s.resource=Acquire(renderer);s.bound=true;s.hasKey=false;s.pending=s.visible && bool(s.geometry);s.resource->layers.push_back(m_impl->state);
}
void Layer::Unbind()noexcept{
    auto& s=*m_impl->state;s.CancelCaps();s.bound=false;++s.generation;s.actor->SetVisibility(false);if(s.resource)s.resource->Remove(&s);s.resource.reset();s.renderer=nullptr;s.frames.reset();s.hasKey=false;s.pending=false;s.image=nullptr;
    s.actor->SetTexture(nullptr);s.actor->SetMapper(nullptr);s.texture=nullptr;s.mapper=nullptr;s.imageBuffers.reset();
}
void Layer::SetInput(GeometrySnapshot geometry,const std::array<double,16>& model,const std::array<double,3>& colour,bool visible){
    auto& s=*m_impl->state;if(s.owner!=std::this_thread::get_id())throw RoiError::WrongThread;
    const bool becameVisible=visible && !s.visible;const bool changed=s.geometry!=geometry || s.model!=model || s.colour!=colour;
    const bool geometryChanged=s.geometry!=geometry;const bool wasWaiting=s.capWaiting;
    if(geometryChanged || !visible)s.CancelCaps();
    s.geometry=std::move(geometry);s.model=model;s.colour=colour;s.visible=visible && bool(s.geometry);
    if(s.bound && s.visible && !s.capLifetime)s.capLifetime=std::make_shared<std::atomic<bool>>(false);
    if(wasWaiting && !s.capWaiting)s.Changed();
    if(changed){++s.generation;s.hasKey=false;s.pending=s.visible;s.error=RoiError::None;s.actor->SetVisibility(false);s.image=nullptr;}
    else if(becameVisible && s.geometry){++s.generation;s.pending=true;}
    if(!s.visible){s.actor->SetVisibility(false);s.pending=false;}
}
void Layer::SetNotifier(std::function<void()> notify){m_impl->state->notify=std::move(notify);}
void Layer::SetCapScheduler(std::function<void(CapWork)> schedule){m_impl->state->schedule=std::move(schedule);}
std::function<bool(std::shared_ptr<const void>)> Layer::GetAuxiliaryFramePin()const{
    return [weak=std::weak_ptr<State>(m_impl->state)](std::shared_ptr<const void> snapshot)noexcept{
        const auto s=weak.lock();if(!s || !s->bound || !s->visible || !s->geometry || s->error!=RoiError::None)return false;
        if(!snapshot){s->Fail(RoiError::Unavailable);return false;}
        try{
            if(s->owner!=std::this_thread::get_id())throw RoiError::WrongThread;
            const auto generation=s->generation;
            auto use=std::make_shared<FrameUse>(FrameUse{s->geometry,s->image,s->texture,s->mapper,s->resource,s->imageBuffers,std::move(snapshot)});
            if(!s->frames || !s->frames->QueueCompletion([weak,generation,use](RenderInternal::FrameOutcome outcome){
                const auto current=weak.lock();if(!current || !current->bound || current->generation!=generation)return;
                // This auxiliary completion cannot make the main bitmap ready.
                if(!outcome.isSucceeded || !outcome.frameId)current->Fail(RoiError::Unavailable);
            }))throw RoiError::Unavailable;
            return true;
        }catch(RoiError error){s->Fail(error);}catch(const std::bad_alloc&){s->Fail(RoiError::TooLarge);}catch(...){s->Fail(RoiError::Unavailable);}return false;
    };
}
RoiError Layer::GetError()const noexcept{return m_impl->state->error;}
bool Layer::GetPending()const noexcept{return m_impl->state->pending;}
bool Layer::GetHasInput()const noexcept{return bool(m_impl->state->geometry);}
bool Layer::GetNeedsRender()const noexcept{const auto& s=*m_impl->state;return s.bound && s.visible && s.geometry && !s.hasKey && !s.capWaiting && s.error==RoiError::None;}
bool Layer::GetCapWaiting()const noexcept{return m_impl->state->capWaiting;}
void Layer::PollFrames(){(void)RenderFrameLifetime::PollAll();}
} // namespace RoiSparseProjection
