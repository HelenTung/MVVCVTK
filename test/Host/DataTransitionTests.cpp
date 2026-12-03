#include "Host/LoadCommitCoordinator.h"
#include "App/Services/AppPorts.h"
#include "App/Services/AppServiceFactory.h"
#include "App/AppState.h"
#include "App/AppStateEvents.h"
#include <vtkPlaneSource.h>
#include <vtkPointData.h>
#include <vtkDataArray.h>
#include <vtkPolyData.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include "Data/DataManager.h"
#include "Data/VtkDataBridge.h"
#include "Render/Internal/RenderEffectStateInternal.h"

#include <vtkActor.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCommand.h>
#include <vtkImageData.h>
#include <vtkMapper.h>
#include <vtkPropCollection.h>
#include <vtkShaderProperty.h>
#include <vtkWeakPointer.h>
#include <array>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
class StageProbe final : public AppDataStagePort {
public:
    DataStageStatus StartDataStage(const VtkImageGridSnapshot&, std::uint64_t) override
    {
        ++starts;
        if (onStart) onStart();
        if (throwStart) throw std::runtime_error("start failure");
        return failStart ? DataStageStatus::Failed : DataStageStatus::Preparing;
    }
    DataStageStatus SetDataStageReady(const VtkImageGridSnapshot&, std::uint64_t) override
    {
        if (throwReady) throw std::runtime_error("ready failure");
        return failReady ? DataStageStatus::Failed : DataStageStatus::Ready;
    }
    DataStageStatus GetDataStageStatus(std::uint64_t) const override { return DataStageStatus::Ready; }
    bool SetViewStage(const VtkImageGridSnapshot&, std::uint64_t) override
    {
        if (throwCommit) { committed=true; throw std::runtime_error("commit failure after switch"); }
        if (failCommit) return false;
        committed=true; return true;
    }
    bool ResetViewStage(std::uint64_t) override { committed=false; ++resets; return true; }
    bool ClearDataStage(std::uint64_t) override { ++clears; return true; }
    void SetDataStageComplete(std::uint64_t) noexcept override { ++completes; }
    RenderEffectFailure GetDataStageFailure(std::uint64_t) const override {return failReady?RenderEffectFailure::PrecisionNotMet:RenderEffectFailure::None;}
    bool failStart=false,failReady=false,failCommit=false,committed=false;
    int starts=0,resets=0,clears=0,completes=0;
    bool throwStart=false,throwReady=false,throwCommit=false;
    std::function<void()> onStart;
};

bool Check(bool condition,const char* name)
{
    if (!condition) std::cerr<<"Data transition: "<<name<<'\n';
    return condition;
}

VtkImageGridSnapshot BuildInput(const std::shared_ptr<BaseDataManager>& data,
    const std::array<int, 3>& dimensions = {2, 1, 1})
{
    auto image=vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(dimensions[0], dimensions[1], dimensions[2]);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
    for (vtkIdType index = 0; index < image->GetNumberOfPoints(); ++index)
        values[index] = index % 2 ? 9 : 3;
    VtkDataBridge bridge;
    const auto id=data->CreateDataEntityId();
    const DataRevisionRef ref{id,1};
    DataTransaction transaction;
    transaction.outputs.push_back({id,0,DataTypes::imageGrid3D,{},bridge.CreateImagePayload(image),{}});
    transaction.bindings.push_back({std::string(primaryVolumeBinding),0,true,{},ref});
    if(data->SetDataCommit(std::move(transaction)).status!=DataCommitStatus::Succeeded)return {};
    return data->GetPrimaryImage();
}

bool GetAcceptedLoadRetry()
{
    auto data = std::make_shared<RawVolumeDataManager>();
    auto old = BuildInput(data); if (!old) return false;
    auto image = vtkSmartPointer<vtkImageData>::New(); image->SetDimensions(3, 2, 1); image->AllocateScalars(VTK_FLOAT, 1);
    image->GetPointData()->GetScalars()->FillComponent(0, 7);
    ImageMetadata metadata; metadata.identity.datasetId = "accept-retry";
    metadata.source.kind = ImageSourceKind::Memory; metadata.source.uri = "memory://accept-retry";
    if (!data->SetImageSnapshot(image, metadata)) return false;
    const auto pending = data->GetLoadStage();
    if (!Check(data->SetLoadAccepted(pending) && data->GetData(data->GetDataGraph(), pending->outputRef)
        && data->GetPrimaryImage()->data->self == old->data->self, "headless acceptance keeps old primary")) return false;
    LoadCommitCoordinator coordinator(data); auto first = std::make_shared<StageProbe>(), second = std::make_shared<StageProbe>();
    second->failCommit = true;
    LoadCommitRequest request; request.loadKind = LoadEventKind::File; request.transactionRevision = 40;
    request.sourceRevision = pending->outputRef; request.pending = pending->image; request.stages = {first, second};
    if (coordinator.SetLoadCommit(request).status != LoadCommitStatus::Preparing) return false;
    const auto cancelled = coordinator.SetLoadCancelled(40, LoadCommitFailure::Cancelled);
    if (!Check(cancelled.status == LoadCommitStatus::Cancelled
        && data->GetLoadState().status == DataInternal::LoadStatus::Cancelled
        && data->GetData(data->GetDataGraph(), pending->outputRef)
        && data->GetPrimaryImage()->data->self == old->data->self,
        "activation cancellation keeps accepted data and the old primary")) return false;
    request.transactionRevision = 41;
    if (coordinator.SetLoadCommit(request).status != LoadCommitStatus::Preparing) return false;
    const auto failed = coordinator.SetLoadCommit(request);
    if (!Check(failed.status == LoadCommitStatus::Failed && !first->committed
        && data->GetData(data->GetDataGraph(), pending->outputRef)
        && data->GetPrimaryImage()->data->self == old->data->self
        && data->GetLoadState().status == DataInternal::LoadStatus::Failed, "display failure retains accepted data and coherent old group")) return false;
    second->failCommit = false; request.transactionRevision = 42;
    const auto beforeRetry = data->GetDataGraph().commitId;
    if (coordinator.SetLoadCommit(request).status != LoadCommitStatus::Preparing) return false;
    if (coordinator.SetLoadCommit(request).status != LoadCommitStatus::Succeeded) return false;
    const auto active = data->GetPrimaryImage();
    return Check(active && active->data->self == pending->outputRef
        && active->image->GetScalarPointer() == pending->image->image->GetScalarPointer()
        && data->GetDataGraph().commitId == beforeRetry + 1
        && data->GetLoadState().status == DataInternal::LoadStatus::Active, "retry only switches binding; no re-read, copy or republish");
}

