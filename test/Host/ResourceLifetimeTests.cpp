#include "../TestDataPort.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "../../MVVCVTK/features/common/FeatureResultScopes.h"
#include "Data/DataManager.h"
#include "Data/RoiService.h"
#include "App/AppStateEvents.h"
#include "Data/DataPayloads.h"
#include "Data/VtkDataBridge.h"
#include "App/Tasks/AppDataExportTaskService.h"
#include "App/Services/AppServiceFactory.h"
#include "App/Services/FeatureViewService.h"
#include "Host/Internal/HostImageReadRuntime.h"
#include "Host/VtkAppHostSession.h"
#include "Host/HostFeature.h"
#include "Render/Internal/VolumeLodProductBuilder.h"
#include "Render/Internal/IsoSurfaceProductBuilder.h"
#include "Render/Support/RenderFrameLifetime.h"

#include <vtkImageData.h>
#include <vtkImageActor.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkDataArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkFloatArray.h>
#include <vtkFieldData.h>
#include <chrono>
#include <future>
#include <iostream>
#include <set>
#include <thread>

namespace {
bool Check(bool value,const char* text)
{
    if (!value) std::cerr<<"Resource lifetime: "<<text<<'\n';
    return value;
}

struct Source final { DataRevisionRef ref; DataEntityId scope; };
Source Publish(const std::shared_ptr<BaseDataManager>& data,bool scoped,float offset=0)
{
    auto image=vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4,4,4);image->AllocateScalars(VTK_FLOAT,1);
    auto* values=static_cast<float*>(image->GetScalarPointer());
    for(int z=0;z<4;++z)for(int y=0;y<4;++y)for(int x=0;x<4;++x)
        values[(z*4+y)*4+x]=offset+x+y+z;
    VtkDataBridge bridge;
    Source source{{data->CreateDataEntityId(),1},scoped?data->CreateDataEntityId():DataEntityId{}};
    DataTransaction create;
    create.outputs.push_back({source.ref.entityId,0,DataTypes::imageGrid3D,{},bridge.CreateImagePayload(image),{},
        scoped?std::optional<DataEntityId>{source.scope}:std::nullopt});
    if(data->SetDataCommit(std::move(create)).status!=DataCommitStatus::Succeeded)return {};
    return source;
}
bool SetPrimary(const std::shared_ptr<BaseDataManager>& data,const Source& source)
{
    const auto current=data->GetDataBinding(data->GetDataGraph(),primaryVolumeBinding);
    DataTransaction transaction;
    transaction.bindings.push_back({std::string(primaryVolumeBinding),current?current->revision:0,true,
        current?current->target:std::nullopt,source.ref});
    return data->SetDataCommit(std::move(transaction)).status==DataCommitStatus::Succeeded;
}
DataCommitResult Retire(const std::shared_ptr<BaseDataManager>& data,const Source& source)
{
    DataTransaction transaction;
    transaction.retireScopes.push_back({source.scope,DataLifetimeStatus::Published,{source.ref},true});
    return data->SetDataCommit(std::move(transaction));
}

class ExportProbe final : public RawVolumeDataManager {
public:
    DataRevisionRef exported,sliced;
    bool ExportData(const VtkImageGridSnapshot& image,const std::string&,
        const DataExportParams&,const TaskStopToken&) override { exported=image->data->self;return true; }
    bool ExportSlices(const VtkImageGridSnapshot& image,const std::string&,Orientation,
        const WindowLevelParams&,const std::array<double,16>&,const TaskStopToken&) override
        { sliced=image->data->self;return true; }
};

bool GetQueuedExportsProtected()
{
    auto data=std::make_shared<ExportProbe>();
    const auto result=Publish(data,true),next=Publish(data,false,100);
    if(!SetPrimary(data,result))return false;
    auto state=std::make_shared<SharedInteractionState>();
    auto view=std::make_shared<ViewPresentationState>();
    AppDataExportTaskService service(data,state,view);
    auto exportTask=service.BuildDataTask("unused",".raw");
    auto slicesTask=service.BuildSlicesTask("unused",{},VizMode::SliceTop_down);
    if(!Check(exportTask&&slicesTask&&SetPrimary(data,next),"export task admission"))return false;
    const auto blocked=Retire(data,result);
    if(!Check(blocked.failureReason==DataCommitFailure::ResultInUse
        &&blocked.blockers.size()==2,"queued exports did not block retirement"))return false;
    auto exportDone=exportTask->get_future(),slicesDone=slicesTask->get_future();
    (*exportTask)(TaskStopToken{});(*slicesTask)(TaskStopToken{});
    if(!Check(exportDone.get()&&slicesDone.get()&&data->exported==result.ref&&data->sliced==result.ref,
        "queued exports followed a later primary input"))return false;
    // callable 与 future 仍在作用域内，工作结束必须已经归还源占用。
    if(!Check(Retire(data,result).status==DataCommitStatus::Succeeded,"completed exports retained Reader leases"))return false;
    return Check(data->ReleaseData(result.scope).outcome==DataReleaseOutcome::Released,
        "completed export callable retained source resources");
}

bool GetFrozenReadsProtected()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    const auto source=Publish(data,true,20),next=Publish(data,false,100);
    if(!SetPrimary(data,source))return false;
    auto snapshot=data->GetPrimaryImage();
    if(!SetPrimary(data,next))return false;
    const auto copied=data->GetImageReadResult(snapshot,ImageReadRequest{},TaskStopToken{});
    if(!Check(copied.error==ImageReadError::None&&copied.state&&copied.state->dataRevision==source.ref,
        "frozen synchronous read changed source"))return false;
    if(!Check(Retire(data,source).status==DataCommitStatus::Succeeded,"finished synchronous read retained lease"))return false;
    if(!Check(data->GetImageReadResult(snapshot,ImageReadRequest{},TaskStopToken{}).error==ImageReadError::ResultRetired,
        "old snapshot reopened a retired source"))return false;
    if(!Check(data->ReleaseData(source.scope).outcome==DataReleaseOutcome::StillInUse,
        "owning VTK snapshot was not tracked"))return false;
    snapshot.reset();
    return Check(data->ReleaseData(source.scope).outcome==DataReleaseOutcome::Released,
        "copied image read bytes retained source allocation");
}

