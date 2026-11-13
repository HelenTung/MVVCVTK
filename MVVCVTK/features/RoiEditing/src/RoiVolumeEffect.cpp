#include "RoiVolumeEffect.h"
#include "RoiSparseGeometry.h"
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkImageData.h>
#include <vtkOpenGLGPUVolumeRayCastMapper.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLShaderCache.h>
#include <vtkRenderer.h>
#include <vtkShaderProgram.h>
#include <vtkShaderProperty.h>
#include <vtkTextureObject.h>
#include <vtkVolume.h>
#include <vtkVolumeCollection.h>
#include <vtkVolumeProperty.h>
#include <vtkWeakPointer.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
namespace RoiVolume {
namespace {std::mutex observerMutex;std::function<void()> preparationObserver;}
namespace {
// 逐 z 片并行：每片的体素互相独立，写入各自的行，输出与串行实现逐字节相同。
// 查询对象按工作线程独占（RoiQuery 不跨线程共享），取消仍由调用方原子标志检查。
std::size_t GetPreparationWorkers(std::size_t planes){
    return std::min<std::size_t>({std::max(1u,std::thread::hardware_concurrency()),planes,std::size_t(12)});
}
// writer(voxelOffset, winningInput)：winningInput=0 表示没有启用的 ROI 覆盖该体素。
template<class Writer>
void BuildVolumeValues(const RoiSparse::Matrix& matrix,const std::array<int,3>& low,const std::array<int,3>& size,
    const std::vector<Input>& inputs,const std::function<void()>& checkpoint,Writer&& writer){
    const std::size_t planes=std::size_t(size[2]),planeSize=std::size_t(size[0])*std::size_t(size[1]);
    std::atomic<std::size_t> next{0};std::atomic<int> failure{0};
    const auto body=[&]{
        std::vector<std::shared_ptr<const RoiQuery>> queries;queries.reserve(inputs.size());
        try{for(const auto& input:inputs){auto prepared=input.read->GetQuery();
                if(prepared.error!=RoiError::None || !prepared.query)throw (prepared.error==RoiError::None?RoiError::Unavailable:prepared.error);
                queries.emplace_back(std::move(prepared.query));}}
        catch(RoiError error){int expected=0;failure.compare_exchange_strong(expected,int(error));return;}
        catch(...){int expected=0;failure.compare_exchange_strong(expected,int(RoiError::Unavailable));return;}
        for(;;){
            if(failure.load(std::memory_order_relaxed))return;
            const auto k=next.fetch_add(1,std::memory_order_relaxed);if(k>=planes)return;
            try{
                checkpoint();const auto z=std::int64_t(low[2])+std::int64_t(k);
                for(std::int64_t y=low[1];y<std::int64_t(low[1])+size[1];++y)for(std::int64_t x=low[0];x<std::int64_t(low[0])+size[0];++x){
                    const auto p=RoiSparse::Map(matrix,{double(x),double(y),double(z)});std::size_t value=0;
                    // 与串行实现相同的稳定目录顺序：第一个启用的 ROI 覆盖重叠采样。
                    for(std::size_t i=0;i<queries.size();++i)if(queries[i]->GetContains(p)){value=i+1;break;}
                    writer(k*planeSize+std::size_t(x-low[0])+std::size_t(size[0])*std::size_t(y-low[1]),value);}
            }catch(RoiError error){int expected=0;failure.compare_exchange_strong(expected,int(error));return;}
            catch(...){int expected=0;failure.compare_exchange_strong(expected,int(RoiError::Unavailable));return;}
        }
    };
    std::vector<std::thread> pool;pool.reserve(GetPreparationWorkers(planes));
    for(std::size_t w=1;w<GetPreparationWorkers(planes);++w){
        try{pool.emplace_back(body);}catch(...){int expected=0;failure.compare_exchange_strong(expected,int(RoiError::Unavailable));break;}}
    body();for(auto& thread:pool)thread.join();
    if(failure.load())throw static_cast<RoiError>(failure.load());
}
void BuildVolumeMask(const RoiSparse::Matrix& matrix,const std::array<int,3>& low,const std::array<int,3>& size,
    const std::vector<Input>& inputs,const std::function<void()>& checkpoint,std::vector<std::uint8_t>& mask){
    BuildVolumeValues(matrix,low,size,inputs,checkpoint,[&](std::size_t index,std::size_t input){mask[index]=static_cast<std::uint8_t>(input);});
}
void BuildVolumeRgba(const RoiSparse::Matrix& matrix,const std::array<int,3>& low,const std::array<int,3>& size,
    const std::vector<Input>& inputs,const std::function<void()>& checkpoint,std::vector<std::uint8_t>& rgba){
    BuildVolumeValues(matrix,low,size,inputs,checkpoint,[&](std::size_t index,std::size_t input){
        auto* voxel=rgba.data()+index*4;
        if(!input){voxel[0]=voxel[1]=voxel[2]=voxel[3]=0;return;}
        const auto& settings=inputs[input-1].settings;
        for(int a=0;a<3;++a)voxel[a]=static_cast<std::uint8_t>(std::lround(settings.colour[a]*255));
        voxel[3]=static_cast<std::uint8_t>(1+std::lround(settings.opacityScale*254));});
}
}
void SetPreparationObserverForTesting(std::function<void()> observer){const std::lock_guard<std::mutex> guard(observerMutex);preparationObserver=std::move(observer);}
std::shared_ptr<const Product> Prepare(const DataSnapshot& source,const std::vector<Input>& inputs,
    std::shared_ptr<const void> readers,std::uint64_t version,const std::function<void()>& checkpoint){
    std::function<void()> observe;{const std::lock_guard<std::mutex> guard(observerMutex);observe=preparationObserver;}if(observe)observe();checkpoint();
    const auto* image=source?dynamic_cast<const ImageGrid3DPayload*>(source->payload.get()):nullptr;
    if(!image || !image->GetValid() || image->GetComponentCount()!=1)throw RoiError::UnsupportedRoi;
    const auto& grid=image->GetGeometry();auto result=std::make_shared<Product>();result->source=source->self;result->version=version;
    result->sourceData=source;result->inputs=inputs;result->readers=std::move(readers);result->buffers=std::make_shared<RoiSparseProjection::BufferReservation>();
    auto matrix=roiIdentityMatrix;for(int r=0;r<3;++r){for(int a=0;a<3;++a)matrix[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];matrix[r*4+3]=grid.origin[r];}
    auto inverse=RoiSparse::Inverse(matrix);std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
    std::vector<std::unique_ptr<RoiQuery>> queries;
    for(const auto& input:inputs){checkpoint();if(!input.read || input.read->GetSource()!=result->source)throw RoiError::SourceMismatch;
        auto query=input.read->GetQuery();if(query.error!=RoiError::None || !query.query)throw query.error==RoiError::None?RoiError::Unavailable:query.error;queries.push_back(std::move(query.query));
        const auto b=input.read->GetBounds();if(b[0]>b[1] || b[2]>b[3] || b[4]>b[5])continue;
        for(int k=0;k<8;++k){const auto p=RoiSparse::Map(inverse,{b[k&1],b[2+((k>>1)&1)],b[4+((k>>2)&1)]});
            for(int a=0;a<3;++a){if(!std::isfinite(p[a]))throw RoiError::InvalidGeometry;bounds[2*a]=std::min(bounds[2*a],p[a]);bounds[2*a+1]=std::max(bounds[2*a+1],p[a]);}}}
    std::array<int,3> low{};bool empty=inputs.empty();std::size_t count=1;
    for(int a=0;a<3;++a){const auto first=std::max(double(grid.extent[2*a]),std::ceil(bounds[2*a]-.5)),last=std::min(double(grid.extent[2*a+1]),std::floor(bounds[2*a+1]+.5));
        if(first>last){empty=true;continue;}low[a]=static_cast<int>(first);const auto length=last-first+1;if(!(length>=1) || length>INT_MAX)throw RoiError::TooLarge;
        result->size[a]=static_cast<int>(length);count=RoiSparseProjection::Product(count,std::size_t(result->size[a]));}
    if(empty){result->size={1,1,1};count=1;low={grid.extent[0],grid.extent[2],grid.extent[4]};}
    auto toTexture=inverse;for(int a=0;a<3;++a){toTexture[a*4+3]-=double(low[a])-.5;for(int k=0;k<4;++k)toTexture[a*4+k]/=result->size[a];}
    for(int k=0;k<16;++k){result->sourceToTexture[k]=static_cast<float>(toTexture[k]);if(!std::isfinite(result->sourceToTexture[k]))throw RoiError::InvalidGeometry;}
    // Conservative float conversion/evaluation error <1/8 source voxel at all source corners.
    for(int a=0;a<3;++a)for(int corner=0;corner<8;++corner){const auto p=RoiSparse::Map(matrix,{double(grid.extent[(corner&1)]),double(grid.extent[2+((corner>>1)&1)]),double(grid.extent[4+((corner>>2)&1)])});
        double error=std::abs(double(result->sourceToTexture[a*4+3])-toTexture[a*4+3]),magnitude=std::abs(toTexture[a*4+3]);
        for(int k=0;k<3;++k){error+=std::abs(double(result->sourceToTexture[a*4+k])-toTexture[a*4+k])*std::abs(p[k]);magnitude+=std::abs(toTexture[a*4+k]*p[k]);}
        if((error+32*std::numeric_limits<float>::epsilon()*magnitude)*result->size[a]>.125)throw RoiError::UnsupportedRoi;}
    // 输入数在调色板容量内用 1 B 索引 + uniform 调色板；超出时回退到 4 B RGBA，
    // 保证任意数量的 ROI 都能参与体积显示。
    result->isRgba=inputs.size()>=paletteSlotCount;
    if(result->isRgba){
        result->rgba.assign(RoiSparseProjection::Product(count,4),0);
        result->buffers->Resize(result->rgba.size(),0);
        if(!empty)BuildVolumeRgba(matrix,low,result->size,inputs,checkpoint,result->rgba);
    }else{
        // 调色板保存原先 RGBA 纹理的量化值：8 位量化后再除以 255，着色结果与 4 B 纹理相同。
        for(std::size_t i=0;i<inputs.size();++i){
            const auto byte=[](double value){return static_cast<double>(std::lround(value))/255.;};
            for(int a=0;a<3;++a)result->palette[(i+1)*4+std::size_t(a)]=static_cast<float>(byte(inputs[i].settings.colour[a]*255));
            result->palette[(i+1)*4+3]=static_cast<float>(byte(1.+std::lround(inputs[i].settings.opacityScale*254)));}
        result->buffers->Resize(RoiSparseProjection::Sum(RoiSparseProjection::Product(count,1),paletteSlotCount*4*sizeof(float)),0);
        result->mask.assign(count,0);
        if(!empty)BuildVolumeMask(matrix,low,result->size,inputs,checkpoint,result->mask);
    }
    checkpoint();return result;
}
namespace {
struct Shared final {std::shared_ptr<const Product> product;};
struct Texture final {
    vtkSmartPointer<vtkTextureObject> value=vtkSmartPointer<vtkTextureObject>::New();
    vtkWeakPointer<vtkOpenGLRenderWindow> context;
    std::shared_ptr<RoiSparseProjection::BufferReservation> buffers=std::make_shared<RoiSparseProjection::BufferReservation>();
    ~Texture(){if(context){context->MakeCurrent();value->ReleaseGraphicsResources(context);}}
};
struct FrameUse final {
    std::shared_ptr<const Product> product;std::shared_ptr<Texture> texture;
    bool hasProgram=false,failed=false;
};
RenderInternal::EffectStatus GetInternalStatus(const RenderEffectStatus status)noexcept{
    switch(status){case RenderEffectStatus::Idle:return RenderInternal::EffectStatus::Idle;
    case RenderEffectStatus::Staged:return RenderInternal::EffectStatus::Staged;
    case RenderEffectStatus::Ready:return RenderInternal::EffectStatus::Ready;
    case RenderEffectStatus::Failed:return RenderInternal::EffectStatus::Failed;
    case RenderEffectStatus::Committed:return RenderInternal::EffectStatus::Committed;}
    return RenderInternal::EffectStatus::Idle;
}
RenderInternal::EffectState ToEffectStateInternal(const RenderEffectState& state){
    RenderInternal::EffectState result;result.status=GetInternalStatus(state.status);
    result.failureReason=state.failureReason;result.message=state.message;
    result.stagedRevision=state.stagedRevision;result.activeRevision=state.activeRevision;
    result.renderedRevision=state.renderedRevision;result.isRenderPending=state.isRenderPending;return result;
}
class Binding final:public RenderEffectBinding,public RenderInternal::EffectStateProvider {
public:
    Binding(std::shared_ptr<Shared> root,const RenderEffectTarget& target,RenderBindingUse use,
        std::shared_ptr<RenderInternal::FrameCompletionPort> completion={}):
        m_root(std::move(root)),m_target(target),m_use(use),m_completion(std::move(completion)){
        m_mapper=vtkOpenGLGPUVolumeRayCastMapper::SafeDownCast(target.mapper);m_shader=target.shaderProperty;m_stamp=target.inputStamp;
        const std::string declarations="//VTK::Cropping::Dec\nuniform sampler3D mvvcvtk_roiVolume;\nuniform vec4 mvvcvtk_roiPalette[64];\nuniform mat4 mvvcvtk_roiToTexture;\nuniform int mvvcvtk_roiMode;\n";
        m_shader->AddFragmentShaderReplacement("//VTK::Cropping::Dec",true,declarations,false);
        // Retain VTK's lighting/opacity implementation, wrap its scalar TF1D colour function.
        m_shader->AddFragmentShaderReplacement("//VTK::ComputeColor::Dec",true,
            "#define computeColor mvvcvtk_roiBaseColor\n//VTK::ComputeColor::Dec\n#undef computeColor\n"
            "vec4 computeColor(vec4 scalar,float opacity){\n"
            " vec4 base=mvvcvtk_roiBaseColor(scalar,opacity);\n"
            " if(mvvcvtk_roiMode!=0){\n"
            "  vec3 point=(in_textureDatasetMatrix[0]*vec4(g_dataPos,1.0)).xyz;\n"
            "  vec3 uv=(mvvcvtk_roiToTexture*vec4(point,1.0)).xyz;\n"
            "  if(all(greaterThanEqual(uv,vec3(0.0))) && all(lessThan(uv,vec3(1.0)))){\n"
            "   vec4 roi=texture3D(mvvcvtk_roiVolume,uv);\n"
            "   if(mvvcvtk_roiMode==1){\n"
            "    int index=int(floor(roi.r*255.0+0.5));\n"
            "    if(index>0){vec4 entry=mvvcvtk_roiPalette[index];\n"
            "     base.rgb=entry.rgb;base.a*=clamp((entry.a*255.0-1.0)/254.0,0.0,1.0);}\n"
            "   }else if(roi.a>0.5/255.0){base.rgb=roi.rgb;base.a*=clamp((roi.a*255.0-1.0)/254.0,0.0,1.0);}\n"
            "  }\n }\n return base;\n}\n",false);
        m_callback->SetClientData(this);m_callback->SetCallback([](vtkObject*,unsigned long,void* client,void* data){auto* self=static_cast<Binding*>(client);try{self->SetProgram(static_cast<vtkShaderProgram*>(data));}catch(...){self->Fail(RenderEffectFailure::TextureFailed,"ROI shader uniforms failed.");}});
        m_observer=m_mapper->AddObserver(vtkCommand::UpdateShaderEvent,m_callback);
    }
    ~Binding() override {if(m_completion)m_completion->BeginRetire();if(m_bound && m_texture)m_texture->value->Deactivate();if(m_mapper && m_observer)m_mapper->RemoveObserver(m_observer);if(m_shader){m_shader->ClearFragmentShaderReplacement("//VTK::Cropping::Dec",true);m_shader->ClearFragmentShaderReplacement("//VTK::ComputeColor::Dec",true);}}
    RenderInputStamp GetInputStamp()const override{return m_stamp;}
    RenderBindingUse GetBindingUse()const override{return m_use;}
    RenderEffectState GetEffectState()const override{return *m_state;}
    RenderInternal::EffectState GetEffectStateInternal()const override{return ToEffectStateInternal(*m_state);}
    bool SetBindingUse(RenderBindingUse use)override{m_use=use;return true;}
    bool SetEffectCommit(std::uint64_t revision)override{return m_data && m_data->version==revision;}
    bool ClearEffectStage(std::uint64_t)override{return true;}
    bool ResetEffect()override{if(m_bound && m_texture)m_texture->value->Deactivate();m_bound=false;m_active=false;m_frame.reset();m_data.reset();m_texture.reset();*m_state={};m_state->isRenderPending=*m_pendingFrames>0;return true;}
    bool SetLocalToInput(const std::array<double,16>& matrix)override{m_local=matrix;return true;}
    bool SetRenderInput(RenderInputStamp stamp)override{m_stamp=stamp;return true;}
    bool OnRenderStart(vtkRenderer* renderer)override{
        m_frame.reset();m_active=false;m_bound=false;
        try{
            auto* context=renderer?vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow()):nullptr;
            if(!context || (m_context && m_context.GetPointer()!=context)){
                // Context retirement point; a normal per-frame OnRenderStop does not retire.
                if(m_completion)m_completion->BeginRetire();
                return Fail(RenderEffectFailure::ContextLost,"ROI volume context changed.");
            }
            context->MakeCurrent();m_context=context;
            auto next=m_root->product;
            // A view may validate a new source before the owner tick retires its
            // old ROI effect. An unrelated input sees the original CT predicate.
            if(next && next->source!=m_stamp.dataRevision)next.reset();
            if(!next){
                m_data.reset();
                // Keep a real 3D sampler bound even while inactive: the cached ROI
                // sampler must never alias a newly reused 1D transfer-function unit.
                if(!m_texture){auto texture=std::make_shared<Texture>();texture->context=context;texture->value->SetContext(context);
                    std::uint8_t emptyMask=0;
                    if(!texture->value->Create3DFromRaw(1,1,1,1,VTK_UNSIGNED_CHAR,&emptyMask))return Fail(RenderEffectFailure::TextureFailed,"ROI fallback texture upload failed.");
                    texture->buffers->Resize(0,1);m_texture=std::move(texture);}
                m_texture->value->Activate();m_bound=true;*m_state={};m_state->isRenderPending=*m_pendingFrames>0;RefreshProgram();return true;
            }
            m_state->stagedRevision=next->version;
            auto* image=vtkImageData::SafeDownCast(m_mapper->GetInput());
            if(!image || image->GetNumberOfScalarComponents()!=1 || m_mapper->GetBlendMode()!=vtkVolumeMapper::COMPOSITE_BLEND)return Fail(RenderEffectFailure::Unsupported,"ROI volume requires scalar composite rendering.");
            bool propertyValid=false;auto* volumes=renderer->GetVolumes();volumes->InitTraversal();while(auto* volume=volumes->GetNextVolume())if(volume->GetMapper()==m_mapper){propertyValid=volume->GetProperty()->GetTransferFunctionMode()==vtkVolumeProperty::TF_1D;break;}
            if(!propertyValid)return Fail(RenderEffectFailure::Unsupported,"ROI volume requires the current scalar 1D transfer function.");
            if(next!=m_data){const auto maximum=vtkTextureObject::GetMaximumTextureSize3D(context);for(int size:next->size)if(size>maximum)return Fail(RenderEffectFailure::ResourceLimit,"ROI volume exceeds the GPU 3D texture extent.");
                auto texture=std::make_shared<Texture>();texture->context=context;texture->value->SetContext(context);texture->value->SetWrapS(vtkTextureObject::ClampToEdge);texture->value->SetWrapT(vtkTextureObject::ClampToEdge);texture->value->SetWrapR(vtkTextureObject::ClampToEdge);
                texture->value->SetMinificationFilter(vtkTextureObject::Nearest);texture->value->SetMagnificationFilter(vtkTextureObject::Nearest);
                if(next->isRgba){
                    texture->buffers->Resize(0,next->rgba.size());
                    if(!texture->value->Create3DFromRaw(next->size[0],next->size[1],next->size[2],4,VTK_UNSIGNED_CHAR,const_cast<std::uint8_t*>(next->rgba.data())))return Fail(RenderEffectFailure::TextureFailed,"ROI volume texture upload failed.");
                }else{
                    texture->buffers->Resize(0,next->mask.size());
                    if(!texture->value->Create3DFromRaw(next->size[0],next->size[1],next->size[2],1,VTK_UNSIGNED_CHAR,const_cast<std::uint8_t*>(next->mask.data())))return Fail(RenderEffectFailure::TextureFailed,"ROI volume texture upload failed.");
                }
                m_texture=std::move(texture);m_data=std::move(next);*m_state={};m_state->status=RenderEffectStatus::Staged;m_state->stagedRevision=m_data->version;
            }
            m_texture->value->Activate();m_bound=true;
            // Admission precedes every GPU mask sample. Refusal leaves the ROI
            // shader inactive; a successfully queued use owns data/readers/GL
            // storage even if Hide/Detach destroys this binding during the frame.
            auto use=std::make_shared<FrameUse>();use->product=m_data;use->texture=m_texture;
            const auto state=m_state;const auto pending=m_pendingFrames;const auto revision=m_data->version;
            m_state->status=RenderEffectStatus::Staged;m_state->failureReason=RenderEffectFailure::None;m_state->message.clear();m_state->stagedRevision=revision;
            bool queued=false;
            try{
                if(m_completion){
                    const bool isCandidate=m_use==RenderBindingUse::Candidate;
                    queued=m_completion->Queue([use,state,pending,revision,isCandidate](RenderInternal::FrameOutcome frame){
                        if(*pending)--*pending;state->isRenderPending=*pending>0;
                        if(state->stagedRevision!=revision)return;
                        // Candidate/back-buffer uses are validated by the fence;
                        // the internal port already reports isPresented=false for them.
                        const bool isPresented=frame.isPresented||isCandidate;
                        if(frame.isSucceeded && isPresented && use->hasProgram && !use->failed){state->renderedRevision=revision;state->activeRevision=revision;state->status=RenderEffectStatus::Ready;}
                        else if(!frame.isSucceeded || use->failed || !use->hasProgram){state->status=RenderEffectStatus::Failed;state->failureReason=RenderEffectFailure::ContextLost;state->message="ROI volume frame was not validated.";}
                    });
                } else {
                    queued=m_target.queueFrameCompletion([use,state,pending,revision](RenderFrameOutcome frame){
                        if(*pending)--*pending;state->isRenderPending=*pending>0;
                        if(state->stagedRevision!=revision)return;
                        if(frame.isSucceeded && frame.isPresented && use->hasProgram && !use->failed){state->renderedRevision=revision;state->activeRevision=revision;state->status=RenderEffectStatus::Ready;}
                        else if(!frame.isSucceeded || use->failed || !use->hasProgram){state->status=RenderEffectStatus::Failed;state->failureReason=RenderEffectFailure::ContextLost;state->message="ROI volume frame was not validated.";}
                    });
                }
            }catch(...){}
            if(!queued)return Fail(RenderEffectFailure::ContextLost,"ROI volume frame use was rejected before sampling.");
            ++*pending;m_state->isRenderPending=true;m_frame=std::move(use);m_active=true;RefreshProgram();return m_state->status!=RenderEffectStatus::Failed;
        }catch(const std::bad_alloc&){return Fail(RenderEffectFailure::ResourceLimit,"ROI volume allocation failed.");}catch(...){return Fail(RenderEffectFailure::TextureFailed,"ROI volume preparation failed.");}
    }
    bool OnRenderStop()override{
        if(m_bound && m_texture)m_texture->value->Deactivate();m_bound=false;m_active=false;
        // The completion queue, not this binding, now owns every admitted use.
        m_frame.reset();return true;
    }
private:
    bool Fail(RenderEffectFailure why,const char* text)noexcept{
        m_state->status=RenderEffectStatus::Failed;m_state->failureReason=why;try{m_state->message=text;}catch(...){m_state->message.clear();}
        if(m_frame)m_frame->failed=true;m_active=false;
        try{if(m_settingProgram){if(m_program)(void)m_program->SetUniformi("mvvcvtk_roiMode",0);}else RefreshProgram();}catch(...){}
        return false;
    }
    void RefreshProgram(){if(m_context && m_program){auto* cache=m_context->GetShaderCache();if(cache)SetProgram(cache->ReadyShaderProgram(m_program));}}
    void SetProgram(vtkShaderProgram* program){if(!program)return;
        struct Guard {bool& flag;bool old;explicit Guard(bool& value):flag(value),old(value){flag=true;}~Guard(){flag=old;}} guard(m_settingProgram);
        m_program=program;
        const bool enabled=m_active && m_data && m_texture && m_data->source==m_stamp.dataRevision;
        const int mode=enabled?(m_data->isRgba?2:1):0;
        const bool accepted=program->SetUniformi("mvvcvtk_roiMode",mode);
        if(m_bound && m_texture && !program->SetUniformi("mvvcvtk_roiVolume",m_texture->value->GetTextureUnit())){Fail(RenderEffectFailure::CompileFailed,"ROI volume sampler unavailable.");return;}
        if(enabled){auto matrix=m_data->sourceToTexture; // vtkShaderProgram expects a column-major OpenGL array.
            std::array<float,16> column{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)column[c*4+r]=matrix[r*4+c];
            const bool palette=mode!=1 || program->SetUniform4fv("mvvcvtk_roiPalette",int(paletteSlotCount),reinterpret_cast<const float(*)[4]>(m_data->palette.data()));
            if(!accepted || !program->SetUniformi("mvvcvtk_roiVolume",m_texture->value->GetTextureUnit()) || !palette
                || !program->SetUniformMatrix4x4("mvvcvtk_roiToTexture",column.data())){Fail(RenderEffectFailure::CompileFailed,"ROI volume shader uniforms unavailable.");return;}if(m_frame)m_frame->hasProgram=true;}
    }
    std::shared_ptr<Shared> m_root;RenderEffectTarget m_target;RenderBindingUse m_use;
    std::shared_ptr<RenderInternal::FrameCompletionPort> m_completion;RenderInputStamp m_stamp;std::array<double,16> m_local=roiIdentityMatrix;
    vtkWeakPointer<vtkOpenGLGPUVolumeRayCastMapper> m_mapper;vtkWeakPointer<vtkShaderProperty> m_shader;vtkWeakPointer<vtkShaderProgram> m_program;vtkWeakPointer<vtkOpenGLRenderWindow> m_context;
    vtkSmartPointer<vtkCallbackCommand> m_callback=vtkSmartPointer<vtkCallbackCommand>::New();unsigned long m_observer=0;
    std::shared_ptr<const Product> m_data;std::shared_ptr<Texture> m_texture;std::shared_ptr<RenderEffectState> m_state=std::make_shared<RenderEffectState>();
    std::shared_ptr<std::size_t> m_pendingFrames=std::make_shared<std::size_t>(0);std::shared_ptr<FrameUse> m_frame;
    bool m_active=false,m_bound=false,m_settingProgram=false;
};
}
class Effect::Impl final {
public:
    std::shared_ptr<RenderEffectBinding> Build(const RenderEffectTarget& target,RenderBindingUse use,
        std::shared_ptr<RenderInternal::FrameCompletionPort> completion){
        if(target.targetKind!=RenderTargetKind::Volume || !target.shaderProperty
            || !vtkOpenGLGPUVolumeRayCastMapper::SafeDownCast(target.mapper)
            || (!completion && !target.queueFrameCompletion))return {};
        auto binding=std::make_shared<Binding>(state,target,use,std::move(completion));
        bindings.erase(std::remove_if(bindings.begin(),bindings.end(),[](const auto& item){return item.expired();}),bindings.end());
        bindings.push_back(binding);return binding;
    }
    std::shared_ptr<Shared> state=std::make_shared<Shared>();
    std::vector<std::weak_ptr<RenderEffectBinding>> bindings;
};
Effect::Effect():m_impl(std::make_unique<Impl>()){}Effect::~Effect()=default;
void Effect::SetProduct(std::shared_ptr<const Product> product){m_impl->state->product=std::move(product);}
RenderEffectState Effect::GetState()const{RenderEffectState result;for(const auto& weak:m_impl->bindings)if(const auto b=weak.lock()){if(b->GetBindingUse()!=RenderBindingUse::Current)continue;const auto state=b->GetEffectState();if(state.status==RenderEffectStatus::Failed)return state;if(state.stagedRevision>=result.stagedRevision)result=state;}return result;}
std::shared_ptr<RenderEffectBinding> Effect::BuildEffectBinding(const RenderEffectTarget& target,RenderBindingUse use){
    return m_impl->Build(target,use,{});
}
std::shared_ptr<RenderEffectBinding> Effect::BuildEffectBindingInternal(const RenderEffectTarget& target,RenderBindingUse use,
    std::shared_ptr<RenderInternal::FrameCompletionPort> completion){
    return m_impl->Build(target,use,std::move(completion));
}
}