bool GetLoadedSnapshotIdentity()
{
    auto data=std::make_shared<RawVolumeDataManager>();
    auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(2,1,1);image->AllocateScalars(VTK_FLOAT,1);
    auto* values=static_cast<float*>(image->GetScalarPointer());values[0]=1;values[1]=3;
    ImageMetadata metadata;
    metadata.identity.datasetId="loaded-identity";
    metadata.source.kind=ImageSourceKind::Memory;
    metadata.source.uri="memory://loaded-identity";
    if(!Check(data->SetImageSnapshot(image,metadata),"loaded image stage"))return false;
    const auto stage=data->GetLoadStage();VtkImageGridSnapshot published;
    if(!data->SetLoadCommit(stage,published)||!published)return false;
    const auto graph=data->GetDataGraph();const auto canonical=data->GetData(graph,published->data->self);
    const auto read=data->GetPrimaryImage(),byRef=data->GetImageGrid(graph,published->data->self);
    return Check(canonical&&read&&byRef&&read->data.get()==canonical.get()&&byRef->data.get()==canonical.get()
        &&read->image==published->image&&byRef->image==published->image,
        "loaded VTK cache leaked the pre-publication data identity or rebuilt the volume");
}

bool GetRealMeshTransitions()
{
    auto data=std::make_shared<RawVolumeDataManager>();auto image=BuildInput(data);if(!image)return false;
    auto plane=vtkSmartPointer<vtkPlaneSource>::New();plane->SetOrigin(-1,-1,-1);plane->SetPoint1(1,-1,0);plane->SetPoint2(-1,1,1);plane->Update();
    const auto entity=data->CreateDataEntityId();const DataRevisionRef meshRef{entity,1};
    DataTransaction create;create.outputs.push_back({entity,0,DataTypes::surfaceMesh,{},DataInternal::VtkPreparedDataView::BuildMeshPayload(plane->GetOutput()),{}});
    if(data->SetDataCommit(std::move(create)).status!=DataCommitStatus::Succeeded)return false;
    auto events=std::make_shared<SharedStateBroadcaster>();auto state=std::make_shared<SharedInteractionState>(events);
    std::vector<AppFactoryResult> views;std::vector<vtkSmartPointer<vtkRenderWindow>> windows;
    for(int i=0;i<2;++i) {
        AppServiceArgs args;args.dataManager=data;args.interactionState=state;args.eventSource=events;
        auto ports=CreateAppPorts(std::move(args));auto renderer=vtkSmartPointer<vtkRenderer>::New();
        auto window=vtkSmartPointer<vtkRenderWindow>::New();window->SetOffScreenRendering(1);window->SetSize(80,80);
        if(!ports.renderBind->SetRenderTarget(window,renderer))return false;
        AppViewUpdate update;update.mode=VizMode::SliceTop_down;
        if(!ports.app.view->SendViewUpdate(update)||!ports.interaction.update->SendUpdates())return false;
        views.push_back(std::move(ports));windows.push_back(std::move(window));
    }
    const auto graph=data->GetDataGraph();
    const auto mesh=VtkRenderInputView::FromMesh(graph,
        DataBinding{std::string(primaryVolumeBinding),meshRef,image->binding->revision+1},data->GetSurfaceMesh(graph,meshRef));
    if(!mesh||!mesh->mesh||mesh->image||mesh->imageView)return false;
    LoadCommitCoordinator coordinator(data);
    auto inconsistent=std::make_shared<VtkRenderInputView>(*mesh);inconsistent->data=image->data;
    if(!Check(!inconsistent->GetValid()&&views.front().dataStage->StartRenderInputStage(inconsistent,79)==DataStageStatus::Failed,
        "mesh stage accepted a different typed-view payload identity"))return false;
    // Existing image-only adapters must explicitly reject mesh candidates.
    LoadCommitRequest unsupported;unsupported.ownerId=5;unsupported.transactionRevision=80;unsupported.sourceRevision=meshRef;
    unsupported.renderInput=mesh;unsupported.stages={std::make_shared<StageProbe>()};unsupported.onPublish=[] {return true;};
    if(!Check(coordinator.SetLoadCommit(unsupported).status==LoadCommitStatus::Failed,"image-only stage accepted a mesh input"))return false;
    for(int failure=1;failure>=0;--failure) {
        LoadCommitRequest request;request.ownerId=5;request.transactionRevision=81+failure;request.sourceRevision=meshRef;
        request.renderInput=mesh;for(const auto& view:views)request.stages.push_back(view.dataStage);
        request.onPublish=[&] {
            for(const auto& view:views)if(view.featureView->GetRenderInputStamp()->dataRevision!=meshRef)return false;
            if(failure)return false;
            DataTransaction tx;tx.bindings.push_back({std::string(primaryVolumeBinding),image->binding->revision,true,image->data->self,meshRef});
            return data->SetDataCommit(std::move(tx)).status==DataCommitStatus::Succeeded;
        };
        if(coordinator.SetLoadCommit(request).status!=LoadCommitStatus::Preparing)return false;
        auto result=coordinator.SetLoadCommit(request);
        if(!Check(result.status==(failure?LoadCommitStatus::Failed:LoadCommitStatus::Succeeded),"real mesh candidate completion"))return false;
        for(const auto& view:views)if(!Check(view.featureView->GetRenderInputStamp()->dataRevision==(failure?image->data->self:meshRef),
            "real mesh view switch/rollback input identity"))return false;
    }
    for(const auto& window:windows)window->Render();
    for(auto& view:views) {
        AppViewUpdate mode;mode.mode=VizMode::Volume;
        if(!view.app.view->SendViewUpdate(mode)||!view.interaction.update->SendUpdates()
            ||view.featureView->GetRenderInputStamp()->dataRevision!=meshRef)return false;
    }
    auto restored=std::make_shared<VtkImageGridView>(*image);restored->binding->revision=mesh->binding->revision+1;
    LoadCommitRequest restore;restore.ownerId=5;restore.transactionRevision=84;restore.sourceRevision=image->data->self;
    restore.renderInput=VtkRenderInputView::FromImage(restored);for(const auto& view:views)restore.stages.push_back(view.dataStage);
    restore.onPublish=[&] {DataTransaction tx;tx.bindings.push_back({std::string(primaryVolumeBinding),mesh->binding->revision,true,meshRef,image->data->self});
        return data->SetDataCommit(std::move(tx)).status==DataCommitStatus::Succeeded;};
    if(coordinator.SetLoadCommit(restore).status!=LoadCommitStatus::Preparing)return false;
    auto result=coordinator.SetLoadCommit(restore);
    const auto restoreDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(result.status==LoadCommitStatus::Preparing&&std::chrono::steady_clock::now()<restoreDeadline) {
        for(auto& view:views)view.interaction.update->SendUpdates();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        result=coordinator.SetLoadCommit(restore);
    }
    const bool passed=result.status==LoadCommitStatus::Succeeded&&data->GetPrimaryImage()!=nullptr;
    for(auto& view:views)view.taskControl->StopTasks(std::chrono::steady_clock::now()+std::chrono::seconds(3));
    for(const auto& window:windows)window->Finalize();
    return Check(passed,"mesh-to-image restoration did not complete the real view transaction");
}