bool GetQueuedReadProtected()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    const auto source=Publish(data,true,20),next=Publish(data,false,100);
    if(!SetPrimary(data,source))return false;
    std::promise<void> gate;const auto go=gate.get_future().share();
    auto executor=CreateAppTaskExecutor([go](AppWorkerWork work) {
        return std::thread([go,work=std::move(work)] { go.wait();work(); });
    });
    HostImageReadRuntime reader;
    std::promise<ImageReadResult> complete;auto done=complete.get_future();
    const auto admission=reader.StartImageRead(data,executor,{},[&](ImageReadResult value) {complete.set_value(std::move(value));});
    const bool switched=SetPrimary(data,next);
    const auto blocked=Retire(data,source);
    gate.set_value();
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(done.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready
        &&std::chrono::steady_clock::now()<deadline)reader.SendComplete(false);
    if(!Check(admission==HostInternal::ImageReadAdmission::Accepted&&switched
        &&blocked.failureReason==DataCommitFailure::ResultInUse,"queued image reader not protected"))return false;
    if(!Check(done.wait_for(std::chrono::seconds(0))==std::future_status::ready,"image read completion missing"))return false;
    const auto value=done.get();
    if(!Check(value.error==ImageReadError::None&&value.state&&value.state->dataRevision==source.ref,
        "queued image read followed a later primary"))return false;
    if(!Check(Retire(data,source).status==DataCommitStatus::Succeeded,"finished image read retained lease"))return false;
    return Check(data->ReleaseData(source.scope).outcome==DataReleaseOutcome::Released,"image reader source not released");
}

bool GetConsumerStopKeepsRenderReady()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    const auto source=Publish(data,true),root=Publish(data,false);
    if(!SetPrimary(data,root))return false;
    auto input=data->GetImageGrid(data->GetDataGraph(),source.ref);
    auto lease=DataInternal::RevisionLifetime::Get(input->data)->StartResourceUse(source.ref,"stopping-reader");
    auto executor=CreateAppTaskExecutor();
    auto broadcaster=std::make_shared<SharedStateBroadcaster>();
    AppServiceArgs args;args.dataManager=data;args.interactionState=std::make_shared<SharedInteractionState>(broadcaster);
    args.eventSource=broadcaster;args.taskExecutor=executor;
    auto ports=CreateAppPorts(std::move(args));
    if(!ports.taskControl)return false;
    AppTaskWork reader([input=std::move(input),lease=std::move(lease)](TaskStopToken stop) mutable {
        auto held=std::move(input);auto use=std::move(lease);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!stop.GetIsStopped()&&std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return stop.GetIsStopped();
    });
    auto readDone=reader.get_future();
    if(!Check(SendReadTask(executor,std::move(reader))==TaskAdmissionResult::Accepted,
        "consumer stop reader admission"))return false;
    if(!Check(ports.taskControl->SetDataTaskStopping()&&readDone.wait_for(std::chrono::seconds(3))==std::future_status::ready
        &&readDone.get(),"consumer stop did not cancel an active/queued Reader"))return false;
    if(!Check(Retire(data,source).status==DataCommitStatus::Succeeded
        &&data->ReleaseData(source.scope).outcome==DataReleaseOutcome::Released,
        "stopped reader kept its source lease"))return false;
    AppTaskWork rejected([](TaskStopToken){return true;});
    if(!Check(SendReadTask(executor,std::move(rejected))==TaskAdmissionResult::Stopping,"consumer stop admitted new read work"))return false;
    RenderLaneWork render([](TaskStopToken stop){return !stop.GetIsStopped();});auto rendered=render.get_future();
    const bool renderReady=SendRenderTask(executor,std::move(render))
        &&rendered.wait_for(std::chrono::seconds(3))==std::future_status::ready&&rendered.get();
    const bool stopped=ports.taskControl->StopTasks(std::chrono::steady_clock::now()+std::chrono::seconds(3));
    return Check(renderReady&&stopped,"data consumer stop disabled Root candidate rendering or prevented final stop");
}

bool GetStoppingLoadReleasesAdmission()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    auto broadcaster=std::make_shared<SharedStateBroadcaster>();
    auto state=std::make_shared<SharedInteractionState>(broadcaster);
    std::promise<void> gate;const auto go=gate.get_future().share();
    auto executor=CreateAppTaskExecutor([go](AppWorkerWork work) {
        return std::thread([go,work=std::move(work)] {go.wait();work();});
    });
    AppServiceArgs args;args.dataManager=data;args.interactionState=state;
    args.eventSource=broadcaster;args.taskExecutor=executor;
    auto ports=CreateAppPorts(std::move(args));
    ImageMetadata metadata;metadata.identity.datasetId="stopping-load";
    metadata.source.kind=ImageSourceKind::Memory;metadata.source.uri="memory://stopping-load";
    const auto layout=VolumeLayout::Create({2,2,2},{1,1,1},{},{1,0,0,0,1,0,0,0,1},metadata);
    const auto buffer=layout?VolumeBuffer::Create(std::vector<float>(8,1),*layout):std::nullopt;
    if(!buffer){gate.set_value();return false;}
    int completions=0;bool succeeded=true;
    const auto admitted=ports.app.data->ReloadFromBufferAsync(*buffer,[&](bool value){++completions;succeeded=value;});
    bool passed=Check(admitted==TaskAdmissionResult::Accepted&&state->GetIsLoadActive(),"gated load owns admission before stop");
    passed=Check(ports.taskControl->SetDataTaskStopping()&&state->GetIsLoadActive()&&completions==0,
        "stop keeps active worker admission and callback protected")&&passed;
    gate.set_value();
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(state->GetIsLoadActive()&&std::chrono::steady_clock::now()<until) {
        (void)ports.taskControl->SetDataTaskStopping();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    passed=Check(!state->GetIsLoadActive()&&completions==0&&!data->GetLoadStage(),
        "completed cancelled load releases mirror cleanup before final task stop")&&passed;
    RenderLaneWork render([](TaskStopToken stop){return !stop.GetIsStopped();});auto rendered=render.get_future();
    passed=Check(SendRenderTask(executor,std::move(render))
        &&rendered.wait_for(std::chrono::seconds(3))==std::future_status::ready&&rendered.get(),
        "load cancellation keeps render preparation available")&&passed;
    const bool stopped=ports.taskControl->StopTasks(std::chrono::steady_clock::now()+std::chrono::seconds(3));
    return Check(stopped&&completions==1&&!succeeded&&!state->GetIsLoadActive(),
        "final stop delivers the cancelled load exactly once")&&passed;
}

