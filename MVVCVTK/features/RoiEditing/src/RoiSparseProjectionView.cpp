#include "RoiSparseProjectionView.h"
#include "RoiSparseMaskStroke.h"
#include "Render/Support/RenderFrameLifetime.h"
#include <vtkActor.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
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
};
class ViewResource;
struct State final {
    GeometrySnapshot geometry;std::array<double,16> model=roiIdentityMatrix;std::array<double,3> colour{1,.7,.15};
    vtkWeakPointer<vtkRenderer> renderer;std::shared_ptr<ViewResource> resource;
    std::shared_ptr<RenderFrameLifetime> frames;vtkSmartPointer<vtkImageData> image;
    std::shared_ptr<BufferReservation> imageBuffers;
    vtkSmartPointer<vtkTexture> texture=vtkSmartPointer<vtkTexture>::New();
    vtkSmartPointer<vtkPolyDataMapper2D> mapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();
    vtkSmartPointer<vtkTexturedActor2D> actor;
    std::function<void()> notify;RoiError error=RoiError::None;
    bool visible=false,pending=false,bound=false,hasKey=false;Key key;
    std::uint64_t generation=0,builds=0;std::thread::id owner=std::this_thread::get_id();
    void Changed()noexcept{try{if(notify)notify();}catch(...) {}}
    void Fail(RoiError e)noexcept{const bool changed=error!=e || pending;error=e;pending=false;hasKey=false;if(actor)actor->SetVisibility(false);if(changed)Changed();}
};
Key MakeKey(const State&,vtkRenderer*);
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
            const auto generation=s->generation;auto use=std::make_shared<FrameUse>(FrameUse{s->geometry,s->image,s->texture,s->mapper,s->resource,s->imageBuffers});
            const std::weak_ptr<State> weak=s;
            // Explicitly pin 2D arrays/texture and ROI readers; the Host tracker
            // does not automatically traverse a vtkTexturedActor2D pipeline.
            if(!s->frames || !s->frames->QueueCompletion([weak,generation,use](RenderFrameOutcome outcome){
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
    if(key.width<=0 || key.height<=0 || key.width>INT_MAX/2 || key.height>INT_MAX/2)throw RoiError::TooLarge;
    std::copy_n(camera->GetModelViewTransformMatrix()->GetData(),16,key.view.begin());std::copy_n(camera->GetProjectionTransformMatrix(double(key.width)/key.height,0,1)->GetData(),16,key.projection.begin());
    if(!std::all_of(key.view.begin(),key.view.end(),[](double value){return std::isfinite(value);}) || !std::all_of(key.projection.begin(),key.projection.end(),[](double value){return std::isfinite(value);}))throw RoiError::InvalidGeometry;return key;
}
class ViewResource final:public std::enable_shared_from_this<ViewResource> {
public:
    vtkWeakPointer<vtkRenderer> renderer;vtkSmartPointer<vtkCallbackCommand> callback=vtkSmartPointer<vtkCallbackCommand>::New();unsigned long tag=0;
    std::vector<std::weak_ptr<State>> layers;std::thread::id owner=std::this_thread::get_id();bool rendering=false;
    vtkSmartPointer<vtkRenderWindow> offscreen;vtkSmartPointer<vtkRenderer> scene;
    vtkSmartPointer<vtkActor> surface;vtkSmartPointer<vtkPolyDataMapper> surfaceMapper;
    vtkSmartPointer<vtkCamera> camera;vtkSmartPointer<vtkMatrix4x4> matrix;
    vtkSmartPointer<vtkCallbackCommand> targetErrors=vtkSmartPointer<vtkCallbackCommand>::New();bool targetError=false;
    BufferReservation targetBuffers;std::size_t targetPixels=0;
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
            try{offscreen->MakeCurrent();if(surfaceMapper)surfaceMapper->ReleaseGraphicsResources(offscreen);if(scene)scene->RemoveAllViewProps();offscreen->Finalize();}catch(...){if(preserve)gl->PopContext();throw;}
            if(preserve)gl->PopContext();offscreen=nullptr;scene=nullptr;surface=nullptr;surfaceMapper=nullptr;camera=nullptr;matrix=nullptr;
        }}catch(...) {offscreen=nullptr;scene=nullptr;surface=nullptr;surfaceMapper=nullptr;camera=nullptr;matrix=nullptr;}
        targetBuffers.Resize(0,0);targetPixels=0;
    }
    void Remove(State* state)noexcept{
        layers.erase(std::remove_if(layers.begin(),layers.end(),[&](const auto& weak){const auto alive=weak.lock();return !alive || alive.get()==state;}),layers.end());
        if(layers.empty() && renderer && tag){renderer->RemoveObserver(tag);tag=0;}
    }
    void EnsureTarget(int width,int height){
        const auto count=Product(std::size_t(width)*2,std::size_t(height)*2);
        // Includes readback, binary/sample images and current final RGBA. Exact
        // requested buffers, not a heuristic quota on loaded source data.
        if(Product(count,10)>1024ull*1024*1024)throw RoiError::TooLarge;
        // Two single-sample RGBA/depth framebuffers, plus equal resize staging
        // allowance. Driver-owned overhead is not claimed as measured VRAM.
        // Resize keeps both old and requested capacities admitted until Render.
        targetPixels=std::max(targetPixels,count);targetBuffers.Resize(0,Product(targetPixels,32));
        if(!offscreen){
            offscreen=vtkSmartPointer<vtkRenderWindow>::New();offscreen->SetOffScreenRendering(1);offscreen->SetShowWindow(false);offscreen->SetMultiSamples(0);offscreen->SetSize(1,1);
            targetErrors->SetClientData(&targetError);targetErrors->SetCallback([](vtkObject*,unsigned long,void* value,void*)noexcept{*static_cast<bool*>(value)=true;});offscreen->AddObserver(vtkCommand::ErrorEvent,targetErrors);
            scene=vtkSmartPointer<vtkRenderer>::New();camera=vtkSmartPointer<vtkCamera>::New();scene->SetActiveCamera(camera);scene->SetBackground(0,0,0);scene->SetUseFXAA(false);offscreen->AddRenderer(scene);
            surface=vtkSmartPointer<vtkActor>::New();surfaceMapper=vtkSmartPointer<vtkPolyDataMapper>::New();surfaceMapper->AddObserver(vtkCommand::ErrorEvent,targetErrors);surfaceMapper->ScalarVisibilityOff();surface->SetMapper(surfaceMapper);surface->GetProperty()->LightingOff();surface->GetProperty()->SetColor(1,1,1);surface->PickableOff();matrix=vtkSmartPointer<vtkMatrix4x4>::New();surface->SetUserMatrix(matrix);scene->AddActor(surface);offscreen->Render();
        }
        offscreen->MakeCurrent();GLint maximum=0;glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE,&maximum);if(width*2>maximum || height*2>maximum)throw RoiError::TooLarge;offscreen->SetSize(width*2,height*2);
    }
    void Update(const std::shared_ptr<State>& state,vtkRenderer* target){
        if(!state->bound || !state->visible || !state->geometry || !state->geometry->surface)return;
        const auto key=MakeKey(*state,target);if(state->hasKey && key==state->key){state->actor->SetVisibility(true);return;}
        if(!state->pending){state->pending=true;state->Changed();}const double began=Now();
        const auto count=Product(Product(std::size_t(key.width),std::size_t(key.height)),4);
        BufferReservation temporary;temporary.Resize(Product(count,7),0);
        auto installed=std::make_shared<BufferReservation>();installed->Resize(count,count);
        targetError=false;EnsureTarget(key.width,key.height);if(targetError)throw RoiError::Unavailable;surfaceMapper->SetInputData(state->geometry->surface);matrix->DeepCopy(state->model.data());camera->DeepCopy(target->GetActiveCamera());camera->Modified();
        // No Query, no worker wait and no explicit per-frame GPU completion
        // wait. Readback itself completes the offscreen mask before reuse.
        offscreen->Render();offscreen->MakeCurrent();if(targetError || glGetError()!=GL_NO_ERROR)throw RoiError::Unavailable;
        std::unique_ptr<unsigned char[]> pixels(offscreen->GetRGBACharPixelData(0,0,key.width*2-1,key.height*2-1,0));if(!pixels)throw RoiError::Unavailable;
        // Do not retain an obsolete CPU face array through the shared mapper.
        // The current frame use explicitly retains its immutable geometry.
        surfaceMapper->SetInputData(nullptr);
        Mask mask;mask.width=key.width*2;mask.height=key.height*2;mask.values.resize(count);std::size_t occupied=0;
        for(std::size_t i=0;i<count;++i){const auto value=pixels[i*4];if((value!=0 && value!=255) || pixels[i*4+1]!=value || pixels[i*4+2]!=value)throw RoiError::Unavailable;occupied+=mask.values[i]=value!=0;}
        auto stroke=MakeStroke(mask,state->colour);auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(key.width,key.height,1);image->AllocateScalars(VTK_UNSIGNED_CHAR,4);if(!image->GetScalarPointer())throw RoiError::TooLarge;std::memcpy(image->GetScalarPointer(),stroke.rgba.data(),stroke.rgba.size());
        vtkNew<vtkDoubleArray> stats;stats->SetName("RoiSparseProjectionStats");stats->SetNumberOfComponents(7);const double values[]{double(key.width),double(key.height),double(stroke.unitEdges),double(++state->builds),Now()-began,double(occupied),double(stroke.partialPixels)};stats->InsertNextTuple(values);image->GetFieldData()->AddArray(stats);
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
class Layer::Impl final {public:std::shared_ptr<State> state=std::make_shared<State>();};
Layer::Layer():m_impl(std::make_shared<Impl>()){
    auto& s=*m_impl->state;auto actor=vtkSmartPointer<ImageActor>::New();actor->state=m_impl->state;s.actor=actor;s.actor->SetMapper(s.mapper);s.actor->SetTexture(s.texture);s.actor->PickableOff();s.actor->GetProperty()->SetColor(1,1,1);s.actor->GetProperty()->SetOpacity(1);s.actor->GetProperty()->SetDisplayLocationToForeground();s.actor->GetPositionCoordinate()->SetCoordinateSystemToDisplay();s.actor->SetPosition(0,0);s.actor->SetVisibility(false);s.texture->SetColorModeToDirectScalars();s.texture->PremultipliedAlphaOff();s.texture->InterpolateOff();s.texture->RepeatOff();s.texture->EdgeClampOn();
}
Layer::~Layer(){Unbind();m_impl->state->notify={};}
vtkSmartPointer<vtkProp> Layer::GetOwnedProp()const{return m_impl->state->actor;}
void Layer::Bind(vtkRenderer* renderer){
    auto& s=*m_impl->state;if(s.owner!=std::this_thread::get_id())throw RoiError::WrongThread;if(s.bound && s.renderer.GetPointer()==renderer)return;Unbind();if(!renderer)return;
    // A texture/mapper belongs to this binding. Old submitted frames retain
    // their objects instead of reusing a GL object across renderer contexts.
    s.texture=vtkSmartPointer<vtkTexture>::New();s.texture->SetColorModeToDirectScalars();s.texture->PremultipliedAlphaOff();s.texture->InterpolateOff();s.texture->RepeatOff();s.texture->EdgeClampOn();
    s.mapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();s.actor->SetMapper(s.mapper);s.actor->SetTexture(s.texture);
    s.renderer=renderer;s.frames=RenderFrameLifetime::Create(renderer);s.resource=Acquire(renderer);s.bound=true;s.hasKey=false;s.pending=s.visible && bool(s.geometry);s.resource->layers.push_back(m_impl->state);
}
void Layer::Unbind()noexcept{
    auto& s=*m_impl->state;s.bound=false;++s.generation;s.actor->SetVisibility(false);if(s.resource)s.resource->Remove(&s);s.resource.reset();s.renderer=nullptr;s.frames.reset();s.hasKey=false;s.pending=false;s.image=nullptr;
    s.actor->SetTexture(nullptr);s.actor->SetMapper(nullptr);s.texture=nullptr;s.mapper=nullptr;s.imageBuffers.reset();
}
void Layer::SetInput(GeometrySnapshot geometry,const std::array<double,16>& model,const std::array<double,3>& colour,bool visible){
    auto& s=*m_impl->state;if(s.owner!=std::this_thread::get_id())throw RoiError::WrongThread;
    const bool becameVisible=visible && !s.visible;const bool changed=s.geometry!=geometry || s.model!=model || s.colour!=colour;
    s.geometry=std::move(geometry);s.model=model;s.colour=colour;s.visible=visible && bool(s.geometry);
    if(changed){++s.generation;s.hasKey=false;s.pending=s.visible;s.error=RoiError::None;s.actor->SetVisibility(false);s.image=nullptr;}
    else if(becameVisible && s.geometry){++s.generation;s.pending=true;}
    if(!s.visible){s.actor->SetVisibility(false);s.pending=false;}
}
void Layer::SetNotifier(std::function<void()> notify){m_impl->state->notify=std::move(notify);}
std::function<bool(std::shared_ptr<const void>)> Layer::GetAuxiliaryFramePin()const{
    return [weak=std::weak_ptr<State>(m_impl->state)](std::shared_ptr<const void> snapshot)noexcept{
        const auto s=weak.lock();if(!s || !s->bound || !s->visible || !s->geometry || s->error!=RoiError::None)return false;
        if(!snapshot){s->Fail(RoiError::Unavailable);return false;}
        try{
            if(s->owner!=std::this_thread::get_id())throw RoiError::WrongThread;
            const auto generation=s->generation;
            auto use=std::make_shared<FrameUse>(FrameUse{s->geometry,s->image,s->texture,s->mapper,s->resource,s->imageBuffers,std::move(snapshot)});
            if(!s->frames || !s->frames->QueueCompletion([weak,generation,use](RenderFrameOutcome outcome){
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
bool Layer::GetNeedsRender()const noexcept{const auto& s=*m_impl->state;return s.bound && s.visible && s.geometry && !s.hasKey && s.error==RoiError::None;}
void Layer::PollFrames(){(void)RenderFrameLifetime::PollAll();}
} // namespace RoiSparseProjection