// Generic Host test double: the product layer never includes a Crop type.
class PickEffect final : public RenderEffect,
    public RenderInternal::EffectInternal, public RenderInternal::PickVisibility {
public:
    class Binding final : public RenderEffectBinding,
        public RenderInternal::EffectStateProvider {
    public:
        RenderInputStamp input;RenderBindingUse use;
        explicit Binding(RenderInputStamp stamp,RenderBindingUse role):input(stamp),use(role){}
        RenderInputStamp GetInputStamp() const override {return input;}
        RenderBindingUse GetBindingUse() const override {return use;}
        RenderInternal::EffectState state;
        RenderInternal::EffectState GetEffectStateInternal() const override { return state; }
        bool SetBindingUse(RenderBindingUse role) override {use=role;return true;}
        bool SetEffectCommit(std::uint64_t) override {return true;}
        bool ClearEffectStage(std::uint64_t) override {return true;}
        bool ResetEffect() override {return true;}
        bool SetLocalToInput(const std::array<double,16>&) override {return true;}
        bool SetRenderInput(RenderInputStamp stamp) override {input=stamp;return true;}
        bool OnRenderStart(vtkRenderer*) override {return true;}
        bool OnRenderStop() override {return true;}
    };
    bool visible=false;
    bool volumeOnly = false;
    RenderEffectFailure candidateFailure = RenderEffectFailure::None;
    int nonVolumeCandidates = 0;
    bool GetPointVisible(RenderInputStamp,const std::array<double,3>&) const override {return visible;}
    std::shared_ptr<RenderEffectBinding> BuildEffectBinding(const RenderEffectTarget& target,RenderBindingUse use) override {
        if (use == RenderBindingUse::Candidate && target.targetKind != RenderTargetKind::Volume)
            ++nonVolumeCandidates;
        if (volumeOnly && target.targetKind != RenderTargetKind::Volume) return {};
        auto binding = std::make_shared<Binding>(target.inputStamp, use);
        if (use == RenderBindingUse::Candidate && candidateFailure != RenderEffectFailure::None) {
            binding->state.status = RenderInternal::EffectStatus::Failed;
            binding->state.failureReason = candidateFailure;
        }
        return binding;
    }
    std::shared_ptr<RenderEffectBinding> BuildEffectBindingInternal(
        const RenderEffectTarget& target, RenderBindingUse use,
        std::shared_ptr<RenderInternal::FrameCompletionPort>) override {
        return BuildEffectBinding(target, use);
    }
};