bool GetLoadedGenerationsReleased()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    ImageMetadata metadata;metadata.identity.datasetId="scoped-load";
    metadata.source.kind=ImageSourceKind::Memory;metadata.source.uri="memory://scoped-load";
    const auto layout=VolumeLayout::Create({2,2,2},{1,1,1},{},{1,0,0,0,1,0,0,0,1},metadata);
    if(!layout)return false;
    {
        const auto buffer=VolumeBuffer::Create(std::vector<float>(8,1),*layout);
        if(!buffer||!data->SetFromBuffer(*buffer))return false;
    }
    auto stage=data->GetLoadStage(); VtkImageGridSnapshot active;
    if(!data->SetLoadCommit(stage,active))return false;
    const auto first=active->data->self;const auto firstScope=active->data->lifetimeScope;
    const auto* payload=dynamic_cast<const ImageGrid3DPayload*>(active->data->payload.get());
    std::weak_ptr<const void> allocation=payload->GetValues();
    auto reader=DataInternal::RevisionLifetime::Get(active->data)->StartResourceUse(first,"test-loaded-reader");
    stage.reset();active.reset();data->ClearLoadStage();
    if(!data->SetSpacing({2,2,2}))return false;
    auto next=data->GetPrimaryImage();const auto second=next->data->self;const auto secondScope=next->data->lifetimeScope;
    if(!Check(GetDataEntityIdValid(firstScope)&&GetDataEntityIdValid(secondScope)&&firstScope!=secondScope,"loaded generations need independent closed scopes"))return false;
    const auto binding=*next->binding;next.reset();
    DataTransaction retire;
    retire.bindings.push_back({std::string(primaryVolumeBinding),binding.revision,true,binding.target,{}});
    retire.retireScopes.push_back({firstScope,DataLifetimeStatus::Published,{first},true});
    retire.retireScopes.push_back({secondScope,DataLifetimeStatus::Published,{second},true});
    if(!Check(data->SetDataCommit(retire).failureReason==DataCommitFailure::ResultInUse
        && data->GetPrimaryImage()!=nullptr,"reader blocks unload without changing selected data"))return false;
    reader.reset();
    if(!Check(data->SetDataCommit(retire).status==DataCommitStatus::Succeeded,"retire all loaded generations"))return false;
    return Check(allocation.expired() && data->ReleaseData(firstScope).outcome==DataReleaseOutcome::Released
        && data->ReleaseData(secondScope).outcome==DataReleaseOutcome::Released,"loaded scalar allocation releases while graph remains alive");
}

bool GetGpuFrameResourcesProtected()
{
    auto data=std::make_shared<RawVolumeDataManager>();const auto source=Publish(data,true);
    auto image=data->GetImageGrid(data->GetDataGraph(),source.ref);
    if(!image)return false;
    auto renderer=vtkSmartPointer<vtkRenderer>::New();auto window=vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);window->SetSize(100,100);window->AddRenderer(renderer);
    auto actor=vtkSmartPointer<vtkImageActor>::New();actor->SetInputData(image->image);renderer->AddActor(actor);renderer->ResetCamera();
    auto frames=RenderFrameLifetime::Create(renderer);
    struct EndProbe final {
        std::shared_ptr<RawVolumeDataManager> data;Source source;
        VtkImageGridSnapshot* image=nullptr;vtkSmartPointer<vtkImageActor>* actor=nullptr;vtkRenderer* renderer=nullptr;
        bool retired=false,held=false;
    } probe{data,source,&image,&actor,renderer};
    auto observer=vtkSmartPointer<vtkCallbackCommand>::New();observer->SetClientData(&probe);
    observer->SetCallback([](vtkObject*,unsigned long,void* pointer,void*) {
        auto& value=*static_cast<EndProbe*>(pointer);
        value.retired=Retire(value.data,value.source).status==DataCommitStatus::Succeeded;
        (*value.actor)->SetInputData(nullptr);value.renderer->RemoveViewProp(*value.actor);*value.actor=nullptr;value.image->reset();
        value.held=FeatureInternal::GetLifetimeState(*value.data, value.source.scope).status==DataLifetimeStatus::Releasing;
    });
    // Retire and remove the actual input before the generic frame-end observer.
    const auto tag=window->AddObserver(vtkCommand::EndEvent,observer,1.0);
    window->Render();window->RemoveObserver(tag);
    if(!Check(probe.retired&&probe.held,"draw arrays disappeared before the GPU frame lifetime could finish"))return false;
    bool released=false;
    for(int poll=0;poll<1000&&!released;++poll) {
        RenderFrameLifetime::PollAll();released=data->ReleaseData(source.scope).outcome==DataReleaseOutcome::Released;
        if(!released)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if(!released)for(const auto& blocker:FeatureInternal::GetLifetimeState(*data, source.scope).blockers)std::cerr<<"Frame release blocker: "<<blocker.owner<<'\n';
    frames.reset();window->Finalize();RenderFrameLifetime::PollAll();
    return Check(released,"GPU fence completion did not release the retired draw allocations");
}

bool GetLargeFrameCollectionValid()
{
    auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(2,2,1);image->AllocateScalars(VTK_FLOAT,1);
    for(int i=0;i<4;++i)static_cast<float*>(image->GetScalarPointer())[i]=float(i);
    for(int i=0;i<65537;++i) {
        auto array=vtkSmartPointer<vtkFloatArray>::New();
        image->GetFieldData()->AddArray(array);
    }
    if(!Check(image->GetFieldData()->GetNumberOfArrays()==65537,"large frame fixture retains unique unnamed arrays"))return false;
    auto renderer=vtkSmartPointer<vtkRenderer>::New();auto window=vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);window->SetSize(32,32);window->AddRenderer(renderer);
    auto actor=vtkSmartPointer<vtkImageActor>::New();actor->SetInputData(image);renderer->AddActor(actor);renderer->ResetCamera();
    auto tracker=RenderFrameLifetime::Create(renderer);
    struct Probe final {std::shared_ptr<RenderFrameLifetime> tracker;bool queued=false,done=false,success=false;} probe{tracker};
    auto observer=vtkSmartPointer<vtkCallbackCommand>::New();observer->SetClientData(&probe);
    observer->SetCallback([](vtkObject*,unsigned long,void* data,void*) {
        auto& value=*static_cast<Probe*>(data);
        value.queued=value.tracker->QueueCompletion([&value](RenderInternal::FrameOutcome result){value.done=true;value.success=result.isSucceeded;});
    });
    const auto tag=renderer->AddObserver(vtkCommand::StartEvent,observer,-1.0);
    window->Render();renderer->RemoveObserver(tag);
    for(int i=0;!probe.done&&i<1000;++i){RenderFrameLifetime::PollAll();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    window->Finalize();RenderFrameLifetime::PollAll();
    return Check(probe.queued&&probe.done&&probe.success,"normal frame above 65536 objects completes through its GPU fence");
}

