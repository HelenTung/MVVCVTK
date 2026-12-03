#include "Geometry/RoiEvaluator.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "../VtkTestDiagnostics.h"
#include "../DataGraph/RoiArchiveTestReader.h"
#include "../ControlledTaskGate.h"
#include "Host/RoiEditingHostFeature.h"
#include "Host/Internal/FeatureViewLeaseAccess.h"
#include "Host/VtkAppHostSession.h"
#include "Data/DataManager.h"
#include "App/AppState.h"
#include "App/AppStateEvents.h"
#include "App/Services/AppServiceFactory.h"
#include "TestDataPort.h"
#include "RoiSparseGeometryTests.h"
#include "RoiSparseProjectionTests.h"
#include "RoiSparseProjectionCapsTests.h"
#include "RoiSliceCoverageReference.h"
#include "../../MVVCVTK/features/Support/include/Render/Support/RenderFrameLifetime.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseClipping.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiAnalyticDisplay.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiVolumeEffect.h"
#include "../../MVVCVTK/features/RoiEditing/src/Interaction/RoiHandleStyle.h"
#include <vtkOpenGLGPUVolumeRayCastMapper.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>

class TestFrameCompletionPort final
    : public RenderInternal::FrameCompletionPort {
public:
    std::function<bool(std::function<void(RenderInternal::FrameOutcome)>)> queue;
    bool isRetired = false;
    bool Queue(std::function<void(RenderInternal::FrameOutcome)> callback) override
    {
        return queue ? queue(std::move(callback)) : false;
    }
    void BeginRetire() noexcept override { isRetired = true; }
};
#include <vtkColorTransferFunction.h>
#include <vtkPiecewiseFunction.h>
#include <vtkPlaneSource.h>
#include "App/Services/FeatureViewService.h"
#include "../RenderEffectTestAccess.h"
#include "Render/Contracts/OverlayService.h"
#include <vtkCamera.h>
#include <vtkBoxRepresentation.h>
#include <vtkPointHandleRepresentation3D.h>
#include <vtkPropCollection.h>
#include <vtkCutter.h>
#include <vtkMatrix3x3.h>
#include <vtkActor.h>
#include <vtkProperty.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkObjectFactory.h>
#ifndef GLAD_API_CALL_EXPORT
#define GLAD_API_CALL_EXPORT
#endif
#include <vtk_glad.h>
#include <vtkActorCollection.h>
#include <vtkOpenGLActor.h>
#include <vtkPolyData.h>
#include <vtkPointData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPolyDataConnectivityFilter.h>
#include <vtkCompositePolyDataMapper.h>
#include <vtkMultiBlockDataSet.h>
#include <vtkCellArray.h>
#include <vtkCleanPolyData.h>
#include <vtkFeatureEdges.h>
#include <vtkFieldData.h>
#include <vtkCellData.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkWeakPointer.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkWindowToImageFilter.h>
#include <future>
#include <cstdlib>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

#include <algorithm>
#include <cmath>
#include <chrono>
#include <functional>
#include <limits>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <atomic>
#include <tuple>

namespace {
void Require(bool value,const char* message) { if (!value) throw std::runtime_error(message); }
// 透视层与实线层共用 mapper：统计边界时排除透视 actor，避免同一几何被计两次。
bool IsRoiXrayActor(vtkActor* actor)
{
    return actor && std::string(actor->GetClassName()) == "RoiXrayActor";
}
bool IsRoiShellActor(vtkActor* actor)
{
    return actor && std::string(actor->GetClassName()) == "RoiShellActor";
}
bool IsRoiShellContourActor(vtkActor* actor)
{
    return actor && std::string(actor->GetClassName()) == "RoiShellContourActor";
}
bool IsRoiFeedbackActor(vtkActor* actor)
{
    return actor && std::string(actor->GetClassName()) == "RoiFeedbackActor";
}
bool IsRoiBoundaryActor(vtkActor* actor)
{
    return actor && std::string(actor->GetClassName()) == "RoiBoundaryActor";
}
bool DetachEditor(RoiEditingHostFeature& editor)
{
    // DetachHost 的 condition 是“本次调用已完成退役”；并发负载下 worker/GPU 收尾可能超过
    // 10 s 的通用同步保护。这里用更宽松的上限，超时打印实际等待，断言仍是必须成功退役。
    const auto start=std::chrono::steady_clock::now();
    const auto deadline=start+std::chrono::seconds(30);
    do {
        if(editor.DetachHost())return true;
        std::this_thread::yield();
    }while(std::chrono::steady_clock::now()<deadline);
    const auto waited=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-start).count();
    std::cerr<<"DetachEditor: DetachHost did not complete within "<<waited<<" ms\n";
    return false;
}
void PumpTestViews();
bool TickEditor(RoiEditingHostFeature& editor){const bool result=editor.OnHostTick();PumpTestViews();return result;}
void PumpEditor(RoiEditingHostFeature& editor,const std::function<bool()>& done)
{
    const auto deadline=std::chrono::steady_clock::now()+TaskInterleaving::synchronizationTimeout;
    while(!done() && std::chrono::steady_clock::now()<deadline){(void)TickEditor(editor);std::this_thread::yield();}
    Require(done(),"editor work did not converge on owner ticks");
}
// 等待旧 worker 离开 PrepareRoiOperation，使外层请求不因在途资源而误拒绝；
// 记录仍保持未结算，直到下一轮 owner tick。
void WaitPrepared(const std::shared_ptr<std::atomic<int>>& prepared)
{
    const auto deadline=std::chrono::steady_clock::now()+TaskInterleaving::synchronizationTimeout;
    while(prepared->load()==0 && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    Require(prepared->load()!=0,"operation worker did not finish its prepare work");
}
DataRevisionRef SetScopedImage(TestDataPort& data,vtkImageData* image,const DataEntityId& scope)
{
    VtkDataBridge bridge;const DataRevisionRef source{data.CreateDataEntityId(),1};
    DataTransaction transaction;
    transaction.outputs.push_back({source.entityId,0,DataTypes::imageGrid3D,{},bridge.CreateImagePayload(image),{},scope});
    transaction.bindings.push_back({std::string(primaryVolumeBinding),0,true,{},source});
    Require(data.SetDataCommit(std::move(transaction)).status==DataCommitStatus::Succeeded,"scoped source publication failed");
    return source;
}
bool GetReaderHeld(const TestDataPort& data,const DataEntityId& scope,const char* owner)
{
    const auto lifetime=FeatureInternal::GetLifetimeState(data, scope);
    return std::any_of(lifetime.blockers.begin(),lifetime.blockers.end(),[&](const auto& blocker){return blocker.owner==owner;});
}
void TestProjectionFrameResources(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(4,4,4);image->AllocateScalars(VTK_FLOAT,1);std::fill_n(static_cast<float*>(image->GetScalarPointer()),64,1.f);
    const auto scope=data->CreateDataEntityId();const auto revision=SetScopedImage(*data,image,scope);const auto source=data->GetData(data->GetDataGraph(),revision);
    const auto lifetime=DataInternal::RevisionLifetime::Get(source);Require(bool(lifetime),"projection resource test source lifetime missing");auto reader=lifetime->StartResourceUse(revision,"roi-projection-frame-test");Require(bool(reader),"projection resource reader was rejected");
    TestSparseProjectionFrames(source,std::move(reader),[&]{return GetReaderHeld(*data,scope,"roi-projection-frame-test");});
}
class View final : public FeatureViewService, public OverlayService {
public:
    View(std::string name,HostRenderViewRole role,bool depthPeeling=false):view{std::move(name),role}
    {
        window->SetOffScreenRendering(1); window->SetSize(128,128);
        if (depthPeeling) {
            // 生产 3D 视图的深度剥离配置（AbstractViewContext/ViewContextFactory）。
            renderer->SetUseDepthPeeling(1);
            renderer->SetMaximumNumberOfPeels(4);
            renderer->SetOcclusionRatio(0.0);
            window->SetAlphaBitPlanes(1);
            window->SetMultiSamples(0);
        }
        window->AddRenderer(renderer);
        window->SetShowWindow(false);interactor->SetRenderWindow(window);live.push_back(this);
    }
    ~View() override {live.erase(std::remove(live.begin(),live.end(),this),live.end());ClearOverlays();window->Finalize();}
    bool SetInteracting(const InteractionSource&,bool value) override
    {
        if(!value && rejectInteractingRelease){++releaseRejections;return false;}
        isInteracting=value;return true;
    }
    std::optional<std::array<double,16>> GetModelToWorld() const override {return matrix;}
    std::optional<std::array<double,3>> GetWorldPosition(const std::array<double,3>& p) const override {return p;}
    std::optional<RenderInputStamp> GetRenderInputStamp() const override {return RenderInputStamp{source};}
    bool AttachRenderEffect(std::shared_ptr<RenderEffect>) override {return false;}
    bool DetachRenderEffect(const RenderEffect*) override {return false;}
    bool SetRenderNeeded() override {++renders;dirty=true;return true;}
    bool AttachOverlay(std::shared_ptr<FeatureOverlay> overlay) override
    {
        overlay->AttachRenderer(renderer); overlays.push_back(overlay);
        FeatureOverlayState state; state.modelToWorld=matrix;state.cursor=cursor; overlay->SetOverlayState(state);
        return !isRejected; // 故意模拟已部分挂接后才返回失败的端口。
    }
    void RemoveOverlay(std::shared_ptr<FeatureOverlay> overlay) noexcept override
    {
        overlay->DetachRenderer(renderer); overlays.erase(std::remove(overlays.begin(),overlays.end(),overlay),overlays.end());
    }
    void ClearOverlays() noexcept override {while(!overlays.empty()) RemoveOverlay(overlays.back());}
    HostFeatureView view;
    DataRevisionRef source;
    std::array<double,16> matrix=roiIdentityMatrix;
    std::array<double,3> cursor{};
    bool isRejected=false,isInteracting=false,rejectInteractingRelease=false;
    unsigned releaseRejections=0;
    int renders=0;bool dirty=false;inline static std::vector<View*> live;
    std::vector<std::shared_ptr<FeatureOverlay>> overlays;
    vtkSmartPointer<vtkRenderer> renderer=vtkSmartPointer<vtkRenderer>::New();
    vtkSmartPointer<vtkRenderWindow> window=vtkSmartPointer<vtkRenderWindow>::New();
    vtkSmartPointer<vtkRenderWindowInteractor> interactor=vtkSmartPointer<vtkRenderWindowInteractor>::New();
    std::shared_ptr<HostInternal::FeatureViewLease> lease=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
};
vtkActor* VisibleRoiShellActor(const std::shared_ptr<View>& view)
{
    vtkActor* result = nullptr;
    auto* props = view->renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        auto* actor = vtkActor::SafeDownCast(prop);
        if (!IsRoiShellActor(actor) || !actor->GetVisibility() || !actor->GetMapper()) continue;
        auto* mesh = vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0, 0));
        if (mesh && mesh->GetNumberOfPolys()) result = actor;
    }
    return result;
}
vtkPolyData* VisibleRoiShellSurface(const std::shared_ptr<View>& view)
{
    auto* actor = VisibleRoiShellActor(view);
    return actor ? vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0, 0)) : nullptr;
}
vtkActor* VisibleRoiShellContourActor(const std::shared_ptr<View>& view)
{
    vtkActor* result = nullptr;
    auto* props = view->renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        auto* actor = vtkActor::SafeDownCast(prop);
        if (!IsRoiShellContourActor(actor) || !actor->GetVisibility() || !actor->GetMapper()) continue;
        auto* mesh = vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0, 0));
        if (mesh && mesh->GetNumberOfPolys()) result = actor;
    }
    return result;
}
// 覆盖阶段末尾探针：排在全部 ROI overlay prop 之后，记录轮廓通道 Scoped* 恢复后的
// 真实 GL 状态。不同边界模式之间该状态必须一致，否则说明轮廓绘制泄漏了深度/混合状态。
class OverlayRenderStateProbe final : public vtkProp
{
public:
    static OverlayRenderStateProbe* New();
    vtkTypeMacro(OverlayRenderStateProbe, vtkProp);
    bool called = false;
    GLboolean depthMask = GL_TRUE;
    GLboolean depthTest = GL_TRUE;
    GLboolean blend = GL_FALSE;
    int RenderOverlay(vtkViewport*) override
    {
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        depthTest = glIsEnabled(GL_DEPTH_TEST);
        blend = glIsEnabled(GL_BLEND);
        called = true;
        return 0;
    }
};
vtkStandardNewMacro(OverlayRenderStateProbe);
vtkActor* VisibleRoiDisplayEdgeActor(const std::shared_ptr<View>& view)
{
    vtkActor* result = nullptr;
    auto* props = view->renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        auto* actor = vtkActor::SafeDownCast(prop);
        if (!IsRoiBoundaryActor(actor) || !actor->GetVisibility() || !actor->GetMapper()) continue;
        auto* mesh = vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0, 0));
        if (mesh && mesh->GetNumberOfLines()) result = actor;
    }
    return result;
}
void PumpTestViews(){
    // Render after the owner tick, never recursively from SetRenderNeeded.
    // This mock now observes the same actual-frame completion contract as Host.
    for(auto* view:View::live)if(view->dirty){view->dirty=false;view->window->Render();}
    RoiSparseProjection::Layer::PollFrames();
}
class Views final : public FeatureViewDirectory, public FeatureInternal::ViewLeasePort {
public:
    std::map<std::string,std::shared_ptr<View>> views;
    std::vector<HostFeatureView> GetViews(const HostViewTargets& targets) const override
    {
        std::vector<HostFeatureView> result;
        for (const auto& id:targets.viewIds) if (views.count(id)) result.push_back(views.at(id)->view);
        return result;
    }
    std::shared_ptr<FeatureViewService> GetFeaturePort(const std::string& id) const override {return views.count(id)?views.at(id):nullptr;}
    std::shared_ptr<OverlayService> GetOverlayPort(const std::string& id) const override {return views.count(id)?views.at(id):nullptr;}
    std::optional<HostInputView> GetInputView(const HostViewTarget& target) const override
    {
        const auto found=views.find(target.viewId); if (found==views.end()) return {};
        const auto& v=*found->second; return HostInputView{v.view,v.renderer,v.interactor};
    }
    std::weak_ptr<const HostInternal::FeatureViewLease> GetLease(
        std::string_view viewId) const override
    {
        const auto found=views.find(std::string(viewId));
        return found==views.end()
            ? std::weak_ptr<const HostInternal::FeatureViewLease>{}
            : found->second->lease;
    }
};
// D-14: a directory that also exposes the attach-scoped lease port, matching
// the Host dispatch boundary instead of the Phase 1 public-only projection.
class LeaseViews final : public FeatureViewDirectory, public FeatureInternal::ViewLeasePort {
public:
    std::map<std::string,std::shared_ptr<View>> views;
    std::shared_ptr<HostInternal::FeatureViewLease> internalLease
        =std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    std::vector<HostFeatureView> GetViews(const HostViewTargets& targets) const override
    {
        std::vector<HostFeatureView> result;
        for (const auto& id:targets.viewIds) if (views.count(id)) result.push_back(views.at(id)->view);
        return result;
    }
    std::shared_ptr<FeatureViewService> GetFeaturePort(const std::string& id) const override {return views.count(id)?views.at(id):nullptr;}
    std::shared_ptr<OverlayService> GetOverlayPort(const std::string& id) const override {return views.count(id)?views.at(id):nullptr;}
    std::optional<HostInputView> GetInputView(const HostViewTarget& target) const override
    {
        const auto found=views.find(target.viewId); if (found==views.end()) return {};
        const auto& v=*found->second; return HostInputView{v.view,v.renderer,v.interactor};
    }
    std::weak_ptr<const HostInternal::FeatureViewLease> GetLease(
        std::string_view viewId) const override
    {
        if (views.count(std::string(viewId))==0) return {};
        return internalLease;
    }
};
void TestVolumePresentation(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(17,17,17);image->AllocateScalars(VTK_FLOAT,1);std::fill_n(static_cast<float*>(image->GetScalarPointer()),17*17*17,1.f);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);const auto graph=data->GetDataGraph();const auto sourceData=data->GetData(graph,source);
    RoiRequest request;request.definition.source=source;request.metadata.name="volume";RoiPrimitive box;box.localToSource={4,0,0,8,0,4,0,8,0,0,4,8,0,0,0,1};request.definition.nodes={{RoiNodeKind::Primitive,box}};
    const auto created=data->SetRoi(request);Require(created.error==RoiError::None && created.roi,"volume ROI creation failed");
    const auto read=data->GetRoi(data->GetDataGraph(),created.roi->revision,source).roi;Require(bool(read),"volume ROI read failed");
    auto lifetime=DataInternal::RevisionLifetime::Get(sourceData);auto reader=lifetime->StartResourceUse(source,"roi-volume-frame-test");Require(bool(reader),"volume reader rejected");
    auto readers=std::make_shared<std::vector<std::shared_ptr<const DataInternal::DataResourceLease>>>();readers->push_back(std::move(reader));
    RoiPresentationSettings settings;settings.volumeEnabled=true;settings.colour={1,0,0};
    auto product=RoiVolume::Prepare(sourceData,{{read,settings}},readers,1,[]{});readers.reset();
    Require(product->size==std::array<int,3>{9,9,9},"volume texture must use the ROI candidate box");
    Require(product->mask.size()==std::size_t(9*9*9),"volume mask layout differs from the 1 B palette format");
    Require(std::all_of(product->mask.begin(),product->mask.end(),[](std::uint8_t value){return value==1;}),"volume mask membership differs from the independent closed cube");
    Require(product->palette[4]==1.f && product->palette[5]==0.f && product->palette[6]==0.f && product->palette[7]==1.f,"volume palette differs from the requested opaque red");
    vtkNew<vtkRenderer> renderer;vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetMultiSamples(0);window->SetSize(128,128);window->AddRenderer(renderer);
    vtkNew<vtkOpenGLGPUVolumeRayCastMapper> mapper;mapper->SetInputData(image);mapper->SetAutoAdjustSampleDistances(0);mapper->SetSampleDistance(.5);
    vtkNew<vtkVolume> volume;volume->SetMapper(mapper);volume->GetProperty()->ShadeOff();volume->GetProperty()->SetInterpolationTypeToNearest();
    volume->GetProperty()->GetRGBTransferFunction()->AddRGBPoint(0,1,1,1);volume->GetProperty()->GetRGBTransferFunction()->AddRGBPoint(1,1,1,1);
    volume->GetProperty()->GetScalarOpacity()->AddPoint(0,.04);volume->GetProperty()->GetScalarOpacity()->AddPoint(1,.04);renderer->AddVolume(volume);
    auto* camera=renderer->GetActiveCamera();camera->ParallelProjectionOn();camera->SetPosition(8,8,60);camera->SetFocalPoint(8,8,8);camera->SetViewUp(0,1,0);camera->SetParallelScale(12);camera->SetClippingRange(.1,100);
    window->Render();window->WaitForCompletion(); // Host invokes effect hooks only inside an initialized context.
    std::vector<std::function<void(RenderInternal::FrameOutcome)>> completions;RenderEffectTarget target;target.targetKind=RenderTargetKind::Volume;target.mapper=mapper;target.shaderProperty=volume->GetShaderProperty();target.inputStamp={source};
    unsigned registrations=0;bool rejectFrameUse=false;
    auto completion=std::make_shared<TestFrameCompletionPort>();
    completion->queue=[&](std::function<void(RenderInternal::FrameOutcome)> callback){++registrations;if(rejectFrameUse)return false;completions.push_back(std::move(callback));return true;};
    auto effect=std::make_shared<RoiVolume::Effect>();
    auto binding=effect->BuildEffectBindingInternal(
        target,RenderBindingUse::Current,completion);Require(bool(binding),"volume effect binding unavailable");
    const auto frame=[&]{Require(binding->OnRenderStart(renderer),"volume effect start failed");window->Render();Require(binding->OnRenderStop(),"volume effect stop failed");window->WaitForCompletion();
        auto pending=std::move(completions);completions.clear();for(auto& callback:pending)callback({1,true,true});
        std::unique_ptr<unsigned char[]> pixels(window->GetRGBACharPixelData(0,0,127,127,0));Require(bool(pixels),"volume frame readback failed");return std::vector<unsigned char>(pixels.get(),pixels.get()+128*128*4);};
    const auto plain=frame();Require(registrations==0 && completions.empty(),"disabled volume registered a frame use");effect->SetProduct(product);const auto coloured=frame();
    Require(effect->GetState().status==RenderInternal::EffectStatus::Ready && effect->GetState().renderedRevision==1,"volume readiness lacks a completed actual frame");
    unsigned changed=0,red=0;for(std::size_t i=0;i<plain.size();i+=4){changed+=plain[i]!=coloured[i] || plain[i+1]!=coloured[i+1] || plain[i+2]!=coloured[i+2];red+=int(coloured[i])>int(coloured[i+1])+8 && int(coloured[i])>int(coloured[i+2])+8;}
    Require(changed>500 && red>500,"ROI volume settings did not colour actual CT samples");
    // Disable restores the same volume mapper/TF output exactly; no boundary actor participates.
    const DataRevisionRef unrelated{data->CreateDataEntityId(),1};Require(binding->SetRenderInput({unrelated}) && frame()==plain,"an unrelated candidate input received the previous source ROI effect");
    Require(binding->SetRenderInput({source}),"volume source restore failed");
    effect->SetProduct({});const auto admittedBeforeDisable=registrations;Require(frame()==plain && registrations==admittedBeforeDisable,"disabling ROI volume changed CT pixels or registered a frame use");
    effect->SetProduct(product);rejectFrameUse=true;const auto beforeReject=registrations;
    Require(!binding->OnRenderStart(renderer) && effect->GetState().status==RenderInternal::EffectStatus::Failed && effect->GetState().message.find("before sampling")!=std::string::npos,"frame-use refusal was not visible before GPU sampling");
    window->Render();Require(binding->OnRenderStop(),"rejected frame stop failed");window->WaitForCompletion();
    std::unique_ptr<unsigned char[]> rejectedPixels(window->GetRGBACharPixelData(0,0,127,127,0));
    Require(rejectedPixels && std::equal(plain.begin(),plain.end(),rejectedPixels.get()) && completions.empty() && registrations==beforeReject+1,"rejected frame use still drew ROI samples or queued a use");
    rejectFrameUse=false;

    effect->SetProduct(product);Require(binding->OnRenderStart(renderer),"volume retirement start failed");window->Render();Require(binding->OnRenderStop(),"volume retirement stop failed");window->WaitForCompletion();
    std::weak_ptr<const RoiVolume::Product> retained=product;effect->SetProduct({});binding->ResetEffect();product.reset();
    Require(!retained.expired() && GetReaderHeld(*data,scope,"roi-volume-frame-test"),"submitted volume frame lost its mask/reader before completion");
    for(auto& callback:completions)callback({2,true,true});completions.clear();
    Require(retained.expired() && !GetReaderHeld(*data,scope,"roi-volume-frame-test"),"completed volume frame retained its mask/reader");
    binding.reset();effect.reset();renderer->RemoveVolume(volume);window->Finalize();
    std::cout<<"ROI volume actual frame changed="<<changed<<" red="<<red<<" disabled=exact; mask/reader retirement passed\n";
}
void TestVolumeEffectAllowsIsoDataStage()
{
    auto data = std::make_shared<RawVolumeDataManager>();
    vtkNew<vtkImageData> image;
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
    for (int index = 0; index < 64; ++index) values[index] = index % 2 ? 9 : 3;
    const DataRevisionRef source{data->CreateDataEntityId(), 1};
    DataTransaction transaction;
    VtkDataBridge bridge;
    transaction.outputs.push_back({source.entityId, 0, DataTypes::imageGrid3D, {}, bridge.CreateImagePayload(image), {}});
    transaction.bindings.push_back({std::string(primaryVolumeBinding), 0, true, {}, source});
    Require(data->SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded,
        "ISO effect staging fixture did not publish its input");
    const auto input = data->GetPrimaryImage();

    auto events = std::make_shared<SharedStateBroadcaster>();
    AppServiceArgs args;
    args.dataManager = data;
    args.interactionState = std::make_shared<SharedInteractionState>(events);
    args.eventSource = events;
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);
    auto ports = CreateAppPorts(std::move(args));
    Require(ports.renderBind->SetRenderTarget(window, vtkSmartPointer<vtkRenderer>::New()),
        "ISO effect staging fixture could not attach its renderer");
    auto effect = std::make_shared<RoiVolume::Effect>();
    Require(ports.featureView->AttachRenderEffect(effect), "could not attach the real ROI volume effect");
    std::uint64_t revision = 1;
    for (const auto mode : {VizMode::IsoSurface, VizMode::CompositeIsoSurface}) {
        AppViewUpdate update;
        update.mode = mode;
        Require(ports.app.view->SendViewUpdate(update), "ISO mode request rejected");
        Require(ports.dataStage->StartDataStage(input, revision) == DataStageStatus::Preparing,
            "could not start the real ROI volume effect candidate");
        auto status = ports.dataStage->SetDataStageReady(input, revision);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (status == DataStageStatus::Preparing && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            status = ports.dataStage->SetDataStageReady(input, revision);
        }
        Require(status == DataStageStatus::Ready && ports.dataStage->SetViewStage(input, revision),
            "real ROI volume effect blocked an ISO data commit");
        ports.dataStage->SetDataStageComplete(revision++);
        std::cout << "[PASS] R2C-P1-01 real RoiVolumeEffect in "
            << (mode == VizMode::IsoSurface ? "IsoSurface" : "CompositeIsoSurface") << '\n';
    }
    ports.taskControl->StopTasks(std::chrono::steady_clock::now() + std::chrono::seconds(3));
    window->Finalize();
}
void TestVolumeEffectPolyDataTarget()
{
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(17,17,17);image->AllocateScalars(VTK_FLOAT,1);std::fill_n(static_cast<float*>(image->GetScalarPointer()),17*17*17,1.f);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);const auto sourceData=data->GetData(data->GetDataGraph(),source);
    RoiRequest request;request.definition.source=source;request.metadata.name="poly-target";RoiPrimitive box;box.localToSource={4,0,0,8,0,4,0,8,0,0,4,8,0,0,0,1};request.definition.nodes={{RoiNodeKind::Primitive,box}};
    const auto created=data->SetRoi(request);Require(created.error==RoiError::None && created.roi,"poly-target ROI creation failed");
    const auto read=data->GetRoi(data->GetDataGraph(),created.roi->revision,source).roi;Require(bool(read),"poly-target ROI read failed");
    auto lifetime=DataInternal::RevisionLifetime::Get(sourceData);auto reader=lifetime->StartResourceUse(source,"roi-volume-frame-test");Require(bool(reader),"poly-target reader rejected");
    auto readers=std::make_shared<std::vector<std::shared_ptr<const DataInternal::DataResourceLease>>>();readers->push_back(std::move(reader));
    RoiPresentationSettings settings;settings.colour={1,0,0};
    auto product=RoiVolume::Prepare(sourceData,{{read,settings}},readers,1,[]{});readers.reset();Require(product->size==std::array<int,3>{9,9,9},"poly-target texture must use the ROI box");
    vtkNew<vtkPlaneSource> plane;plane->SetOrigin(-4,-4,8);plane->SetPoint1(20,-4,8);plane->SetPoint2(-4,20,8);plane->SetXResolution(24);plane->SetYResolution(24);plane->Update();
    vtkNew<vtkPolyDataMapper> mapper;mapper->SetInputConnection(plane->GetOutputPort());
    vtkNew<vtkActor> actor;actor->SetMapper(mapper);actor->GetProperty()->LightingOff();actor->GetProperty()->SetColor(.2,.2,.2);
    vtkNew<vtkRenderer> renderer;vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetMultiSamples(0);window->SetSize(128,128);window->AddRenderer(renderer);renderer->AddActor(actor);
    auto* camera=renderer->GetActiveCamera();camera->ParallelProjectionOn();camera->SetPosition(8,8,40);camera->SetFocalPoint(8,8,8);camera->SetViewUp(0,1,0);camera->SetParallelScale(20);camera->SetClippingRange(.1,100);
    window->Render();window->WaitForCompletion();
    std::vector<std::function<void(RenderInternal::FrameOutcome)>> completions;
    auto completion=std::make_shared<TestFrameCompletionPort>();completion->queue=[&](std::function<void(RenderInternal::FrameOutcome)> callback){completions.push_back(std::move(callback));return true;};
    RenderEffectTarget target;target.targetKind=RenderTargetKind::PolyData;target.mapper=mapper;target.shaderProperty=actor->GetShaderProperty();target.inputStamp={source};
    auto effect=std::make_shared<RoiVolume::Effect>();auto binding=effect->BuildEffectBindingInternal(target,RenderBindingUse::Current,completion);
    Require(bool(binding),"poly-target effect binding unavailable");
    const auto frame=[&]{Require(binding->OnRenderStart(renderer),"poly-target effect start failed");window->Render();Require(binding->OnRenderStop(),"poly-target effect stop failed");window->WaitForCompletion();
        auto pending=std::move(completions);completions.clear();for(auto& callback:pending)callback({1,true,true});
        std::unique_ptr<unsigned char[]> pixels(window->GetRGBACharPixelData(0,0,127,127,0));Require(bool(pixels),"poly-target frame readback failed");return std::vector<unsigned char>(pixels.get(),pixels.get()+128*128*4);};
    const auto plain=frame();effect->SetProduct(product);const auto coloured=frame();
    Require(effect->GetState().status==RenderInternal::EffectStatus::Ready,"poly-target readiness lacks a completed actual frame");
    const auto sample=[&](const std::array<double,3>& world){renderer->SetWorldPoint(world[0],world[1],world[2],1.);renderer->WorldToDisplay();const auto* display=renderer->GetDisplayPoint();const int x=int(std::lround(display[0])),y=int(std::lround(display[1]));Require(x>=0 && x<128 && y>=0 && y<128,"poly-target sample left the viewport");const auto offset=(std::size_t(y)*128+std::size_t(x))*4;return std::array<int,3>{int(coloured[offset]),int(coloured[offset+1]),int(coloured[offset+2])};};
    const auto plainSample=[&](const std::array<double,3>& world){renderer->SetWorldPoint(world[0],world[1],world[2],1.);renderer->WorldToDisplay();const auto* display=renderer->GetDisplayPoint();const int x=int(std::lround(display[0])),y=int(std::lround(display[1]));const auto offset=(std::size_t(y)*128+std::size_t(x))*4;return std::array<int,3>{int(plain[offset]),int(plain[offset+1]),int(plain[offset+2])};};
    const auto inside=sample({8,8,8}),outside=sample({0,8,8}),plainInside=plainSample({8,8,8}),plainOutside=plainSample({0,8,8});
    Require(inside[0]>inside[1]+40 && inside[0]>inside[2]+40,"PolyData effect did not tint the surface inside the ROI");
    Require(outside==plainOutside,"PolyData effect painted the surface outside the ROI");
    Require(inside!=plainInside,"PolyData effect did not change any inside-ROI pixel");
    effect->SetProduct({});Require(frame()==plain,"poly-target disable did not restore the original surface exactly");
    binding->ResetEffect();binding.reset();effect.reset();renderer->RemoveActor(actor);window->Finalize();
    std::cout<<"roi-volume-polydata: inside="<<inside[0]<<","<<inside[1]<<","<<inside[2]<<" outside_exact=1 disable_exact=1 passed\n";
}

void TestBoundaryPresentation(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_FLOAT,1);std::fill_n(static_cast<float*>(image->GetScalarPointer()),125,1.f);const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"boundary settings attach failed");
    RoiRequest request;request.metadata.name="boundary";RoiPrimitive box;box.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};request.definition={source,{{RoiNodeKind::Primitive,box}}};const auto made=data->SetRoi(request);Require(made.error==RoiError::None && made.roi,"boundary ROI creation failed");
    auto* camera=main->renderer->GetActiveCamera();camera->ParallelProjectionOn();camera->SetPosition(2,2,12);camera->SetFocalPoint(2,2,2);camera->SetViewUp(0,1,0);camera->SetParallelScale(4);camera->SetClippingRange(.1,30);
    vtkNew<vtkCubeSource> obstacle;obstacle->SetBounds(-20,20,-20,20,5,6);vtkNew<vtkPolyDataMapper> mapper;mapper->SetInputConnection(obstacle->GetOutputPort());vtkNew<vtkActor> actor;actor->SetMapper(mapper);actor->GetProperty()->SetColor(.2,.2,.2);actor->GetProperty()->LightingOff();main->renderer->AddActor(actor);
    RoiEditingRequest presentation;presentation.action=RoiEditingAction::SetPresentation;presentation.roi=made.roi->revision;presentation.presentation=RoiPresentationSettings{};
    const auto pixels=[&]{main->window->Render();main->window->WaitForCompletion();std::unique_ptr<unsigned char[]> rgba(main->window->GetRGBACharPixelData(0,0,127,127,0));Require(bool(rgba),"boundary frame read failed");return std::vector<unsigned char>(rgba.get(),rgba.get()+128*128*4);};
    const auto obstacleOnly=pixels();Require(editor.SendRequest(presentation).error==RoiError::None,"default boundary setting failed");const auto normal=pixels();
    unsigned dashed=0;for(std::size_t i=0;i<normal.size();i+=4)dashed+=normal[i]!=obstacleOnly[i] || normal[i+1]!=obstacleOnly[i+1] || normal[i+2]!=obstacleOnly[i+2];
    // 默认两遍绘制：被遮挡段以虚线可见（像素有变化），但比全置顶稀疏。
    Require(dashed>0,"Default boundary did not draw occluded ROI boundary pixels");
    presentation.presentation->boundary=RoiBoundaryDisplay::AllOnTop;Require(editor.SendRequest(presentation).error==RoiError::None,"AllOnTop boundary setting failed");const auto top=pixels();unsigned changed=0;for(std::size_t i=0;i<top.size();i+=4)changed+=top[i]!=normal[i] || top[i+1]!=normal[i+1] || top[i+2]!=normal[i+2];Require(changed>80,"AllOnTop did not draw occluded ROI boundary pixels");
    Require(dashed<changed,"Default occluded boundary is not sparser than AllOnTop (dashed layer expected)");
    presentation.presentation->boundary=RoiBoundaryDisplay::Off;Require(editor.SendRequest(presentation).error==RoiError::None && pixels()==obstacleOnly,"Off did not hide all boundary pixels");
    const auto stable=data->GetDataGraph().commitId;presentation.presentation->volumeEnabled=true;const auto rejected=editor.SendRequest(presentation);
    Require(rejected.error==RoiError::Unavailable && rejected.message.find("occupied")!=std::string::npos && data->GetDataGraph().commitId==stable,"occupied single effect slot modified metadata or lacked its reason");
    presentation.presentation->volumeEnabled=false;presentation.presentation->opacityScale=std::numeric_limits<double>::quiet_NaN();Require(editor.SendRequest(presentation).error==RoiError::InvalidRequest && data->GetDataGraph().commitId==stable,"invalid display parameters changed the catalogue");
    Require(editor.DetachHost(),"boundary settings detach failed");main->renderer->RemoveActor(actor);
    std::cout<<"ROI boundary occluded Default=exact AllOnTop changed="<<changed<<" Off=exact; busy=reject/no commit\n";
}
// 光滑体素笔刷 ROI（RoiShape::Brush）被前置不透明网格完全遮挡：壳体本身被
// GL_LEQUAL 剔除，光滑等值面上也几乎没有 >=60° 特征折痕，必须由掠射角轮廓透视
// 通道在 3D 视图透出中空闭合环带；Default 只透出遮挡区、AllOnTop 在模型上方
// 画清晰轮廓、Off/隐藏严格零像素，未遮挡时半透明壳体照常渲染且不写深度。
void TestShellContourOccludedBrush()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(25,25,25);image->AllocateScalars(VTK_FLOAT,1);
    std::fill_n(static_cast<float*>(image->GetScalarPointer()),25*25*25,1.f);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    // 生产 3D 视图的深度剥离配置（AlphaBitPlanes/无 MSAA/最多 4 peel）。
    auto oit=std::make_shared<View>("oit",HostRenderViewRole::Primary3D,true);
    main->source=source;oit->source=source;views->views={{"main",main},{"oit",oit}};
    auto* camera=main->renderer->GetActiveCamera();
    for(const auto& view:{main,oit}){
        auto* viewCamera=view->renderer->GetActiveCamera();
        viewCamera->ParallelProjectionOn();viewCamera->SetPosition(12,12,60);viewCamera->SetFocalPoint(12,12,12);
        viewCamera->SetViewUp(0,1,0);viewCamera->SetParallelScale(11);viewCamera->SetClippingRange(.1,200);
    }
    RoiEditingHostFeature editor({{"main"},{{"main","oit"},{}}});HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"shell contour attach failed");
    vtkNew<OverlayRenderStateProbe> overlayProbe;main->renderer->AddViewProp(overlayProbe);
    vtkNew<OverlayRenderStateProbe> oitOverlayProbe;oit->renderer->AddViewProp(oitOverlayProbe);
    RoiPrimitive brush;brush.shape=RoiShape::Brush;brush.radius=4.;brush.path={{12.,12.,12.}};
    RoiRequest request;request.metadata.name="smooth-brush-occluded";request.definition={source,{{RoiNodeKind::Primitive,brush}}};
    const auto made=data->SetRoi(request);Require(made.error==RoiError::None && made.roi,"shell contour brush fixture failed");
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=made.roi->revision;
    Require(editor.SendRequest(show).error==RoiError::None,"shell contour brush Show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"shell contour brush display failed");
    const auto render=[&]{main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();};
    const auto pixels=[&]{render();std::unique_ptr<unsigned char[]> rgba(main->window->GetRGBACharPixelData(0,0,127,127,0));Require(bool(rgba),"shell contour frame read failed");return std::vector<unsigned char>(rgba.get(),rgba.get()+128*128*4);};
    const auto depth=[&]{render();std::unique_ptr<float[]> z(main->window->GetZbufferData(0,0,127,127));Require(bool(z),"shell contour depth read failed");return std::vector<float>(z.get(),z.get()+128*128);};
    RoiEditingRequest presentation;presentation.action=RoiEditingAction::SetPresentation;presentation.roi=made.roi->revision;presentation.presentation=RoiPresentationSettings{};
    const auto setBoundary=[&](RoiBoundaryDisplay mode){presentation.presentation->boundary=mode;Require(editor.SendRequest(presentation).error==RoiError::None,"shell contour boundary request failed");};
    const auto projectOn=[&](vtkRenderer* renderer,double x,double y,double z){renderer->SetWorldPoint(x,y,z,1.);renderer->WorldToDisplay();const auto* display=renderer->GetDisplayPoint();return std::array<double,2>{display[0],display[1]};};
    const auto project=[&](double x,double y,double z){return projectOn(main->renderer,x,y,z);};
    struct ContourStats final {unsigned changed=0,core=0,quadrant[4]{};double farthest=0,coreSum=0,ringSum=0;unsigned corePixels=0,ringPixels=0;};
    const auto analyse=[&](const std::vector<unsigned char>& frame,const std::vector<unsigned char>& baseline,const std::array<double,2>& centre,double radius){
        ContourStats result;
        for(int y=0;y<128;++y)for(int x=0;x<128;++x){
            const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
            const double dx=x+.5-centre[0],dy=y+.5-centre[1],distance=std::hypot(dx,dy);
            const int sum=int(frame[offset])+int(frame[offset+1])+int(frame[offset+2]);
            if(distance<=radius*.5){result.coreSum+=sum;++result.corePixels;}
            else if(distance>=radius*.85 && distance<=radius*1.1){result.ringSum+=sum;++result.ringPixels;}
            if(frame[offset]==baseline[offset] && frame[offset+1]==baseline[offset+1] && frame[offset+2]==baseline[offset+2])continue;
            ++result.changed;result.farthest=std::max(result.farthest,distance);
            if(distance<=radius*.5)++result.core;
            ++result.quadrant[(x>=centre[0]?1:0)+(y>=centre[1]?2:0)];
        }
        return result;
    };
    // 未遮挡：Default 下壳体半透明填充正常；覆盖阶段的轮廓不得越过背景深度，
    // 且壳体/轮廓都不得写场景深度。
    setBoundary(RoiBoundaryDisplay::Off);const auto plain=pixels();
    setBoundary(RoiBoundaryDisplay::Default);const auto shellFrame=pixels();
    auto* shell=VisibleRoiShellActor(main);auto* contourActor=VisibleRoiShellContourActor(main);
    Require(shell!=nullptr && contourActor!=nullptr,"unoccluded smooth brush lacks the shell/contour actor pair");
    Require(contourActor->GetMapper()->GetInputDataObject(0,0)==shell->GetMapper()->GetInputDataObject(0,0),"contour channel does not share the exact shell display surface");
    const auto centre=project(12,12,12);
    // 用未遮挡壳体的实际光栅化范围确定轮廓半径（体素等值面的法向掠射位置可能
    // 略在包围盒投影之内，不能用包围盒代替屏幕轮廓）。
    unsigned shellChangedCount=0;double silhouette=0;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        if(shellFrame[offset]==plain[offset] && shellFrame[offset+1]==plain[offset+1] && shellFrame[offset+2]==plain[offset+2])continue;
        ++shellChangedCount;silhouette=std::max(silhouette,std::hypot(x+.5-centre[0],y+.5-centre[1]));
    }
    Require(shellChangedCount>50 && silhouette>12.,"unoccluded smooth brush did not draw its translucent 3D shell");
    const double radius=silhouette;
    // 前置不透明网格完全遮挡笔刷球。
    vtkNew<vtkCubeSource> obstacle;obstacle->SetBounds(-40,64,-40,64,30,32);
    vtkNew<vtkPolyDataMapper> obstacleMapper;obstacleMapper->SetInputConnection(obstacle->GetOutputPort());
    vtkNew<vtkActor> obstacleActor;obstacleActor->SetMapper(obstacleMapper);obstacleActor->GetProperty()->SetColor(.2,.2,.2);obstacleActor->GetProperty()->LightingOff();
    main->renderer->AddActor(obstacleActor);
    setBoundary(RoiBoundaryDisplay::Off);const auto occludedPlain=pixels();const auto occludedPlainDepth=depth();
    setBoundary(RoiBoundaryDisplay::Default);const auto occludedDefault=pixels();
    // 遮挡场景中壳体被剔除、实线边被深度拒绝；既有 RoiXrayActor 覆盖遍仍会在其
    // 虚线片元处写深度（vtkOpenGLActor::Render 不透明路径，历史行为）。轮廓通道
    // 自己不得写深度：所有深度差异必须落在既有 xray 特征线投影附近。
    const auto actorSegmentsOn=[&](vtkRenderer* renderer,const char* className){std::vector<std::array<double,4>> segments;
        auto* props=renderer->GetViewProps();props->InitTraversal();
        while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);
            if(!actor || std::string(actor->GetClassName())!=className || !actor->GetVisibility() || !actor->GetMapper())continue;
            auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(!mesh)continue;
            const auto append=[&](vtkCellArray* cells){if(!cells)return;cells->InitTraversal();vtkIdType count=0;const vtkIdType* ids=nullptr;
                while(cells->GetNextCell(count,ids)){std::array<double,2> previous{};
                    for(vtkIdType i=0;i<count;++i){double p[3];mesh->GetPoint(ids[i],p);double h[4]{p[0],p[1],p[2],1},world[4];actor->GetMatrix()->MultiplyPoint(h,world);
                        renderer->SetWorldPoint(world);renderer->WorldToDisplay();const auto* display=renderer->GetDisplayPoint();
                        const std::array<double,2> current{display[0],display[1]};if(i>0)segments.push_back({previous[0],previous[1],current[0],current[1]});previous=current;}
                    if(count==1)segments.push_back({previous[0],previous[1],previous[0],previous[1]});}};
            append(mesh->GetLines());append(mesh->GetVerts());}
        return segments;};
    const auto actorSegments=[&](const char* className){return actorSegmentsOn(main->renderer,className);};
    const auto nearSegment=[](double x,double y,const std::array<double,4>& segment){const double dx=segment[2]-segment[0],dy=segment[3]-segment[1],length=dx*dx+dy*dy,t=length?std::clamp(((x-segment[0])*dx+(y-segment[1])*dy)/length,0.,1.):0.;return std::hypot(x-segment[0]-t*dx,y-segment[1]-t*dy)<=2.5;};
    const auto nearAny=[&](double x,double y,const std::vector<std::array<double,4>>& segments){return std::any_of(segments.begin(),segments.end(),[&](const auto& segment){return nearSegment(x,y,segment);});};
    const auto depthDefault=depth();const auto xrayLines=actorSegments("RoiXrayActor");
    unsigned explainedWrites=0;bool unexplainedWrite=false;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){const auto offset=std::size_t(y)*128+std::size_t(x);if(depthDefault[offset]==occludedPlainDepth[offset])continue;++explainedWrites;
        if(!nearAny(x+.5,y+.5,xrayLines))unexplainedWrite=true;}
    Require(!unexplainedWrite,"Default contour channel wrote scene depth outside the pre-existing xray feature-edge pixels");
    Require(!xrayLines.empty() || explainedWrites==0,"Default contour channel wrote the scene depth buffer");
    Require(VisibleRoiShellContourActor(main)==contourActor,"occluded Default hid or replaced the contour channel");
    // 特征折痕边（实线/透视共用同一几何）像素先排除：它们不是本通道的贡献，
    // 排除后剩余变化必须全部是轮廓环带，环内不得有任何轮廓片元。
    const auto edgeLines=actorSegments("RoiBoundaryActor");
    const auto def=analyse(occludedDefault,occludedPlain,centre,radius);
    unsigned ringChanged=0,ringCore=0;std::array<unsigned,4> ringQuad{};double ringFarthest=0;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        if(nearAny(x+.5,y+.5,edgeLines))continue;
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        if(occludedDefault[offset]==occludedPlain[offset] && occludedDefault[offset+1]==occludedPlain[offset+1] && occludedDefault[offset+2]==occludedPlain[offset+2])continue;
        const double distance=std::hypot(x+.5-centre[0],y+.5-centre[1]);
        ++ringChanged;ringFarthest=std::max(ringFarthest,distance);
        if(distance<=radius*.5)++ringCore;
        ++ringQuad[(x>=centre[0]?1:0)+(y>=centre[1]?2:0)];
    }
    std::cerr<<"contour-default changed="<<def.changed<<" core="<<def.core<<" farthest="<<def.farthest
        <<" quadrants="<<def.quadrant[0]<<","<<def.quadrant[1]<<","<<def.quadrant[2]<<","<<def.quadrant[3]<<" radius="<<radius
        <<" ringChanged="<<ringChanged<<" ringCore="<<ringCore<<" ringFarthest="<<ringFarthest<<" edges="<<edgeLines.size()<<'\n';
    Require(ringChanged>60,"Default contour through the opaque occluder is missing or degenerate (feature edges excluded)");
    Require(ringCore<=4,"Default contour smeared the occluded ROI interior instead of a hollow ring");
    Require(ringQuad[0]>3 && ringQuad[1]>3 && ringQuad[2]>3 && ringQuad[3]>3,"Default contour ring is not closed in all quadrants");
    Require(ringFarthest>=radius*.8 && ringFarthest<=radius*1.1,"Default contour did not stay on the ROI silhouette ring");
    Require(double(ringChanged)<0.5*3.141592653589793*radius*radius,"Default contour filled the whole ROI disc instead of a ring");
    // AllOnTop：壳体与轮廓都置顶。以 Default 帧（已排除特征边）的轮廓足迹为掩码，
    // 掩码像素在 AllOnTop 帧必须明显亮于仅有半透明壳体的内部区域。
    setBoundary(RoiBoundaryDisplay::AllOnTop);const auto occludedTop=pixels();
    const auto top=analyse(occludedTop,occludedPlain,centre,radius);
    double bandSum=0,coreSum=0,plainCoreSum=0;unsigned bandPixels=0,corePixels=0;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        if(nearAny(x+.5,y+.5,edgeLines))continue;
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        const int sum=int(occludedTop[offset])+int(occludedTop[offset+1])+int(occludedTop[offset+2]);
        const bool changed=occludedDefault[offset]!=occludedPlain[offset] || occludedDefault[offset+1]!=occludedPlain[offset+1] || occludedDefault[offset+2]!=occludedPlain[offset+2];
        if(changed){bandSum+=sum;++bandPixels;}
        else if(std::hypot(x+.5-centre[0],y+.5-centre[1])<=radius*.4){
            coreSum+=sum;++corePixels;
            plainCoreSum+=int(occludedPlain[offset])+int(occludedPlain[offset+1])+int(occludedPlain[offset+2]);
        }
    }
    std::cerr<<"contour-allontop changed="<<top.changed<<" band="<<bandSum<<"/"<<bandPixels
        <<" core="<<coreSum<<"/"<<corePixels<<" plainCore="<<plainCoreSum<<"/"<<corePixels<<" edges="<<edgeLines.size()<<'\n';
    Require(top.changed>120,"AllOnTop contour is missing or degenerate");
    Require(bandPixels>60 && corePixels>20 && bandSum/bandPixels>coreSum/corePixels+100.,
        "AllOnTop did not draw a clearly brighter contour band over the on-top translucent shell");
    // 核心区（排除轮廓环与特征边）相对 occludedPlain 同区必须显著变亮：证明壳体
    // 本身也确实盖到了遮挡物上，而不是只有轮廓环在画。
    Require(coreSum/corePixels>plainCoreSum/corePixels+60.,
        "AllOnTop shell core did not fill over the opaque occluder (only the ring was drawn)");
    Require(depth()==occludedPlainDepth,"AllOnTop shell/contour wrote the scene depth buffer");
    // Off 与隐藏严格零像素。
    setBoundary(RoiBoundaryDisplay::Off);Require(pixels()==occludedPlain,"Off still drew contour pixels");
    setBoundary(RoiBoundaryDisplay::Default);Require(pixels()!=occludedPlain,"Default did not restore the contour after Off");
    show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"shell contour Hide failed");
    Require(pixels()==occludedPlain,"hidden ROI still drew contour pixels");
    show.isVisible=true;Require(editor.SendRequest(show).error==RoiError::None,"shell contour Show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"shell contour restore display failed");
    // 覆盖阶段 Scoped* 零泄漏：Default 与 AllOnTop 都经过同一半透明/OIT 遍，
    // 轮廓绘制后后续 overlay prop 观察到的 GL 状态必须一致（Off 帧没有半透明遍，
    // 其 pass 级基线不同，只记录不比较）。
    const auto probeState=[&](RoiBoundaryDisplay mode){overlayProbe->called=false;setBoundary(mode);(void)pixels();Require(overlayProbe->called,"overlay state probe was not drawn");return std::array<GLboolean,3>{overlayProbe->depthMask,overlayProbe->depthTest,overlayProbe->blend};};
    const auto stateDefault=probeState(RoiBoundaryDisplay::Default);
    const auto stateTop=probeState(RoiBoundaryDisplay::AllOnTop);
    const auto stateOff=probeState(RoiBoundaryDisplay::Off);
    Require(stateDefault==stateTop,"shell contour leaked GL depth/blend state between Default and AllOnTop overlay draws");
    std::cerr<<"contour-overlay-state default="<<int(stateDefault[0])<<","<<int(stateDefault[1])<<","<<int(stateDefault[2])
        <<" top="<<int(stateTop[0])<<","<<int(stateTop[1])<<","<<int(stateTop[2])
        <<" off="<<int(stateOff[0])<<","<<int(stateOff[1])<<","<<int(stateOff[2])<<'\n';
    // 透视相机：视线方向为 VC 眼点到片元方向，环带仍需闭合且中空。
    camera->ParallelProjectionOff();camera->SetPosition(12,12,60);camera->SetFocalPoint(12,12,12);camera->SetViewAngle(30.);camera->SetClippingRange(.1,200);
    show.isVisible=true;Require(editor.SendRequest(show).error==RoiError::None,"perspective shell contour Show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"perspective shell contour display failed");
    setBoundary(RoiBoundaryDisplay::Off);const auto perspectivePlain=pixels();
    setBoundary(RoiBoundaryDisplay::Default);(void)pixels();
    const auto centreP=project(12,12,12);const double radiusP=radius;
    const auto perspective=pixels();const auto perspectiveStats=analyse(perspective,perspectivePlain,centreP,radiusP);
    const auto perspectiveEdges=actorSegments("RoiBoundaryActor");
    unsigned perspectiveRing=0,perspectiveCore=0;double perspectiveFarthest=0;std::array<unsigned,4> perspectiveQuad{};
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        if(nearAny(x+.5,y+.5,perspectiveEdges))continue;
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        if(perspective[offset]==perspectivePlain[offset] && perspective[offset+1]==perspectivePlain[offset+1] && perspective[offset+2]==perspectivePlain[offset+2])continue;
        const double distance=std::hypot(x+.5-centreP[0],y+.5-centreP[1]);
        ++perspectiveRing;perspectiveFarthest=std::max(perspectiveFarthest,distance);
        if(distance<=radiusP*.5)++perspectiveCore;
        ++perspectiveQuad[(x>=centreP[0]?1:0)+(y>=centreP[1]?2:0)];
    }
    std::cerr<<"contour-perspective changed="<<perspectiveStats.changed<<" ringChanged="<<perspectiveRing
        <<" ringCore="<<perspectiveCore<<" farthest="<<perspectiveFarthest<<" radius="<<radiusP<<'\n';
    Require(perspectiveRing>60 && perspectiveCore<=32 && perspectiveFarthest>=radiusP*.75
            && perspectiveQuad[0]>3 && perspectiveQuad[1]>3 && perspectiveQuad[2]>3 && perspectiveQuad[3]>3,
        "perspective camera lost the hollow contour band");
    // ---- OIT 深度剥离场景（生产 3D 视图配置：UseDepthPeeling/MaxPeels=4/
    // OcclusionRatio=0/AlphaBitPlanes=1/无 MSAA）。Default 下壳体留在剥离遍，被
    // 前置不透明遮挡物剔除，只剩 GL_GREATER 轮廓环；AllOnTop 下壳体与轮廓都必须
    // 完全脱离剥离遍（剥离 pass 会在片元着色器按 opaqueZ 直接 discard 被遮挡片元，
    // glDisable(GL_DEPTH_TEST) 无法绕过），改在 overlay 阶段无深度地盖到遮挡物上。
    vtkNew<vtkCubeSource> oitObstacle;oitObstacle->SetBounds(-40,64,-40,64,30,32);
    vtkNew<vtkPolyDataMapper> oitObstacleMapper;oitObstacleMapper->SetInputConnection(oitObstacle->GetOutputPort());
    vtkNew<vtkActor> oitObstacleActor;oitObstacleActor->SetMapper(oitObstacleMapper);
    oitObstacleActor->GetProperty()->SetColor(.2,.2,.2);oitObstacleActor->GetProperty()->LightingOff();
    oit->renderer->AddActor(oitObstacleActor);
    const auto oitPixels=[&]{oit->window->Render();oit->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();
        std::unique_ptr<unsigned char[]> rgba(oit->window->GetRGBACharPixelData(0,0,127,127,0));Require(bool(rgba),"OIT contour frame read failed");return std::vector<unsigned char>(rgba.get(),rgba.get()+128*128*4);};
    const auto oitDepth=[&]{oit->window->Render();oit->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();
        std::unique_ptr<float[]> z(oit->window->GetZbufferData(0,0,127,127));Require(bool(z),"OIT contour depth read failed");return std::vector<float>(z.get(),z.get()+128*128);};
    setBoundary(RoiBoundaryDisplay::Off);const auto oitPlain=oitPixels();const auto oitPlainDepth=oitDepth();
    {int rgba[4]{};oit->window->GetColorBufferSizes(rgba);Require(rgba[3]>=8,"OIT test window has no alpha planes; depth peeling would silently fall back to plain blending");}
    const auto oitCentre=projectOn(oit->renderer,12,12,12);
    setBoundary(RoiBoundaryDisplay::Default);const auto oitDefault=oitPixels();
    Require(VisibleRoiShellActor(oit)!=nullptr && VisibleRoiShellContourActor(oit)!=nullptr,"OIT view lacks the shell/contour actor pair");
    Require(oit->renderer->GetLastRenderingUsedDepthPeeling()!=0,"OIT Default silently fell back to the non-peeling translucent path");
    const auto oitEdges=actorSegmentsOn(oit->renderer,"RoiBoundaryActor");
    unsigned oitRing=0,oitCore=0;std::array<unsigned,4> oitQuad{};double oitFarthest=0;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        if(nearAny(x+.5,y+.5,oitEdges))continue;
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        if(oitDefault[offset]==oitPlain[offset] && oitDefault[offset+1]==oitPlain[offset+1] && oitDefault[offset+2]==oitPlain[offset+2])continue;
        const double distance=std::hypot(x+.5-oitCentre[0],y+.5-oitCentre[1]);
        ++oitRing;oitFarthest=std::max(oitFarthest,distance);
        if(distance<=radius*.5)++oitCore;
        ++oitQuad[(x>=oitCentre[0]?1:0)+(y>=oitCentre[1]?2:0)];
    }
    std::cerr<<"contour-oit default ring="<<oitRing<<" core="<<oitCore<<" farthest="<<oitFarthest<<" radius="<<radius<<'\n';
    Require(oitRing>60 && oitCore<=4 && oitFarthest>=radius*.8 && oitFarthest<=radius*1.1
            && oitQuad[0]>3 && oitQuad[1]>3 && oitQuad[2]>3 && oitQuad[3]>3,
        "OIT depth peeling lane lost the hollow closed Default contour ring");
    // 剥离遍之后主深度缓冲仍是遮挡物的不透明深度；轮廓通道自己不得写深度，
    // 深度差异仍只能来自既有 xray 特征线的覆盖遍写入。
    const auto oitDefaultDepth=oitDepth();const auto oitXrayLines=actorSegmentsOn(oit->renderer,"RoiXrayActor");
    unsigned oitExplainedWrites=0;bool oitUnexplainedWrite=false;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){const auto offset=std::size_t(y)*128+std::size_t(x);if(oitDefaultDepth[offset]==oitPlainDepth[offset])continue;++oitExplainedWrites;
        if(!nearAny(x+.5,y+.5,oitXrayLines))oitUnexplainedWrite=true;}
    Require(!oitUnexplainedWrite && (!oitXrayLines.empty() || oitExplainedWrites==0),"OIT Default contour channel wrote the scene depth buffer");
    // AllOnTop：脱离剥离遍后，壳体核心区必须真正盖到遮挡物上（比遮挡物基线显著
    // 变亮），轮廓环带仍要显著亮于核心区，且两者都不得写场景深度。
    setBoundary(RoiBoundaryDisplay::AllOnTop);const auto oitTop=oitPixels();
    Require(oit->renderer->GetLastRenderingUsedDepthPeeling()!=0,"OIT AllOnTop frame did not go through the depth peeling pass (test would be vacuous)");
    double oitBandSum=0,oitCoreSum=0,oitPlainCoreSum=0;unsigned oitBandPixels=0,oitCorePixels=0;
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        if(nearAny(x+.5,y+.5,oitEdges))continue;
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        const int sum=int(oitTop[offset])+int(oitTop[offset+1])+int(oitTop[offset+2]);
        const bool band=oitDefault[offset]!=oitPlain[offset] || oitDefault[offset+1]!=oitPlain[offset+1] || oitDefault[offset+2]!=oitPlain[offset+2];
        if(band){oitBandSum+=sum;++oitBandPixels;}
        else if(std::hypot(x+.5-oitCentre[0],y+.5-oitCentre[1])<=radius*.4){
            oitCoreSum+=sum;++oitCorePixels;
            oitPlainCoreSum+=int(oitPlain[offset])+int(oitPlain[offset+1])+int(oitPlain[offset+2]);
        }
    }
    std::cerr<<"contour-oit allontop band="<<oitBandSum<<"/"<<oitBandPixels<<" core="<<oitCoreSum<<"/"<<oitCorePixels
        <<" plainCore="<<oitPlainCoreSum<<"/"<<oitCorePixels<<'\n';
    Require(oitBandPixels>60 && oitCorePixels>20 && oitBandSum/oitBandPixels>oitCoreSum/oitCorePixels+100.,
        "OIT AllOnTop did not draw a clearly brighter contour band over the on-top translucent shell");
    Require(oitCoreSum/oitCorePixels>oitPlainCoreSum/oitCorePixels+60.,
        "OIT AllOnTop shell core did not fill over the opaque occluder (depth peeling still discarded it)");
    Require(oitDepth()==oitPlainDepth,"OIT AllOnTop shell/contour wrote the scene depth buffer");
    // 回到 Default：核心区恢复为中空（无壳体填充），环带仍在。
    setBoundary(RoiBoundaryDisplay::Default);const auto oitBack=oitPixels();
    unsigned oitBackRing=0,oitBackCore=0;double oitBackFarthest=0;std::array<unsigned,4> oitBackQuad{};
    for(int y=0;y<128;++y)for(int x=0;x<128;++x){
        if(nearAny(x+.5,y+.5,oitEdges))continue;
        const auto offset=(std::size_t(y)*128+std::size_t(x))*4;
        if(oitBack[offset]==oitPlain[offset] && oitBack[offset+1]==oitPlain[offset+1] && oitBack[offset+2]==oitPlain[offset+2])continue;
        const double distance=std::hypot(x+.5-oitCentre[0],y+.5-oitCentre[1]);
        ++oitBackRing;oitBackFarthest=std::max(oitBackFarthest,distance);
        if(distance<=radius*.5)++oitBackCore;
        ++oitBackQuad[(x>=oitCentre[0]?1:0)+(y>=oitCentre[1]?2:0)];
    }
    Require(oitBackRing>60 && oitBackCore<=4 && oitBackFarthest>=radius*.8
            && oitBackQuad[0]>3 && oitBackQuad[1]>3 && oitBackQuad[2]>3 && oitBackQuad[3]>3,
        "OIT back-to-Default did not restore the hollow ring / still leaked shell fill into the core");
    setBoundary(RoiBoundaryDisplay::Off);Require(oitPixels()==oitPlain,"OIT Off still drew contour pixels");
    show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"OIT shell contour Hide failed");
    Require(oitPixels()==oitPlain,"OIT hidden ROI still drew contour pixels");
    show.isVisible=true;Require(editor.SendRequest(show).error==RoiError::None,"OIT shell contour Show failed");
    // 先让 Show 的正式显示收敛，再切回 Default；Show 后立刻 SetPresentation 会用新
    // 读取快照替换 shown.read，使正在构建的显示结果被判为过期而卡在 Updating。
    PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"OIT Show did not converge");
    setBoundary(RoiBoundaryDisplay::Default);
    Require(oitPixels()!=oitPlain,"OIT Show did not restore the contour");
    // OIT 视图的覆盖阶段状态零泄漏：Default（壳体走剥离遍）与 AllOnTop（壳体走
    // overlay）之后，后续 overlay prop 观察到的 GL 深度/混合状态必须一致。
    const auto oitProbeState=[&](RoiBoundaryDisplay mode){oitOverlayProbe->called=false;setBoundary(mode);(void)oitPixels();Require(oitOverlayProbe->called,"OIT overlay state probe was not drawn");return std::array<GLboolean,3>{oitOverlayProbe->depthMask,oitOverlayProbe->depthTest,oitOverlayProbe->blend};};
    const auto oitStateDefault=oitProbeState(RoiBoundaryDisplay::Default);
    const auto oitStateTop=oitProbeState(RoiBoundaryDisplay::AllOnTop);
    std::cerr<<"contour-oit overlay-state default="<<int(oitStateDefault[0])<<","<<int(oitStateDefault[1])<<","<<int(oitStateDefault[2])
        <<" top="<<int(oitStateTop[0])<<","<<int(oitStateTop[1])<<","<<int(oitStateTop[2])<<'\n';
    Require(oitStateDefault==oitStateTop,"OIT shell contour leaked GL depth/blend state between Default and AllOnTop overlay draws");
    std::cout<<"oit-depth-peeling: ring="<<oitRing<<" back_ring="<<oitBackRing<<" back_core="<<oitBackCore
        <<" top_band="<<oitBandSum/oitBandPixels<<" top_core="<<oitCoreSum/oitCorePixels
        <<" plain_core="<<oitPlainCoreSum/oitCorePixels<<" last_used_peeling="<<oit->renderer->GetLastRenderingUsedDepthPeeling()<<" passed\n";
    // 帧末深度掩码/深度测试零泄漏（与既有 selected-layer 断言同口径）。先渲染
    // 一帧 Default 再取基线，保证两帧的 overlay 前状态一致。
    auto* glWindow=vtkOpenGLRenderWindow::SafeDownCast(main->window);Require(bool(glWindow),"shell contour fixture is not an OpenGL render window");
    setBoundary(RoiBoundaryDisplay::Default);(void)pixels();
    glWindow->MakeCurrent();GLboolean maskBefore=0;glGetBooleanv(GL_DEPTH_WRITEMASK,&maskBefore);const auto testBefore=glIsEnabled(GL_DEPTH_TEST);
    setBoundary(RoiBoundaryDisplay::AllOnTop);(void)pixels();
    GLboolean maskAfter=0;glGetBooleanv(GL_DEPTH_WRITEMASK,&maskAfter);
    std::cerr<<"contour-frame-state before="<<int(maskBefore)<<","<<int(testBefore)<<" after="<<int(maskAfter)<<","<<int(glIsEnabled(GL_DEPTH_TEST))<<'\n';
    Require(maskBefore==maskAfter && testBefore==glIsEnabled(GL_DEPTH_TEST),"shell contour leaked GL depth state out of the frame");
    Require(editor.DetachHost(),"shell contour detach failed");
    std::cout<<"smooth-brush-contour: default_ring="<<ringChanged<<" default_core="<<ringCore<<" top_band="<<bandSum/bandPixels
        <<" top_core="<<coreSum/corePixels<<" perspective_ring="<<perspectiveRing<<" off/hide=exact states=restored passed\n";
}
// 真三维透光双壳：Box \ Sphere 必须保留独立闭合内球腔，且相机/显隐/显式颜色
// 都作用在同一个静态等值面壳体上，不再退回 12 边方盒或二维贴图。
void TestTrueRoiShellInnerCavity()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(25,25,25);image->AllocateScalars(VTK_FLOAT,1);
    std::fill_n(static_cast<float*>(image->GetScalarPointer()),25*25*25,1.f);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};
    auto* camera=main->renderer->GetActiveCamera();camera->SetPosition(42,-36,38);camera->SetFocalPoint(12,12,12);camera->SetViewUp(0,0,1);camera->SetClippingRange(.1,200);
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"shell cavity attach failed");
    RoiPrimitive box;box.shape=RoiShape::Box;box.localToSource={4,0,0,12,0,4,0,12,0,0,4,12,0,0,0,1};
    RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={12,12,12};sphere.radius=3;
    RoiRequest request;request.metadata.name="box-minus-sphere";request.definition={source,{{RoiNodeKind::Primitive,box},{RoiNodeKind::Primitive,sphere},{RoiNodeKind::Difference,{},0,1}}};
    const auto made=data->SetRoi(request);Require(made.error==RoiError::None && made.roi,"shell cavity ROI creation failed");
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=made.roi->revision;Require(editor.SendRequest(show).error==RoiError::None,"shell cavity Show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"shell cavity display failed");
    auto* shellActor=VisibleRoiShellActor(main);Require(shellActor!=nullptr,"Box minus Sphere has no visible 3D shell actor");
    auto* shell=VisibleRoiShellSurface(main);Require(shell!=nullptr,"Box minus Sphere has no true 3D shell surface");
    {double bounds[6];shell->GetBounds(bounds);Require(bounds[0]>=7.4 && bounds[0]<=8.6 && bounds[1]>=15.4 && bounds[1]<=16.6 && bounds[1]-bounds[0]>7 && bounds[1]-bounds[0]<=9.01,"Box minus Sphere outer shell lost its 0.5-isosurface Box bounds");}
    vtkNew<vtkPolyDataConnectivityFilter> connectivity;connectivity->SetInputData(shell);connectivity->SetExtractionModeToAllRegions();connectivity->ColorRegionsOn();connectivity->Update();
    auto* regions=connectivity->GetOutput();auto* regionIds=regions->GetPointData()->GetArray("RegionId");if(!regionIds)regionIds=regions->GetPointData()->GetScalars();if(!regionIds && regions->GetPointData()->GetNumberOfArrays()>0)regionIds=regions->GetPointData()->GetArray(0);Require(regionIds!=nullptr,"shell connectivity regions absent");
    std::map<int,std::array<double,6>> regionBounds;std::map<int,std::size_t> regionCounts;
    for(vtkIdType i=0;i<regions->GetNumberOfPoints();++i){const int id=regionIds->GetComponent(i,0);double point[3];regions->GetPoint(i,point);auto& bounds=regionBounds[id];if(!regionCounts[id]++)bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};for(int a=0;a<3;++a){bounds[a*2]=std::min(bounds[a*2],point[a]);bounds[a*2+1]=std::max(bounds[a*2+1],point[a]);}}
    Require(regionBounds.size()>=2,"Box minus Sphere isosurface did not keep the inner cavity as a separate closed surface");
    bool inner=false;for(const auto& item:regionBounds){const auto& bounds=item.second;const bool inside=bounds[0]>=8.4 && bounds[1]<=15.6 && bounds[2]>=8.4 && bounds[3]<=15.6 && bounds[4]>=8.4 && bounds[5]<=15.6;const auto size=std::max({bounds[1]-bounds[0],bounds[3]-bounds[2],bounds[5]-bounds[4]});inner=inner || (inside && size>4 && size<7.5);}
    Require(inner,"inner sphere cavity surface is missing, open or not independent");
    const auto pixels=[&]{main->window->Render();main->window->WaitForCompletion();std::unique_ptr<unsigned char[]> rgba(main->window->GetRGBACharPixelData(0,0,127,127,0));Require(bool(rgba),"shell RGBA readback failed");return std::vector<unsigned char>(rgba.get(),rgba.get()+128*128*4);};
    const auto before=pixels();camera->Azimuth(25);main->dirty=true;Require(TickEditor(editor),"shell cavity camera tick failed");const auto after=pixels();
    Require(VisibleRoiShellSurface(main)==shell && editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"camera rotation hid/replaced the true 3D shell");
    unsigned changed=0;for(std::size_t i=0;i<before.size();i+=4)changed+=before[i]!=after[i] || before[i+1]!=after[i+1] || before[i+2]!=after[i+2];Require(changed>200,"camera rotation did not actually redraw the 3D shell");
    RoiEditingRequest presentation;presentation.action=RoiEditingAction::SetPresentation;presentation.roi=made.roi->revision;presentation.presentation=RoiPresentationSettings{};
    presentation.presentation->hasExplicitColour=true;presentation.presentation->colour={0.9,0.1,0.2};
    Require(editor.SendRequest(presentation).error==RoiError::None,"shell explicit colour presentation failed");
    Require(shellActor->GetProperty()->GetColor()[0]>.89 && shellActor->GetProperty()->GetColor()[1]<.11,"explicit ROI colour did not refresh the existing shell binding");
    presentation.presentation->boundary=RoiBoundaryDisplay::Off;
    Require(editor.SendRequest(presentation).error==RoiError::None && !shellActor->GetVisibility(),"Off boundary did not hide the shell");
    presentation.presentation->boundary=RoiBoundaryDisplay::Default;
    Require(editor.SendRequest(presentation).error==RoiError::None && shellActor->GetVisibility() && VisibleRoiShellSurface(main)==shell,"Default boundary did not restore the requested shell");
    presentation.presentation->hasExplicitColour=false;presentation.presentation->isColourByObject=true;
    Require(editor.SendRequest(presentation).error==RoiError::None,"shell colour-by-object presentation failed");
    Require(std::abs(shellActor->GetProperty()->GetColor()[0]-0.9)>.01 || std::abs(shellActor->GetProperty()->GetColor()[1]-0.1)>.01,"colour-by-object did not replace the explicit shell colour");
    show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"shell cavity Hide failed");Require(DetachEditor(editor),"shell cavity detach failed");
    std::cout<<"true-3d-shell: regions="<<regionBounds.size()<<" inner_cavity=1 camera_changed="<<changed<<" presentation_colour/visibility/colourByObject passed\n";
}

// 解析裁切 ROI（SourceDomain + 旋转盒 OBB + Intersection）的 3D 显示：
// 轻透玻璃壳 + 结构棱线，不再按显示块采样成密块体素面片；2D 切片保持锐利轮廓。
void TestAnalyticCropRoiDisplay()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(41,33,37);image->SetSpacing(.5,.5,.5);
    image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),41*33*37,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);
    // 游标使用源/模型坐标（fixture 的 modelToWorld 为单位阵）：(10,8,9)mm 是体积中心。
    main->source=source;slice->source=source;slice->cursor={10,8,9};
    auto* camera=main->renderer->GetActiveCamera();
    camera->SetPosition(60,-40,45);camera->SetFocalPoint(10,8,9);camera->SetViewUp(0,0,1);
    camera->SetClippingRange(.1,400);
    views->views={{"main",main},{"slice",slice}};
    RoiEditingHostFeature editor({{"main"},{{"main","slice"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"analytic crop display attach failed");
    // 30° 旋转盒：源物理坐标中心 (10,8,9)，半尺寸 4/3/3.5mm，完全位于数据域内。
    const double angle=30.0*3.14159265358979323846/180.0;
    const double cosine=std::cos(angle),sine=std::sin(angle);
    const double hx=4.0,hy=3.0,hz=3.5;
    const double center[3]={10,8,9};
    RoiPrimitive box;box.shape=RoiShape::Box;box.boundaryPolicy=RoiBoundaryPolicy::CropV1;
    box.localToSource={cosine*hx,-sine*hy,0,center[0],
        sine*hx,cosine*hy,0,center[1], 0,0,hz,center[2], 0,0,0,1};
    RoiRequest request;request.metadata.name="analytic-crop-roi";
    request.definition={source,{{RoiNodeKind::SourceDomain},{RoiNodeKind::Primitive,box},
        {RoiNodeKind::Intersection,{},0,1}}};
    const auto created=data->SetRoi(request);
    Require(created.error==RoiError::None&&created.roi,"analytic crop ROI creation failed");
    const auto started=std::chrono::steady_clock::now();
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=created.roi->revision;
    Require(editor.SendRequest(show).error==RoiError::None,"analytic crop Show failed");
    PumpEditor(editor,[&]{auto* edges=VisibleRoiDisplayEdgeActor(main);
        return editor.GetState().displayStatus!=RoiDisplayStatus::Updating&&edges!=nullptr;});
    const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"analytic crop display did not converge");
    auto* shell=VisibleRoiShellActor(main);
    Require(shell!=nullptr,"analytic crop ROI has no visible glass shell");
    const double opacity=shell->GetProperty()->GetOpacity();
    Require(opacity>=0.12&&opacity<=0.18,"analytic crop shell opacity left the 12%-18% specification");
    auto* surface=VisibleRoiShellSurface(main);
    Require(surface&&surface->GetNumberOfPolys()>0,"analytic crop shell surface absent");
    Require(surface->GetNumberOfPolys()<=128,"analytic crop shell is a dense block surface, not the analytic shell");
    auto* edges=VisibleRoiDisplayEdgeActor(main);
    Require(edges!=nullptr,"analytic crop structural edges absent");
    auto* edgeMesh=vtkPolyData::SafeDownCast(edges->GetMapper()->GetInputDataObject(0,0));
    Require(edgeMesh&&edgeMesh->GetNumberOfLines()>=12,"analytic crop lost the rotated OBB structure lines");
    Require(edgeMesh->GetNumberOfPolys()==0,"structural edge actor contains a polygon mesh");
    // 壳点都落在旋转 OBB 边界上；AABB 角点不属于壳，等价于查询的精确 OBB 语义。
    bool cornerOnShell=false;
    for(vtkIdType index=0;index<surface->GetNumberOfPoints();++index){
        double point[3];surface->GetPoint(index,point);
        const double dx=point[0]-center[0],dy=point[1]-center[1],dz=point[2]-center[2];
        const double lx=(cosine*dx+sine*dy)/hx,ly=(-sine*dx+cosine*dy)/hy,lz=dz/hz;
        const double magnitude=std::max({std::abs(lx),std::abs(ly),std::abs(lz)});
        Require(std::abs(magnitude-1.0)<1e-6,"analytic shell point is not on the rotated OBB boundary");
        if(std::abs(lx)>0.999&&std::abs(ly)>0.999)cornerOnShell=true;
    }
    Require(cornerOnShell,"analytic shell lost a rotated OBB corner");
    double bounds[6];surface->GetBounds(bounds);
    const double aabbX=std::abs(cosine)*hx+std::abs(sine)*hy;
    const double aabbY=std::abs(sine)*hx+std::abs(cosine)*hy;
    Require(std::abs(bounds[0]-(center[0]-aabbX))<1e-6&&std::abs(bounds[1]-(center[0]+aabbX))<1e-6
        &&std::abs(bounds[2]-(center[1]-aabbY))<1e-6&&std::abs(bounds[3]-(center[1]+aabbY))<1e-6
        &&std::abs(bounds[4]-(center[2]-hz))<1e-6&&std::abs(bounds[5]-(center[2]+hz))<1e-6,
        "rotated OBB shell bounds mismatch");
    // 不再发布任何体素块缓存（多块复合 mapper 的 1 体素边线）。
    for(const auto& view:{main,slice}){
        auto* props=view->renderer->GetViewProps();props->InitTraversal();
        while(auto* prop=props->GetNextProp()){
            auto* actor=vtkActor::SafeDownCast(prop);
            if(!actor||!actor->GetVisibility()||!actor->GetMapper())continue;
            Require(vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0))==nullptr,
                "analytic crop display still published a voxel block cache");
        }
    }
    // 2D 切片仍是真实解析轮廓线段，不是空或体素方框。
    bool sliceLines=false;
    {auto* props=slice->renderer->GetViewProps();props->InitTraversal();
     while(auto* prop=props->GetNextProp()){
         auto* actor=vtkActor::SafeDownCast(prop);
         if(!actor||!actor->GetVisibility()||!actor->GetMapper()||IsRoiXrayActor(actor))continue;
         auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
         if(mesh&&mesh->GetNumberOfLines()>0&&mesh->GetNumberOfPolys()==0)sliceLines=true;
     }}
    if(!sliceLines){
        // 诊断：切片产品是否已到达（不改变判定）。
        auto* props=slice->renderer->GetViewProps();props->InitTraversal();
        while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);
            if(!actor)continue;
            auto* mesh=actor->GetMapper()?vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)):nullptr;
            std::cerr<<"analytic slice state actor="<<actor->GetClassName()<<" vis="<<actor->GetVisibility()
                <<" lines="<<(mesh?mesh->GetNumberOfLines():-1)<<" polys="<<(mesh?mesh->GetNumberOfPolys():-1)<<'\n';}
    }
    Require(sliceLines,"analytic crop 2D slice lost its sharp outline");
    std::cout<<"analytic-crop-display: triangles="<<surface->GetNumberOfPolys()
        <<" structure_lines="<<edgeMesh->GetNumberOfLines()<<" opacity="<<opacity
        <<" display_ms="<<elapsed<<" slice_lines=1 blocks=0 passed\n";
    show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"analytic crop hide failed");
    Require(DetachEditor(editor),"analytic crop detach failed");
}

// Stage-15 收口：
// 1) 交错旋转 30°/45° 的“超域角”Box（盒角与域角互不含）∩ SourceDomain 不得丢
//    3D 壳与 2D 切片：8 顶点大四边形在 vtkClipPolyData 中角点同号会被整面剔空，
//    盒面必须先按域平面精确多边形裁剪。
// 2) Union(A,B) 重叠区的内部隔墙必须裁除（旧 max(ePos,eNeg) 会保留），外表面积
//    与切口棱线保留，壳体仍走半透明 DepthWrite 关路径。
// 3) 域盒面细分后，其他叶子穿过域面中部（域角全在外）时不再整面漏裁。
void TestAnalyticOverDomainBoxAndUnion()
{
    const auto sphereValue=[](const std::array<double,3>& point,const std::array<double,3>& center,double radius){
        return radius-std::hypot(point[0]-center[0],std::hypot(point[1]-center[1],point[2]-center[2]));};
    const auto surfaceArea=[](vtkPolyData* surface){
        double area=0;vtkIdType count=0;const vtkIdType* ids=nullptr;auto* polys=surface->GetPolys();polys->InitTraversal();
        while(polys->GetNextCell(count,ids)){
            if(count!=3)continue;double a[3],b[3],c[3];
            surface->GetPoint(ids[0],a);surface->GetPoint(ids[1],b);surface->GetPoint(ids[2],c);
            const std::array<double,3> ab{b[0]-a[0],b[1]-a[1],b[2]-a[2]},ac{c[0]-a[0],c[1]-a[1],c[2]-a[2]};
            const std::array<double,3> cross{ab[1]*ac[2]-ab[2]*ac[1],ab[2]*ac[0]-ab[0]*ac[2],ab[0]*ac[1]-ab[1]*ac[0]};
            area+=0.5*std::hypot(cross[0],std::hypot(cross[1],cross[2]));}
        return area;};
    const auto sliceLines=[&](const std::shared_ptr<View>& view){
        bool found=false;auto* props=view->renderer->GetViewProps();props->InitTraversal();
        while(auto* prop=props->GetNextProp()){
            auto* actor=vtkActor::SafeDownCast(prop);
            if(!actor||!actor->GetVisibility()||!actor->GetMapper()||IsRoiXrayActor(actor))continue;
            auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
            if(mesh&&mesh->GetNumberOfLines()>0&&mesh->GetNumberOfPolys()==0)found=true;}
        return found;};
    // A) 30°/45° 旋转盒：盒角（±0.615 跨度）与域角全部互不含，交集仍非空。
    for(const double degrees:{30.0,45.0}){
        auto data=std::make_shared<TestDataPort>();
        vtkNew<vtkImageData> image;image->SetDimensions(41,33,37);image->SetSpacing(.5,.5,.5);
        image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
        std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),41*33*37,1);
        const auto source=data->SetPrimaryImage(image)->data->self;
        auto views=std::make_shared<Views>();
        auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
        auto slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);
        main->source=source;slice->source=source;slice->cursor={10,8,9};
        auto* camera=main->renderer->GetActiveCamera();
        camera->SetPosition(60,-40,45);camera->SetFocalPoint(10,8,9);camera->SetViewUp(0,0,1);camera->SetClippingRange(.1,400);
        views->views={{"main",main},{"slice",slice}};
        RoiEditingHostFeature editor({{"main"},{{"main","slice"},{}}});
        HostFeatureContext context;context.data=data;context.views=views;
        Require(editor.AttachHost(context),"over-domain box attach failed");
        // 数据域源坐标 0..20 / 0..16 / 0..18；盒半尺寸 0.45×各跨度（30° 时世界角点 ±0.615 跨度）。
        const double angle=degrees*3.14159265358979323846/180.0;
        const double cosine=std::cos(angle),sine=std::sin(angle);
        const double hx=9.0,hy=7.2,hz=8.1;
        const double center[3]={10,8,9};
        RoiPrimitive box;box.shape=RoiShape::Box;box.boundaryPolicy=RoiBoundaryPolicy::CropV1;
        box.localToSource={cosine*hx,-sine*hy,0,center[0],
            sine*hx,cosine*hy,0,center[1],0,0,hz,center[2],0,0,0,1};
        RoiRequest request;request.metadata.name="over-domain-box";
        request.definition={source,{{RoiNodeKind::SourceDomain},{RoiNodeKind::Primitive,box},
            {RoiNodeKind::Intersection,{},0,1}}};
        const auto created=data->SetRoi(request);
        Require(created.error==RoiError::None&&created.roi,"over-domain box ROI creation failed");
        RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=created.roi->revision;
        Require(editor.SendRequest(show).error==RoiError::None,"over-domain box Show failed");
        PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
        Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,
            "over-domain rotated Box lost its shell/slice display");
        auto* surface=VisibleRoiShellSurface(main);
        Require(surface&&surface->GetNumberOfPolys()>0,"over-domain rotated Box shell is empty");
        // 壳点都在旋转 OBB 面上，并严格位于数据域内（域角与盒角互不含）。
        for(vtkIdType index=0;index<surface->GetNumberOfPoints();++index){
            double point[3];surface->GetPoint(index,point);
            const double dx=point[0]-center[0],dy=point[1]-center[1],dz=point[2]-center[2];
            const double lx=(cosine*dx+sine*dy)/hx,ly=(-sine*dx+cosine*dy)/hy,lz=dz/hz;
            Require(std::abs(std::max({std::abs(lx),std::abs(ly),std::abs(lz)})-1.0)<1e-6,
                "over-domain shell point left the rotated OBB boundary");
            Require(point[0]>=-1e-6&&point[0]<=20+1e-6&&point[1]>=-1e-6&&point[1]<=16+1e-6
                &&point[2]>=-1e-6&&point[2]<=18+1e-6,"over-domain shell escaped the source domain");}
        double bounds[6];surface->GetBounds(bounds);
        const double aabbX=std::abs(cosine)*hx+std::abs(sine)*hy;
        const double aabbY=std::abs(sine)*hx+std::abs(cosine)*hy;
        Require(std::abs(bounds[0]-std::max(0.0,center[0]-aabbX))<1e-6
            &&std::abs(bounds[1]-std::min(20.0,center[0]+aabbX))<1e-6
            &&std::abs(bounds[2]-std::max(0.0,center[1]-aabbY))<1e-6
            &&std::abs(bounds[3]-std::min(16.0,center[1]+aabbY))<1e-6
            &&std::abs(bounds[4]-(center[2]-hz))<1e-6
            &&std::abs(bounds[5]-(center[2]+hz))<1e-6,
            "over-domain rotated Box shell bounds mismatch");
        auto* edges=VisibleRoiDisplayEdgeActor(main);
        Require(edges!=nullptr,"over-domain rotated Box structure edges absent");
        auto* edgeMesh=vtkPolyData::SafeDownCast(edges->GetMapper()->GetInputDataObject(0,0));
        Require(edgeMesh&&edgeMesh->GetNumberOfLines()>=8,"over-domain rotated Box lost its OBB/cut edges");
        Require(sliceLines(slice),"over-domain rotated Box 2D slice vanished with the empty shell");
        // 隐藏/卸载会清空 actor 输入，先冻结本帧计数再打印证据。
        const auto shellPolys=surface->GetNumberOfPolys();
        const auto edgeLines=edgeMesh->GetNumberOfLines();
        show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"over-domain box hide failed");
        Require(DetachEditor(editor),"over-domain box detach failed");
        std::cout<<"over-domain-box: angle="<<degrees<<" polys="<<shellPolys
            <<" edge_lines="<<edgeLines<<" bounds=["<<bounds[0]<<","<<bounds[1]
            <<"]["<<bounds[2]<<","<<bounds[3]<<"] slice=1 passed\n";
    }
    // B) Union 两个相交球：重叠区内部隔墙必须裁除，仅保留并集外表面与切口棱线。
    {
        auto data=std::make_shared<TestDataPort>();
        vtkNew<vtkImageData> image;image->SetDimensions(41,41,41);
        image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
        std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),41*41*41,1);
        const auto source=data->SetPrimaryImage(image)->data->self;
        auto views=std::make_shared<Views>();
        auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
        auto* camera=main->renderer->GetActiveCamera();
        camera->SetPosition(70,-45,50);camera->SetFocalPoint(19,20,20);camera->SetViewUp(0,0,1);camera->SetClippingRange(.1,400);
        views->views={{"main",main}};
        RoiEditingHostFeature editor({{"main"},{{"main"},{}}});
        HostFeatureContext context;context.data=data;context.views=views;
        Require(editor.AttachHost(context),"analytic union attach failed");
        const std::array<double,3> centerA{15,20,20},centerB{23,20,20};
        const double radius=8.0;
        RoiPrimitive first;first.shape=RoiShape::Sphere;first.origin=centerA;first.radius=radius;
        RoiPrimitive second;second.shape=RoiShape::Sphere;second.origin=centerB;second.radius=radius;
        RoiRequest request;request.metadata.name="analytic-union";
        request.definition={source,{{RoiNodeKind::Primitive,first},{RoiNodeKind::Primitive,second},
            {RoiNodeKind::Union,{},0,1}}};
        const auto created=data->SetRoi(request);
        Require(created.error==RoiError::None&&created.roi,"analytic union ROI creation failed");
        RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=created.roi->revision;
        Require(editor.SendRequest(show).error==RoiError::None,"analytic union Show failed");
        PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
        Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"analytic union display failed");
        auto* shell=VisibleRoiShellActor(main);
        auto* surface=VisibleRoiShellSurface(main);
        Require(shell&&surface&&surface->GetNumberOfPolys()>0,"analytic union shell absent");
        // 壳体走半透明 DepthWrite 关路径：不透明遍返回 0，透明度在浅壳区间。
        Require(std::string(shell->GetClassName())=="RoiShellActor"
            &&shell->GetProperty()->GetOpacity()>=0.12&&shell->GetProperty()->GetOpacity()<=0.18,
            "analytic union shell left the translucent depth-mask-off path");
        Require(shell->RenderOpaqueGeometry(nullptr)==0,"analytic union shell entered the opaque depth-writing pass");
        // 并集外表面积：两球面积减两个球冠；旧公式保留内部隔墙会接近两整球面积。
        const double unionArea=384.0*3.14159265358979323846;
        const double area=surfaceArea(surface);
        Require(area>0.94*unionArea&&area<1.02*unionArea,"analytic union kept interior walls or lost outer surface");
        // 每个三角形按其所在球检查另一球：重叠区内部隔墙会让另一球值明显为正。
        double deepest=0;vtkIdType count=0;const vtkIdType* ids=nullptr;auto* polys=surface->GetPolys();polys->InitTraversal();
        while(polys->GetNextCell(count,ids)){
            if(count!=3)continue;double a[3],b[3],c[3];
            surface->GetPoint(ids[0],a);surface->GetPoint(ids[1],b);surface->GetPoint(ids[2],c);
            const std::array<double,3> centroid{(a[0]+b[0]+c[0])/3,(a[1]+b[1]+c[1])/3,(a[2]+b[2]+c[2])/3};
            const double valueA=sphereValue(centroid,centerA,radius),valueB=sphereValue(centroid,centerB,radius);
            deepest=std::max(deepest,std::abs(valueA)<std::abs(valueB)?valueB:valueA);}
        Require(deepest<1.0,"analytic union retained surface deep inside the other sphere");
        auto* edges=VisibleRoiDisplayEdgeActor(main);
        Require(edges!=nullptr,"analytic union cut rim edges absent");
        auto* edgeMesh=vtkPolyData::SafeDownCast(edges->GetMapper()->GetInputDataObject(0,0));
        Require(edgeMesh&&edgeMesh->GetNumberOfLines()>0,"analytic union lost its cut rim lines");
        const auto unionPolys=surface->GetNumberOfPolys();
        const auto unionEdgeLines=edgeMesh->GetNumberOfLines();
        show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"analytic union hide failed");
        Require(DetachEditor(editor),"analytic union detach failed");
        std::cout<<"analytic-union: polys="<<unionPolys<<" area="<<area<<" expected="<<unionArea
            <<" deepest_other="<<deepest<<" edge_lines="<<unionEdgeLines<<" depth_mask_off=1 passed\n";
    }
    // C) 域盒细分：球穿过 x=0 域面中部（域角全在球外），域面必须出现真实孔洞。
    {
        auto data=std::make_shared<TestDataPort>();
        vtkNew<vtkImageData> image;image->SetDimensions(41,33,37);image->SetSpacing(.5,.5,.5);
        image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
        std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),41*33*37,1);
        const auto source=data->SetPrimaryImage(image)->data->self;
        auto views=std::make_shared<Views>();
        auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
        auto* camera=main->renderer->GetActiveCamera();
        camera->SetPosition(60,-40,45);camera->SetFocalPoint(10,8,9);camera->SetViewUp(0,0,1);camera->SetClippingRange(.1,400);
        views->views={{"main",main}};
        RoiEditingHostFeature editor({{"main"},{{"main"},{}}});
        HostFeatureContext context;context.data=data;context.views=views;
        Require(editor.AttachHost(context),"domain surface hole attach failed");
        RoiPrimitive enclosing;enclosing.shape=RoiShape::Box;
        enclosing.localToSource={200,0,0,10,0,200,0,8,0,0,200,9,0,0,0,1};
        const std::array<double,3> sphereCenter{1,8,9};
        RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin=sphereCenter;sphere.radius=6;
        RoiRequest request;request.metadata.name="domain-surface-hole";
        request.definition={source,{{RoiNodeKind::SourceDomain},{RoiNodeKind::Primitive,enclosing},
            {RoiNodeKind::Primitive,sphere},{RoiNodeKind::Intersection,{},0,1},{RoiNodeKind::Difference,{},3,2}}};
        const auto created=data->SetRoi(request);
        Require(created.error==RoiError::None&&created.roi,"domain surface hole ROI creation failed");
        RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=created.roi->revision;
        Require(editor.SendRequest(show).error==RoiError::None,"domain surface hole Show failed");
        PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
        Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"domain surface hole display failed");
        auto* surface=VisibleRoiShellSurface(main);
        Require(surface&&surface->GetNumberOfPolys()>0,"domain surface hole shell absent");
        // 只统计域边界上的三角形（三个顶点都在域面上）；球面三角形不在其中。
        double domainArea=0;vtkIdType count=0;const vtkIdType* ids=nullptr;auto* polys=surface->GetPolys();polys->InitTraversal();
        while(polys->GetNextCell(count,ids)){
            if(count!=3)continue;bool onDomain=true;double points[3][3];
            for(int corner=0;corner<3;++corner){surface->GetPoint(ids[corner],points[corner]);
                const double* point=points[corner];
                onDomain=onDomain&&(std::abs(point[0])<1e-6||std::abs(point[0]-20)<1e-6
                    ||std::abs(point[1])<1e-6||std::abs(point[1]-16)<1e-6
                    ||std::abs(point[2])<1e-6||std::abs(point[2]-18)<1e-6);}
            if(!onDomain)continue;
            const std::array<double,3> ab{points[1][0]-points[0][0],points[1][1]-points[0][1],points[1][2]-points[0][2]};
            const std::array<double,3> ac{points[2][0]-points[0][0],points[2][1]-points[0][1],points[2][2]-points[0][2]};
            const std::array<double,3> cross{ab[1]*ac[2]-ab[2]*ac[1],ab[2]*ac[0]-ab[0]*ac[2],ab[0]*ac[1]-ab[1]*ac[0]};
            domainArea+=0.5*std::hypot(cross[0],std::hypot(cross[1],cross[2]));}
        // 完整域面面积 2*(20*16+20*18+16*18)=1936；球在 x=0 面挖出的孔约 π*35≈110。
        Require(domainArea<1900&&domainArea>1750,"subdivided domain surface did not open the sphere hole");
        show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"domain surface hole hide failed");
        Require(DetachEditor(editor),"domain surface hole detach failed");
        std::cout<<"domain-surface-hole: domain_area="<<domainArea<<" full=1936 hole_removed=1 passed\n";
    }
}

// 解析壳体纯极性定向回归：开放旋转盒穿出全部 6 个数据域面、Difference 差集空腔
// 外表面/内壁、多盒旋转串联 KeepInside；三处都不允许出现翻转的单元或点法向。
RoiSparse::Domain MakeOutwardTestDomain()
{
    RoiSparse::Domain domain;
    domain.indexToSource = {0.5, 0, 0, 0, 0, 0.5, 0, 0, 0, 0, 0.5, 0, 0, 0, 0, 1};
    domain.sourceToIndex = RoiSparse::Inverse(domain.indexToSource);
    domain.extent = {0, 40, 0, 32, 0, 36};
    domain.valid = true;
    return domain;
}

// 本地轴按 half 缩放后经 Rz*Ry*Rx 欧拉旋转并平移到 center。
RoiPrimitive MakeOutwardTestBox(const std::array<double,3>& center,
    const std::array<double,3>& half, const double degreesX, const double degreesY,
    const double degreesZ)
{
    const double radian = 3.14159265358979323846 / 180.0;
    const double cx = std::cos(degreesX * radian), sx = std::sin(degreesX * radian);
    const double cy = std::cos(degreesY * radian), sy = std::sin(degreesY * radian);
    const double cz = std::cos(degreesZ * radian), sz = std::sin(degreesZ * radian);
    const std::array<std::array<double,3>,3> rotation{{
        {{cz * cy, -sz * cx + cz * sy * sx, sz * sx + cz * sy * cx}},
        {{sz * cy, cz * cx + sz * sy * sx, -cz * sx + sz * sy * cx}},
        {{-sy, cy * sx, cy * cx}}}};
    RoiPrimitive box;
    box.shape = RoiShape::Box;
    box.boundaryPolicy = RoiBoundaryPolicy::CropV1;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            box.localToSource[row * 4 + column] = rotation[row][column] * half[column];
        }
        box.localToSource[row * 4 + 3] = center[row];
    }
    box.localToSource[15] = 1;
    return box;
}

using OutwardResolver = std::function<bool(const RoiSparse::Point&, std::array<double,3>&)>;

struct OutwardNormalCounts final {
    std::size_t cells = 0;
    std::size_t unclassified = 0;
    std::size_t badCell = 0;
    std::size_t badPoint = 0;
};

// 逐三角核对单元绕向 (p1-p0)x(p2-p0) 与 PointData 点法向都指向解析外向。
OutwardNormalCounts CheckOutwardNormals(vtkPolyData* surface, const OutwardResolver& resolve)
{
    OutwardNormalCounts counts;
    Require(surface && surface->GetNumberOfPolys() > 0, "analytic outward shell absent");
    auto* normals = surface->GetPointData()->GetNormals();
    Require(normals != nullptr, "analytic outward shell point normals absent");
    auto* polys = surface->GetPolys();
    polys->InitTraversal();
    vtkIdType count = 0;
    const vtkIdType* ids = nullptr;
    while (polys->GetNextCell(count, ids)) {
        if (count < 3) continue;
        RoiSparse::Point centroid{};
        for (vtkIdType corner = 0; corner < count; ++corner) {
            RoiSparse::Point point{};
            surface->GetPoint(ids[corner], point.data());
            for (int axis = 0; axis < 3; ++axis) centroid[axis] += point[axis];
        }
        for (double& value : centroid) value /= static_cast<double>(count);
        std::array<double,3> outward{};
        if (!resolve(centroid, outward)) {
            ++counts.unclassified;
            continue;
        }
        ++counts.cells;
        RoiSparse::Point first{}, second{}, third{};
        surface->GetPoint(ids[0], first.data());
        surface->GetPoint(ids[1], second.data());
        surface->GetPoint(ids[2], third.data());
        const auto cross = RoiSparse::Cross(RoiSparse::Sub(second, first),
            RoiSparse::Sub(third, first));
        const auto cellNormal = RoiSparse::Unit(cross);
        if (RoiSparse::Dot(cellNormal, outward) <= 1e-9) ++counts.badCell;
        for (vtkIdType corner = 0; corner < count; ++corner) {
            double normal[3]{};
            normals->GetTuple(ids[corner], normal);
            const RoiSparse::Point pointNormal{normal[0], normal[1], normal[2]};
            if (RoiSparse::Dot(RoiSparse::Unit(pointNormal), outward) <= 1e-9) ++counts.badPoint;
        }
    }
    return counts;
}

// 显示壳体焊接容差 1e-4mm：覆盖盒面裁剪的 1e-6 微小正量偏移，统计真实开放边。
std::size_t CountOpenEdges(vtkPolyData* surface)
{
    vtkNew<vtkCleanPolyData> clean;
    clean->SetInputData(surface);
    clean->SetToleranceIsAbsolute(true);
    clean->SetAbsoluteTolerance(1e-4);
    clean->PointMergingOn();
    clean->Update();
    vtkNew<vtkFeatureEdges> feature;
    feature->SetInputData(clean->GetOutput());
    feature->BoundaryEdgesOn();
    feature->NonManifoldEdgesOff();
    feature->ManifoldEdgesOff();
    feature->FeatureEdgesOff();
    feature->ColoringOff();
    feature->Update();
    return static_cast<std::size_t>(feature->GetOutput()->GetNumberOfLines());
}

void TestAnalyticOpenShellAndDifferenceOutwardNormals()
{
    const auto domain = MakeOutwardTestDomain();
    const std::array<double,3> center{10, 8, 9};
    // 用例 1：35°/25°/20° 多轴旋转盒（半尺寸 12.5/10.5/8.8）同时穿出 6 个域面，
    // 域内保留被域面裁开的开放斜盒壳片，6 个域面盖面都应外指且整体无开放边。
    {
        RoiDefinition definition;
        definition.nodes = {
            {RoiNodeKind::SourceDomain},
            {RoiNodeKind::Primitive,
                MakeOutwardTestBox(center, {12.5, 10.5, 8.8}, 35, 25, 20)},
            {RoiNodeKind::Intersection, {}, 0, 1}};
        const auto mesh = RoiAnalyticDisplay::Build(definition, domain, {});
        Require(mesh.surface && mesh.surface->GetNumberOfPolys() > 0,
            "open rotated box analytic shell is empty");
        const auto inverse = RoiSparse::Inverse(definition.nodes[1].primitive.localToSource);
        std::array<std::size_t,6> capCells{};
        const auto resolve = [&](const RoiSparse::Point& centroid,
            std::array<double,3>& outward) {
            const auto local = RoiSparse::Map(inverse, centroid);
            int axis = 0;
            for (int k = 1; k < 3; ++k) {
                if (std::abs(local[k]) > std::abs(local[axis])) axis = k;
            }
            if (std::abs(std::abs(local[axis]) - 1.0) < 1e-7) {
                RoiSparse::Point normal{};
                normal[axis] = local[axis] >= 0 ? 1.0 : -1.0;
                outward = RoiSparse::Normal(inverse, normal);
                return true;
            }
            const auto index = RoiSparse::Map(domain.sourceToIndex, centroid);
            for (int k = 0; k < 3; ++k) {
                for (int side = 0; side < 2; ++side) {
                    if (std::abs(index[k] - domain.extent[k * 2 + side]) < 1e-6) {
                        ++capCells[k * 2 + side];
                        RoiSparse::Point normal{};
                        normal[k] = side == 0 ? -1.0 : 1.0;
                        outward = RoiSparse::Normal(domain.sourceToIndex, normal);
                        return true;
                    }
                }
            }
            return false;
        };
        const auto counts = CheckOutwardNormals(mesh.surface, resolve);
        const auto openEdges = CountOpenEdges(mesh.surface);
        std::cout << "analytic-open-shell: polys=" << mesh.surface->GetNumberOfPolys()
            << " cells=" << counts.cells << " unclassified=" << counts.unclassified
            << " bad_cell=" << counts.badCell << " bad_point=" << counts.badPoint
            << " open_edges=" << openEdges << " cap_faces=";
        for (const auto count : capCells) std::cout << count << ',';
        std::cout << " passed\n";
        Require(counts.unclassified == 0 && counts.badCell == 0 && counts.badPoint == 0,
            "open rotated box shell has flipped cell or point normals");
        for (const auto count : capCells) {
            Require(count > 0, "open rotated box did not cross all six domain faces");
        }
        Require(openEdges == 0, "open rotated box shell is not watertight with domain caps");
    }
    // 用例 2：SourceDomain ∩ 外包盒 \ 内腔（盒腔与球腔），外表面外指，空腔内壁
    // 的单元与点法向严格指向被挖空腔内部（离开实体 ROI 外指）。
    for (const int cavityShape : {0, 1}) {
        RoiPrimitive enclosing = MakeOutwardTestBox(center, {12.0, 10.0, 11.0}, 0, 0, 0);
        RoiPrimitive cavity;
        if (cavityShape == 0) {
            cavity = MakeOutwardTestBox(center, {3.0, 2.5, 2.8}, 0, 0, 0);
        } else {
            cavity.shape = RoiShape::Sphere;
            cavity.origin = center;
            cavity.radius = 3.2;
        }
        RoiDefinition definition;
        definition.nodes = {
            {RoiNodeKind::SourceDomain},
            {RoiNodeKind::Primitive, enclosing},
            {RoiNodeKind::Primitive, cavity},
            {RoiNodeKind::Intersection, {}, 0, 1},
            {RoiNodeKind::Difference, {}, 3, 2}};
        const auto mesh = RoiAnalyticDisplay::Build(definition, domain, {});
        Require(mesh.surface && mesh.surface->GetNumberOfPolys() > 0,
            "difference cavity analytic shell is empty");
        const auto inverseCavity = RoiSparse::Inverse(cavity.localToSource);
        std::size_t capCells = 0;
        std::size_t cavityCells = 0;
        const auto resolve = [&](const RoiSparse::Point& centroid,
            std::array<double,3>& outward) {
            const auto index = RoiSparse::Map(domain.sourceToIndex, centroid);
            for (int k = 0; k < 3; ++k) {
                for (int side = 0; side < 2; ++side) {
                    if (std::abs(index[k] - domain.extent[k * 2 + side]) < 1e-6) {
                        ++capCells;
                        RoiSparse::Point normal{};
                        normal[k] = side == 0 ? -1.0 : 1.0;
                        outward = RoiSparse::Normal(domain.sourceToIndex, normal);
                        return true;
                    }
                }
            }
            ++cavityCells;
            if (cavityShape == 0) {
                const auto local = RoiSparse::Map(inverseCavity, centroid);
                int axis = 0;
                for (int k = 1; k < 3; ++k) {
                    if (std::abs(local[k]) > std::abs(local[axis])) axis = k;
                }
                RoiSparse::Point normal{};
                normal[axis] = local[axis] >= 0 ? -1.0 : 1.0;
                outward = RoiSparse::Normal(inverseCavity, normal);
                return true;
            }
            const auto radial = RoiSparse::Sub(centroid, cavity.origin);
            const double length = std::sqrt(RoiSparse::Dot(radial, radial));
            if (length <= 0) return false;
            outward = RoiSparse::Scale(radial, -1.0 / length);
            return true;
        };
        const auto counts = CheckOutwardNormals(mesh.surface, resolve);
        std::cout << "analytic-difference-cavity: shape=" << (cavityShape == 0 ? "box" : "sphere")
            << " polys=" << mesh.surface->GetNumberOfPolys() << " cells=" << counts.cells
            << " cap_cells=" << capCells << " cavity_cells=" << cavityCells
            << " bad_cell=" << counts.badCell << " bad_point=" << counts.badPoint
            << " passed\n";
        Require(counts.unclassified == 0 && counts.badCell == 0 && counts.badPoint == 0,
            "difference cavity shell has flipped cell or point normals");
        Require(capCells > 0 && cavityCells > 0,
            "difference cavity shell lost its outer surface or inner wall");
    }
    // 用例 3：三个不同旋转角的斜切盒串联 Intersection（KeepInside），模拟真瓶多盒
    // 斜切跨域面；旋转盒面与域盖面交界处不得出现翻转三角。
    {
        const auto first = MakeOutwardTestBox(center, {10.0, 6.0, 7.0}, 35, 25, 20);
        const auto second = MakeOutwardTestBox(center, {11.0, 8.0, 7.0}, -30, 15, -40);
        const auto third = MakeOutwardTestBox(center, {9.0, 7.0, 8.0}, 15, -35, 60);
        const std::array<RoiPrimitive,3> boxes{first, second, third};
        RoiDefinition definition;
        definition.nodes = {
            {RoiNodeKind::SourceDomain},
            {RoiNodeKind::Primitive, first},
            {RoiNodeKind::Primitive, second},
            {RoiNodeKind::Primitive, third},
            {RoiNodeKind::Intersection, {}, 0, 1},
            {RoiNodeKind::Intersection, {}, 4, 2},
            {RoiNodeKind::Intersection, {}, 5, 3}};
        const auto mesh = RoiAnalyticDisplay::Build(definition, domain, {});
        Require(mesh.surface && mesh.surface->GetNumberOfPolys() > 0,
            "multi-box intersection analytic shell is empty");
        std::array<RoiSparse::Matrix,3> inverses{};
        for (std::size_t index = 0; index < boxes.size(); ++index) {
            inverses[index] = RoiSparse::Inverse(boxes[index].localToSource);
        }
        std::size_t capCells = 0;
        const auto resolve = [&](const RoiSparse::Point& centroid,
            std::array<double,3>& outward) {
            for (std::size_t index = 0; index < boxes.size(); ++index) {
                const auto local = RoiSparse::Map(inverses[index], centroid);
                int axis = 0;
                for (int k = 1; k < 3; ++k) {
                    if (std::abs(local[k]) > std::abs(local[axis])) axis = k;
                }
                if (std::abs(std::abs(local[axis]) - 1.0) < 1e-7) {
                    RoiSparse::Point normal{};
                    normal[axis] = local[axis] >= 0 ? 1.0 : -1.0;
                    outward = RoiSparse::Normal(inverses[index], normal);
                    return true;
                }
            }
            const auto index = RoiSparse::Map(domain.sourceToIndex, centroid);
            for (int k = 0; k < 3; ++k) {
                for (int side = 0; side < 2; ++side) {
                    if (std::abs(index[k] - domain.extent[k * 2 + side]) < 1e-6) {
                        ++capCells;
                        RoiSparse::Point normal{};
                        normal[k] = side == 0 ? -1.0 : 1.0;
                        outward = RoiSparse::Normal(domain.sourceToIndex, normal);
                        return true;
                    }
                }
            }
            return false;
        };
        const auto counts = CheckOutwardNormals(mesh.surface, resolve);
        std::cout << "analytic-multi-box: polys=" << mesh.surface->GetNumberOfPolys()
            << " cells=" << counts.cells << " cap_cells=" << capCells
            << " unclassified=" << counts.unclassified << " bad_cell=" << counts.badCell
            << " bad_point=" << counts.badPoint << " passed\n";
        Require(counts.unclassified == 0 && counts.badCell == 0 && counts.badPoint == 0,
            "multi-box intersection shell has flipped cell or point normals near domain caps");
        Require(capCells > 0, "multi-box intersection shell lost its domain caps");
    }
}

class SectionStateProbe final:public vtkProp {
public:
    static SectionStateProbe* New();vtkTypeMacro(SectionStateProbe,vtkProp);
    std::array<GLboolean,2> depth{};bool seen=false;
    int RenderOverlay(vtkViewport*)override{glGetBooleanv(GL_DEPTH_WRITEMASK,&depth[0]);depth[1]=glIsEnabled(GL_DEPTH_TEST);seen=true;return 0;}
};
vtkStandardNewMacro(SectionStateProbe);
class SectionFailureMapper final:public vtkOpenGLPolyDataMapper {
public:
    static SectionFailureMapper* New();vtkTypeMacro(SectionFailureMapper,vtkOpenGLPolyDataMapper);
    void RenderPiece(vtkRenderer*,vtkActor*)override{throw std::runtime_error("injected section draw failure");}
};
vtkStandardNewMacro(SectionFailureMapper);
void TestSelectedSurfaceLayerSections(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(13,13,13);image->AllocateScalars(VTK_FLOAT,1);std::fill_n(static_cast<float*>(image->GetScalarPointer()),13*13*13,1.f);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
    std::vector<double> points;for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){points.push_back(x?8.5:3.5);points.push_back(y?8.5:3.5);points.push_back(z?8.5:3.5);}
    const std::vector<std::uint64_t> triangles{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5};
    const DataRevisionRef mesh{data->CreateDataEntityId(),1};DataTransaction transaction;transaction.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)});Require(data->SetDataCommit(transaction).status==DataCommitStatus::Succeeded,"Layer closed mesh publication failed");
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D),other=std::make_shared<View>("other",HostRenderViewRole::Composite3D);
    std::array<std::shared_ptr<View>,3> slices{std::make_shared<View>("x",HostRenderViewRole::LeftRightSlice),std::make_shared<View>("y",HostRenderViewRole::FrontBackSlice),std::make_shared<View>("z",HostRenderViewRole::TopDownSlice)};
    views->views={{"main",main},{"other",other}};for(const auto& view:slices)views->views[view->view.id]=view;
    for(const auto& pair:views->views){auto& view=*pair.second;view.source=source;view.cursor={6,6,6};view.renderer->GetActiveCamera()->SetPosition(22,-19,24);view.renderer->GetActiveCamera()->SetFocalPoint(6,6,6);view.renderer->GetActiveCamera()->SetClippingRange(.1,100);}
    other->renderer->GetActiveCamera()->SetPosition(-18,25,20);
    RoiEditingHostFeature editor({{"main"},{{"main","other","x","y","z"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"Layer selected attach failed");
    RoiRequest draft;draft.metadata.name="selected-layer";draft.definition={source,{{RoiNodeKind::SourceDomain}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"Layer initial Begin failed");
    RoiEditingRequest operation;operation.action=RoiEditingAction::BeginOperation;operation.operation=RoiOperationRequest{};RoiMeshParams params;params.mesh=mesh;params.mode=RoiMeshMode::Layer;params.inward=params.outward=1;params.hasOrientation=true;operation.operation->params=params;operation.operation->output=RoiOutputMode::CreateNew;
    Require(editor.SendOperationAsync(*operation.operation,true).status==RoiEditingAdmissionStatus::Accepted,"Layer operation was not admitted");
    PumpEditor(editor,[&]{const auto state=editor.GetState();return !state.isComputing && state.displayStatus!=RoiDisplayStatus::Updating;});
    Require(editor.GetState().operation.error==RoiError::None && editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"Layer operation/display failed");
    const auto preview=editor.GetState().preview;Require(preview && !preview->GetContains({6,6,6}) && preview->GetContains({4,6,6}) && !preview->GetContains({2,6,6}),"Layer independent inner/outside membership failed");
    const auto sections=[](const std::shared_ptr<View>& view){std::vector<vtkActor*> result;auto* actors=view->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(std::string(actor->GetClassName())=="RoiSectionActor" && actor->GetVisibility())result.push_back(actor);return result;};
    const auto sliceMesh=[](const std::shared_ptr<View>& view){vtkPolyData* result=nullptr;auto* actors=view->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper()){auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(mesh && mesh->GetNumberOfLines())result=mesh;}return result;};
    std::array<vtkSmartPointer<vtkPolyData>,3> retained;std::array<vtkMTimeType,3> times{};
    for(int axis=0;axis<3;++axis){auto* line=sliceMesh(slices[axis]);if(!line){auto* actors=slices[axis]->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor()){auto* poly=actor->GetMapper()?vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)):nullptr;std::cerr<<"selected-diagnostic axis="<<axis<<" actor="<<actor->GetClassName()<<" visible="<<actor->GetVisibility()<<" points="<<(poly?poly->GetNumberOfPoints():-1)<<" lines="<<(poly?poly->GetNumberOfLines():-1)<<'\n';}}Require(line && line->GetNumberOfLines()>0 && line->GetNumberOfPolys()==0,"Layer true 2D section missing");retained[axis]=line;times[axis]=line->GetMTime();double perimeter=0;std::set<std::array<int,4>> actualEdges,expectedEdges;
        const int u=(axis+1)%3,v=(axis+2)%3;const auto edgeKey=[](int a,int b,int c,int d){if(std::tie(a,b)>std::tie(c,d)){std::swap(a,c);std::swap(b,d);}return std::array<int,4>{a,b,c,d};};
        for(const auto bounds:{std::pair<int,int>{5,19},std::pair<int,int>{9,15}})for(int k=bounds.first;k<bounds.second;k+=2){expectedEdges.insert(edgeKey(k,bounds.first,k+2,bounds.first));expectedEdges.insert(edgeKey(k,bounds.second,k+2,bounds.second));expectedEdges.insert(edgeKey(bounds.first,k,bounds.first,k+2));expectedEdges.insert(edgeKey(bounds.second,k,bounds.second,k+2));}auto* cells=line->GetLines();cells->InitTraversal();vtkIdType size;const vtkIdType* ids;
        while(cells->GetNextCell(size,ids)){Require(size==2,"Layer section is not a segment");double a[3],b[3];line->GetPoint(ids[0],a);line->GetPoint(ids[1],b);Require(std::abs(a[axis]-6)<1e-10 && std::abs(b[axis]-6)<1e-10,"Layer section left the actual source plane");perimeter+=std::sqrt(vtkMath::Distance2BetweenPoints(a,b));for(int k:{u,v})Require(std::abs(a[k]*2-std::round(a[k]*2))<1e-10 && std::abs(b[k]*2-std::round(b[k]*2))<1e-10,"Layer section missed independent half-voxel boundary");const auto key=edgeKey(int(std::lround(a[u]*2)),int(std::lround(a[v]*2)),int(std::lround(b[u]*2)),int(std::lround(b[v]*2)));Require(actualEdges.insert(key).second,"Layer section duplicated a true segment");}
        Require(actualEdges==expectedEdges,"Layer section lost, added or cross-connected independent inner/outer edges");
        Require(std::abs(perimeter-40)<1e-10,"Layer inner plus outer independent perimeter mismatch");
    }
    for(const auto& view:{main,other}){const auto actual=sections(view);Require(actual.size()==3,"selected Layer must have exactly three true auxiliary sections in each 3D view");for(auto* actor:actual){Require(actor->GetProperty()->GetOpacity()==1,"Layer auxiliary introduced transparent fill");auto* line=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));Require(std::find(retained.begin(),retained.end(),line)!=retained.end(),"3D auxiliary does not share the actual 2D true section");}}
    // Actual framebuffer evidence, not actor counts: annotation on/off under
    // the same camera must change pixels only near projected true segments,
    // and must leave the main depth buffer and installed projection untouched.
    vtkNew<SectionStateProbe> stateBefore,stateAfter;const auto placeStateProbes=[&]{stateBefore->seen=stateAfter->seen=false;const auto actors=sections(main);main->renderer->AddViewProp(stateBefore);for(auto* actor:actors){main->renderer->RemoveViewProp(actor);main->renderer->AddViewProp(actor);}main->renderer->AddViewProp(stateAfter);};const auto checkStateProbes=[&]{Require(stateBefore->seen && stateAfter->seen && stateBefore->depth==stateAfter->depth,"section draw leaked depth state into the following prop");main->renderer->RemoveViewProp(stateBefore);main->renderer->RemoveViewProp(stateAfter);};
    placeStateProbes();main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();checkStateProbes();
    const int width=main->window->GetSize()[0],height=main->window->GetSize()[1];const auto pixels=std::size_t(width)*height;
    const auto rgba=[&]{return std::unique_ptr<unsigned char[]>(main->window->GetRGBACharPixelData(0,0,width-1,height-1,0));};
    const auto depth=[&]{return std::unique_ptr<float[]>(main->window->GetZbufferData(0,0,width-1,height-1));};
    auto on=rgba();auto onDepth=depth();const auto helpers=sections(main);std::vector<std::vector<std::array<double,4>>> projected;
    for(auto* actor:helpers){auto* line=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));std::vector<std::array<double,4>> segments;auto* cells=line->GetLines();cells->InitTraversal();vtkIdType n;const vtkIdType* ids;while(cells->GetNextCell(n,ids)){std::array<double,4> segment;for(int k=0;k<2;++k){double p[3];line->GetPoint(ids[k],p);double h[4]{p[0],p[1],p[2],1},world[4];actor->GetMatrix()->MultiplyPoint(h,world);main->renderer->SetWorldPoint(world);main->renderer->WorldToDisplay();segment[k*2]=main->renderer->GetDisplayPoint()[0];segment[k*2+1]=main->renderer->GetDisplayPoint()[1];}segments.push_back(segment);}projected.push_back(std::move(segments));actor->SetVisibility(false);}
    main->window->Render();main->window->WaitForCompletion();auto off=rgba();auto offDepth=depth();Require(on && off && onDepth && offDepth,"selected framebuffer capture failed");Require(std::equal(onDepth.get(),onDepth.get()+pixels,offDepth.get()),"selected overlay wrote the main depth buffer");
    std::vector<unsigned> witnesses(helpers.size());unsigned changed=0;
    const auto near=[](double x,double y,const std::array<double,4>& edge){const double dx=edge[2]-edge[0],dy=edge[3]-edge[1],length=dx*dx+dy*dy,t=length?std::clamp(((x-edge[0])*dx+(y-edge[1])*dy)/length,0.,1.):0;return std::hypot(x-edge[0]-t*dx,y-edge[1]-t*dy)<=2.5;};
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){const auto offset=(std::size_t(y)*width+x)*4;bool different=false;for(int c=0;c<4;++c)different=different || on[offset+c]!=off[offset+c];if(!different)continue;++changed;bool supported=false;for(std::size_t a=0;a<projected.size();++a)if(std::any_of(projected[a].begin(),projected[a].end(),[&](const auto& edge){return near(x+.5,y+.5,edge);})){supported=true;++witnesses[a];}Require(supported,"selected annotation changed pixels away from projected true lines");}
    Require(changed>0 && std::all_of(witnesses.begin(),witnesses.end(),[](unsigned n){return n>0;}),"actual selected annotation did not draw each true source plane");for(auto* actor:helpers)actor->SetVisibility(true);main->window->Render();main->window->WaitForCompletion();auto restored=rgba();Require(std::equal(on.get(),on.get()+pixels*4,restored.get()),"selected helper toggle changed unrelated main projection or colour");
    const auto beforeCommit=data->GetDataGraph().commitId;for(int i=0;i<3;++i)(void)TickEditor(editor);Require(data->GetDataGraph().commitId==beforeCommit,"selected display changed data truth");for(int axis=0;axis<3;++axis)Require(retained[axis]->GetMTime()==times[axis],"static selected display mutated a published section");
    // A plane change immediately hides only the expired section; unchanged
    // planes retain their exact arrays until the new true slice arrives.
    slices[0]->cursor={7,6,6};FeatureOverlayState cursorState;cursorState.cursor=slices[0]->cursor;cursorState.modelToWorld=slices[0]->matrix;for(const auto& overlay:slices[0]->overlays)overlay->SetOverlayState(cursorState);
    Require(editor.OnHostTick(),"selected cursor tick failed");Require(sections(main).size()==2,"old source plane remained visible as current");PumpTestViews();
    PumpEditor(editor,[&]{auto* current=sliceMesh(slices[0]);return current && current!=retained[0] && sections(main).size()==3;});
    // Nonuniform reflected/sheared destination transform is applied once; the
    // shared source-coordinate input and its published MTime remain unchanged.
    main->matrix={-2,.3,0,7,0,1.5,.2,-3,0,0,.5,2,0,0,0,1};FeatureOverlayState transformed;transformed.modelToWorld=main->matrix;transformed.cursor={6,6,6};for(const auto& overlay:main->overlays)overlay->SetOverlayState(transformed);(void)TickEditor(editor);
    for(auto* actor:sections(main)){auto* line=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));double sourcePoint[3];line->GetPoint(0,sourcePoint);double input[4]{sourcePoint[0],sourcePoint[1],sourcePoint[2],1},actual[4];actor->GetMatrix()->MultiplyPoint(input,actual);for(int r=0;r<3;++r){double expected=main->matrix[r*4+3];for(int a=0;a<3;++a)expected+=main->matrix[r*4+a]*sourcePoint[a];Require(std::abs(actual[r]-expected)<1e-10,"selected section display was transformed twice or with the slice-view matrix");}}
    Require(retained[1]->GetMTime()==times[1] && retained[2]->GetMTime()==times[2] && preview->GetContains({4,6,6}),"display transform modified true Layer data");
    const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.error==RoiError::None && saved.roi,"selected Layer Commit failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(sections(main).empty() && sections(other).empty(),"formal unselected Layer retained auxiliary sections");
    draft.action=RoiAction::SetGeometry;draft.expectedRoi=saved.roi->revision;draft.definition=preview->GetDefinition();Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"public Layer Edit reopen failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(sections(main).size()==3,"public Layer Edit did not restore current true sections");
    RoiEditingRequest hide;hide.action=RoiEditingAction::ShowRoi;hide.roi=saved.roi->revision;hide.isVisible=false;Require(editor.SendRequest(hide).error==RoiError::None,"Layer formal Hide during Edit failed");
    struct CancelAtEnd {RoiEditingHostFeature* editor;TestDataPort* data;DataEntityId scope;bool called=false,ok=false,held=false;} cancel{&editor,data.get(),scope};
    vtkNew<vtkCallbackCommand> callback;callback->SetClientData(&cancel);callback->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{auto& c=*static_cast<CancelAtEnd*>(client);try{c.ok=c.editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None;c.held=GetReaderHeld(*c.data,c.scope,"roi-display-reader");c.called=true;}catch(...){}});const auto tag=main->window->AddObserver(vtkCommand::EndEvent,callback,1);main->window->Render();main->window->RemoveObserver(tag);
    Require(cancel.called && cancel.ok && cancel.held,"selected actual frame Cancel prematurely released its display reader");Require(sections(main).empty() && sections(other).empty(),"Layer Cancel left selected helper visible");PumpEditor(editor,[&]{return !GetReaderHeld(*data,scope,"roi-display-reader");});Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"Layer failure Edit reopen failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    // A real mapper exception must restore scoped GL depth state and remain
    // Failed after the already-queued main bitmap callback completes.
    auto selected=sections(main);Require(!selected.empty(),"selected failure fixture lacks an actual helper");auto* actor=selected.front();vtkSmartPointer<vtkMapper> originalMapper=actor->GetMapper();vtkNew<SectionFailureMapper> failing;failing->SetInputData(vtkPolyData::SafeDownCast(originalMapper->GetInputDataObject(0,0)));actor->SetMapper(failing);
    auto* glWindow=vtkOpenGLRenderWindow::SafeDownCast(main->window);glWindow->MakeCurrent();GLboolean maskBefore=0,maskAfter=0;glGetBooleanv(GL_DEPTH_WRITEMASK,&maskBefore);const auto testBefore=glIsEnabled(GL_DEPTH_TEST);placeStateProbes();main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();checkStateProbes();glGetBooleanv(GL_DEPTH_WRITEMASK,&maskAfter);Require(maskBefore==maskAfter && testBefore==glIsEnabled(GL_DEPTH_TEST),"selected draw exception leaked GL depth state");Require(editor.GetState().displayStatus==RoiDisplayStatus::Failed && editor.GetState().displayError!=RoiError::None,"main bitmap completion cleared an auxiliary draw failure");actor->SetMapper(originalMapper);
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"Layer failed draw Cancel failed");Require(DetachEditor(editor),"Layer selected Detach failed");
    std::cout<<"selected-surface-layer sections=3 views=2 independent_perimeters=40/40/40 current_plane_replaced=1 immutable=1 commit_edit_cancel=1 draw_difference_pixels="<<changed<<" depth_exact=1 following_prop_state_normal_exception=1 auxiliary_failure_persists=1\n";
}
void TestFormalProjectionRetirement(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;main->renderer->GetActiveCamera()->SetPosition(9,-8,10);main->renderer->GetActiveCamera()->SetFocalPoint(2,2,2);main->renderer->GetActiveCamera()->SetClippingRange(.1,100);views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"formal reader retirement attach failed");RoiRequest draft;draft.metadata.name="formal-reader";draft.definition={source,{{RoiNodeKind::SourceDomain}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"formal reader Begin failed");const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.error==RoiError::None && saved.roi,"formal reader Commit failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && GetReaderHeld(*data,scope,"roi-display-reader"),"formal projection cache/read lease not prepared");
    RoiEditingRequest visibility;visibility.action=RoiEditingAction::SetVisible;visibility.roi=saved.roi->revision;visibility.isVisible=false;
    struct Hide{RoiEditingHostFeature* editor;RoiEditingRequest* request;TestDataPort* data;DataEntityId scope;bool done=false,held=false,ok=false;} hide{&editor,&visibility,data.get(),scope};
    vtkNew<vtkCallbackCommand> callback;callback->SetClientData(&hide);callback->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{auto& h=*static_cast<Hide*>(client);try{h.ok=h.editor->SendRequest(*h.request).error==RoiError::None;h.held=GetReaderHeld(*h.data,h.scope,"roi-display-reader");h.done=true;}catch(...) {}});const auto tag=main->window->AddObserver(vtkCommand::EndEvent,callback,1);main->window->Render();main->window->RemoveObserver(tag);Require(hide.done && hide.ok && hide.held,"formal Hide released the submitted frame reader before frame completion");
    PumpEditor(editor,[&]{return !GetReaderHeld(*data,scope,"roi-display-reader");});Require(main->overlays.empty(),"formal Hide retained its overlay");
    visibility.isVisible=true;Require(editor.SendRequest(visibility).error==RoiError::None,"formal Show after cache retirement failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && GetReaderHeld(*data,scope,"roi-display-reader"),"formal Show failed to rebuild its current cache/read lease");
    const auto next=data->SetPrimaryImage(image)->data->self;main->source=next;PumpEditor(editor,[&]{return main->overlays.empty() && !GetReaderHeld(*data,scope,"roi-display-reader");});
    // Retire the source and its Host ROI/catalog closure as an unload does;
    // a live DerivedRevision must not be mistaken for a leaked Reader.
    const auto graph=data->GetDataGraph();std::vector<DataRevisionRef> pending{source};std::set<DataRevisionRef> retiring{source};std::map<DataEntityId,DataInternal::DataLifetimeState> scopes;
    for(std::size_t i=0;i<pending.size();++i){const auto revision=graph.view->GetData(pending[i]);if(revision && GetDataEntityIdValid(revision->lifetimeScope)){const auto state=FeatureInternal::GetLifetimeState(*data, revision->lifetimeScope);if(state.status==DataLifetimeStatus::Published){scopes.emplace(state.scopeId,state);for(const auto& owned:state.ownedRevisions)if(retiring.insert(owned).second)pending.push_back(owned);}}for(const auto& derived:graph.view->GetDerivedData(pending[i]))if(retiring.insert(derived).second)pending.push_back(derived);}
    DataTransaction retirement;for(const auto& entry:scopes)retirement.retireScopes.push_back({entry.first,DataLifetimeStatus::Published,entry.second.ownedRevisions,true});for(const auto& binding:graph.view->GetDataBindings())if(binding.target && retiring.count(*binding.target))retirement.bindings.push_back({binding.name,binding.revision,true,binding.target,{}});
    const auto retired=data->SetDataCommit(std::move(retirement));if(retired.status!=DataCommitStatus::Succeeded){std::cerr<<"formal retire failure="<<int(retired.failureReason)<<" blockers="<<retired.blockers.size()<<"\n";for(const auto& blocker:retired.blockers)std::cerr<<"blocker="<<blocker.owner<<"\n";}Require(retired.status==DataCommitStatus::Succeeded,"old source/ROI closure retirement rejected after display cache release");for(const auto& entry:scopes)Require(data->ReleaseData(entry.first).outcome==DataReleaseOutcome::Released,"source exit left resources blocking old source closure release");Require(DetachEditor(editor),"formal reader retirement Detach failed");std::cout<<"projection-formal: Commit/Hide in-flight pin/Show rebuild/source exit/old source retirement passed\n";
}
void TestSparseClippingAndObservers()
{
    RoiSparse::Domain domain;domain.valid=true;domain.extent={0,2,0,2,0,2};
    RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={1,1,1};sphere.radius=10;
    const auto enclosing=RoiSparse::ClipEdges(sphere,domain);double total=0;
    for(const auto& edge:enclosing){int fixed=0;for(int k=0;k<3;++k)if(std::abs(edge.a[k]-edge.b[k])<1e-8){Require(std::abs(edge.a[k])<1e-8 || std::abs(edge.a[k]-2)<1e-8,"enclosing sphere cap is not on source boundary");++fixed;}Require(fixed==2,"enclosing sphere retained a cap diagonal");total+=std::sqrt(RoiSparse::Dot(RoiSparse::Sub(edge.a,edge.b),RoiSparse::Sub(edge.a,edge.b)));}
    if(enclosing.size()!=12 || std::abs(total-24)>=1e-8)std::cerr<<"source cap diagnostic edges="<<enclosing.size()<<" length="<<total<<'\n';
    Require(enclosing.size()==12 && std::abs(total-24)<1e-8,"enclosing analytic shape did not generate twelve source-domain edges");
    sphere.origin={-20,1,1};sphere.radius=1;Require(RoiSparse::ClipEdges(sphere,domain).empty(),"out-of-range analytic surface produced source caps");
    sphere.origin={0,1,1};sphere.radius=1;const auto partial=RoiSparse::ClipEdges(sphere,domain);Require(!partial.empty(),"partly clipped sphere has no closure");bool cap=false;
    for(const auto& edge:partial){for(const auto& p:{edge.a,edge.b})for(int k=0;k<3;++k)Require(p[k]>=-1e-8 && p[k]<=2+1e-8,"clipped sphere escaped source domain");cap|=edge.crease && std::abs(edge.a[0])<1e-8 && std::abs(edge.b[0])<1e-8;}Require(cap,"source-plane sphere rim was lost");
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(7,7,7);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),343,1);const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};
    class ErrorHost final:public FeatureHostControl{public:unsigned notifications=0;HostInputBinding binding;bool AttachInput(HostInputBinding input)override{binding=std::move(input);return true;}bool DetachInput(std::string_view)override{binding={};return true;}bool SetActiveViews(const std::vector<std::string>&)override{return true;}bool SetViewStatus(const std::vector<std::string>&,const std::string&)override{return true;}bool SendSceneDelta(FeatureSceneDelta)override{return true;}bool SendOwnerComplete(std::function<void()> complete)override{complete();return true;}bool SendWorkAvailable()override{++notifications;return true;}};
    auto host=std::make_shared<ErrorHost>();RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;context.host=host;Require(editor.AttachHost(context),"sparse observer attach failed");
    RoiRequest draft;draft.metadata.name="observer";sphere.origin={3,3,3};sphere.radius=1;draft.definition={source,{{RoiNodeKind::Primitive,sphere}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"sparse observer begin failed");
    const auto overlay=main->overlays.front();vtkNew<vtkRenderer> replacement;replacement->GetActiveCamera()->SetPosition(10,4,6);
    overlay->AttachRenderer(replacement);Require(!main->renderer->HasObserver(vtkCommand::StartEvent) && replacement->HasObserver(vtkCommand::StartEvent),"renderer replacement leaked its camera observer");
    const auto stats=[&](){auto* actors=replacement->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(actor->GetMapper()){auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));auto* values=mesh?mesh->GetFieldData()->GetArray("RoiSparseStats"):nullptr;if(values)return values->GetComponent(0,3);}return 0.;};
    replacement->InvokeEvent(vtkCommand::StartEvent);const auto first=stats();Require(first>0,"sparse update did not expose bounded selection statistics");
    replacement->InvokeEvent(vtkCommand::StartEvent);Require(stats()==first,"static frame rebuilt sparse geometry");replacement->GetActiveCamera()->Azimuth(45);replacement->InvokeEvent(vtkCommand::StartEvent);Require(stats()==first+1,"camera update did not rebuild its own contour exactly once");
    const auto position=std::array<double,3>{replacement->GetActiveCamera()->GetPosition()[0],replacement->GetActiveCamera()->GetPosition()[1],replacement->GetActiveCamera()->GetPosition()[2]};
    const auto notifications=host->notifications;replacement->GetActiveCamera()->SetPosition(std::numeric_limits<double>::quiet_NaN(),4,6);replacement->InvokeEvent(vtkCommand::StartEvent);Require(host->notifications==notifications+1,"observer failure did not notify owner before state polling");Require(TickEditor(editor),"owner did not consume sparse error work");
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Failed && editor.GetState().displayError==RoiError::InvalidGeometry,"observer failure escaped VTK or pretended an old contour was current");
    Require(host->notifications==notifications+1,"GetState caused a hidden notification/state mutation");replacement->GetActiveCamera()->SetPosition(position.data());replacement->InvokeEvent(vtkCommand::StartEvent);Require(host->notifications==notifications+2 && TickEditor(editor),"sparse recovery did not notify/advance owner");Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && editor.GetState().displayError==RoiError::None,"valid camera did not recover sparse display status");
    overlay->AttachRenderer(replacement);replacement->InvokeEvent(vtkCommand::StartEvent);const auto repeated=stats();replacement->GetActiveCamera()->Azimuth(15);replacement->InvokeEvent(vtkCommand::StartEvent);Require(stats()==repeated+1,"repeated attach duplicated observer work");
    overlay->DetachRenderer(replacement);Require(!replacement->HasObserver(vtkCommand::StartEvent) && replacement->GetActors()->GetNumberOfItems()==0,"sparse detach retained observer or props");Require(DetachEditor(editor),"sparse editor detach failed");
}
void TestSparseValidityAndIndependentViews()
{
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image,validity;image->SetDimensions(7,7,7);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);validity->DeepCopy(image);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),343,1);std::fill_n(static_cast<unsigned char*>(validity->GetScalarPointer()),343,1);*static_cast<unsigned char*>(validity->GetScalarPointer(3,3,3))=0;
    const auto source=data->SetPrimaryImage(image,validity)->data->self;const auto commit=data->GetDataGraph().commitId;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D),other=std::make_shared<View>("other",HostRenderViewRole::Composite3D);main->source=other->source=source;main->renderer->GetActiveCamera()->SetPosition(14,10,12);other->renderer->GetActiveCamera()->SetPosition(-12,8,10);views->views={{"main",main},{"other",other}};
    RoiEditingHostFeature editor({{"main"},{{"main","other"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"validity multi-view attach failed");RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={3,3,3};sphere.radius=20;RoiRequest draft;draft.metadata.name="source-validity";draft.definition={source,{{RoiNodeKind::Primitive,sphere}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"source validity draft failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"validity boundary failed to display");RoiMaskRequest maskRequest;maskRequest.region.size={7,7,7};const auto before=editor.GetState().preview->GetMaskChunk(maskRequest);Require(before.error==RoiError::None && std::count(before.values.begin(),before.values.end(),1)==342 && !editor.GetState().preview->GetContains({3,3,3}),"source validity was omitted from true query/mask");
    const auto cache=[&](const std::shared_ptr<View>& view){vtkMultiBlockDataSet* blocks=nullptr;auto* actors=view->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper()))blocks=vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));return blocks;};
    auto* blocks=cache(main);Require(blocks && blocks->GetNumberOfBlocks()==1,"validity query did not publish sparse boundary cache");auto retained=vtkSmartPointer<vtkPolyData>(vtkPolyData::SafeDownCast(blocks->GetBlock(0)));Require(retained->GetNumberOfLines()==24 && retained->GetNumberOfPolys()==0,"validity cavity or source-domain boundary was lost");const auto time=retained->GetMTime();
    FeatureOverlayState transform;transform.modelToWorld={-2,.3,0,7,0,1.5,.2,-3,0,0,.5,2,0,0,0,1};main->overlays.front()->SetOverlayState(transform);main->renderer->InvokeEvent(vtkCommand::StartEvent);other->renderer->InvokeEvent(vtkCommand::StartEvent);const auto after=editor.GetState().preview->GetMaskChunk(maskRequest);Require(before.values==after.values && data->GetDataGraph().commitId==commit && retained->GetMTime()==time,"view transform mutated geometry/mask or an immutable boundary block");
    const auto stats=[&](const std::shared_ptr<View>& view){auto* actors=view->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(actor->GetMapper()){auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));auto* array=poly?poly->GetFieldData()->GetArray("RoiSparseStats"):nullptr;if(array)return array->GetComponent(0,3);}return 0.;};
    const auto oldOther=stats(other);main->renderer->GetActiveCamera()->Azimuth(25);main->renderer->InvokeEvent(vtkCommand::StartEvent);Require(stats(other)==oldOther,"one view rebuilt another view's camera contour");
    Require(DetachEditor(editor) && main->overlays.empty() && other->overlays.empty(),"multi-view source validity resources leaked");Require(retained->GetMTime()==time,"retired boundary data changed after Detach");
    const auto diagonalSource=data->SetPrimaryImage(image)->data->self;main->source=other->source=diagonalSource;Require(editor.AttachHost(context),"nonmanifold fixture attach failed");RoiPrimitive discrete;discrete.shape=RoiShape::VoxelSet;discrete.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{1,1,1},1},{{2,2,1},1}});draft.definition={diagonalSource,{{RoiNodeKind::Primitive,discrete}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"nonmanifold voxel begin failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    auto* diagonal=cache(main);Require(diagonal && diagonal->GetNumberOfBlocks()==1,"nonmanifold sparse cache absent");auto* topology=vtkPolyData::SafeDownCast(diagonal->GetBlock(0));auto* normals=topology->GetCellData()->GetArray("RoiSparseNormals");unsigned fourFaces=0;for(vtkIdType i=0;i<normals->GetNumberOfTuples();++i)fourFaces+=normals->GetComponent(i,0)==4;
    Require(topology->GetNumberOfLines()==23 && fourFaces==1 && editor.GetState().preview->GetContains({1,1,1}) && editor.GetState().preview->GetContains({2,2,1}) && !editor.GetState().preview->GetContains({1,2,1}),"voxel-to-boundary pipeline lost shared-edge nonmanifold adjacency or changed membership");Require(DetachEditor(editor),"nonmanifold fixture detach failed");
}
void TestSparseMeshSourceAndHalfSpace()
{
    auto data=std::make_shared<TestDataPort>();const DataRevisionRef mesh{data->CreateDataEntityId(),1};DataTransaction transaction;
    transaction.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(std::vector<double>{.25,.5,.75,2.25,.5,.75,.25,2.5,.75,.25,.5,2.75},std::vector<std::uint64_t>{0,2,1,0,1,3,0,3,2,1,2,3})});Require(data->SetDataCommit(transaction).status==DataCommitStatus::Succeeded,"surface source fixture failed");
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=mesh;views->views={{"main",main}};RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"mesh-source attach failed");
    for(auto shape:{RoiShape::Box,RoiShape::Sphere,RoiShape::Cylinder,RoiShape::Ellipsoid}){RoiPrimitive p;p.shape=shape;if(shape==RoiShape::Box || shape==RoiShape::Ellipsoid)p.localToSource={.6,0,0,1.25,0,.6,0,1.5,0,0,.6,1.75,0,0,0,1};else{p.origin={1.25,1.5,1.75};p.radius=.6;p.height=shape==RoiShape::Cylinder?1:0;}RoiRequest draft;draft.metadata.name="mesh-source";draft.definition={mesh,{{RoiNodeKind::Primitive,p}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None && editor.GetState().preview->GetContains({1.25,1.5,1.75}),"legal mesh-source primitive begin failed");
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.error==RoiError::None && saved.roi && editor.GetState().displayStatus==RoiDisplayStatus::Displayed && editor.GetState().displayFailures.empty(),"legal mesh-source primitive commit/show failed");RoiEditingRequest shown;shown.action=RoiEditingAction::SetVisible;shown.roi=saved.roi->revision;shown.isVisible=false;Require(editor.SendRequest(shown).error==RoiError::None,"mesh-source hide failed");shown.isVisible=true;Require(editor.SendRequest(shown).error==RoiError::None && editor.GetState().displayFailures.empty(),"legal mesh-source show retry failed");shown.isVisible=false;Require(editor.SendRequest(shown).error==RoiError::None,"mesh-source retirement failed");}
    Require(DetachEditor(editor),"mesh-source detach failed");
    vtkNew<vtkImageData> image;image->SetDimensions(3,3,3);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),27,1);const auto source=data->SetPrimaryImage(image)->data->self;main->source=source;Require(editor.AttachHost(context),"half-space attach failed");
    for(double x:{3.,1.,-1.}){RoiPrimitive p;p.shape=RoiShape::HalfSpace;p.origin={x,0,0};p.normal={1,0,0};RoiRequest draft;draft.metadata.name="half-space";draft.definition={source,{{RoiNodeKind::Primitive,p}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"half-space draft failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});const auto expected=x==3?RoiDisplayStatus::Empty:RoiDisplayStatus::Displayed;if(editor.GetState().displayStatus!=expected)std::cerr<<"half-space diagnostic x="<<x<<" status="<<int(editor.GetState().displayStatus)<<" error="<<int(editor.GetState().displayError)<<'\n';Require(editor.GetState().displayStatus==expected,"half-space empty/partial/full display status is incorrect");
        std::size_t lines=0;auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper()){auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(!poly || poly->GetNumberOfLines()==0)continue;lines+=poly->GetNumberOfLines();for(vtkIdType i=0;i<poly->GetNumberOfPoints();++i){double point[3];poly->GetPoint(i,point);Require(point[0]>=std::max(0.,x)-1e-9 && point[0]<=2+1e-9,"half-space drew excluded source-domain edges");}}
        Require(lines==(x==3?0:x==1?15:12),"half-space selected boundary/normal differs from independent edge count");const auto saved=editor.SendRequest({RoiEditingAction::Commit});PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(saved.roi && editor.GetState().displayStatus==expected,"formal half-space empty/partial/full status changed");RoiEditingRequest hidden;hidden.action=RoiEditingAction::SetVisible;hidden.roi=saved.roi->revision;hidden.isVisible=false;Require(editor.SendRequest(hidden).error==RoiError::None,"half-space hide failed");}
    for(auto policy:{RoiBoundaryPolicy::Closed,RoiBoundaryPolicy::CropV1}){RoiPrimitive p;p.shape=RoiShape::HalfSpace;p.origin={2,0,0};p.normal={1,0,0};p.boundaryPolicy=policy;RoiRequest draft;draft.metadata.name="half-space-contact";draft.definition={source,{{RoiNodeKind::Primitive,p}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"boundary-policy Begin failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});const bool closed=policy==RoiBoundaryPolicy::Closed;Require(editor.GetState().preview->GetContains({2,1,1})==closed && editor.GetState().displayStatus==(closed?RoiDisplayStatus::Displayed:RoiDisplayStatus::Empty),"HalfSpace contact display differs from Query closed/strict policy");
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(saved.roi && editor.GetState().displayStatus==(closed?RoiDisplayStatus::Displayed:RoiDisplayStatus::Empty),"formal strict contact status differs from actual Query");RoiEditingRequest hidden;hidden.action=RoiEditingAction::SetVisible;hidden.roi=saved.roi->revision;hidden.isVisible=false;Require(editor.SendRequest(hidden).error==RoiError::None,"boundary-policy retirement failed");}
    Require(DetachEditor(editor),"half-space detach failed");
}
void TestSparseDegenerateMeshAndCrossingContours()
{
    for(unsigned dimensions=0;dimensions<3;++dimensions){
        auto data=std::make_shared<TestDataPort>();std::vector<double> points(6);for(unsigned axis=0;axis<dimensions;++axis){points[axis]=-2;points[3+axis]=2;}
        auto payload=std::make_shared<const SurfaceMeshPayload>(std::move(points),std::vector<std::uint64_t>{});Require(payload->GetValid(),"planar/line/point source is legal under unchanged payload contract");const DataRevisionRef source{data->CreateDataEntityId(),1};DataTransaction transaction;transaction.outputs.push_back({source.entityId,0,DataTypes::surfaceMesh,{},payload});Require(data->SetDataCommit(transaction).status==DataCommitStatus::Succeeded,"degenerate source publication failed");
        auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"degenerate mesh attach failed");
        for(auto shape:{RoiShape::Box,RoiShape::Sphere,RoiShape::Cylinder,RoiShape::Ellipsoid})for(bool outside:{false,true}){RoiPrimitive primitive;primitive.shape=shape;if(shape==RoiShape::Sphere || shape==RoiShape::Cylinder){primitive.radius=1.2;if(shape==RoiShape::Cylinder)primitive.height=2.4;if(outside)primitive.origin={5,5,5};}else primitive.localToSource={1.2,0,0,outside?5.:0.,0,1.2,0,outside?5.:0.,0,0,1.2,outside?5.:0.,0,0,0,1};RoiRequest draft;draft.metadata.name="degenerate-domain";draft.definition={source,{{RoiNodeKind::Primitive,primitive}}};const auto begun=editor.SendRequest({RoiEditingAction::Begin,draft});if(begun.error!=RoiError::None)std::cerr<<"degenerate dimensions="<<dimensions<<" shape="<<int(shape)<<" outside="<<outside<<" error="<<int(begun.error)<<" preview="<<int(data->GetRoiPreview(data->GetDataGraph(),draft.definition).error)<<"\n";Require(begun.error==RoiError::None,"degenerate mesh Begin failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});const auto expected=outside?RoiDisplayStatus::Empty:RoiDisplayStatus::Displayed;
            Require(editor.GetState().preview->GetContains({0,0,0})==!outside,"degenerate source membership changed");Require(editor.GetState().displayStatus==expected,"degenerate source display status differs from true selection");const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.roi && saved.error==RoiError::None,"degenerate source commit failed");std::size_t cells=0;auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper()){auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(!poly)continue;cells+=poly->GetNumberOfCells();for(vtkIdType i=0;i<poly->GetNumberOfPoints();++i){double point[3];poly->GetPoint(i,point);for(unsigned axis=dimensions;axis<3;++axis)if(std::abs(point[axis])>=1e-7){std::cerr<<"degenerate escaped dimensions="<<dimensions<<" shape="<<int(shape)<<" axis="<<axis<<" value="<<point[axis]<<" cells="<<poly->GetNumberOfCells()<<"\n";Require(false,"degenerate mesh display escaped its actual source domain");}}}
            Require(outside?cells==0:cells>0,"nonempty degenerate source has no real display boundary");if(!outside && dimensions==1){Require(cells==1,"line-domain intersection must have one unique segment");auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper())if(auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)))if(poly->GetNumberOfPoints()){double bounds[6];poly->GetBounds(bounds);Require(std::abs(bounds[0]+1.2)<.003 && std::abs(bounds[1]-1.2)<.003,"line-domain endpoints differ from independent analytic +/-1.2 reference beyond original surface discretization error");}}
            if(!outside && dimensions==2 && shape==RoiShape::Box){if(cells!=4)std::cerr<<"planar box count="<<cells<<"\n";Require(cells==4,"planar Box source must have four unique boundary segments");}RoiEditingRequest visible;visible.action=RoiEditingAction::SetVisible;visible.roi=saved.roi->revision;visible.isVisible=false;Require(editor.SendRequest(visible).error==RoiError::None,"degenerate source hide failed");visible.isVisible=true;Require(editor.SendRequest(visible).error==RoiError::None && editor.GetState().displayFailures.empty(),"degenerate source show failed");visible.isVisible=false;Require(editor.SendRequest(visible).error==RoiError::None,"degenerate source retire failed");}
        Require(DetachEditor(editor),"degenerate mesh detach failed");
    }
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetExtent(-4,4,-4,4,-4,4);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),729,1);const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};main->renderer->GetActiveCamera()->SetPosition(8,-10,8);main->renderer->GetActiveCamera()->SetFocalPoint(1,1,0);main->renderer->GetActiveCamera()->SetParallelProjection(true);main->renderer->GetActiveCamera()->SetParallelScale(4);main->renderer->GetActiveCamera()->SetClippingRange(.1,100);RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"crossing contour attach failed");RoiPrimitive p;p.shape=RoiShape::Contour;p.depth={-1,1};p.contours={{{0,0},{2,0},{2,2},{0,2}},{{1,-1},{3,-1},{3,1},{1,1}}};RoiRequest draft;draft.metadata.name="crossing-contour";draft.definition={source,{{RoiNodeKind::Primitive,p}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"crossing contour Begin failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"crossing contour worker did not publish correct geometry");
    auto query=editor.GetState().preview->GetQuery();Require(query.query && query.query->GetContains({.5,.1,0}) && !query.query->GetContains({1.5,.1,0}) && query.query->GetContains({1.5,-.1,0}),"crossing contour XOR membership changed");bool left=false,right=false;auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(actor->GetMapper()){auto* composite=vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(!composite)continue;for(unsigned block=0;block<composite->GetNumberOfBlocks();++block){auto* poly=vtkPolyData::SafeDownCast(composite->GetBlock(block));auto* normals=poly->GetCellData()->GetArray("RoiSparseNormals");auto* lines=poly->GetLines();lines->InitTraversal();vtkIdType n=0,cell=0;const vtkIdType* ids=nullptr;while(lines->GetNextCell(n,ids)){double a[3],b[3];poly->GetPoint(ids[0],a);poly->GetPoint(ids[1],b);if(a[1]==0 && b[1]==0 && a[2]==-1 && b[2]==-1 && a[0]!=b[0])for(int k=0;k<normals->GetComponent(cell,0);++k){const auto y=normals->GetComponent(cell,2+k*3);if(std::abs(y)>.9){if((a[0]+b[0])*.5<1){left=true;Require(y<0,"worker x<1 outward sign incorrect");}else{right=true;Require(y>0,"worker x>1 outward sign incorrect");}}}++cell;}}}Require(left && right,"worker cache did not preserve both parity pieces");
    for(bool coincident:{true,false}){p.contours={{{0,0},{2,0},{2,2},{0,2}},coincident?std::vector<std::array<double,2>>{{0,0},{2,0},{2,2},{0,2}}:std::vector<std::array<double,2>>{{1,0},{3,0},{3,2},{1,2}}};RoiEditingRequest change;change.action=RoiEditingAction::SetDraft;change.primitive=p;Require(editor.SendRequest(change).error==RoiError::None,"coincident/collinear public SetDraft failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});const auto read=editor.GetState().preview;Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && read->GetContains({1.5,0,0}) && !read->GetContains({1.5,.5,0}) && read->GetContains({.5,.5,0})==!coincident,"coincident/collinear public Query boundary-inclusive parity changed");
        if(coincident){std::size_t count=0;auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(actor->GetMapper() && !IsRoiXrayActor(actor))if(auto* blocks=vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)))for(unsigned i=0;i<blocks->GetNumberOfBlocks();++i)count+=vtkPolyData::SafeDownCast(blocks->GetBlock(i))->GetNumberOfLines();Require(count==12,"public coincident immutable boundary cache has duplicate physical edges");
            bool shown=false;auto* props=main->renderer->GetViewProps();props->InitTraversal();while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);if(!actor || !actor->GetVisibility() || !actor->GetMapper())continue;auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(!mesh)continue;if(IsRoiShellActor(actor) && mesh->GetNumberOfPolys())shown=true;if(IsRoiBoundaryActor(actor) && mesh->GetNumberOfLines())shown=true;}
            Require(shown,"coincident boundary sheets have no current 3D shell/crease display");}}
    Require(DetachEditor(editor),"crossing contour detach failed");
}

void TestEditor()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image; image->SetDimensions(5,5,5); image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);
    main->source=slice->source=source; views->views={{"main",main},{"slice",slice}};
    RoiEditingHostFeature editor({{"main"},{{"main","slice"},{}}});
    Require(editor.SendRequest({RoiEditingAction::Commit}).error==RoiError::Unavailable,"detached request accepted");
    HostFeatureContext context; context.data=data; context.views=views;
    Require(editor.AttachHost(context) && !editor.AttachHost(context),"attach gate failed");
    RoiRequest draft; draft.metadata.name="interactive region"; draft.definition.source=source;
    RoiNode box; box.primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1}; draft.definition.nodes={box};
    const auto before=data->GetDataGraph().commitId;
    slice->isRejected=true;
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::Unavailable
        && main->overlays.empty() && slice->overlays.empty() && !editor.GetState().hasDraft,"partial attach did not roll back");
    slice->isRejected=false;
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"box draft failed");
    Require(main->overlays.size()==1 && slice->overlays.size()==1 && data->GetDataGraph().commitId==before,"draft committed or overlays absent");
    const auto geometry=editor.GetState().draft->nodes[0].primitive.localToSource;
    main->matrix[3]=7;
    Require(TickEditor(editor) && editor.GetState().draft->nodes[0].primitive.localToSource==geometry
        && data->GetDataGraph().commitId==before,"display transform changed source geometry");
    const auto renders=main->renders;
    Require(TickEditor(editor) && main->renders==renders,"idle editor creates an infinite redraw loop");
    RoiEditingRequest hidden; hidden.action=RoiEditingAction::SetVisible; hidden.isVisible=false;
    Require(editor.SendRequest(hidden).error==RoiError::None && data->GetDataGraph().commitId==before,"visibility changed formal geometry");
    RoiError wrongThread=RoiError::None;
    std::thread other([&]{wrongThread=editor.SendRequest({RoiEditingAction::Cancel}).error;}); other.join();
    Require(wrongThread==RoiError::WrongThread,"wrong thread changed editor");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None && main->overlays.empty()
        && data->GetDataGraph().commitId==before,"cancel wrote data or leaked overlays");
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"second draft failed");
    RoiEditingRequest update;update.action=RoiEditingAction::SetDraft;update.primitive=RoiPrimitive{};update.primitive->localToSource=geometry;update.draft=draft;update.draft->metadata.name="";
    Require(editor.SendRequest(update).error==RoiError::InvalidRequest && editor.GetState().hasDraft
        && editor.GetState().draft->nodes[0].primitive.localToSource==geometry,"invalid metadata destroyed the existing draft");
    update.draft->metadata.name="renamed draft";update.primitive->localToSource[3]+=1;
    Require(editor.SendRequest(update).error==RoiError::None && editor.GetState().hasDraft
        && editor.GetState().draft->nodes[0].primitive.localToSource==update.primitive->localToSource,"geometry and metadata update did not retain the draft");
    const auto saved=editor.SendRequest({RoiEditingAction::Commit});
    Require(saved.roi && saved.roi->metadata.name=="renamed draft" && saved.roi->definition.nodes[0].primitive.localToSource==update.primitive->localToSource,"commit lost the applied draft name or geometry");
    Require(saved.error==RoiError::None && saved.roi && !editor.GetState().hasDraft
        && main->overlays.size()==1 && slice->overlays.size()==1,"formal ROI projection was not retained");
    RoiEditingRequest shown;shown.action=RoiEditingAction::SetVisible;shown.isVisible=true;
    Require(editor.SendRequest(shown).error==RoiError::None,"committed ROI visibility failed");
    const auto committedData=data->GetDataGraph().commitId;
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None
        && main->overlays.size()==2,"draft and committed ROI ownership are not separate");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None
        && main->overlays.size()==1 && slice->overlays.size()==1
        && data->GetDataGraph().commitId==committedData,"cancel did not restore the committed projection without a data write");
    auto otherSource=source; ++otherSource.generation;
    slice->source=otherSource;
    Require(TickEditor(editor) && main->overlays.size()==1 && slice->overlays.empty()
        && data->GetData(data->GetDataGraph(),saved.roi->revision),
        "ROI projection was attached to a wrong source view or deleted formal ROI");
    slice->source=source;Require(TickEditor(editor) && main->overlays.size()==1 && slice->overlays.size()==1,"ROI projection did not return when its source view returned");
    Require(DetachEditor(editor) && editor.DetachHost() && main->overlays.empty() && slice->overlays.empty()
        && data->GetData(data->GetDataGraph(),saved.roi->revision),"detach deleted formal ROI or left a projection");
    Require(editor.AttachHost(context),"reattach failed");
    RoiRequest edit; edit.action=RoiAction::SetGeometry; edit.definition=saved.roi->definition;
    edit.expectedRoi=saved.roi->revision; edit.expectedCatalogRevision=saved.roi->catalogRevision;
    Require(editor.SendRequest({RoiEditingAction::Begin,edit}).error==RoiError::None,"existing ROI draft failed");
    data->SetPrimaryImage(image);
    Require(editor.SendRequest({RoiEditingAction::Commit}).error==RoiError::RevisionConflict,"changed source binding accepted");
    Require(TickEditor(editor) && !editor.GetState().hasDraft,"stale draft not retired on owner tick");
    Require(DetachEditor(editor),"final detach failed");
}
void TestCurves()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"curve editor attach failed");
    const auto verifyFrame=[&](bool rounded,double radius){
        // 隔离此前提交的同心球/圆柱；默认深度测试会让它们遮住当前圆锥。
        for(const auto& ref:editor.GetState().visibleRois){RoiEditingRequest hide;hide.action=RoiEditingAction::SetVisible;hide.roi=ref;hide.isVisible=false;Require(editor.SendRequest(hide).error==RoiError::None,"shape frame could not isolate the current draft");}
        auto* camera=main->renderer->GetActiveCamera();camera->SetPosition(2,2,8);camera->SetFocalPoint(2,2,2);camera->SetViewUp(0,1,0);
        camera->SetParallelProjection(true);camera->SetParallelScale(2);camera->SetClippingRange(.1,100);
        Require(main->window->GetSize()[0]==128 && main->window->GetSize()[1]==128,"shape frame fixture viewport changed");
        main->window->Render();main->window->WaitForCompletion();
        // 默认控制点（d7521f57）是独立 handle actor；形状边界读回只临时排除该 actor，
        // 边界断言与阈值保持不变。handle 的 mapper 输入只有 verts，边界 actor 含 lines/polys。
        std::vector<vtkActor*> handleActors;
        if(auto* actors=main->renderer->GetActors()){
            actors->InitTraversal();
            while(auto* actor=actors->GetNextActor()){
                if(!actor->GetVisibility() || !actor->GetMapper())continue;
                auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
                if(poly && poly->GetNumberOfVerts()>0 && poly->GetNumberOfLines()==0 && poly->GetNumberOfPolys()==0){
                    handleActors.push_back(actor);actor->SetVisibility(false);
                }
            }
        }
        main->window->Render();main->window->WaitForCompletion();
        std::unique_ptr<unsigned char[]> on(main->window->GetRGBACharPixelData(0,0,127,127,0));
        for(auto* actor:handleActors)actor->SetVisibility(true);
        RoiEditingRequest visible;visible.action=RoiEditingAction::SetVisible;visible.isVisible=false;
        Require(editor.SendRequest(visible).error==RoiError::None,"shape Hide failed");
        main->window->Render();main->window->WaitForCompletion();
        std::unique_ptr<unsigned char[]> off(main->window->GetRGBACharPixelData(0,0,127,127,0));
        Require(on && off,"shape frame readback failed");unsigned changed=0,unsupported=0,quadrants=0;
        for(int y=0;y<128;++y)for(int x=0;x<128;++x){const auto i=(y*128+x)*4;bool different=false;for(int c=0;c<3;++c)different|=on[i+c]!=off[i+c];
            if(!different)continue;++changed;quadrants|=1u<<((x>=64?1:0)+(y>=64?2:0));
            const double u=x+.5-64,v=y+.5-64;
            double distance;
            if(rounded){const double qx=std::abs(u)-16,qy=std::abs(v)-16;distance=std::hypot(std::max(0.,qx),std::max(0.,qy))+std::min(std::max(qx,qy),0.)-16;}
            else distance=std::hypot(u,v)-radius*32;
            unsupported+=std::abs(distance)>4;
        }
        std::cout<<"vg-shape-observed rounded="<<rounded<<" changed="<<changed<<" quadrants="<<quadrants<<" unsupported="<<unsupported<<" handles="<<handleActors.size()<<std::endl;
        Require(changed>=40 && quadrants==15 && unsupported==0,"new shape draw does not match its independent projected boundary");
        visible.isVisible=true;Require(editor.SendRequest(visible).error==RoiError::None,"shape Show failed");
        std::cout<<"vg-shape-frame rounded="<<rounded<<" supported_pixels="<<changed<<" quadrants="<<quadrants<<" unsupported="<<unsupported<<'\n';
    };
    DataBindingRevision catalogRevision=0;
    for(auto shape:{RoiShape::Sphere,RoiShape::Cylinder,RoiShape::Cone}) {
        RoiRequest draft;draft.definition.source=source;draft.metadata.name="曲面区域";
        draft.expectedCatalogRevision=catalogRevision;
        RoiNode node;node.primitive.shape=shape;node.primitive.origin={2,2,2};node.primitive.radius=1;
        node.primitive.height=(shape==RoiShape::Cylinder || shape==RoiShape::Cone)?2:0;draft.definition.nodes={node};
        Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"curve draft rejected");
        const auto commit=data->GetDataGraph().commitId;
        RoiEditingRequest change;change.action=RoiEditingAction::SetDraft;change.primitive=node.primitive;
        change.primitive->radius=-1;
        Require(editor.SendRequest(change).error==RoiError::InvalidGeometry
            && editor.GetState().draft->nodes.front().primitive.radius==1,"invalid curve changed draft");
        change.primitive->radius=.75;
        Require(editor.SendRequest(change).error==RoiError::None && data->GetDataGraph().commitId==commit,
            "curve adjustment published data");
        if(shape==RoiShape::Cone)verifyFrame(false,.75);
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});
        Require(saved.error==RoiError::None && saved.roi,"curve commit failed");
        catalogRevision=saved.roi->catalogRevision;
        const auto read=data->GetRoi(data->GetDataGraph(),saved.roi->revision,source);
        Require(read.error==RoiError::None && read.roi->GetContains({2,2,2})
            && !read.roi->GetContains({3,2,2}) && read.roi->GetDefinition().nodes.front().primitive.radius==.75,
            "saved curve selection differs from its analytic radius");
    }
    RoiRequest rounded;rounded.metadata.name="圆角矩形";rounded.definition.source=source;rounded.expectedCatalogRevision=catalogRevision;
    RoiPrimitive primitive;primitive.shape=RoiShape::RoundedRectangle;primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};primitive.depth={-1,1};primitive.roundedRectangle=RoiRoundedRectangleParams{{1,1},0};
    rounded.definition.nodes={{RoiNodeKind::Primitive,primitive}};
    Require(editor.SendRequest({RoiEditingAction::Begin,rounded}).error==RoiError::None && editor.GetState().preview->GetContains({3,3,2}),"initial square-corner preview failed");
    RoiEditingRequest change;change.action=RoiEditingAction::SetDraft;change.primitive=primitive;change.primitive->roundedRectangle=RoiRoundedRectangleParams{{1,1},.5};
    Require(editor.SendRequest(change).error==RoiError::None && !editor.GetState().preview->GetContains({3,3,2}),"rounded edit retained the old square geometry");
    verifyFrame(true,1);
    const auto savedRound=editor.SendRequest({RoiEditingAction::Commit});Require(savedRound.error==RoiError::None && savedRound.roi,"rounded editor commit failed");
    Require(DetachEditor(editor) && main->overlays.empty(),"curve projection leaked on detach");
}
class Controller final:public FeatureHostControl {
public:
    HostInputBinding binding;std::shared_ptr<std::atomic<unsigned>> signals=std::make_shared<std::atomic<unsigned>>(0);
    std::vector<EffectiveBinding> inputBindingsForViews;
    std::vector<EffectiveBinding> GetInputBindings(const std::string&) const override {return inputBindingsForViews;}
    bool AttachInput(HostInputBinding value)override{binding=std::move(value);return true;}
    unsigned detachFailures=0,detachCalls=0;
    bool DetachInput(std::string_view)override{++detachCalls;if(detachFailures){--detachFailures;return false;}binding={};return true;}
    // 注入 ClearDraft 末尾的宿主调用异常：验证封存记录在异常路径仍恰好一次
    // Cancelled。一次性触发，重试不再抛。
    bool throwOnSetInputOwner=false;
    bool SetInputOwner(std::string_view,bool active,const std::vector<std::string>&)override
    {
        if(!active && throwOnSetInputOwner){throwOnSetInputOwner=false;throw std::runtime_error("injected SetInputOwner failure");}
        return false;
    }
    bool SetActiveViews(const std::vector<std::string>&)override{return true;}
    bool SetViewStatus(const std::vector<std::string>&,const std::string&)override{return true;}
    bool SendSceneDelta(FeatureSceneDelta)override{return true;}
    bool SendOwnerComplete(std::function<void()> complete)override{complete();return true;}
    bool throwOnWork=false;
    std::shared_ptr<TaskInterleaving::Gate> workGate;
    const std::thread::id owner=std::this_thread::get_id();
    std::atomic<unsigned> workerSignals{0};
    bool SendWorkAvailable()override {
        ++*signals;
        if(std::this_thread::get_id()!=owner) {
            ++workerSignals;
            if(workGate)workGate->Hold();
            if(throwOnWork)throw std::runtime_error("injected notification failure");
        }
        return true;
    }
};
void TestWorkerDestruction(bool throwOnWork,bool active=false)
{
    struct Deletions {std::thread::id owner=std::this_thread::get_id();unsigned total=0,foreign=0;} deletions;
    class OperationPort final:public TestDataPort {
    public:
        bool waitForCancellation=false;
        mutable std::promise<void> entered;
        mutable std::atomic<bool> observedCancellation{false};
        FeatureInternal::RoiPrepareResult PrepareRoiOperation(
            const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override
        {
            if(waitForCancellation) {
                entered.set_value();
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                while(!request.getCancelled()&&std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
                observedCancellation.store(request.getCancelled());
            }
            return TestDataPort::PrepareRoiOperation(graph,request);
        }
    };
    auto data=std::make_shared<OperationPort>();data->waitForCancellation=active;
    vtkNew<vtkImageData> image;
    image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    auto host=std::make_shared<Controller>();host->throwOnWork=throwOnWork;
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context),"worker destruction attach failed");
    RoiRequest draft;draft.definition.source=source;
    // 球体不创建交互 widget；overlay 由 owner 的 View 保活并在 owner 上清理。
    RoiNode node;node.primitive.shape=throwOnWork?RoiShape::Box:RoiShape::Sphere;
    if(throwOnWork)node.primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};
    else {node.primitive.origin={2,2,2};node.primitive.radius=1;}
    draft.definition.nodes={node};
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"worker destruction draft failed");
    vtkNew<vtkCallbackCommand> onDelete;onDelete->SetClientData(&deletions);
    onDelete->SetCallback([](vtkObject*,unsigned long,void* value,void*) {
        auto& observed=*static_cast<Deletions*>(value);++observed.total;
        if(std::this_thread::get_id()!=observed.owner)++observed.foreign;
    });
    auto* actors=main->renderer->GetActors();actors->InitTraversal();
    while(auto* actor=actors->GetNextActor())actor->AddObserver(vtkCommand::DeleteEvent,onDelete);
    RoiEditingRequest start;start.action=RoiEditingAction::BeginOperation;start.operation=RoiOperationRequest{};
    start.operation->params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};
    Require(editor->SendOperationAsync(*start.operation,true).status==RoiEditingAdmissionStatus::Accepted,"worker destruction operation was not admitted");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    if(active)Require(data->entered.get_future().wait_until(deadline)==std::future_status::ready,"worker did not enter the operation");
    else {
        while(!host->signals->load()&&std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
        Require(host->signals->load()!=0,"worker did not reach completion notification");
    }
    if(throwOnWork) {
        // 通知失败不能使已完成计算失败；owner tick 仍能消费结果并正常 Detach。
        PumpEditor(*editor,[&]{return !editor->GetState().isComputing;});
        Require(editor->GetState().operation.error==RoiError::None,"notification exception changed the successful operation outcome");
        Require(DetachEditor(*editor)&&main->overlays.empty(),"owner detach did not release VTK resources");
        // vtkRenderer::GetActors 的枚举缓存也持有 actor；刷新后才能观察最后一次释放。
        (void)main->renderer->GetActors();
        Require(deletions.total!=0&&deletions.foreign==0,"normal owner detach released overlay props on another thread");
    }
    const std::weak_ptr<RoiEditingHostFeature> released=editor;
    std::thread destroy([value=std::move(editor)]()mutable{value.reset();});
    destroy.join();
    Require(released.expired(),"foreign release retained the feature");
    if(active)Require(data->observedCancellation.load(),"destruction did not cancel the active operation");
    // 非 owner 析构只覆盖 worker 最后防线；正常资源释放仍要求 owner Detach。
    main->ClearOverlays();
}
class GatedOperationPort final : public TestDataPort {
public:
    explicit GatedOperationPort(std::shared_ptr<TaskInterleaving::Gate> value,
        std::shared_ptr<std::atomic<int>> prepared=nullptr)
        :gate(std::move(value)),prepareCount(std::move(prepared)){}
    RoiOperationResult GetRoiOperation(const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override
    {
        gate->Hold();
        return TestDataPort::GetRoiOperation(graph,request);
    }
    FeatureInternal::RoiPrepareResult PrepareRoiOperation(
        const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override
    {
        gate->Hold();
        auto result=TestDataPort::PrepareRoiOperation(graph,request);
        // 测试专用信号：worker 已离开数据源，后续外层调用可与旧任务无竞争。
        if(prepareCount)prepareCount->fetch_add(1);
        return result;
    }
    std::shared_ptr<TaskInterleaving::Gate> gate;
    std::shared_ptr<std::atomic<int>> prepareCount;
};

void TestOwnerOperationWait(bool detach)
{
    auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();
    auto data=std::make_shared<GatedOperationPort>(gate);
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
    TaskInterleaving::ReleaseOnExit release(gate);
    auto host=std::make_shared<Controller>();
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context),"operation wait attach failed");
    RoiRequest draft;draft.definition.source=source;RoiNode node;node.primitive.shape=RoiShape::Sphere;
    node.primitive.origin={2,2,2};node.primitive.radius=1;draft.definition.nodes={node};
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"operation wait draft failed");
    RoiEditingRequest start;start.action=RoiEditingAction::BeginOperation;start.operation=RoiOperationRequest{};
    start.operation->params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};
    Require(editor->SendOperationAsync(*start.operation,true).status==RoiEditingAdmissionStatus::Accepted,"operation wait task was not admitted");
    Require(gate->WaitEntered(),"operation worker did not enter the gate");
    const auto before=data->GetDataGraph().commitId;
    Require(editor->SendRequestAsync({RoiEditingAction::Commit},{}).status==RoiEditingAdmissionStatus::Accepted,"blocked operation commit was not deferred");
    auto replacement=draft;replacement.definition.nodes.front().primitive.origin={1,1,1};
    replacement.definition.nodes.front().primitive.radius=.25;
    const auto owner=std::this_thread::get_id();RoiError error=RoiError::Unavailable;bool detached=false;
    const auto observation=TaskInterleaving::ObserveOwnerCall(gate,[&]{
        Require(std::this_thread::get_id()==owner,"operation owner call changed threads");
        if(detach){
            detached=editor->DetachHost();
            Require(!detached && editor->GetState().isAttached && !editor->GetState().hasDraft,"blocked detach falsely completed or retained the draft");
            Require(!editor->DetachHost() && host->detachCalls==0,"blocked detach retry dropped input ownership");
            Require(editor->SendRequest({RoiEditingAction::Begin,replacement}).error==RoiError::Unavailable,"detaching editor admitted a new draft");
        }else{
            error=editor->SendRequest({RoiEditingAction::Cancel}).error;
            const auto cancelled=editor->GetState();
            Require(!cancelled.hasDraft && !cancelled.preview && !cancelled.isComputing && !cancelled.isSaving && main->overlays.empty(),"cancel did not immediately invalidate logical draft state");
            Require(editor->SendRequest({RoiEditingAction::Begin,replacement}).error==RoiError::None,"cancelled operation blocked immediate editing");
            RoiEditingRequest change;change.action=RoiEditingAction::SetDraft;change.primitive=replacement.definition.nodes.front().primitive;change.primitive->radius=.5;
            Require(editor->SendRequest(change).error==RoiError::None,"replacement draft could not be edited while old work was blocked");
        }
        Require(GetReaderHeld(*data,scope,"roi-operation-reader"),"cancel or detach released the blocked operation input lease");
        Require(data->GetDataGraph().commitId==before,"cancel or detach published a deferred save");
    });
    if(detach){
        // Stop 已停止普通帧推进；显式重试本身必须能够回收任务。
        Require(DetachEditor(*editor),"operation detach retry failed without ticks");
    }else{
        PumpEditor(*editor,[&]{return !GetReaderHeld(*data,scope,"roi-operation-reader");});
        Require(editor->GetState().draft->nodes.front().primitive.origin==std::array<double,3>{1,1,1}
            && editor->GetState().draft->nodes.front().primitive.radius==.5 && data->GetDataGraph().commitId==before,"late cancelled operation replaced the new edit or committed its old save");
        Require(editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"replacement cancel failed");
        Require(DetachEditor(*editor),"operation cancel cleanup detach failed");
    }
    Require(!GetReaderHeld(*data,scope,"roi-operation-reader") && !GetReaderHeld(*data,scope,"roi-draft-reader"),"finished operation retained an input lease");
    std::cout<<(detach?"detach-operation-wait":"cancel-operation-wait")<<" elapsed_ms="<<observation.elapsedMs
        <<" returned_while_held="<<observation.returnedWhileHeld<<'\n';
    Require(detach?!detached:error==RoiError::None,"operation owner call violated retry/cancel semantics");
    Require(observation.returnedWhileHeld,detach
        ?"DetachHost waited for a blocked operation on the owner thread"
        :"Cancel waited for a blocked operation on the owner thread");
}

class GatedQueryRead final : public RoiReadView {
public:
    GatedQueryRead(RoiReadSnapshot read,std::shared_ptr<TaskInterleaving::Gate> gate,std::thread::id owner,std::function<void()> onQuery={},bool countOwner=false,bool gateDefinition=false)
        :m_read(std::move(read)),m_gate(std::move(gate)),m_owner(owner),m_onQuery(std::move(onQuery)),m_countOwner(countOwner),m_gateDefinition(gateDefinition){}
    DataRevisionRef GetRevision()const noexcept override{return m_read->GetRevision();}
    DataRevisionRef GetSource()const noexcept override{return m_read->GetSource();}
    const RoiDefinition& GetDefinition()const noexcept override{if(m_gateDefinition && std::this_thread::get_id()!=m_owner)m_gate->Hold();return m_read->GetDefinition();}
    const std::vector<DataRevisionRef>& GetDependencies()const noexcept override{return m_read->GetDependencies();}
    std::array<double,6> GetBounds()const noexcept override{return m_read->GetBounds();}
    RoiQueryResult GetQuery()const override{const bool worker=std::this_thread::get_id()!=m_owner;if(m_onQuery && (worker || m_countOwner))m_onQuery();if(worker)m_gate->Hold();return m_read->GetQuery();}
    bool GetContains(const std::array<double,3>& p)const override{return m_read->GetContains(p);}
    RoiPointsResult GetPoints(const std::vector<std::array<double,3>>& p)const override{return m_read->GetPoints(p);}
    RoiPlanesResult GetClipPlanes()const override{return m_read->GetClipPlanes();}
    RoiTriangleSelection GetTriangleSelection(const RoiTriangle& t,double tolerance,std::function<bool()> cancelled)const override{return m_read->GetTriangleSelection(t,tolerance,std::move(cancelled));}
    RoiTriangleSelection GetTriangleChunks(const RoiTriangle& t,std::size_t count,const RoiTriangleCallback& consume,double tolerance,std::function<bool()> cancelled)const override{return m_read->GetTriangleChunks(t,count,consume,tolerance,std::move(cancelled));}
    RoiPolygonResult GetClippedTriangle(const RoiTriangle& t)const override{return m_read->GetClippedTriangle(t);}
    double GetBoundaryDistance(const std::array<double,3>& p)const noexcept override{return m_read->GetBoundaryDistance(p);}
    RoiMaskResult GetMaskChunk(const RoiMaskRequest& request)const override{return m_read->GetMaskChunk(request);}
private:
    RoiReadSnapshot m_read;std::shared_ptr<TaskInterleaving::Gate> m_gate;std::thread::id m_owner;std::function<void()> m_onQuery;bool m_countOwner=false,m_gateDefinition=false;
};

void TestPublicProjectionCapWorker(){
    class Port final:public TestDataPort {
    public:
        std::thread::id owner=std::this_thread::get_id();mutable std::atomic<unsigned> queries{0};
        RoiReadResult GetRoi(const DataGraphSnapshot& graph,const DataRevisionRef& ref,const DataRevisionRef& source)const override{auto result=TestDataPort::GetRoi(graph,ref,source);if(result.roi)result.roi=std::make_shared<const GatedQueryRead>(result.roi,std::make_shared<TaskInterleaving::Gate>(),owner,[this]{++queries;},false);return result;}
    };
    auto data=std::make_shared<Port>();vtkNew<vtkImageData> input;input->SetDimensions(5,5,5);input->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(input->GetScalarPointer()),125,1);const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,input,scope);
    std::array<DataRevisionRef,2> refs;for(int i=0;i<2;++i){RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;voxel.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{i?3:1,2,2},1}});RoiRequest request;request.metadata.name=i?"shell-other":"shell-moving";request.definition={source,{{RoiNodeKind::Primitive,voxel}}};const auto saved=data->SetRoi(request);Require(saved.roi && saved.error==RoiError::None,"shell public fixtures failed");refs[i]=saved.roi->revision;}
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;auto* camera=main->renderer->GetActiveCamera();camera->SetPosition(2,2,8);camera->SetFocalPoint(2,2,2);camera->SetViewUp(0,1,0);camera->SetParallelProjection(true);camera->SetParallelScale(3);camera->SetClippingRange(.1,100);views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"shell public attach failed");RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;for(const auto& ref:refs){show.roi=ref;Require(editor.SendRequest(show).error==RoiError::None,"shell initial public Show failed");}PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"shell initial public display failed");const auto queriesBefore=data->queries.load();
    const auto shellCount=[&]{unsigned count=0;auto* props=main->renderer->GetViewProps();props->InitTraversal();while(auto* prop=props->GetNextProp())if(auto* actor=vtkActor::SafeDownCast(prop))if(IsRoiShellActor(actor) && actor->GetVisibility())if(auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)))count+=mesh->GetNumberOfPolys()>0;return count;};
    Require(shellCount()==2,"two committed voxel ROIs did not install two true 3D shells");
    auto capCalls=std::make_shared<std::atomic<unsigned>>(0);
    struct CapObserverClear{std::shared_ptr<std::atomic<unsigned>> calls;~CapObserverClear(){RoiSparseProjection::SetCapPreparationObserverForTesting({});}} capClear{capCalls};
    RoiSparseProjection::SetCapPreparationObserverForTesting([capCalls](auto,auto){(void)capCalls;++*capCalls;});
    for(double nearValue:{5.75,5.8,5.9}){
        camera->SetClippingRange(nearValue,10);main->dirty=true;Require(TickEditor(editor) && TickEditor(editor),"shell camera owner tick failed");
        main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();
    }
    Require(capCalls->load()==0 && data->queries.load()==queriesBefore,"camera/clip changes scheduled the retired cap worker or requery");
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && shellCount()==2,"camera/clip changes hid or replaced the committed 3D shells");
    // ImageActor/bitmap 已被彻底淘汰：渲染器内不得再有投影贴图。
    unsigned bitmaps=0;auto* props=main->renderer->GetViewProps();props->InitTraversal();while(auto* prop=props->GetNextProp())if(auto* actor=vtkTexturedActor2D::SafeDownCast(prop))if(actor->GetVisibility() && actor->GetTexture())if(auto* bitmap=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0)))if(bitmap->GetFieldData()->GetArray("RoiSparseProjectionStats") || bitmap->GetFieldData()->GetArray("RoiSparseCapStats"))++bitmaps;
    Require(bitmaps==0,"retired ROI projection/cap ImageActor is still bound into the 3D renderer");
    // 实际帧内隐藏仍必须让显示读取租约持续到 GPU 帧完成。
    struct Hide{RoiEditingHostFeature* editor;RoiEditingRequest* request;DataRevisionRef other;TestDataPort* data;DataEntityId scope;bool called=false,hidden=false,held=false;} hide{&editor,&show,refs[1],data.get(),scope};show.roi=refs[0];show.isVisible=false;
    vtkNew<vtkCallbackCommand> callback;callback->SetClientData(&hide);callback->SetCallback([](vtkObject*,unsigned long,void* value,void*)noexcept{auto& h=*static_cast<Hide*>(value);try{h.hidden=h.editor->SendRequest(*h.request).error==RoiError::None;auto other=*h.request;other.roi=h.other;h.hidden=h.hidden && h.editor->SendRequest(other).error==RoiError::None;h.held=GetReaderHeld(*h.data,h.scope,"roi-display-reader");h.called=true;}catch(...){}});const auto tag=main->window->AddObserver(vtkCommand::EndEvent,callback,1);main->window->Render();main->window->RemoveObserver(tag);
    Require(hide.called && hide.hidden && hide.held,"shell Hide during a submitted frame released its display reader early");main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();Require(!GetReaderHeld(*data,scope,"roi-display-reader"),"shell frame did not retire its display read lease after GPU completion");
    Require(DetachEditor(editor) && main->overlays.empty(),"shell public detach failed");
    Require(!GetReaderHeld(*data,scope,"roi-display-reader"),"shell detach retained a display read lease");
    std::cout<<"projection-shell-public: shells=2 caps_scheduled=0 query_delta="<<data->queries.load()-queriesBefore<<" image_actors=0 EndEvent reader=1 GPU completion reader=0 passed\n";
}

// 半透明 pass 探针：排在壳体之后记录真实 GL 深度状态，验证壳体的自定义深度
// 设置不会泄漏给同一 pass 的后续 prop（帧末状态由 VTK 自身 pass 管理，不能作为判据）。
class TranslucentDepthProbe final : public vtkOpenGLActor
{
public:
    static TranslucentDepthProbe* New();
    vtkTypeMacro(TranslucentDepthProbe, vtkOpenGLActor);
    // 显式声明为半透明：否则渲染器不会调度本探针的透明遍回调。
    vtkTypeBool HasTranslucentPolygonalGeometry() override { return 1; }
    bool called = false;
    GLboolean depthMask = GL_FALSE;
    GLboolean depthTest = GL_FALSE;
    int RenderOpaqueGeometry(vtkViewport*) override { return 0; }
    int RenderTranslucentPolygonalGeometry(vtkViewport*) override
    {
        called = true;
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        depthTest = glIsEnabled(GL_DEPTH_TEST);
        return 0;
    }
};
vtkStandardNewMacro(TranslucentDepthProbe);

void TestCapFeedbackFrameRetirement(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> input;input->SetDimensions(5,5,5);input->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(input->GetScalarPointer()),125,1);const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,input,scope);
    RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;voxel.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{2,2,2},1}});RoiRequest request;request.metadata.name="shell-frame";request.definition={source,{{RoiNodeKind::Primitive,voxel}}};const auto saved=data->SetRoi(request);Require(saved.roi && saved.error==RoiError::None,"shell frame fixture failed");
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;auto* camera=main->renderer->GetActiveCamera();camera->SetPosition(2,2,8);camera->SetFocalPoint(2,2,2);camera->SetViewUp(0,1,0);camera->SetParallelProjection(true);camera->SetParallelScale(2);camera->SetClippingRange(.1,100);views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"shell frame attach failed");RoiEditingRequest visibility;visibility.action=RoiEditingAction::ShowRoi;visibility.roi=saved.roi->revision;Require(editor.SendRequest(visibility).error==RoiError::None,"shell fixture Show failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"shell initial display missing");
    auto* shell=VisibleRoiShellActor(main);auto* edges=VisibleRoiDisplayEdgeActor(main);Require(shell!=nullptr,"true 3D translucent shell actor absent");Require(edges!=nullptr,"true 3D feature/crease edge actor absent");
    Require(shell->GetProperty()->GetOpacity()>=0.14 && shell->GetProperty()->GetOpacity()<=0.22,"3D shell opacity left its 0.14-0.22 specification");
    for(int c=0;c<3;++c)Require(std::abs(shell->GetProperty()->GetColor()[c]-InteractionTheme::unselected[c])<1e-12,"3D shell colour is not the unified unselected palette");
    // 当前实现不再为派生 ROI 调度任何离屏投影/Cap 工作；相机近裁剪变化必须零调用。
    auto capCalls=std::make_shared<std::atomic<unsigned>>(0);
    struct CapObserverClear{std::shared_ptr<std::atomic<unsigned>> calls;~CapObserverClear(){RoiSparseProjection::SetCapPreparationObserverForTesting({});}} capClear{capCalls};
    RoiSparseProjection::SetCapPreparationObserverForTesting([capCalls](auto,auto){(void)capCalls; ++*capCalls;});
    camera->SetClippingRange(5.75,10);main->dirty=true;Require(TickEditor(editor) && TickEditor(editor),"near-clip owner ticks failed");
    Require(capCalls->load()==0,"derived ROI still scheduled the retired offscreen projection/cap worker");
    const auto pixels=[&]{return std::unique_ptr<unsigned char[]>(main->window->GetRGBACharPixelData(0,0,127,127,0));};
    vtkNew<TranslucentDepthProbe> depthProbe;
    depthProbe->GetProperty()->SetOpacity(0.5);
    // 无几何的 prop 会被渲染器按空包围盒剔除；挂一个覆盖 ROI 的三角形提供有效
    // 包围盒（探针自身返回 0，不产生像素）。
    vtkNew<vtkPoints> probePoints;
    probePoints->InsertNextPoint(1.5,1.5,2.5);probePoints->InsertNextPoint(2.5,1.5,2.5);probePoints->InsertNextPoint(2.0,2.5,2.5);
    vtkNew<vtkCellArray> probeCells;
    const vtkIdType probeIds[3]{0,1,2};
    probeCells->InsertNextCell(3,probeIds);
    vtkNew<vtkPolyData> probeMesh;
    probeMesh->SetPoints(probePoints);probeMesh->SetPolys(probeCells);
    vtkNew<vtkPolyDataMapper> probeMapper;
    probeMapper->SetInputData(probeMesh);
    depthProbe->SetMapper(probeMapper);
    main->renderer->AddActor(depthProbe.GetPointer());
    main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();auto on=pixels();Require(bool(on),"shell RGBA readback failed");
    Require(depthProbe->called && depthProbe->depthMask==GL_TRUE && depthProbe->depthTest==GL_TRUE,
        "3D shell draw leaked GL depth state");
    // 可见性由 overlay 在渲染回调中按自身状态重算，外部直接改 actor 可见性会被恢复；
    // 用真实展示请求（边界显示 Off）切换，测得的仍是壳/边线实际贡献的帧缓冲像素。
    RoiEditingRequest boundaryToggle;boundaryToggle.action=RoiEditingAction::SetPresentation;boundaryToggle.roi=saved.roi->revision;
    boundaryToggle.presentation=RoiPresentationSettings{};boundaryToggle.presentation->boundary=RoiBoundaryDisplay::Off;
    Require(editor.SendRequest(boundaryToggle).error==RoiError::None,"shell boundary hide request failed");
    main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();auto off=pixels();
    boundaryToggle.presentation->boundary=RoiBoundaryDisplay::Default;
    Require(editor.SendRequest(boundaryToggle).error==RoiError::None,"shell boundary restore request failed");
    main->renderer->RemoveActor(depthProbe.GetPointer());
    Require(bool(off),"shell hidden RGBA readback failed");
    unsigned changed=0;for(std::size_t i=0;i<128u*128u*4u;i+=4)changed+=on[i]!=off[i] || on[i+1]!=off[i+1] || on[i+2]!=off[i+2];
    Require(changed>80,"3D shell/edge actors drew no actual framebuffer pixels");
    // 相机旋转直接即时渲染：壳体指针/可见性不变，不退化方盒、不隐藏等待位图。
    camera->Azimuth(20);main->dirty=true;Require(TickEditor(editor),"shell camera tick failed");main->window->Render();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();
    Require(VisibleRoiShellActor(main)==shell && shell->GetVisibility() && editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"camera move hid or replaced the true 3D shell");
    // 实际帧内隐藏：壳体的帧保活必须让显示读取租约持续到真实 GPU 帧完成。
    struct Hide{RoiEditingHostFeature* editor;RoiEditingRequest* request;TestDataPort* data;DataEntityId scope;bool called=false,hidden=false,held=false;} hide{&editor,&visibility,data.get(),scope};visibility.isVisible=false;
    vtkNew<vtkCallbackCommand> callback;callback->SetClientData(&hide);callback->SetCallback([](vtkObject*,unsigned long,void* value,void*)noexcept{auto& h=*static_cast<Hide*>(value);try{h.hidden=h.editor->SendRequest(*h.request).error==RoiError::None;h.held=GetReaderHeld(*h.data,h.scope,"roi-display-reader");h.called=true;}catch(...){}});const auto tag=main->window->AddObserver(vtkCommand::EndEvent,callback,1);main->window->Render();main->window->RemoveObserver(tag);
    Require(hide.called && hide.hidden && hide.held,"shell frame draw lost its display reader before the actual frame completed");main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();Require(!GetReaderHeld(*data,scope,"roi-display-reader"),"shell read was retained after the actual frame completed");
    Require(DetachEditor(editor),"shell frame detach failed");
    std::cout<<"projection-shell-frame: opacity/colour=unified caps_scheduled=0 shell_pixels="<<changed<<" camera_visible=1 EndEvent reader=1 GPU completion reader=0 passed\n";
}

void TestFormalHideShowWhilePreparing(){
    class Port final:public TestDataPort {
    public:
        std::shared_ptr<TaskInterleaving::Gate> gate;std::thread::id owner=std::this_thread::get_id();mutable std::vector<std::shared_ptr<std::atomic<unsigned>>> reads;
        RoiReadResult GetRoi(const DataGraphSnapshot& graph,const DataRevisionRef& ref,const DataRevisionRef& source)const override{auto result=TestDataPort::GetRoi(graph,ref,source);if(result.roi){auto count=std::make_shared<std::atomic<unsigned>>(0);reads.push_back(count);result.roi=std::make_shared<const GatedQueryRead>(result.roi,gate,owner,[count]{++*count;});}return result;}
    };
    auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();TaskInterleaving::ReleaseOnExit release(gate);auto data=std::make_shared<Port>();data->gate=gate;
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
    std::array<DataRevisionRef,2> refs;for(int i=0;i<2;++i){RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;voxel.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{i?3:1,2,2},1}});RoiRequest request;request.metadata.name=i?"queued-other":"fast-toggle";request.definition={source,{{RoiNodeKind::Primitive,voxel}}};const auto saved=data->SetRoi(request);Require(saved.roi && saved.error==RoiError::None,"formal fast-toggle fixtures failed");refs[i]=saved.roi->revision;}
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;main->renderer->GetActiveCamera()->SetPosition(8,-7,9);main->renderer->GetActiveCamera()->SetFocalPoint(2,2,2);main->renderer->GetActiveCamera()->SetClippingRange(.1,100);views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"formal fast-toggle attach failed");RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=refs[0];Require(editor.SendRequest(show).error==RoiError::None && gate->WaitEntered(),"formal worker did not enter its real preparation gate");const auto oldRead=data->reads.back();show.roi=refs[1];Require(editor.SendRequest(show).error==RoiError::None,"other ROI failed to queue behind held preparation");const auto otherRead=data->reads.back();
    std::shared_ptr<std::atomic<unsigned>> replacementRead;const auto observation=TaskInterleaving::ObserveOwnerCall(gate,[&]{show.roi=refs[0];show.isVisible=false;Require(editor.SendRequest(show).error==RoiError::None,"held formal Hide failed");show.isVisible=true;Require(editor.SendRequest(show).error==RoiError::None,"immediate formal Show failed");replacementRead=data->reads.back();Require(replacementRead!=oldRead && gate->GetIsHeld() && GetReaderHeld(*data,scope,"roi-display-reader"),"fast toggle waited/released held reader or reused cancelled read identity");Require(editor.GetState().displayStatus==RoiDisplayStatus::Updating,"held replacement falsely displayed an old result");});Require(observation.returnedWhileHeld,"formal Hide/Show waited for cancelled preparation");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && editor.GetState().visibleRois.size()==2 && oldRead->load()==1 && replacementRead->load()>0 && otherRead->load()>0,"cancelled preparation was accepted or fast-toggle/other-ROI replacement was lost");
    unsigned installed=0;auto* props=main->renderer->GetViewProps();props->InitTraversal();while(auto* prop=props->GetNextProp())if(auto* actor=vtkActor::SafeDownCast(prop))if(IsRoiShellActor(actor) && actor->GetVisibility())if(auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)))installed+=mesh->GetNumberOfPolys()>0;Require(installed==2,"fast toggle failed to install both independently prepared 3D shells");
    // 逻辑卸载成功后，已提交帧仍按既有契约保活到真实 GPU fence 完成；参照 :818-820
    // 的收口方式在 owner 线程显式等待并轮询，断言仍要求 reader 必须退休。逻辑卸载后、
    // fence 完成前的持有状态由既有 EndEvent 用例单独观测，这里不删改。
    Require(DetachEditor(editor),"fast-toggle logical detach failed");
    main->window->MakeCurrent();main->window->WaitForCompletion();RoiSparseProjection::Layer::PollFrames();
    const auto readerDeadline=std::chrono::steady_clock::now()+TaskInterleaving::synchronizationTimeout;
    while(GetReaderHeld(*data,scope,"roi-display-reader") && std::chrono::steady_clock::now()<readerDeadline){
        RoiSparseProjection::Layer::PollFrames();
        std::this_thread::yield();
    }
    Require(!GetReaderHeld(*data,scope,"roi-display-reader"),"fast-toggle worker/cache readers did not retire");std::cout<<"projection-fast-toggle: held old reads="<<oldRead->load()<<" replacement="<<replacementRead->load()<<" other="<<otherRead->load()<<" owner_returned_while_held="<<observation.returnedWhileHeld<<" two current images passed\n";
}

// 多 ROI 同时勾选：3D 与三张 2D 切片必须同时稳定叠加显示，单独隐藏其一不影响其余。
// 两个 VoxelSet 在三个轴上都有交叠，因此三个切片平面都能同时切到两者。
void TestMultiRoiSimultaneousDisplay()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(11,11,11);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),11*11*11,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    std::array<std::shared_ptr<View>,3> slices{std::make_shared<View>("top",HostRenderViewRole::TopDownSlice),
        std::make_shared<View>("front",HostRenderViewRole::FrontBackSlice),
        std::make_shared<View>("side",HostRenderViewRole::LeftRightSlice)};
    views->views={{"main",main},{"top",slices[0]},{"front",slices[1]},{"side",slices[2]}};
    for(const auto& item:views->views)item.second->source=source;
    RoiEditingHostFeature editor({{"main"},{{"main","top","front","side"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"multi-roi attach failed");
    std::array<DataRevisionRef,2> refs;
    std::vector<RoiVoxel> first;
    for(int z=2;z<=6;++z)for(int y=3;y<=4;++y)for(int x=3;x<=5;++x)first.push_back({{x,y,z},1});
    std::vector<RoiVoxel> second;
    for(int x=2;x<=6;++x)for(int y=3;y<=4;++y)second.push_back({{x,y,4},1});
    const std::array<std::vector<RoiVoxel>,2> fixtures{first,second};
    for(int i=0;i<2;++i){
        RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;voxel.voxels=MakeRoiVoxelFixture(fixtures[std::size_t(i)]);
        RoiRequest request;request.metadata.name=i?"multi-roi-b":"multi-roi-a";request.definition={source,{{RoiNodeKind::Primitive,voxel}}};
        const auto saved=data->SetRoi(request);Require(saved.roi && saved.error==RoiError::None,"multi-roi fixture failed");refs[std::size_t(i)]=saved.roi->revision;
    }
    const auto shells=[&](const std::shared_ptr<View>& view){
        int count=0;auto* props=view->renderer->GetViewProps();props->InitTraversal();
        while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);
            if(!actor || !actor->GetVisibility() || !actor->GetMapper() || !IsRoiShellActor(actor))continue;
            auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
            if(mesh && mesh->GetNumberOfPolys()>0)++count;}
        return count;};
    const auto sliceLines=[&](const std::shared_ptr<View>& view){
        int count=0;auto* actors=view->renderer->GetActors();actors->InitTraversal();
        while(auto* actor=actors->GetNextActor()){
            if(!actor->GetVisibility() || !actor->GetMapper() || !IsRoiBoundaryActor(actor))continue;
            auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
            if(mesh && mesh->GetNumberOfLines()>0)++count;}
        return count;};
    const auto sliceCounts=[&]{return std::array<int,3>{sliceLines(slices[0]),sliceLines(slices[1]),sliceLines(slices[2])};};
    // 真实视图在叠加层挂载时推送当前游标平面；两个 ROI 在三个轴上都覆盖 (4,3.5,4)。
    for(const auto& view:slices)view->cursor={4.,3.5,4.};
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=refs[0];show.isVisible=true;
    Require(editor.SendRequest(show).error==RoiError::None,"multi-roi first show failed");
    // 模拟真实视图已推送的游标平面：两个 ROI 在三个轴上都覆盖 (4,3.5,4)。
    FeatureOverlayState cursor;cursor.modelToWorld=roiIdentityMatrix;cursor.cursor={4.,3.5,4.};
    for(const auto& view:slices)for(const auto& overlay:view->overlays)overlay->SetOverlayState(cursor);
    show.roi=refs[1];
    Require(editor.SendRequest(show).error==RoiError::None,"multi-roi second show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Displayed
        && editor.GetState().visibleRois.size()==2 && shells(main)==2
        && sliceCounts()==std::array<int,3>{2,2,2};});
    Require(editor.GetState().visibleRois.size()==2 && shells(main)==2,"both checked ROIs are not displayed together in 3D");
    Require(sliceCounts()==std::array<int,3>{2,2,2},"both checked ROIs are not overlaid in all three slice views");
    // 单独隐藏第一个：其余 ROI 的 3D 与三张切片保持显示。
    RoiEditingRequest hide;hide.action=RoiEditingAction::SetVisible;hide.roi=refs[0];hide.isVisible=false;
    Require(editor.SendRequest(hide).error==RoiError::None,"multi-roi single hide failed");
    PumpEditor(editor,[&]{return editor.GetState().visibleRois.size()==1 && shells(main)==1
        && sliceCounts()==std::array<int,3>{1,1,1};});
    Require(editor.GetState().visibleRois.size()==1 && editor.GetState().visibleRois.front()==refs[1],
        "hiding one ROI removed or reordered the remaining visible ROI");
    Require(shells(main)==1 && sliceCounts()==std::array<int,3>{1,1,1},"single hide also removed the other ROI's display");
    // 再次勾选：两者重新同时显示。
    show.roi=refs[0];show.isVisible=true;
    Require(editor.SendRequest(show).error==RoiError::None,"multi-roi re-show failed");
    PumpEditor(editor,[&]{return editor.GetState().visibleRois.size()==2 && shells(main)==2
        && sliceCounts()==std::array<int,3>{2,2,2};});
    Require(DetachEditor(editor),"multi-roi detach failed");
    std::cout<<"multi-roi-display: remote=2/2 shells=2->1->2 slices=2/2/2 passed\n";
}

// Stage-15 起解析表达式 ROI（SourceDomain∩Sphere）不再按显示块采样成密块面：
// 大型球必须显示为精确解析球壳（顶点全部落在半径上、包围盒为真实球包围盒），
// 切片轮廓同步生效，精确成员判定保持不变。
void TestLargeRoiDisplayLod()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(160,160,160);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),160*160*160,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto top=std::make_shared<View>("top",HostRenderViewRole::TopDownSlice);
    main->source=source;top->source=source;top->cursor={80.,80.,80.};
    views->views={{"main",main},{"top",top}};
    RoiEditingHostFeature editor({{"main"},{{"main","top"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"large-roi attach failed");
    RoiDefinition definition;definition.source=source;
    RoiNode domain;domain.kind=RoiNodeKind::SourceDomain;definition.nodes.push_back(domain);
    RoiNode sphere;sphere.kind=RoiNodeKind::Primitive;sphere.primitive.shape=RoiShape::Sphere;
    sphere.primitive.origin={80,80,80};sphere.primitive.radius=70;definition.nodes.push_back(sphere);
    RoiNode both;both.kind=RoiNodeKind::Intersection;both.left=0;both.right=1;definition.nodes.push_back(both);
    RoiRequest request;request.metadata.name="large-lod-roi";request.definition=definition;
    const auto saved=data->SetRoi(request);
    Require(saved.roi && saved.error==RoiError::None,"large-roi fixture failed");
    const auto started=std::chrono::steady_clock::now();
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=saved.roi->revision;show.isVisible=true;
    Require(editor.SendRequest(show).error==RoiError::None,"large-roi show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Displayed
        && editor.GetState().visibleRois.size()==1;});
    const auto elapsedMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    Require(editor.GetState().displayFailures.empty(),"large-roi reported a display failure");
    vtkPolyData* surface=nullptr;
    auto* props=main->renderer->GetViewProps();props->InitTraversal();
    while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);
        if(!actor || !actor->GetVisibility() || !actor->GetMapper() || !IsRoiShellActor(actor))continue;
        auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
        if(mesh && mesh->GetNumberOfPolys()>0){surface=mesh;break;}}
    const auto lodState=editor.GetState();
    Require(surface!=nullptr,"large ROI LOD produced no visible 3D shell surface");
    Require(lodState.displayError==RoiError::None && lodState.displayFailures.empty(),
        "large ROI LOD reported a display error");
    vtkIdType cellCount=0;double maxRadiusError=0;auto* polys=surface->GetPolys();
    vtkIdType count=0;const vtkIdType* ids=nullptr;polys->InitTraversal();
    while(polys->GetNextCell(count,ids)){
        ++cellCount;
        for(vtkIdType i=0;i<count;++i){double a[3];surface->GetPoint(ids[i],a);
            const double radius=std::sqrt((a[0]-80)*(a[0]-80)+(a[1]-80)*(a[1]-80)+(a[2]-80)*(a[2]-80));
            maxRadiusError=std::max(maxRadiusError,std::abs(radius-70.0));}
    }
    Require(cellCount>0,"large analytic sphere shell has no polygons");
    // 解析球壳：全部顶点精确落在半径 70 的球面上，不是块采样台阶面。
    Require(maxRadiusError<1e-6,"large ROI display is not the exact analytic sphere");
    Require(cellCount<6000,"large analytic sphere shell is an unexpectedly dense mesh");
    double bounds[6];surface->GetBounds(bounds);
    // 球心 80、半径 70 的解析包围盒精确为 [10,150]。
    const std::array<double,6> expected{10,150,10,150,10,150};
    // 48×32 三角化球面的弦高使赤道向包围盒略小于解析半径（相切极点仍精确）：
    // 允许 0.15mm 三角化误差，同时由上面的逐点半径证明它不是块采样。
    for(int a=0;a<6;++a)Require(std::abs(bounds[a]-expected[std::size_t(a)])<=0.15,"large analytic sphere bounds left its definition bounds");
    int sliceLines=0;auto* actors=top->renderer->GetActors();actors->InitTraversal();
    while(auto* actor=actors->GetNextActor()){
        if(!actor->GetVisibility() || !actor->GetMapper() || !IsRoiBoundaryActor(actor))continue;
        auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
        if(mesh && mesh->GetNumberOfLines()>0)++sliceLines;}
    Require(sliceLines==1,"large ROI slice contour did not display alongside the LOD shell");
    // 显示降采样不得改变分析用成员查询：中心点在内、球外点在外。
    const auto read=data->GetRoi(data->GetDataGraph(),saved.roi->revision,source);
    Require(read.error==RoiError::None && read.roi,"large-roi exact read failed");
    Require(read.roi->GetContains({80,80,80}) && !read.roi->GetContains({80,80,5}),
        "large ROI display LOD changed the exact membership query");
    std::cout<<"large-analytic-sphere: polys="<<cellCount<<" radius_error="<<maxRadiusError<<" bounds=["<<bounds[0]<<","<<bounds[1]<<"] elapsedMs="<<elapsedMs<<" passed\n";
    Require(DetachEditor(editor),"large-roi detach failed");
}

// 空复杂正式 ROI（体数据外 Box ∩ SourceDomain）没有三维可构建，displayStatus
// 必须收敛到 Empty，而不是因“缺 has3D”卡在 Updating。
void TestEmptyComplexRoiDisplayStatus()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),9*9*9,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
    auto top=std::make_shared<View>("top",HostRenderViewRole::TopDownSlice);top->source=source;top->cursor={4.,4.,4.};
    views->views={{"main",main},{"top",top}};
    RoiEditingHostFeature editor({{"main"},{{"main","top"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"empty-complex attach failed");
    RoiDefinition definition;definition.source=source;
    RoiNode domain;domain.kind=RoiNodeKind::SourceDomain;definition.nodes.push_back(domain);
    RoiNode box;box.kind=RoiNodeKind::Primitive;box.primitive.shape=RoiShape::Box;
    box.primitive.localToSource={1,0,0,100.,0,1,0,100.,0,0,1,100.,0,0,0,1};
    definition.nodes.push_back(box);
    RoiNode both;both.kind=RoiNodeKind::Intersection;both.left=0;both.right=1;definition.nodes.push_back(both);
    RoiRequest request;request.metadata.name="empty-complex";request.definition=definition;
    const auto saved=data->SetRoi(request);
    Require(saved.roi && saved.error==RoiError::None,"empty-complex fixture failed");
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=saved.roi->revision;show.isVisible=true;
    Require(editor.SendRequest(show).error==RoiError::None,"empty-complex show failed");
    // 守卫缺失时这里会停在 Updating，PumpEditor 超时即失败。
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Empty;});
    const auto state=editor.GetState();
    Require(state.displayStatus==RoiDisplayStatus::Empty && state.visibleRois.size()==1
        && state.displayFailures.empty(),"empty complex ROI did not settle to Empty");
    RoiEditingRequest hide;hide.action=RoiEditingAction::SetVisible;hide.roi=saved.roi->revision;hide.isVisible=false;
    Require(editor.SendRequest(hide).error==RoiError::None,"empty-complex hide failed");
    show.isVisible=true;Require(editor.SendRequest(show).error==RoiError::None,"empty-complex re-show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Empty;});
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Empty,"empty complex ROI re-show did not settle to Empty");
    Require(DetachEditor(editor),"empty-complex detach failed");
    std::cout<<"empty-complex-roi: status=Empty show/hide/re-show passed\n";
}

// 只含切片的完成产品（has3D=false）在新增需要三维的视图绑定时必须重新排队构建：
// 移除 GetState 的“缺壳体仍 Updating”守卫会提前报 Displayed；移除 needsDisplay 的
// 重排条件则永远不会安装 3D 壳体。
void TestSliceOnlyProductRequires3DUpgrade()
{
    class Port final:public TestDataPort {
    public:
        std::shared_ptr<TaskInterleaving::Gate> gate;std::thread::id owner=std::this_thread::get_id();
        RoiReadResult GetRoi(const DataGraphSnapshot& graph,const DataRevisionRef& ref,const DataRevisionRef& source)const override{
            auto result=TestDataPort::GetRoi(graph,ref,source);
            if(result.roi)result.roi=std::make_shared<const GatedQueryRead>(result.roi,gate,owner);
            return result;}
    };
    auto gate=std::make_shared<TaskInterleaving::Gate>(); // 初始不拦截：首轮切片正常完成
    auto data=std::make_shared<Port>();data->gate=gate;
    vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),9*9*9,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto top=std::make_shared<View>("top",HostRenderViewRole::TopDownSlice);top->source=source;top->cursor={2.,2.,3.};
    views->views={{"top",top}};
    RoiEditingHostFeature editor({{"main"},{{"main","top"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"slice-only-upgrade attach failed");
    RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;
    voxel.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{2,2,3},1},{{3,2,3},1},{{2,3,3},1},{{3,3,3},1}});
    RoiRequest request;request.metadata.name="slice-only";request.definition={source,{{RoiNodeKind::Primitive,voxel}}};
    const auto saved=data->SetRoi(request);Require(saved.roi && saved.error==RoiError::None,"slice-only fixture failed");
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=saved.roi->revision;show.isVisible=true;
    Require(editor.SendRequest(show).error==RoiError::None,"slice-only show failed");
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Displayed;});
    // 新增 3D 视图：下一 tick 的 SetCommittedCurrent 会补绑定并重排三维构建。
    gate->Arm();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
    views->views.emplace("main",main);
    (void)editor.OnHostTick();
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Updating,
        "slice-only product without 3D incorrectly reported as displayed");
    gate->Release();
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Displayed;});
    int shells=0;auto* props=main->renderer->GetViewProps();props->InitTraversal();
    while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);
        if(!actor || !actor->GetVisibility() || !actor->GetMapper() || !IsRoiShellActor(actor))continue;
        auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
        if(mesh && mesh->GetNumberOfPolys()>0)++shells;}
    Require(shells>=1,"3D upgrade did not install the shell after the slice-only product");
    Require(DetachEditor(editor),"slice-only-upgrade detach failed");
    std::cout<<"slice-only-3d-upgrade: Updating while held, shell installed after release passed\n";
}

// 清草稿/开运算会 CancelDisplay 临时打断正式 ROI 的显示任务；被打断的任务必须
// 按当前读取重新入队，不能在 ROI 仍勾选时永久丢失三维结果。
void TestFormalDisplaySurvivesDraftPreemption()
{
    class Port final:public TestDataPort {
    public:
        std::shared_ptr<TaskInterleaving::Gate> gate;std::thread::id owner=std::this_thread::get_id();
        RoiReadResult GetRoi(const DataGraphSnapshot& graph,const DataRevisionRef& ref,const DataRevisionRef& source)const override{
            auto result=TestDataPort::GetRoi(graph,ref,source);
            if(result.roi)result.roi=std::make_shared<const GatedQueryRead>(result.roi,gate,owner);
            return result;}
    };
    auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();
    auto data=std::make_shared<Port>();data->gate=gate;
    vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),9*9*9,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
    views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;
    Require(editor.AttachHost(context),"preemption attach failed");
    RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;
    voxel.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{2,2,2},1},{{3,2,2},1},{{2,3,2},1},{{3,3,2},1}});
    RoiRequest request;request.metadata.name="preempted";request.definition={source,{{RoiNodeKind::Primitive,voxel}}};
    const auto saved=data->SetRoi(request);Require(saved.roi && saved.error==RoiError::None,"preemption fixture failed");
    RoiEditingRequest show;show.action=RoiEditingAction::ShowRoi;show.roi=saved.roi->revision;show.isVisible=true;
    Require(editor.SendRequest(show).error==RoiError::None && gate->WaitEntered(),"preempted display did not enter its query gate");
    // 活跃草稿 + 取消：ClearDraft 的 CancelDisplay 会临时打断上面正在准备的显示。
    RoiRequest draft;draft.definition.source=source;RoiNode node;node.primitive.shape=RoiShape::Sphere;
    node.primitive.origin={4,4,4};node.primitive.radius=2;draft.definition.nodes={node};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"preemption draft begin failed");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"preemption cancel failed");
    gate->Release();
    PumpEditor(editor,[&]{return editor.GetState().displayStatus==RoiDisplayStatus::Displayed
        && editor.GetState().visibleRois.size()==1;});
    int shells=0;auto* props=main->renderer->GetViewProps();props->InitTraversal();
    while(auto* prop=props->GetNextProp()){auto* actor=vtkActor::SafeDownCast(prop);
        if(!actor || !actor->GetVisibility() || !actor->GetMapper() || !IsRoiShellActor(actor))continue;
        auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
        if(mesh && mesh->GetNumberOfPolys()>0)++shells;}
    Require(shells>=1,"preempted formal ROI display was cancelled and never re-queued");
    Require(DetachEditor(editor),"preemption detach failed");
    std::cout<<"multi-roi-preemption: cancelled formal display re-queued shells="<<shells<<" passed\n";
}

void TestSimpleSliceSourceIntersection()
{
    using Point=RealSliceCoverage::Point;using Line=RealSliceCoverage::Line;
    for(bool transformed:{false,true}){
        auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(13,13,13);
        if(transformed){image->SetOrigin(30,-20,10);image->SetSpacing(.5,1.25,2);double direction[]{0,-1,0,1,0,0,0,0,-1};image->SetDirectionMatrix(direction);}
        image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),13*13*13,1);const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
        vtkNew<vtkMatrix4x4> grid;const auto* spacing=image->GetSpacing();const auto* origin=image->GetOrigin();const auto* direction=image->GetDirectionMatrix();for(int r=0;r<3;++r){for(int a=0;a<3;++a)grid->SetElement(r,a,direction->GetElement(r,a)*spacing[a]);grid->SetElement(r,3,origin[r]);}
        vtkNew<vtkMatrix4x4> inverse;vtkMatrix4x4::Invert(grid,inverse);vtkNew<vtkMatrix4x4> world;
        const Point worldScale=transformed?Point{-1.5,.75,2}:Point{1,1,1};for(int r=0;r<3;++r)for(int a=0;a<4;++a)world->SetElement(r,a,worldScale[r]*inverse->GetElement(r,a));
        const auto map=[&](vtkMatrix4x4* m,Point p){double a[]{p[0],p[1],p[2],1},b[4];m->MultiplyPoint(a,b);return Point{b[0]/b[3],b[1]/b[3],b[2]/b[3]};};
        auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);std::array<std::shared_ptr<View>,3> slices{std::make_shared<View>("top",HostRenderViewRole::TopDownSlice),std::make_shared<View>("front",HostRenderViewRole::FrontBackSlice),std::make_shared<View>("side",HostRenderViewRole::LeftRightSlice)};
        views->views={{"main",main},{"top",slices[0]},{"front",slices[1]},{"side",slices[2]}};for(const auto& item:views->views){item.second->source=source;std::copy_n(world->GetData(),16,item.second->matrix.begin());}
        RoiEditingHostFeature editor({{"main"},{{"main","top","front","side"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"source-intersection attach failed");
        vtkSmartPointer<vtkPolyData> frozenClosed;vtkMTimeType frozenTime=0;std::vector<Point> frozenPoints;std::vector<vtkIdType> frozenCells;
        const auto check=[&](Point center,Point half,const char* label,Point planeIndex=Point{NAN,NAN,NAN}){
            if(!std::isfinite(planeIndex[0]))planeIndex=center;const bool planeOnly=std::string(label)=="plane-only-reuse";
            const auto cursor=Point{worldScale[0]*planeIndex[0],worldScale[1]*planeIndex[1],worldScale[2]*planeIndex[2]};for(const auto& item:views->views){item.second->cursor=cursor;FeatureOverlayState state;state.cursor=cursor;state.modelToWorld=item.second->matrix;for(const auto& overlay:item.second->overlays)overlay->SetOverlayState(state);item.second->SetRenderNeeded();}
            RoiPrimitive box;box.shape=RoiShape::Box;for(int r=0;r<3;++r){box.localToSource[r*4+3]=origin[r];for(int a=0;a<3;++a){box.localToSource[r*4+a]=grid->GetElement(r,a)*half[a];box.localToSource[r*4+3]+=grid->GetElement(r,a)*center[a];}}
            if(planeOnly){}else if(!editor.GetState().hasDraft){RoiRequest draft;draft.metadata.name=label;draft.definition={source,{{RoiNodeKind::Primitive,box}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"source-intersection Begin failed");}
            else{RoiEditingRequest request;request.action=RoiEditingAction::SetDraft;request.primitive=box;request.selection=RoiSelectionMode::Replace;Require(editor.SendRequest(request).error==RoiError::None,"source-intersection SetDraft failed");}
            PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});Require(TickEditor(editor),"source-intersection actual frame failed");
            Point low{},high{};bool empty=false;for(int a=0;a<3;++a){low[a]=std::max(0.,center[a]-half[a]);high[a]=std::min(12.,center[a]+half[a]);empty|=low[a]>high[a];}
            for(int slot=0;slot<3;++slot){const int axis=2-slot,u=(axis+1)%3,v=(axis+2)%3;std::vector<Line> expected,actual;double tolerance=128*std::numeric_limits<double>::epsilon()*64;
                if(!empty && planeIndex[axis]>=low[axis] && planeIndex[axis]<=high[axis]){std::array<Point,4> p;for(int i=0;i<4;++i){p[i]=center;p[i][axis]=planeIndex[axis];p[i][u]=(i==1 || i==2)?high[u]:low[u];p[i][v]=i>=2?high[v]:low[v];}for(int i=0;i<4;++i)expected.push_back({p[i],p[(i+1)%4]});}
                auto* actors=slices[slot]->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper())if(auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)))if(poly->GetNumberOfLines()){
                    if(slot==0 && std::string(label)=="cross-source-face"){auto* cutter=vtkCutter::SafeDownCast(actor->GetMapper()->GetInputAlgorithm());Require(cutter!=nullptr,"source-intersection mapper lost its cutter");frozenClosed=vtkPolyData::SafeDownCast(cutter->GetInputDataObject(0,0));Require(frozenClosed!=nullptr,"source-intersection closed input absent");frozenTime=frozenClosed->GetMTime();for(vtkIdType i=0;i<frozenClosed->GetNumberOfPoints();++i){Point p;frozenClosed->GetPoint(i,p.data());frozenPoints.push_back(p);}vtkIdType n=0;const vtkIdType* ids=nullptr;frozenClosed->GetPolys()->InitTraversal();while(frozenClosed->GetPolys()->GetNextCell(n,ids)){frozenCells.push_back(n);frozenCells.insert(frozenCells.end(),ids,ids+n);}}
                    if(slot==0 && planeOnly){auto* cutter=vtkCutter::SafeDownCast(actor->GetMapper()->GetInputAlgorithm());Require(cutter && cutter->GetInputDataObject(0,0)==frozenClosed.GetPointer(),"plane-only update rebuilt its closed source surface");}
                    // These synthetic views contain only the ROI (no CT axes).
                    for(int r=0;r<4;++r)for(int a=0;a<4;++a)Require(actor->GetMatrix()->GetElement(r,a)==world->GetElement(r,a),"slice actor applied source/model transform more than once");
                    double inverseNorm=0,sourceMagnitude=1;for(int r=0;r<3;++r){double row=0;for(int a=0;a<3;++a)row+=std::abs(inverse->GetElement(r,a));inverseNorm=std::max(inverseNorm,row);}
                    for(vtkIdType i=0;i<poly->GetNumberOfPoints();++i){Point p;poly->GetPoint(i,p.data());double cell=0;for(double value:p){sourceMagnitude=std::max(sourceMagnitude,std::abs(value));const double ulp=poly->GetPoints()->GetDataType()==VTK_FLOAT?double(std::nextafter(float(value),INFINITY)-float(value)):std::nextafter(value,INFINITY)-value;cell+=.5*std::abs(ulp);}tolerance=std::max(tolerance,inverseNorm*(cell+128*std::numeric_limits<double>::epsilon()*sourceMagnitude));}
                    vtkIdType n=0;const vtkIdType* ids=nullptr;poly->GetLines()->InitTraversal();while(poly->GetLines()->GetNextCell(n,ids))for(vtkIdType i=1;i<n;++i){Point a,b;poly->GetPoint(ids[i-1],a.data());poly->GetPoint(ids[i],b.data());a=map(inverse,a);b=map(inverse,b);if(a!=b)actual.push_back({a,b});}
                }
                const bool equal=expected.empty()?actual.empty():RealSliceCoverage::Equivalent(actual,expected,tolerance);if(!equal)std::cerr<<"source-intersection label="<<label<<" transformed="<<transformed<<" axis="<<axis<<" actual="<<actual.size()<<" expected="<<expected.size()<<" tolerance_index="<<tolerance<<"\n";
                Require(equal,"simple slice differs from complete independent Box/source intersection boundary");
                if(!expected.empty()){auto missing=expected;missing.pop_back();Require(!RealSliceCoverage::Equivalent(actual,missing,tolerance),"source-intersection reference failed to detect a missing closing boundary");}
            }
            const auto sourcePoint=map(grid,center);Require(editor.GetState().preview->GetContains(sourcePoint)==!empty,"source-intersection public Contains disagrees with independent domain reference");
        };
        check({11.5,6,6},{2,2,2},"cross-source-face");check({11.5,6,6},{2,2,2},"plane-only-reuse",{11,5.5,6.5});check({6,6,6},{2,2,2},"fully-inside");check({15,6,6},{1,1,1},"fully-outside");check({11.5,6,6},{2,2,2},"empty-to-clipped");
        RoiPrimitive brush;brush.shape=RoiShape::Brush;brush.radius=.5;brush.path={map(grid,{6,6,6})};RoiEditingRequest complex;complex.action=RoiEditingAction::SetDraft;complex.primitive=brush;complex.selection=RoiSelectionMode::Replace;Require(editor.SendRequest(complex).error==RoiError::None,"simple/complex transition setup failed");PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});check({11.5,6,6},{2,2,2},"complex-to-simple");
        Require(frozenClosed && frozenClosed->GetMTime()==frozenTime && frozenClosed->GetNumberOfPoints()==vtkIdType(frozenPoints.size()),"cached closed source snapshot changed after plane/primitive replacement");for(vtkIdType i=0;i<frozenClosed->GetNumberOfPoints();++i){Point p;frozenClosed->GetPoint(i,p.data());Require(p==frozenPoints[std::size_t(i)],"old closed source point storage mutated");}std::vector<vtkIdType> afterCells;vtkIdType n=0;const vtkIdType* ids=nullptr;frozenClosed->GetPolys()->InitTraversal();while(frozenClosed->GetPolys()->GetNextCell(n,ids)){afterCells.push_back(n);afterCells.insert(afterCells.end(),ids,ids+n);}Require(afterCells==frozenCells,"old closed source connectivity mutated");
        std::cout<<"source-slice-case transformed="<<transformed<<" source_origin="<<origin[0]<<","<<origin[1]<<","<<origin[2]<<" spacing="<<spacing[0]<<","<<spacing[1]<<","<<spacing[2]<<" world_scale="<<worldScale[0]<<","<<worldScale[1]<<","<<worldScale[2]<<" closed_input_points="<<frozenPoints.size()<<" frozen_surface_unchanged=1 plane_only_reused=1\n";
        Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None && DetachEditor(editor),"source-intersection cleanup failed");Require(!GetReaderHeld(*data,scope,"roi-display-reader") && !GetReaderHeld(*data,scope,"roi-draft-reader"),"source-intersection retained reader");
    }
    std::cout<<"simple-slice-source-intersection: independent closed Box/source boundaries, inside/outside, affine domain/reflected model, Empty/complex reconnect and reader retirement passed\n";
}

// Hold a real Contour preparation read while the owner replaces its public draft.
// The replacement is a spatially disjoint box, so stale geometry is observable.
void TestContourDraftReplacement()
{
    for(bool queuedOldGeometry:{false,true}){
    class Port final : public TestDataPort {
    public:
        std::shared_ptr<TaskInterleaving::Gate> gate=std::make_shared<TaskInterleaving::Gate>();
        std::thread::id owner=std::this_thread::get_id();
        bool holdDefinition=true;mutable std::weak_ptr<const RoiReadView> oldRead;
        RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition)const override {
            auto result=TestDataPort::GetRoiPreview(graph,definition);
            if(result.roi && definition.nodes.size()==1 && definition.nodes[0].primitive.shape==RoiShape::Contour){
                result.roi=std::make_shared<const GatedQueryRead>(result.roi,gate,owner,std::function<void()>{},false,holdDefinition);oldRead=result.roi;
            }
            return result;
        }
    };
    auto data=std::make_shared<Port>();data->holdDefinition=!queuedOldGeometry;data->gate->Arm();
    vtkNew<vtkImageData> image;image->SetDimensions(13,13,13);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),13*13*13,1);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    auto* camera=main->renderer->GetActiveCamera();camera->SetPosition(18,-12,18);camera->SetFocalPoint(6,6,6);camera->SetClippingRange(.1,100);
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});
    TaskInterleaving::ReleaseOnExit release(data->gate);
    auto host=std::make_shared<Controller>();if(queuedOldGeometry)host->workGate=data->gate;
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;Require(editor.AttachHost(context),"Contour replacement attach failed");
    RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.localToSource[11]=6;contour.depth={-2,2};
    contour.contours={{{-2,-2},{2,-2},{2,2},{-2,2}}};
    RoiRequest draft;draft.definition={source,{{RoiNodeKind::Primitive,contour}}};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"Contour replacement Begin failed");
    Require(data->gate->WaitEntered(),"real Contour worker did not reach the selected definition/batch-publication gate");
    if(queuedOldGeometry)Require(host->workerSignals>0,"old Contour did not publish a real geometry batch before replacement");
    const auto oldRevision=editor.GetState().previewRevision;
    RoiPrimitive box;box.shape=RoiShape::Box;box.localToSource={1,0,0,8,0,1,0,8,0,0,1,8,0,0,0,1};
    RoiEditingRequest change;change.action=RoiEditingAction::SetDraft;change.primitive=box;change.selection=RoiSelectionMode::Replace;
    RoiReadSnapshot replacement;std::uint64_t revision=0;
    const auto observation=TaskInterleaving::ObserveOwnerCall(data->gate,[&]{
        Require(editor.SendRequest(change).error==RoiError::None,"public SetDraft rejected replacement while old Contour was preparing");
        replacement=editor.GetState().preview;revision=editor.GetState().previewRevision;
        Require(data->gate->GetIsHeld() && !data->oldRead.expired() && GetReaderHeld(*data,scope,"roi-display-reader"),"old Contour input retired before its blocked read returned");
        Require(replacement && revision>oldRevision && replacement->GetDefinition().nodes[0].primitive.shape==RoiShape::Box
            && replacement->GetContains({8,8,8}) && !replacement->GetContains({1,1,6}),"SetDraft did not publish the distinct current box definition/preview");
    });
    Require(observation.returnedWhileHeld,"SetDraft waited for the blocked Contour worker");
    PumpEditor(editor,[&]{return data->oldRead.expired() && editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    for(int i=0;i<4;++i)Require(TickEditor(editor),"replacement stabilization tick failed");
    Require(editor.GetState().preview==replacement && editor.GetState().previewRevision==revision
        && editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"late Contour result replaced the current preview or display status");
    vtkNew<vtkPropCollection> nativeActors;
    auto* props=main->renderer->GetViewProps();
    props->InitTraversal();
    while(auto* prop=props->GetNextProp())
        if(auto* gizmo=vtkBoxRepresentation::SafeDownCast(prop))gizmo->GetActors(nativeActors);
    unsigned points=0;auto* actors=main->renderer->GetActors();actors->InitTraversal();
    while(auto* actor=actors->GetNextActor())if(!nativeActors->IsItemPresent(actor)
        && !IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper())
        if(auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0)))
            for(vtkIdType i=0;i<mesh->GetNumberOfPoints();++i){double p[3];mesh->GetPoint(i,p);++points;
                for(int axis=0;axis<3;++axis)Require(p[axis]>=7-1e-10 && p[axis]<=9+1e-10,"late Contour geometry survived in the disjoint replacement display");}
    Require(points>=8,"replacement box did not install actual visible geometry");
    replacement.reset();Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"replacement Cancel failed");
    Require(DetachEditor(editor) && data->oldRead.expired() && !GetReaderHeld(*data,scope,"roi-display-reader")
        && !GetReaderHeld(*data,scope,"roi-draft-reader") && main->overlays.empty(),"Contour replacement final readers/overlay did not retire");
    std::cout<<"contour-draft-replacement: owner_returned_while_held="<<observation.returnedWhileHeld
        <<" queued_old_geometry="<<queuedOldGeometry<<" old_revision="<<oldRevision<<" current_revision="<<revision<<" box_points="<<points<<" old_read_expired=1 final_readers=0 passed\n";
    }
}

class GatedDisplayPort final : public TestDataPort {
public:
    GatedDisplayPort(std::shared_ptr<TaskInterleaving::Gate> value,std::thread::id owner):gate(std::move(value)),ownerThread(owner){}
    RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition)const override
    {
        auto result=TestDataPort::GetRoiPreview(graph,definition);
        if(result.roi)result.roi=std::make_shared<const GatedQueryRead>(result.roi,gate,ownerThread);
        return result;
    }
    std::shared_ptr<TaskInterleaving::Gate> gate;std::thread::id ownerThread;
};

void TestOwnerDisplayWait(bool detach)
{
    auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();
    auto data=std::make_shared<GatedDisplayPort>(gate,std::this_thread::get_id());
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
    TaskInterleaving::ReleaseOnExit release(gate);
    auto host=std::make_shared<Controller>();
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context),"display wait attach failed");
    RoiPrimitive voxel;voxel.shape=RoiShape::VoxelSet;voxel.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{2,2,2},1}});
    // SourceDomain 单独定义会走线1解析显示，不再进入逐体素的 read->GetQuery()/GetContains；
    // SourceDomain ∩ VoxelSet 既非解析定义、又绕开单节点 VoxelSet 快路与轮廓专用分支，
    // 保留原有“worker 卡在显示查询门闩上”的语义。
    RoiRequest draft;draft.definition={source,{{RoiNodeKind::SourceDomain},{RoiNodeKind::Primitive,voxel},{RoiNodeKind::Intersection,{},0,1}}};
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"display wait draft failed");
    Require(gate->WaitEntered(),"display worker did not enter the query gate");
    const auto owner=std::this_thread::get_id();RoiError error=RoiError::Unavailable;bool detached=false;
    const auto observation=TaskInterleaving::ObserveOwnerCall(gate,[&]{
        Require(std::this_thread::get_id()==owner,"display owner call changed threads");
        if(detach){
            detached=editor->DetachHost();
            Require(!detached && editor->GetState().isAttached && !editor->GetState().hasDraft,"blocked display detach falsely completed");
            Require(!editor->DetachHost() && host->detachCalls==0,"display detach retry released the input binding early");
            Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::Unavailable,"detaching display admitted a new request");
        }else{
            error=editor->SendRequest({RoiEditingAction::Cancel}).error;
            Require(!editor->GetState().hasDraft && !editor->GetState().preview && main->overlays.empty(),"display cancel retained its visible draft");
        }
        Require(GetReaderHeld(*data,scope,"roi-display-reader"),"blocked display lost its source reader lease");
    });
    if(!detach){
        Require(error==RoiError::None,"display cancel failed");
        // 没有草稿时也必须回收旧显示，后续编辑不能被旧 future 永久占住。
        PumpEditor(*editor,[&]{return !GetReaderHeld(*data,scope,"roi-display-reader");});
        Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"display cancellation prevented a later draft");
        PumpEditor(*editor,[&]{return editor->GetState().displayStatus!=RoiDisplayStatus::Updating;});
        Require(editor->GetState().displayStatus==RoiDisplayStatus::Displayed,"replacement display did not finish");
        Require(editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"replacement display cancel failed");
    }else{
        Require(!detached,"display detach reported success while the worker was blocked");
        PumpEditor(*editor,[&]{return !GetReaderHeld(*data,scope,"roi-display-reader");});
        host->detachFailures=1;
        Require(!editor->DetachHost() && editor->GetState().isAttached && bool(host->binding.onAction),"failed input detach was reported as completed");
        Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::Unavailable,"input-detach retry admitted requests");
    }
    Require(DetachEditor(*editor) && editor->DetachHost() && !host->binding.onAction,"display detach retry failed");
    Require(!GetReaderHeld(*data,scope,"roi-display-reader") && !GetReaderHeld(*data,scope,"roi-draft-reader"),"display completion retained its input leases");
    std::cout<<(detach?"detach-display-wait":"cancel-display-wait")<<" elapsed_ms="<<observation.elapsedMs
        <<" returned_while_held="<<observation.returnedWhileHeld<<'\n';
    Require(observation.returnedWhileHeld,detach
        ?"DetachHost waited for a blocked display on the owner thread"
        :"Cancel waited for a blocked display on the owner thread");
}

void TestOwnerNotificationWait()
{
    auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto scope=data->CreateDataEntityId();const auto source=SetScopedImage(*data,image,scope);
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    auto host=std::make_shared<Controller>();host->workGate=gate;
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
    TaskInterleaving::ReleaseOnExit release(gate);
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context),"notification wait attach failed");
    RoiRequest draft;draft.definition={source,{{RoiNodeKind::SourceDomain}}};
    // 先使用解析球体，避免显示任务先进入通知门闩。
    draft.definition.nodes.front().kind=RoiNodeKind::Primitive;
    draft.definition.nodes.front().primitive.shape=RoiShape::Sphere;
    draft.definition.nodes.front().primitive.origin={2,2,2};draft.definition.nodes.front().primitive.radius=1;
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"notification wait draft failed");
    RoiEditingRequest start;start.action=RoiEditingAction::BeginOperation;start.operation=RoiOperationRequest{};
    start.operation->params=RoiInvertParams{};
    Require(editor->SendOperationAsync(*start.operation,true).status==RoiEditingAdmissionStatus::Accepted && gate->WaitEntered(),"operation did not reach the terminal notification");
    const auto observation=TaskInterleaving::ObserveOwnerCall(gate,[&]{
        Require(!editor->DetachHost() && editor->GetState().isAttached,"notification-in-flight detach falsely completed");
        (void)editor->OnHostTick();
        Require(GetReaderHeld(*data,scope,"roi-operation-reader"),"notification-in-flight task released its reader early");
    });
    Require(observation.returnedWhileHeld,"owner joined a thread still sending its completion notification");
    Require(DetachEditor(*editor) && !GetReaderHeld(*data,scope,"roi-operation-reader"),"notification completion could not be reaped on retry");
}

void TestOperationNotificationLifetime()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
    auto host=std::make_shared<Controller>();const auto signals=host->signals;const std::weak_ptr<Controller> weakHost=host;
    {
        HostFeatureContext context;context.data=data;context.views=views;context.host=host;
        Require(editor->AttachHost(context),"notification lifetime attach failed");
    }
    host.reset(); // 挂载参数只是临时上下文，不能承担异步任务的通知端口寿命。
    RoiRequest draft;draft.metadata.name="通知生命周期";draft.definition.source=source;
    RoiNode node;node.primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};draft.definition.nodes={node};
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"notification draft failed");
    RoiEditingRequest start;start.action=RoiEditingAction::BeginOperation;start.operation=RoiOperationRequest{};
    start.operation->params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};
    Require(editor->SendOperationAsync(*start.operation,true).status==RoiEditingAdmissionStatus::Accepted,"notification operation was not deferred");
    unsigned consumed=0;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(editor->GetState().isComputing && std::chrono::steady_clock::now()<deadline) {
        const auto available=signals->load();
        if(available!=consumed){consumed=available;Require(editor->OnHostTick(),"notified owner update failed");}
        else std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(consumed && !editor->GetState().isComputing && editor->GetState().error==RoiError::None,
        "operation lost its work notification after the attachment context was released");
    Require(DetachEditor(*editor) && weakHost.expired(),"notification port survived worker detach");
}
void TestDrawingAndLatestOperation()
{
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D),slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);
    main->source=slice->source=source;views->views={{"main",main},{"slice",slice}};auto host=std::make_shared<Controller>();
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main","slice"},{}}});HostFeatureContext context;context.data=data;context.views=views;context.host=host;Require(editor->AttachHost(context) && bool(host->binding.onAction),"drawing input was not registered");
    RoiRequest draft;draft.metadata.name="old";draft.definition.source=source;RoiNode node;node.primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};draft.definition.nodes={node};Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"drawing draft failed");
    slice->cursor={0,0,2};
    FeatureOverlayState overlay;overlay.cursor=slice->cursor;for(auto& item:slice->overlays)item->SetOverlayState(overlay);
    slice->renderer->GetActiveCamera()->SetPosition(2,2,10);slice->renderer->GetActiveCamera()->SetFocalPoint(2,2,2);slice->renderer->GetActiveCamera()->ParallelProjectionOn();slice->renderer->GetActiveCamera()->SetParallelScale(3);
    const auto display=[&](double x,double y){slice->renderer->SetWorldPoint(x,y,2,1);slice->renderer->WorldToDisplay();const auto* p=slice->renderer->GetDisplayPoint();return std::array<int,2>{int(std::lround(p[0])),int(std::lround(p[1]))};};
    RoiEditingRequest drawing;drawing.action=RoiEditingAction::BeginDrawing;drawing.drawing=RoiDrawingMode::SliceRectangle;Require(editor->SendRequest(drawing).error==RoiError::None,"rectangle tool failed");
    const auto first=display(1.2,1.2),last=display(2.8,2.8);InteractionEvent event;event.viewId="slice";event.x=first[0];event.y=first[1];event.eventKind=InteractionEventKind::PrimaryPress;
    slice->window->SetSize(0, 128);
    Require(!host->binding.onAction("roi.draw",event,{}).isHandled && !editor->GetState().isDragging,
        "zero viewport must reject a new rectangle gesture");
    slice->window->SetSize(128, 128);
    slice->matrix[0] = 0.0;
    Require(!host->binding.onAction("roi.draw",event,{}).isHandled && !editor->GetState().isDragging,
        "singular source transform must reject a new rectangle gesture");
    slice->matrix = roiIdentityMatrix;
    Require(host->binding.onAction("roi.draw",event,{}).isHandled,"rectangle press not captured");
    event.x=last[0];event.y=last[1];event.eventKind=InteractionEventKind::PointerMove;Require(host->binding.onAction("roi.draw",event,{}).isSucceeded,"rectangle update failed");event.eventKind=InteractionEventKind::PrimaryRelease;Require(host->binding.onAction("roi.draw",event,{}).isSucceeded,"rectangle release failed");
    Require(editor->GetState().preview->GetContains({2,2,2}) && !editor->GetState().preview->GetContains({3,3,2}) && editor->GetState().undoCount==1,"slice rectangle ignored its plane or applied baseline");
    Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None && editor->GetState().preview->GetContains({2.9,2.9,2}),"gesture undo did not restore the prior region");
    Require(editor->SendRequest({RoiEditingAction::Redo}).error==RoiError::None && !editor->GetState().preview->GetContains({2.9,2.9,2}),"gesture redo failed");
    RoiOperationRequest operation;operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};RoiEditingRequest start;start.action=RoiEditingAction::BeginOperation;start.operation=operation;Require(editor->SendOperationAsync(*start.operation,true).status==RoiEditingAdmissionStatus::Accepted,"operation was not deferred");
    operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,0,RoiRadiusUnit::Voxels};start.action=RoiEditingAction::SetOperation;start.operation=operation;Require(editor->SendOperationAsync(*start.operation,false).status==RoiEditingAdmissionStatus::Accepted,"latest operation was not queued");
    RoiEditingRequest metadata;metadata.action=RoiEditingAction::SetMetadata;metadata.draft=draft;metadata.draft->metadata.name="计算期间修改的名称";Require(editor->SendRequest(metadata).error==RoiError::None,"metadata update during calculation failed");
    Require(editor->SendRequestAsync({RoiEditingAction::Commit},{}).status==RoiEditingAdmissionStatus::Accepted,"commit was not deferred while the candidate was preparing");
    const auto before=data->GetDataGraph().commitId;
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(editor->GetState().isComputing && std::chrono::steady_clock::now()<until){editor->OnHostTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    Require(!editor->GetState().isComputing && !editor->GetState().isSaving,"latest operation candidate did not settle");
    // The accepted Pending commit publishes the sealed latest candidate once,
    // at the settlement point, with the metadata updated during calculation.
    const auto descriptors=RoiService::GetDescriptors(data->GetDataGraph());Require(!editor->GetState().hasDraft && descriptors.size()==1 && descriptors.front().metadata.name=="计算期间修改的名称" && data->GetDataGraph().commitId==before+1,"deferred save used a stale candidate/name or published more than once");
    const auto read=data->GetRoi(data->GetDataGraph(),descriptors.front().revision,source);Require(read.roi->GetContains({2,2,2}) && !read.roi->GetContains({1,2,2}),"late dilation overwrote the latest zero-radius candidate");
    Require(editor->SendRequest({RoiEditingAction::Commit}).error!=RoiError::None && data->GetDataGraph().commitId==before+1,"a second commit republished the sealed draft");
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"failed-operation draft did not start");operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,-1,RoiRadiusUnit::Voxels};start.action=RoiEditingAction::BeginOperation;start.operation=operation;Require(editor->SendOperationAsync(*start.operation,true).status==RoiEditingAdmissionStatus::Accepted,"invalid-parameter operation not admitted");Require(editor->SendRequestAsync({RoiEditingAction::Commit},{}).status==RoiEditingAdmissionStatus::Accepted,"failed-operation commit was not deferred");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(editor->GetState().isComputing && std::chrono::steady_clock::now()<deadline){editor->OnHostTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    Require(!editor->GetState().isSaving && editor->GetState().hasDraft && editor->GetState().error==RoiError::InvalidRequest && data->GetDataGraph().commitId==before+1,"invalid geometry left save waiting or changed formal data");
    Require(editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"failed draft cancellation failed");
    RoiRequest contour;contour.metadata.name="curve";contour.definition.source=source;RoiNode curve;curve.primitive.shape=RoiShape::Contour;curve.primitive.localToSource[3]=2;curve.primitive.localToSource[7]=2;curve.primitive.localToSource[11]=2;curve.primitive.contours={{{-.5,-.5},{.5,-.5},{0,.5}}};contour.definition.nodes={curve};
    Require(editor->SendRequest({RoiEditingAction::Begin,contour}).error==RoiError::None,"control point draft failed");drawing.drawing=RoiDrawingMode::EditControlPoint;Require(editor->SendRequest(drawing).error==RoiError::None,"control point editing was not enabled");
    const auto control=display(2.5,1.5),moved=display(2.8,1.5);event.x=control[0];event.y=control[1];event.eventKind=InteractionEventKind::PrimaryPress;Require(host->binding.onAction("roi.draw",event,{}).isHandled,"control point was not hit");event.x=moved[0];event.y=moved[1];event.eventKind=InteractionEventKind::PointerMove;Require(host->binding.onAction("roi.draw",event,{}).isSucceeded,"control point move failed");event.eventKind=InteractionEventKind::PrimaryRelease;Require(host->binding.onAction("roi.draw",event,{}).isSucceeded,"control point release failed");
    Require(editor->GetState().draft->nodes[0].primitive.contours[0][1][0]>.7,"control point movement changed another selection");Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None && editor->GetState().tool->contours[0][1][0]==.5,"control point undo left stale handles");
    Require(DetachEditor(*editor) && !host->binding.onAction && main->overlays.empty() && slice->overlays.empty(),"drawing/worker detach leaked resources");
}

void WaitOperation(RoiEditingHostFeature& editor){
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(editor.GetState().isComputing && std::chrono::steady_clock::now()<deadline){Require(TickEditor(editor),"operation tick failed");std::this_thread::yield();}
    Require(!editor.GetState().isComputing,"operation did not finish");
}
void TestOutputIdentityAndDisplay(){
    class HistoryData final : public TestDataPort {
    public:
        bool rejectsPreview = false;
        RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph, const RoiDefinition& definition) const override {
            if (rejectsPreview) {
                RoiReadResult result;
                result.error = RoiError::Unavailable;
                return result;
            }
            return TestDataPort::GetRoiPreview(graph, definition);
        }
    };
    auto data=std::make_shared<HistoryData>();vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"identity editor attach failed");
    const auto make=[&]{RoiRequest request;request.metadata.name="A";RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={2,2,2};sphere.radius=.4;request.definition={source,{{RoiNodeKind::Primitive,sphere}}};const auto result=data->SetRoi(request);Require(result.roi.has_value(),"formal identity fixture failed");return *result.roi;};
    const auto edit=[&](const RoiDescriptor& roi){RoiRequest request;request.action=RoiAction::SetGeometry;request.definition=roi.definition;request.expectedRoi=roi.revision;request.metadata=roi.metadata;Require(editor.SendRequest({RoiEditingAction::Begin,request}).error==RoiError::None,"identity draft failed");};
    const auto start=[&](RoiOutputMode output){RoiEditingRequest operation;operation.action=RoiEditingAction::BeginOperation;RoiOperationRequest request;request.output=output;request.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};operation.operation=request;Require(editor.SendOperationAsync(*operation.operation,true).status==RoiEditingAdmissionStatus::Accepted,"identity operation not admitted");WaitOperation(editor);Require(editor.GetState().error==RoiError::None,"identity operation failed");};
    for (const bool constraintsOnly : {false,true}) {
        const auto original=make();
        auto replacement=original;
        auto& node=replacement.definition.nodes.front();
        if (constraintsOnly) {
            RoiDomainConstraint domain;
            domain.extent={0,1,0,4,0,4};
            domain.contentDigest=RoiEvaluator::GetDomainDigest(domain);
            node.domainConstraints.push_back(std::move(domain));
        } else node.primitive.origin={3,2,2};
        edit(replacement);
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});
        Require(saved.error==RoiError::None && saved.roi
            && saved.roi->revision.entityId==original.revision.entityId
            && saved.roi->revision!=original.revision,"edit baseline suppressed geometry save");
        const auto current=data->GetRoi(data->GetDataGraph(),saved.roi->revision,source);
        Require(current.roi && !current.roi->GetContains({2,2,2})
            && current.roi->GetContains({3,2,2})==!constraintsOnly,"saved ROI discarded the supplied geometry or domain");
    }
    for(const auto output:{RoiOutputMode::CreateNew,RoiOutputMode::UpdateTarget})for(bool applied:{false,true}){
        const auto original=make();edit(original);start(output);const auto before=data->GetDataGraph().commitId;
        if(applied)Require(editor.SendRequest({RoiEditingAction::ApplyOperation}).error==RoiError::None && data->GetDataGraph().commitId==before,"apply published formal data");
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.error==RoiError::None && saved.roi,"identity save failed");
        Require((saved.roi->revision.entityId==original.revision.entityId)==(output==RoiOutputMode::UpdateTarget),"apply changed new/update output identity");
        const auto read=data->GetRoi(data->GetDataGraph(),saved.roi->revision,source);Require(read.roi && read.roi->GetContains({3,2,2}) && !read.roi->GetContains({4,2,2}),"save did not publish the dilation candidate");
        const auto old=data->GetRoi(data->GetDataGraph(),original.revision,source);Require(old.roi && !old.roi->GetContains({3,2,2}),"formal input revision was mutated");
    }
    for(const auto output:{RoiOutputMode::CreateNew,RoiOutputMode::UpdateTarget}){
        const auto original=make();edit(original);start(output);RoiEditingRequest save;save.action=RoiEditingAction::Commit;save.output=output==RoiOutputMode::CreateNew?RoiOutputMode::UpdateTarget:RoiOutputMode::CreateNew;
        const auto result=editor.SendRequest(save);Require(result.roi && (result.roi->revision.entityId==original.revision.entityId)==(*save.output==RoiOutputMode::UpdateTarget),"commit-time output mode was ignored");
    }
    {
        const auto original=make();edit(original);start(RoiOutputMode::UpdateTarget);
        RoiEditingRequest invalid;invalid.action=RoiEditingAction::SetDraft;invalid.primitive=original.definition.nodes.front().primitive;invalid.primitive->radius=-1;invalid.selection=RoiSelectionMode::Replace;invalid.output=RoiOutputMode::CreateNew;
        Require(editor.SendRequest(invalid).error==RoiError::InvalidGeometry && editor.GetState().output==RoiOutputMode::UpdateTarget,"failed draft changed output identity");
        invalid.action=RoiEditingAction::Commit;invalid.primitive.reset();invalid.selection.reset();RoiRequest metadata;invalid.draft=metadata;
        Require(editor.SendRequest(invalid).error==RoiError::InvalidRequest && editor.GetState().output==RoiOutputMode::UpdateTarget,"invalid commit metadata changed output identity");
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.roi && saved.roi->revision.entityId==original.revision.entityId,"failed request contaminated the retry target");
    }
    const auto original=make();edit(original);start(RoiOutputMode::CreateNew);Require(editor.SendRequest({RoiEditingAction::ApplyOperation}).error==RoiError::None,"new-mode apply failed");
    RoiEditingRequest subtract;subtract.action=RoiEditingAction::SetDraft;subtract.primitive=original.definition.nodes.front().primitive;subtract.selection=RoiSelectionMode::Subtract;
    subtract.selection=RoiSelectionMode::Intersect;Require(editor.SendRequest(subtract).error==RoiError::None && editor.GetState().preview->GetContains({2,2,2}) && !editor.GetState().preview->GetContains({3,2,2}),"selection-only intersection used stale geometry");
    subtract.selection=RoiSelectionMode::Add;Require(editor.SendRequest(subtract).error==RoiError::None && editor.GetState().preview->GetContains({3,2,2}),"selection-only addition used stale geometry");
    subtract.selection=RoiSelectionMode::Subtract;
    Require(editor.SendRequest(subtract).error==RoiError::None && editor.SendRequest({RoiEditingAction::ApplySelection}).error==RoiError::None,"edit after apply failed");
    const auto beforeUndo = editor.GetState();
    data->rejectsPreview = true;
    Require(editor.SendRequest({RoiEditingAction::Undo}).error == RoiError::Unavailable,
        "history preview failure rejects Undo");
    const auto afterUndo = editor.GetState();
    Require(afterUndo.preview == beforeUndo.preview && afterUndo.previewRevision == beforeUndo.previewRevision &&
        afterUndo.undoCount == beforeUndo.undoCount && afterUndo.redoCount == beforeUndo.redoCount,
        "history preview failure preserves edit state and both stacks");
    data->rejectsPreview = false;
    Require(editor.SendRequest({RoiEditingAction::Undo}).error==RoiError::None && editor.GetState().output==RoiOutputMode::CreateNew && editor.GetState().preview->GetContains({2,2,2}),"undo lost the complete accepted edit state");
    Require(editor.SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::InvalidRequest && editor.GetState().preview->GetContains({2,2,2}),"undo revived an already applied operation");
    Require(editor.SendRequest({RoiEditingAction::Redo}).error==RoiError::None && !editor.GetState().preview->GetContains({2,2,2}),"redo lost the subtraction");
    Require(editor.SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::InvalidRequest && !editor.GetState().preview->GetContains({2,2,2}),"cancel of an applied operation restored an obsolete edit state");
    const auto edited=editor.SendRequest({RoiEditingAction::Commit});Require(edited.roi && edited.roi->revision.entityId!=original.revision.entityId && edited.roi->definition.nodes.back().kind==RoiNodeKind::Difference,"continued edit returned to the original update target");
    const auto formal=data->GetData(data->GetDataGraph(),edited.roi->revision);Require(formal && formal->provenance && formal->provenance->operationId=="morphology" && std::any_of(formal->inputs.begin(),formal->inputs.end(),[&](const auto& input){return input.source==original.revision;}),"accepted operation provenance was dropped by editing");
    edit(make());main->matrix[15]=0;RoiEditingRequest change;change.action=RoiEditingAction::SetDraft;change.primitive=original.definition.nodes.front().primitive;change.primitive->radius=.3;
    Require(editor.SendRequest(change).error==RoiError::None && editor.GetState().displayStatus==RoiDisplayStatus::Failed && editor.GetState().preview->GetContains({2,2,2}),"display failure invalidated a valid draft");
    Require(TickEditor(editor) && editor.GetState().hasDraft && editor.GetState().displayStatus==RoiDisplayStatus::Failed,"host tick discarded a draft after projection failure");
    const auto saved=editor.SendRequest({RoiEditingAction::Commit});Require(saved.error==RoiError::None && saved.roi && saved.roi->definition.nodes.front().primitive.radius==.3,"display projection failure blocked valid saving");main->matrix=roiIdentityMatrix;
    edit(make());main->matrix[15]=0;Require(TickEditor(editor) && editor.GetState().hasDraft && editor.GetState().displayStatus==RoiDisplayStatus::Failed,"late projection failure retained a misleading display status");
    main->matrix=roiIdentityMatrix;Require(TickEditor(editor) && editor.GetState().displayStatus==RoiDisplayStatus::Displayed,"valid projection did not restore the current display");Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"projection recovery cancel failed");
    RoiRequest tiny;tiny.metadata.name="subvoxel analytic region";RoiPrimitive small;small.shape=RoiShape::Sphere;small.origin={1.25,1.25,1.25};small.radius=.05;
    tiny.definition={source,{{RoiNodeKind::Primitive,small},{RoiNodeKind::Primitive,small},{RoiNodeKind::Union,{},0,1}}};
    Require(editor.SendRequest({RoiEditingAction::Begin,tiny}).error==RoiError::None,"subvoxel analytic draft failed");const auto tinyDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(editor.GetState().displayStatus==RoiDisplayStatus::Updating && std::chrono::steady_clock::now()<tinyDeadline){TickEditor(editor);std::this_thread::yield();}
    // Stage-15 起亚体素解析区域用解析浅壳显示，不再因无法体素采样而报失败；
    // 但非空成员不得被显示状态改报为 Empty。
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && editor.GetState().preview->GetContains(small.origin)
        && VisibleRoiShellActor(main)!=nullptr,"subvoxel analytic geometry was not displayed as an analytic shell");
    Require(editor.SendRequest({RoiEditingAction::Commit}).error==RoiError::None,"subvoxel analytic display prevented valid saving");
    RoiRequest empty;empty.metadata.name="empty";empty.definition={source,{{RoiNodeKind::Empty}}};Require(editor.SendRequest({RoiEditingAction::Begin,empty}).error==RoiError::None,"empty draft failed");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(editor.GetState().displayStatus==RoiDisplayStatus::Updating && std::chrono::steady_clock::now()<deadline){TickEditor(editor);std::this_thread::yield();}
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Empty && editor.GetState().displayError==RoiError::None,"real empty region was confused with a display failure");Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"empty draft cancel failed");
    for(const auto shape:{RoiShape::HalfSpace,RoiShape::Brush}){
        RoiRequest draft;draft.metadata.name="参数同步";RoiPrimitive primitive;primitive.shape=shape;
        if(shape==RoiShape::HalfSpace){primitive.origin={2,2,2};primitive.normal={1,0,0};}
        else{primitive.path={{2,2,2}};primitive.radius=1.1;primitive.localToSource[11]=2;primitive.depth={-.2,.2};}
        draft.definition={source,{{RoiNodeKind::Primitive,primitive}}};Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"parameter draft failed");
        RoiEditingRequest edit;edit.action=RoiEditingAction::SetDraft;edit.primitive=primitive;
        if(shape==RoiShape::HalfSpace)edit.primitive->normal={-1,0,0};else edit.primitive->height=1;
        Require(editor.SendRequest(edit).error==RoiError::None,"single-field parameter update failed");
        const auto point=shape==RoiShape::HalfSpace?std::array<double,3>{3,2,2}:std::array<double,3>{2,2,3};Require(!editor.GetState().preview->GetContains(point) && editor.GetState().preview->GetContains({2,2,2}),"normal/brush mode update did not reach preview");
        const auto saved=editor.SendRequest({RoiEditingAction::Commit});const auto read=saved.roi?data->GetRoi(data->GetDataGraph(),saved.roi->revision,source):RoiReadResult{};
        Require(read.roi && !read.roi->GetContains(point) && read.roi->GetContains({2,2,2}),"normal/brush mode save differs from preview");
    }
    edit(make());start(RoiOutputMode::CreateNew);RoiEditingRequest next;next.action=RoiEditingAction::SetOperation;RoiOperationRequest operation;operation.output=RoiOutputMode::CreateNew;operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,2,RoiRadiusUnit::Voxels};next.operation=operation;
    Require(editor.SendOperationAsync(*next.operation,false).status==RoiEditingAdmissionStatus::Accepted && editor.SendRequestAsync({RoiEditingAction::Commit},{}).status==RoiEditingAdmissionStatus::Accepted,"versioned commit was not deferred while the candidate was preparing");
    const auto before=data->GetDataGraph().commitId;operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,0,RoiRadiusUnit::Voxels};next.operation=operation;Require(editor.SendOperationAsync(*next.operation,false).status==RoiEditingAdmissionStatus::Accepted,"superseding operation failed");WaitOperation(editor);
    Require(editor.GetState().hasDraft && !editor.GetState().isSaving && data->GetDataGraph().commitId==before,"old pending save committed newer parameters");
    Require(DetachEditor(editor) && main->overlays.empty(),"identity editor leaked display resources");
}
void TestAppliedSplit(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);const auto source=data->SetPrimaryImage(image)->data->self;
    RoiRequest input;input.metadata.name="split";RoiPrimitive primitive;primitive.shape=RoiShape::VoxelSet;primitive.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{1,1,1},1},{{3,3,3},1}});input.definition={source,{{RoiNodeKind::Primitive,primitive}}};const auto original=data->SetRoi(input);Require(original.roi.has_value(),"split editor fixture failed");
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;views->views={{"main",main}};RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"split editor attach failed");
    input.action=RoiAction::SetGeometry;input.expectedRoi=original.roi->revision;Require(editor.SendRequest({RoiEditingAction::Begin,input}).error==RoiError::None,"split editor begin failed");RoiEditingRequest request;request.action=RoiEditingAction::BeginOperation;RoiOperationRequest operation;RoiComponentParams params;params.operation=RoiComponentOperation::Split;operation.params=params;request.operation=operation;Require(editor.SendOperationAsync(*request.operation,true).status==RoiEditingAdmissionStatus::Accepted,"split preview failed");WaitOperation(editor);
    Require(editor.SendRequest({RoiEditingAction::ApplyOperation}).error==RoiError::None && editor.GetState().operation.rois.size()==2,"apply discarded the split output batch");
    Require(editor.SendRequest({RoiEditingAction::Undo}).error==RoiError::None && editor.SendRequest({RoiEditingAction::Redo}).error==RoiError::None && editor.GetState().operation.rois.size()==2,"split history lost the applied batch");
    Require(editor.SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::InvalidRequest && editor.GetState().operation.rois.size()==2,"redo revived an applied split parameter preview");
    request.action=RoiEditingAction::SetOperation;
    const auto before=data->GetDataGraph().commitId;
    const auto syncRejected=editor.SendRequest(request);
    const auto asyncRejected=editor.SendOperationAsync(*request.operation,false);
    Require(syncRejected.error==RoiError::InvalidRequest
        && asyncRejected.status==RoiEditingAdmissionStatus::Rejected
        && asyncRejected.rejectionError==RoiError::InvalidRequest
        && editor.GetState().operation.rois.size()==2
        && data->GetDataGraph().commitId==before,
        "applied split still accepted old preview parameter changes");
    Require(editor.SendRequest({RoiEditingAction::Commit}).error==RoiError::None && data->GetDataGraph().commitId==before+1 && RoiService::GetDescriptors(data->GetDataGraph()).size()==3,"applied split was saved as one union");Require(DetachEditor(editor),"split editor detach failed");
}

void TestChunkedDisplay(bool throwOnWork=false){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(34,4,4);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),34*4*4,1);const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D),slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);main->source=slice->source=source;views->views={{"main",main},{"slice",slice}};
    auto host=std::make_shared<Controller>();host->throwOnWork=throwOnWork;
    RoiEditingHostFeature editor({{"main"},{{"main","slice"},{}}});HostFeatureContext context;context.data=data;context.views=views;if(throwOnWork)context.host=host;Require(editor.AttachHost(context),"block display attach failed");
    std::vector<RoiVoxel> voxels;for(int x=1;x<=32;++x)for(int y=1;y<=2;++y)for(int z=1;z<=2;++z)voxels.push_back({{x,y,z},1});
    RoiRequest draft;draft.metadata.name="块边界";RoiPrimitive primitive;primitive.shape=RoiShape::VoxelSet;primitive.voxels=MakeRoiVoxelFixture(voxels);draft.definition={source,{{RoiNodeKind::Primitive,primitive}}};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"block display begin failed");FeatureOverlayState state;state.cursor={0,0,1};for(const auto& overlay:slice->overlays)overlay->SetOverlayState(state);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(editor.GetState().displayStatus==RoiDisplayStatus::Updating && std::chrono::steady_clock::now()<deadline){TickEditor(editor);std::this_thread::yield();}
    // 仅读取本 fixture 的私有稀疏候选缓存；它不以面网格参与绘制。
    const auto blocks=[&]{std::vector<vtkPolyData*> meshes;auto* collection=main->renderer->GetActors();collection->InitTraversal();while(auto* actor=collection->GetNextActor())if(vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper()) && !IsRoiXrayActor(actor)){
        auto* data=vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(data)for(unsigned index=0;index<data->GetNumberOfBlocks();++index)meshes.push_back(vtkPolyData::SafeDownCast(data->GetBlock(index)));}return meshes;};
    const auto initial=blocks();std::size_t edgeCount=0;double edgeLength=0;
    for(auto* mesh:initial){Require(mesh->GetNumberOfPolys()==0,"sparse display retained filled faces");edgeCount+=mesh->GetNumberOfLines();auto* lines=mesh->GetLines();lines->InitTraversal();vtkIdType n=0;const vtkIdType* ids=nullptr;
        while(lines->GetNextCell(n,ids)){Require(n==2,"sparse boundary is not a segment");double a[3],b[3];mesh->GetPoint(ids[0],a);mesh->GetPoint(ids[1],b);int varying=0;for(int k=0;k<3;++k){if(a[k]!=b[k])++varying;else Require(a[k]==.5 || a[k]==(k?2.5:32.5),"coplanar voxel/chunk seam survived");}Require(varying==1,"sparse boundary contains a diagonal");edgeLength+=std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]);}}
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && edgeCount==12 && edgeLength==4*(32+2+2),"sparse cuboid boundary differs from the independent twelve-edge reference");
    vtkSmartPointer<vtkPolyData> projectionBefore=VisibleRoiShellSurface(main);Require(projectionBefore!=nullptr,"completed cuboid has no current 3D shell");const auto projectionTime=projectionBefore->GetMTime();
    // 壳体必须是平滑闭合三角网：全部单元为多边形，且边界包含 ROI 的真实六面包围。
    Require(projectionBefore->GetNumberOfPolys()>0 && projectionBefore->GetNumberOfLines()==0,"cuboid shell is not a closed triangle surface");
    {double bounds[6];projectionBefore->GetBounds(bounds);const double tolerance=1e-6;
     Require(std::abs(bounds[0]-.5)<tolerance && std::abs(bounds[1]-32.5)<tolerance
         && std::abs(bounds[2]-.5)<tolerance && std::abs(bounds[3]-2.5)<tolerance
         && std::abs(bounds[4]-.5)<tolerance && std::abs(bounds[5]-2.5)<tolerance,
         "smooth cuboid shell bounds differ from the adaptive 0.5 isosurface of the true voxel run");}
    if(throwOnWork)Require(host->workerSignals.load()>1,"display batch and completion notification exceptions were not exercised");
    const auto sliceLines=[&]{vtkPolyData* result=nullptr;auto* collection=slice->renderer->GetActors();collection->InitTraversal();while(auto* actor=collection->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper()){auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInput());if(mesh && mesh->GetNumberOfLines())result=mesh;}return result;};
    auto* contour=sliceLines();Require(contour,"direct slice contour did not finish");double length=0;vtkIdType count=0;const vtkIdType* ids=nullptr;auto* lines=contour->GetLines();lines->InitTraversal();while(lines->GetNextCell(count,ids)){Require(count==2,"slice emitted a non-segment");double a[3],b[3];contour->GetPoint(ids[0],a);contour->GetPoint(ids[1],b);Require(a[2]==1 && b[2]==1,"slice contour belongs to an old plane");length+=std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]);}
    Require(std::abs(length-2*(32+2))<1e-12,"slice contour perimeter differs from its voxel rectangle");
    state.cursor={0,0,3};for(const auto& overlay:slice->overlays)overlay->SetOverlayState(state);
    bool completed=false;const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(std::chrono::steady_clock::now()<until){TickEditor(editor);if(editor.GetState().displayStatus!=RoiDisplayStatus::Updating && !sliceLines()){completed=true;break;}std::this_thread::yield();}
    Require(completed && blocks()==initial && editor.GetState().preview->GetContains({10,1,1}),"slice movement rebuilt three-dimensional actors or changed formal membership");
    Require(VisibleRoiShellSurface(main)==projectionBefore && projectionBefore->GetMTime()==projectionTime,"slice-only reuse lost/rebuilt the immutable 3D shell snapshot");
    main->lease->StopLease();Require(TickEditor(editor) && !editor.GetState().hasDraft && data->GetDataGraph().view->GetData(source),"stopped view lease accepted a late display or deleted source data");
    Require(DetachEditor(editor) && main->overlays.empty() && slice->overlays.empty(),"block display resources leaked");
}

struct SliceQueries {std::atomic<std::size_t> total{0},outside{0};};
class SliceQuery final:public RoiQuery {
public:
    SliceQuery(std::unique_ptr<RoiQuery> query,std::shared_ptr<SliceQueries> observed):m_query(std::move(query)),m_observed(std::move(observed)){}
    bool GetContains(const std::array<double,3>& point)const noexcept override{
        ++m_observed->total;if(point[2]<31 || point[2]>33)++m_observed->outside;return m_query->GetContains(point);
    }
private:std::unique_ptr<RoiQuery> m_query;std::shared_ptr<SliceQueries> m_observed;
};
class SliceRead final:public RoiReadView {
public:
    SliceRead(RoiReadSnapshot read,std::shared_ptr<SliceQueries> observed):m_read(std::move(read)),m_observed(std::move(observed)){}
    DataRevisionRef GetRevision()const noexcept override{return m_read->GetRevision();}
    DataRevisionRef GetSource()const noexcept override{return m_read->GetSource();}
    const RoiDefinition& GetDefinition()const noexcept override{return m_read->GetDefinition();}
    const std::vector<DataRevisionRef>& GetDependencies()const noexcept override{return m_read->GetDependencies();}
    std::array<double,6> GetBounds()const noexcept override{return m_read->GetBounds();}
    RoiQueryResult GetQuery()const override{auto result=m_read->GetQuery();if(result.query)result.query=std::make_unique<SliceQuery>(std::move(result.query),m_observed);return result;}
    bool GetContains(const std::array<double,3>& point)const override{return m_read->GetContains(point);}
    RoiPointsResult GetPoints(const std::vector<std::array<double,3>>& points)const override{return m_read->GetPoints(points);}
    RoiPlanesResult GetClipPlanes()const override{return m_read->GetClipPlanes();}
    RoiTriangleSelection GetTriangleSelection(const RoiTriangle& triangle,double tolerance,std::function<bool()> cancelled)const override{return m_read->GetTriangleSelection(triangle,tolerance,std::move(cancelled));}
    RoiTriangleSelection GetTriangleChunks(const RoiTriangle& triangle,std::size_t count,const RoiTriangleCallback& consume,double tolerance,std::function<bool()> cancelled)const override{return m_read->GetTriangleChunks(triangle,count,consume,tolerance,std::move(cancelled));}
    RoiPolygonResult GetClippedTriangle(const RoiTriangle& triangle)const override{return m_read->GetClippedTriangle(triangle);}
    double GetBoundaryDistance(const std::array<double,3>& point)const noexcept override{return m_read->GetBoundaryDistance(point);}
    RoiMaskResult GetMaskChunk(const RoiMaskRequest& request)const override{return m_read->GetMaskChunk(request);}
private:RoiReadSnapshot m_read;std::shared_ptr<SliceQueries> m_observed;
};
class SliceData final:public TestDataPort {
public:
    RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition)const override{
        auto result=TestDataPort::GetRoiPreview(graph,definition);if(result.roi)result.roi=std::make_shared<const SliceRead>(result.roi,queries);return result;
    }
    std::shared_ptr<SliceQueries> queries=std::make_shared<SliceQueries>();
};
void TestSliceOnlyDisplay(){
    auto data=std::make_shared<SliceData>();vtkNew<vtkImageData> image;image->SetDimensions(18,18,66);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),18*18*66,1);
    const auto source=data->SetPrimaryImage(image)->data->self;auto views=std::make_shared<Views>();auto slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);slice->source=source;slice->cursor={8,8,32};views->views={{"slice",slice}};
    RoiEditingHostFeature editor({{"slice"},{{"slice"},{}}});HostFeatureContext context;context.data=data;context.views=views;Require(editor.AttachHost(context),"slice-only attach failed");
    RoiRequest draft;draft.metadata.name="仅切片";draft.definition={source,{{RoiNodeKind::SourceDomain}}};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"slice-only begin failed");FeatureOverlayState plane;plane.cursor={8,8,32};for(const auto& overlay:slice->overlays)overlay->SetOverlayState(plane);
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(editor.GetState().displayStatus==RoiDisplayStatus::Updating && std::chrono::steady_clock::now()<until){TickEditor(editor);std::this_thread::yield();}
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && data->queries->total>0 && data->queries->outside==0,"slice-only display scanned unrelated three-dimensional voxel layers");
    Require(DetachEditor(editor) && slice->overlays.empty(),"slice-only resources leaked");
}
void TestProgressiveDisplay(){
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;image->SetDimensions(258,18,18);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),258*18*18,1);
    const auto source=data->SetPrimaryImage(image)->data->self;auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto top=std::make_shared<View>("top",HostRenderViewRole::TopDownSlice),front=std::make_shared<View>("front",HostRenderViewRole::FrontBackSlice),side=std::make_shared<View>("side",HostRenderViewRole::LeftRightSlice);
    for(const auto& view:{main,top,front,side}){view->source=source;view->cursor={128,8,8};views->views.emplace(view->view.id,view);}
    RoiEditingHostFeature editor({{"main"},{{"main","top","front","side"},{}}});auto host=std::make_shared<Controller>();const auto signals=host->signals;std::weak_ptr<Controller> weakHost=host;
    {HostFeatureContext context;context.data=data;context.views=views;context.host=host;Require(editor.AttachHost(context),"progressive attach failed");}host.reset();
    // A solid domain now has only twelve merged edges. Disconnected cubes keep
    // this bounded-producer fixture above eight 4096-edge batches.
    std::vector<RoiVoxel> islands;for(int z=2;z<=16;z+=2)for(int y=2;y<=16;y+=2)for(int x=2;x<=256;x+=2)islands.push_back({{x,y,z},1});
    RoiPrimitive sparse;sparse.shape=RoiShape::VoxelSet;sparse.voxels=MakeRoiVoxelFixture(islands);
    RoiRequest draft;draft.metadata.name="渐进显示";draft.definition={source,{{RoiNodeKind::Primitive,sparse}}};
    const auto begin=[&]{Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"progressive begin failed");FeatureOverlayState plane;plane.cursor={128,8,8};for(const auto& view:{top,front,side})for(const auto& overlay:view->overlays)overlay->SetOverlayState(plane);};begin();
    const auto sliceMesh=[&](const std::shared_ptr<View>& view){vtkPolyData* result=nullptr;auto* actors=view->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(!IsRoiXrayActor(actor) && actor->GetVisibility() && actor->GetMapper()){
        auto* mesh=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));if(mesh && mesh->GetNumberOfLines())result=mesh;}return result;};
    const auto blockCount=[&]{unsigned count=0,actorsSeen=0;auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper()) && !IsRoiXrayActor(actor)){
        ++actorsSeen;count=vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0))->GetNumberOfBlocks();}Require(actorsSeen<=1,"progressive display created one actor per block");return count;};
    bool slicesEarly=false,movedEarly=false,requestedMove=false;unsigned previous=0,consumed=0;
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(editor.GetState().displayStatus==RoiDisplayStatus::Updating && std::chrono::steady_clock::now()<until){
        const auto current=signals->load();if(current==consumed){std::this_thread::yield();continue;}consumed=current;
        TickEditor(editor);const auto count=blockCount();Require(count>=previous && count-previous<=4,"one tick consumed an unbounded set of display blocks");previous=count;
        if(sliceMesh(top) && sliceMesh(front) && sliceMesh(side) && editor.GetState().displayStatus==RoiDisplayStatus::Updating){slicesEarly=true;
            if(!requestedMove){FeatureOverlayState plane;plane.cursor={128,8,14};for(const auto& overlay:top->overlays)overlay->SetOverlayState(plane);requestedMove=true;}}
        if(requestedMove && sliceMesh(top)){double point[3];sliceMesh(top)->GetPoint(0,point);if(point[2]==14 && editor.GetState().displayStatus==RoiDisplayStatus::Updating)movedEarly=true;}
        std::this_thread::yield();
    }
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Displayed && slicesEarly && movedEarly && previous==(islands.size()*12+4095)/4096,"slice updates waited for complete construction or dropped sparse boundary batches");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"progressive cancel failed");begin();
    bool partial=false;const auto cancelUntil=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(std::chrono::steady_clock::now()<cancelUntil){TickEditor(editor);if(blockCount()>0 && editor.GetState().displayStatus==RoiDisplayStatus::Updating){partial=true;break;}std::this_thread::yield();}
    Require(partial,"progressive cancellation fixture did not reach a partial display");
    vtkWeakPointer<vtkPolyData> stale;
    auto* actors=main->renderer->GetActors();actors->InitTraversal();while(auto* actor=actors->GetNextActor())if(vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper()))
        stale=vtkPolyData::SafeDownCast(vtkMultiBlockDataSet::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0))->GetBlock(0));
    Require(stale!=nullptr,"old display block fixture is missing");
    RoiEditingRequest replacement;replacement.action=RoiEditingAction::SetDraft;replacement.selection=RoiSelectionMode::Replace;RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={10,8,8};sphere.radius=.1;replacement.primitive=sphere;
    Require(editor.SendRequest(replacement).error==RoiError::None,"replacement during partial display failed");
    const auto releaseUntil=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(stale && std::chrono::steady_clock::now()<releaseUntil){TickEditor(editor);std::this_thread::yield();}
    Require(!stale && blockCount()==0 && editor.GetState().preview->GetContains(sphere.origin) && !editor.GetState().preview->GetContains({100,8,8}),"old display batches survived a new draft or retained hidden mesh storage");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"replacement cancel failed");begin();
    partial=false;const auto sourceUntil=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(std::chrono::steady_clock::now()<sourceUntil){TickEditor(editor);if(blockCount()>0 && editor.GetState().displayStatus==RoiDisplayStatus::Updating){partial=true;break;}std::this_thread::yield();}
    Require(partial,"source expiry fixture did not reach a partial display");main->lease->StopLease();
    Require(TickEditor(editor) && !editor.GetState().hasDraft && blockCount()==0,"source lease expiry accepted queued display batches");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None && DetachEditor(editor),"cancel/Detach blocked a bounded display producer");
    for(const auto& view:{main,top,front,side})Require(view->overlays.empty(),"cancelled progressive display retained an overlay");
    Require(weakHost.expired(),"detach retained the display notification port");
}

void TestCommittedComplexDisplayStatus()
{
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;
    image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};auto host=std::make_shared<Controller>();
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;
    context.data=data;context.views=views;context.host=host;Require(editor.AttachHost(context),"formal display attach failed");
    RoiRequest draft;draft.metadata.name="正式复杂区域";
    draft.definition={source,{{RoiNodeKind::SourceDomain}}};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"formal display begin failed");
    Require(editor.GetState().displayStatus==RoiDisplayStatus::Updating,"complex draft did not schedule display");
    Require(editor.SendRequest({RoiEditingAction::Commit}).error==RoiError::None,"formal display commit failed");
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(editor.GetState().displayStatus==RoiDisplayStatus::Updating && std::chrono::steady_clock::now()<until){TickEditor(editor);std::this_thread::yield();}
    Require(!editor.GetState().hasDraft && editor.GetState().displayStatus==RoiDisplayStatus::Displayed
        && editor.GetState().displayError==RoiError::None && editor.GetState().visibleRois.size()==1,
        "formal display retained the discarded draft status after rendering completed");
    Require(DetachEditor(editor),"formal display detach failed");
}
void TestInternalLeaseAuthority()
{
    auto data=std::make_shared<TestDataPort>();vtkNew<vtkImageData> image;
    image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<LeaseViews>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=source;views->views={{"main",main}};
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});HostFeatureContext context;
    context.data=data;context.views=views;
    Require(editor.AttachHost(context),"D-14 internal lease attach failed");
    RoiRequest draft;draft.metadata.name="internal-lease";
    draft.definition={source,{{RoiNodeKind::SourceDomain}}};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,
        "active internal lease rejected Begin");
    Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,
        "internal lease Cancel failed");
    Require(views->internalLease->StopLease(),"internal lease stop rejected its owner");
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::Unavailable,
        "stopped internal lease fell back to the live public lease");
    Require(DetachEditor(editor),"D-14 internal lease detach failed");
    std::cout<<"roi-internal-lease: port authority/owner-active/fail-closed passed\n";
}
void RequireHostMaskExtent(const RoiMaskResult& mask,std::size_t expected) {
    Require(mask.error==RoiError::None && mask.isComplete,"Host mask incomplete or failed");
    if(mask.values.size()!=expected)throw std::runtime_error("Host mask length mismatch: expected "+std::to_string(expected)+", got "+std::to_string(mask.values.size()));
}
void TestHostMaskLength() {
    for(const std::size_t length:{std::size_t(0),std::size_t(7)}){
        RoiMaskResult mask;mask.error=RoiError::None;mask.isComplete=true;mask.values.resize(length);bool rejected=false;
        try{RequireHostMaskExtent(mask,8);}catch(const std::runtime_error& error){rejected=std::string(error.what()).find("Host mask length mismatch: expected 8, got ")==0;}
        Require(rejected,"empty/short Host mask passed the full-extent guard");
    }
}
void TestHostEditing(const char* sample)
{
    TestHostMaskLength();
    const int dimension=sample?64:8;
    HostRenderViewConfig view;view.id="main";view.role=HostRenderViewRole::Primary3D;
    view.inputMode=HostInputMode::HostInjected;view.window.viewInit.viewMode=HostRenderMode::Volume;
    view.renderWindow=vtkSmartPointer<vtkRenderWindow>::New();view.renderWindow->SetOffScreenRendering(1);
    HostSessionConfig config;config.renderViews={view};config.driveMode=HostDriveMode::HostDriven;config.onWorkAvailable=[]{};
    VtkAppHostSession session(config);
    struct StopGuard {VtkAppHostSession& session;~StopGuard(){(void)session.Stop();}} stop{session};
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
    Require(session.BuildSession() && session.AttachFeature(editor),"actual Host/editor attach failed");
    // 60 秒沿用 RoiIntegrationTests 的实际 Host 加载/完成保护，非取消响应门限。
    const auto pump=[&](const std::function<bool()>& done){
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        while(!done() && std::chrono::steady_clock::now()<deadline){(void)HostInternal::UpdateFrame(session);std::this_thread::yield();}
        Require(done(),"actual Host work did not converge");
    };
    bool loaded=false;HostResult loadResult;
    const auto complete=[&](HostResult result){loadResult=std::move(result);loaded=true;};
    if(sample){
        HostLoadRequest load;load.filePath=sample;load.geometry.dimensions={dimension,dimension,dimension};
        // 现有 archived-roi/real-source.json：1536^3 CT 的 64^3 区域，物理单位 mm。
        load.geometry.spacing={.1537,.1537,.1537};load.geometry.origin={113.1232,87.3016,113.1232};
        load.metadata.source.kind=ImageSourceKind::RawFile;load.metadata.identity.datasetId="roi-editing-real-region";load.metadata.source.uri=sample;
        Require(session.SendRequest(std::move(load),complete).status==HostAdmissionStatus::Accepted,"real ROI input load rejected");
    }else{
        HostReloadRequest load;load.geometry.dimensions={dimension,dimension,dimension};load.geometry.spacing={.7,1.1,1.3};
        load.geometry.origin={12,-17,23};load.geometry.direction={0,-1,0,1,0,0,0,0,1};
        load.voxels.assign(std::size_t(dimension)*dimension*dimension,1);
        load.metadata.source.kind=ImageSourceKind::Memory;load.metadata.identity.datasetId="roi-editor-host-retry";load.metadata.source.uri="memory://roi-editor-host-retry";
        Require(session.SendRequest(std::move(load),complete).status==HostAdmissionStatus::Accepted,"Host retry input load rejected");
    }
    pump([&]{return loaded;});Require(loadResult.isSucceeded,"actual Host input load failed");
    const auto descriptor=session.GetImageDescriptor();Require(bool(descriptor),"Host input descriptor missing");
    const auto& geometry=*descriptor;RoiRequest draft;draft.metadata.name="实际宿主编辑";draft.definition.source=geometry.dataRevision;
    RoiNode box;const double center=(dimension-1)*.5,half=(dimension/2-1)*.5;
    for(int row=0;row<3;++row){
        box.primitive.localToSource[row*4+3]=geometry.origin[row];
        for(int axis=0;axis<3;++axis){
            const auto coefficient=geometry.direction[row*3+axis]*geometry.spacing[axis];
            box.primitive.localToSource[row*4+axis]=coefficient*half;
            box.primitive.localToSource[row*4+3]+=coefficient*(geometry.extent[axis*2]+center);
        }
    }
    draft.definition.nodes={box};
    Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"actual Host draft rejected");
    const auto checkMask=[&](bool inverted){
        const auto state=editor->GetState();Require(bool(state.preview),"actual Host preview missing");
        RoiMaskRequest request;
        request.region.size={std::size_t(dimension),std::size_t(dimension),std::size_t(dimension)};
        const auto mask=state.preview->GetMaskChunk(request);const auto count=std::size_t(dimension)*dimension*dimension;
        Require(mask.error==RoiError::None && mask.isComplete && mask.values.size()==count,"actual Host ROI mask incomplete");
        std::size_t selected=0;
        for(std::size_t index=0;index<count;++index){
            const int x=int(index%dimension),y=int(index/dimension%dimension),z=int(index/(dimension*dimension));
            const bool inside=x>=dimension/4 && x<3*dimension/4 && y>=dimension/4 && y<3*dimension/4 && z>=dimension/4 && z<3*dimension/4;
            const bool expected=inverted?!inside:inside;
            Require((mask.values[index]!=0)==expected,"public ROI editing mask differs from the independent integer-index reference");
            selected+=mask.values[index]!=0;
        }
        return selected;
    };
    const auto initialSelected=checkMask(false);
    // 通过实际Host worker、候选和预览链验证新参数，而非直接调用数据算法。
    RoiThresholdParams grayGrow;grayGrow.mode=RoiThresholdMode::SeedGrow;grayGrow.grow=RoiGrowParams{};
    grayGrow.grow->tolerancePercent=100;grayGrow.grow->slice=RoiGrowSlice{2,geometry.extent[4]+dimension/2};
    std::array<double,3> seed=geometry.origin;
    for(int r=0;r<3;++r)for(int a=0;a<3;++a)seed[r]+=geometry.direction[r*3+a]*geometry.spacing[a]*(geometry.extent[a*2]+dimension/2);
    grayGrow.seeds={seed};RoiEditingRequest growing;growing.action=RoiEditingAction::BeginOperation;growing.operation=RoiOperationRequest{};
    growing.operation->params=grayGrow;
    Require(editor->SendOperationAsync(*growing.operation,true).status==RoiEditingAdmissionStatus::Accepted,"Host VG grow request not admitted");
    pump([&]{return !editor->GetState().isComputing;});
    const auto growState=editor->GetState();Require(growState.operation.error==RoiError::None && growState.preview,"Host VG grow candidate failed");
    RoiMaskRequest growMaskRequest;growMaskRequest.region.size={std::size_t(dimension),std::size_t(dimension),std::size_t(dimension)};
    const auto growMask=growState.preview->GetMaskChunk(growMaskRequest);
    RequireHostMaskExtent(growMask,std::size_t(dimension)*dimension*dimension);
    for(std::size_t i=0;i<growMask.values.size();++i){
        const int x=int(i%dimension),y=int(i/dimension%dimension),z=int(i/(dimension*dimension));
        const bool expected=x>=dimension/4 && x<3*dimension/4 && y>=dimension/4 && y<3*dimension/4 && z==dimension/2;
        Require(bool(growMask.values[i])==expected,"Host VG grow lost input ROI or source slice restriction");
    }
    Require(editor->SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::None && checkMask(false)==initialSelected,"Host grow cancel did not restore the original preview");
    RoiThresholdParams adaptive;adaptive.mode=RoiThresholdMode::AdaptiveRectangle;adaptive.adaptive=RoiAdaptiveParams{};
    adaptive.adaptive->isoValue=std::numeric_limits<double>::max();adaptive.adaptive->iterations=1;
    RoiEditingRequest adapt;adapt.action=RoiEditingAction::BeginOperation;adapt.operation=RoiOperationRequest{};adapt.operation->params=adaptive;
    Require(editor->SendOperationAsync(*adapt.operation,true).status==RoiEditingAdmissionStatus::Accepted,"Host adaptive rectangle was not admitted");
    pump([&]{return !editor->GetState().isComputing;});
    const auto adaptiveState=editor->GetState();Require(adaptiveState.operation.error==RoiError::None && adaptiveState.preview,"Host adaptive candidate failed");
    const auto adaptiveMask=adaptiveState.preview->GetMaskChunk(growMaskRequest);
    RequireHostMaskExtent(adaptiveMask,std::size_t(dimension)*dimension*dimension);
    for(std::size_t i=0;i<adaptiveMask.values.size();++i){const int x=int(i%dimension),y=int(i/dimension%dimension),z=int(i/(dimension*dimension));
        const bool expected=x>=dimension/4+1 && x<3*dimension/4-1 && y>=dimension/4+1 && y<3*dimension/4-1 && z>=dimension/4+1 && z<3*dimension/4-1;
        Require(bool(adaptiveMask.values[i])==expected,"Host adaptive depth differs from one independently removed boundary layer");}
    Require(editor->SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::None && checkMask(false)==initialSelected,"Host adaptive cancel failed");
    for(const bool smoothing:{false,true}){
        RoiMorphologyParams filter;filter.operation=smoothing?RoiMorphologyOperation::Smoothing:RoiMorphologyOperation::Refinement;
        if(smoothing)filter.smoothing=RoiSmoothingParams{1};else filter.refinement=RoiRefinementParams{1,std::numeric_limits<double>::max()};
        RoiEditingRequest boundary;boundary.action=RoiEditingAction::BeginOperation;boundary.operation=RoiOperationRequest{};boundary.operation->params=filter;
        Require(editor->SendOperationAsync(*boundary.operation,true).status==RoiEditingAdmissionStatus::Accepted,"Host boundary filter not admitted");
        pump([&]{return !editor->GetState().isComputing;});
        const auto filteredState=editor->GetState();Require(filteredState.operation.error==RoiError::None && filteredState.preview,"Host boundary filter failed");
        const auto mask=filteredState.preview->GetMaskChunk(growMaskRequest);RequireHostMaskExtent(mask,std::size_t(dimension)*dimension*dimension);
        const int start=dimension/4,last=3*dimension/4-1;
        for(std::size_t i=0;i<mask.values.size();++i){const int x=int(i%dimension),y=int(i/dimension%dimension),z=int(i/(dimension*dimension));
            const bool inside=x>=start && x<=last && y>=start && y<=last && z>=start && z<=last;
            const int borders=int(x==start || x==last)+int(y==start || y==last)+int(z==start || z==last);
            Require(bool(mask.values[i])==(inside && (!smoothing || borders<=1)),"Host boundary result differs from independent cube/gaussian class truth");}
        Require(editor->SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::None && checkMask(false)==initialSelected,"Host boundary cancel did not restore its initial ROI");
    }


    RoiRequest seedArea;seedArea.definition.source=geometry.dataRevision;seedArea.metadata.name="裂纹种子";
    RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin=seed;sphere.radius=std::min({geometry.spacing[0],geometry.spacing[1],geometry.spacing[2]})*.1;
    seedArea.definition.nodes={{RoiNodeKind::Primitive,sphere}};const auto seedResult=session.SetRoi(seedArea);Require(seedResult.error==RoiError::None && seedResult.roi,"Host crack seed ROI failed");
    RoiThresholdParams crack;crack.mode=RoiThresholdMode::Crack;crack.crack=RoiCrackParams{};crack.crack->seedRoi=seedResult.roi->revision;crack.crack->qualityThreshold=1;
    std::array<int,6> limits{};for(int a=0;a<3;++a){limits[a*2]=geometry.extent[a*2]+dimension/4-1;limits[a*2+1]=geometry.extent[a*2]+3*dimension/4;}crack.crack->indexBounds=limits;
    RoiEditingRequest segment;segment.action=RoiEditingAction::BeginOperation;segment.operation=RoiOperationRequest{};segment.operation->params=crack;
    Require(editor->SendOperationAsync(*segment.operation,true).status==RoiEditingAdmissionStatus::Accepted,"Host crack operation not admitted");
    pump([&]{return !editor->GetState().isComputing;});
    const auto crackState=editor->GetState();Require(crackState.operation.error==RoiError::None && crackState.preview,"Host crack candidate failed");
    const auto crackMask=crackState.preview->GetMaskChunk(growMaskRequest);RequireHostMaskExtent(crackMask,std::size_t(dimension)*dimension*dimension);
    for(std::size_t i=0;i<crackMask.values.size();++i){const int x=int(i%dimension),y=int(i/dimension%dimension),z=int(i/(dimension*dimension));
        const bool expected=x>=dimension/4-1 && x<=3*dimension/4 && y>=dimension/4-1 && y<=3*dimension/4 && z>=dimension/4-1 && z<=3*dimension/4;
        Require(bool(crackMask.values[i])==expected,"Host crack incorrectly restricted growth to the seed draft instead of the explicit limit box");}
    Require(editor->SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::None && checkMask(false)==initialSelected,"Host crack cancel failed");

    RoiEditingRequest operation;operation.action=RoiEditingAction::BeginOperation;operation.operation=RoiOperationRequest{};operation.operation->params=RoiInvertParams{};
    Require(editor->SendOperationAsync(*operation.operation,true).status==RoiEditingAdmissionStatus::Accepted,"actual Host operation not admitted");
    pump([&]{return !editor->GetState().isComputing;});
    Require(editor->GetState().operation.error==RoiError::None,"actual Host operation failed");
    const auto invertedSelected=checkMask(true);
    const auto saved=editor->SendRequest({RoiEditingAction::Commit});
    Require(saved.error==RoiError::None && saved.roi && !editor->GetState().hasDraft,"actual Host ROI commit failed");
    const auto committed=session.GetRoiDescriptor(saved.roi->revision);
    Require(committed && committed->definition.source==geometry.dataRevision && committed->metadata.name==draft.metadata.name,"actual Host committed ROI lost source or metadata");
    if(!sample){
        RoiEditingRequest presentation;presentation.action=RoiEditingAction::SetPresentation;presentation.roi=saved.roi->revision;presentation.presentation=RoiPresentationSettings{};presentation.presentation->volumeEnabled=true;presentation.presentation->boundary=RoiBoundaryDisplay::Off;
        const auto admitted=editor->SendRequest(presentation);Require(admitted.error==RoiError::None,"actual Host volume settings not admitted");
        pump([&]{const auto effect=editor->GetVolumeEffectStateForTests();
            if(effect.isFailed)throw std::runtime_error("actual Host volume failed");
            if(effect.isReady && effect.renderedRevision)return true;
            (void)HostInternal::RenderFrame(session, {{"main"}, 0.001});return false;});
        const auto shown=session.GetRoiDescriptor(saved.roi->revision);Require(shown && shown->metadata.presentation && shown->metadata.presentation->volumeEnabled,"actual Host volume metadata missing");
        presentation.presentation->volumeEnabled=false;presentation.presentation->boundary=RoiBoundaryDisplay::Default;Require(editor->SendRequest(presentation).error==RoiError::None,"actual Host volume disable failed");
        (void)HostInternal::UpdateFrame(session);Require(!editor->GetVolumeEffectStateForTests().hasState,"actual Host disabled volume still holds its effect slot");
    }
    if(!sample){
        auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();TaskInterleaving::ReleaseOnExit release(gate);
        struct ResetObserver {~ResetObserver(){RoiVolume::SetPreparationObserverForTesting({});}} reset;
        RoiVolume::SetPreparationObserverForTesting([gate]{gate->Hold();});
        RoiEditingRequest presentation;presentation.action=RoiEditingAction::SetPresentation;presentation.roi=saved.roi->revision;presentation.presentation=RoiPresentationSettings{};presentation.presentation->volumeEnabled=true;
        Require(editor->SendRequest(presentation).error==RoiError::None,"blocked Host volume not admitted");pump([&]{return gate->GetIsHeld();});
        const auto observation=TaskInterleaving::ObserveOwnerCall(gate,[&]{Require(!session.DetachFeature(*editor) && editor->GetState().isAttached,"Host detached with volume preparation still held");});
        Require(observation.returnedWhileHeld,"Host detach waited for volume preparation");
        const auto deadline=std::chrono::steady_clock::now()+TaskInterleaving::synchronizationTimeout;bool stopped=false;while(!stopped && std::chrono::steady_clock::now()<deadline){stopped=session.DetachFeature(*editor);std::this_thread::yield();}
        Require(stopped && !editor->GetState().isAttached,"Host volume detach retry did not finish");RoiVolume::SetPreparationObserverForTesting({});
        Require(session.AttachFeature(editor),"Host volume detach prevented reattach");
        presentation.presentation->volumeEnabled=false;Require(editor->SendRequest(presentation).error==RoiError::None,"Host volume detach recovery disable failed");
        std::cout<<"host-volume-detach-retry returned_while_held="<<observation.returnedWhileHeld<<'\n';
    }
    for(bool stopSession:{false,true}){
        auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();TaskInterleaving::ReleaseOnExit release(gate);
        Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"Host retry draft failed");
        auto blocked=operation;const auto owner=std::this_thread::get_id();
        blocked.operation->getCancelled=[gate,owner]{if(std::this_thread::get_id()!=owner)gate->Hold();return false;};
        Require(editor->SendOperationAsync(*blocked.operation,true).status==RoiEditingAdmissionStatus::Accepted,"Host retry operation not admitted");
        pump([&]{return gate->GetIsHeld();});
        const auto observation=TaskInterleaving::ObserveOwnerCall(gate,[&]{
            const bool stopped=stopSession?session.Stop():session.DetachFeature(*editor);
            Require(!stopped && editor->GetState().isAttached && !editor->GetState().hasDraft,"Host falsely completed detach/Stop with blocked ROI work");
            Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::Unavailable,"Host-pending detach accepted editing");
        });
        Require(observation.returnedWhileHeld,"Host detach/Stop waited for a blocked ROI task");
        const auto deadline=std::chrono::steady_clock::now()+TaskInterleaving::synchronizationTimeout;bool stopped=false;
        while(!stopped && std::chrono::steady_clock::now()<deadline){stopped=stopSession?session.Stop():session.DetachFeature(*editor);std::this_thread::yield();}
        Require(stopped && !editor->GetState().isAttached,"Host detach/Stop retry did not finish without ticks");
        std::cout<<(stopSession?"host-stop-retry":"host-detach-retry")<<" elapsed_ms="<<observation.elapsedMs<<" returned_while_held="<<observation.returnedWhileHeld<<'\n';
        if(!stopSession)Require(session.GetRoiDescriptor(saved.roi->revision) && session.AttachFeature(editor),"Host detach removed the formal ROI or prevented reattach");
    }
    Require(session.Stop(),"actual Host final Stop was not idempotent");
    std::cout<<"roi-public-entry real="<<bool(sample)<<" voxels="<<std::size_t(dimension)*dimension*dimension
        <<" initial_selected="<<initialSelected<<" inverted_selected="<<invertedSelected<<'\n';
}
}

// 迁移自旧工作台的 QtFeature.RoiImplicitBegin：只经 Host 特征/数据端口验证
// 正式 ROI 作为隐式输入的自适应矩形语义，不经过任何 UI 对象。
void TestAdaptiveImplicitBegin()
{
    const auto runCase=[&](const std::array<double,3>& imageOrigin,
                           const std::array<double,3>& boxOffset,
                           const std::array<double,9>& rotation,
                           bool expectUnsupported,
                           std::vector<std::uint8_t>& maskOut) {
        auto data=std::make_shared<TestDataPort>();
        vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_FLOAT,1);
        std::fill_n(static_cast<float*>(image->GetScalarPointer()),729,1.f);
        image->SetOrigin(imageOrigin[0],imageOrigin[1],imageOrigin[2]);image->SetSpacing(1,1,1);
        const auto source=data->SetPrimaryImage(image)->data->self;
        auto views=std::make_shared<Views>();
        auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
        auto other=std::make_shared<View>("other",HostRenderViewRole::FrontBackSlice);other->source=source;
        views->views={{"main",main},{"other",other}};
        RoiEditingHostFeature editor({{"main"},{{"main","other"},{}}});
        HostFeatureContext context;context.data=data;context.views=views;
        Require(editor.AttachHost(context),"adaptive implicit attach failed");
        RoiRequest request;request.metadata.name="implicit-box";
        RoiPrimitive box;box.shape=RoiShape::Box;
        box.localToSource={rotation[0],rotation[1],rotation[2],4+boxOffset[0],
                           rotation[3],rotation[4],rotation[5],4+boxOffset[1],
                           rotation[6],rotation[7],rotation[8],4+boxOffset[2],0,0,0,1};
        request.definition={source,{{RoiNodeKind::Primitive,box}}};
        const auto made=data->SetRoi(request);
        Require(made.error==RoiError::None && made.roi,"implicit Box creation failed");
        // StartOperation 使用当前草稿作为输入；正式 ROI 的“隐式开始”由上层
        // 动作先把正式定义装入草稿，这里按同一后端路径直接开草稿。
        RoiRequest draft;draft.action=RoiAction::SetGeometry;draft.expectedRoi=made.roi->revision;
        draft.definition=made.roi->definition;draft.metadata=made.roi->metadata;
        Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,
            "implicit draft open failed");
        PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
        RoiEditingRequest begin;begin.action=RoiEditingAction::BeginOperation;
        begin.operation=RoiOperationRequest{};begin.operation->source=source;
        RoiThresholdParams params;params.mode=RoiThresholdMode::AdaptiveRectangle;
        RoiAdaptiveParams adaptive;adaptive.isoValue=2.;adaptive.iterations=1;
        params.adaptive=adaptive;begin.operation->params=params;
        begin.operation->output=RoiOutputMode::CreateNew;
        const auto admitted=editor.SendOperationAsync(*begin.operation,true);
        Require(admitted.status==RoiEditingAdmissionStatus::Accepted,"adaptive implicit begin not admitted");
        PumpEditor(editor,[&]{return !editor.GetState().isComputing;});
        const auto state=editor.GetState();
        if(expectUnsupported) {
            // 草稿自身的显示仍然存在；被拒绝的是自适应操作本身。
            Require(state.operation.error==RoiError::UnsupportedRoi,
                "rotated formal Box was not rejected by the backend");
            Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"adaptive implicit cancel failed");
            maskOut.clear();return;
        }
        Require(bool(state.preview) && state.operation.error==RoiError::None,"adaptive implicit preview missing");
        RoiMaskRequest mask;mask.region.size={9,9,9};
        const auto chunk=state.preview->GetMaskChunk(mask);
        Require(chunk.error==RoiError::None && chunk.isComplete && chunk.values.size()==729,"adaptive mask incomplete");
        maskOut.assign(chunk.values.begin(),chunk.values.end());
        Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"adaptive implicit cancel failed");
        PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
    };
    const std::array<double,9> identity{2,0,0,0,2,0,0,0,2};
    std::vector<std::uint8_t> canonical;
    runCase({0,0,0},{0,0,0},identity,false,canonical);
    unsigned selected=0;bool exact=true;
    for(std::size_t i=0;i<canonical.size();++i){const int x=int(i%9),y=int(i/9%9),z=int(i/81);
        const bool expected=x>=3&&x<=5&&y>=3&&y<=5&&z>=3&&z<=5;
        exact=exact&&bool(canonical[i])==expected;selected+=canonical[i]!=0;}
    Require(exact && selected==27,"adaptive implicit mask differs from the independent [3,5]^3 truth");
    std::vector<std::uint8_t> translated;
    runCase({-8,-8,0},{-8,-8,0},identity,false,translated);
    Require(translated.size()==canonical.size() && translated==canonical,
        "source translation changed the implicit mask members");
    std::vector<std::uint8_t> outside;
    runCase({-8,-8,0},{0,0,0},identity,false,outside);
    Require(std::none_of(outside.begin(),outside.end(),[](std::uint8_t v){return v!=0;}),
        "fixed-world box outside the source retained members");
    std::vector<std::uint8_t> rotated;
    const double c=std::sqrt(.5);
    runCase({0,0,0},{0,0,0},{2*c,-2*c,0,2*c,2*c,0,0,0,2},true,rotated);
    {
        auto data=std::make_shared<TestDataPort>();
        vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_FLOAT,1);
        std::fill_n(static_cast<float*>(image->GetScalarPointer()),729,1.f);
        const auto source=data->SetPrimaryImage(image)->data->self;
        auto views=std::make_shared<Views>();
        auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);main->source=source;
        views->views={{"main",main}};
        RoiEditingHostFeature editor({{"main"},{{"main"},{}}});
        HostFeatureContext context;context.data=data;context.views=views;
        Require(editor.AttachHost(context),"sphere rejection attach failed");
        RoiRequest request;request.metadata.name="implicit-sphere";
        RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={4,4,4};sphere.radius=2;
        request.definition={source,{{RoiNodeKind::Primitive,sphere}}};
        const auto made=data->SetRoi(request);
        Require(made.error==RoiError::None && made.roi,"implicit sphere creation failed");
        RoiRequest draft;draft.action=RoiAction::SetGeometry;draft.expectedRoi=made.roi->revision;
        draft.definition=made.roi->definition;draft.metadata=made.roi->metadata;
        Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,
            "sphere draft open failed");
        PumpEditor(editor,[&]{return editor.GetState().displayStatus!=RoiDisplayStatus::Updating;});
        RoiEditingRequest begin;begin.action=RoiEditingAction::BeginOperation;
        begin.operation=RoiOperationRequest{};begin.operation->source=source;
        RoiThresholdParams params;params.mode=RoiThresholdMode::AdaptiveRectangle;
        RoiAdaptiveParams adaptive;adaptive.isoValue=2.;adaptive.iterations=1;
        params.adaptive=adaptive;begin.operation->params=params;
        begin.operation->output=RoiOutputMode::CreateNew;
        const auto admitted=editor.SendOperationAsync(*begin.operation,true);
        Require(admitted.status==RoiEditingAdmissionStatus::Accepted,"sphere adaptive begin not admitted");
        PumpEditor(editor,[&]{return !editor.GetState().isComputing;});
        Require(editor.GetState().operation.error==RoiError::UnsupportedRoi,
            "sphere formal ROI was not rejected for adaptive rectangle");
        Require(editor.SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"sphere rejection cancel failed");
    }
    std::cout<<"ImplicitBegin: canonical [3,5]^3=27 exact, translation invariant, fixed-world outside=0, rotated and sphere rejected by backend\n";
}

int GetRoiControlPointWidgetFailures();


void TestSliceHandlesAndDrawingGestures(bool singleSlice=false)
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;
    if(singleSlice)image->SetExtent(0,8,0,8,4,4);
    else image->SetDimensions(9,9,9);
    image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),image->GetNumberOfPoints(),1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto slice=std::make_shared<View>("slice",HostRenderViewRole::TopDownSlice);
    for(auto* view:{main.get(),slice.get()}){
        view->source=source;
        view->cursor={4.,4.,4.};
        view->window->SetSize(400,400);
        auto* camera=view->renderer->GetActiveCamera();
        camera->SetFocalPoint(4.,4.,4.);
        camera->SetPosition(4.,4.,20.);
        camera->SetViewUp(0.,1.,0.);
        camera->ParallelProjectionOn();
        camera->SetParallelScale(5.);
        camera->SetClippingRange(.1,100.);
    }
    views->views={{"main",main},{"slice",slice}};
    auto host=std::make_shared<Controller>();
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main","slice"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context),"gesture fixture attach failed");
    const auto begin=[&](std::vector<RoiNode> nodes){
        if(editor->GetState().hasDraft)Require(editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"gesture fixture cancel failed");
        RoiRequest draft;draft.metadata.name="gestures";draft.definition={source,std::move(nodes)};
        const auto result=editor->SendRequest({RoiEditingAction::Begin,draft});
        if(result.error!=RoiError::None)
            throw std::runtime_error("gesture fixture begin failed for shape "
                +std::to_string(static_cast<int>(draft.definition.nodes.front().primitive.shape))
                +" with error "+std::to_string(static_cast<int>(result.error)));
    };
    const auto activate=[&](RoiDrawingMode mode,RoiSelectionMode selection=RoiSelectionMode::Replace,
                            std::optional<RoiDrawingOptions> options=std::nullopt){
        RoiEditingRequest request;request.action=RoiEditingAction::BeginDrawing;
        request.drawing=mode;request.selection=selection;request.drawingOptions=options;
        Require(editor->SendRequest(request).error==RoiError::None,"gesture fixture activation failed");
    };
    const auto scroll=[&](double z){
        slice->cursor[2]=z;
        FeatureOverlayState overlay;overlay.cursor=slice->cursor;
        for(const auto& item:slice->overlays)item->SetOverlayState(overlay);
    };
    const auto eventAt=[&](const View& view,std::array<double,3> point,InteractionEventKind kind,
                           bool shift=false,bool ctrl=false){
        view.renderer->SetWorldPoint(point[0],point[1],point[2],1.);
        view.renderer->WorldToDisplay();
        const auto* display=view.renderer->GetDisplayPoint();
        InteractionEvent event;event.viewId=view.view.id;event.eventKind=kind;
        event.x=static_cast<int>(std::lround(display[0]));event.y=static_cast<int>(std::lround(display[1]));
        event.isShiftDown=shift;event.isCtrlDown=ctrl;
        return event;
    };
    const auto drag=[&](const View& view,std::array<double,3> a,std::array<double,3> b,bool shift=false){
        const auto press=eventAt(view,a,InteractionEventKind::PrimaryPress,shift);
        const auto move=eventAt(view,b,InteractionEventKind::PointerMove,shift);
        auto release=move;release.eventKind=InteractionEventKind::PrimaryRelease;
        Require(host->binding.onAction("roi.draw",press,{}).isHandled,"gesture press missed");
        Require(host->binding.onAction("roi.draw",move,{}).isSucceeded,"gesture update failed");
        Require(host->binding.onAction("roi.draw",release,{}).isSucceeded,"gesture release failed");
    };
    const auto click=[&](const View& view,std::array<double,3> point,bool ctrl=false,bool repeat=false){
        auto event=eventAt(view,point,InteractionEventKind::PrimaryPress,false,ctrl);
        event.isAutoRepeat=repeat;
        Require(host->binding.onAction("roi.draw",event,{}).isHandled,"polygon press missed");
        event.eventKind=InteractionEventKind::PrimaryRelease;
        Require(host->binding.onAction("roi.draw",event,{}).isHandled,"polygon release missed");
    };
    if(singleSlice){
        begin({{RoiNodeKind::Empty}});
        activate(RoiDrawingMode::ProjectedContour);
        main->window->Render();
        click(*main,{2.,2.,4.},true);
        click(*main,{6.,2.,4.},true);
        click(*main,{6.,6.,4.},true);
        click(*main,{2.,6.,4.},true);
        InteractionEvent confirm;
        confirm.viewId=main->view.id;
        confirm.eventKind=InteractionEventKind::KeyPress;
        Require(host->binding.onAction("interaction.confirm",confirm,{}).isSucceeded,
            "B23-05: front-facing single slice rejected a closed projected contour");
        const auto state=editor->GetState();
        Require(state.tool && state.tool->shape==RoiShape::ProjectedContour && state.preview
            && state.preview->GetContains({4.,4.,4.}) && !state.preview->GetContains({0.,0.,4.}),
            "B23-05: single-slice projection lost contour membership");
        auto definition=*state.draft;
        auto& depth=definition.nodes.back().primitive.depth;
        depth={16.,16.};
        Require(RoiEvaluator::GetDefinitionError(definition)==RoiError::None,
            "B23-05: closed projected depth accepts an exact positive plane");
        depth={16.,15.};
        Require(RoiEvaluator::GetDefinitionError(definition)==RoiError::InvalidGeometry,
            "B23-05: reversed projected depth must remain invalid");
        depth={-1.,16.};
        Require(RoiEvaluator::GetDefinitionError(definition)==RoiError::InvalidGeometry,
            "B23-05: negative projected depth must remain invalid");
        const auto published=editor->SendRequest({RoiEditingAction::Commit});
        Require(published.error==RoiError::None && published.roi,
            "B23-05: single-slice projected contour failed publication");
        Require(DetachEditor(*editor),"single-slice fixture detach failed");
        return;
    }
    const auto displayPointCount=[](const View& view){
        vtkIdType count=0;
        auto* actors=view.renderer->GetActors();actors->InitTraversal();
        while(auto* actor=actors->GetNextActor()){
            // 2D 控制点按点材质语义识别：可见球状点，且点径不小于中心核心的真实尺寸。
            auto* mapper=vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
            auto* points=mapper?mapper->GetInput():nullptr;
            if(!actor->GetVisibility() || IsRoiXrayActor(actor) || !points
                || !actor->GetProperty()->GetRenderPointsAsSpheres()
                || actor->GetProperty()->GetPointSize()<RoiHandleStyle::center2DCoreSize)continue;
            count+=points->GetNumberOfVerts();
        }
        return count;
    };
    const auto hasNativeBox=[&]{
        auto* props=main->renderer->GetViewProps();props->InitTraversal();
        while(auto* prop=props->GetNextProp())if(vtkBoxRepresentation::SafeDownCast(prop))return true;
        return false;
    };

    RoiPrimitive ellipsoid;ellipsoid.shape=RoiShape::Ellipsoid;
    ellipsoid.localToSource={2,0,0,4, 0,1.5,0,4, 0,0,1,4, 0,0,0,1};
    begin({{RoiNodeKind::Primitive,ellipsoid}});
    activate(RoiDrawingMode::EditControlPoint);
    Require(hasNativeBox(),"direct ellipsoid lacked a native box representation");
    {double outline=-1;auto* props=main->renderer->GetViewProps();props->InitTraversal();while(auto* prop=props->GetNextProp())if(auto* box=vtkBoxRepresentation::SafeDownCast(prop)){outline=box->GetOutlineProperty()->GetOpacity();break;}
     Require(outline==0.0,"ellipsoid edit still draws the enclosing square box outline");}
    begin({{RoiNodeKind::Empty}});
    Require(!hasNativeBox(),"empty draft enabled the native gizmo");
    RoiEditingRequest update;update.action=RoiEditingAction::SetDraft;
    update.primitive=ellipsoid;update.selection=RoiSelectionMode::Replace;
    Require(editor->SendRequest(update).error==RoiError::None && hasNativeBox(),"shape switch did not enable the native gizmo");
    update.selection=RoiSelectionMode::Add;
    Require(editor->SendRequest(update).error==RoiError::None && editor->GetState().draft->nodes.size()==3
        && hasNativeBox(),"multi-node ellipsoid draft lost the native gizmo");

    begin({{RoiNodeKind::Empty},{RoiNodeKind::Primitive,ellipsoid},{RoiNodeKind::Union,{},0,1}});
    activate(RoiDrawingMode::EditControlPoint);
    Require(hasNativeBox(),"an empty first operand hid the following ellipsoid gizmo");

    const auto rejectSpatialDraw=[&]{
        const auto press=eventAt(*main,{6.,4.,4.},InteractionEventKind::PrimaryPress);
        const auto move=eventAt(*main,{7.,4.,4.},InteractionEventKind::PointerMove);
        auto release=move;
        release.eventKind=InteractionEventKind::PrimaryRelease;
        Require(!host->binding.getIsActionAvailable("roi.draw",press),"planar ROI advertised a 3D draw gesture");
        for(const auto& event:{press,move,release}){
            const auto result=host->binding.onAction("roi.draw",event,{});
            Require(!result.isHandled && !result.isPropagationStopped && !main->isInteracting
                && !host->binding.getIsCaptureActive("roi.draw"),"planar ROI consumed or captured a 3D drag");
        }
    };

    for(const auto mode:{RoiDrawingMode::SliceCircle,RoiDrawingMode::SliceEllipse}){
        begin({{RoiNodeKind::Empty}});
        activate(mode,RoiSelectionMode::Add);
        const auto empty=editor->GetState();
        rejectSpatialDraw();
        const auto afterSpatialDraw=editor->GetState();
        Require(afterSpatialDraw.undoCount==empty.undoCount && afterSpatialDraw.draft && afterSpatialDraw.draft->nodes.size()==1
            && afterSpatialDraw.draft->nodes.front().kind==RoiNodeKind::Empty,
            "a 3D drag created a slice primitive");
        if(mode==RoiDrawingMode::SliceCircle)drag(*slice,{4.,4.,4.},{6.,4.,4.});
        else drag(*slice,{2.,3.,4.},{6.,5.,4.});
        const auto drawn=editor->GetState();
        Require(drawn.draft->nodes.size()==1 && drawn.tool && drawn.tool->shape==RoiShape::EllipticCylinder
            && drawn.tool->height>0.,"first slice gesture retained a seed node or lost its planar marker");
        activate(RoiDrawingMode::EditControlPoint);
        Require(displayPointCount(*main)==0 && displayPointCount(*slice)==6,"a slice ellipse exposed the wrong controls");
        auto center=eventAt(*slice,{4.,4.,4.},InteractionEventKind::PrimaryPress);
        scroll(6.);
        Require(displayPointCount(*slice)==0 && !host->binding.onAction("roi.draw",center,{}).isHandled,
            "off-slice ellipse showed or accepted controls");
        scroll(4.);
        drag(*slice,{6.,4.,4.},{7.,4.,4.});
        const auto changed=editor->GetState().tool.value();
        Require(std::abs(changed.localToSource[0])!=std::abs(drawn.tool->localToSource[0])
            || std::abs(changed.localToSource[1])!=std::abs(drawn.tool->localToSource[1]),
            "slice ellipse radial handle did not resize");
        const auto x=std::hypot(changed.localToSource[0],changed.localToSource[4],changed.localToSource[8]);
        const auto y=std::hypot(changed.localToSource[1],changed.localToSource[5],changed.localToSource[9]);
        Require(mode==RoiDrawingMode::SliceCircle?std::abs(x-y)<1e-9 && changed.radius>0.
            :std::abs(x-y)>.1 && changed.radius==0.,"circle/ellipse radius constraint was lost");
        auto form=changed;
        form.localToSource[3]+=.2;
        RoiEditingRequest edit;edit.action=RoiEditingAction::SetDraft;edit.primitive=form;
        edit.selection=RoiSelectionMode::Add;edit.editsActivePrimitive=true;
        Require(editor->SendRequest(edit).error==RoiError::None && editor->GetState().draft->nodes.size()==1
            && editor->GetState().tool->height==form.height && editor->GetState().tool->radius==form.radius,
            "form write lost planar metadata or composed a second operand");
        const auto saved=editor->SendRequest({RoiEditingAction::Commit});
        Require(saved.error==RoiError::None && saved.roi,"drawn ellipse did not publish");
        const auto read=data->GetRoi(data->GetDataGraph(),saved.roi->revision,source);
        Require(read.error==RoiError::None && read.roi,"formal ellipse could not be read");
        const auto& stored=read.roi->GetDefinition().nodes.front().primitive;
        Require(stored.localToSource==form.localToSource && stored.height==form.height && stored.radius==form.radius,
            "formal save lost the ellipse geometry or interaction markers");

        RoiRequest reopen;
        reopen.action=RoiAction::SetGeometry;
        reopen.expectedRoi=saved.roi->revision;
        reopen.definition=read.roi->GetDefinition();
        reopen.metadata=saved.roi->metadata;
        Require(editor->SendRequest({RoiEditingAction::Begin,reopen}).error==RoiError::None,
            "saved ellipse could not be reopened for editing");
        activate(RoiDrawingMode::EditControlPoint);
        const auto reopened=editor->GetState();
        Require(reopened.tool && reopened.tool->height==form.height && reopened.tool->radius==form.radius
            && displayPointCount(*main)==0 && displayPointCount(*slice)==6,
            "reopened ellipse lost its markers or exposed 3D controls");
        const auto spatialPress=eventAt(*main,{7.2,4.,4.},InteractionEventKind::PrimaryPress);
        Require(!host->binding.getIsActionAvailable("roi.control.edit",spatialPress)
            && !host->binding.onAction("roi.control.edit",spatialPress,{}).isHandled
            && !host->binding.getIsCaptureActive("roi.control.edit"),
            "a reopened slice primitive accepted a 3D handle press");
        rejectSpatialDraw();
        const auto afterSpatialEdit=editor->GetState();
        Require(afterSpatialEdit.undoCount==reopened.undoCount && afterSpatialEdit.tool
            && afterSpatialEdit.tool->localToSource==reopened.tool->localToSource
            && afterSpatialEdit.tool->radius==reopened.tool->radius && afterSpatialEdit.tool->depth==reopened.tool->depth,
            "a 3D drag changed a reopened slice primitive");
        drag(*slice,{7.2,4.,4.},{7.7,4.,4.});
        const auto updated=editor->GetState().tool.value();
        const auto& matrix=updated.localToSource;
        const auto rx=std::hypot(matrix[0],matrix[4],matrix[8]);
        const auto ry=std::hypot(matrix[1],matrix[5],matrix[9]);
        Require(updated.localToSource!=form.localToSource
            && (mode==RoiDrawingMode::SliceCircle
                ? updated.radius>form.radius && std::abs(rx-ry)<1e-9 && std::abs(rx-updated.radius)<1e-9
                : updated.radius==0. && std::abs(rx-ry)>.1),
            "reopened radial edit lost the saved circle or ellipse semantics");
    }

    for(const auto shape:{RoiShape::RoundedRectangle,RoiShape::Contour,RoiShape::Brush}){
        RoiPrimitive p;
        p.shape=shape;
        p.localToSource[3]=4.;p.localToSource[7]=4.;p.localToSource[11]=4.;
        if(shape==RoiShape::RoundedRectangle)p.roundedRectangle=RoiRoundedRectangleParams{{1.,1.},.2};
        if(shape==RoiShape::Contour)p.contours={{{-1.,-1.},{1.,-1.},{0.,1.}}};
        if(shape==RoiShape::Brush){p.radius=.4;p.height=1.;p.path={{4.,4.,4.},{5.,4.,4.}};}
        begin({{RoiNodeKind::Primitive,p}});
        activate(RoiDrawingMode::EditControlPoint);
        Require(displayPointCount(*slice)>0,"the owning slice lacked planar controls");
        scroll(5.);
        const auto off=eventAt(*slice,{4.,4.,5.},InteractionEventKind::PrimaryPress);
        Require(displayPointCount(*slice)==0 && !host->binding.onAction("roi.draw",off,{}).isHandled,
            "planar shape allowed editing outside its depth interval");
        scroll(4.);
    }

    for(const auto shape:{RoiShape::Sphere,RoiShape::Cylinder,RoiShape::Cone,RoiShape::EllipticCylinder}){
        RoiPrimitive p;p.shape=shape;p.origin={4.,4.,4.};p.radius=2.;p.height=shape==RoiShape::Sphere?0.:4.;
        if(shape==RoiShape::EllipticCylinder){
            p={};
            p.shape=shape;
            p.localToSource={2,0,0,4, 0,1.5,0,4, 0,0,1,4, 0,0,0,1};
            p.depth={-2.,2.};
        }
        begin({{RoiNodeKind::Primitive,p}});
        activate(RoiDrawingMode::EditControlPoint);
        scroll(5.);
        Require(displayPointCount(*slice)==5,"off-center section lost its center or radial controls");
        drag(*slice,{4.,4.,5.},{4.5,4.,5.});
        const auto translated=editor->GetState().tool.value();
        Require(translated.normal==p.normal && translated.height==p.height && translated.radius==p.radius
            && translated.depth==p.depth,"section center edited a radius, length, or axis");
        if(shape==RoiShape::EllipticCylinder)
            Require(translated.localToSource[3]>4.4 && translated.localToSource[11]==4.,
                "ellipse center did not translate in the current plane");
        else Require(translated.origin[0]>4.4 && translated.origin[2]==4.,"section center dragged out of plane");

        Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None,"section translate undo failed");
        const double sectionRadius=shape==RoiShape::Sphere?std::sqrt(3.):shape==RoiShape::Cone?.5:2.;
        drag(*slice,{4.+sectionRadius,4.,5.},{4.+sectionRadius+.5,4.,5.});
        const auto resized=editor->GetState().tool.value();
        const auto expected=shape==RoiShape::Sphere?std::hypot(sectionRadius+.5,1.)
            :shape==RoiShape::Cone?4.:2.5;
        Require(shape==RoiShape::EllipticCylinder?std::abs(resized.localToSource[0]-expected)<.03
            :std::abs(resized.radius-expected)<.06,"radial drag did not invert the slice intersection");
        Require(resized.normal==p.normal && resized.height==p.height,"radial drag tilted the primitive");
        scroll(8.);
        const auto off=eventAt(*slice,{4.,4.,8.},InteractionEventKind::PrimaryPress);
        Require(displayPointCount(*slice)==0 && !host->binding.onAction("roi.draw",off,{}).isHandled,
            "off-volume slice showed or accepted controls");
        scroll(4.);
    }

    begin({{RoiNodeKind::Primitive,ellipsoid}});
    RoiDrawingOptions brush;brush.brushRadius=.6;
    for(const auto mode:{RoiSelectionMode::Add,RoiSelectionMode::Intersect}){
        const auto before=editor->GetState();
        activate(RoiDrawingMode::SliceBrush,mode,brush);
        Require(editor->GetState().previewRevision==before.previewRevision && editor->GetState().tool->shape==before.tool->shape,
            "brush configuration replaced the draft before the stroke");
        drag(*slice,{3.,4.,4.},{4.,4.,4.});
        const auto stroke=editor->GetState();
        Require(stroke.selection==mode && stroke.draft->nodes.back().kind==
            (mode==RoiSelectionMode::Add?RoiNodeKind::Union:RoiNodeKind::Intersection),"brush overwrote the selected Boolean");
    }
    drag(*slice,{3.,4.,4.},{4.,4.,4.},true);
    Require(editor->GetState().draft->nodes.back().kind==RoiNodeKind::Difference
        && editor->GetState().selection==RoiSelectionMode::Intersect,"Shift erase leaked into subsequent strokes");

    // Start in Replace, the workbench default. The unrelated strokes must
    // remain separate and survive the draft-to-published overlay handoff.
    begin({{RoiNodeKind::Empty}});
    scroll(4.);
    activate(RoiDrawingMode::SliceBrush,RoiSelectionMode::Replace,brush);
    drag(*slice,{2.,2.,4.},{6.,2.,4.});
    const auto press=eventAt(*slice,{2.,6.,4.},InteractionEventKind::PrimaryPress);
    auto move=eventAt(*slice,{6.,6.,4.},InteractionEventKind::PointerMove);
    Require(host->binding.onAction("roi.draw",press,{}).isHandled
        && host->binding.onAction("roi.draw",move,{}).isSucceeded,"second slice brush did not start");
    const auto bothStrokes=[&](const RoiReadSnapshot& read) {
        RoiMaskRequest request;
        request.region.size={9,9,9};
        const auto mask=read->GetMaskChunk(request);
        const auto contains=[&](int y){return mask.values.at(4*81+y*9+4)!=0;};
        return mask.error==RoiError::None && mask.isComplete && contains(2) && contains(6) && !contains(4);
    };
    Require(bothStrokes(editor->GetState().preview),"held stroke dropped the previous mask segment");
    move.eventKind=InteractionEventKind::PrimaryRelease;
    Require(host->binding.onAction("roi.draw",move,{}).isSucceeded
        && bothStrokes(editor->GetState().preview),"released stroke dropped the previous mask segment");
    const auto bothContours=[&] {
        PumpEditor(*editor,[&]{return editor->GetState().displayStatus!=RoiDisplayStatus::Updating;});
        bool low=false,high=false;
        auto* actors=slice->renderer->GetActors();
        actors->InitTraversal();
        while (auto* actor=actors->GetNextActor()) {
            if (!actor->GetVisibility() || IsRoiXrayActor(actor) || !actor->GetMapper()) continue;
            auto* poly=vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0,0));
            if (!poly || !poly->GetNumberOfLines()) continue;
            auto* lines=poly->GetLines();
            lines->InitTraversal();
            vtkIdType count=0;
            const vtkIdType* points=nullptr;
            while (lines->GetNextCell(count,points)) {
                if (count<2) continue;
                double first[3],last[3];
                poly->GetPoint(points[0],first);
                poly->GetPoint(points[count-1],last);
                low|=first[1]<3. && last[1]<3.;
                high|=first[1]>5. && last[1]>5.;
            }
        }
        return low && high;
    };
    Require(bothContours(),"slice draft contour dropped a brush stroke");
    const auto published=editor->SendRequest({RoiEditingAction::Commit});
    Require(published.roi && published.error==RoiError::None,"two-stroke brush failed to publish");
    const auto stored=data->GetRoi(data->GetDataGraph(),published.roi->revision,source);
    Require(stored.roi && bothStrokes(stored.roi) && bothContours(),"published slice brush dropped a stroke");
    RoiEditingRequest hideBrush;
    hideBrush.action=RoiEditingAction::SetVisible;
    hideBrush.roi=published.roi->revision;
    hideBrush.isVisible=false;
    Require(editor->SendRequest(hideBrush).error==RoiError::None,"published brush cleanup failed");
    begin({{RoiNodeKind::Primitive,ellipsoid}});

    // A viewport radius change only configures the next brush stroke.
    for(const auto mode:{RoiDrawingMode::SliceBrush,RoiDrawingMode::VisibleBrush}){
        activate(mode,RoiSelectionMode::Intersect,brush);
        const auto before=editor->GetState();
        auto wheel=eventAt(mode==RoiDrawingMode::SliceBrush?*slice:*main,
            {4.,4.,4.},InteractionEventKind::WheelForward);
        Require(!host->binding.getIsActionAvailable("roi.brush.radius",wheel),"plain wheel was claimed by ROI");
        wheel.isShiftDown=true;
        auto other=wheel;
        other.viewId=mode==RoiDrawingMode::SliceBrush?main->view.id:slice->view.id;
        Require(!host->binding.getIsActionAvailable("roi.brush.radius",other),"brush claimed a wheel on another view class");
        Require(host->binding.getIsActionAvailable("roi.brush.radius",wheel)
            && host->binding.onAction("roi.brush.radius",wheel,{}).isPropagationStopped,
            "shift wheel did not reach the active brush");
        const auto increased=editor->GetState();
        Require(increased.drawingBrushRadius && *increased.drawingBrushRadius>*before.drawingBrushRadius
            && increased.preview==before.preview && increased.previewRevision==before.previewRevision
            && increased.selection==before.selection && increased.undoCount==before.undoCount,
            "radius adjustment edited the existing selection or stroke");
        wheel.eventKind=InteractionEventKind::WheelBackward;
        Require(host->binding.onAction("roi.brush.radius",wheel,{}).isHandled
            && std::abs(editor->GetState().drawingBrushRadius.value()-.6)<1e-12,
            "reverse wheel did not restore the brush radius");
        Require(editor->SendRequest({RoiEditingAction::EndDrawing}).error==RoiError::None
            && !host->binding.getIsActionAvailable("roi.brush.radius",wheel)
            && !editor->GetState().drawingBrushRadius,"ended brush retained its wheel binding");
    }

    // A formal surface writes depth even when it is intentionally excluded from
    // the generic picker. Start a real stroke with the camera looking along Z.
    vtkNew<vtkCubeSource> surface;
    surface->SetBounds(1., 7., 1., 7., 6., 7.);
    vtkNew<vtkPolyDataMapper> surfaceMapper;
    surfaceMapper->SetInputConnection(surface->GetOutputPort());
    vtkNew<vtkActor> surfaceActor;
    surfaceActor->SetMapper(surfaceMapper);
    surfaceActor->PickableOff();
    main->renderer->AddActor(surfaceActor);
    const auto brushDepth = [&] {
        begin({{RoiNodeKind::Empty}});
        activate(RoiDrawingMode::VisibleBrush, RoiSelectionMode::Replace, brush);
        main->window->Render();
        drag(*main, {3., 4., 4.}, {5., 4., 4.});
        const auto state = editor->GetState();
        Require(state.tool && state.tool->shape == RoiShape::Brush && state.tool->path.size() >= 2,
            "the visible 3D brush did not produce a path");
        return state.tool->path;
    };
    const auto onSurface = brushDepth();
    Require(std::all_of(onSurface.begin(), onSurface.end(), [](const auto& point) {
        return std::abs(point[2] - 7.) < .01;
    }), "the 3D brush missed the rendered front face of the non-pickable surface");
    main->renderer->RemoveActor(surfaceActor);
    const auto fallback = brushDepth();
    Require(std::all_of(fallback.begin(), fallback.end(), [](const auto& point) {
        return std::abs(point[2] - 4.) < .01;
    }), "the 3D brush lost the center-plane fallback when no opaque surface was rendered");

    for(const auto mode:{RoiDrawingMode::SliceContour,RoiDrawingMode::ProjectedContour}){
        begin({{RoiNodeKind::Empty}});
        activate(mode,RoiSelectionMode::Intersect);
        const auto& view=mode==RoiDrawingMode::SliceContour?*slice:*main;
        const bool ctrl=mode==RoiDrawingMode::ProjectedContour;
        const std::array<double,3> first{2.,2.,4.},second{6.,2.,4.},third{6.,6.,4.};
        click(view,first,ctrl);click(view,second,ctrl);click(view,third,ctrl);
        Require(editor->GetState().undoCount==0 && editor->GetState().draft->nodes.front().kind==RoiNodeKind::Empty,
            "open polygon changed the draft");
        InteractionEvent key;key.viewId=view.view.id;key.eventKind=InteractionEventKind::KeyPress;
        Require(host->binding.onAction("interaction.confirm",key,{}).isSucceeded,"Enter did not close the polygon");
        auto drawn=editor->GetState();
        Require(drawn.undoCount==1 && drawn.tool && drawn.tool->contours.front().size()==3,
            "closed polygon lost vertices or first-stroke semantics");
        activate(RoiDrawingMode::EditControlPoint);
        click(view,{4.,2.4,4.});
        const auto& before=drawn.tool->contours.front();
        const auto after=editor->GetState().tool->contours.front();
        Require(after.size()==4 && after[0]==before[0] && after[2]==before[1] && after[3]==before[2],
            "nearest-edge insert changed the original vertex order");
        const double dx=before[1][0]-before[0][0],dy=before[1][1]-before[0][1];
        const double x=after[1][0]-before[0][0],y=after[1][1]-before[0][1];
        const double along=x*dx+y*dy;
        Require(std::abs(x*dy-y*dx)<1e-9 && along>0. && along<dx*dx+dy*dy,
            "nearest-edge insert did not project to the interior of the closest edge");
        activate(mode);
        click(view,first);click(view,second);click(view,third);click(view,first);
        Require(editor->GetState().tool->contours.front().size()==3,"click on first vertex did not close");
        click(view,first);click(view,second);click(view,third);click(view,third,ctrl,true);
        Require(editor->GetState().tool->contours.front().size()==3,"double-click duplicated a polygon endpoint");
        const auto beforeCancel=editor->GetState().undoCount;
        click(view,first);click(view,second);
        const auto secondary=eventAt(view,second,InteractionEventKind::SecondaryPress);
        Require(host->binding.onAction("roi.polygon.cancel",secondary,{}).isHandled
            && editor->GetState().undoCount==beforeCancel,"right-click committed an open polygon");
        click(view,first);click(view,second);
        key.eventKind=InteractionEventKind::Cancel;
        Require(host->binding.onAction("roi.draw",key,{}).isHandled
            && editor->GetState().undoCount==beforeCancel,"Escape committed an open polygon");
        const auto firstDrag=eventAt(view,first,InteractionEventKind::PrimaryPress,false,ctrl);
        Require(host->binding.onAction("roi.draw",firstDrag,{}).isHandled,"lasso press missed");
        for(const auto& point:{second,third}){
            const auto move=eventAt(view,point,InteractionEventKind::PointerMove,false,ctrl);
            Require(host->binding.onAction("roi.draw",move,{}).isSucceeded,"lasso path was rejected");
        }
        const auto release=eventAt(view,{2.,6.,4.},InteractionEventKind::PrimaryRelease,false,ctrl);
        Require(host->binding.onAction("roi.draw",release,{}).isSucceeded
            && editor->GetState().tool->contours.front().size()==4,"drag lasso did not close on release");

    }

    RoiPrimitive path;path.shape=RoiShape::Brush;path.radius=.4;path.path={{2.,2.,4.},{6.,2.,4.}};
    begin({{RoiNodeKind::Primitive,path}});
    activate(RoiDrawingMode::EditControlPoint);
    main->window->Render();
    const auto remove=eventAt(*main,path.path[1],InteractionEventKind::PrimaryPress,false,true);
    Require(host->binding.onAction("roi.control.edit",remove,{}).isHandled
        && editor->GetState().tool->path.size()==1,"Ctrl+click did not delete a 3D brush point");
    const auto last=eventAt(*main,path.path.front(),InteractionEventKind::PrimaryPress,false,true);
    Require(host->binding.onAction("roi.control.edit",last,{}).isHandled
        && editor->GetState().tool->path.size()==1,"Ctrl+click deleted the final brush point");

    begin({{RoiNodeKind::Empty}});
    activate(RoiDrawingMode::Seed);
    const auto seed=eventAt(*slice,{3.2,4.3,4.},InteractionEventKind::PrimaryPress);
    Require(host->binding.onAction("roi.draw",seed,{}).isSucceeded
        && editor->GetState().pickedSeed==std::array<double,3>{3.,4.,4.}
        && !editor->GetState().isComputing,"seed pick required a running operation or did not snap to a voxel");
    for(const auto mode:{RoiThresholdMode::SeedGrow,RoiThresholdMode::Crack}){
        RoiOperationRequest operation;
        RoiThresholdParams parameters;
        parameters.mode=mode;
        parameters.range={0.,2.};
        parameters.seeds={*editor->GetState().pickedSeed};
        if(mode==RoiThresholdMode::SeedGrow)parameters.grow=RoiGrowParams{};
        else parameters.crack=RoiCrackParams{};
        operation.params=parameters;
        Require(editor->SendOperationAsync(operation,true).status==RoiEditingAdmissionStatus::Accepted,
            "picked seed did not admit its operation");
        WaitOperation(*editor);
        Require(editor->GetState().operation.error==RoiError::None && editor->GetState().preview->GetContains({3.,4.,4.}),
            "picked seed did not produce a source-domain preview");
    }
    Require(DetachEditor(*editor),"gesture fixture detach failed");
}

// 2D Box 控制点重设计回归（纯追加）：正交/旋转 Box 的 9 点排布、边中点单轴推拉、
// 斜切非四边形回退、极窄截面与层级视觉常量。
void TestSliceBoxHandleLayout()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),729,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto top=std::make_shared<View>("top",HostRenderViewRole::TopDownSlice);
    auto side=std::make_shared<View>("side",HostRenderViewRole::FrontBackSlice);
    auto left=std::make_shared<View>("left",HostRenderViewRole::LeftRightSlice);
    for(auto* view:{main.get(),top.get(),side.get(),left.get()}){
        view->source=source;
        view->cursor={4.,4.,4.};
        view->window->SetSize(400,400);
        // 像素回归需要可读回的单采样帧缓冲（离屏 FBO）。
        view->window->SetMultiSamples(0);
        auto* camera=view->renderer->GetActiveCamera();
        camera->SetFocalPoint(4.,4.,4.);
        if(view==side.get()){camera->SetPosition(4.,24.,4.);camera->SetViewUp(0.,0.,1.);}
        else if(view==left.get()){camera->SetPosition(24.,4.,4.);camera->SetViewUp(0.,1.,0.);}
        else{camera->SetPosition(4.,4.,20.);camera->SetViewUp(0.,1.,0.);}
        camera->ParallelProjectionOn();
        camera->SetParallelScale(8.);
        camera->SetClippingRange(.1,100.);
    }
    views->views={{"main",main},{"top",top},{"side",side},{"left",left}};
    auto host=std::make_shared<Controller>();
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main","top","side","left"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context),"box layout fixture attach failed");

    const auto begin=[&](const RoiPrimitive& primitive){
        if(editor->GetState().hasDraft)Require(editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"box layout cancel failed");
        RoiRequest draft;draft.metadata.name="box handles";draft.definition={source,{{RoiNodeKind::Primitive,primitive}}};
        Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"box layout begin failed");
        RoiEditingRequest editing;editing.action=RoiEditingAction::BeginDrawing;editing.drawing=RoiDrawingMode::EditControlPoint;
        editing.selection=RoiSelectionMode::Replace;
        Require(editor->SendRequest(editing).error==RoiError::None,"box layout edit activation failed");
    };
    const auto eventAt=[&](const View& view,const std::array<double,3>& point,InteractionEventKind kind){
        view.renderer->SetWorldPoint(point[0],point[1],point[2],1.);
        view.renderer->WorldToDisplay();
        const auto* display=view.renderer->GetDisplayPoint();
        InteractionEvent event;event.viewId=view.view.id;event.eventKind=kind;
        event.x=static_cast<int>(std::lround(display[0]));event.y=static_cast<int>(std::lround(display[1]));
        return event;
    };
    const auto drag=[&](const View& view,const std::array<double,3>& from,const std::array<double,3>& to){
        const auto press=eventAt(view,from,InteractionEventKind::PrimaryPress);
        const auto move=eventAt(view,to,InteractionEventKind::PointerMove);
        auto release=move;release.eventKind=InteractionEventKind::PrimaryRelease;
        Require(host->binding.onAction("roi.draw",press,{}).isHandled,"box handle press missed");
        Require(host->binding.onAction("roi.draw",move,{}).isSucceeded,"box handle move failed");
        Require(host->binding.onAction("roi.draw",release,{}).isSucceeded,"box handle release failed");
    };
    const auto near=[](const std::array<double,3>& a,const std::array<double,3>& b,double tolerance=1e-6){
        for(int axis=0;axis<3;++axis)if(std::abs(a[axis]-b[axis])>tolerance)return false;
        return true;
    };
    const auto handlePoints=[&](const View& view){
        std::vector<std::array<double,3>> result;
        auto* actors=view.renderer->GetActors();actors->InitTraversal();
        while(auto* actor=actors->GetNextActor()){
            auto* mapper=vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
            auto* geometry=mapper?mapper->GetInput():nullptr;
            if(!actor->GetVisibility() || !geometry
                || !actor->GetProperty()->GetRenderPointsAsSpheres()
                || actor->GetProperty()->GetPointSize()<RoiHandleStyle::center2DCoreSize)continue;
            for(vtkIdType i=0;i<geometry->GetNumberOfPoints();++i){
                std::array<double,3> point{};geometry->GetPoint(i,point.data());result.push_back(point);
            }
        }
        return result;
    };
    const auto contains=[&](const std::vector<std::array<double,3>>& points,const std::array<double,3>& expected){
        return std::any_of(points.begin(),points.end(),[&](const auto& point){return near(point,expected);});
    };
    const auto columnLength=[](const RoiPrimitive& primitive,int axis){
        return std::hypot(primitive.localToSource[axis],primitive.localToSource[4+axis],primitive.localToSource[8+axis]);
    };

    RoiPrimitive box;box.shape=RoiShape::Box;
    box.localToSource={2,0,0,4, 0,1.5,0,4, 0,0,1,4, 0,0,0,1};

    // 正交切片：四边形截面 = 4 角点 + 4 边中点 + 1 中心。
    begin(box);
    const auto nine=handlePoints(*top);
    Require(nine.size()==9,"2D Box quad section must expose 9 handles");
    const std::array<std::array<double,3>,4> corners{{{2.,2.5,4.},{6.,2.5,4.},{6.,5.5,4.},{2.,5.5,4.}}};
    for(const auto& corner:corners)Require(contains(nine,corner),"2D Box quad section lost a corner handle");
    const std::array<std::array<double,3>,4> middles{{{4.,2.5,4.},{6.,4.,4.},{4.,5.5,4.},{2.,4.,4.}}};
    for(const auto& middle:middles)Require(contains(nine,middle),"2D Box quad section lost an edge midpoint handle");
    Require(contains(nine,{4.,4.,4.}),"2D Box quad section lost its center handle");

    // 边中点单轴推拉：只推动 +X 面，对面与其余两轴保持不动，中心随面前移一半。
    // 拖拽坐标按整数像素回投，长度/中心给 0.06 源单位容差；不变量（其余轴、对面）仍按位判定。
    constexpr double dragTolerance=.06;
    begin(box);
    drag(*top,{6.,4.,4.},{6.5,4.,4.});
    const auto pushed=editor->GetState().tool.value();
    Require(pushed.shape==RoiShape::Box,"edge midpoint drag lost the Box shape");
    Require(std::abs(columnLength(pushed,0)-2.25)<dragTolerance,"edge midpoint drag did not push exactly the mapped face");
    Require(std::abs(columnLength(pushed,1)-1.5)<1e-9 && std::abs(columnLength(pushed,2)-1.)<1e-9,
        "edge midpoint drag scaled an unrelated axis");
    Require(std::abs(pushed.localToSource[3]-4.25)<dragTolerance && std::abs(pushed.localToSource[7]-4.)<1e-9
        && std::abs(pushed.localToSource[11]-4.)<1e-9,"edge midpoint drag moved the center off its single axis");
    Require(std::abs((pushed.localToSource[3]-columnLength(pushed,0))-2.)<1e-9,
        "edge midpoint drag moved the opposite face");

    // 中心平移点：只改中心，不改尺寸。
    begin(box);
    drag(*top,{4.,4.,4.},{4.5,4.,4.});
    const auto translated=editor->GetState().tool.value();
    Require(std::abs(translated.localToSource[3]-4.5)<dragTolerance && std::abs(translated.localToSource[7]-4.)<1e-9,
        "center handle did not translate inside the slice plane");
    Require(std::abs(columnLength(translated,0)-2.)<1e-9 && std::abs(columnLength(translated,1)-1.5)<1e-9
        && std::abs(columnLength(translated,2)-1.)<1e-9,"center handle changed the box size");

    // 角点：保留对角双轴缩放，第三轴不动。
    begin(box);
    drag(*top,{2.,2.5,4.},{1.5,2.,4.});
    const auto cornerEdited=editor->GetState().tool.value();
    Require(std::abs(columnLength(cornerEdited,0)-2.25)<dragTolerance && std::abs(columnLength(cornerEdited,1)-1.75)<dragTolerance
        && std::abs(columnLength(cornerEdited,2)-1.)<1e-9,"corner handle lost its diagonal two-axis scaling");
    Require(std::abs(cornerEdited.localToSource[3]-3.75)<dragTolerance && std::abs(cornerEdited.localToSource[7]-3.75)<dragTolerance
        && std::abs(cornerEdited.localToSource[11]-4.)<1e-9,"corner handle moved the wrong anchor");

    // 绕 Z 30° 的 Box + 前视（y 法向）切片：边中点按局部轴单轴推拉，对面固定、其余轴不变。
    const double angle=30.*vtkMath::Pi()/180.;
    const double cosine=std::cos(angle),sine=std::sin(angle);
    RoiPrimitive rotated;rotated.shape=RoiShape::Box;
    rotated.localToSource={2*cosine,-1.5*sine,0,4, 2*sine,1.5*cosine,0,4, 0,0,1,4, 0,0,0,1};
    begin(rotated);
    const auto rotatedHandles=handlePoints(*side);
    Require(rotatedHandles.size()==9,"rotated Box section must expose 9 handles");
    // +X' 面在 y=4 上的截线中点：局部 (1, ty, 0)，ty 由切面方程确定。
    const double ty=-2.*sine/(1.5*cosine);
    const std::array<double,3> faceMidpoint{4.+2.*cosine-1.5*sine*ty,4.,4.};
    Require(contains(rotatedHandles,faceMidpoint),"rotated Box section lost its +X face midpoint");
    drag(*side,faceMidpoint,{faceMidpoint[0]+.5,faceMidpoint[1],faceMidpoint[2]});
    const auto rotatedPushed=editor->GetState().tool.value();
    Require(std::abs(columnLength(rotatedPushed,0)-(2.+.25*cosine))<dragTolerance,
        "rotated Box face handle did not push along its local axis");
    Require(std::abs(columnLength(rotatedPushed,1)-1.5)<1e-9 && std::abs(columnLength(rotatedPushed,2)-1.)<1e-9,
        "rotated Box face handle scaled an unrelated axis");
    Require(std::abs(rotatedPushed.localToSource[3]-(4.+.25*cosine*cosine))<dragTolerance
        && std::abs(rotatedPushed.localToSource[7]-(4.+.25*cosine*sine))<dragTolerance
        && std::abs(rotatedPushed.localToSource[11]-4.)<1e-9,
        "rotated Box face handle moved the center by the wrong half-step");

    // 绕 X 30° 的 Box + 左视（x 法向）切片：第三向正交切片同样按局部轴单轴推拉。
    RoiPrimitive rolled;rolled.shape=RoiShape::Box;
    rolled.localToSource={2,0,0,4, 0,1.5*cosine,-sine,4, 0,1.5*sine,cosine,4, 0,0,0,1};
    begin(rolled);
    const auto rolledHandles=handlePoints(*left);
    Require(rolledHandles.size()==9,"left-view Box section must expose 9 handles");
    const std::array<double,3> rolledMidpoint{4.,4.+1.5*cosine,4.+1.5*sine};
    Require(contains(rolledHandles,rolledMidpoint),"left-view Box section lost its +Y face midpoint");
    const std::array<double,3> rolledNormal{0.,cosine,sine};
    drag(*left,rolledMidpoint,{rolledMidpoint[0],rolledMidpoint[1]+.5*rolledNormal[1],rolledMidpoint[2]+.5*rolledNormal[2]});
    const auto rolledPushed=editor->GetState().tool.value();
    Require(std::abs(columnLength(rolledPushed,1)-1.75)<dragTolerance,
        "left-view Box face handle did not push along its local axis");
    Require(std::abs(columnLength(rolledPushed,0)-2.)<1e-9 && std::abs(columnLength(rolledPushed,2)-1.)<1e-9,
        "left-view Box face handle scaled an unrelated axis");
    Require(std::abs(rolledPushed.localToSource[3]-4.)<1e-9
        && std::abs(rolledPushed.localToSource[7]-(4.+.25*cosine))<dragTolerance
        && std::abs(rolledPushed.localToSource[11]-(4.+.25*sine))<dragTolerance,
        "left-view Box face handle moved the center by the wrong half-step");

    // 斜切非四边形：绕 Z 20° 再绕 X 30°，顶视切片切到全部 6 个面 → 有序交点顶点 + 1 中心。
    const double rz=20.*vtkMath::Pi()/180.,rx=30.*vtkMath::Pi()/180.;
    const double cz=std::cos(rz),sz=std::sin(rz),cx=std::cos(rx),sx=std::sin(rx);
    const std::array<double,9> rotation{cz,-sz,0., cx*sz,cx*cz,-sx, sx*sz,sx*cz,cx};
    RoiPrimitive tilted;tilted.shape=RoiShape::Box;tilted.localToSource={};
    for(int row=0;row<3;++row){
        tilted.localToSource[row*4+0]=rotation[static_cast<std::size_t>(row*3+0)]*2.;
        tilted.localToSource[row*4+1]=rotation[static_cast<std::size_t>(row*3+1)]*1.5;
        tilted.localToSource[row*4+2]=rotation[static_cast<std::size_t>(row*3+2)]*1.;
        tilted.localToSource[row*4+3]=4.;
    }
    tilted.localToSource[15]=1.;
    begin(tilted);
    const auto hexagon=handlePoints(*top);
    Require(hexagon.size()==7,"tilted Box section must fall back to ordered vertices plus one center");
    for(const auto& point:hexagon)Require(std::abs(point[2]-4.)<1e-6,"tilted Box fallback handle left the slice plane");
    for(std::size_t i=0;i<hexagon.size();++i)for(std::size_t j=i+1;j<hexagon.size();++j)
        Require(!near(hexagon[i],hexagon[j],1e-3),"tilted Box fallback produced coincident handles");
    bool centreFound=false;
    for(std::size_t c=0;c<hexagon.size() && !centreFound;++c){
        std::array<double,3> average{};
        for(std::size_t i=0;i<hexagon.size();++i)if(i!=c)for(int axis=0;axis<3;++axis)average[axis]+=hexagon[i][axis]/6.;
        centreFound=near(hexagon[c],average);
    }
    Require(centreFound,"tilted Box fallback center is not the section centroid");
    const std::array<double,3> vertexHandle=hexagon.front();
    drag(*top,vertexHandle,{vertexHandle[0]+.3,vertexHandle[1]+.2,vertexHandle[2]});
    const auto tiltedEdited=editor->GetState().tool.value();
    Require(tiltedEdited.localToSource!=tilted.localToSource,"tilted Box fallback vertex is not draggable");

    // 极窄截面：短于最长边 5% 的面不再生成贴在一起的中点，角点仍可拾取。
    RoiPrimitive narrow;narrow.shape=RoiShape::Box;
    narrow.localToSource={2,0,0,4, 0,.02,0,4, 0,0,1,4, 0,0,0,1};
    begin(narrow);
    const auto narrowHandles=handlePoints(*top);
    Require(narrowHandles.size()==7,"narrow Box section must drop only its sub-5% face midpoints");
    const std::array<std::array<double,3>,4> narrowCorners{{{2.,3.98,4.},{6.,3.98,4.},{6.,4.02,4.},{2.,4.02,4.}}};
    for(const auto& corner:narrowCorners)Require(contains(narrowHandles,corner),"narrow Box section lost a corner handle");
    Require(contains(narrowHandles,{4.,3.98,4.}) && contains(narrowHandles,{4.,4.02,4.}),
        "narrow Box section lost its long-side midpoints");
    Require(!contains(narrowHandles,{2.,4.,4.}) && !contains(narrowHandles,{6.,4.,4.}),
        "narrow Box section kept glued short-side midpoints");
    drag(*top,{4.,4.,4.},{4.5,4.,4.});
    const auto narrowMoved=editor->GetState().tool.value();
    Require(std::abs(narrowMoved.localToSource[3]-4.5)<dragTolerance && std::abs(columnLength(narrowMoved,1)-.02)<1e-12,
        "narrow Box section center is not draggable");

    // 负向面（−X）单轴推拉：向外拖只移动 −X 面，对面 +X 固定。
    begin(box);
    drag(*top,{2.,4.,4.},{1.5,4.,4.});
    const auto negativeOut=editor->GetState().tool.value();
    Require(std::abs(columnLength(negativeOut,0)-2.25)<dragTolerance
        && std::abs(negativeOut.localToSource[3]-3.75)<dragTolerance,
        "negative face outward push did not move only the −X face");
    Require(std::abs((negativeOut.localToSource[3]+columnLength(negativeOut,0))-6.)<1e-9
        && std::abs(negativeOut.localToSource[7]-4.)<1e-9 && std::abs(negativeOut.localToSource[11]-4.)<1e-9
        && std::abs(columnLength(negativeOut,1)-1.5)<1e-9 && std::abs(columnLength(negativeOut,2)-1.)<1e-9,
        "negative face outward push moved the opposite +X face or an unrelated axis");
    // 向内推拉：−X 面右移，中心随面移动一半，+X 面仍固定。
    begin(box);
    drag(*top,{2.,4.,4.},{2.5,4.,4.});
    const auto negativeIn=editor->GetState().tool.value();
    Require(std::abs(columnLength(negativeIn,0)-1.75)<dragTolerance
        && std::abs(negativeIn.localToSource[3]-4.25)<dragTolerance,
        "negative face inward push did not move only the −X face");
    Require(std::abs((negativeIn.localToSource[3]+columnLength(negativeIn,0))-6.)<1e-9
        && std::abs(negativeIn.localToSource[7]-4.)<1e-9 && std::abs(negativeIn.localToSource[11]-4.)<1e-9,
        "negative face inward push moved the opposite +X face");

    // 绕 X 90° 的 Box：局部切面法向 (0,1,0) 与源切片法向 (0,0,1) 垂直，
    // 极角排序必须基于局部法向，否则退化并入错误顺序。
    RoiPrimitive upright;upright.shape=RoiShape::Box;
    upright.localToSource={2,0,0,4, 0,0,-1,4, 0,1.5,0,4, 0,0,0,1};
    begin(upright);
    const auto uprightHandles=handlePoints(*top);
    Require(uprightHandles.size()==9,"90-degree Box section must expose 9 handles");
    const std::array<std::array<double,3>,4> uprightCorners{{{2.,3.,4.},{6.,3.,4.},{6.,5.,4.},{2.,5.,4.}}};
    const std::array<std::array<double,3>,4> uprightMiddles{{{4.,3.,4.},{6.,4.,4.},{4.,5.,4.},{2.,4.,4.}}};
    for(std::size_t i=0;i<uprightCorners.size();++i)
        Require(near(uprightHandles[i],uprightCorners[i],1e-6),
            "90-degree Box section lost its perimeter-ordered corners");
    for(std::size_t i=0;i<uprightMiddles.size();++i)
        Require(near(uprightHandles[4+i],uprightMiddles[i],1e-6),
            "90-degree Box section lost its perimeter-ordered face midpoints");
    Require(near(uprightHandles[8],{4.,4.,4.},1e-6),"90-degree Box section lost its center");
    drag(*top,{6.,4.,4.},{6.5,4.,4.});
    const auto uprightPushed=editor->GetState().tool.value();
    Require(std::abs(columnLength(uprightPushed,0)-2.25)<dragTolerance
        && std::abs(uprightPushed.localToSource[3]-4.25)<dragTolerance,
        "90-degree Box face handle did not push along its local axis");
    Require(std::abs(columnLength(uprightPushed,1)-1.5)<1e-9 && std::abs(columnLength(uprightPushed,2)-1.)<1e-9
        && std::abs(uprightPushed.localToSource[7]-4.)<1e-9 && std::abs(uprightPushed.localToSource[11]-4.)<1e-9,
        "90-degree Box face handle scaled an unrelated axis");

    // 默认边界模式（allOnTop=false）下的真实像素回归：彩色核心必须覆盖在暗边之上，
    // 不能被 RenderPointsAsSpheres 的球冠深度前移吞掉。
    begin(box);
    top->window->Render();
    const auto capture=[&](const View& view){
        vtkNew<vtkWindowToImageFilter> filter;
        filter->SetInput(view.window);
        filter->SetInputBufferTypeToRGBA();
        filter->ReadFrontBufferOff();
        filter->Update();
        auto* image=filter->GetOutput();
        int dims[3]{};
        image->GetDimensions(dims);
        const int width=dims[0],height=dims[1];
        std::vector<unsigned char> pixels(static_cast<std::size_t>(width)*static_cast<std::size_t>(height)*4,0);
        std::copy_n(static_cast<const unsigned char*>(image->GetScalarPointer()),pixels.size(),pixels.begin());
        return std::make_tuple(std::move(pixels),width,height);
    };
    const auto samplePixel=[&](const std::tuple<std::vector<unsigned char>,int,int>& shot,int x,int y){
        const auto& pixels=std::get<0>(shot);
        const int width=std::get<1>(shot),height=std::get<2>(shot);
        if(x<0 || y<0 || x>=width || y>=height)return std::array<int,3>{-1,-1,-1};
        // vtkWindowToImageFilter 的行序与 glReadPixels/WorldToDisplay 一致：第 0 行在底部，
        // 因此图像行号就是显示坐标 y，不能做垂直翻转。
        const auto at=(static_cast<std::size_t>(y)*static_cast<std::size_t>(width)
            +static_cast<std::size_t>(x))*4;
        return std::array<int,3>{static_cast<int>(pixels[at]),static_cast<int>(pixels[at+1]),
            static_cast<int>(pixels[at+2])};
    };
    const auto displayOf=[&](const View& view,const std::array<double,3>& world){
        view.renderer->SetWorldPoint(world[0],world[1],world[2],1.);
        view.renderer->WorldToDisplay();
        const auto* display=view.renderer->GetDisplayPoint();
        return std::array<int,2>{static_cast<int>(std::lround(display[0])),
            static_cast<int>(std::lround(display[1]))};
    };
    const auto rgbOf=[](const std::array<double,3>& colour){
        return std::array<int,3>{static_cast<int>(std::lround(colour[0]*255.)),
            static_cast<int>(std::lround(colour[1]*255.)),static_cast<int>(std::lround(colour[2]*255.))};
    };
    const std::array<std::array<int,3>,5> palette{{
        {0,0,0},                               // 0 背景：该离屏渲染窗口清屏为黑
        rgbOf(RoiHandleStyle::halo),           // 1 深炭灰描边
        rgbOf(RoiHandleStyle::normal),         // 2 琥珀边中点
        rgbOf(RoiHandleStyle::cornerNormal),   // 3 清雅浅金角点
        rgbOf(RoiHandleStyle::centerNormal)    // 4 冰蓝中心
    }};
    const auto classify=[&](const std::array<int,3>& sample){
        std::size_t best=0;
        long long bestDistance=std::numeric_limits<long long>::max();
        for(std::size_t i=0;i<palette.size();++i){
            const long long dx=sample[0]-palette[i][0],dy=sample[1]-palette[i][1],dz=sample[2]-palette[i][2];
            const long long distance=dx*dx+dy*dy+dz*dz;
            if(distance<bestDistance){bestDistance=distance;best=i;}
        }
        return std::make_pair(best,bestDistance);
    };
    const auto shot=capture(*top);
    const auto coreColour=[&](const std::array<double,3>& world,std::size_t expected,const char* message){
        const auto display=displayOf(*top,world);
        const auto sample=samplePixel(shot,display[0],display[1]);
        const auto result=classify(sample);
        if(result.first!=expected || result.second>1600)
            std::cerr<<"STYLE_PIXEL world="<<world[0]<<","<<world[1]<<","<<world[2]
                <<" display="<<display[0]<<","<<display[1]
                <<" rgb="<<sample[0]<<","<<sample[1]<<","<<sample[2]
                <<" nearest="<<result.first<<" distance="<<result.second<<'\n';
        Require(result.first==expected && result.second<=1600,message);
    };
    coreColour({6.,4.,4.},2,"2D edge midpoint core must render amber above its halo");
    coreColour({2.,2.5,4.},3,"2D corner core must render pale gold above its halo");
    coreColour({4.,4.,4.},4,"2D center core must render ice blue above its halo");
    // 暗边仍可分辨：核心外侧一圈深炭灰像素（与黑色背景和彩色核心都能区分）。
    int haloPixels=0;
    const auto edgeDisplay=displayOf(*top,{6.,4.,4.});
    for(int dy=-6;dy<=6;++dy)for(int dx=-6;dx<=6;++dx){
        const auto sample=samplePixel(shot,edgeDisplay[0]+dx,edgeDisplay[1]+dy);
        if(sample[0]<0)continue;
        const auto result=classify(sample);
        if(result.first==1 && result.second<=900)++haloPixels;
    }
    Require(haloPixels>=2,"2D handle halo must remain distinguishable around the core");

    // 非对称位置验证：Box 中心移到 y=3（画面上方），中心/边中点/角点落在非垂直对称
    // 的屏幕行；若行号被垂直翻转，这些采样会落到黑色背景而失败。
    RoiPrimitive offsetBox;offsetBox.shape=RoiShape::Box;
    offsetBox.localToSource={2,0,0,4, 0,1.5,0,3, 0,0,1,4, 0,0,0,1};
    begin(offsetBox);
    top->window->Render();
    const auto offsetShot=capture(*top);
    const auto offsetColour=[&](const std::array<double,3>& world,std::size_t expected,const char* message){
        const auto display=displayOf(*top,world);
        const auto sample=samplePixel(offsetShot,display[0],display[1]);
        const auto result=classify(sample);
        if(result.first!=expected || result.second>1600)
            std::cerr<<"STYLE_OFFSET_PIXEL world="<<world[0]<<","<<world[1]<<","<<world[2]
                <<" display="<<display[0]<<","<<display[1]
                <<" rgb="<<sample[0]<<","<<sample[1]<<","<<sample[2]
                <<" nearest="<<result.first<<" distance="<<result.second<<'\n';
        Require(result.first==expected && result.second<=1600,message);
    };
    offsetColour({4.,3.,4.},4,"asymmetric ice blue center must follow the display row");
    offsetColour({6.,3.,4.},2,"asymmetric amber edge midpoint must follow the display row");
    offsetColour({2.,1.5,4.},3,"asymmetric pale gold corner must follow the display row");

    // 2D 层级尺寸/配色常量一致性：中心 < 角点 < 边中点，描边大于核心，激活放大。
    Require(RoiHandleStyle::center2DCoreSize==4.5f && RoiHandleStyle::center2DHaloSize==6.5f,
        "center 2D handle constants changed");
    Require(RoiHandleStyle::corner2DCoreSize>=4.8f && RoiHandleStyle::corner2DCoreSize<=5.0f,
        "corner 2D core size left its specification range");
    Require(RoiHandleStyle::corner2DHaloSize>=6.8f && RoiHandleStyle::corner2DHaloSize<=7.0f,
        "corner 2D halo size left its specification range");
    Require(RoiHandleStyle::edge2DCoreSize==5.5f && RoiHandleStyle::edge2DHaloSize==7.5f,
        "edge midpoint 2D constants changed");
    Require(RoiHandleStyle::active2DCoreSize==7.5f && RoiHandleStyle::active2DHaloSize==9.5f,
        "active edge midpoint 2D constants changed");
    Require(RoiHandleStyle::active2DCornerCoreSize>=6.8f && RoiHandleStyle::active2DCornerCoreSize<=7.0f
        && RoiHandleStyle::active2DCornerHaloSize>=8.8f && RoiHandleStyle::active2DCornerHaloSize<=9.0f,
        "active corner 2D constants left their specification range");
    Require(RoiHandleStyle::active2DCenterCoreSize==6.5f && RoiHandleStyle::active2DCenterHaloSize==8.5f,
        "active center 2D constants changed");
    Require(RoiHandleStyle::center2DCoreSize<RoiHandleStyle::corner2DCoreSize
        && RoiHandleStyle::corner2DCoreSize<RoiHandleStyle::edge2DCoreSize,
        "2D handle tiers must keep the center<corner<edge hierarchy");
    Require(RoiHandleStyle::center2DHaloSize>RoiHandleStyle::center2DCoreSize
        && RoiHandleStyle::corner2DHaloSize>RoiHandleStyle::corner2DCoreSize
        && RoiHandleStyle::edge2DHaloSize>RoiHandleStyle::edge2DCoreSize,
        "2D halo rings must extend beyond their core points");
    Require(RoiHandleStyle::active2DCoreSize>RoiHandleStyle::edge2DCoreSize
        && RoiHandleStyle::active2DCornerCoreSize>RoiHandleStyle::corner2DCoreSize
        && RoiHandleStyle::active2DCenterCoreSize>RoiHandleStyle::center2DCoreSize,
        "active 2D handles must grow beyond their normal size");
    const auto brightness=[](const std::array<double,3>& colour){return colour[0]+colour[1]+colour[2];};
    // 唯一色板：控制点/激活/中心全部由 InteractionTheme 派生，不再维护第二套字面色。
    Require(RoiHandleStyle::normal==InteractionTheme::interactive
        && RoiHandleStyle::centerNormal==InteractionTheme::selected
        && RoiHandleStyle::active==InteractionTheme::selected
        && RoiHandleStyle::cornerNormal==RoiEditingInternal::MixThemeColours(InteractionTheme::interactive,InteractionTheme::selected,0.45)
        && RoiHandleStyle::halo==RoiEditingInternal::ScaleThemeColour(InteractionTheme::unselected,0.30),
        "ROI handle palette is not the unified InteractionTheme mapping");
    Require(brightness(RoiHandleStyle::halo)<brightness(RoiHandleStyle::normal)
        && brightness(RoiHandleStyle::halo)<brightness(RoiHandleStyle::cornerNormal)
        && brightness(RoiHandleStyle::halo)<brightness(RoiHandleStyle::centerNormal)
        && brightness(RoiHandleStyle::halo)<brightness(RoiHandleStyle::active),
        "2D halo must stay darker than every core colour");

    Require(DetachEditor(*editor),"box layout fixture detach failed");
}

void TestControlPointEditing()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(9,9,9);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),729,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    auto views=std::make_shared<Views>();
    auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    auto top=std::make_shared<View>("top",HostRenderViewRole::TopDownSlice);
    auto side=std::make_shared<View>("side",HostRenderViewRole::FrontBackSlice);
    main->source=top->source=side->source=source;
    views->views={{"main",main},{"top",top},{"side",side}};
    auto host=std::make_shared<Controller>();
    auto editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main","top","side"},{}}});
    HostFeatureContext context;context.data=data;context.views=views;context.host=host;
    Require(editor->AttachHost(context) && bool(host->binding.onAction),"control point editor attach failed");

    const auto configure=[&]{
        FeatureOverlayState state;state.cursor={2,2,2};
        for(auto& overlay:top->overlays)overlay->SetOverlayState(state);
        for(auto& overlay:side->overlays)overlay->SetOverlayState(state);
        for(auto* view:{top.get(),side.get()}){
            view->renderer->GetActiveCamera()->SetFocalPoint(2,2,2);
            view->renderer->GetActiveCamera()->ParallelProjectionOn();
            view->renderer->GetActiveCamera()->SetParallelScale(6);
            view->renderer->GetActiveCamera()->SetClippingRange(.1,100);
        }
        top->renderer->GetActiveCamera()->SetPosition(2,2,20);
        top->renderer->GetActiveCamera()->SetViewUp(0,1,0);
        side->renderer->GetActiveCamera()->SetPosition(2,-20,2);
        side->renderer->GetActiveCamera()->SetViewUp(0,0,1);
        main->renderer->GetActiveCamera()->SetFocalPoint(2,2,2);
        main->renderer->GetActiveCamera()->SetPosition(2,2,20);
        main->renderer->GetActiveCamera()->SetViewUp(0,1,0);
        main->renderer->GetActiveCamera()->ParallelProjectionOn();
        main->renderer->GetActiveCamera()->SetParallelScale(8);
        main->renderer->GetActiveCamera()->SetClippingRange(.1,100);
        top->window->Render();side->window->Render();main->window->Render();
    };
    const auto displayIn=[&](const View& view,const std::array<double,3>& point){
        view.renderer->SetWorldPoint(point[0],point[1],point[2],1);
        view.renderer->WorldToDisplay();
        const auto* display=view.renderer->GetDisplayPoint();
        return std::array<int,2>{int(std::lround(display[0])),int(std::lround(display[1]))};
    };
    const auto drag=[&](const View& view,const std::array<double,3>& point,int dx,int dy,const std::string& what){
        const auto start=displayIn(view,point);
        InteractionEvent event;event.viewId=view.view.id;event.x=start[0];event.y=start[1];event.eventKind=InteractionEventKind::PrimaryPress;
        Require(host->binding.onAction("roi.draw",event,{}).isHandled,(what+" press not handled").c_str());
        event.x=start[0]+dx;event.y=start[1]+dy;event.eventKind=InteractionEventKind::PointerMove;
        Require(host->binding.onAction("roi.draw",event,{}).isSucceeded,(what+" move failed").c_str());
        event.eventKind=InteractionEventKind::PrimaryRelease;
        Require(host->binding.onAction("roi.draw",event,{}).isSucceeded,(what+" release failed").c_str());
    };
    const auto beginDraft=[&](const char* name,const RoiPrimitive& primitive){
        RoiRequest draft;draft.metadata.name=name;draft.definition={source,{{RoiNodeKind::Primitive,primitive}}};
        Require(editor->SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,(std::string(name)+" draft failed").c_str());
        configure();
        RoiEditingRequest drawing;drawing.action=RoiEditingAction::BeginDrawing;drawing.drawing=RoiDrawingMode::EditControlPoint;
        Require(editor->SendRequest(drawing).error==RoiError::None,(std::string(name)+" control points not enabled").c_str());
    };
    const auto cancelDraft=[&]{
        Require(editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,"control point draft cancel failed");
    };

    {
        RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={2,2,2};sphere.radius=1.;
        beginDraft("sphere center",sphere);
        drag(*top,sphere.origin,18,0,"sphere center");
        const auto moved=editor->GetState();
        Require(moved.tool && std::abs(moved.tool->origin[0]-sphere.origin[0])>.1
            && std::abs(moved.tool->origin[2]-sphere.origin[2])<1e-8 && moved.tool->radius==sphere.radius && moved.undoCount==1,
            "sphere center drag changed radius/depth or did not persist translation");
        const auto committed=editor->SendRequest({RoiEditingAction::Commit});
        Require(committed.roi && committed.roi->definition.nodes[0].primitive.origin==moved.tool->origin,
            "sphere commit lost the last accepted control position");
    }
    {
        RoiPrimitive rounded;rounded.shape=RoiShape::RoundedRectangle;
        rounded.localToSource={1,0,0,2, 0,1,0,2, 0,0,1,2, 0,0,0,1};
        rounded.roundedRectangle=RoiRoundedRectangleParams{{1.5,1.5},.75};
        beginDraft("rounded corner",rounded);
        InteractionEvent threeD;threeD.viewId="main";
        Require(!host->binding.getIsActionAvailable("roi.draw",threeD),
            "planar rounded rectangle claimed the 3D pointer");
        drag(*top,{3.125,3.125,2},-18,-18,"rounded radius");
        const auto resized=editor->GetState().tool->roundedRectangle.value();
        Require(resized.halfSize==rounded.roundedRectangle->halfSize
            && resized.radius>rounded.roundedRectangle->radius && resized.radius<=1.5,
            "rounding drag did not respect the adjacent half sizes");
        drag(*top,{3.5,3.5,2},-9,-9,"rounded resize");
        const auto limited=editor->GetState().tool->roundedRectangle.value();
        Require(limited.halfSize[0]<resized.halfSize[0] && limited.radius<=std::min(limited.halfSize[0],limited.halfSize[1]),
            "shrinking a rounded rectangle produced an invalid corner radius");
        cancelDraft();
    }
    {
        RoiPrimitive cylinder;cylinder.shape=RoiShape::Cylinder;cylinder.origin={2,2,2};
        cylinder.radius=1.;cylinder.height=2.;
        beginDraft("cylinder lower end",cylinder);
        drag(*side,{2,2,1},0,-12,"cylinder lower end");
        const auto moved=editor->GetState().tool.value();
        Require(moved.normal[2]>.99 && moved.height>cylinder.height && moved.radius==cylinder.radius
            && std::abs(moved.origin[2]+moved.height*.5*moved.normal[2]-3.)<1e-8,"cylinder lower end flipped its axis or moved the opposite anchor");
        cancelDraft();
    }
    {
        RoiPrimitive primitive;primitive.shape=RoiShape::EllipticCylinder;
        primitive.localToSource={1.5,0,0,2, 0,1.2,0,2, 0,0,1,2, 0,0,0,1};
        primitive.depth={-.5,.5};
        beginDraft("elliptic cylinder",primitive);
        drag(*top,{3.5,2,2},20,0,"elliptic radial");
        const auto radial=editor->GetState().draft->nodes[0].primitive;
        const auto first=std::hypot(radial.localToSource[0],radial.localToSource[4],radial.localToSource[8]);
        const auto second=std::hypot(radial.localToSource[1],radial.localToSource[5],radial.localToSource[9]);
        Require(std::abs(first-1.5)>0.1,"elliptic radial drag did not change the +X semi-axis");
        Require(std::abs(second-1.2)<1e-9,"elliptic radial drag changed the +Y semi-axis");
        Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None,"elliptic radial undo failed");
        const auto restored=editor->GetState().draft->nodes[0].primitive;
        Require(std::abs(std::hypot(restored.localToSource[0],restored.localToSource[4],restored.localToSource[8])-1.5)<1e-9,
            "elliptic radial undo did not restore the semi-axis");
        drag(*side,{2,2,2.5},0,20,"elliptic depth");
        const auto depth=editor->GetState().draft->nodes[0].primitive;
        Require(std::abs(depth.depth[1]-.5)>0.1,"elliptic depth drag did not change depth[1]");
        Require(std::abs(depth.depth[0]+.5)<1e-9,"elliptic depth drag changed depth[0]");
        Require(editor->SendRequest({RoiEditingAction::EndDrawing}).error==RoiError::None,"control point end drawing failed");
        Require(editor->GetState().hasDraft,"end drawing cleared the control point draft");
        RoiEditingRequest resume;resume.action=RoiEditingAction::BeginDrawing;resume.drawing=RoiDrawingMode::EditControlPoint;
        Require(editor->SendRequest(resume).error==RoiError::None,"control points did not resume after end drawing");
        cancelDraft();
    }
    {
        RoiPrimitive primitive;primitive.shape=RoiShape::Contour;
        primitive.localToSource={1,0,0,2, 0,1,0,2, 0,0,1,2, 0,0,0,1};
        primitive.depth={-.5,.5};
        primitive.contours.resize(1);
        std::vector<std::array<double,3>> controls;
        for(int i=0;i<300;++i){
            const double angle=6.283185307179586*double(i)/300.0;
            const double x=2+1.5*std::cos(angle),y=2+1.5*std::sin(angle);
            primitive.contours[0].push_back({x-2,y-2});
            controls.push_back({x,y,2});
        }
        beginDraft("dense contour",primitive);
        const auto start=displayIn(*top,controls[250]);
        std::size_t picked=0;double best=1e300;
        for(std::size_t i=0;i<controls.size();++i){
            const auto display=displayIn(*top,controls[i]);
            const double distance=double(display[0]-start[0])*double(display[0]-start[0])
                +double(display[1]-start[1])*double(display[1]-start[1]);
            if(distance<best){best=distance;picked=i;}
        }
        drag(*top,controls[picked],12,0,"dense contour");
        const auto changed=editor->GetState().draft->nodes[0].primitive.contours[0];
        bool moved=false;
        for(std::size_t i=0;i<changed.size();++i)
            if(std::abs(changed[i][0]-primitive.contours[0][i][0])>1e-9
                || std::abs(changed[i][1]-primitive.contours[0][i][1])>1e-9)moved=true;
        Require(moved,"dense contour drag did not write back a ring point");
        Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None,"dense contour undo failed");
        Require(editor->GetState().draft->nodes[0].primitive.contours[0]==primitive.contours[0],"dense contour undo did not restore the ring");
        cancelDraft();
    }
    {
        RoiPrimitive primitive;primitive.shape=RoiShape::Brush;primitive.radius=.3;primitive.height=1;
        primitive.depth={1.5,2.5};
        std::vector<std::array<double,3>> controls;
        for(int i=0;i<300;++i){
            const double x=1.0+4.0*double(i)/299.0;
            primitive.path.push_back({x,2,2});
            controls.push_back({x,2,2});
        }
        beginDraft("dense brush",primitive);
        const auto start=displayIn(*top,controls[250]);
        std::size_t picked=0;double best=1e300;
        for(std::size_t i=0;i<controls.size();++i){
            const auto display=displayIn(*top,controls[i]);
            const double distance=double(display[0]-start[0])*double(display[0]-start[0])
                +double(display[1]-start[1])*double(display[1]-start[1]);
            if(distance<best){best=distance;picked=i;}
        }
        drag(*top,controls[picked],12,0,"dense brush");
        const auto changed=editor->GetState().draft->nodes[0].primitive.path;
        bool moved=false;
        for(std::size_t i=0;i<changed.size();++i)if(changed[i]!=primitive.path[i])moved=true;
        Require(moved,"dense brush drag did not write back a path point");
        Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None,"dense brush undo failed");
        Require(editor->GetState().draft->nodes[0].primitive.path==primitive.path,"dense brush undo did not restore the path");
        cancelDraft();
    }
    {
        // 3D widget → 特征回调 → 写回：稠密 Brush 的末手柄必须报告原始索引 299。
        RoiPrimitive primitive;primitive.shape=RoiShape::Brush;primitive.radius=.3;
        std::vector<std::array<double,3>> controls;
        for(int i=0;i<299;++i){
            const double x=1.0+2.0*double(i)/298.0;
            primitive.path.push_back({x,2,2});
            controls.push_back({x,2,2});
        }
        // 末手柄与前一可见手柄拉开距离，避免密集路径上 VTK 命中先命中相邻点。
        primitive.path.push_back({5,2,2});
        controls.push_back({5,2,2});
        EffectiveBinding control;
        control.bindingKey="roi.control.select.drag";
        control.actionId="roi.control.edit";
        control.ownerId="roi-editing";
        control.binding={InputTriggerKind::Drag,InputMouseButton::Primary,0,0};
        control.origin=BindingOrigin::Default;
        control.isEnabled=true;
        control.isAvailable=true;
        control.hasConflict=false;
        control.viewId="main";
        host->inputBindingsForViews={control};
        beginDraft("3d dense brush",primitive);
        main->window->Render();
        const auto original=editor->GetState().draft->nodes[0].primitive;
        const auto start=displayIn(*main,controls.back());
        InteractionEvent press;press.viewId="main";press.x=start[0];press.y=start[1];press.eventKind=InteractionEventKind::PrimaryPress;
        const auto pressResult=host->binding.onAction("roi.control.edit",press,{});
        Require(pressResult.isHandled && pressResult.isSucceeded,"3D control host press not handled");
        main->interactor->SetEventInformation(start[0],start[1]);
        main->interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
        main->interactor->SetEventInformation(start[0]+12,start[1]);
        main->interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        main->interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
        InteractionEvent release;release.viewId="main";release.x=start[0]+12;release.y=start[1];release.eventKind=InteractionEventKind::PrimaryRelease;
        (void)host->binding.onAction("roi.control.edit",release,{});
        const auto moved=editor->GetState().draft->nodes[0].primitive.path;
        std::size_t changedIndex=static_cast<std::size_t>(-1);
        for(std::size_t i=0;i<moved.size() && i<original.path.size() && changedIndex==static_cast<std::size_t>(-1);++i)
            if(moved[i][0]!=original.path[i][0]||moved[i][1]!=original.path[i][1]||moved[i][2]!=original.path[i][2])changedIndex=i;
        bool othersSame=moved.size()==original.path.size();
        for(std::size_t i=0;othersSame && i<moved.size();++i)
            if(i!=changedIndex && moved[i]!=original.path[i])othersSame=false;
        Require(changedIndex!=static_cast<std::size_t>(-1),
            "3D widget dense drag did not change any control point");
        Require(changedIndex==299 && othersSame,
            ("3D widget drag did not change exactly the last dense control point (changed index "
             +std::to_string(changedIndex)+")").c_str());
        Require(editor->SendRequest({RoiEditingAction::Undo}).error==RoiError::None,"3D widget dense undo failed");
        Require(editor->GetState().draft->nodes[0].primitive.path==original.path,"3D widget dense undo did not restore exactly");
        cancelDraft();
    }
    {
        // 端口拒绝结束交互：FinishControlGesture 必须统一取消收尾，不留下 isDragging。
        RoiPrimitive primitive;primitive.shape=RoiShape::Sphere;primitive.origin={2,2,2};primitive.radius=1;
        const auto collectActors = [](const View& view) {
            std::vector<vtkActor*> actors;
            auto* collection = view.renderer->GetActors();
            collection->InitTraversal();
            while (auto* actor = collection->GetNextActor()) actors.push_back(actor);
            return actors;
        };
        const auto priorMain = collectActors(*main);
        const auto priorSlice = collectActors(*top);
        beginDraft("release rejection",primitive);
        top->window->Render();
        main->window->Render();
        const auto findOutline = [&](const View& view, const auto& prior, bool xray) -> vtkActor* {
            for (auto* actor : collectActors(view)) {
                if (std::find(prior.begin(), prior.end(), actor) != prior.end() || !actor->GetVisibility()
                    || IsRoiXrayActor(actor) != xray || !actor->GetMapper()) continue;
                auto* mesh = vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0, 0));
                if (!mesh || !mesh->GetNumberOfLines()) continue;
                if (view.view.id == "main" && !xray && !mesh->GetFieldData()->GetArray("RoiSparseStats")) continue;
                return actor;
            }
            return nullptr;
        };
        auto* front = findOutline(*main, priorMain, false);
        auto* xray = findOutline(*main, priorMain, true);
        auto* slice = findOutline(*top, priorSlice, false);
        const auto projectedBounds = [](vtkActor* actor) -> std::optional<std::array<double, 6>> {
            if (!actor || !actor->GetVisibility()) return {};
            auto* mesh = vtkPolyData::SafeDownCast(actor->GetMapper()->GetInputDataObject(0, 0));
            if (!mesh || !mesh->GetNumberOfLines()) return {};
            std::array<double, 6> bounds{};
            mesh->GetBounds(bounds.data());
            return bounds;
        };
        const auto oldFront = projectedBounds(front);
        const auto oldXray = projectedBounds(xray);
        const auto oldSlice = projectedBounds(slice);
        Require(oldFront && oldXray && oldSlice, "sphere must start with solid, dashed and slice outlines");
        const std::array<double,3> handle{3,2,2};
        const auto start=displayIn(*main,handle);
        main->releaseRejections=0;
        main->rejectInteractingRelease=true;
        InteractionEvent press;press.viewId="main";press.x=start[0];press.y=start[1];press.eventKind=InteractionEventKind::PrimaryPress;
        Require(host->binding.onAction("roi.control.edit",press,{}).isHandled,"release rejection press not handled");
        Require(editor->GetState().isDragging,"release rejection press did not start a drag");
        main->interactor->SetEventInformation(start[0],start[1]);
        main->interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
        main->interactor->SetEventInformation(start[0]+12,start[1]);
        main->interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        Require(editor->GetState().draft->nodes[0].primitive.radius!=primitive.radius,
            "release rejection move did not change the radius");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        auto sliceBounds = projectedBounds(slice);
        while (sliceBounds == oldSlice && std::chrono::steady_clock::now() < deadline) {
            Require(TickEditor(*editor), "slice projection tick failed during held drag");
            top->window->Render();
            sliceBounds = projectedBounds(slice);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        main->window->Render();
        const auto frontBounds = projectedBounds(front);
        const auto xrayBounds = projectedBounds(xray);
        Require(editor->GetState().isDragging, "outline assertions must run before the sphere drag releases");
        Require(frontBounds && oldFront != frontBounds, "held sphere drag must update the visible 3D solid outline");
        Require(xrayBounds && oldXray != xrayBounds, "held sphere drag must update the visible 3D dashed outline");
        Require(sliceBounds && oldSlice != sliceBounds, "held sphere drag must update the visible 2D section");
        bool movedHandleVisible = false;
        auto* props = main->renderer->GetViewProps();
        props->InitTraversal();
        while (auto* prop = props->GetNextProp()) {
            auto* representation = vtkPointHandleRepresentation3D::SafeDownCast(prop);
            if (!representation || !representation->GetVisibility()) continue;
            std::array<double, 3> position{};
            representation->GetWorldPosition(position.data());
            const auto radius = editor->GetState().draft->nodes[0].primitive.radius;
            if (std::abs(position[0] - (primitive.origin[0] + radius)) >= 1e-6) continue;
            vtkNew<vtkPropCollection> actors;
            representation->GetActors(actors);
            actors->InitTraversal();
            auto* actor = vtkActor::SafeDownCast(actors->GetNextProp());
            auto* mesh = actor && actor->GetMapper() ? vtkPolyData::SafeDownCast(actor->GetMapper()->GetInput()) : nullptr;
            movedHandleVisible = actor && actor->GetVisibility() && mesh && mesh->GetNumberOfVerts() > 0;
            if (movedHandleVisible) break;
        }
        Require(movedHandleVisible, "the held 3D handle must remain visible at the edited radius");
        main->interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
        InteractionEvent release;release.viewId="main";release.x=start[0]+12;release.y=start[1];release.eventKind=InteractionEventKind::PrimaryRelease;
        (void)host->binding.onAction("roi.control.edit",release,{});
        Require(main->releaseRejections>0,"release rejection did not reach the port");
        Require(!editor->GetState().isDragging,"rejected release left isDragging");
        Require(editor->GetState().draft->nodes[0].primitive.radius==primitive.radius,
            "rejected release did not restore the gesture snapshot");
        main->rejectInteractingRelease=false;
        cancelDraft();
    }
    Require(DetachEditor(*editor) && top->overlays.empty() && side->overlays.empty(),"control point detach leaked resources");
    const int widgetFailures=GetRoiControlPointWidgetFailures();
    Require(widgetFailures==0,"3D control point widget unit failures");
}

// D-06: the opaque prepared candidate is the only commit capability. Verification
// covers request binding, cross-data-layer rejection, non-one-shot reuse, and the
// Feature failing closed when the Host did not install the internal port.
void TestPreparedRoiCandidateContract()
{
    auto data=std::make_shared<TestDataPort>();
    vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
    const auto source=data->SetPrimaryImage(image)->data->self;
    RoiRequest base;base.metadata.name="candidate base";RoiPrimitive primitive;primitive.shape=RoiShape::VoxelSet;
    primitive.voxels=MakeRoiVoxelFixture(std::vector<RoiVoxel>{{{1,1,1},1},{{3,3,3},1}});
    base.definition={source,{{RoiNodeKind::Primitive,primitive}}};
    const auto original=data->SetRoi(base);Require(original.roi.has_value(),"candidate fixture ROI failed");
    RoiOperationRequest request;request.source=source;request.target=original.roi->revision;
    request.output=RoiOutputMode::UpdateTarget;
    request.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};
    auto* port=FeatureInternal::GetRoiOperationPort(*data);Require(port,"test port lacks the internal ROI operation capability");
    const auto prepared=port->PrepareRoiOperation(data->GetDataGraph(),request);
    Require(prepared.error==RoiError::None && prepared.candidate && prepared.prepared.error==RoiError::None,
        "prepare did not yield an opaque candidate");
    Require(port->CommitRoiOperation(request,{}).error==RoiError::Unavailable,
        "commit accepted a missing candidate");
    auto mismatch=request;mismatch.params=RoiMorphologyParams{RoiMorphologyOperation::Erode,1,RoiRadiusUnit::Voxels};
    Require(port->CommitRoiOperation(mismatch,prepared.candidate).error==RoiError::InvalidRequest,
        "candidate committed a different request");
    RawVolumeDataManager foreignData;
    auto* foreignPort=FeatureInternal::GetRoiOperationPort(foreignData);
    Require(foreignPort && foreignPort->CommitRoiOperation(request,prepared.candidate).error==RoiError::Unavailable,
        "candidate crossed data-layer implementations");
    const auto before=data->GetDataGraph().commitId;
    Require(port->CommitRoiOperation(request,prepared.candidate).error==RoiError::None
        && data->GetDataGraph().commitId==before+1,"candidate did not commit after a rejected attempt");
    // The candidate is not consumed by the rejected or the successful commit;
    // the graph (stale target revision) rejects the repeated use, not a token.
    Require(port->CommitRoiOperation(request,prepared.candidate).error==RoiError::RevisionConflict,
        "repeated candidate was invalidated as one-shot");

    // A Host without the internal capability must fail closed: no worker is
    // started, no public result is replayed, and Commit stays Unavailable.
    auto noPort=std::make_shared<TestDataPortWithoutRoiOperation>();
    vtkNew<vtkImageData> noPortImage;noPortImage->SetDimensions(5,5,5);noPortImage->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(noPortImage->GetScalarPointer()),125,1);
    const auto noPortSource=noPort->SetPrimaryImage(noPortImage)->data->self;
    auto views=std::make_shared<Views>();auto main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    main->source=noPortSource;views->views={{"main",main}};
    auto host=std::make_shared<Controller>();
    RoiEditingHostFeature editor({{"main"},{{"main"},{}}});
    HostFeatureContext context;context.data=noPort;context.views=views;context.host=host;
    Require(editor.AttachHost(context),"missing-port attach failed");
    RoiRequest draft;draft.metadata.name="missing port";draft.definition.source=noPortSource;
    RoiNode node;node.primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};draft.definition.nodes={node};
    Require(editor.SendRequest({RoiEditingAction::Begin,draft}).error==RoiError::None,"missing-port draft failed");
    RoiEditingRequest start;start.action=RoiEditingAction::BeginOperation;start.operation=RoiOperationRequest{};
    start.operation->params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};
    const auto missing=editor.SendOperationAsync(*start.operation,true);
    Require(missing.status==RoiEditingAdmissionStatus::Rejected && missing.rejectionError==RoiError::Unavailable,"missing port did not fail closed");
    Require(!editor.GetState().isComputing && editor.GetState().error==RoiError::Unavailable,
        "missing port left a running operation");
    const auto noPortBefore=noPort->GetDataGraph().commitId;
    Require(editor.SendRequest({RoiEditingAction::Commit}).error==RoiError::Unavailable,
        "missing port admitted a commit");
    Require(noPort->GetDataGraph().commitId==noPortBefore,"missing port changed formal data");
    Require(DetachEditor(editor),"missing-port detach failed");
}

// D-10 full async contract: owner-thread preconditions run before records move,
// every accepted request terminates exactly once, the commit record seals and
// runs its internal CommitDraft before the callback, replacement/Clear/Undo/
// Cancel/Detach/worker-failure/empty/throwing/reentrant paths are covered, and
// the Host input route admits a deferred commit while computing.
struct AsyncEditorFixture final {
    std::shared_ptr<TaskInterleaving::Gate> gate=std::make_shared<TaskInterleaving::Gate>();
    // 声明顺序保证构造 data 前信号已就绪。
    std::shared_ptr<std::atomic<int>> prepared=std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<GatedOperationPort> data;
    std::shared_ptr<Views> views=std::make_shared<Views>();
    std::shared_ptr<View> main=std::make_shared<View>("main",HostRenderViewRole::Primary3D);
    std::shared_ptr<Controller> host=std::make_shared<Controller>();
    std::shared_ptr<RoiEditingHostFeature> editor;
    DataRevisionRef source;
    AsyncEditorFixture()
        :data(std::make_shared<GatedOperationPort>(gate,prepared))
    {
        gate->Arm();
        vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
        std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
        source=data->SetPrimaryImage(image)->data->self;
        main->source=source;views->views={{"main",main}};
        editor=std::make_shared<RoiEditingHostFeature>(RoiEditingConfig{{"main"},{{"main"},{}}});
        HostFeatureContext context;context.data=data;context.views=views;context.host=host;
        Require(editor->AttachHost(context),"async fixture attach failed");
    }
    RoiRequest GetDraft() const
    {
        RoiRequest draft;draft.metadata.name="async";draft.definition.source=source;
        RoiNode node;node.primitive.localToSource={1,0,0,2,0,1,0,2,0,0,1,2,0,0,0,1};
        draft.definition.nodes={node};return draft;
    }
    bool BeginDraft() const {return editor->SendRequest({RoiEditingAction::Begin,GetDraft()}).error==RoiError::None;}
    RoiOperationRequest GetOperation() const
    {
        RoiOperationRequest operation;
        operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};
        return operation;
    }
    ~AsyncEditorFixture()
    {
        if(!editor)return;
        gate->Release();
        (void)editor->DetachHost();
    }
};

void TestAsyncCompletionContract()
{
    // Immediate terminal + typed rejection without disturbing records.
    {
        AsyncEditorFixture f;
        // The async entry itself must admit the first Begin: a second Begin on
        // an existing draft is InvalidRequest by design.
        int immediate=0;RoiError immediateError=RoiError::Unavailable;
        const auto beginAdmission=f.editor->SendRequestAsync(
            {RoiEditingAction::Begin,f.GetDraft()},
            [&](RoiResult result){++immediate;immediateError=result.error;});
        Require(beginAdmission.status==RoiEditingAdmissionStatus::Accepted && immediate==1
            && immediateError==RoiError::None,
            "immediate async terminal was not delivered exactly once");
        RoiEditingRequest invalid;invalid.action=RoiEditingAction::Commit;
        invalid.draft=RoiRequest{}; // empty metadata name is rejected before admission
        int rejectedCallbacks=0;
        Require(f.editor->SendRequestAsync(invalid,[&](RoiResult){++rejectedCallbacks;}).status
                ==RoiEditingAdmissionStatus::Rejected
            && rejectedCallbacks==0,"rejected async request completed a callback");
        Require(DetachEditor(*f.editor),"async immediate detach failed");
    }

    // Deferred operation + commit: operation terminal first; commit callback
    // observes the graph after the internal CommitDraft. A wrong-thread rejection
    // in between must not disturb either accepted record.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async deferred draft failed");
        int operationCallbacks=0,commitCallbacks=0;
        RoiError operationError=RoiError::Unavailable,commitError=RoiError::Unavailable;
        bool operationRoisEmpty=true,commitHasRoi=false;
        std::uint64_t observedCommit=0;bool observedDraft=true;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++operationCallbacks;operationError=result.error;
                    operationRoisEmpty=result.rois.empty();})
                .status==RoiEditingAdmissionStatus::Accepted,"deferred operation admission failed");
        Require(f.gate->WaitEntered(),"deferred operation worker did not enter");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++commitCallbacks;commitError=result.error;
                    commitHasRoi=result.roi.has_value();
                    observedCommit=f.data->GetDataGraph().commitId;
                    observedDraft=f.editor->GetState().hasDraft;})
                .status==RoiEditingAdmissionStatus::Accepted,"deferred commit admission failed");
        RoiEditingAdmission foreign{RoiEditingAdmissionStatus::Rejected};int foreignCallbacks=0;
        std::thread caller([&]{foreign=f.editor->SendRequestAsync({RoiEditingAction::Commit},
            [&](RoiResult){++foreignCallbacks;});});
        caller.join();
        Require(foreign.status==RoiEditingAdmissionStatus::Rejected
            && foreign.rejectionError==RoiError::WrongThread && foreignCallbacks==0,
            "wrong-thread async request was admitted or disturbed callbacks");
        const auto before=f.data->GetDataGraph().commitId;
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return commitCallbacks!=0;});
        Require(operationCallbacks==1 && operationError==RoiError::None && !operationRoisEmpty
            && commitCallbacks==1 && commitError==RoiError::None && commitHasRoi
            && foreignCallbacks==0,
            "deferred async terminals were not delivered exactly once or with the wrong result");
        Require(observedCommit==before+1 && !observedDraft,
            "commit callback observed an uncommitted draft");
        Require(DetachEditor(*f.editor),"async deferred detach failed");
    }

    // Sealed settlement order: the operation callback runs only after the
    // internal CommitDraft, so a reentrant synchronous commit cannot replace or
    // steal the sealed commit decision.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async sealed order draft failed");
        const auto before=f.data->GetDataGraph().commitId;
        int operationCallbacks=0,sealedCommitCallbacks=0,reentrantCallbacks=0;
        RoiError sealedError=RoiError::Unavailable;
        RoiEditingAdmission reentrant{RoiEditingAdmissionStatus::Accepted};
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult){++operationCallbacks;
                    reentrant=f.editor->SendRequestAsync({RoiEditingAction::Commit},
                        [&](RoiResult){++reentrantCallbacks;});
                })
                .status==RoiEditingAdmissionStatus::Accepted,"sealed order operation admission failed");
        Require(f.gate->WaitEntered(),"sealed order worker did not enter");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++sealedCommitCallbacks;sealedError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"sealed order commit admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return sealedCommitCallbacks!=0;});
        Require(operationCallbacks==1 && sealedCommitCallbacks==1
            && sealedError==RoiError::None
            && reentrant.status==RoiEditingAdmissionStatus::Rejected
            && reentrantCallbacks==0
            && f.data->GetDataGraph().commitId==before+1,
            "sealed settlement allowed a reentrant commit to replace the sealed result");
        Require(DetachEditor(*f.editor),"sealed order detach failed");
    }

    // Phase 1 legacy entry: Commit during computation returns Pending and the
    // deferred internal commit publishes exactly once without an external
    // completion record.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"legacy pending draft failed");
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"legacy pending operation admission failed");
        Require(f.gate->WaitEntered(),"legacy pending worker did not enter");
        const auto before=f.data->GetDataGraph().commitId;
        // Same window: the sync entry rejects without admitting a record; the
        // async entry accepts and publishes exactly once after the gate.
        Require(f.editor->SendRequest({RoiEditingAction::Commit}).error==RoiError::InvalidRequest
            && f.data->GetDataGraph().commitId==before,
            "legacy sync commit during computation was not rejected without side effects");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},{}).status==RoiEditingAdmissionStatus::Accepted,
            "legacy commit during computation was not admitted asynchronously");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return f.data->GetDataGraph().commitId!=before;});
        Require(f.data->GetDataGraph().commitId==before+1 && !f.editor->GetState().hasDraft,
            "legacy deferred commit did not publish exactly once");
        Require(DetachEditor(*f.editor),"legacy deferred detach failed");
    }

    // The operation callback runs after the sealed internal commit. Its
    // reentrant Begin is valid and must survive; it must not rewrite the
    // already sealed commit result.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"op-reentry draft failed");
        const auto before=f.data->GetDataGraph().commitId;
        int operationCallbacks=0,commitCallbacks=0;
        RoiError commitError=RoiError::Unavailable;
        bool reentered=false;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult){++operationCallbacks;
                    reentered=f.editor->SendRequest({RoiEditingAction::Begin,f.GetDraft()}).error==RoiError::None;})
                .status==RoiEditingAdmissionStatus::Accepted,"op-reentry operation admission failed");
        Require(f.gate->WaitEntered(),"op-reentry worker did not enter");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++commitCallbacks;commitError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"op-reentry commit admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return commitCallbacks!=0;});
        Require(operationCallbacks==1 && commitCallbacks==1 && commitError==RoiError::None
            && reentered && f.data->GetDataGraph().commitId==before+1,
            "operation callback reentry rewrote the sealed commit or lost the reentrant draft");
        Require(DetachEditor(*f.editor),"op-reentry detach failed");
    }

    // A cancellation callback that reenters with a newer operation wins over
    // the replacement that triggered it; the outer admission must not
    // overwrite the reentrant record with its older serial.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"cancel-reentry draft failed");
        int firstCallbacks=0,outerCallbacks=0,reentrantCallbacks=0;
        RoiError firstError=RoiError::Unavailable,outerError=RoiError::Unavailable;
        RoiError reentrantError=RoiError::Unavailable;
        bool reentrantAdmitted=false;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++firstCallbacks;firstError=result.error;
                    reentrantAdmitted=f.editor->SendOperationAsync(f.GetOperation(),true,
                        [&](RoiOperationResult next){++reentrantCallbacks;reentrantError=next.error;})
                        .status==RoiEditingAdmissionStatus::Accepted;})
                .status==RoiEditingAdmissionStatus::Accepted,"cancel-reentry first admission failed");
        Require(f.gate->WaitEntered(),"cancel-reentry worker did not enter");
        auto operation=f.GetOperation();
        operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,0,RoiRadiusUnit::Voxels};
        Require(f.editor->SendOperationAsync(operation,false,
                [&](RoiOperationResult result){++outerCallbacks;outerError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"cancel-reentry outer admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return reentrantCallbacks!=0;});
        Require(firstCallbacks==1 && firstError==RoiError::Cancelled
            && outerCallbacks==1 && outerError==RoiError::Cancelled
            && reentrantAdmitted && reentrantCallbacks==1 && reentrantError==RoiError::None,
            "cancellation callback reentry was overwritten by the outer admission");
        Require(DetachEditor(*f.editor),"cancel-reentry detach failed");
    }

    // A pending commit's Cancelled callback may reenter with a new operation.
    // Both old records are sealed before any callback, so the outer replacement
    // cannot cancel the reentrant record: the reentrant operation completes
    // once with None while the outer replacement settles Cancelled.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"commit-reentry draft failed");
        const auto before=f.data->GetDataGraph().commitId;
        int operationACallbacks=0,commitACallbacks=0,bCallbacks=0,cCallbacks=0;
        RoiError operationAError=RoiError::Unavailable,commitAError=RoiError::Unavailable;
        RoiError bError=RoiError::Unavailable,cError=RoiError::Unavailable;
        bool cAdmitted=false;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++operationACallbacks;operationAError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"commit-reentry operation A admission failed");
        Require(f.gate->WaitEntered(),"commit-reentry worker did not enter");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++commitACallbacks;commitAError=result.error;
                    cAdmitted=f.editor->SendOperationAsync(f.GetOperation(),true,
                        [&](RoiOperationResult next){++cCallbacks;cError=next.error;})
                        .status==RoiEditingAdmissionStatus::Accepted;})
                .status==RoiEditingAdmissionStatus::Accepted,"commit-reentry commit A admission failed");
        auto operation=f.GetOperation();
        operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,0,RoiRadiusUnit::Voxels};
        Require(f.editor->SendOperationAsync(operation,false,
                [&](RoiOperationResult result){++bCallbacks;bError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"commit-reentry operation B admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return cCallbacks!=0;});
        Require(operationACallbacks==1 && operationAError==RoiError::Cancelled
            && commitACallbacks==1 && commitAError==RoiError::Cancelled
            && cAdmitted && cCallbacks==1 && cError==RoiError::None
            && bCallbacks==1 && bError==RoiError::Cancelled
            && f.data->GetDataGraph().commitId==before,
            "commit cancellation reentry was overwritten or published by the outer replacement");
        Require(DetachEditor(*f.editor),"commit-reentry detach failed");
    }

    // Caller ordering: Cancel seals the records, finishes ClearDraft, and only
    // then delivers Cancelled. A reentrant Begin plus its new operation must
    // survive the outer Cancel unchanged. The old worker is allowed to leave
    // its prepare work first so the reentrant requests are not busy-rejected.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"cancel-order draft failed");
        int firstCallbacks=0,newCallbacks=0;
        RoiError firstError=RoiError::Unavailable,newError=RoiError::Unavailable;
        bool reentered=false,newAdmitted=false;
        auto next=f.GetDraft();next.metadata.name="cancel-order reentrant";
        // 可辨识的重入草稿：平移改为 (1,1,1)，仍在体域内。
        next.definition.nodes.front().primitive.localToSource={1,0,0,1,0,1,0,1,0,0,1,1,0,0,0,1};
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++firstCallbacks;firstError=result.error;
                    reentered=f.editor->SendRequest({RoiEditingAction::Begin,next}).error==RoiError::None;
                    if(reentered)
                        newAdmitted=f.editor->SendOperationAsync(f.GetOperation(),true,
                            [&](RoiOperationResult nextResult){++newCallbacks;newError=nextResult.error;})
                            .status==RoiEditingAdmissionStatus::Accepted;})
                .status==RoiEditingAdmissionStatus::Accepted,"cancel-order first admission failed");
        Require(f.gate->WaitEntered(),"cancel-order worker did not enter");
        f.gate->Release();
        WaitPrepared(f.prepared);
        Require(f.editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,
            "cancel-order Cancel failed");
        const auto afterCancel=f.editor->GetState();
        Require(firstCallbacks==1 && firstError==RoiError::Cancelled,
            "cancel-order first record was not settled exactly once as Cancelled");
        Require(reentered,"cancel-order reentrant Begin was rejected");
        Require(newAdmitted,"cancel-order reentrant operation admission failed");
        Require(afterCancel.hasDraft && afterCancel.draft
            && afterCancel.draft->nodes.front().primitive.localToSource[3]==1.0
            && afterCancel.draft->nodes.front().primitive.localToSource[7]==1.0,
            "cancel-order reentrant draft did not survive the outer Cancel");
        Require(newCallbacks==0,"cancel-order reentrant record was settled before its work finished");
        PumpEditor(*f.editor,[&]{return newCallbacks!=0;});
        Require(newCallbacks==1 && newError==RoiError::None && f.editor->GetState().hasDraft,
            "reentrant operation was cancelled or lost by the outer Cancel");
        Require(DetachEditor(*f.editor),"cancel-order detach failed");
    }

    // CancelOperation restores the edit state and clears the pending operation
    // before delivery; a newer operation started from the Cancelled callback
    // keeps its record and completes normally.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"cancel-op-order draft failed");
        int firstCallbacks=0,newCallbacks=0;
        RoiError firstError=RoiError::Unavailable,newError=RoiError::Unavailable;
        bool newAdmitted=false;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++firstCallbacks;firstError=result.error;
                    newAdmitted=f.editor->SendOperationAsync(f.GetOperation(),true,
                        [&](RoiOperationResult nextResult){++newCallbacks;newError=nextResult.error;})
                        .status==RoiEditingAdmissionStatus::Accepted;})
                .status==RoiEditingAdmissionStatus::Accepted,"cancel-op-order first admission failed");
        Require(f.gate->WaitEntered(),"cancel-op-order worker did not enter");
        f.gate->Release();
        WaitPrepared(f.prepared);
        Require(f.editor->SendRequest({RoiEditingAction::CancelOperation}).error==RoiError::None,
            "cancel-op-order CancelOperation failed");
        const auto afterCancel=f.editor->GetState();
        Require(firstCallbacks==1 && firstError==RoiError::Cancelled && newAdmitted
            && afterCancel.hasDraft && newCallbacks==0,
            "CancelOperation cleared the reentrant record or settled after the restored state");
        PumpEditor(*f.editor,[&]{return newCallbacks!=0;});
        Require(newCallbacks==1 && newError==RoiError::None && f.editor->GetState().hasDraft,
            "reentrant operation after CancelOperation did not complete");
        Require(DetachEditor(*f.editor),"cancel-op-order detach failed");
    }

    // Source-mismatch tick: records sealed and the draft cleared before
    // delivery. A reentrant Begin on the new revision and its operation must
    // survive the rest of the tick.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"mismatch-order draft failed");
        int firstCallbacks=0,newCallbacks=0;
        RoiError firstError=RoiError::Unavailable,newError=RoiError::Unavailable;
        bool reentered=false,newAdmitted=false;
        RoiRequest next;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++firstCallbacks;firstError=result.error;
                    reentered=f.editor->SendRequest({RoiEditingAction::Begin,next}).error==RoiError::None;
                    if(reentered)
                        newAdmitted=f.editor->SendOperationAsync(f.GetOperation(),true,
                            [&](RoiOperationResult nextResult){++newCallbacks;newError=nextResult.error;})
                            .status==RoiEditingAdmissionStatus::Accepted;})
                .status==RoiEditingAdmissionStatus::Accepted,"mismatch-order first admission failed");
        Require(f.gate->WaitEntered(),"mismatch-order worker did not enter");
        f.gate->Release();
        WaitPrepared(f.prepared);
        vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
        std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
        const auto nextSource=f.data->SetPrimaryImage(image)->data->self;
        next=f.GetDraft();next.definition.source=nextSource;next.metadata.name="mismatch reentrant";
        f.main->source=nextSource;
        Require(TickEditor(*f.editor),"mismatch-order tick failed");
        const auto afterTick=f.editor->GetState();
        Require(firstCallbacks==1 && firstError==RoiError::Cancelled && reentered && newAdmitted
            && afterTick.hasDraft && afterTick.draft
            && afterTick.draft->source==nextSource && newCallbacks==0,
            "source-mismatch tick delivered before clearing or dropped the reentrant state");
        PumpEditor(*f.editor,[&]{return newCallbacks!=0;});
        Require(newCallbacks==1 && newError==RoiError::None && f.editor->GetState().hasDraft,
            "reentrant operation after the source-mismatch tick did not complete");
        Require(DetachEditor(*f.editor),"mismatch-order detach failed");
    }

    // Exception safety: ClearDraft's host call throws after the sealed record
    // was removed. Cancel reports Unavailable, yet the record still terminates
    // exactly once as Cancelled and the retry never settles it again.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"throw-cancel draft failed");
        int callbacks=0;RoiError cancelled=RoiError::None;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++callbacks;cancelled=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"throw-cancel operation admission failed");
        Require(f.gate->WaitEntered(),"throw-cancel worker did not enter");
        f.gate->Release();WaitPrepared(f.prepared);
        f.host->throwOnSetInputOwner=true;
        const auto result=f.editor->SendRequest({RoiEditingAction::Cancel});
        Require(result.error==RoiError::Unavailable,"throw-cancel did not report the injected host failure");
        Require(callbacks==1 && cancelled==RoiError::Cancelled,
            "throw-cancel did not settle the sealed record exactly once as Cancelled");
        Require(!f.editor->GetState().hasDraft,"throw-cancel kept the draft after the injected failure");
        Require(f.editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,
            "throw-cancel retry failed");
        Require(callbacks==1,"throw-cancel retry settled the record again");
        Require(DetachEditor(*f.editor),"throw-cancel detach failed");
    }

    // Exception safety on the source-mismatch tick: the tick propagates the
    // injected host failure, but the sealed record is settled once; the retry
    // tick must not settle it again.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"throw-tick draft failed");
        int callbacks=0;RoiError cancelled=RoiError::None;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++callbacks;cancelled=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"throw-tick operation admission failed");
        Require(f.gate->WaitEntered(),"throw-tick worker did not enter");
        f.gate->Release();WaitPrepared(f.prepared);
        vtkNew<vtkImageData> image;image->SetDimensions(5,5,5);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
        std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()),125,1);
        const auto nextSource=f.data->SetPrimaryImage(image)->data->self;
        f.main->source=nextSource;
        f.host->throwOnSetInputOwner=true;
        bool threw=false;
        try {(void)TickEditor(*f.editor);} catch(...) {threw=true;}
        Require(threw,"throw-tick did not propagate the injected host failure");
        Require(callbacks==1 && cancelled==RoiError::Cancelled,
            "throw-tick did not settle the sealed record exactly once as Cancelled");
        Require(!f.editor->GetState().hasDraft,"throw-tick kept the draft after the injected failure");
        Require(TickEditor(*f.editor),"throw-tick retry tick failed");
        Require(callbacks==1,"throw-tick retry settled the record again");
        Require(DetachEditor(*f.editor),"throw-tick detach failed");
    }

    // Exception safety on detach: the failed teardown propagates, keeps the
    // attachment retryable, and settles the sealed record exactly once.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"throw-detach draft failed");
        int callbacks=0;RoiError cancelled=RoiError::None;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++callbacks;cancelled=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"throw-detach operation admission failed");
        Require(f.gate->WaitEntered(),"throw-detach worker did not enter");
        f.gate->Release();WaitPrepared(f.prepared);
        f.host->throwOnSetInputOwner=true;
        bool threw=false;
        try {(void)f.editor->DetachHost();} catch(...) {threw=true;}
        Require(threw,"throw-detach did not propagate the injected host failure");
        Require(callbacks==1 && cancelled==RoiError::Cancelled,
            "throw-detach did not settle the sealed record exactly once as Cancelled");
        Require(f.editor->GetState().isAttached,"throw-detach dropped the attachment before retry");
        Require(DetachEditor(*f.editor),"throw-detach retry failed");
        Require(callbacks==1,"throw-detach retry settled the record again");
    }

    // CancelSave terminates an already accepted deferred commit as Cancelled
    // and must not publish it when the computation ends.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"cancel-save draft failed");
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"cancel-save operation admission failed");
        Require(f.gate->WaitEntered(),"cancel-save worker did not enter");
        int commitCallbacks=0;RoiError commitError=RoiError::Unavailable;
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++commitCallbacks;commitError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"cancel-save commit admission failed");
        const auto before=f.data->GetDataGraph().commitId;
        Require(f.editor->SendRequest({RoiEditingAction::CancelSave}).error==RoiError::None,
            "cancel-save request failed");
        Require(commitCallbacks==1 && commitError==RoiError::Cancelled,
            "cancel-save did not settle the accepted commit Cancelled");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return !f.editor->GetState().isComputing;});
        Require(f.data->GetDataGraph().commitId==before,
            "cancel-save still published the deferred commit");
        Require(DetachEditor(*f.editor),"cancel-save detach failed");
    }

    // Replacement settles the superseded record Cancelled exactly once.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async replacement draft failed");
        int first=0,second=0;
        RoiError firstError=RoiError::Unavailable,secondError=RoiError::Unavailable;
        bool secondRoisEmpty=true;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++first;firstError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"first replacement admission failed");
        Require(f.gate->WaitEntered(),"first replacement worker did not enter");
        auto operation=f.GetOperation();
        operation.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,0,RoiRadiusUnit::Voxels};
        Require(f.editor->SendOperationAsync(operation,false,
                [&](RoiOperationResult result){++second;secondError=result.error;
                    secondRoisEmpty=result.rois.empty();})
                .status==RoiEditingAdmissionStatus::Accepted,"replacement operation admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return second!=0;});
        Require(first==1 && firstError==RoiError::Cancelled
            && second==1 && secondError==RoiError::None && !secondRoisEmpty,
            "operation replacement settlement was not exactly once or had the wrong result");
        Require(DetachEditor(*f.editor),"async replacement detach failed");
    }

    // Clear settles the deferred commit Cancelled; empty callbacks still commit.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async clear draft failed");
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"clear fixture operation admission failed");
        Require(f.gate->WaitEntered(),"clear fixture worker did not enter");
        int cancelled=0;RoiError clearError=RoiError::Unavailable;
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++cancelled;clearError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"clear fixture commit admission failed");
        const auto before=f.data->GetDataGraph().commitId;
        Require(f.editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None,
            "async clear cancel failed");
        Require(cancelled==1 && clearError==RoiError::Cancelled
            && f.data->GetDataGraph().commitId==before,
            "clear settlement was not exactly once with Cancelled or published data");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return !f.editor->GetState().isComputing;});
        Require(DetachEditor(*f.editor),"async clear detach failed");
    }
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async empty-callback draft failed");
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"empty-callback operation admission failed");
        Require(f.gate->WaitEntered(),"empty-callback worker did not enter");
        const auto before=f.data->GetDataGraph().commitId;
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},{})
                .status==RoiEditingAdmissionStatus::Accepted,"empty-callback commit admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return f.data->GetDataGraph().commitId!=before;});
        Require(f.data->GetDataGraph().commitId==before+1,
            "empty-callback deferred commit did not commit the draft");
        Require(DetachEditor(*f.editor),"async empty-callback detach failed");
    }

    // Worker failure reaches both the operation and the deferred commit record.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async worker-failure draft failed");
        int operationCallbacks=0,commitCallbacks=0;
        RoiError operationError=RoiError::None,commitError=RoiError::None;
        auto bad=f.GetOperation();
        bad.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,-1,RoiRadiusUnit::Voxels};
        Require(f.editor->SendOperationAsync(bad,true,
                [&](RoiOperationResult result){++operationCallbacks;operationError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"worker-failure operation admission failed");
        Require(f.gate->WaitEntered(),"worker-failure worker did not enter");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){++commitCallbacks;commitError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"worker-failure commit admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return commitCallbacks!=0;});
        Require(operationCallbacks==1 && operationError==RoiError::InvalidRequest
            && commitCallbacks==1 && commitError==RoiError::InvalidRequest,
            "worker failure terminals were not delivered or had the wrong error");
        Require(DetachEditor(*f.editor),"async worker-failure detach failed");
    }

    // Detach failure (blocked worker) and the later success both keep the
    // settlement single-shot.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async detach draft failed");
        int callbacks=0;RoiError detachError=RoiError::None;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,
                [&](RoiOperationResult result){++callbacks;detachError=result.error;})
                .status==RoiEditingAdmissionStatus::Accepted,"detach fixture operation admission failed");
        Require(f.gate->WaitEntered(),"detach fixture worker did not enter");
        Require(!f.editor->DetachHost() && f.editor->GetState().isAttached,
            "blocked detach unexpectedly succeeded");
        Require(callbacks==1 && detachError==RoiError::Cancelled,
            "failed detach did not settle the accepted record as Cancelled");
        f.gate->Release();
        Require(DetachEditor(*f.editor),"async detach retry failed");
        Require(callbacks==1,"detach settlement was repeated");
    }

    // Reentrant and throwing callbacks: the record seals before invocation, so a
    // reentrant request is admitted and a thrown exception cannot re-settle it.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async reentrant draft failed");
        int commits=0;bool reentered=false;RoiError reentrantError=RoiError::Unavailable;
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"reentrant operation admission failed");
        Require(f.gate->WaitEntered(),"reentrant worker did not enter");
        Require(f.editor->SendRequestAsync({RoiEditingAction::Commit},
                [&](RoiResult result){
                    ++commits;reentrantError=result.error;
                    RoiEditingRequest next;next.action=RoiEditingAction::Begin;next.draft=f.GetDraft();
                    reentered=f.editor->SendRequestAsync(next,[&](RoiResult){})
                        .status==RoiEditingAdmissionStatus::Accepted;
                })
                .status==RoiEditingAdmissionStatus::Accepted,"reentrant commit admission failed");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return commits!=0;});
        Require(commits==1 && reentrantError==RoiError::None && reentered,
            "reentrant async request from a callback failed or the record was not sealed");
        // The reentrant callback already opened a new draft; use a synchronous
        // draft action so the throwing callback tests completion isolation
        // instead of a duplicate Begin.
        Require(f.editor->SendRequestAsync({RoiEditingAction::SetMetadata,f.GetDraft()},
                [](RoiResult){throw std::runtime_error("async callback throw");})
                .status==RoiEditingAdmissionStatus::Accepted,"throwing callback admission failed");
        Require(f.editor->SendRequest({RoiEditingAction::Cancel}).error==RoiError::None
            && f.editor->SendRequest({RoiEditingAction::Begin,f.GetDraft()}).error==RoiError::None,
            "throwing callback broke the editor");
        Require(DetachEditor(*f.editor),"async reentrant detach failed");
    }

    // SendInput route: roi.commit during computation is admitted through the
    // async contract and publishes on the owner tick.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"async input draft failed");
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"input fixture operation admission failed");
        Require(f.gate->WaitEntered(),"input fixture worker did not enter");
        InteractionEvent event;event.viewId="main";event.eventKind=InteractionEventKind::PrimaryPress;
        event.x=1;event.y=1;
        const auto press=f.host->binding.onAction("roi.commit",event,{});
        Require(press.isHandled && press.isSucceeded,
            "input commit was not admitted during computation");
        const auto trigger=f.host->binding.onTrigger("roi.commit",ActionContext{});
        Require(trigger.GetAdmission()==ActionAdmissionStatus::Accepted,
            "trigger commit was not admitted during computation");
        const auto before=f.data->GetDataGraph().commitId;
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return f.data->GetDataGraph().commitId!=before;});
        Require(f.data->GetDataGraph().commitId==before+1,
            "input-routed async commit did not publish the draft");
        Require(DetachEditor(*f.editor),"async input detach failed");
    }

    // Sync admission must reject deferred actions without side effects. This
    // window has isComputing=true; isSaving is asserted unchanged as well.
    {
        AsyncEditorFixture f;
        Require(f.BeginDraft(),"sync no-side-effect draft failed");
        Require(f.editor->SendOperationAsync(f.GetOperation(),true,{})
                .status==RoiEditingAdmissionStatus::Accepted,"sync no-side-effect operation admission failed");
        Require(f.gate->WaitEntered(),"sync no-side-effect worker did not enter");
        RoiEditingRequest commit;commit.action=RoiEditingAction::Commit;
        commit.draft=f.GetDraft();commit.output=RoiOutputMode::UpdateTarget;
        commit.primitive=f.GetDraft().definition.nodes.front().primitive;
        commit.selection=RoiSelectionMode::Add;
        const auto beforeState=f.editor->GetState();
        const auto beforeCommit=f.data->GetDataGraph().commitId;
        const auto sync=f.editor->SendRequest(commit);
        const auto afterState=f.editor->GetState();
        Require(sync.error==RoiError::InvalidRequest
            && afterState.hasDraft==beforeState.hasDraft
            && afterState.output==beforeState.output
            && afterState.selection==beforeState.selection
            && afterState.operation.error==beforeState.operation.error
            && afterState.operation.rois.size()==beforeState.operation.rois.size()
            && afterState.error==beforeState.error
            && afterState.isComputing==beforeState.isComputing
            && afterState.isSaving==beforeState.isSaving
            && f.data->GetDataGraph().commitId==beforeCommit,
            "deferred sync commit mutated draft state or preserved no side-effect bound");
        RoiEditingRequest begin;begin.action=RoiEditingAction::BeginOperation;
        begin.operation=f.GetOperation();
        RoiEditingRequest update;update.action=RoiEditingAction::SetOperation;
        update.operation=f.GetOperation();
        Require(f.editor->SendRequest(begin).error==RoiError::InvalidRequest
            && f.editor->SendRequest(update).error==RoiError::InvalidRequest
            && f.editor->GetState().isComputing==beforeState.isComputing,
            "sync operation entry admitted work instead of rejecting admission");
        int callbacks=0;
        // The rich commit above is intentionally invalid for UpdateTarget on a
        // Create draft; the async control must use a legal minimal Commit so it
        // exercises admission, not ApplyCommitRequest rejection.
        RoiEditingRequest asyncCommit;asyncCommit.action=RoiEditingAction::Commit;
        Require(f.editor->SendRequestAsync(asyncCommit,[&](RoiResult){++callbacks;})
                .status==RoiEditingAdmissionStatus::Accepted,"async control admission failed in busy window");
        Require(callbacks==0,"async control completed before the worker gate");
        f.gate->Release();
        PumpEditor(*f.editor,[&]{return callbacks!=0;});
        Require(callbacks==1,"async control did not complete exactly once");
        Require(DetachEditor(*f.editor),"sync no-side-effect detach failed");
    }
}

static int Run(int argc,char** argv)
{
#ifdef _MSC_VER
    // 生命周期负例失败时向 CTest 返回错误，不弹出阻塞自动化的 CRT 对话框。
    _set_abort_behavior(0,_WRITE_ABORT_MSG|_CALL_REPORTFAULT);
    _set_error_mode(_OUT_TO_STDERR);
    for(const auto mode:{_CRT_WARN,_CRT_ERROR,_CRT_ASSERT}) {
        _CrtSetReportMode(mode,_CRTDBG_MODE_FILE);
        _CrtSetReportFile(mode,_CRTDBG_FILE_STDERR);
    }
#endif
    try {if(argc==2 && std::string(argv[1])=="vg-volume"){TestVolumePresentation();TestVolumeEffectAllowsIsoDataStage();TestVolumeEffectPolyDataTarget();return 0;}if(argc==2 && std::string(argv[1])=="vg-boundary-display"){TestBoundaryPresentation();return 0;}
        if (argc == 2 && std::string(argv[1]) == "roi-shell") {
            TestTrueRoiShellInnerCavity();
            TestAnalyticCropRoiDisplay();
            TestAnalyticOverDomainBoxAndUnion();
            TestAnalyticOpenShellAndDifferenceOutwardNormals();
            return 0;
        }
        if(argc==2&&std::string(argv[1])=="roi-shell-contour"){TestShellContourOccludedBrush();return 0;}
        if(argc==2&&std::string(argv[1])=="vg-shapes"){TestCurves();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-render-demand"){TestSparseProjectionRenderDemand();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-cpu"){TestSparseProjectionMask();return 0;}
        if(argc==2&&std::string(argv[1])=="simple-slice-source-intersection"){TestSimpleSliceSourceIntersection();return 0;}
        if(argc==2&&std::string(argv[1])=="contour-draft-replacement"){TestContourDraftReplacement();return 0;}
        if((argc==2 || argc==3)&&std::string(argv[1])=="projection-cap"){TestSparseProjectionCapFrames(argc==3?argv[2]:nullptr);TestPublicProjectionCapWorker();TestCapFeedbackFrameRetirement();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-cap-retirement"){TestSparseProjectionCapRetirement();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-render"){TestProjectionFrameResources();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-views"){TestSparseProjectionViews();return 0;}
        if(argc==2&&std::string(argv[1])=="selected-layer"){TestSelectedSurfaceLayerSections();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-fast-toggle"){TestFormalHideShowWhilePreparing();return 0;}
        if(argc==2&&std::string(argv[1])=="multi-roi-display"){TestMultiRoiSimultaneousDisplay();TestLargeRoiDisplayLod();TestEmptyComplexRoiDisplayStatus();TestSliceOnlyProductRequires3DUpgrade();TestFormalDisplaySurvivesDraftPreemption();return 0;}
        if(argc==2&&std::string(argv[1])=="projection-regression"){TestSparseProjectionViewport();TestFormalProjectionRetirement();return 0;}
        if(argc==2&&std::string(argv[1])=="sparse-geometry"){TestSparseGeometryFunctions();TestSparseContourStageCancellation();TestSparseClippingAndObservers();TestSparseValidityAndIndependentViews();TestSparseMeshSourceAndHalfSpace();TestSparseDegenerateMeshAndCrossingContours();return 0;}
        if(argc==3&&std::string(argv[1])=="real-ct"){TestHostEditing(argv[2]);return 0;}
        if(argc==2&&std::string(argv[1])=="host-detach-retry"){TestHostEditing(nullptr);return 0;}
        if(argc==2&&std::string(argv[1])=="detach-notification-wait"){TestOwnerNotificationWait();return 0;}
        if(argc==2&&std::string(argv[1])=="cancel-operation-wait"){TestOwnerOperationWait(false);return 0;}
        if(argc==2&&std::string(argv[1])=="detach-operation-wait"){TestOwnerOperationWait(true);return 0;}
        if(argc==2&&std::string(argv[1])=="cancel-display-wait"){TestOwnerDisplayWait(false);return 0;}
        if(argc==2&&std::string(argv[1])=="detach-display-wait"){TestOwnerDisplayWait(true);return 0;}
        if(argc==2&&std::string(argv[1])=="worker-cancellation"){TestWorkerDestruction(false,true);return 0;}
        if(argc==2&&std::string(argv[1])=="worker-destruction"){TestWorkerDestruction(false);return 0;}
        if(argc==2&&std::string(argv[1])=="notification-exception"){TestWorkerDestruction(true);TestChunkedDisplay(true);return 0;}
        if(argc==2&&std::string(argv[1])=="display"){TestChunkedDisplay();TestSliceOnlyDisplay();TestProgressiveDisplay();TestCommittedComplexDisplayStatus();return 0;}
        if(argc==2&&std::string(argv[1])=="implicit-begin"){TestAdaptiveImplicitBegin();return 0;}
        if(argc==2&&std::string(argv[1])=="control-points"){TestControlPointEditing();TestSliceHandlesAndDrawingGestures();TestSliceBoxHandleLayout();return 0;}
        if(argc==2&&std::string(argv[1])=="control-point-widget"){return GetRoiControlPointWidgetFailures();}
        if(argc==2&&std::string(argv[1])=="roi-prepared-candidate"){TestPreparedRoiCandidateContract();return 0;}
        if(argc==2&&std::string(argv[1])=="roi-async"){TestAsyncCompletionContract();return 0;}
        if(argc==2&&std::string(argv[1])=="roi-internal-lease"){TestInternalLeaseAuthority();return 0;}
        TestSimpleSliceSourceIntersection();TestContourDraftReplacement();TestSparseProjectionCapFrames();TestPublicProjectionCapWorker();TestCapFeedbackFrameRetirement();TestSparseProjectionCapRetirement();TestSparseProjectionMask();TestProjectionFrameResources();TestSparseProjectionViews();TestSparseProjectionViewport();TestSelectedSurfaceLayerSections();TestTrueRoiShellInnerCavity();TestAnalyticCropRoiDisplay();TestAnalyticOverDomainBoxAndUnion();TestShellContourOccludedBrush();TestFormalProjectionRetirement();TestFormalHideShowWhilePreparing();TestMultiRoiSimultaneousDisplay();TestLargeRoiDisplayLod();TestEmptyComplexRoiDisplayStatus();TestSliceOnlyProductRequires3DUpgrade();TestFormalDisplaySurvivesDraftPreemption();TestSparseGeometryFunctions();TestSparseContourStageCancellation();TestSparseClippingAndObservers();TestSparseValidityAndIndependentViews();TestSparseMeshSourceAndHalfSpace();TestSparseDegenerateMeshAndCrossingContours();TestEditor();TestCurves();TestDrawingAndLatestOperation();TestOperationNotificationLifetime();TestOutputIdentityAndDisplay();TestAppliedSplit();TestPreparedRoiCandidateContract();TestAsyncCompletionContract();TestInternalLeaseAuthority();TestCommittedComplexDisplayStatus();TestControlPointEditing();TestSliceHandlesAndDrawingGestures();TestSliceBoxHandleLayout();TestSliceHandlesAndDrawingGestures(true);
        TestAnalyticOpenShellAndDifferenceOutwardNormals();
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

int main(int argc,char** argv)
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