// Wave 1C：监听 IsoSurface mapper 的 UpdateShaderEvent，模拟 Crop 等 Feature
// effect 的 Staged→Ready 推进。共享 state 让测试可在运行时改写状态与修订号，
// 并统计真实收到的着色器事件。
class ShaderProbeEffect final : public RenderEffect,
    public RenderInternal::EffectInternal {
public:
    struct Control final {
        RenderInternal::EffectState state;
        int shaderEvents = 0;
        bool advanceOnShaderEvent = true;
        vtkWeakPointer<vtkObject> mapper;
    };
    class Binding final : public RenderEffectBinding,
        public RenderInternal::EffectStateProvider {
    public:
        Binding(std::shared_ptr<Control> control, const RenderEffectTarget& target,
            RenderBindingUse use)
            : m_control(std::move(control)), m_stamp(target.inputStamp), m_use(use),
              m_mapper(target.mapper), m_shader(target.shaderProperty)
        {
            m_control->mapper = target.mapper;
            // 与真实 Crop/ROI effect 一致：着色器替换标脏程序，可见帧重建时
            // 才会产生 UpdateShaderEvent；否则复用缓存程序的帧不会触发回调。
            if (m_shader) {
                m_shader->AddFragmentShaderReplacement("//VTK::PositionVC::Dec", true,
                    "//VTK::PositionVC::Dec\n", false);
            }
            m_callback->SetClientData(this);
            m_callback->SetCallback([](vtkObject*, unsigned long, void* client, void*) {
                auto* self = static_cast<Binding*>(client);
                ++self->m_control->shaderEvents;
                auto& state = self->m_control->state;
                if (self->m_control->advanceOnShaderEvent
                    && state.status == RenderInternal::EffectStatus::Staged) {
                    state.status = RenderInternal::EffectStatus::Ready;
                }
            });
            if (m_mapper) {
                m_observer = m_mapper->AddObserver(
                    vtkCommand::UpdateShaderEvent, m_callback);
            }
        }
        ~Binding() override
        {
            if (m_mapper && m_observer) m_mapper->RemoveObserver(m_observer);
            if (m_shader) m_shader->ClearFragmentShaderReplacement("//VTK::PositionVC::Dec", true);
        }
        RenderInputStamp GetInputStamp() const override { return m_stamp; }
        RenderBindingUse GetBindingUse() const override { return m_use; }
        RenderInternal::EffectState GetEffectStateInternal() const override
        {
            return m_control->state;
        }
        bool SetBindingUse(RenderBindingUse use) override
        {
            m_use = use;
            return true;
        }
        bool SetEffectCommit(std::uint64_t) override { return true; }
        bool ClearEffectStage(std::uint64_t) override { return true; }
        bool ResetEffect() override
        {
            m_control->state = {};
            return true;
        }
        bool SetLocalToInput(const std::array<double, 16>&) override { return true; }
        bool SetRenderInput(RenderInputStamp stamp) override
        {
            m_stamp = stamp;
            return true;
        }
        bool OnRenderStart(vtkRenderer*) override { return true; }
        bool OnRenderStop() override { return true; }

    private:
        std::shared_ptr<Control> m_control;
        RenderInputStamp m_stamp;
        RenderBindingUse m_use;
        vtkWeakPointer<vtkObject> m_mapper;
        vtkWeakPointer<vtkShaderProperty> m_shader;
        vtkSmartPointer<vtkCallbackCommand> m_callback =
            vtkSmartPointer<vtkCallbackCommand>::New();
        unsigned long m_observer = 0;
    };
    explicit ShaderProbeEffect(std::shared_ptr<Control> control)
        : m_control(std::move(control)) {}
    std::shared_ptr<RenderEffectBinding> BuildEffectBinding(
        const RenderEffectTarget& target, RenderBindingUse use) override
    {
        return std::make_shared<Binding>(m_control, target, use);
    }
    std::shared_ptr<RenderEffectBinding> BuildEffectBindingInternal(
        const RenderEffectTarget& target, RenderBindingUse use,
        std::shared_ptr<RenderInternal::FrameCompletionPort>) override
    {
        return BuildEffectBinding(target, use);
    }

private:
    std::shared_ptr<Control> m_control;
};