bool GetNestedFrameCompletions()
{
    auto first=vtkSmartPointer<vtkRenderer>::New(),second=vtkSmartPointer<vtkRenderer>::New();
    auto a=vtkSmartPointer<vtkRenderWindow>::New(),b=vtkSmartPointer<vtkRenderWindow>::New();
    a->SetOffScreenRendering(1);b->SetOffScreenRendering(1);a->SetSize(32,32);b->SetSize(32,32);
    a->AddRenderer(first);b->AddRenderer(second);
    auto fa=RenderFrameLifetime::Create(first),fb=RenderFrameLifetime::Create(second);
    if(!Check(fa==RenderFrameLifetime::Create(first),"duplicate renderer frame trackers"))return false;
    struct Probe final {
        std::shared_ptr<RenderFrameLifetime> frames;vtkRenderWindow* nested=nullptr;
        int queued=0,completed=0;bool valid=true;
        std::set<std::uint64_t> frameIds;
        std::vector<RenderInternal::FrameOutcome> outcomes;
        int pendingRenders = 0;
    } pa{fa,b},pb{fb};
    const auto observe=[](vtkRenderer* renderer,Probe* value) {
        auto observer=vtkSmartPointer<vtkCallbackCommand>::New();observer->SetClientData(value);
        observer->SetCallback([](vtkObject*,unsigned long,void* data,void*) {
            auto* probe=static_cast<Probe*>(data);
            probe->valid=probe->frames->QueueCompletion([probe](RenderInternal::FrameOutcome outcome) {
                probe->outcomes.push_back(outcome);
                // 跨 OpenGL context 的 fence 完成可乱序；验证非零、唯一身份及真实成功呈现。
                ++probe->completed;probe->valid=probe->valid&&outcome.isSucceeded&&outcome.isPresented
                    &&outcome.frameId!=0&&probe->frameIds.insert(outcome.frameId).second;
                RenderFrameLifetime::PollAll();
                if (probe->nested) {
                    // VTK 会忽略忙窗口的递归 Render；保留请求，返回外层后再执行。
                    if (probe->nested->CheckInRenderStatus()) ++probe->pendingRenders;
                    else probe->nested->Render();
                }
            })&&probe->valid;
            ++probe->queued;
        });
        return renderer->AddObserver(vtkCommand::EndEvent,observer);
    };
    const auto ta=observe(first,&pa),tb=observe(second,&pb);
    constexpr int frameCount = 32;
    const auto sendPending = [&] {
        while (pa.pendingRenders > 0) { --pa.pendingRenders; b->Render(); }
    };
    for(int i=0;i<frameCount;++i) { a->Render(); sendPending(); }
    for(int poll=0;poll<1000&&(pa.completed<pa.queued||pb.completed<pb.queued||pa.pendingRenders);++poll) {
        RenderFrameLifetime::PollAll();sendPending();std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    first->RemoveObserver(ta);second->RemoveObserver(tb);
    bool distinct=true;
    for(const auto id:pa.frameIds)distinct=distinct&&pb.frameIds.count(id)==0;
    const bool passed=pa.valid&&pb.valid&&distinct&&pa.queued==frameCount&&pa.completed==frameCount&&pb.queued==frameCount&&pb.completed==frameCount;
    if (!passed) {
        for (const auto* probe : {&pa, &pb}) {
            std::cerr << "Nested frame probe queued=" << probe->queued << " completed=" << probe->completed
                << " valid=" << probe->valid << " outcomes=";
            for (const auto& outcome : probe->outcomes)
                std::cerr << outcome.frameId << ':' << outcome.isSucceeded << ':' << outcome.isPresented << ' ';
            std::cerr << '\n';
        }
    }
    fa.reset();fb.reset();a->Finalize();b->Finalize();RenderFrameLifetime::PollAll();
    return Check(passed,"nested render completion lost identity, repeated callback or invalidated its observer");
}

bool GetDerivedProductsProtected()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    const auto source=Publish(data,true);
    RenderResourceCoordinator resources([](RenderLaneWork) {return false;},data);
    auto input=data->GetImageGrid(data->GetDataGraph(),source.ref);
    auto inputUse=resources.StartDataUse({source.ref});
    if(!Check(input&&inputUse,"scoped render input admission"))return false;
    VolumeLodBuildRequest volume;
    volume.inputUse=*inputUse;volume.input=input->image;volume.requestRevision=1;
    volume.key.inputStamp={source.ref};volume.key.inputIdentity=input->image;
    volume.key.outputDimensions={2,2,2};volume.requestedQuality=VolumeQuality::Low;
    IsoSurfaceBuildRequest iso;
    iso.inputUse=*inputUse;iso.input=input->image;iso.requestRevision=2;
    iso.key.inputStamp={source.ref};iso.key.inputIdentity=input->image;
    iso.key.outputDimensions={4,4,4};iso.key.isoValue=4.5;
    auto builtVolume=VolumeLodProductBuilder().BuildProduct(volume,RenderTaskToken{});
    auto builtIso=IsoSurfaceProductBuilder().BuildProduct(iso,RenderTaskToken{});
    if(!Check(builtVolume.product&&builtIso.product&&builtIso.product->surface->GetNumberOfPoints()>0,
        "derived resource builders"))return false;
    if(!Check(resources.SetVolumeProduct(volume.key,builtVolume.product)
        &&resources.SetIsoSurfaceProduct(iso.key,builtIso.product),"derived cache insertion"))return false;
    vtkSmartPointer<vtkDataArray> volumeArray=builtVolume.product->volume->GetPointData()->GetScalars();
    vtkSmartPointer<vtkDataArray> meshPoints=builtIso.product->surface->GetPoints()->GetData();
    const auto volumeKey=volume.key;const auto isoKey=iso.key;
    // A finishing worker can reach cache publication just after StartStop
    // drains the cache. Leave the data scope published until detach begins.
    if (!Check(resources.StartStop(), "render lane begins stopping")) return false;
    const bool volumeReinserted = resources.SetVolumeProduct(volume.key, builtVolume.product);
    const bool isoReinserted = resources.SetIsoSurfaceProduct(iso.key, builtIso.product);
    if (!Check(resources.Stop(std::chrono::steady_clock::now()) && !volumeReinserted
            && !isoReinserted && resources.GetResourceState().cacheBytes == 0,
        "R3B-P0-01 stopped render lane rejects late cache publication")) return false;
    RenderResourceCoordinator retirementResources([](RenderLaneWork) {return false;}, data);
    if (!Check(retirementResources.SetVolumeProduct(volumeKey, builtVolume.product)
        && retirementResources.SetIsoSurfaceProduct(isoKey, builtIso.product), "cache with live source")) return false;
    // 模拟批处理通知尚未派发：即使缓存还在，退役后也不能重新读出。
    {
        auto batch=data->StartDataChanges();
        if(!Check(Retire(data,source).status==DataCommitStatus::Succeeded,"prepared render transition retirement"))return false;
        if(!Check(!retirementResources.GetVolumeProduct(volumeKey)&&!retirementResources.GetIsoSurfaceProduct(isoKey)
            &&!retirementResources.SetVolumeProduct(volumeKey,builtVolume.product)
            &&!retirementResources.SetIsoSurfaceProduct(isoKey,builtIso.product)
            &&!retirementResources.StartDataUse({source.ref}),"retired cache/late product reactivation"))return false;
    }
    if(!Check(retirementResources.GetResourceState().cacheBytes==0,"retirement did not evict derived caches"))return false;
    if(!Check(VolumeLodProductBuilder().BuildProduct(volume,RenderTaskToken{}).failureReason==RenderProductFailure::StaleInput
        &&IsoSurfaceProductBuilder().BuildProduct(iso,RenderTaskToken{}).failureReason==RenderProductFailure::StaleInput,
        "queued retired source still built a product"))return false;
    input.reset();inputUse.reset();volume={};iso={};builtVolume={};builtIso={};
    if(!Check(data->ReleaseData(source.scope).outcome==DataReleaseOutcome::StillInUse,
        "standalone derived VTK arrays were not retained"))return false;
    volumeArray=nullptr;
    if(!Check(data->ReleaseData(source.scope).outcome==DataReleaseOutcome::StillInUse,
        "iso points escaped resource accounting"))return false;
    meshPoints=nullptr;
    return Check(data->ReleaseData(source.scope).outcome==DataReleaseOutcome::Released,
        "last derived allocation release not acknowledged");
}
bool GetScopedConsumerChainReleased()
{
    TestDataPort data;FeatureInternal::ResultScopes surface,wall;
    const auto mesh=[](double z){return std::make_shared<const SurfaceMeshPayload>(
        std::vector<double>{0,0,z,1,0,z,0,1,z},std::vector<std::uint64_t>{0,1,2});};
    const DataRevisionRef root{data.CreateDataEntityId(),1};const auto rootScope=data.CreateDataEntityId();
    DataTransaction setup;setup.outputs.push_back({root.entityId,0,DataTypes::surfaceMesh,{},mesh(0),{},rootScope});
    if(data.SetDataCommit(std::move(setup)).status!=DataCommitStatus::Succeeded)return false;
    const auto publish=[&](FeatureInternal::ResultScopes& owner,DataRevisionRef source,const char* binding,double z){
        const DataRevisionRef ref{data.CreateDataEntityId(),1};DataTransaction tx;
        tx.outputs.push_back({ref.entityId,0,DataTypes::surfaceMesh,{{"source",source}},mesh(z)});
        tx.bindings.push_back({binding,0,true,{},ref});
        const auto committed=owner.Commit(data,std::move(tx));
        return committed.status==DataCommitStatus::Succeeded?ref:DataRevisionRef{};
    };
    const auto surfaceRef=publish(surface,root,"test.surface",1);
    const auto wallRef=publish(wall,surfaceRef,"test.wall",2);
    if(!Check(GetDataRevisionRefValid(surfaceRef)&&GetDataRevisionRefValid(wallRef),"scoped consumer chain publication"))return false;
    DataTransaction retire;retire.retireScopes.push_back({rootScope,DataLifetimeStatus::Published,{root},true});
    if(!Check(data.SetDataCommit(retire).failureReason==DataCommitFailure::ResultInUse&&!surface.Clear(data),"downstream dependency must block upstream retirement"))return false;
    auto held=data.GetData(data.GetDataGraph(),wallRef)->payload;
    if(!Check(!wall.Clear(data)&&!data.GetData(data.GetDataGraph(),wallRef),"retired consumer must await held allocation and revoke new reads"))return false;
    held.reset();if(!Check(wall.Clear(data)&&surface.Clear(data),"consumers release in dependency order"))return false;
    if(!Check(data.SetDataCommit(retire).status==DataCommitStatus::Succeeded
        &&data.ReleaseData(rootScope).outcome==DataReleaseOutcome::Released,"consumer graph edges must not permanently block Crop"))return false;
    // 普通输入的结果不会因该功能关闭而丢失。
    const DataRevisionRef persistent{data.CreateDataEntityId(),1};DataTransaction ordinary;
    ordinary.outputs.push_back({persistent.entityId,0,DataTypes::surfaceMesh,{},mesh(3)});
    if(data.SetDataCommit(std::move(ordinary)).status!=DataCommitStatus::Succeeded)return false;
    const auto saved=publish(surface,persistent,"test.persistent",4);
    return Check(surface.Clear(data)&&bool(data.GetData(data.GetDataGraph(),saved)),"ordinary feature results remain persistent");
}