bool GetEffectTransitions()
{
    auto data=std::make_shared<RawVolumeDataManager>();auto image=BuildInput(data);if(!image)return false;
    auto events=std::make_shared<SharedStateBroadcaster>();auto state=std::make_shared<SharedInteractionState>(events);
    std::vector<AppFactoryResult> views;std::vector<vtkSmartPointer<vtkRenderWindow>> windows;
    auto oldEffect=std::make_shared<PickEffect>(),newEffect=std::make_shared<PickEffect>();newEffect->visible=true;
    for(int i=0;i<2;++i) {
        AppServiceArgs args;args.dataManager=data;args.interactionState=state;args.eventSource=events;
        auto ports=CreateAppPorts(std::move(args));auto renderer=vtkSmartPointer<vtkRenderer>::New();
        auto window=vtkSmartPointer<vtkRenderWindow>::New();window->SetOffScreenRendering(1);window->SetSize(40,40);
        if(!ports.renderBind->SetRenderTarget(window,renderer))return false;
        AppViewUpdate update;update.mode=VizMode::SliceTop_down;
        if(!ports.app.view->SendViewUpdate(update)||!ports.interaction.update->SendUpdates()
            ||!ports.featureView->AttachRenderEffect(oldEffect))return false;
        views.push_back(std::move(ports));windows.push_back(std::move(window));
    }
    LoadCommitCoordinator coordinator(data);
    LoadCommitRequest request;request.ownerId=7;request.transactionRevision=140;request.sourceRevision=image->data->self;
    request.renderInput=VtkRenderInputView::FromImage(image);for(const auto& view:views)request.stages.push_back(view.dataStage);
    request.effects={RenderEffectChange{oldEffect,newEffect},RenderEffectChange{oldEffect,newEffect}};
    int publications=0;
    request.onPublish=[&] {++publications;for(const auto& view:views)if(!view.interaction.model->GetPointVisible({0,0,0}))return false;return false;};
    // A mismatched second view must roll back the first prepared candidate.
    auto bad=request;bad.effects[1]->expected=newEffect;
    if(!Check(coordinator.SetLoadCommit(bad).status==LoadCommitStatus::Failed&&!coordinator.GetIsPending(),
        "effect compare-and-swap accepted a stale owner"))return false;
    std::vector<AppViewState> oldQualities;
    for (const auto& view : views) {
        oldQualities.push_back(view.app.view->GetViewState());
        AppViewUpdate quality;
        quality.volumeQuality = oldQualities.back().volumeQuality == VolumeQuality::High
            ? VolumeQuality::Low : VolumeQuality::High;
        if (!view.app.view->SendViewUpdate(quality)) return false;
    }
    if(coordinator.SetLoadCommit(request).status!=LoadCommitStatus::Preparing)return false;
    for(const auto& view:views)if(!Check(!view.interaction.model->GetPointVisible({0,0,0})
        &&!view.featureView->DetachRenderEffect(oldEffect.get()),"prepared effect changed current picks or allowed detach"))return false;
    auto result=coordinator.SetLoadCommit(request);
    if(!Check(result.status==LoadCommitStatus::Failed&&publications==1,"effect candidate did not reach publication failure"))return false;
    for(const auto& view:views)if(!Check(!view.interaction.model->GetPointVisible({0,0,0}),"rollback did not restore the old picking effect"))return false;
    for (std::size_t i = 0; i < views.size(); ++i) {
        const auto state = views[i].app.view->GetViewState();
        if (!Check(state.volumeQuality == oldQualities[i].volumeQuality &&
            state.isoQuality == oldQualities[i].isoQuality, "publication failure restores applied view qualities"))
            return false;
    }
    ++request.transactionRevision;request.onPublish=[&]{++publications;return true;};
    if(coordinator.SetLoadCommit(request).status!=LoadCommitStatus::Preparing)return false;
    // View configuration changes must restart with the same frozen replacement.
    AppViewUpdate changed;changed.background=BackgroundColor{0.1,0.2,0.3};
    if(!views.front().app.view->SendViewUpdate(changed))return false;
    result=coordinator.SetLoadCommit(request);
    const auto refreshDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(result.status==LoadCommitStatus::Preparing&&std::chrono::steady_clock::now()<refreshDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        result=coordinator.SetLoadCommit(request);
    }
    if(!Check(result.status==LoadCommitStatus::Succeeded,"effect candidate did not survive view-intent refresh"))return false;
    for(const auto& view:views)if(!Check(view.interaction.model->GetPointVisible({0,0,0})
        &&!view.featureView->DetachRenderEffect(oldEffect.get()),"successful replacement retained the old effect identity"))return false;
    ++request.transactionRevision;
    request.effects={RenderEffectChange{newEffect,nullptr},RenderEffectChange{newEffect,nullptr}};
    if(coordinator.SetLoadCommit(request).status!=LoadCommitStatus::Preparing||coordinator.SetLoadCommit(request).status!=LoadCommitStatus::Succeeded)return false;
    for(const auto& view:views)if(!Check(view.featureView->AttachRenderEffect(oldEffect)
        &&!view.interaction.model->GetPointVisible({0,0,0}),"null replacement silently reattached the previous effect"))return false;
    for(auto& view:views)view.taskControl->StopTasks(std::chrono::steady_clock::now()+std::chrono::seconds(3));
    for(const auto& window:windows)window->Finalize();return true;
}

bool GetIsoEffectTransition(VizMode mode)
{
    auto data = std::make_shared<RawVolumeDataManager>();
    const auto image = BuildInput(data, {4, 4, 4});
    if (!image) return false;
    auto events = std::make_shared<SharedStateBroadcaster>();
    auto interaction = std::make_shared<SharedInteractionState>(events);
    AppServiceArgs args;
    args.dataManager = data;
    args.interactionState = interaction;
    args.eventSource = events;
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);
    window->SetSize(40, 40);
    auto ports = CreateAppPorts(std::move(args));
    if (!ports.renderBind->SetRenderTarget(window, vtkSmartPointer<vtkRenderer>::New()))
        return false;
    auto roiEffect = std::make_shared<PickEffect>();
    roiEffect->volumeOnly = true;
    if (!Check(ports.featureView->AttachRenderEffect(roiEffect), "attach the volume-only effect")) return false;
    AppViewUpdate update;
    update.mode = mode;
    if (!Check(ports.app.view->SendViewUpdate(update), "select the ISO candidate mode")) return false;

    // Match RoiVolumeEffect's target gate. A second effect supplies an explicit
    // texture failure so the candidate cannot be committed in the same modes.
    auto textureFailure = std::make_shared<PickEffect>();
    textureFailure->candidateFailure = RenderEffectFailure::TextureFailed;
    LoadCommitCoordinator coordinator(data);
    LoadCommitRequest request;
    request.ownerId = 7;
    request.sourceRevision = image->data->self;
    request.renderInput = VtkRenderInputView::FromImage(image);
    request.stages = {ports.dataStage};
    int publications = 0;
    request.onPublish = [&] { ++publications; return true; };
    const auto settle = [&] {
        auto result = coordinator.SetLoadCommit(request);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (result.status == LoadCommitStatus::Preparing && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            result = coordinator.SetLoadCommit(request);
        }
        return result.status;
    };

    request.transactionRevision = 150;
    request.effects = {RenderEffectChange{roiEffect, textureFailure}};
    const bool rejected = settle() == LoadCommitStatus::Failed
        && textureFailure->nonVolumeCandidates == 1 && publications == 0 && !coordinator.GetIsPending();
    ++request.transactionRevision;
    request.effects.clear();
    const bool committed = settle() == LoadCommitStatus::Succeeded
        && roiEffect->nonVolumeCandidates == 1 && publications == 1 && !coordinator.GetIsPending();
    ports.taskControl->StopTasks(std::chrono::steady_clock::now() + std::chrono::seconds(3));
    window->Finalize();

    const auto modeName = mode == VizMode::IsoSurface ? "IsoSurface" : "CompositeIsoSurface";
    if (!rejected || !committed) std::cerr << "R2C-P1-01 " << modeName << '\n';
    Check(rejected, "texture failure rejects and clears the candidate");
    Check(committed, "volume-only effect permits an unbound ISO candidate to publish");
    if (rejected && committed) std::cout << "[PASS] R2C-P1-01 " << modeName
        << " published without a volume binding and rejected TextureFailed\n";
    return rejected && committed;
}

// Wave 1C：等值面零透明度下复用 AppRuntime 的后缓冲着色器探针。opacity==0 会
// 隐藏 iso actor，VTK 跳过 mapper；普通运行阶段（策略更新后，非数据事务）必须
// 补一次后缓冲 Render，让 Staged 着色器收到 UpdateShaderEvent 并恢复隐藏状态。
bool GetIsoZeroOpacityProbeTransition(VizMode mode)
{
    auto data = std::make_shared<RawVolumeDataManager>();
    const auto image = BuildInput(data, {4, 4, 4});
    if (!image) return false;
    auto events = std::make_shared<SharedStateBroadcaster>();
    auto interaction = std::make_shared<SharedInteractionState>(events);
    AppServiceArgs args;
    args.dataManager = data;
    args.interactionState = interaction;
    args.eventSource = events;
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);
    window->SetSize(40, 40);
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto ports = CreateAppPorts(std::move(args));
    // SetRenderTarget 只绑定 AppRuntime 的 renderer/window；裸测试窗口需要显式挂载，
    // 否则 window->Render() 不会绘制任何 renderer，探针也拿不到着色器事件。
    window->AddRenderer(renderer);
    if (!Check(ports.renderBind->SetRenderTarget(window, renderer),
        "bind the zero-opacity probe target")) return false;
    // 保证可见探针帧确实把 iso 产品放进相机视锥。
    auto* camera = renderer->GetActiveCamera();
    camera->SetPosition(8, 8, 20);
    camera->SetFocalPoint(1.5, 1.5, 1.5);
    camera->SetViewUp(0, 0, 1);
    camera->SetClippingRange(0.1, 200);
    auto control = std::make_shared<ShaderProbeEffect::Control>();
    auto effect = std::make_shared<ShaderProbeEffect>(control);
    if (!Check(ports.featureView->AttachRenderEffect(effect),
        "attach the staged shader effect")) return false;
    MaterialParams zeroOpacity;
    zeroOpacity.opacity = 0.0;
    AppViewUpdate update;
    update.mode = mode;
    update.material = zeroOpacity;
    if (!Check(ports.app.view->SendViewUpdate(update),
        "select ISO mode at zero opacity")) return false;

    LoadCommitCoordinator coordinator(data);
    LoadCommitRequest request;
    request.ownerId = 7;
    request.sourceRevision = image->data->self;
    request.renderInput = VtkRenderInputView::FromImage(image);
    request.stages = {ports.dataStage};
    int publications = 0;
    request.onPublish = [&] {
        ++publications;
        return true;
    };
    request.transactionRevision = 160;
    const auto settle = [&] {
        auto result = coordinator.SetLoadCommit(request);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (result.status == LoadCommitStatus::Preparing
            && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            result = coordinator.SetLoadCommit(request);
        }
        return result.status;
    };
    if (!Check(settle() == LoadCommitStatus::Succeeded && publications == 1,
        "zero-opacity ISO candidate commit")) return false;

    struct RenderProbeState final {
        int starts = 0;
    } renderProbe;
    auto renderCounter = vtkSmartPointer<vtkCallbackCommand>::New();
    renderCounter->SetClientData(&renderProbe);
    renderCounter->SetCallback([](vtkObject*, unsigned long event, void* client, void*) {
        if (event == vtkCommand::StartEvent) ++static_cast<RenderProbeState*>(client)->starts;
    });
    const auto startTag = window->AddObserver(vtkCommand::StartEvent, renderCounter);
    const auto isActorHidden = [&] {
        bool found = false;
        bool isVisible = false;
        auto* props = renderer->GetViewProps();
        props->InitTraversal();
        while (auto* prop = props->GetNextProp()) {
            auto* actor = vtkActor::SafeDownCast(prop);
            if (!actor || !actor->GetMapper()) continue;
            if (static_cast<vtkObject*>(actor->GetMapper())
                != control->mapper.GetPointer()) continue;
            found = true;
            isVisible = actor->GetVisibility() != 0;
        }
        return found && !isVisible;
    };
    const auto getOpacity = [&] {
        return ports.app.view->GetViewState().material.opacity;
    };

    // 1) 零透明度已隐藏 actor；第一趟探针把 Staged 推进到 Ready 并恢复隐藏。
    if (!Check(isActorHidden() && getOpacity() == 0.0,
        "zero opacity hides the ISO actor before the probe")) return false;
    control->state.status = RenderInternal::EffectStatus::Staged;
    control->state.stagedRevision = 41;
    control->advanceOnShaderEvent = true;
    const bool ready = ports.interaction.update->SendUpdates();
    const bool readyTransition = ready
        && control->state.status == RenderInternal::EffectStatus::Ready
        && control->shaderEvents >= 1
        && renderProbe.starts == 1
        && getOpacity() == 0.0
        && isActorHidden();
    // 2) 故意拒绝推进：同一修订最多两趟真实渲染，之后停止；新修订可重新探测。
    control->state.status = RenderInternal::EffectStatus::Staged;
    control->state.stagedRevision = 51;
    control->advanceOnShaderEvent = false;
    renderProbe.starts = 0;
    ports.interaction.update->SendUpdates();
    ports.interaction.update->SendUpdates();
    const int boundedStarts = renderProbe.starts;
    ports.interaction.update->SendUpdates();
    const bool bounded = boundedStarts == 2 && renderProbe.starts == 2;
    control->state.stagedRevision = 52;
    ports.interaction.update->SendUpdates();
    const bool resumed = renderProbe.starts == 3;
    const bool restored = getOpacity() == 0.0 && isActorHidden();
    window->RemoveObserver(startTag);
    ports.taskControl->StopTasks(std::chrono::steady_clock::now() + std::chrono::seconds(3));
    window->Finalize();

    const auto modeName = mode == VizMode::IsoSurface ? "IsoSurface" : "CompositeIsoSurface";
    if (!readyTransition || !bounded || !resumed || !restored)
        std::cerr << "R3-W1C-ISO-PROBE " << modeName << '\n';
    Check(readyTransition, "zero-opacity probe advances the staged shader to Ready");
    Check(bounded, "rejected shader probe is bounded to two real renders");
    Check(resumed, "new staged revision restarts the bounded shader probe");
    Check(restored, "shader probe restores zero opacity and the hidden ISO actor");
    if (readyTransition && bounded && resumed && restored) {
        std::cout << "[PASS] R3-W1C-ISO-PROBE " << modeName
            << " shader_events=" << control->shaderEvents
            << " renders=" << renderProbe.starts << " bounded=2 restored=1\n";
    }
    return readyTransition && bounded && resumed && restored;
}