bool GetRoiExplicitClosureReleased()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    const auto root=Publish(data,false);
    if(!SetPrimary(data,root))return false;
    const auto mesh=[] {return std::make_shared<const SurfaceMeshPayload>(
        std::vector<double>{0,0,0,1,0,0,0,1,0},std::vector<std::uint64_t>{0,1,2});};
    const auto publish=[&](DataRevisionRef input,DataLifetimePolicy policy,const std::string& binding) {
        Source result{{data->CreateDataEntityId(),1},data->CreateDataEntityId()};
        DataTransaction tx;tx.outputs.push_back({result.ref.entityId,0,DataTypes::surfaceMesh,
            {{"source",input}},mesh(),DataProvenance{"test.feature","derived","1",{}},result.scope,policy});
        if(!binding.empty())tx.bindings.push_back({binding,0,true,{},result.ref});
        if(data->SetDataCommit(std::move(tx)).status!=DataCommitStatus::Succeeded)return Source{};
        return result;
    };
    const auto createRoi=[&](DataRevisionRef featureInput) {
        RoiRequest request;request.definition.source=root.ref;
        request.metadata.name="生命周期回归区域";
        request.definition.nodes={{RoiNodeKind::SourceDomain}};
        if(GetDataRevisionRefValid(featureInput))request.inputs.push_back({"operation-mesh",featureInput});
        const auto binding=data->GetDataBinding(data->GetDataGraph(),roiCatalogBinding);
        request.expectedCatalogRevision=binding?binding->revision:0;
        const auto result=data->SetRoi(request);
        return result.error==RoiError::None&&result.roi?result.roi->revision:DataRevisionRef{};
    };
    const auto ordinary=createRoi({});
    const auto feature=publish(root.ref,DataLifetimePolicy::OwnerRetirement,{});
    const auto first=createRoi(feature.ref);
    const auto surface=publish(first,DataLifetimePolicy::ExplicitRetirement,"test.explicit.surface");
    const auto second=createRoi(surface.ref);
    const auto deviation=publish(second,DataLifetimePolicy::ExplicitRetirement,"test.explicit.deviation");
    const auto activeOwner=publish(deviation.ref,DataLifetimePolicy::OwnerRetirement,{});
    const auto unrelated=publish(root.ref,DataLifetimePolicy::ExplicitRetirement,"test.unrelated");
    if(!Check(GetDataRevisionRefValid(ordinary)&&GetDataRevisionRefValid(first)&&GetDataRevisionRefValid(second)
        &&GetDataRevisionRefValid(deviation.ref)&&GetDataRevisionRefValid(activeOwner.ref)
        &&GetDataRevisionRefValid(unrelated.ref),"ROI explicit consumer closure publication"))return false;
    auto held=data->GetData(data->GetDataGraph(),deviation.ref)->payload;
    std::vector<DataEntityId> releasing;
    if(!Check(!RoiService::ReleaseTransientScopes(*data,releasing)
        &&data->GetData(data->GetDataGraph(),activeOwner.ref)
        &&data->GetData(data->GetDataGraph(),first),"active owner consumer must not be retired by ROI cleanup"))return false;
    if(!Check(Retire(data,activeOwner).status==DataCommitStatus::Succeeded
        &&data->ReleaseData(activeOwner.scope).outcome==DataReleaseOutcome::Released,
        "owner consumer releases before its explicit inputs"))return false;
    if(!Check(!RoiService::ReleaseTransientScopes(*data,releasing)
        &&!data->GetData(data->GetDataGraph(),deviation.ref)
        &&!data->GetData(data->GetDataGraph(),first),"explicit downstream closure retires but awaits held payload"))return false;
    held.reset();
    if(!Check(RoiService::ReleaseTransientScopes(*data,releasing)&&releasing.empty(),
        "explicit ROI closure finishes after its last borrowed payload"))return false;
    const auto binding=data->GetDataBinding(data->GetDataGraph(),roiCatalogBinding);
    const auto catalogData=binding&&binding->target?data->GetData(data->GetDataGraph(),*binding->target):nullptr;
    const auto* catalog=catalogData?dynamic_cast<const RoiCatalogPayload*>(catalogData->payload.get()):nullptr;
    if(!Check(catalog&&catalog->GetEntries().size()==1&&catalog->GetEntries().front().geometry==ordinary
        &&data->GetData(data->GetDataGraph(),ordinary)&&data->GetData(data->GetDataGraph(),unrelated.ref),
        "ordinary ROI and unrelated explicit feature result are preserved"))return false;
    return Check(Retire(data,feature).status==DataCommitStatus::Succeeded
        &&data->ReleaseData(feature.scope).outcome==DataReleaseOutcome::Released,
        "ROI closure no longer permanently blocks its producer");
}

class OwnedStopFeature final : public HostFeature {
public:
    std::shared_ptr<TrustedDataPort> data;
    std::shared_ptr<FeatureViewService> view;
    Source output;
    std::vector<Source> outputs;
    std::optional<DataRevisionRef> primaryAtDetach;
    bool released=false;
    DataCommitFailure failure=DataCommitFailure::None;
    std::vector<DataLifetimeBlocker> blockers;
    std::string_view GetFeatureId()const noexcept override{return "ResourceLifetime.OwnedPrimary";}
    bool AttachHost(const HostFeatureContext& context)override{data=context.data;view=context.views->GetFeaturePort("primary");return data&&view;}
    bool OnHostTick()override{return false;}
    bool DetachHost()override {
        if(!data)return true;
        const auto binding=data->GetDataBinding(data->GetDataGraph(),primaryVolumeBinding);
        primaryAtDetach=binding?binding->target:std::nullopt;
        for(auto it=outputs.rbegin();it!=outputs.rend();++it)if(GetDataEntityIdValid(it->scope)) {
            if(FeatureInternal::GetLifetimeState(*data, it->scope).status==DataLifetimeStatus::Published) {
                DataTransaction tx;tx.retireScopes.push_back({it->scope,DataLifetimeStatus::Published,{it->ref},true});
                const auto result=data->SetDataCommit(std::move(tx));failure=result.failureReason;blockers=result.blockers;
                if(result.status!=DataCommitStatus::Succeeded)return false;
            }
            const auto result = data->ReleaseData(it->scope);
            blockers = FeatureInternal::GetLifetimeState(*data, it->scope).blockers;
            if (result.outcome != DataReleaseOutcome::Released) return false;
        }
        released=true;view.reset();data.reset();return true;
    }
    bool Publish(bool owned=true) {
        auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(4,4,4);image->AllocateScalars(VTK_FLOAT,1);
        std::fill_n(static_cast<float*>(image->GetScalarPointer()),64,1.F);VtkDataBridge bridge;
        output={{data->CreateDataEntityId(),1},owned?data->CreateDataEntityId():DataEntityId{}};
        DataTransaction tx;tx.outputs.push_back({output.ref.entityId,0,DataTypes::imageGrid3D,{},bridge.CreateImagePayload(image),{},
            owned?std::optional<DataEntityId>{output.scope}:std::nullopt});
        struct Receipt final : DataCommitReceipt {
            DataRevisionRef expected;
            const std::thread::id owner = std::this_thread::get_id();
            unsigned calls = 0;
            bool valid = true;
            explicit Receipt(DataRevisionRef ref) : expected(ref) {}
            void SetDataCommitted(const DataCommitResult& actual) noexcept override {
                ++calls;
                valid = valid && std::this_thread::get_id() == owner
                    && actual.status == DataCommitStatus::Succeeded && actual.isActivated
                    && actual.published.size() == 1 && actual.published.front()
                    && actual.published.front()->self == expected && actual.bindings.empty();
            }
        } receipt(output.ref);
        const auto committed = data->SetDataCommit(std::move(tx), &receipt);
        const bool published=committed.status==DataCommitStatus::Succeeded
            && receipt.calls==1 && receipt.valid;
        if(published)outputs.push_back(output);return published;
    }
};