bool GetMaskedPickCoordinates()
{
    auto image=vtkSmartPointer<vtkImageData>::New();image->SetExtent(4,5,-2,-2,1,1);
    image->SetSpacing(2,3,4);image->SetOrigin(10,20,30);
    const double direction[9]={0,-1,0,1,0,0,0,0,1};image->SetDirectionMatrix(direction);
    image->AllocateScalars(VTK_UNSIGNED_CHAR,1);image->GetPointData()->GetScalars()->FillComponent(0,1);
    auto mask=vtkSmartPointer<vtkImageData>::New();mask->CopyStructure(image);mask->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    auto* bytes=static_cast<unsigned char*>(mask->GetScalarPointer());bytes[0]=0;bytes[1]=255;
    auto data=std::make_shared<RawVolumeDataManager>();const auto entity=data->CreateDataEntityId();const DataRevisionRef ref{entity,1};
    DataTransaction tx;tx.outputs.push_back({entity,0,DataTypes::imageGrid3D,{},VtkDataBridge{}.CreateImagePayload(image,mask),{}});
    tx.bindings.push_back({std::string(primaryVolumeBinding),0,true,{},ref});
    if(data->SetDataCommit(std::move(tx)).status!=DataCommitStatus::Succeeded)return false;
    auto events=std::make_shared<SharedStateBroadcaster>();auto state=std::make_shared<SharedInteractionState>(events);
    state->SetImageDataReady({ref,1,{1,1},{2,3,4},{16,30,34}});
    AppServiceArgs args;args.dataManager=data;args.interactionState=state;args.eventSource=events;
    auto ports=CreateAppPorts(std::move(args));auto renderer=vtkSmartPointer<vtkRenderer>::New();auto window=vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);window->SetSize(64,64);
    AppViewUpdate view;view.mode=VizMode::SliceTop_down;
    if(!ports.renderBind->SetRenderTarget(window,renderer)||!ports.app.view->SendViewUpdate(view)||!ports.interaction.update->SendUpdates())return false;
    const auto& model=ports.interaction.model;
    if(!Check(!model->GetPointVisible({16,28,34})&&model->GetPointVisible({16,30,34})&&!model->GetPointVisible({16,100,34}),
        "picking did not honor canonical mask, direction, spacing and nonzero extent"))return false;
    const std::array<double,16> transform{-2,0.5,0,100,0,3,0,-40,0,0,1.5,7,0,0,0,1};
    if(!model->SetModelMatrix(transform))return false;
    if(!Check(model->GetPointVisible({16,30,34}),"pending transform changed picking before visual state applied"))return false;
    if(!ports.interaction.update->SendUpdates())return false;
    const bool passed=!model->GetPointVisible({82,44,58})&&model->GetPointVisible({83,50,58});
    ports.taskControl->StopTasks(std::chrono::steady_clock::now()+std::chrono::seconds(3));window->Finalize();
    return Check(passed,"reflected/sheared display picking did not invert the applied model transform");
}