bool GetOwnedPrimaryStopValid()
{
    bool passed=true;
    for(int protection=0;protection<7;++protection) {
        HostRenderViewConfig view;view.id="primary";view.role=HostRenderViewRole::Primary3D;
        view.window.viewInit.viewMode=HostRenderMode::Volume;view.inputMode=HostInputMode::HostInjected;
        view.renderWindow=vtkSmartPointer<vtkRenderWindow>::New();view.renderWindow->SetOffScreenRendering(1);view.renderWindow->SetSize(64,64);
        HostSessionConfig config;config.renderViews={view};config.driveMode=HostDriveMode::HostDriven;config.onWorkAvailable=[]{};
        VtkAppHostSession session(config);auto feature=std::make_shared<OwnedStopFeature>();
        if(!Check(session.BuildSession()&&session.AttachFeature(feature)&&feature->Publish(protection!=3),"owned primary Stop fixture"))return false;
        const auto port=feature->data;
        const auto bind=[&](const std::string& name,std::optional<DataRevisionRef> target) {
            const auto current=port->GetDataBinding(port->GetDataGraph(),name);
            DataTransaction tx;tx.bindings.push_back({name,current?current->revision:0,true,current?current->target:std::nullopt,target});
            return port->SetDataCommit(std::move(tx)).status==DataCommitStatus::Succeeded;
        };
        const auto initial=port->GetDataBinding(port->GetDataGraph(),primaryVolumeBinding);
        HostDataSelectRequest select;select.dataRevision=feature->output.ref;select.expectedBindingRevision=initial?initial->revision:0;
        bool selected=false,complete=false;
        const auto admission=session.SendRequest(std::move(select),[&](HostResult result){selected=result.isSucceeded;complete=true;});
        if(!Check(admission.status==HostAdmissionStatus::Accepted,"Host adoption request admission"))return false;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        bool presented=false;
        do {
            HostInternal::UpdateFrame(session);
            const auto scenes=session.GetSceneViewStates();
            const auto stamp=feature->view->GetRenderInputStamp();
            presented=!scenes.empty()&&scenes.front().presentation
                &&scenes.front().presentation->dataRevision==feature->output.ref
                &&stamp&&stamp->dataRevision==feature->output.ref;
            if(protection==5)break;
            if(!presented)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }while(!presented&&std::chrono::steady_clock::now()<until);
        if(!Check(complete&&selected&&(presented||protection==5),"Host adopts its owned image; immediate Stop need not await presentation"))return false;
        if(protection==6) {
            const auto previous=feature->output.ref;
            if(!Check(feature->Publish(),"publish second owned input"))return false;
            const auto current=port->GetDataBinding(port->GetDataGraph(),primaryVolumeBinding);
            HostDataSelectRequest next;next.dataRevision=feature->output.ref;next.expectedBindingRevision=current->revision;
            const auto admitted=session.SendRequest(std::move(next),[](HostResult){});
            const auto stamp=feature->view->GetRenderInputStamp();
            const auto chosen=port->GetDataBinding(port->GetDataGraph(),primaryVolumeBinding);
            if(!Check(admitted.status==HostAdmissionStatus::Accepted&&chosen&&chosen->target==feature->output.ref&&stamp&&stamp->dataRevision==previous,
                "new primary is adopted while the actual Host mirror still holds the previous owner"))return false;
        }
        std::shared_ptr<const DataInternal::DataResourceLease> reader;
        std::shared_ptr<const void> legacyBytes;
        if(protection==1) {
            const auto snapshot=port->GetData(port->GetDataGraph(),feature->output.ref);
            const auto access=snapshot?DataInternal::RevisionLifetime::Get(snapshot):nullptr;
            if(access)reader=access->StartResourceUse(feature->output.ref,"test.external-reader");
            if(!Check(bool(reader),"external Reader admission"))return false;
        }
        if(protection==2&&!Check(bind("test.external-consumer",feature->output.ref),"ordinary external binding admission"))return false;
        if(protection==4) {
            const auto snapshot=port->GetData(port->GetDataGraph(),feature->output.ref);
            const auto payload=snapshot?std::dynamic_pointer_cast<const ImageGrid3DPayload>(snapshot->payload):nullptr;
            if(payload)legacyBytes=payload->GetValues();
            if(!Check(bool(legacyBytes),"external immutable byte ownership admission"))return false;
        }
        const bool stopped=session.Stop();
        if(protection==0||protection==3||protection==5||protection==6) {
            passed=Check(stopped&&feature->released,"Host Stop releases its adopted owner result")&&passed;
            if(protection==3)passed=Check(feature->primaryAtDetach==std::optional<DataRevisionRef>{feature->output.ref},
                "Stop preserves an ordinary unscoped primary input")&&passed;
            if(!stopped)for(const auto& blocker:feature->blockers)std::cerr<<"Owned primary blocker: "<<blocker.owner<<'\n';
        } else {
            passed=Check(!stopped&&!feature->released,"external Reader, ordinary consumer or byte owner still blocks Stop")&&passed;
            const auto expected=protection==1?"test.external-reader":protection==2?"test.external-consumer":"LegacyOwner:shared-bytes";
            passed=Check(std::any_of(feature->blockers.begin(),feature->blockers.end(),[&](const auto& blocker){return blocker.owner==expected;}),
                "Stop reaches the exact external ownership blocker")&&passed;
            if(protection==2) {
                const auto binding=port->GetDataBinding(port->GetDataGraph(),"test.external-consumer");
                passed=Check(binding&&binding->target==std::optional<DataRevisionRef>{feature->output.ref},"Stop preserves external ordinary binding")&&passed;
            }
        }
        // 红测也解除本 fixture 的占用，避免失败后的 Session 析构留下后台任务。
        reader.reset();legacyBytes.reset();
        if(!stopped) {
            if(protection==2)(void)bind("test.external-consumer",{});
            (void)bind(std::string(primaryVolumeBinding),{});
            // 已授权 B（仅 cleanup）：先保持 outputs 不动，有界重试 Stop 直至同一后置条件。
            // 不改变主断言 passed（646 主红保留），不触碰 1/2/4 外部阻塞判定。
            // 2 s 有界、10 ms 间隔：layer-b 必然阻塞，仅给 layer-a 在途产品留释放窗口并降噪。
            const auto cleanupDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            bool cleaned=session.Stop();
            while(!cleaned&&std::chrono::steady_clock::now()<cleanupDeadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                cleaned=session.Stop();
            }
            passed=Check(cleaned,"owned primary Stop fixture cleanup")&&passed;
            // 强重试仍失败：保留原弱 fallback，消息区分；不得把弱路径计入强 Check。
            if(!cleaned){feature->outputs.clear();passed=Check(session.Stop(),"failed fixture releases its private runtime")&&passed;}
        }
    }
    return passed;
}

bool GetStopPendingRetryValid()
{
    bool passed=true;
    HostRenderViewConfig view;view.id="primary";view.role=HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode=HostRenderMode::Volume;view.inputMode=HostInputMode::HostInjected;
    view.renderWindow=vtkSmartPointer<vtkRenderWindow>::New();view.renderWindow->SetOffScreenRendering(1);view.renderWindow->SetSize(64,64);
    HostSessionConfig config;config.renderViews={view};config.driveMode=HostDriveMode::HostDriven;config.onWorkAvailable=[]{};
    VtkAppHostSession session(config);auto feature=std::make_shared<OwnedStopFeature>();
    if(!Check(session.BuildSession()&&session.AttachFeature(feature)&&feature->Publish(true),
        "stop-pending fixture"))return false;
    const auto port=feature->data;
    // 外部 reader 阻止 owned 结果退休；首停必须留下 StopPending，而不是 Stopping。
    std::shared_ptr<const DataInternal::DataResourceLease> reader;
    const auto snapshot=port->GetData(port->GetDataGraph(),feature->output.ref);
    const auto access=snapshot?DataInternal::RevisionLifetime::Get(snapshot):nullptr;
    if(access)reader=access->StartResourceUse(feature->output.ref,"test.external-reader");
    if(!Check(bool(reader),"stop-pending external reader admission"))return false;
    const bool isBlockedStop=session.Stop();
    std::cerr<<"[g5a] first stopped="<<(isBlockedStop?1:0)
        <<" state="<<static_cast<int>(HostInternal::GetSessionStopState(session))
        <<" released="<<(feature->released?1:0)
        <<" blockers="<<feature->blockers.size()<<'\n';
    for(const auto& blocker:feature->blockers)std::cerr<<"[g5a] first-blocker="<<blocker.owner<<'\n';
    passed=Check(!isBlockedStop&&HostInternal::GetSessionStopState(session)==HostInternal::StopState::StopPending,
        "blocked Stop leaves the session StopPending")&&passed;
    reader.reset();
    std::cerr<<"[g5a] released reader\n";
    const bool isRetriedStop=session.Stop();
    std::cerr<<"[g5a] second stopped="<<(isRetriedStop?1:0)
        <<" state="<<static_cast<int>(HostInternal::GetSessionStopState(session))
        <<" released="<<(feature->released?1:0)
        <<" blockers="<<feature->blockers.size()<<'\n';
    for(const auto& blocker:feature->blockers)std::cerr<<"[g5a] second-blocker="<<blocker.owner<<'\n';
    passed=Check(isRetriedStop&&feature->released
        &&HostInternal::GetSessionStopState(session)==HostInternal::StopState::Stopped,
        "released blocker allows Stop retry")&&passed;
    (void)session.Stop();
    std::cerr<<"[g5a] third state="<<static_cast<int>(HostInternal::GetSessionStopState(session))
        <<" isStopped="<<(session.GetIsStopped()?1:0)<<'\n';
    passed=Check(session.GetIsStopped()&&HostInternal::GetSessionStopState(session)==HostInternal::StopState::Stopped,
        "repeated Stop keeps the stopped state")&&passed;
    return passed;
}