bool GetTransitionCase(int failure)
{
    auto data=std::make_shared<RawVolumeDataManager>();
    auto input=BuildInput(data);if(!input)return false;
    LoadCommitCoordinator coordinator(data);
    auto first=std::make_shared<StageProbe>(),second=std::make_shared<StageProbe>();
    second->failStart=failure==1;second->failReady=failure==2;second->failCommit=failure==3;
    second->throwStart=failure==7;second->throwReady=failure==8;second->throwCommit=failure==9;
    int publications=0,notifications=0;bool featureCommitted=false,observedComplete=true;
    data->AttachDataChange([&](const DataChangeSet&) {
        ++notifications;
        observedComplete=observedComplete&&featureCommitted&&first->completes==1&&second->completes==1;
    });
    LoadCommitRequest request;
    request.ownerId=8;request.transactionRevision=1;request.sourceRevision=input->data->self;
    request.pending=input;request.stages={first,second};
    request.onPublish=[&] {
        ++publications;
        if (failure==10) throw std::runtime_error("publish failure");
        if (!Check(coordinator.SetLoadCommit(request).status == LoadCommitStatus::Failed
            && coordinator.SetLoadCancelled(1,LoadCommitFailure::Cancelled,8).status == LoadCommitStatus::Failed,
            "publication allowed recursive advancement/cancellation")) return false;
        if (!first->committed||!second->committed||failure==4) return false;
        DataTransaction transaction;
        transaction.bindings.push_back({"transition.test",0,true,{},input->data->self});
        if(data->SetDataCommit(std::move(transaction)).status!=DataCommitStatus::Succeeded)return false;
        featureCommitted=true;
        return true;
    };
    bool reentryRejected=true;
    first->onStart=[&] {
        reentryRejected=coordinator.SetLoadCommit(request).status==LoadCommitStatus::Failed
            &&coordinator.SetLoadCancelled(1,LoadCommitFailure::Cancelled,8).status==LoadCommitStatus::Failed;
    };
    auto result=coordinator.SetLoadCommit(request);
    if(!Check(reentryRejected,"stage allowed reentrant progress"))return false;
    if(failure==7)return Check(result.status==LoadCommitStatus::Failed&&!coordinator.GetIsPending()
        &&first->clears==1&&second->clears==1,"throwing start leaked candidates");
    if(failure==1)return Check(result.status==LoadCommitStatus::Failed&&publications==0&&first->clears==1,"start failure leaked earlier View stage");
    if(!Check(result.status==LoadCommitStatus::Preparing&&publications==0,"Start published before readiness"))return false;
    if(failure==5) {
        result=coordinator.SetLoadCancelled(1,LoadCommitFailure::Cancelled,8);
        return Check(result.status==LoadCommitStatus::Cancelled&&!coordinator.GetIsPending()
            &&first->clears==1&&second->clears==1&&publications==0,"cancel stage cleanup");
    }
    if(failure==6) {
        auto foreign=request;foreign.ownerId=9;
        const auto rejected=coordinator.SetLoadCommit(foreign);
        if(!Check(rejected.status==LoadCommitStatus::Failed&&coordinator.GetIsPending(),"another Feature stole active transition"))return false;
    }
    {
        auto batch=data->StartDataChanges();
        result=coordinator.SetLoadCommit(request);
        if(!Check(notifications==0,"graph observers escaped the participant/View commit boundary"))return false;
    }
    if(failure>=8)return Check(result.status==LoadCommitStatus::Failed&&!coordinator.GetIsPending()
        &&!first->committed&&!second->committed&&first->clears==1&&second->clears==1&&notifications==0,
        "throwing stage/publication did not rollback completely");
    if(failure==2)return Check(result.status==LoadCommitStatus::Failed&&result.effectFailure==RenderEffectFailure::PrecisionNotMet&&publications==0
        &&first->clears==1&&second->clears==1,"ready failure changed graph");
    if(failure==3)return Check(result.status==LoadCommitStatus::Failed&&publications==0
        &&first->resets==1&&!first->committed,"partial View commit did not rollback");
    if(failure==4)return Check(result.status==LoadCommitStatus::Failed&&publications==1
        &&first->resets==1&&second->resets==1&&notifications==0&&!featureCommitted,"publish failure did not rollback Views");
    return Check(result.status==LoadCommitStatus::Succeeded&&publications==1&&notifications==1
        &&observedComplete&&!coordinator.GetIsPending(),"commit/notification order");
}
}

bool GetDataTransitionTests()
{
    bool passed=GetLoadedSnapshotIdentity();
    passed=GetAcceptedLoadRetry()&&passed;
    passed=GetRealMeshTransitions()&&passed;
    passed=GetMaskedPickCoordinates()&&passed;
    passed=GetEffectTransitions()&&passed;
    passed = GetIsoEffectTransition(VizMode::IsoSurface) && passed;
    passed = GetIsoEffectTransition(VizMode::CompositeIsoSurface) && passed;
    passed = GetIsoZeroOpacityProbeTransition(VizMode::IsoSurface) && passed;
    passed = GetIsoZeroOpacityProbeTransition(VizMode::CompositeIsoSurface) && passed;
    for(int failure=0;failure<=10;++failure)passed=GetTransitionCase(failure)&&passed;
    return passed;
}