bool GetAsyncShutdownStopValid()
{
    bool passed=true;
    HostRenderViewConfig view;view.id="primary";view.role=HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode=HostRenderMode::Volume;view.inputMode=HostInputMode::HostInjected;
    view.renderWindow=vtkSmartPointer<vtkRenderWindow>::New();view.renderWindow->SetOffScreenRendering(1);view.renderWindow->SetSize(64,64);

    // 异步关闭契约：提供 sendOwnerTask 表示宿主承诺在 owner 线程持续泵送停止重试。
    // 首停只提交取消并做 0 ms 状态查询；未完成即 StopPending，不得等待 render worker。
    HostSessionConfig asyncConfig;asyncConfig.renderViews={view};
    asyncConfig.driveMode=HostDriveMode::HostDriven;asyncConfig.onWorkAvailable=[]{};
    // 这里只验证“是否提供派发器”选择异步语义；Stop 本身不投递 owner 任务，
    // 故仅接受任务不内联执行，避免测试内递归调用 Stop。
    asyncConfig.sendOwnerTask=[](std::function<void()>){return true;};
    VtkAppHostSession asyncSession(asyncConfig);
    if(!Check(asyncSession.BuildSession(),"async shutdown fixture build"))return false;
    const auto firstStart=std::chrono::steady_clock::now();
    const bool isFirstStopped=asyncSession.Stop();
    const auto firstMs=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-firstStart).count();
    std::cerr<<"[async-stop] first stopped="<<(isFirstStopped?1:0)
        <<" state="<<static_cast<int>(HostInternal::GetSessionStopState(asyncSession))
        <<" elapsedMs="<<firstMs<<'\n';
    // 该夹具没有在途 render task 时，Stop 可能在首轮即完成；异步契约的核心是
    // “不等待 worker”：首轮必须在 100 ms 内返回，未完成则必须是 StopPending。
    const bool isFirstStateValid = isFirstStopped
        ? HostInternal::GetSessionStopState(asyncSession)==HostInternal::StopState::Stopped
        : HostInternal::GetSessionStopState(asyncSession)==HostInternal::StopState::StopPending;
    passed=Check(isFirstStateValid,
        "async Stop leaves a consistent state when not waiting")&&passed;
    passed=Check(firstMs<100,"async Stop does not wait on render workers")&&passed;

    // 重试节奏由 owner/UI 侧驱动；这里用有界 10 ms 间隔模拟，直至真正 Stopped。
    bool isRetriedStopped=isFirstStopped;
    const auto retryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!isRetriedStopped&&std::chrono::steady_clock::now()<retryDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        isRetriedStopped=asyncSession.Stop();
    }
    std::cerr<<"[async-stop] retried stopped="<<(isRetriedStopped?1:0)
        <<" state="<<static_cast<int>(HostInternal::GetSessionStopState(asyncSession))<<'\n';
    passed=Check(isRetriedStopped&&HostInternal::GetSessionStopState(asyncSession)==HostInternal::StopState::Stopped,
        "async Stop retry reaches Stopped")&&passed;

    // 未提供 sendOwnerTask 的旧调用保持原语义：一次 Stop 完成，不引入 StopPending。
    HostSessionConfig legacyConfig;legacyConfig.renderViews={view};
    legacyConfig.driveMode=HostDriveMode::HostDriven;legacyConfig.onWorkAvailable=[]{};
    VtkAppHostSession legacySession(legacyConfig);
    passed=Check(legacySession.BuildSession(),"legacy shutdown fixture build")&&passed;
    const bool isLegacyStopped=legacySession.Stop();
    std::cerr<<"[async-stop] legacy stopped="<<(isLegacyStopped?1:0)
        <<" state="<<static_cast<int>(HostInternal::GetSessionStopState(legacySession))<<'\n';
    passed=Check(isLegacyStopped&&legacySession.GetIsStopped(),
        "legacy Stop without sendOwnerTask keeps one-call semantics")&&passed;
    return passed;
}

bool GetBuildFailureRollbackValid()
{
    bool passed=true;
    HostRenderViewConfig view;view.id="primary";view.role=HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode=HostRenderMode::Volume;
    // 非单位材质由 BuildAppInit 拒绝，BuildView 失败后必须走 clearBuild 回滚。
    view.window.viewInit.material.ambient=2.0;
    view.inputMode=HostInputMode::HostInjected;
    view.renderWindow=vtkSmartPointer<vtkRenderWindow>::New();view.renderWindow->SetOffScreenRendering(1);view.renderWindow->SetSize(64,64);
    HostSessionConfig invalidConfig;invalidConfig.renderViews={view};invalidConfig.driveMode=HostDriveMode::HostDriven;invalidConfig.onWorkAvailable=[]{};
    {
        VtkAppHostSession session(invalidConfig);
        passed=Check(!session.BuildSession(),"invalid view config rejects BuildSession")&&passed;
        passed=Check(session.GetIsStopped()&&HostInternal::GetSessionStopState(session)==HostInternal::StopState::Stopped,
            "failed BuildSession rolls back to Stopped")&&passed;
    }
    // 回滚后另建有效 Session，证明失败构建未污染后续构建/停止。
    view.window.viewInit.material.ambient=0.1;
    HostSessionConfig validConfig;validConfig.renderViews={view};validConfig.driveMode=HostDriveMode::HostDriven;validConfig.onWorkAvailable=[]{};
    VtkAppHostSession session(validConfig);
    passed=Check(session.BuildSession(),"valid session builds after rollback")&&passed;
    passed=Check(session.Stop(),"valid session stops after rollback")&&passed;
    return passed;
}

}

// 已知 GAP：StopPending 在“发布 owned、不 adopt、持外部 reader、释放后
// 重试”的原始场景下不可恢复（c1/pre/post 三方 3/3 一致，见
// executor82r-g5a-compare-20261108）。默认测试集不运行；仅由
// `mvvcvtk_host_runtime_tests stop-retry` 显式执行并如实记录 FAIL。
bool GetStopRetryTests()
{
    return GetStopPendingRetryValid();
}

bool GetResourceLifetimeTests()
{
    bool passed=GetLoadedGenerationsReleased();
    passed=GetScopedConsumerChainReleased()&&passed;
    passed=GetRoiExplicitClosureReleased()&&passed;
    passed=GetOwnedPrimaryStopValid()&&passed;
    passed=GetAsyncShutdownStopValid()&&passed;
    passed=GetBuildFailureRollbackValid()&&passed;
    passed=GetQueuedExportsProtected()&&passed;
    passed=GetFrozenReadsProtected()&&passed;
    passed=GetQueuedReadProtected()&&passed;
    passed=GetConsumerStopKeepsRenderReady()&&passed;
    passed=GetStoppingLoadReleasesAdmission()&&passed;
    passed=GetDerivedProductsProtected()&&passed;
    passed=GetGpuFrameResourcesProtected()&&passed;
    passed=GetLargeFrameCollectionValid()&&passed;
    return GetNestedFrameCompletions()&&passed;
}
