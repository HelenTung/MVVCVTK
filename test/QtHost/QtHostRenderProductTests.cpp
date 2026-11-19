// 测试用途：验证渲染产品构建、缓存、策略切换、任务停止和资源核算。
#include "../TestDataPort.h"
#include "QtHostMethodCases.h"
#include "RenderProductTestSupport.h"

#include "Render/Internal/RenderResourceCoordinator.h"
#include "Render/Internal/IsoSurfaceProductBuilder.h"
#include "Render/Internal/VolumeLodProductBuilder.h"
#include "Render/Strategies/IsoSurfaceStrategy.h"
#include "Render/Strategies/VolumeStrategy.h"
#include "Render/Strategies/ColoredPlanesStrategy.h"
#include "Render/Strategies/CompositeStrategy.h"
#include "Render/Strategies/SliceStrategy.h"
#include "App/Services/AppServiceFactory.h"
#include "App/Services/Internal/AppTaskExecutor.h"
#include "App/AppState.h"
#include "App/AppStateEvents.h"
#include "Data/DataManager.h"
#include "Interaction/ViewContextFactory.h"
#include "Render/Internal/RenderWorkBudget.h"
#include "Render/Contracts/SharedUploadContext.h"
#include "Host/HostCoreServices.h"
#include "Host/HostViewRuntimeRegistry.h"
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkRendererCollection.h>
#include <vtkOutputWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkCommand.h>
#include <vtkCallbackCommand.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <stdexcept>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <limits>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <vtkActor.h>
#include <vtkProperty.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkImageData.h>
#include <vtkFloatArray.h>
#include <vtkDataObject.h>
#include <vtkIdTypeArray.h>
#include <vtkPoints.h>
#include <vtkSOADataArrayTemplate.h>
#include <vtkHardwareSelector.h>
#include <vtkOpenGLHardwareSelector.h>
#include <vtkSelection.h>
#include <vtkSelectionNode.h>
#include <vtkInformation.h>
#include <vtkPointData.h>
#include <vtkPolyDataMapper.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkOpenGLIndexBufferObject.h>
#include <vtkPlaneSource.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkGPUVolumeRayCastMapper.h>
#include <vtkTrivialProducer.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>
#include <vtkColorTransferFunction.h>
#include <vtkPiecewiseFunction.h>
#include <vtkWindowToImageFilter.h>
#include <vtkTextActor.h>
#include <vtkTextProperty.h>

namespace {

class TransitionData final : public RawVolumeDataManager {
public:
    using BaseDataManager::SetOwnedImage;
};

class TransitionProbe final : public BaseVisualStrategy {
public:
    bool isDelayed = false;
    int attachCount = 0;
    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}
    bool SetProductCommit() override { return true; }
    RenderTransitionState GetTransitionState() const override
    {
        RenderTransitionState state;
        state.status = isDelayed ? RenderProductStatus::Preparing : RenderProductStatus::Idle;
        return state;
    }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override
    {
        ++attachCount;
        BaseVisualStrategy::AttachRenderer(std::move(renderer));
    }
};

class RenderWindowProbe final : public vtkGenericOpenGLRenderWindow {
public:
    static RenderWindowProbe* New() { return new RenderWindowProbe; }
    vtkTypeMacro(RenderWindowProbe, vtkGenericOpenGLRenderWindow);
    bool isSkipped = false;
    bool hasError = false;
    bool isThrowing = false;
    int renderCount = 0;
    void Render() override
    {
        ++renderCount;
        if (isThrowing) throw std::runtime_error("injected Render failure");
        if (hasError) InvokeEvent(vtkCommand::ErrorEvent);
        if (!isSkipped) InvokeEvent(vtkCommand::EndEvent);
    }
};

class GpuHeadroomProbe final : public VolumeStrategy {
public:
    using VolumeStrategy::VolumeStrategy;
    std::optional<std::uint64_t> freeBytes;
private:
    std::optional<std::uint64_t> GetGpuFreeBytes() const override{return freeBytes;}
};

class RangeReadProbe final : public vtkFloatArray {
public:
    static RangeReadProbe* New() {return new RangeReadProbe;}
    vtkTypeMacro(RangeReadProbe, vtkFloatArray);
    inline static bool shouldThrow = false;
    void* GetVoidPointer(vtkIdType index) override
    {
        if (shouldThrow) {
            shouldThrow = false;
            throw std::runtime_error("injected optional range preparation failure");
        }
        return this->Superclass::GetVoidPointer(index);
    }
};

class SoaRangeReadProbe final : public vtkSOADataArrayTemplate<float> {
public:
    static SoaRangeReadProbe* New() {return new SoaRangeReadProbe;}
    vtkTypeMacro(SoaRangeReadProbe, vtkSOADataArrayTemplate<float>);
    inline static int voidPointerCalls = 0;
    void* GetVoidPointer(vtkIdType index) override
    {
        ++voidPointerCalls;
        return this->Superclass::GetVoidPointer(index);
    }
};

namespace {
std::string GetRenderSubsetEnvironment()
{
    char* buffer = nullptr;
    std::size_t count = 0;
    if (_dupenv_s(&buffer, &count, "MVVCVTK_TEST_RENDER_SUBSET") != 0)
        return {};
    std::unique_ptr<char, decltype(&std::free)> value(buffer, &std::free);
    return value ? std::string(value.get()) : std::string{};
}

bool IsRenderDiagnosticEnabled()
{
    return !GetRenderSubsetEnvironment().empty();
}
}

int GetGpuHeadroomFailCount()
{
    int failures=0;
    constexpr std::uint64_t MiB=1024ULL*1024;
    const bool isDiag=IsRenderDiagnosticEnabled();
    int iteration=0;
    for(const auto free: {std::optional<std::uint64_t>(128*MiB),std::optional<std::uint64_t>{},std::optional<std::uint64_t>(0)}) {
        ++iteration;
        const auto mark=[&](const char* phase){if(isDiag)std::cerr<<"[RenderDiag] gpu-headroom iter="<<iteration<<" phase="<<phase<<'\n';};
        mark("begin");
        auto lane=std::make_shared<ManualRenderLane>();
        auto resources=std::make_shared<RenderResourceCoordinator>([lane](RenderLaneWork work){return lane->Start(std::move(work));});
        auto services=std::make_shared<RenderStrategyServices>();services->resources=resources;
        auto renderer=vtkSmartPointer<vtkRenderer>::New();
        auto window=vtkSmartPointer<vtkRenderWindow>::New();window->SetOffScreenRendering(1);window->SetSize(32,32);window->AddRenderer(renderer);window->Render();
        mark("window-ready");
        GpuHeadroomProbe candidate(services);candidate.freeBytes=free;
        auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(32,32,32);image->AllocateScalars(VTK_FLOAT,1);image->GetPointData()->GetScalars()->FillComponent(0,128);
        RenderParams params;params.volumeQuality=VolumeQuality::Ultra;
        params.volumeTransferFunction.colorNodes={{0,0,0,0},{255,1,1,1}};
        params.volumeTransferFunction.opacityNodes={{0,0},{255,1}};
        // 首帧先提交 0.25 预览档；首帧后走完目标档异步升级，才检查 GPU 准入。
        bool valid=candidate.SetVisualState(params,UpdateFlags::Quality|UpdateFlags::VolumeTransfer)
            &&candidate.SetRenderInputStamp(RenderInputStamp{GetTestDataRef(1011)})
            &&candidate.SetInputData(image,nullptr)&&lane->SendOne()&&candidate.SetProductCommit();
        mark("preview-committed");
        candidate.SetFirstRenderDuration(1);
        valid=valid&&candidate.SetProductCommit()&&lane->SendOne()
            &&candidate.SetProductCommit();
        mark("upgrade-committed");
        // Another strategy owns the displayed result in this same context.
        // Its reservation is not removed by clearing the candidate's own lease.
        int displayedOwner=0;
        valid=resources->SetGpuContextBudget(window,128*MiB)
            &&resources->SetGpuReservation(window,&displayedOwner,96*MiB)&&valid;
        int errors=0;auto observer=vtkSmartPointer<vtkCallbackCommand>::New();observer->SetClientData(&errors);
        observer->SetCallback([](vtkObject*,unsigned long,void* data,void*){++*static_cast<int*>(data);});
        const auto tag=window->AddObserver(vtkCommand::ErrorEvent,observer);
        candidate.AttachRenderer(renderer);renderer->ResetCamera();
        mark("attached");
        auto* volume = vtkVolume::SafeDownCast(candidate.GetMainProp());
        auto* mapper = volume ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper()) : nullptr;
        const bool hasHeadroom = free && *free != 0;
        int expectedErrors = 0;
        unsigned long expectedErrorTag = 0;
        if (!hasHeadroom && mapper) {
            // This branch deliberately denies GPU admission. Keep other VTK
            // errors on the suite's normal diagnostics path.
            vtkNew<vtkCallbackCommand> expectDenial;
            expectDenial->SetClientData(&expectedErrors);
            expectDenial->SetCallback([](vtkObject*, unsigned long, void* count, void* callData) {
                const auto* message = static_cast<const char*>(callData);
                constexpr std::string_view expected = "The volume GPU admission failed; render deferred.";
                if (message && std::string_view(message).find(expected) != std::string_view::npos) {
                    ++*static_cast<int*>(count);
                    std::cerr << "VTK_EXPECTED_ERROR " << message;
                } else {
                    vtkOutputWindow::GetInstance()->DisplayErrorText(message);
                }
            });
            expectedErrorTag = mapper->AddObserver(vtkCommand::ErrorEvent, expectDenial);
        }
        window->Render();window->WaitForCompletion();
        if (expectedErrorTag) mapper->RemoveObserver(expectedErrorTag);
        mark("render-done");
        const auto state=resources->GetGpuResourceState(window);
        auto* input=mapper?vtkImageData::SafeDownCast(mapper->GetInput()):nullptr;
        valid=valid&&candidate.GetGpuQueryCount()>0&&input&&input->GetDimensions()[0]==32
            &&(hasHeadroom?(errors==0&&state.reservationCount==2&&state.reservedBytes==96*MiB+32*32*32*sizeof(float))
                :(errors==1&&expectedErrors==1&&state.reservationCount==1&&state.reservedBytes==96*MiB));
        failures+=GetCaseResult(valid,hasHeadroom?
            "GPU driver headroom admits a Root candidate alongside another strategy's resident result":
            "Unknown or zero GPU headroom keeps conservative admission and the displayed reservation")?0:1;
        mark("asserted");
        candidate.DetachRenderer(renderer);window->RemoveObserver(tag);
        mark("detached");
        (void)resources->ClearGpuReservation(window,&displayedOwner);
        mark("iteration-end");
    }
    return failures;
}

int GetLatestTransitionFailCount()
{
    int failureCount = 0;
    for (const auto finalMode : {VizMode::Volume, VizMode::SliceTop_down}) {
        auto data = std::make_shared<TransitionData>();
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(3, 3, 3);
        image->AllocateScalars(VTK_FLOAT, 1);
        image->GetPointData()->GetScalars()->FillComponent(0, 1);
        const bool isSeeded = data->SetOwnedImage(image);
        auto events = std::make_shared<SharedStateBroadcaster>();
        auto sharedState = std::make_shared<SharedInteractionState>(events);
        std::shared_ptr<TransitionProbe> delayed;
        int failureAttempts = 0;
        AppServiceArgs args;
        args.dataManager = data;
        args.interactionState = sharedState;
        args.eventSource = events;
        args.strategyCreate = [&](VizMode mode) -> std::shared_ptr<AbstractVisualStrategy> {
            if (mode == VizMode::CompositeIsoSurface) { ++failureAttempts; return {}; }
            auto probe = std::make_shared<TransitionProbe>();
            if (mode == VizMode::IsoSurface) { probe->isDelayed = true; delayed = probe; }
            return probe;
        };
        auto ports = CreateAppPorts(std::move(args));
        auto window = vtkSmartPointer<vtkRenderWindow>::New();
        auto renderer = vtkSmartPointer<vtkRenderer>::New();
        const bool isBound = ports.renderBind->SetRenderTarget(window, renderer);
        AppViewUpdate initial;
        initial.mode = VizMode::SliceTop_down;
        const bool isInitial = ports.app.view->SendViewUpdate(initial)
            && ports.interaction.update->SendUpdates()
            && ports.app.view->GetViewState().mode == *initial.mode;
        AppViewUpdate next;
        next.mode = VizMode::IsoSurface;
        const bool isPreparing = ports.app.view->SendViewUpdate(next)
            && ports.interaction.update->SendUpdates() && delayed
            && delayed->attachCount == 0;
        auto stale = delayed;
        next.mode = finalMode;
        const bool isLatest = ports.app.view->SendViewUpdate(next);
        if (stale) stale->isDelayed = false;
        for (int tick = 0; tick < 4; ++tick) (void)ports.interaction.update->SendUpdates();
        failureCount += GetCaseResult(isSeeded && isBound && isInitial && isPreparing
            && isLatest && stale && stale->attachCount == 0
            && ports.app.view->GetViewState().mode == finalMode,
            "A-B-C and A-B-A discard stale candidates before renderer attachment") ? 0 : 1;
        next.mode = VizMode::CompositeIsoSurface;
        (void)ports.app.view->SendViewUpdate(next);
        for (int tick = 0; tick < 8; ++tick) (void)ports.interaction.update->SendUpdates();
        const bool isTerminal = failureAttempts == 1;
        (void)ports.app.view->SendViewUpdate(next);
        (void)ports.interaction.update->SendUpdates();
        failureCount += GetCaseResult(isTerminal && failureAttempts == 2
            && ports.app.view->GetViewState().mode == finalMode,
            "Terminal mode failure stops polling builds and explicit same-mode request retries") ? 0 : 1;

        // 正式 load 的候选仍用相同事务号；普通 refresh 无权代为提交。
        next.mode = VizMode::IsoSurface;
        (void)ports.app.view->SendViewUpdate(next);
        constexpr std::uint64_t transaction = 73;
        const auto snapshot = data->GetPrimaryImage();
        const auto started = ports.dataStage->StartDataStage(snapshot, transaction);
        next.mode = VizMode::SliceLeft_right;
        (void)ports.app.view->SendViewUpdate(next);
        (void)ports.interaction.update->SendPendingUpdates();
        const bool isOwned = ports.dataStage->GetDataStageStatus(transaction) == DataStageStatus::Preparing;
        (void)ports.dataStage->SetDataStageReady(snapshot, transaction);
        const auto ready = ports.dataStage->SetDataStageReady(snapshot, transaction);
        const bool isCommitted = ready == DataStageStatus::Ready
            && ports.dataStage->SetViewStage(snapshot, transaction);
        const bool isNewMode = ports.app.view->GetViewState().mode == VizMode::SliceLeft_right;
        bool isFinalizeReady = false;
        if (isCommitted) {
            next.mode = VizMode::SliceFront_back;
            (void)ports.app.view->SendViewUpdate(next);
            isFinalizeReady = ports.dataStage->SetDataStageReady(snapshot, transaction) == DataStageStatus::Ready;
            ports.dataStage->SetDataStageComplete(transaction);
            (void)ports.interaction.update->SendUpdates();
        }
        else (void)ports.dataStage->ClearDataStage(transaction);
        failureCount += GetCaseResult(started == DataStageStatus::Preparing && isOwned && isCommitted
            && isNewMode && isFinalizeReady
            && ports.app.view->GetViewState().mode == VizMode::SliceFront_back,
            "Display supersession preserves load revision and lets already committed stages finalize") ? 0 : 1;

        const auto context = CreateViewContext(ports.interaction, true);
        auto probeWindow = vtkSmartPointer<RenderWindowProbe>::New();
        probeWindow->SetReadyForRendering(false);
        const bool isWindowSet = context && context->SetRenderWindow(probeWindow);
        const bool isDeferred = isWindowSet && !context->SendRender() && probeWindow->renderCount == 0;
        probeWindow->SetReadyForRendering(true);
        probeWindow->SetSize(0, 32);
        const bool isZeroSizeDeferred = !context->SendRender() && probeWindow->renderCount == 0;
        probeWindow->SetSize(32, 32);
        probeWindow->isSkipped = true;
        const bool isSkipped = !context->SendRender();
        probeWindow->isSkipped = false;
        probeWindow->hasError = true;
        const bool isError = !context->SendRender();
        probeWindow->hasError = false;
        probeWindow->isThrowing = true;
        bool isCaught = false;
        try { (void)context->SendRender(); } catch (...) { isCaught = true; }
        probeWindow->isThrowing = false;
        failureCount += GetCaseResult(isDeferred && isZeroSizeDeferred && isSkipped && isError && isCaught && context->SendRender(),
            "Render completion requires readiness and EndEvent; error/exception observers are cleaned") ? 0 : 1;
        auto next = vtkSmartPointer<RenderWindowProbe>::New();
        const bool axesEnabled = context->SetOrientationAxesVisible(true)
            && probeWindow->GetRenderers()->GetNumberOfItems() == 2;
        const bool moved = context->SetRenderWindow(next)
            && probeWindow->GetRenderers()->GetNumberOfItems() == 0
            && next->GetRenderers()->GetNumberOfItems() == 2;
        const bool returned = context->SetRenderWindow(probeWindow)
            && next->GetRenderers()->GetNumberOfItems() == 0
            && probeWindow->GetRenderers()->GetNumberOfItems() == 2;
        failureCount += GetCaseResult(axesEnabled && moved && returned,
            "Orientation axes release the old window before binding to the new one") ? 0 : 1;
    }
    return failureCount;
}

int GetTransitionValueFailCount()
{
    int failureCount = 0;

    RenderTransitionState state;
    state.status = RenderProductStatus::Preparing;
    state.failureReason = RenderProductFailure::None;
    state.requestedQuality = VolumeQuality::Ultra;
    state.appliedQuality = VolumeQuality::High;
    state.stats.requestRevision = 7;
    state.stats.activeRevision = 6;
    state.stats.cpuPrepareUs = 101;
    state.stats.gpuReleaseUs = 11;
    state.stats.gpuUploadUs = 13;
    state.stats.firstRenderUs = 17;
    state.stats.candidateBytes = 4096;
    state.stats.activeBytes = 2048;
    state.stats.cacheBytes = 1024;
    state.stats.resolvedDimensions = { 30, 20, 10 };
    state.stats.partitions = { 2, 1, 1 };
    state.stats.isCacheHit = true;
    state.stats.isPreview = false;

    failureCount += GetCaseResult(
        state.requestedQuality == VolumeQuality::Ultra
            && state.appliedQuality == VolumeQuality::High
            && state.stats.requestRevision
                != state.stats.activeRevision,
        "Render transition keeps requested and applied quality distinct")
        ? 0 : 1;
    failureCount += GetCaseResult(
        state.stats.cpuPrepareUs == 101
            && state.stats.gpuReleaseUs == 11
            && state.stats.gpuUploadUs == 13
            && state.stats.firstRenderUs == 17
            && state.stats.candidateBytes == 4096
            && state.stats.activeBytes == 2048
            && state.stats.cacheBytes == 1024
            && state.stats.resolvedDimensions
                == std::array<int, 3>{ 30, 20, 10 }
            && state.stats.partitions
                == std::array<unsigned short, 3>{ 2, 1, 1 },
        "Render stats expose revision, dimensions, bytes and phase durations")
        ? 0 : 1;
    return failureCount;
}

int GetDefaultStrategyFailCount()
{
    int failureCount = 0;
    RenderProductStrategyProbe probe;
    VolumeStrategy volume;
    IsoSurfaceStrategy iso;

    const auto probeState = probe.GetTransitionState();
    const auto volumeState = volume.GetTransitionState();
    const auto isoState = iso.GetTransitionState();
    const bool isDefaultCommitted = probe.SetProductCommit();
    const auto committedState = probe.GetTransitionState();
    failureCount += GetCaseResult(
        isDefaultCommitted
            && probeState.status == RenderProductStatus::Idle
            && committedState.status == RenderProductStatus::Idle
            && volumeState.status == RenderProductStatus::Idle
            && isoState.status == RenderProductStatus::Idle,
        "Current synchronous Volume and Iso paths expose the same transition schema")
        ? 0 : 1;
    return failureCount;
}

int GetRenderLaneFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto first = resources.CreateTaskChannel(
        RenderProductKind::VolumeLod);
    auto second = resources.CreateTaskChannel(
        RenderProductKind::IsoSurface);
    std::vector<std::uint64_t> calls;

    const auto getRequest = [&calls](const std::uint64_t revision) {
        RenderTaskRequest request;
        request.requestRevision = revision;
        request.estimatedBytes = revision * 100;
        request.work = [&calls, revision](RenderTaskToken token) {
            if (!token.GetIsStopped()) {
                calls.push_back(revision);
                (void)token.SetActualBytes(revision * 110);
            }
        };
        return request;
    };

    const auto firstAdmission = first->StartTask(getRequest(1));
    const auto secondAdmission = first->StartTask(getRequest(2));
    const auto thirdAdmission = first->StartTask(getRequest(3));
    failureCount += GetCaseResult(
        firstAdmission == RenderTaskAdmission::Accepted
            && secondAdmission == RenderTaskAdmission::Accepted
            && thirdAdmission == RenderTaskAdmission::Replaced
            && lane->GetPendingCount() == 1,
        "One channel keeps one running task and one latest pending request")
        ? 0 : 1;

    const bool isOldSent = lane->SendOne();
    const bool isLatestStarted = resources.SendTasks();
    const bool isLatestSent = lane->SendOne();
    const auto firstState = first->GetState();
    failureCount += GetCaseResult(
        isOldSent && isLatestStarted && isLatestSent
            && calls == std::vector<std::uint64_t>{ 3 }
            && firstState.status == RenderProductStatus::Ready
            && firstState.stats.requestRevision == 3,
        "Replacing pending work cancels the old running revision")
        ? 0 : 1;

    bool hasStateInsideWork = false;
    auto reentrant = getRequest(4);
    reentrant.work = [first, &hasStateInsideWork](RenderTaskToken token) {
        hasStateInsideWork = !token.GetIsStopped()
            && first->GetState().status
                == RenderProductStatus::Preparing;
    };
    const bool isReentrantAccepted =
        first->StartTask(std::move(reentrant))
            == RenderTaskAdmission::Accepted;
    const bool isSecondAccepted =
        second->StartTask(getRequest(1))
            == RenderTaskAdmission::Accepted;
    const bool hasOneGlobalWork = lane->GetPendingCount() == 1;
    const bool isFirstReentrantSent = lane->SendOne();
    const bool isSecondStarted = resources.SendTasks();
    const bool isSecondSent = lane->SendOne();
    failureCount += GetCaseResult(
        isReentrantAccepted && isSecondAccepted
            && hasOneGlobalWork && isFirstReentrantSent
            && isSecondStarted && isSecondSent
            && hasStateInsideWork
            && lane->GetStartCount() == 4,
        "Two channels share one global running slot without lock callbacks")
        ? 0 : 1;

    failureCount += GetCaseResult(
        first->SetActiveBytes(4, 440)
            && first->GetState().status
                == RenderProductStatus::Active
            && first->GetState().stats.activeBytes == 440,
        "Only a ready revision can become the active product")
        ? 0 : 1;

    const bool isRollbackAccepted =
        first->StartTask(getRequest(5))
            == RenderTaskAdmission::Accepted
        && lane->SendOne()
        && first->SetActiveBytes(5, 550)
        && first->RestoreActiveBytes(5);
    const auto rollbackState = first->GetState();
    failureCount += GetCaseResult(
        isRollbackAccepted
            && rollbackState.status == RenderProductStatus::Active
            && rollbackState.stats.activeRevision == 4
            && rollbackState.stats.activeBytes == 440
            && resources.GetResourceState().activeBytes == 440,
        "A failed GPU commit restores the previous active CPU lease")
        ? 0 : 1;
    return failureCount;
}

int GetRenderStopFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto channel = resources.CreateTaskChannel(
        RenderProductKind::VolumeLod);
    RenderTaskRequest request;
    request.requestRevision = 1;
    request.estimatedBytes = 1;
    request.work = [](RenderTaskToken) {};
    const bool isAccepted = channel->StartTask(std::move(request))
        == RenderTaskAdmission::Accepted;
    const bool isStopStarted = resources.StartStop();
    const bool isRejected = channel->StartTask({})
        == RenderTaskAdmission::Stopping;
    const bool isDeadlineFailed = !resources.Stop(
        std::chrono::steady_clock::now());
    const bool isCancelledSent = lane->SendOne();
    const bool isRetryStopped = resources.Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    failureCount += GetCaseResult(
        isAccepted && isStopStarted && isRejected
            && isDeadlineFailed && isCancelledSent
            && isRetryStopped,
        "StartStop rejects new work and Stop remains retryable after a deadline")
        ? 0 : 1;
    return failureCount;
}

int GetOptionalCpuBudgetFailCount()
{
    int failureCount = 0;
    for (const auto budget : { std::uint64_t{ 256 }, std::uint64_t{ 64 } }) {
        auto lane = std::make_shared<ManualRenderLane>();
        RenderResourceCoordinator resources(
            [lane](RenderLaneWork work) {
                return lane->Start(std::move(work));
            });
        const bool isBudgetSet = resources.SetCpuBudgetBytes(budget);
        auto channel = resources.CreateTaskChannel(
            RenderProductKind::IsoSurface);
        bool isInitialSet = false;
        bool isOptionalSet = false;
        bool isNotStopped = false;
        bool hasNoFailure = false;
        bool hasExpectedRunningBytes = false;
        bool isFinalSet = false;
        RenderTaskRequest request;
        request.requestRevision = 1;
        request.estimatedBytes = 16;
        request.work = [&](RenderTaskToken token) {
            isInitialSet = token.SetActualBytes(32);
            isOptionalSet = token.TrySetActualBytes(128);
            const auto afterOptional = resources.GetResourceState();
            isNotStopped = !token.GetIsStopped();
            hasNoFailure = channel->GetState().failureReason
                == RenderProductFailure::None;
            hasExpectedRunningBytes = afterOptional.runningBytes
                == (budget == 256 ? 128 : 32);
            isFinalSet = token.SetActualBytes(32);
        };
        const bool isAccepted = channel->StartTask(std::move(request))
            == RenderTaskAdmission::Accepted;
        const bool isSent = lane->SendOne();
        const auto ready = channel->GetState();
        const auto readyResources = resources.GetResourceState();
        const bool isActive = channel->SetActiveBytes(1, 32)
            && channel->CompleteActiveBytes(1);
        const auto active = channel->GetState();
        const auto activeResources = resources.GetResourceState();
        const bool isStopped = channel->Stop();
        channel.reset();
        const auto stopped = resources.GetResourceState();
        const bool isEmpty = stopped.activeBytes == 0
            && stopped.pendingBytes == 0
            && stopped.runningBytes == 0
            && stopped.cacheBytes == 0;
        failureCount += GetCaseResult(
            isBudgetSet && isAccepted && isSent && isInitialSet
                && isOptionalSet == (budget == 256)
                && isNotStopped && hasNoFailure && hasExpectedRunningBytes
                && isFinalSet && ready.status == RenderProductStatus::Ready
                && readyResources.pendingBytes == 32
                && isActive && active.stats.activeBytes == 32
                && activeResources.activeBytes == 32
                && activeResources.pendingBytes == 0
                && activeResources.runningBytes == 0
                && isStopped && isEmpty,
            budget == 256
                ? "Optional Iso reservation succeeds and returns to the mesh byte count"
                : "Optional Iso reservation can fail without cancelling or rejecting the mesh")
            ? 0 : 1;
    }

    {
        auto lane = std::make_shared<ManualRenderLane>();
        RenderResourceCoordinator resources(
            [lane](RenderLaneWork work) {
                return lane->Start(std::move(work));
            });
        const bool isBudgetSet = resources.SetCpuBudgetBytes(64);
        auto channel = resources.CreateTaskChannel(
            RenderProductKind::IsoSurface);
        bool isHardReject = false;
        bool isStopped = false;
        RenderTaskRequest request;
        request.requestRevision = 1;
        request.estimatedBytes = 16;
        request.work = [&](RenderTaskToken token) {
            isHardReject = !token.SetActualBytes(128);
            isStopped = token.GetIsStopped();
        };
        const bool isAccepted = channel->StartTask(std::move(request))
            == RenderTaskAdmission::Accepted;
        const bool isSent = lane->SendOne();
        const auto state = channel->GetState();
        (void)resources.StartStop();
        const bool isStopCompleted = resources.Stop(
            std::chrono::steady_clock::now() + std::chrono::seconds(1));
        const auto stopped = resources.GetResourceState();
        failureCount += GetCaseResult(
            isBudgetSet && isAccepted && isSent && isHardReject && isStopped
                && state.failureReason == RenderProductFailure::ResourceRejected
                && isStopCompleted && stopped.activeBytes == 0
                && stopped.pendingBytes == 0 && stopped.runningBytes == 0
                && stopped.cacheBytes == 0,
            "SetActualBytes keeps its hard ResourceRejected behavior")
            ? 0 : 1;
    }

    {
        auto lane = std::make_shared<ManualRenderLane>();
        RenderResourceCoordinator resources(
            [lane](RenderLaneWork work) {
                return lane->Start(std::move(work));
            });
        auto channel = resources.CreateTaskChannel(
            RenderProductKind::IsoSurface);
        std::promise<void> readyPromise;
        auto readyFuture = readyPromise.get_future();
        std::promise<void> goPromise;
        auto goFuture = goPromise.get_future();
        std::promise<void> budgetDonePromise;
        auto budgetDoneFuture = budgetDonePromise.get_future();
        bool isOptionalSet = false;
        bool isFinalSet = false;
        bool isNotStopped = false;
        RenderTaskRequest request;
        request.requestRevision = 1;
        request.estimatedBytes = 16;
        request.work = [&](RenderTaskToken token) {
            readyPromise.set_value();
            goFuture.wait();
            isOptionalSet = token.TrySetActualBytes(128);
            budgetDoneFuture.wait();
            isFinalSet = token.SetActualBytes(16);
            isNotStopped = !token.GetIsStopped();
        };
        const bool isAccepted = channel->StartTask(std::move(request))
            == RenderTaskAdmission::Accepted;
        bool isSent = false;
        std::thread worker([&] {
            isSent = lane->SendOne();
            if (!isSent) readyPromise.set_value();
        });
        readyFuture.wait();
        goPromise.set_value();
        const bool budgetChanged = resources.SetCpuBudgetBytes(64);
        budgetDonePromise.set_value();
        worker.join();
        const auto state = channel->GetState();
        const auto beforeStop = resources.GetResourceState();
        (void)resources.StartStop();
        const bool isStopCompleted = resources.Stop(
            std::chrono::steady_clock::now() + std::chrono::seconds(1));
        const auto stopped = resources.GetResourceState();
        failureCount += GetCaseResult(
            isAccepted && isSent && (isOptionalSet != budgetChanged) && isFinalSet
                && isNotStopped && state.status == RenderProductStatus::Ready
                && state.failureReason == RenderProductFailure::None
                && state.stats.candidateBytes == 16
                && beforeStop.pendingBytes == 16
                && beforeStop.runningBytes == 0
                && isStopCompleted && stopped.activeBytes == 0
                && stopped.pendingBytes == 0 && stopped.runningBytes == 0
                && stopped.cacheBytes == 0,
            "Optional Iso reservation and concurrent budget change are mutually exclusive")
            ? 0 : 1;
    }

    {
        auto lane = std::make_shared<ManualRenderLane>();
        RenderResourceCoordinator resources(
            [lane](RenderLaneWork work) {
                return lane->Start(std::move(work));
            });
        auto channel = resources.CreateTaskChannel(
            RenderProductKind::IsoSurface);
        bool isOldOptionalSet = false;
        bool isReplacementAccepted = false;
        bool isOldCancelled = false;
        bool isLateOldOptionalRejected = false;
        bool isReplacementSet = false;
        RenderTaskRequest first;
        first.requestRevision = 1;
        first.estimatedBytes = 16;
        first.work = [&](RenderTaskToken token) {
            isOldOptionalSet = token.TrySetActualBytes(128);
            RenderTaskRequest replacement;
            replacement.requestRevision = 2;
            replacement.estimatedBytes = 16;
            replacement.work = [&](RenderTaskToken nextToken) {
                isReplacementSet = nextToken.SetActualBytes(32);
            };
            isReplacementAccepted = channel->StartTask(
                std::move(replacement)) == RenderTaskAdmission::Accepted;
            isLateOldOptionalRejected = !token.TrySetActualBytes(256);
            isOldCancelled = token.GetIsStopped();
        };
        const bool isAccepted = channel->StartTask(std::move(first))
            == RenderTaskAdmission::Accepted;
        const bool isOldSent = lane->SendOne();
        const bool isReplacementStarted = resources.SendTasks();
        const bool isReplacementSent = lane->SendOne();
        const auto ready = channel->GetState();
        const auto beforeStop = resources.GetResourceState();
        (void)resources.StartStop();
        const bool isStopCompleted = resources.Stop(
            std::chrono::steady_clock::now() + std::chrono::seconds(1));
        const auto stopped = resources.GetResourceState();
        failureCount += GetCaseResult(
            isAccepted && isOldSent && isOldOptionalSet
                && isReplacementAccepted && isLateOldOptionalRejected
                && isOldCancelled && isReplacementStarted
                && isReplacementSent && isReplacementSet
                && ready.status == RenderProductStatus::Ready
                && ready.stats.requestRevision == 2
                && ready.stats.candidateBytes == 32
                && beforeStop.pendingBytes == 32
                && beforeStop.runningBytes == 0
                && isStopCompleted && stopped.activeBytes == 0
                && stopped.pendingBytes == 0 && stopped.runningBytes == 0
                && stopped.cacheBytes == 0,
            "Replacing an Iso task releases its optional reservation")
            ? 0 : 1;
    }

    {
        auto lane = std::make_shared<ManualRenderLane>();
        RenderResourceCoordinator resources(
            [lane](RenderLaneWork work) {
                return lane->Start(std::move(work));
            });
        auto channel = resources.CreateTaskChannel(
            RenderProductKind::IsoSurface);
        bool isOptionalSet = false;
        bool isStopStarted = false;
        bool isStopped = false;
        bool isLateOptionalRejected = false;
        RenderTaskRequest request;
        request.requestRevision = 1;
        request.estimatedBytes = 16;
        request.work = [&](RenderTaskToken token) {
            isOptionalSet = token.TrySetActualBytes(128);
            isStopStarted = resources.StartStop();
            isStopped = token.GetIsStopped();
            isLateOptionalRejected = !token.TrySetActualBytes(256);
        };
        const bool isAccepted = channel->StartTask(std::move(request))
            == RenderTaskAdmission::Accepted;
        const bool isSent = lane->SendOne();
        const bool isStopCompleted = resources.Stop(
            std::chrono::steady_clock::now() + std::chrono::seconds(1));
        const auto stopped = resources.GetResourceState();
        failureCount += GetCaseResult(
            isAccepted && isSent && isOptionalSet && isStopStarted
                && isStopped && isLateOptionalRejected && isStopCompleted
                && stopped.activeBytes == 0 && stopped.pendingBytes == 0
                && stopped.runningBytes == 0 && stopped.cacheBytes == 0,
            "Stop cancels optional Iso reservations and clears resource counters")
            ? 0 : 1;
    }
    return failureCount;
}

int GetExecutorLaneFailCount()
{
    std::atomic<int> workerCount{ 0 };
    auto executor = CreateAppTaskExecutor(
        [&workerCount](AppWorkerWork work) {
            ++workerCount;
            return std::thread(std::move(work));
        });
    executor.reset();
    return GetCaseResult(
        workerCount.load() == 4,
        "Render lane adds exactly one bounded worker")
        ? 0 : 1;
}

vtkSmartPointer<vtkImageData> BuildIsoImage()
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    constexpr int side = 12;
    image->SetDimensions(side, side, side);
    image->AllocateScalars(VTK_FLOAT, 1);
    for (int z = 0; z < side; ++z) {
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                const double dx = static_cast<double>(x) - 5.5;
                const double dy = static_cast<double>(y) - 5.5;
                const double dz = static_cast<double>(z) - 5.5;
                image->SetScalarComponentFromFloat(
                    x, y, z, 0,
                    static_cast<float>(
                        dx * dx + dy * dy + dz * dz - 16.0));
            }
        }
    }
    image->GetPointData()->GetScalars()->Modified();
    image->Modified();
    return image;
}

IsoSurfaceBuildRequest GetIsoRequest(
    const vtkSmartPointer<vtkImageData>& image,
    const std::uint64_t revision,
    const VolumeQuality quality,
    const double isoValue)
{
    IsoSurfaceBuildRequest request;
    request.requestRevision = revision;
    request.requestedQuality = quality;
    request.input = image;
    request.key.inputStamp = { GetTestDataRef(1) };
    request.key.inputIdentity = image.GetPointer();
    request.key.inputMTime = image->GetMTime();
    request.key.inputScalarMTime =
        image->GetPointData()->GetScalars()->GetMTime();
    request.key.outputDimensions = { 12, 12, 12 };
    request.key.isoValue = isoValue;
    return request;
}

int GetInitialIsoStageFailCount()
{
    int failures = 0;
    for (const bool hasExplicitIso : {false, true}) {
        auto data = std::make_shared<TransitionData>();
        const bool seeded = data->SetOwnedImage(BuildIsoImage());
        const auto snapshot = data->GetPrimaryImage();
        auto lane = std::make_shared<ManualRenderLane>();
        auto resources = std::make_shared<RenderResourceCoordinator>(
            [lane](RenderLaneWork work) { return lane->Start(std::move(work)); });
        auto services = std::make_shared<RenderStrategyServices>();
        services->resources = resources;
        services->isHostDriven = true;
        auto events = std::make_shared<SharedStateBroadcaster>();
        AppServiceArgs args;
        args.dataManager = data;
        args.interactionState = std::make_shared<SharedInteractionState>(events);
        args.eventSource = events;
        args.renderServices = services;
        auto ports = CreateAppPorts(std::move(args));
        auto window = vtkSmartPointer<vtkRenderWindow>::New();
        auto renderer = vtkSmartPointer<vtkRenderer>::New();
        bool valid = seeded && snapshot && ports.renderBind->SetRenderTarget(window, renderer);
        PreInitConfig config;
        config.vizMode = VizMode::IsoSurface;
        config.hasIso = hasExplicitIso;
        config.isoThreshold = 0.25;
        AppViewUpdate quality;
        quality.isoQuality = VolumeQuality::Ultra;
        // 非当前模式的 volumeQuality 只进入 requested；Iso stage 提交时
        // 不得把 Volume 的 applied 槽写成请求值。
        AppViewUpdate pendingVolumeQuality;
        pendingVolumeQuality.volumeQuality = VolumeQuality::Ultra;
        valid = ports.app.view->SetViewConfig(config)
            && ports.app.view->SendViewUpdate(quality)
            && ports.app.view->SendViewUpdate(pendingVolumeQuality) && valid;
        double range[2] = {};
        snapshot->image->GetScalarRange(range);
        const auto expected = hasExplicitIso ? config.isoThreshold : range[0] * 0.5 + range[1] * 0.5;
        constexpr std::uint64_t transaction = 81;
        valid = ports.dataStage->StartDataStage(snapshot, transaction) == DataStageStatus::Preparing
            && lane->GetStartCount() == 1 && lane->SendOne() && valid;
        valid = ports.dataStage->SetDataStageReady(snapshot, transaction) == DataStageStatus::Ready && valid;
        auto key = GetIsoRequest(snapshot->image, 1, VolumeQuality::Ultra, expected).key;
        key.inputStamp = {snapshot->data->self};
        const auto product = resources->GetIsoSurfaceProduct(key);
        auto zeroKey = key;
        zeroKey.isoValue = 0.0;
        valid = product && product->isoValue == expected
            && !resources->GetIsoSurfaceProduct(zeroKey)
            && resources->GetResourceState().productBuildCount == 1 && valid;
        // 模拟跨视图事务补偿：默认值不能在正式数据发布前写回。
        valid = ports.dataStage->SetViewStage(snapshot, transaction)
            && ports.dataStage->ResetViewStage(transaction)
            && ports.dataStage->ClearDataStage(transaction)
            && ports.app.view->GetViewState().isoThreshold == (hasExplicitIso ? config.isoThreshold : 0.0)
            && ports.app.view->GetViewState().hasExplicitIso == hasExplicitIso && valid;
        const bool committed = ports.dataStage->StartDataStage(snapshot, transaction + 1) == DataStageStatus::Preparing
            && ports.dataStage->SetDataStageReady(snapshot, transaction + 1) == DataStageStatus::Ready
            && ports.dataStage->SetViewStage(snapshot, transaction + 1);
        valid = committed && valid;
        if (committed) {
            ports.dataStage->SetDataStageComplete(transaction + 1);
            (void)ports.interaction.update->SendUpdates();
        }
        valid = ports.app.view->GetViewState().isoThreshold == expected
            && ports.app.view->GetViewState().hasExplicitIso == hasExplicitIso
            && ports.app.view->GetViewState().isoQuality == VolumeQuality::Ultra
            && ports.app.view->GetViewState().volumeQuality == VolumeQuality::Auto
            && lane->GetStartCount() == 1
            && resources->GetResourceState().productBuildCount == 1 && valid;
        if (!hasExplicitIso) {
            const auto old = ports.app.view->GetViewState();
            AppViewUpdate explicitIso;
            explicitIso.isoThreshold = 0.0;
            valid = ports.app.view->SendViewUpdate(explicitIso)
                && ports.app.view->SetViewState(old, ports.app.view->GetViewState().revision)
                && !ports.app.view->GetViewState().hasExplicitIso && valid;
        }
        auto replacement = BuildIsoImage();
        auto* scalars = replacement->GetPointData()->GetScalars();
        for (vtkIdType index = 0; index < scalars->GetNumberOfTuples(); ++index)
            scalars->SetComponent(index, 0, scalars->GetComponent(index, 0) + 100.0);
        scalars->Modified(); replacement->Modified();
        valid = data->SetOwnedImage(replacement) && valid;
        const auto replacementSnapshot = data->GetPrimaryImage();
        const auto nextExpected = hasExplicitIso ? expected : expected + 100.0;
        valid = ports.dataStage->StartDataStage(replacementSnapshot, transaction + 2) == DataStageStatus::Preparing
            && lane->SendOne()
            && ports.dataStage->SetDataStageReady(replacementSnapshot, transaction + 2) == DataStageStatus::Ready
            && ports.dataStage->ClearDataStage(transaction + 2)
            && ports.app.view->GetViewState().isoThreshold == expected && valid;
        const bool replaced = ports.dataStage->StartDataStage(replacementSnapshot, transaction + 3) == DataStageStatus::Preparing
            && ports.dataStage->SetDataStageReady(replacementSnapshot, transaction + 3) == DataStageStatus::Ready
            && ports.dataStage->SetViewStage(replacementSnapshot, transaction + 3);
        if (replaced) ports.dataStage->SetDataStageComplete(transaction + 3);
        valid = replaced && ports.app.view->GetViewState().isoThreshold == nextExpected
            && ports.app.view->GetViewState().hasExplicitIso == hasExplicitIso && valid;
        failures += GetCaseResult(valid, hasExplicitIso
            ? "Explicit initial ISO builds once and survives data-stage rollback"
            : "First ISO product uses native midpoint without a zero-ISO cache; rollback preserves automatic intent") ? 0 : 1;
    }
    return failures;
}

// 测试侧假策略：建立可提交的产品状态，用于模式切换身份屏障用例。
// 仅测试文件内使用，不新增生产/SDK 接口。
class HoldCompletionStrategy final : public VolumeStrategy {
public:
    HoldCompletionStrategy(
        std::shared_ptr<RenderStrategyServices> services,
        const VizMode mode)
        : VolumeStrategy(std::move(services)), m_mode(mode)
    {
    }
    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}
    bool SetInputData(
        vtkSmartPointer<vtkDataObject>,
        vtkSmartPointer<vtkImageData>) override
    {
        return true;
    }
    void AttachRenderer(vtkSmartPointer<vtkRenderer>) override {}
    void DetachRenderer(vtkSmartPointer<vtkRenderer>) override {}
    bool SetVisualState(
        const RenderParams& params, UpdateFlags flags) override
    {
        if ((flags & UpdateFlags::Quality) != UpdateFlags::None) {
            m_state.requestedQuality = m_mode == VizMode::IsoSurface
                ? params.isoQuality : params.volumeQuality;
            if (m_state.status == RenderProductStatus::Idle) {
                m_state.status = RenderProductStatus::Preparing;
            }
        }
        return true;
    }
    bool SetProductCommit() override { return true; }
    RenderTransitionState GetTransitionState() const override
    {
        return m_state;
    }
    void SetCompletion(
        const VolumeQuality quality, const RenderProductStatus status)
    {
        m_state.appliedQuality = quality;
        m_state.status = status;
    }

private:
    VizMode m_mode = VizMode::Volume;
    RenderTransitionState m_state;
};

int GetStrategyReuseBarrierFailCount()
{
    // 同一夹具跑两次：不同实例应切换成功；复用旧实例必须被
    // StartDataStage 的身份屏障拒绝，状态保持切换前不变。本用例只证明
    // 实例身份屏障，不执行、不声称异步迟到 completion。
    const auto runSwitch = [](const bool reuseInstance) -> bool {
        auto data = std::make_shared<TransitionData>();
        const bool seeded = data->SetOwnedImage(BuildIsoImage());
        const auto snapshot = data->GetPrimaryImage();
        auto services = std::make_shared<RenderStrategyServices>();
        auto volumeProbe = std::make_shared<HoldCompletionStrategy>(
            services, VizMode::Volume);
        auto isoProbe = std::make_shared<HoldCompletionStrategy>(
            services, VizMode::IsoSurface);
        auto events = std::make_shared<SharedStateBroadcaster>();
        AppServiceArgs args;
        args.dataManager = data;
        args.interactionState = std::make_shared<SharedInteractionState>(events);
        args.eventSource = events;
        args.renderServices = services;
        args.strategyCreate = [volumeProbe, isoProbe, reuseInstance](
            const VizMode mode) -> std::shared_ptr<AbstractVisualStrategy> {
            if (mode == VizMode::IsoSurface) {
                return reuseInstance ? volumeProbe : isoProbe;
            }
            return volumeProbe;
        };
        auto ports = CreateAppPorts(std::move(args));
        auto window = vtkSmartPointer<vtkRenderWindow>::New();
        auto renderer = vtkSmartPointer<vtkRenderer>::New();
        window->SetOffScreenRendering(1);
        window->SetSize(64, 64);
        window->AddRenderer(renderer);
        bool valid = seeded && snapshot && ports.renderBind
            && ports.app.view && ports.interaction.update
            && ports.dataStage
            && ports.renderBind->SetRenderTarget(window, renderer);
        const auto settle = [&]() {
            for (int index = 0; index < 6; ++index) {
                (void)ports.interaction.update->SendUpdates();
            }
        };
        AppViewUpdate volumeUpdate;
        volumeUpdate.mode = VizMode::Volume;
        volumeUpdate.volumeQuality = VolumeQuality::Low;
        // 只建立 Volume 已提交状态，供后续复用/切换判定；不模拟异步迟到完成。
        volumeProbe->SetCompletion(
            VolumeQuality::Low, RenderProductStatus::Active);
        valid = ports.app.view->SendViewUpdate(volumeUpdate)
            && ports.dataStage->StartDataStage(snapshot, 71)
                == DataStageStatus::Preparing
            && ports.dataStage->SetDataStageReady(snapshot, 71)
                == DataStageStatus::Ready
            && ports.dataStage->SetViewStage(snapshot, 71) && valid;
        if (!valid) return false;
        ports.dataStage->SetDataStageComplete(71);
        settle();
        auto state = ports.app.view->GetViewState();
        valid = state.mode == VizMode::Volume
            && state.volumeQuality == VolumeQuality::Low
            && state.isoQuality == VolumeQuality::Auto;
        if (!valid) return false;

        AppViewUpdate isoUpdate;
        isoUpdate.mode = VizMode::IsoSurface;
        isoUpdate.isoQuality = VolumeQuality::High;
        valid = ports.app.view->SendViewUpdate(isoUpdate);
        if (!valid) return false;
        if (reuseInstance) {
            // 复用旧实例：身份屏障必须在候选建立前拒绝，mode/质量槽保持。
            const auto status = ports.dataStage->StartDataStage(snapshot, 72);
            settle();
            state = ports.app.view->GetViewState();
            return status == DataStageStatus::Failed
                && state.mode == VizMode::Volume
                && state.volumeQuality == VolumeQuality::Low
                && state.isoQuality == VolumeQuality::Auto;
        }
        // 对照：不同实例可正常切换，旧 Volume 槽保持。
        isoProbe->SetCompletion(
            VolumeQuality::High, RenderProductStatus::Active);
        valid = ports.dataStage->StartDataStage(snapshot, 72)
                == DataStageStatus::Preparing
            && ports.dataStage->SetDataStageReady(snapshot, 72)
                == DataStageStatus::Ready
            && ports.dataStage->SetViewStage(snapshot, 72);
        if (!valid) return false;
        ports.dataStage->SetDataStageComplete(72);
        settle();
        state = ports.app.view->GetViewState();
        return state.mode == VizMode::IsoSurface
            && state.isoQuality == VolumeQuality::High
            && state.volumeQuality == VolumeQuality::Low;
    };

    const bool distinctSwitch = runSwitch(false);
    const bool reuseRejected = runSwitch(true);
    return GetCaseResult(distinctSwitch && reuseRejected,
        "Distinct strategy instances switch modes; reusing the previous instance is rejected by the stage identity barrier")
        ? 0 : 1;
}

int GetIsoBuilderFailCount()
{
    int failureCount = 0;
    auto image = BuildIsoImage();
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto channel = resources.CreateTaskChannel(
        RenderProductKind::IsoSurface);
    IsoSurfaceBuildResult buildResult;
    auto request = GetIsoRequest(
        image, 1, VolumeQuality::Ultra, 0.0);
    RenderTaskRequest task;
    task.requestRevision = request.requestRevision;
    task.estimatedBytes = 4096;
    task.work = [&buildResult, request](RenderTaskToken token) {
        buildResult = IsoSurfaceProductBuilder().BuildProduct(
            request, token);
    };
    const bool isAccepted = channel->StartTask(std::move(task))
        == RenderTaskAdmission::Accepted;
    const bool isSent = lane->SendOne();
    auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
    if (buildResult.product) {
        mapper->SetInputData(buildResult.product->surface);
    }
    failureCount += GetCaseResult(
        isAccepted && isSent
            && buildResult.failureReason == RenderProductFailure::None
            && buildResult.product
            && buildResult.product->surface
            && buildResult.product->surface->GetNumberOfPoints() > 0
            && buildResult.product->surface->GetNumberOfCells() > 0
            && buildResult.product->GetActualBytes() > 0
            && vtkTrivialProducer::SafeDownCast(
                mapper->GetInputAlgorithm()),
        "Iso builder returns a materialized producer-free CPU product")
        ? 0 : 1;

    if (buildResult.product && buildResult.product->surface) {
        // BuildIsoImage 在网格边上的零交点由 4.75 / (4.75 + 3.25) 线性插值确定。
        const std::array<double, 6> expected{1.59375, 9.40625, 1.59375, 9.40625, 1.59375, 9.40625};
        double bounds[6]{};
        buildResult.product->surface->GetCellsBounds(bounds);
        const bool isCorrect = std::equal(expected.begin(), expected.end(), bounds);
        auto changed = vtkSmartPointer<vtkPolyData>::New();
        changed->DeepCopy(buildResult.product->surface);
        changed->ComputeCellsBounds();
        for (vtkIdType index = 0; index < changed->GetNumberOfPoints(); ++index) {
            double point[3];
            changed->GetPoint(index, point);
            point[0] += 2.0;
            changed->GetPoints()->SetPoint(index, point);
        }
        changed->GetPoints()->Modified();
        changed->GetCellsBounds(bounds);
        auto translated = expected;
        translated[0] += 2.0; translated[1] += 2.0;
        failureCount += GetCaseResult(isCorrect
            && std::equal(translated.begin(), translated.end(), bounds),
            "Iso cell bounds preserve analytic grid intersections and invalidate after private geometry changes") ? 0 : 1;
    }

    auto invalidMask = vtkSmartPointer<vtkImageData>::New();
    invalidMask->SetDimensions(3, 3, 3);
    invalidMask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto invalidRequest = GetIsoRequest(
        image, 2, VolumeQuality::Ultra, 0.0);
    invalidRequest.mask = invalidMask;
    invalidRequest.key.maskIdentity = invalidMask.GetPointer();
    const auto invalidResult = IsoSurfaceProductBuilder().BuildProduct(
        invalidRequest, RenderTaskToken{});
    failureCount += GetCaseResult(
        invalidResult.failureReason
            == RenderProductFailure::InvalidInput
            && !invalidResult.product,
        "Iso builder rejects mismatched mask geometry without a partial product")
        ? 0 : 1;
    return failureCount;
}

// 稳定显示对象只做 ShallowCopy，输入与产品共享同一份点/面数组。
// 内容身份：数组指针相同且点数、单元数一致。
bool SameIsoDisplayContent(vtkPolyData* input, vtkPolyData* surface)
{
    return input && surface
        && input->GetPoints() == surface->GetPoints()
        && input->GetPolys() == surface->GetPolys()
        && input->GetNumberOfPoints() == surface->GetNumberOfPoints()
        && input->GetNumberOfCells() == surface->GetNumberOfCells();
}

int GetIsoStrategyTaskFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    IsoSurfaceStrategy strategy(services);
    RenderParams initialParams;
    initialParams.isoQuality = VolumeQuality::Auto;
    const bool isInitialQualitySet = strategy.SetVisualState(
        initialParams, UpdateFlags::Quality);
    auto image = BuildIsoImage();
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isInitialSent = lane->SendOne();
    const bool isInitialCommitted = strategy.SetProductCommit();
    auto* actor = vtkActor::SafeDownCast(strategy.GetMainProp());
    auto* mapper = actor
        ? vtkPolyDataMapper::SafeDownCast(actor->GetMapper())
        : nullptr;
    vtkPolyData* oldSurface = mapper ? mapper->GetInput() : nullptr;
    vtkPoints* oldPoints = oldSurface ? oldSurface->GetPoints() : nullptr;

    RenderParams params;
    params.isoValue = 0.0;
    params.isoQuality = VolumeQuality::Low;
    const bool isLowAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const auto preparing = strategy.GetTransitionState();
    vtkPolyData* surfaceDuringPrepare =
        mapper ? mapper->GetInput() : nullptr;
    vtkPoints* preparePoints =
        surfaceDuringPrepare ? surfaceDuringPrepare->GetPoints() : nullptr;
    params.isoQuality = VolumeQuality::Ultra;
    const bool isUltraAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    params.isoQuality = VolumeQuality::High;
    const bool isHighAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isOldSent = lane->SendOne();
    const bool isLatestStarted = resources->SendTasks();
    const bool isLatestSent = lane->SendOne();
    const bool isCommitted = strategy.SetProductCommit();
    strategy.SetFirstRenderDuration(17);
    // 第一次产品提交后的 mapper 时间戳；第二次不同 ISO 产品提交不应改变它，
    // 否则会触发 UpdateShaders 的着色器重建判据。
    const vtkMTimeType mapperTimeAfterFirstCommit = mapper ? mapper->GetMTime() : 0;
    const auto active = strategy.GetTransitionState();
    vtkPolyData* newSurface = mapper ? mapper->GetInput() : nullptr;
    failureCount += GetCaseResult(
        isInitialQualitySet && isStampSet && isInputSet
            && isInitialSent && isInitialCommitted && oldSurface
            && isLowAccepted && isUltraAccepted && isHighAccepted
            && preparing.status == RenderProductStatus::Preparing
            && surfaceDuringPrepare && preparePoints
            && preparePoints != newSurface->GetPoints()
            && mapper && mapper->GetInput() == newSurface
            && isOldSent && isLatestStarted && isLatestSent
            && isCommitted && newSurface
            && newSurface->GetPoints() != oldPoints
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::High
            && active.appliedQuality == VolumeQuality::High
            && active.stats.activeRevision
                == active.stats.requestRevision
            && active.stats.cpuBindUs > 0 && active.stats.gpuUploadUs == 0
            && active.stats.firstRenderUs == 17,
        "Iso Low to Ultra to High commits only the latest valid revision")
        ? 0 : 1;

    const std::size_t startsBeforeDrag = lane->GetStartCount();
    const auto buildsBeforeDrag = resources->GetResourceState().productBuildCount;
    bool allAccepted = true;
    for (std::uint64_t index = 0; index < 100; ++index) {
        params.isoValue = static_cast<double>(index) * 0.01;
        allAccepted = strategy.SetVisualState(params, UpdateFlags::IsoValue) && allAccepted;
    }
    const bool oneQueued = lane->GetPendingCount() == 1 && lane->GetStartCount() == startsBeforeDrag + 1;
    (void)lane->SendOne(); // 被替换的首项不会执行昂贵构建。
    (void)resources->SendTasks();
    (void)lane->SendOne();
    const bool latestCommitted = strategy.SetProductCommit();
    const auto finalState = strategy.GetTransitionState();
    auto latest = GetIsoRequest(image, finalState.stats.requestRevision, VolumeQuality::High, params.isoValue);
    latest.key.outputDimensions = strategy.GetLodDimensions(VolumeQuality::High);
    const auto finalProduct = resources->GetIsoSurfaceProduct(latest.key);
    failureCount += GetCaseResult(allAccepted && oneQueued && latestCommitted
        && finalState.status == RenderProductStatus::Active && finalProduct && finalProduct->isoValue == .99
        && SameIsoDisplayContent(mapper ? mapper->GetInput() : nullptr, finalProduct->surface.GetPointer())
        && resources->GetResourceState().productBuildCount == buildsBeforeDrag + 1,
        "One hundred ISO updates admit and commit the final threshold with one actual build") ? 0 : 1;
    // 两个不同 ISO 产品连续提交：第二次提交不得使 mapper 变脏（不着色器重建）。
    failureCount += GetCaseResult(
        mapper && mapper->GetMTime() == mapperTimeAfterFirstCommit,
        "Second iso product commit keeps the mapper shader state unchanged") ? 0 : 1;
    // 稳定显示对象不能吞掉真正的着色状态变化：明暗切换必须改变 property MTime，
    // 该时间正是 vtkOpenGLPolyDataMapper 的重建判据之一。
    const vtkMTimeType propertyTimeBeforeShading = actor && actor->GetProperty()
        ? actor->GetProperty()->GetMTime() : 0;
    if (actor && actor->GetProperty()) {
        actor->GetProperty()->SetInterpolationToFlat();
    }
    const bool shadingTriggersRebuild = actor && actor->GetProperty()
        && actor->GetProperty()->GetMTime() > propertyTimeBeforeShading;
    if (actor && actor->GetProperty()) {
        actor->GetProperty()->SetInterpolationToPhong();
    }
    failureCount += GetCaseResult(shadingTriggersRebuild,
        "Stable display still marks the shader rebuild condition on shading change") ? 0 : 1;
    (void)resources->StartStop();
    (void)lane->SendOne();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

VolumeLodBuildRequest GetVolumeRequest(
    const vtkSmartPointer<vtkImageData>& image,
    const vtkSmartPointer<vtkImageData>& mask,
    const std::uint64_t revision,
    const VolumeQuality quality,
    const std::array<int, 3>& dimensions,
    const bool isDenoiseOn)
{
    VolumeLodBuildRequest request;
    request.requestRevision = revision;
    request.requestedQuality = quality;
    request.input = image;
    request.mask = mask;
    request.key.inputStamp = { GetTestDataRef(1) };
    request.key.inputIdentity = image.GetPointer();
    request.key.maskIdentity = mask.GetPointer();
    request.key.inputMTime = image->GetMTime();
    request.key.inputScalarMTime =
        image->GetPointData()->GetScalars()->GetMTime();
    request.key.maskMTime = mask ? mask->GetMTime() : 0;
    request.key.maskScalarMTime = mask
        ? mask->GetPointData()->GetScalars()->GetMTime() : 0;
    request.key.outputDimensions = dimensions;
    request.key.denoiseThreshold = isDenoiseOn ? 0.1 : 0.0;
    request.key.isDenoiseOn = isDenoiseOn;
    return request;
}

int GetIsoIndexProfileFailCount()
{
    const auto getEnvironment = [](const char* name) {
        char* buffer = nullptr; std::size_t count = 0;
        if (_dupenv_s(&buffer, &count, name) != 0) return std::string{};
        std::unique_ptr<char, decltype(&std::free)> value(buffer, &std::free);
        return value ? std::string(value.get()) : std::string{};
    };
    const auto path = getEnvironment("MVVCVTK_TEST_ISO_PROFILE_RAW");
    if (path.empty()) return 0;
    const auto dimensionsText = getEnvironment("MVVCVTK_TEST_ISO_PROFILE_DIMENSIONS");
    const auto spacingText = getEnvironment("MVVCVTK_TEST_ISO_PROFILE_SPACING");
    const auto originText = getEnvironment("MVVCVTK_TEST_ISO_PROFILE_ORIGIN");
    const auto isoText = getEnvironment("MVVCVTK_TEST_ISO_PROFILE_VALUE");
    if (dimensionsText.empty() || spacingText.empty() || originText.empty() || isoText.empty())
        return GetCaseResult(false, "Explicit Iso profile requires dimensions, spacing, origin and scalar threshold") ? 0 : 1;
    try {
        std::string dimensionsValue(dimensionsText), spacingValue(spacingText), originValue(originText);
        std::replace(dimensionsValue.begin(), dimensionsValue.end(), ',', ' ');
        std::replace(spacingValue.begin(), spacingValue.end(), ',', ' ');
        std::replace(originValue.begin(), originValue.end(), ',', ' ');
        std::istringstream dimensionsInput(dimensionsValue), spacingInput(spacingValue), originInput(originValue);
        std::array<int, 3> dimensions{}; std::array<double, 3> spacing{}, origin{};
        dimensionsInput >> dimensions[0] >> dimensions[1] >> dimensions[2];
        spacingInput >> spacing[0] >> spacing[1] >> spacing[2];
        originInput >> origin[0] >> origin[1] >> origin[2];
        const double iso = std::stod(isoText);
        const auto count = RenderWorkBudget::GetVoxelCount(dimensions);
        if (!dimensionsInput || !spacingInput || !originInput || !count || !std::isfinite(iso)
            || std::any_of(spacing.begin(), spacing.end(), [](double value) {return !std::isfinite(value) || value <= 0;})
            || std::any_of(origin.begin(), origin.end(), [](double value) {return !std::isfinite(value);})
            || *count > static_cast<std::uint64_t>((std::numeric_limits<std::streamsize>::max)()) / sizeof(float))
            return GetCaseResult(false, "Explicit Iso profile parameters are valid") ? 0 : 1;
        const auto bytes = *count * sizeof(float);
        std::ifstream stream(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        if (!stream || stream.tellg() != static_cast<std::streamoff>(bytes))
            return GetCaseResult(false, "Explicit Iso profile has exact Float32 RAW storage") ? 0 : 1;
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(dimensions.data()); image->SetSpacing(spacing.data()); image->SetOrigin(origin.data());
        image->AllocateScalars(VTK_FLOAT, 1);
        stream.seekg(0); stream.read(static_cast<char*>(image->GetScalarPointer()), static_cast<std::streamsize>(bytes));
        if (!stream) return GetCaseResult(false, "Explicit Iso profile reads the complete RAW input") ? 0 : 1;
        image->GetPointData()->GetScalars()->Modified(); image->Modified();
        auto request = GetIsoRequest(image, 1, VolumeQuality::Ultra, iso);
        request.key.outputDimensions = dimensions;
        auto lane = std::make_shared<ManualRenderLane>();
        RenderResourceCoordinator resources([lane](RenderLaneWork work) {return lane->Start(std::move(work));});
        auto channel = resources.CreateTaskChannel(RenderProductKind::IsoSurface);
        IsoSurfaceBuildResult result;
        RenderTaskRequest work; work.requestRevision = 1;
        work.estimatedBytes = *IsoSurfaceProductBuilder::GetEstimatedBytes(request);
        work.work = [&](RenderTaskToken token) {result = IsoSurfaceProductBuilder().BuildProduct(request, token);};
        const auto admission = channel->StartTask(std::move(work));
        const bool sent = lane->SendOne();
        auto upload = result.product && result.product->triangleIndices
            ? result.product->triangleIndices->TakeIndices() : nullptr;
        const bool valid = admission == RenderTaskAdmission::Accepted && sent && result.product
            && result.product->surface && result.product->triangleIndicesTime != 0 && upload;
        if (valid) {
            std::cout << "ISO_INDEX_PROFILE dimensions=" << dimensions[0] << ',' << dimensions[1] << ',' << dimensions[2]
                << " iso=" << iso << " points=" << result.product->surface->GetNumberOfPoints()
                << " polygons=" << result.product->surface->GetNumberOfPolys()
                << " emitted_triangles=" << upload->size() / 3
                << " index_capacity_bytes=" << upload->capacity() * sizeof(unsigned int)
                << " mesh_bytes=" << static_cast<std::uint64_t>(result.product->surface->GetActualMemorySize()) * 1024
                << " product_bytes=" << result.product->GetActualBytes() << '\n';
        }
        upload.reset();
        result.product.reset(); (void)channel->Stop(); channel.reset();
        const auto released = resources.GetResourceState();
        return GetCaseResult(valid && released.runningBytes == 0 && released.pendingBytes == 0,
            "Explicit private Iso profile records actual triangle storage and releases its product") ? 0 : 1;
    }
    catch (...) {
        return GetCaseResult(false, "Explicit Iso profile completes without an exception") ? 0 : 1;
    }
}

int GetIsoIndexReleaseFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    auto request = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0.0);
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources([lane](RenderLaneWork work) {return lane->Start(std::move(work));});
    auto first = resources.CreateTaskChannel(RenderProductKind::IsoSurface);
    auto second = resources.CreateTaskChannel(RenderProductKind::IsoSurface);
    IsoSurfaceBuildResult result;
    RenderTaskRequest work; work.requestRevision = 1;
    work.estimatedBytes = *IsoSurfaceProductBuilder::GetEstimatedBytes(request);
    work.work = [&](RenderTaskToken token) {
        result = IsoSurfaceProductBuilder().BuildProduct(request, token);
    };
    bool valid = first->StartTask(std::move(work)) == RenderTaskAdmission::Accepted && lane->SendOne()
        && result.product && result.product->triangleIndices;
    if (!valid) return GetCaseResult(false, "Managed Iso upload-release fixture builds its CPU candidate") ? 0 : 1;
    const auto total = result.product->GetActualBytes(), mesh = result.product->meshBytes;
    auto upload = result.product->triangleIndices->TakeIndices();
    auto reader = upload;
    auto other = std::make_shared<int>(0);
    valid = resources.SetIsoSurfaceProduct(request.key, result.product)
        && first->SetActiveBytes(1, total, result.product.get()) && first->CompleteActiveBytes(1)
        && second->SetCachedActive(2, total, result.product.get()) && second->CompleteActiveBytes(2)
        && second->SetCachedActive(3, 32, other.get()) && valid;
    auto state = resources.GetResourceState();
    // 常驻索引在多个活共享视图与 active/retiring 转移后仍只计一次；
    // 低于真实常驻量的预算必须继续被拒绝，不能把仍驻留的索引当已释放。
    valid = valid && upload && total > mesh && state.activeBytes == total + 32
        && !resources.SetCpuBudgetBytes(total + 32 - 1)
        && !resources.SetCpuBudgetBytes(mesh + 32);
    upload.reset();
    state = resources.GetResourceState();
    valid = valid && result.product->GetActualBytes() == total && state.activeBytes == total + 32;
    reader.reset();
    state = resources.GetResourceState();
    valid = valid && result.product->GetActualBytes() == total && state.activeBytes == total + 32
        && state.cacheBytes == 0 && state.pendingBytes == 0 && resources.SetCpuBudgetBytes(total + 32)
        && first->SetCachedActive(4, total, result.product.get()) && first->CompleteActiveBytes(4)
        && second->RestoreActiveBytes(3) && resources.GetResourceState().activeBytes == total;
    failures += GetCaseResult(valid,
        "Resident Iso indices stay booked once across shared views and active/retiring transfers; budgets below the resident total are rejected") ? 0 : 1;
    first.reset(); second.reset(); result.product.reset(); (void)resources.StartStop();
    failures += GetCaseResult(resources.GetResourceState().pendingBytes == 0
        && resources.GetResourceState().cacheBytes == 0,
        "Resident Iso product bookkeeping returns to zero after all channels and cache retire") ? 0 : 1;

    auto stopLane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator stopResources([stopLane](RenderLaneWork task) {return stopLane->Start(std::move(task));});
    auto channel = stopResources.CreateTaskChannel(RenderProductKind::IsoSurface);
    IsoSurfaceBuildResult stopped;
    RenderTaskRequest stopWork; stopWork.requestRevision = 1;
    stopWork.estimatedBytes = *IsoSurfaceProductBuilder::GetEstimatedBytes(request);
    stopWork.work = [&](RenderTaskToken token) {stopped = IsoSurfaceProductBuilder().BuildProduct(request, token);};
    valid = channel->StartTask(std::move(stopWork)) == RenderTaskAdmission::Accepted && stopLane->SendOne()
        && stopped.product && stopped.product->triangleIndices;
    if (valid) {
        const auto bytes = stopped.product->GetActualBytes();
        auto held = stopped.product->triangleIndices->TakeIndices();
        // 与共享上传的 point/normal keepAlive 一致：在途读者同时持有产品，
        // 未完成上传的常驻索引仍计入租约，直到读者与产品都退出。
        auto productKeep = stopped.product;
        valid = stopResources.SetIsoSurfaceProduct(request.key, stopped.product) && held && valid;
        stopped.product.reset(); channel.reset(); (void)stopResources.StartStop();
        valid = valid && stopResources.GetResourceState().pendingBytes == bytes;
        std::thread lastReader([held = std::move(held)]() mutable {held.reset();});
        lastReader.join();
        // 产品在owner线程释放；缓存与共享视图退出后租约归零。
        productKeep.reset();
        const auto finalState = stopResources.GetResourceState();
        valid = valid && finalState.activeBytes == 0 && finalState.pendingBytes == 0
            && finalState.runningBytes == 0 && finalState.cacheBytes == 0;
    }
    return failures + (GetCaseResult(valid,
        "Stop preserves an in-flight CPU upload reader and returns all bytes after its reader and product retire") ? 0 : 1);
}

int GetIsoIndexFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    const auto request = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0.0);
    const auto prepared = IsoSurfaceProductBuilder().BuildProduct(request, RenderTaskToken{});
    if (!prepared.product || !prepared.product->surface) {
        return GetCaseResult(false, "Iso index fixture builds a complete CPU product") ? 0 : 1;
    }
    const auto meshBytes = static_cast<std::uint64_t>(prepared.product->surface->GetActualMemorySize()) * 1024;
    std::vector<unsigned int> reference;
    vtkOpenGLIndexBufferObject::AppendTriangleIndexBuffer(reference,
        prepared.product->surface->GetPolys(), prepared.product->surface->GetPoints(), 0, nullptr, nullptr);
    auto preparedIndices = prepared.product->triangleIndices ? prepared.product->triangleIndices->TakeIndices() : nullptr;
    failures += GetCaseResult(!reference.empty()
        && preparedIndices && *preparedIndices == reference
        && prepared.product->triangleIndicesTime == prepared.product->surface->GetMeshMTime()
        && prepared.product->GetActualBytes() == meshBytes + preparedIndices->capacity() * sizeof(unsigned int),
        "Iso batches preserve VTK triangle order, unsigned index type and zero vertex offset with exact retained bytes") ? 0 : 1;
    auto repeatedIndices = prepared.product->triangleIndices->TakeIndices();
    // 两个活共享视图必须指向同一底层缓冲，而不是各次拷贝出的等值向量。
    const bool sharesStorage = preparedIndices.get() == repeatedIndices.get();
    preparedIndices.reset();
    failures += GetCaseResult(prepared.product->triangleIndices->GetHasIndices()
        && repeatedIndices && sharesStorage && *repeatedIndices == reference
        && prepared.product->GetActualBytes()
            == meshBytes + repeatedIndices->capacity() * sizeof(unsigned int),
        "An Iso CPU upload cache is reused by later first frames while its immutable mesh stays unchanged") ? 0 : 1;
    repeatedIndices.reset();

    auto budgetLane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator budgetResources([budgetLane](RenderLaneWork work) {return budgetLane->Start(std::move(work));});
    auto budgetChannel = budgetResources.CreateTaskChannel(RenderProductKind::IsoSurface);
    bool wasBudgetSet = false;
    IsoSurfaceBuildResult fallback;
    RenderTaskRequest limited; limited.requestRevision = 1;
    limited.estimatedBytes = *IsoSurfaceProductBuilder::GetEstimatedBytes(request);
    // 等 mesh 已按旧路径计费后启用恰好容纳它的限制，确定性拒绝可选缓存。
    limited.onNeeded = [&] {
        if (!wasBudgetSet && budgetChannel->GetState().stats.candidateBytes == meshBytes) {
            wasBudgetSet = budgetResources.SetCpuBudgetBytes(budgetResources.GetResourceState().runningBytes);
        }
        return true;
    };
    limited.work = [&](RenderTaskToken token) {fallback = IsoSurfaceProductBuilder().BuildProduct(request, token);};
    const auto admitted = budgetChannel->StartTask(std::move(limited));
    const bool wasSent = budgetLane->SendOne();
    failures += GetCaseResult(admitted == RenderTaskAdmission::Accepted && wasSent && wasBudgetSet
        && fallback.product && fallback.failureReason == RenderProductFailure::None
        && fallback.product->triangleIndicesTime == 0 && !fallback.product->triangleIndices
        && fallback.product->GetActualBytes() == meshBytes
        && budgetChannel->GetState().status == RenderProductStatus::Ready,
        "An insufficient optional Iso budget keeps the original mesh product successful") ? 0 : 1;

    auto cancelledLane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator cancelledResources([cancelledLane](RenderLaneWork work) {return cancelledLane->Start(std::move(work));});
    auto cancelledChannel = cancelledResources.CreateTaskChannel(RenderProductKind::IsoSurface);
    bool sawReservation = false;
    IsoSurfaceBuildResult cancelled;
    RenderTaskRequest cancelWork; cancelWork.requestRevision = 1;
    cancelWork.estimatedBytes = *IsoSurfaceProductBuilder::GetEstimatedBytes(request);
    cancelWork.onNeeded = [&] {
        sawReservation = cancelledChannel->GetState().stats.candidateBytes > meshBytes;
        return !sawReservation;
    };
    cancelWork.work = [&](RenderTaskToken token) {cancelled = IsoSurfaceProductBuilder().BuildProduct(request, token);};
    const auto cancelAdmission = cancelledChannel->StartTask(std::move(cancelWork));
    const bool wasCancelSent = cancelledLane->SendOne();
    const auto cancelState = cancelledResources.GetResourceState();
    failures += GetCaseResult(cancelAdmission == RenderTaskAdmission::Accepted && wasCancelSent && sawReservation
        && !cancelled.product && cancelled.failureReason == RenderProductFailure::Cancelled
        && cancelState.runningBytes == 0 && cancelState.pendingBytes == 0,
        "Cancellation after an Iso index reservation discards the private candidate and returns its bytes") ? 0 : 1;

    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1); window->SetSize(64, 64); window->SetMultiSamples(0); window->AddRenderer(renderer);
    auto capture = vtkSmartPointer<vtkWindowToImageFilter>::New();
    capture->SetInput(window); capture->ReadFrontBufferOff(); capture->SetInputBufferTypeToRGBA();
    const auto pixels = [&] {
        window->Render(); window->WaitForCompletion(); capture->Modified(); capture->Update();
        auto* values = capture->GetOutput()->GetPointData()->GetScalars();
        const auto* begin = static_cast<const unsigned char*>(values->GetVoidPointer(0));
        return std::vector<unsigned char>(begin, begin + values->GetNumberOfValues());
    };
    const auto checkRender = [&](const std::shared_ptr<const IsoSurfaceProduct>& product, const bool checkModes) {
        if (!product) return false;
        auto lane = std::make_shared<ManualRenderLane>();
        auto resources = std::make_shared<RenderResourceCoordinator>([lane](RenderLaneWork work) {return lane->Start(std::move(work));});
        auto services = std::make_shared<RenderStrategyServices>(); services->resources = resources;
        IsoSurfaceStrategy strategy(services);
        RenderParams params; params.isoQuality = VolumeQuality::Ultra; params.isoValue = 0.0;
        bool valid = resources->SetIsoSurfaceProduct(request.key, product)
            && strategy.SetRenderInputStamp(request.key.inputStamp)
            && strategy.SetVisualState(params, UpdateFlags::Quality | UpdateFlags::IsoValue)
            && strategy.SetInputData(image, nullptr) && strategy.SetProductCommit();
        auto* actor = vtkActor::SafeDownCast(strategy.GetMainProp());
        if (!actor) return false;
        auto optimized = vtkSmartPointer<vtkMapper>(actor->GetMapper());
        auto legacy = vtkSmartPointer<vtkOpenGLPolyDataMapper>::New();
        legacy->SetInputData(product->surface); legacy->ScalarVisibilityOff();
        legacy->SetVBOShiftScaleMethod(vtkOpenGLPolyDataMapper::DISABLE_SHIFT_SCALE);
        actor->GetProperty()->SetColor(.2, .7, .9);
        strategy.AttachRenderer(renderer);
        renderer->GetActiveCamera()->SetPosition(20, 18, 22);
        renderer->ResetCamera();
        const auto samePixels = [&](const char* stage) {
            // 原生 mapper 的首次上下文/光照初始化也可能产生末位变化；两边同样
            // 初始化一次，再要求各自连续两帧及两路径之间逐字节相等。
            actor->SetMapper(legacy); (void)pixels(); const auto expected = pixels(); const auto legacyRepeat = pixels();
            actor->SetMapper(optimized); (void)pixels(); const auto actual = pixels(); const auto optimizedRepeat = pixels();
            bool hasVisiblePixel = false;
            for (std::size_t index = 0; index + 3 < expected.size(); index += 4)
                hasVisiblePixel = hasVisiblePixel || expected[index] || expected[index + 1] || expected[index + 2];
            const bool same = hasVisiblePixel && !expected.empty() && actual == expected
                && legacyRepeat == expected && optimizedRepeat == actual;
            if (!same) {
                std::size_t different = 0;
                for (std::size_t index = 0; index < std::min(expected.size(), actual.size()); ++index)
                    if (expected[index] != actual[index]) ++different;
                std::cerr << "ISO_INDEX_PIXEL_DIFF stage=" << stage << " visible=" << hasVisiblePixel
                    << " expected_bytes=" << expected.size() << " actual_bytes=" << actual.size()
                    << " differing_bytes=" << different << " legacy_repeat_equal=" << (expected == legacyRepeat)
                    << " optimized_repeat_equal=" << (actual == optimizedRepeat)
                    << " actual_matches_legacy_repeat=" << (actual == legacyRepeat) << '\n';
                for (std::size_t index = 0, shown = 0; index < std::min(expected.size(), actual.size()) && shown < 8; ++index) {
                    if (expected[index] != actual[index]) {
                        std::cerr << "ISO_INDEX_PIXEL_VALUE offset=" << index << " expected=" << int(expected[index])
                            << " actual=" << int(actual[index]) << '\n';
                        ++shown;
                    }
                }
            }
            return same;
        };
        valid = samePixels("surface") && valid;
        const auto activeBytes = resources->GetResourceState().activeBytes;
        if (activeBytes != product->GetActualBytes())
            std::cerr << "ISO_INDEX_ADOPTED_BYTES actual=" << activeBytes << " expected=" << product->GetActualBytes() << '\n';
        valid = activeBytes == product->GetActualBytes() && valid;
        if (checkModes) {
            // 点选择会要求不同的IBO表示；返回普通绘制后仍须逐字节相同。
            // 产品actor默认不可拾取，此处只在夹具显式启用选择能力。
            actor->PickableOn();
            const auto selectedIds = [&](vtkMapper* mapper) {
                actor->SetMapper(mapper);
                auto selector = vtkSmartPointer<vtkOpenGLHardwareSelector>::New();
                selector->SetRenderer(renderer); selector->SetArea(0, 0, 63, 63);
                selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
                auto selection = vtkSmartPointer<vtkSelection>::Take(selector->Select());
                std::vector<vtkIdType> ids;
                if (selection) for (unsigned int node = 0; node < selection->GetNumberOfNodes(); ++node) {
                    auto* values = vtkIdTypeArray::SafeDownCast(selection->GetNode(node)->GetSelectionList());
                    if (values) for (vtkIdType index = 0; index < values->GetNumberOfValues(); ++index)
                        ids.push_back(values->GetValue(index));
                }
                std::sort(ids.begin(), ids.end()); return ids;
            };
            actor->GetProperty()->SetPointSize(3);
            const auto optimizedIds = selectedIds(optimized);
            const auto legacyIds = selectedIds(legacy);
            if (legacyIds.empty() || optimizedIds != legacyIds)
                std::cerr << "ISO_INDEX_SELECTION legacy_ids=" << legacyIds.size() << " prepared_ids=" << optimizedIds.size()
                    << " equal=" << (optimizedIds == legacyIds) << '\n';
            valid = !legacyIds.empty() && optimizedIds == legacyIds && samePixels("selector-return") && valid;
            actor->PickableOff();
            actor->GetProperty()->SetRepresentationToPoints(); valid = samePixels("points") && valid;
            actor->GetProperty()->SetRepresentationToWireframe(); valid = samePixels("wireframe") && valid;
            actor->GetProperty()->SetRepresentationToSurface();
            actor->GetProperty()->EdgeVisibilityOn(); valid = samePixels("edges") && valid;
            actor->GetProperty()->EdgeVisibilityOff();
            actor->GetProperty()->VertexVisibilityOn(); valid = samePixels("vertices") && valid;
            actor->GetProperty()->VertexVisibilityOff(); valid = samePixels("surface-return") && valid;
            // GPU 资源被释放后，同一不可变 CPU 产品必须重新上传，不能沿用旧 handle。
            optimized->ReleaseGraphicsResources(window); valid = samePixels("resource-reset") && valid;
            params.isoQuality = VolumeQuality::Low;
            valid = strategy.SetVisualState(params, UpdateFlags::Quality) && lane->SendOne()
                && strategy.SetProductCommit() && valid;
            (void)pixels(); // Low/Ultra索引均随产品缓存常驻。
            auto* lowInput = vtkPolyDataMapper::SafeDownCast(optimized)->GetInput();
            vtkPoints* const lowPoints = lowInput ? lowInput->GetPoints() : nullptr;
            vtkCellArray* const lowPolys = lowInput ? lowInput->GetPolys() : nullptr;
            const vtkIdType lowPointCount = lowInput ? lowInput->GetNumberOfPoints() : 0;
            const vtkIdType lowCellCount = lowInput ? lowInput->GetNumberOfCells() : 0;
            const auto beforeReturn = lane->GetStartCount();
            const auto buildsBeforeReturn = resources->GetResourceState().productBuildCount;
            params.isoQuality = VolumeQuality::Ultra;
            const bool accepted = strategy.SetVisualState(params, UpdateFlags::Quality);
            // 常驻索引命中产品缓存立即提交，不启动后台重装配，也不遗留pending。
            valid = accepted && strategy.GetTransitionState().status == RenderProductStatus::Active
                && lane->GetStartCount() == beforeReturn
                && strategy.SetProductCommit()
                && SameIsoDisplayContent(vtkPolyDataMapper::SafeDownCast(optimized)->GetInput(), product->surface.GetPointer())
                && resources->GetResourceState().productBuildCount == buildsBeforeReturn
                && product->triangleIndices->GetHasIndices()
                && resources->GetResourceState().pendingBytes == 0 && valid;
            valid = samePixels("quality-return") && valid;
            params.isoQuality = VolumeQuality::Low;
            const auto startsBeforeLowReturn = lane->GetStartCount();
            // 第二次切回已缓存的 Low 同样是缓存命中契约：不得要求任务队列非空。
            // 显示对象必须重新指向同一 Low 产品的点/面数组（身份，不是等值快照）。
            valid = strategy.SetVisualState(params, UpdateFlags::Quality)
                && strategy.GetTransitionState().status == RenderProductStatus::Active
                && lane->GetStartCount() == startsBeforeLowReturn
                && strategy.SetProductCommit()
                && vtkPolyDataMapper::SafeDownCast(optimized)->GetInput()
                && vtkPolyDataMapper::SafeDownCast(optimized)->GetInput()->GetPoints() == lowPoints
                && vtkPolyDataMapper::SafeDownCast(optimized)->GetInput()->GetPolys() == lowPolys
                && vtkPolyDataMapper::SafeDownCast(optimized)->GetInput()->GetNumberOfPoints() == lowPointCount
                && vtkPolyDataMapper::SafeDownCast(optimized)->GetInput()->GetNumberOfCells() == lowCellCount
                && resources->GetResourceState().pendingBytes == 0 && valid;
            (void)pixels();
            const auto used = resources->GetResourceState();
            const auto startsBeforeBudgetReuse = lane->GetStartCount();
            // 既有常驻产品缓存在紧预算下仍可直接采用，不触发重装配或新任务。
            params.isoQuality = VolumeQuality::Ultra;
            valid = resources->SetCpuBudgetBytes(used.activeBytes + used.cacheBytes + used.pendingBytes + used.runningBytes)
                && strategy.SetVisualState(params, UpdateFlags::Quality)
                && strategy.GetTransitionState().status == RenderProductStatus::Active
                && lane->GetStartCount() == startsBeforeBudgetReuse
                && SameIsoDisplayContent(vtkPolyDataMapper::SafeDownCast(optimized)->GetInput(), product->surface.GetPointer()) && valid;
            valid = samePixels("quality-budget-reuse") && resources->GetResourceState().pendingBytes == 0 && valid;
        }
        strategy.DetachRenderer(renderer);
        legacy->ReleaseGraphicsResources(window); optimized->ReleaseGraphicsResources(window);
        return valid;
    };
    const auto renderProduct = IsoSurfaceProductBuilder().BuildProduct(request, RenderTaskToken{});
    failures += GetCaseResult(checkRender(renderProduct.product, true)
        && renderProduct.product->triangleIndices
        && renderProduct.product->GetActualBytes()
            == meshBytes + renderProduct.product->triangleIndices->GetExpectedBytes(),
        "Retained Iso indices stay resident for cache reuse; quality reuse, budget, points, selection and resource-reset paths match legacy RGBA exactly") ? 0 : 1;
    failures += GetCaseResult(checkRender(fallback.product, false),
        "Optional Iso budget fallback renders exactly the same nonempty RGBA as the original mapper") ? 0 : 1;

    auto changed = vtkSmartPointer<vtkPolyData>::New(); changed->DeepCopy(prepared.product->surface);
    auto fewerCells = vtkSmartPointer<vtkCellArray>::New();
    auto* originalCells = changed->GetPolys();
    for (vtkIdType cell = 0; cell < originalCells->GetNumberOfCells(); cell += 4) {
        vtkIdType count = 0; const vtkIdType* ids = nullptr;
        originalCells->GetCellAtId(cell, count, ids); fewerCells->InsertNextCell(count, ids);
    }
    changed->SetPolys(fewerCells);
    const auto makeProduct = [&](vtkPolyData* surface, vtkMTimeType indexTime, std::vector<unsigned int> indices) {
        auto product = std::make_shared<IsoSurfaceProduct>();
        product->inputUse = prepared.product->inputUse; product->requestRevision = prepared.product->requestRevision;
        product->inputStamp = prepared.product->inputStamp; product->requestedQuality = prepared.product->requestedQuality;
        product->inputDimensions = prepared.product->inputDimensions; product->isoValue = prepared.product->isoValue;
        product->surface = surface; product->meshBytes = static_cast<std::uint64_t>(surface->GetActualMemorySize()) * 1024;
        product->triangleIndicesTime = indexTime;
        product->triangleIndices = std::make_unique<IsoSurfaceIndexCache>(std::move(indices));
        return product;
    };
    // P1 关键回归：同一 key 产品的两个“新mapper首帧”都必须走同步 prepared。
    // 空索引哨兵把两条路径在输出上分开：prepared 把三角索引数置 0（画面为空），
    // Superclass::BuildIBO 会从同一表面装配出可见几何。两次独立新策略/新mapper
    // 首帧都为空，才证明复用同一常驻索引，而不是第二个 mapper 回退原生装配。
    // 覆盖边界：仅同步 prepared 分支的第一/第二个新 mapper 首帧；共享上传
    // provider 路径与 3×10 计时由后续受控窗口覆盖，本断言不声称覆盖它们。
    {
        const auto emptyIndexProduct = makeProduct(
            prepared.product->surface, prepared.product->triangleIndicesTime,
            std::vector<unsigned int>{});
        const auto hasVisiblePixel = [](const std::vector<unsigned char>& values) {
            for (std::size_t index = 0; index + 3 < values.size(); index += 4)
                if (values[index] || values[index + 1] || values[index + 2]) return true;
            return false;
        };
        // 首帧采样：每次显式 Render 一次后关闭 filter 的 ShouldRerender，
        // 避免 vtkWindowToImageFilter 在 RequestData 内再渲染并读回第二帧。
        auto firstFrameCapture = vtkSmartPointer<vtkWindowToImageFilter>::New();
        firstFrameCapture->SetInput(window);
        firstFrameCapture->ReadFrontBufferOff();
        firstFrameCapture->SetInputBufferTypeToRGBA();
        firstFrameCapture->ShouldRerenderOff();
        const auto firstFramePixels = [&] {
            firstFrameCapture->Modified();
            firstFrameCapture->Update();
            auto* values = firstFrameCapture->GetOutput()->GetPointData()->GetScalars();
            const auto* begin = static_cast<const unsigned char*>(values->GetVoidPointer(0));
            return std::vector<unsigned char>(begin, begin + values->GetNumberOfValues());
        };
        const auto firstMapperFrame = [&](const char* stage) {
            auto lane = std::make_shared<ManualRenderLane>();
            auto resources = std::make_shared<RenderResourceCoordinator>(
                [lane](RenderLaneWork work) {return lane->Start(std::move(work));});
            auto services = std::make_shared<RenderStrategyServices>();
            services->resources = resources;
            IsoSurfaceStrategy strategy(services);
            RenderParams params; params.isoQuality = VolumeQuality::Ultra; params.isoValue = 0.0;
            bool valid = resources->SetIsoSurfaceProduct(request.key, emptyIndexProduct)
                && strategy.SetRenderInputStamp(request.key.inputStamp)
                && strategy.SetVisualState(params, UpdateFlags::Quality | UpdateFlags::IsoValue)
                && strategy.SetInputData(image, nullptr) && strategy.SetProductCommit();
            auto* actor = vtkActor::SafeDownCast(strategy.GetMainProp());
            if (!actor) return false;
            actor->GetProperty()->SetColor(.2, .7, .9);
            strategy.AttachRenderer(renderer);
            renderer->GetActiveCamera()->SetPosition(20, 18, 22);
            renderer->ResetCamera();
            window->Render();
            window->WaitForCompletion();
            const auto preparedPixels = firstFramePixels();
            auto legacy = vtkSmartPointer<vtkOpenGLPolyDataMapper>::New();
            legacy->SetInputData(emptyIndexProduct->surface);
            legacy->ScalarVisibilityOff();
            legacy->SetVBOShiftScaleMethod(vtkOpenGLPolyDataMapper::DISABLE_SHIFT_SCALE);
            actor->SetMapper(legacy);
            // 原生 mapper 首次上下文/光照初始化可能产生末位变化；先暖一帧再采样。
            window->Render(); window->WaitForCompletion();
            window->Render(); window->WaitForCompletion();
            const auto legacyPixels = firstFramePixels();
            const bool legacyVisible = hasVisiblePixel(legacyPixels);
            const bool preparedEmpty = !hasVisiblePixel(preparedPixels);
            if (!legacyVisible || !preparedEmpty)
                std::cerr << "ISO_INDEX_MAPPER_PATH stage=" << stage
                    << " legacy_visible=" << legacyVisible
                    << " prepared_empty=" << preparedEmpty << '\n';
            strategy.DetachRenderer(renderer);
            return valid && legacyVisible && preparedEmpty;
        };
        const bool firstMapper = firstMapperFrame("first");
        const bool secondMapper = firstMapperFrame("second");
        failures += GetCaseResult(firstMapper && secondMapper,
            "Two new mappers on one cached product both take the prepared IBO path instead of Superclass assembly") ? 0 : 1;
    }
    auto stale = makeProduct(changed, prepared.product->triangleIndicesTime, reference);
    failures += GetCaseResult(stale->triangleIndicesTime != changed->GetMeshMTime()
        && checkRender(stale, false),
        "Changed private Iso topology invalidates prepared indices and preserves legacy RGBA") ? 0 : 1;

    for (int variant = 0; variant < 4; ++variant) {
        auto mixed = vtkSmartPointer<vtkPolyData>::New();
        auto points = vtkSmartPointer<vtkPoints>::New();
        for (const auto& point : std::array<std::array<double, 3>, 8>{{
            {{-1,-1,0}},{{1,-1,0}},{{-1,1,0}},{{1,1,0}},
            {{2,-.8,0}},{{3,-.8,0}},{{2,.8,0}},{{3,.8,0}}}})
            points->InsertNextPoint(point.data());
        mixed->SetPoints(points);
        auto polys = vtkSmartPointer<vtkCellArray>::New();
        const vtkIdType triangle[]{0,1,2}; polys->InsertNextCell(3, triangle); mixed->SetPolys(polys);
        if (variant == 0 || variant == 3) {
            auto verts = vtkSmartPointer<vtkCellArray>::New(); const vtkIdType vertex[]{3};
            verts->InsertNextCell(1, vertex); mixed->SetVerts(verts);
        }
        if (variant == 1 || variant == 3) {
            auto lines = vtkSmartPointer<vtkCellArray>::New(); const vtkIdType line[]{1,3};
            lines->InsertNextCell(2, line); mixed->SetLines(lines);
        }
        if (variant == 2 || variant == 3) {
            auto strips = vtkSmartPointer<vtkCellArray>::New(); const vtkIdType strip[]{4,5,6,7};
            strips->InsertNextCell(4, strip); mixed->SetStrips(strips);
        }
        mixed->ComputeCellsBounds();
        auto mixedProduct = makeProduct(mixed, mixed->GetMeshMTime(), {0,1,2});
        failures += GetCaseResult(checkRender(mixedProduct, false),
            "Mixed vertices/lines/triangle strips bypass the triangle-only fast path and preserve legacy RGBA") ? 0 : 1;
    }

    auto leaseLane = std::make_shared<ManualRenderLane>();
    auto leaseResources = std::make_shared<RenderResourceCoordinator>([leaseLane](RenderLaneWork work) {return leaseLane->Start(std::move(work));});
    auto leaseServices = std::make_shared<RenderStrategyServices>(); leaseServices->resources = leaseResources;
    auto strategy = std::make_unique<IsoSurfaceStrategy>(leaseServices);
    RenderParams params; params.isoQuality = VolumeQuality::Ultra; params.isoValue = 0.0;
    bool validLease = strategy->SetRenderInputStamp(request.key.inputStamp)
        && strategy->SetVisualState(params, UpdateFlags::Quality | UpdateFlags::IsoValue)
        && strategy->SetInputData(image, nullptr) && leaseLane->SendOne() && strategy->SetProductCommit();
    auto retained = leaseResources->GetIsoSurfaceProduct(request.key);
    std::weak_ptr<const IsoSurfaceProduct> weakProduct = retained;
    const auto retainedBytes = retained ? retained->GetActualBytes() : 0;
    auto retainedActor = vtkSmartPointer<vtkActor>(vtkActor::SafeDownCast(strategy->GetMainProp()));
    retained.reset(); strategy.reset();
    (void)leaseResources->StartStop();
    const auto beforeRelease = leaseResources->GetResourceState();
    validLease = validLease && !weakProduct.expired() && beforeRelease.pendingBytes == retainedBytes;
    retainedActor = nullptr;
    const auto afterRelease = leaseResources->GetResourceState();
    failures += GetCaseResult(validLease && weakProduct.expired() && afterRelease.pendingBytes == 0
        && afterRelease.activeBytes == 0 && afterRelease.runningBytes == 0 && afterRelease.cacheBytes == 0,
        "An externally retained Iso actor owns its CPU indices until the final mapper reader releases them") ? 0 : 1;
    return failures + GetIsoIndexReleaseFailCount() + GetIsoIndexProfileFailCount();
}

int GetVolumeBuilderFailCount()
{
    int failureCount = 0;
    auto image = BuildIsoImage();
    auto mask = vtkSmartPointer<vtkImageData>::New();
    mask->CopyStructure(image);
    mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    std::fill_n(
        static_cast<unsigned char*>(mask->GetScalarPointer()),
        mask->GetNumberOfPoints(),
        static_cast<unsigned char>(255));
    mask->GetPointData()->GetScalars()->Modified();
    mask->Modified();

    const auto lowResult = VolumeLodProductBuilder().BuildProduct(
        GetVolumeRequest(
            image, mask, 1, VolumeQuality::Low,
            { 3, 3, 3 }, false),
        RenderTaskToken{});
    auto volumeMapper = vtkSmartPointer<vtkGPUVolumeRayCastMapper>::New();
    if (lowResult.product) {
        volumeMapper->SetInputData(lowResult.product->volume);
    }
    int lowDimensions[3] = {};
    if (lowResult.product && lowResult.product->volume) {
        lowResult.product->volume->GetDimensions(lowDimensions);
    }
    failureCount += GetCaseResult(
        lowResult.failureReason == RenderProductFailure::None
            && lowResult.product
            && lowResult.product->volume
            && lowResult.product->mask
            && std::equal(
                lowDimensions, lowDimensions + 3,
                std::array<int, 3>{ 3, 3, 3 }.begin())
            && lowResult.product->volume != image
            && lowResult.product->mask != mask
            && lowResult.product->actualBytes
                >= static_cast<std::uint64_t>(
                    lowResult.product->volume->GetActualMemorySize())
                    * 1024ULL
            && vtkTrivialProducer::SafeDownCast(
                volumeMapper->GetInputAlgorithm()),
        "Volume builder materializes disconnected scalar and mask products")
        ? 0 : 1;

    const auto nativeResult = VolumeLodProductBuilder().BuildProduct(
        GetVolumeRequest(
            image, nullptr, 2, VolumeQuality::Ultra,
            { 12, 12, 12 }, false),
        RenderTaskToken{});
    const auto denoiseResult = VolumeLodProductBuilder().BuildProduct(
        GetVolumeRequest(
            image, nullptr, 3, VolumeQuality::Ultra,
            { 12, 12, 12 }, true),
        RenderTaskToken{});
    failureCount += GetCaseResult(
        nativeResult.product
            && nativeResult.product->volume != image
            && nativeResult.product->volume->GetScalarPointer() == image->GetScalarPointer()
            && nativeResult.product->volume->GetPointData()->GetScalars() != image->GetPointData()->GetScalars()
            && denoiseResult.product
            && denoiseResult.product->volume
            && denoiseResult.product->volume != image
            && denoiseResult.product->volume->GetNumberOfPoints()
                == image->GetNumberOfPoints(),
        "Volume Ultra shares native storage through private scalar metadata when denoise is disabled")
        ? 0 : 1;

    auto invalidMask = vtkSmartPointer<vtkImageData>::New();
    invalidMask->SetDimensions(2, 2, 2);
    invalidMask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    const auto invalidResult = VolumeLodProductBuilder().BuildProduct(
        GetVolumeRequest(
            image, invalidMask, 4, VolumeQuality::High,
            { 6, 6, 6 }, false),
        RenderTaskToken{});
    failureCount += GetCaseResult(
        invalidResult.failureReason
            == RenderProductFailure::InvalidInput
            && !invalidResult.product,
        "Volume builder rejects invalid mask geometry without a partial product")
        ? 0 : 1;
    return failureCount;
}

int GetVolumeRangeFailCount()
{
    int failures = 0;
    auto soaImage = vtkSmartPointer<vtkImageData>::New(); soaImage->SetDimensions(4, 2, 2);
    auto soa = vtkSmartPointer<SoaRangeReadProbe>::New();
    soa->SetNumberOfComponents(3); soa->SetNumberOfTuples(16);
    for (vtkIdType tuple = 0; tuple < 16; ++tuple)
        for (int component = 0; component < 3; ++component)
            soa->SetTypedComponent(tuple, component, static_cast<float>(tuple + component * 100));
    soaImage->GetPointData()->SetScalars(soa); SoaRangeReadProbe::voidPointerCalls = 0;
    const auto soaResult = VolumeLodProductBuilder().BuildProduct(
        GetVolumeRequest(soaImage, nullptr, 1, VolumeQuality::Ultra, {4, 2, 2}, false), RenderTaskToken{});
    failures += GetCaseResult(soaResult.product && soaResult.product->volume == soaImage
        && SoaRangeReadProbe::voidPointerCalls == 0 && soa->GetTypedComponent(15, 2) == 215
        && !soa->GetInformation()->Has(vtkAbstractArray::PER_FINITE_COMPONENT()),
        "Native multi-component SOA skips optional range materialization and preserves the original successful path") ? 0 : 1;
    for (const int type : {VTK_FLOAT, VTK_DOUBLE, VTK_UNSIGNED_CHAR, VTK_SHORT, VTK_UNSIGNED_LONG_LONG}) {
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(4, 2, 2);
        image->AllocateScalars(type, 3);
        auto* source = image->GetPointData()->GetScalars();
        for (vtkIdType tuple = 0; tuple < source->GetNumberOfTuples(); ++tuple) {
            source->SetComponent(tuple, 0, tuple +
                (type == VTK_UNSIGNED_CHAR || type == VTK_UNSIGNED_LONG_LONG ? 0.0 : -7.0));
            source->SetComponent(tuple, 1, tuple * 3.0);
            source->SetComponent(tuple, 2, 42.0);
        }
        if (type == VTK_FLOAT || type == VTK_DOUBLE) {
            source->SetComponent(0, 0, std::numeric_limits<double>::quiet_NaN());
            source->SetComponent(1, 0, -std::numeric_limits<double>::infinity());
            source->SetComponent(2, 0, std::numeric_limits<double>::infinity());
            for (vtkIdType tuple = 0; tuple < source->GetNumberOfTuples(); ++tuple) {
                source->SetComponent(tuple, 1, std::numeric_limits<double>::quiet_NaN());
                source->SetComponent(tuple, 2, tuple % 2 ? std::numeric_limits<double>::infinity()
                    : -std::numeric_limits<double>::infinity());
            }
        }
        source->Modified();
        auto reference = vtkSmartPointer<vtkDataArray>::Take(source->NewInstance());
        reference->DeepCopy(source);
        const auto sourceTime = source->GetMTime();
        const auto result = VolumeLodProductBuilder().BuildProduct(
            GetVolumeRequest(image, nullptr, 1, VolumeQuality::Ultra, {4, 2, 2}, false), RenderTaskToken{});
        auto* prepared = result.product ? result.product->volume->GetPointData()->GetScalars() : nullptr;
        bool valid = prepared && prepared != source && prepared->GetVoidPointer(0) == source->GetVoidPointer(0)
            && source->GetMTime() == sourceTime
            && !source->GetInformation()->Has(vtkAbstractArray::PER_FINITE_COMPONENT())
            && prepared->GetInformation()->Has(vtkAbstractArray::PER_COMPONENT())
            && prepared->GetInformation()->Has(vtkAbstractArray::PER_FINITE_COMPONENT());
        for (int component = 0; component < 3 && prepared; ++component) {
            double expected[2]{}, actual[2]{};
            reference->GetRange(expected, component); prepared->GetRange(actual, component);
            valid = std::equal(expected, expected + 2, actual) && valid;
            reference->GetFiniteRange(expected, component); prepared->GetFiniteRange(actual, component);
            valid = std::equal(expected, expected + 2, actual) && valid;
        }
        failures += GetCaseResult(valid,
            "Volume scalar candidates retain VTK ordinary/finite component semantics without changing published metadata") ? 0 : 1;
        if (prepared) {
            prepared->Modified();
            failures += GetCaseResult(!prepared->GetInformation()->Has(vtkAbstractArray::PER_COMPONENT())
                && !prepared->GetInformation()->Has(vtkAbstractArray::PER_FINITE_COMPONENT()),
                "VTK Modified invalidates both prepared component range caches") ? 0 : 1;
        }
    }
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(128, 128, 32);
    image->AllocateScalars(VTK_FLOAT, 1);
    image->GetPointData()->GetScalars()->Fill(3.0);
    auto request = GetVolumeRequest(image, nullptr, 1, VolumeQuality::Ultra, {128, 128, 32}, false);
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources([lane](RenderLaneWork work) {return lane->Start(std::move(work));});
    auto channel = resources.CreateTaskChannel(RenderProductKind::VolumeLod);
    int checks = 0;
    VolumeLodBuildResult cancelled;
    RenderTaskRequest work; work.requestRevision = 1;
    // 在已进入构建后的协作检查点撤销需要者，不用 sleep 猜线程交错。
    work.onNeeded = [&] {return ++checks < 7;};
    work.work = [&](RenderTaskToken token) {cancelled = VolumeLodProductBuilder().BuildProduct(request, token);};
    const auto accepted = channel->StartTask(std::move(work));
    const auto sent = lane->SendOne();
    failures += GetCaseResult(accepted == RenderTaskAdmission::Accepted && sent && checks >= 7
        && !cancelled.product && cancelled.failureReason == RenderProductFailure::Cancelled
        && !image->GetPointData()->GetScalars()->GetInformation()->Has(vtkAbstractArray::PER_FINITE_COMPONENT()),
        "Cancellation during scalar preparation discards private range metadata and keeps the published input") ? 0 : 1;

    auto fallbackImage = vtkSmartPointer<vtkImageData>::New();
    fallbackImage->SetDimensions(32, 32, 32);
    auto fallbackValues = vtkSmartPointer<RangeReadProbe>::New();
    fallbackValues->SetNumberOfTuples(32 * 32 * 32);
    fallbackValues->Fill(128.0);
    fallbackImage->GetPointData()->SetScalars(fallbackValues);
    RangeReadProbe::shouldThrow = true;
    auto fallback = VolumeLodProductBuilder().BuildProduct(
        GetVolumeRequest(fallbackImage, nullptr, 2, VolumeQuality::Ultra, {32, 32, 32}, false), RenderTaskToken{});
    const bool wasFallback = !RangeReadProbe::shouldThrow && fallback.product
        && fallback.failureReason == RenderProductFailure::None
        && !fallback.product->volume->GetPointData()->GetScalars()->GetInformation()
            ->Has(vtkAbstractArray::PER_FINITE_COMPONENT());
    RangeReadProbe::shouldThrow = false;
    bool isRendered = false;
    if (fallback.product) {
        auto renderer = vtkSmartPointer<vtkRenderer>::New();
        auto window = vtkSmartPointer<vtkRenderWindow>::New();
        window->SetOffScreenRendering(1); window->SetSize(32, 32); window->AddRenderer(renderer);
        auto mapper = vtkSmartPointer<vtkGPUVolumeRayCastMapper>::New();
        mapper->SetUseJittering(false);
        auto volume = vtkSmartPointer<vtkVolume>::New(); volume->SetMapper(mapper);
        auto color = vtkSmartPointer<vtkColorTransferFunction>::New();
        color->AddRGBPoint(0, .8, .4, .2); color->AddRGBPoint(255, .8, .4, .2);
        auto opacity = vtkSmartPointer<vtkPiecewiseFunction>::New();
        opacity->AddPoint(0, 0); opacity->AddPoint(255, 1);
        volume->GetProperty()->SetColor(color); volume->GetProperty()->SetScalarOpacity(opacity);
        renderer->AddVolume(volume); mapper->SetInputData(fallbackImage); renderer->ResetCamera();
        auto capture = vtkSmartPointer<vtkWindowToImageFilter>::New(); capture->SetInput(window);
        capture->ReadFrontBufferOff(); capture->SetInputBufferTypeToRGBA();
        window->Render(); window->WaitForCompletion(); capture->Update();
        auto* pixels = capture->GetOutput()->GetPointData()->GetScalars();
        const auto pixelBytes = static_cast<std::size_t>(pixels->GetNumberOfValues());
        const auto* before = static_cast<const unsigned char*>(pixels->GetVoidPointer(0));
        const std::vector<unsigned char> expected(before, before + pixelBytes);
        mapper->ReleaseGraphicsResources(window);
        mapper->SetInputData(fallback.product->volume);
        window->Render(); window->WaitForCompletion(); capture->Modified(); capture->Update();
        pixels = capture->GetOutput()->GetPointData()->GetScalars();
        double range[2]{}; fallback.product->volume->GetPointData()->GetScalars()->GetFiniteRange(range, 0);
        isRendered = range[0] == 128 && range[1] == 128
            && pixels->GetNumberOfValues() == static_cast<vtkIdType>(expected.size())
            && std::equal(expected.begin(), expected.end(), static_cast<unsigned char*>(pixels->GetVoidPointer(0)));
        renderer->RemoveVolume(volume); mapper->ReleaseGraphicsResources(window);
    }
    failures += GetCaseResult(wasFallback && isRendered,
        "Unavailable optional range cache uses the original owner path and renders identical pixels without rejecting display") ? 0 : 1;
    vtkWeakPointer<vtkDataArray> borrowed = fallbackValues;
    fallbackImage = nullptr; fallbackValues = nullptr;
    const bool hasOwner = borrowed.GetPointer() != nullptr;
    fallback.product.reset();
    failures += GetCaseResult(hasOwner && !borrowed.GetPointer(),
        "Native scalar storage stays owned until the last private candidate is released") ? 0 : 1;
    return failures;
}

int GetVolumeStrategyTaskFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams initialParams;
    initialParams.volumeQuality = VolumeQuality::Auto;
    const bool isInitialQualitySet = strategy.SetVisualState(
        initialParams, UpdateFlags::Quality);
    auto image = BuildIsoImage();
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isInitialSent = lane->SendOne();
    const bool isInitialCommitted = strategy.SetProductCommit();
    const auto initialActive = strategy.GetTransitionState();
    const auto buildCountBeforeLow = strategy.GetResampleBuildCount();
    auto* volume = vtkVolume::SafeDownCast(strategy.GetMainProp());
    auto* mapper = volume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
        : nullptr;
    vtkImageData* oldInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;

    RenderParams params;
    params.volumeQuality = VolumeQuality::Low;
    const bool isLowAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const auto lowState = strategy.GetTransitionState();
    const bool isOldPreserved = mapper && mapper->GetInput() == oldInput;
    // 精确证明 Low 切挡复用的是首帧 0.25 预览产品：缓存命中、同尺寸、
    // 同 activeBytes、同 mapper 输入身份，且没有新增 resample build。
    const bool isLowCacheReuse =
        lowState.status == RenderProductStatus::Active
        && lowState.stats.isCacheHit
        && lowState.requestedQuality == VolumeQuality::Low
        && lowState.appliedQuality == VolumeQuality::Low
        && lowState.stats.activeRevision != 0
        && lowState.stats.activeRevision
            == lowState.stats.requestRevision
        && lowState.stats.resolvedDimensions
            == std::array<int, 3>{ 3, 3, 3 }
        && lowState.stats.activeBytes
            == initialActive.stats.activeBytes
        && strategy.GetResampleBuildCount() == buildCountBeforeLow
        && isOldPreserved;
    params.volumeQuality = VolumeQuality::Ultra;
    const bool isUltraAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    // 高于预览尺寸的挡位仍必须走异步 Preparing，不能被同步缓存吞掉。
    const bool isUltraPreparing =
        strategy.GetTransitionState().status
            == RenderProductStatus::Preparing;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isOldSent = lane->SendOne();
    const bool isLatestStarted = resources->SendTasks();
    const bool isLatestSent = lane->SendOne();
    const bool isCommitted = strategy.SetProductCommit();
    strategy.SetFirstRenderDuration(19);
    const auto active = strategy.GetTransitionState();
    int activeDimensions[3] = {};
    auto* activeInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (activeInput) {
        activeInput->GetDimensions(activeDimensions);
    }
    failureCount += GetCaseResult(
        isInitialQualitySet && isStampSet && isInputSet
            && isInitialSent && isInitialCommitted && oldInput
            && isLowAccepted && isUltraAccepted && isHighAccepted
            && isLowCacheReuse && isUltraPreparing
            && isOldSent && isLatestStarted && isLatestSent
            && isCommitted && mapper && mapper->GetInput() != oldInput
            && std::equal(
                activeDimensions, activeDimensions + 3,
                std::array<int, 3>{ 6, 6, 6 }.begin())
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::High
            && active.appliedQuality == VolumeQuality::High
            && active.stats.gpuReleaseUs > 0
            && active.stats.cpuBindUs > 0 && active.stats.gpuUploadUs == 0
            && active.stats.firstRenderUs == 19,
        "Volume Low to Ultra to High commits only the latest CPU product")
        ? 0 : 1;

    const auto buildCount = strategy.GetResampleBuildCount();
    const auto updateCount = strategy.GetResampleUpdateCount();
    params.isInteracting = true;
    const bool isPreviewSet = strategy.SetVisualState(
        params, UpdateFlags::RenderRate);
    params.isInteracting = false;
    const bool isStillSet = strategy.SetVisualState(
        params, UpdateFlags::RenderRate);
    failureCount += GetCaseResult(
        isPreviewSet && isStillSet
            && strategy.GetResampleBuildCount() == buildCount
            && strategy.GetResampleUpdateCount() == updateCount
            && mapper->GetInput() != oldInput,
        "Explicit Volume interaction phase changes sampling without CPU rebuild")
        ? 0 : 1;
    (void)resources->StartStop();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

int GetVolumePreviewQualitySwitchFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams params;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    auto image = BuildIsoImage();
    // 首次输入进入方案 3：0.25 预览档提交，applied 槽仍保持原值。
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isPreviewBuilt = lane->SendOne();
    const bool isPreviewCommitted = strategy.SetProductCommit();
    auto* volume = vtkVolume::SafeDownCast(strategy.GetMainProp());
    auto* mapper = volume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
        : nullptr;
    const auto preview = strategy.GetTransitionState();
    int previewDimensions[3] = {};
    auto* previewInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (previewInput) previewInput->GetDimensions(previewDimensions);
    strategy.SetFirstRenderDuration(7);
    // 预览首帧后发起 0.5 目标挡升级，先让升级产品保持 pending。
    const bool isUpgradeQueued = strategy.SetProductCommit();
    // 升级未提交前切到 Ultra：旧升挡 completion 必须作废，
    // 不能以旧 requestedQuality 覆盖新挡位。
    params.volumeQuality = VolumeQuality::Ultra;
    const bool isUltraSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isOldSent = lane->SendOne();
    const bool isLatestStarted = resources->SendTasks();
    const bool isLatestSent = lane->SendOne();
    const bool isCommitted = strategy.SetProductCommit();
    const auto active = strategy.GetTransitionState();
    int activeDimensions[3] = {};
    auto* activeInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (activeInput) activeInput->GetDimensions(activeDimensions);
    failureCount += GetCaseResult(
        isHighSet && isStampSet && isInputSet
            && isPreviewBuilt && isPreviewCommitted
            && preview.status == RenderProductStatus::Active
            && preview.requestedQuality == VolumeQuality::High
            && preview.appliedQuality == VolumeQuality::Auto
            && std::equal(
                previewDimensions, previewDimensions + 3,
                std::array<int, 3>{ 3, 3, 3 }.begin())
            && isUpgradeQueued && isUltraSet
            && isOldSent && isLatestStarted && isLatestSent
            && isCommitted
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::Ultra
            && active.appliedQuality == VolumeQuality::Ultra
            && std::equal(
                activeDimensions, activeDimensions + 3,
                std::array<int, 3>{ 12, 12, 12 }.begin()),
        "Volume preview upgrade is discarded when quality changes before promote")
        ? 0 : 1;
    (void)resources->StartStop();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

int GetVolumePreviewQualityFailureRollbackFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams params;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    auto image = BuildIsoImage();
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isPreviewBuilt = lane->SendOne();
    const bool isPreviewCommitted = strategy.SetProductCommit();
    strategy.SetFirstRenderDuration(7);
    // 通道拒绝任务：新挡 StartProduct 失败，必须回滚到仍可升级的预览态。
    lane->SetAccepting(false);
    params.volumeQuality = VolumeQuality::Ultra;
    const bool isUltraRejected = !strategy.SetVisualState(
        params, UpdateFlags::Quality);
    lane->SetAccepting(true);
    const bool isUpgradeQueued = strategy.SetProductCommit();
    const bool isUpgradeBuilt = lane->SendOne();
    const bool isCommitted = strategy.SetProductCommit();
    const auto active = strategy.GetTransitionState();
    auto* volume = vtkVolume::SafeDownCast(strategy.GetMainProp());
    auto* mapper = volume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
        : nullptr;
    int activeDimensions[3] = {};
    auto* activeInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (activeInput) activeInput->GetDimensions(activeDimensions);
    failureCount += GetCaseResult(
        isHighSet && isStampSet && isInputSet
            && isPreviewBuilt && isPreviewCommitted
            && isUltraRejected
            && isUpgradeQueued && isUpgradeBuilt && isCommitted
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::High
            && active.appliedQuality == VolumeQuality::High
            && std::equal(
                activeDimensions, activeDimensions + 3,
                std::array<int, 3>{ 6, 6, 6 }.begin()),
        "Failed quality switch restores preview state and keeps deferred upgrade alive")
        ? 0 : 1;
    (void)resources->StartStop();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

int GetVolumePreviewRapidSwitchFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams params;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    auto image = BuildIsoImage();
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isPreviewBuilt = lane->SendOne();
    const bool isPreviewCommitted = strategy.SetProductCommit();
    strategy.SetFirstRenderDuration(7);
    const bool isUpgradeQueued = strategy.SetProductCommit();
    // 旧升挡 pending 时快速切 Ultra→High→XHigh；只允许最后一挡提交。
    params.volumeQuality = VolumeQuality::Ultra;
    const bool isUltraSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    params.volumeQuality = VolumeQuality::High;
    const bool isLatestHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    params.volumeQuality = VolumeQuality::XHigh;
    const bool isXHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    for (int index = 0; index < 8; ++index) {
        (void)lane->SendOne();
        (void)resources->SendTasks();
    }
    (void)lane->SendOne();
    const bool isCommitted = strategy.SetProductCommit();
    const auto active = strategy.GetTransitionState();
    auto* volume = vtkVolume::SafeDownCast(strategy.GetMainProp());
    auto* mapper = volume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
        : nullptr;
    int activeDimensions[3] = {};
    auto* activeInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (activeInput) activeInput->GetDimensions(activeDimensions);
    failureCount += GetCaseResult(
        isHighSet && isStampSet && isInputSet
            && isPreviewBuilt && isPreviewCommitted && isUpgradeQueued
            && isUltraSet && isLatestHighSet && isXHighSet
            && isCommitted
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::XHigh
            && active.appliedQuality == VolumeQuality::XHigh
            && std::equal(
                activeDimensions, activeDimensions + 3,
                std::array<int, 3>{ 9, 9, 9 }.begin()),
        "Rapid quality switches commit only the last product")
        ? 0 : 1;
    (void)resources->StartStop();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

int GetVolumePreviewInputChangeFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams params;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    auto image = BuildIsoImage();
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isPreviewBuilt = lane->SendOne();
    const bool isPreviewCommitted = strategy.SetProductCommit();
    strategy.SetFirstRenderDuration(7);
    // 旧输入的 0.5 目标挡升级保持 pending，随后换到 20³ 新输入。
    const bool isUpgradeQueued = strategy.SetProductCommit();
    auto nextImage = vtkSmartPointer<vtkImageData>::New();
    nextImage->SetDimensions(20, 20, 20);
    nextImage->AllocateScalars(VTK_FLOAT, 1);
    nextImage->GetPointData()->GetScalars()->FillComponent(0, 128);
    nextImage->Modified();
    const bool isNextStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(2) });
    const bool isNextInputSet = strategy.SetInputData(nextImage, nullptr);
    for (int index = 0; index < 8; ++index) {
        (void)lane->SendOne();
        (void)resources->SendTasks();
    }
    (void)lane->SendOne();
    const bool isCommitted = strategy.SetProductCommit();
    const auto active = strategy.GetTransitionState();
    auto* volume = vtkVolume::SafeDownCast(strategy.GetMainProp());
    auto* mapper = volume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
        : nullptr;
    int activeDimensions[3] = {};
    auto* activeInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (activeInput) activeInput->GetDimensions(activeDimensions);
    failureCount += GetCaseResult(
        isHighSet && isStampSet && isInputSet
            && isPreviewBuilt && isPreviewCommitted && isUpgradeQueued
            && isNextStampSet && isNextInputSet && isCommitted
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::High
            && std::equal(
                activeDimensions, activeDimensions + 3,
                std::array<int, 3>{ 5, 5, 5 }.begin()),
        "Input change drops stale preview upgrade completion")
        ? 0 : 1;
    (void)resources->StartStop();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

int GetVolumePreviewCancelFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams params;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    auto image = BuildIsoImage();
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isPreviewBuilt = lane->SendOne();
    const bool isPreviewCommitted = strategy.SetProductCommit();
    strategy.SetFirstRenderDuration(7);
    const bool isUpgradeQueued = strategy.SetProductCommit();
    const auto buildCount = strategy.GetResampleBuildCount();
    (void)resources->StartStop();
    // ManualRenderLane 不会自行执行已排队 work；Stop 后必须驱动一次，
    // 让被取消的升级 work 走完 SetTaskComplete，否则 coordinator 析构
    // 的 Stop(max) 会等待永远不清空的 running。
    (void)lane->SendOne();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    const bool isCommitHandled = strategy.SetProductCommit();
    const auto cancelled = strategy.GetTransitionState();
    const bool isSecondHandled = strategy.SetProductCommit();
    const bool isBuildStable =
        strategy.GetResampleBuildCount() == buildCount;
    failureCount += GetCaseResult(
        isHighSet && isStampSet && isInputSet
            && isPreviewBuilt && isPreviewCommitted && isUpgradeQueued
            && isCommitHandled && isSecondHandled
            && cancelled.status == RenderProductStatus::Cancelled
            && isBuildStable,
        "Stopping resources cancels pending preview upgrade without residue")
        ? 0 : 1;
    return failureCount;
}

int GetVolumePreviewUpgradeFailureTerminalFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    VolumeStrategy strategy(services);
    RenderParams params;
    params.volumeQuality = VolumeQuality::High;
    const bool isHighSet = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isStampSet = strategy.SetRenderInputStamp({
        GetTestDataRef(1) });
    auto image = BuildIsoImage();
    const bool isInputSet = strategy.SetInputData(image, nullptr);
    const bool isPreviewBuilt = lane->SendOne();
    const bool isPreviewCommitted = strategy.SetProductCommit();
    auto* volume = vtkVolume::SafeDownCast(strategy.GetMainProp());
    auto* mapper = volume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(volume->GetMapper())
        : nullptr;
    auto* previewInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    int previewDimensions[3] = {};
    if (previewInput) previewInput->GetDimensions(previewDimensions);
    strategy.SetFirstRenderDuration(7);
    // 通道拒绝目标档启动：本次升级意图失败必须是终态，不得每 250 ms 重试。
    lane->SetAccepting(false);
    const auto buildCountBeforeFailure = strategy.GetResampleBuildCount();
    const auto startCountBeforeFailure = lane->GetStartCount();
    (void)strategy.SetProductCommit();
    const auto failed = strategy.GetTransitionState();
    const bool isFailedOnce =
        failed.status == RenderProductStatus::Failed
        && failed.failureReason == RenderProductFailure::TaskRejected
        && failed.requestedQuality == VolumeQuality::High
        && failed.appliedQuality == VolumeQuality::Auto;
    lane->SetAccepting(true);
    // 多次 tick 不得重试，也不得新增 build / lane start。
    bool isStable = true;
    for (int index = 0; index < 4; ++index) {
        isStable = strategy.SetProductCommit() && isStable;
    }
    int stableDimensions[3] = {};
    auto* stableInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (stableInput) stableInput->GetDimensions(stableDimensions);
    const auto stable = strategy.GetTransitionState();
    isStable = isStable
        && lane->GetStartCount() == startCountBeforeFailure
        && strategy.GetResampleBuildCount() == buildCountBeforeFailure
        && stableInput == previewInput
        && std::equal(
            stableDimensions, stableDimensions + 3,
            std::array<int, 3>{ 3, 3, 3 }.begin())
        && stable.appliedQuality == VolumeQuality::Auto
        && stable.requestedQuality == VolumeQuality::High;
    // 显式同挡重选才是新意图：恰好一次新 build，并成功提交目标档。
    const bool isRetryIntentAccepted = strategy.SetVisualState(
        params, UpdateFlags::Quality);
    const bool isRetryPreparing =
        strategy.GetTransitionState().status
            == RenderProductStatus::Preparing;
    const bool isRetryStarted = lane->SendOne();
    const bool isRetryCommitted = strategy.SetProductCommit();
    int retryDimensions[3] = {};
    auto* retryInput = mapper
        ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
    if (retryInput) retryInput->GetDimensions(retryDimensions);
    const auto active = strategy.GetTransitionState();
    failureCount += GetCaseResult(
        isHighSet && isStampSet && isInputSet
            && isPreviewBuilt && isPreviewCommitted
            && isFailedOnce && isStable && isRetryIntentAccepted
            && isRetryPreparing && isRetryStarted && isRetryCommitted
            && strategy.GetResampleBuildCount()
                == buildCountBeforeFailure + 1
            && lane->GetStartCount() == startCountBeforeFailure + 1
            && active.status == RenderProductStatus::Active
            && active.requestedQuality == VolumeQuality::High
            && active.appliedQuality == VolumeQuality::High
            && std::equal(
                retryDimensions, retryDimensions + 3,
                std::array<int, 3>{ 6, 6, 6 }.begin()),
        "Failed deferred upgrade is terminal until an explicit new intent")
        ? 0 : 1;
    (void)resources->StartStop();
    (void)resources->Stop(
        std::chrono::steady_clock::now()
            + std::chrono::seconds(1));
    return failureCount;
}

vtkSmartPointer<vtkImageData> BuildTeardownImage(const int side)
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(side, side, side);
    image->AllocateScalars(VTK_FLOAT, 1);
    image->GetPointData()->GetScalars()->FillComponent(0, 128);
    image->Modified();
    return image;
}

bool WaitForRenderActive(
    VolumeStrategy& strategy,
    RenderResourceCoordinator& resources,
    const int timeoutMs)
{
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        // 与 AppRuntime 相同：每个 tick 先推进 coordinator 队列，
        // 否则换输入后的新预览会排在旧升级任务后永不调度。
        (void)resources.SendTasks();
        (void)strategy.SetProductCommit();
        if (strategy.GetTransitionState().status
            == RenderProductStatus::Active) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

int GetVolumeUpgradeTeardownFailCount()
{
    int failureCount = 0;
    for (const int scenario : { 0, 1, 2 }) {
        // 真实 executor：默认 worker 线程 + SendRenderTask，非 ManualRenderLane。
        auto executor = CreateAppTaskExecutor();
        auto resources = std::make_shared<RenderResourceCoordinator>(
            [weak = std::weak_ptr<AppTaskExecutor>(executor)](
                RenderLaneWork work) {
                return SendRenderTask(weak.lock(), std::move(work));
            });
        auto services = std::make_shared<RenderStrategyServices>();
        services->resources = resources;
        auto strategy = std::make_unique<VolumeStrategy>(services);
        RenderParams params;
        params.volumeQuality = VolumeQuality::High;
        auto firstImage = BuildTeardownImage(128);
        bool valid = strategy->SetVisualState(
                params, UpdateFlags::Quality)
            && strategy->SetRenderInputStamp(RenderInputStamp{
                GetTestDataRef(1) })
            && strategy->SetInputData(firstImage, nullptr)
            && WaitForRenderActive(*strategy, *resources, 5000);
        const auto buildsBeforeUpgrade =
            resources->GetResourceState().productBuildCount;
        strategy->SetFirstRenderDuration(1);
        const bool isUpgradeQueued = strategy->SetProductCommit();
        const auto pending = strategy->GetTransitionState();
        // 条件观察：必须看到升级 build 真正在真实 worker 上启动，而不是靠固定等待。
        bool isUpgradeBuildStarted = false;
        const auto buildStartDeadline = std::chrono::steady_clock::now()
            + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < buildStartDeadline) {
            (void)resources->SendTasks();
            if (resources->GetResourceState().productBuildCount
                > buildsBeforeUpgrade) {
                isUpgradeBuildStarted = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const std::uint64_t upgradeRevision =
            pending.stats.requestRevision;
        valid = valid && isUpgradeQueued && isUpgradeBuildStarted
            && pending.status == RenderProductStatus::Preparing
            && pending.appliedQuality == VolumeQuality::Auto;
        bool isScenarioValid = true;
        if (scenario == 0) {
            // UpgradePending 时直接销毁策略。
            strategy.reset();
        }
        else if (scenario == 1) {
            // UpgradePending 时脱离 renderer 再销毁策略。
            auto renderer = vtkSmartPointer<vtkRenderer>::New();
            strategy->AttachRenderer(renderer);
            strategy->DetachRenderer(renderer);
            strategy.reset();
        }
        else {
            // UpgradePending 时换输入；旧目标档 completion 必须被淘汰。
            auto secondImage = BuildTeardownImage(32);
            valid = valid
                && strategy->SetRenderInputStamp(RenderInputStamp{
                    GetTestDataRef(2) })
                && strategy->SetInputData(secondImage, nullptr)
                && WaitForRenderActive(*strategy, *resources, 5000);
            // 新预览 Active 后继续推进，让旧 64³ 目标 completion 在 revision
            // 淘汰路径上收口；逐轮断言旧目标从未写回 active dims/applied。
            bool isOldTargetStable = true;
            for (int index = 0; index < 8; ++index) {
                (void)resources->SendTasks();
                (void)strategy->SetProductCommit();
                int changedDimensions[3] = {};
                auto* volume = vtkVolume::SafeDownCast(
                    strategy->GetMainProp());
                auto* mapper = volume
                    ? vtkGPUVolumeRayCastMapper::SafeDownCast(
                        volume->GetMapper()) : nullptr;
                auto* input = mapper
                    ? vtkImageData::SafeDownCast(mapper->GetInput())
                    : nullptr;
                if (input) input->GetDimensions(changedDimensions);
                const auto changed = strategy->GetTransitionState();
                if (!std::equal(
                        changedDimensions, changedDimensions + 3,
                        std::array<int, 3>{ 8, 8, 8 }.begin())
                    || changed.appliedQuality != VolumeQuality::Auto
                    || changed.requestedQuality != VolumeQuality::High
                    || changed.stats.resolvedDimensions
                        != std::array<int, 3>{ 8, 8, 8 }) {
                    isOldTargetStable = false;
                    break;
                }
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(5));
            }
            const auto changedRevision = strategy->GetTransitionState()
                .stats.requestRevision;
            const auto buildsAfter =
                resources->GetResourceState().productBuildCount;
            // revision 与 build 计数证据：旧升级已启动（build 计数 +1），
            // 新预览在其后构建（再 +1）；旧 completion revision 小于新
            // transition revision，必须在 SetProductCommit 中被淘汰。
            isScenarioValid = isOldTargetStable
                && changedRevision > upgradeRevision
                && buildsAfter >= buildsBeforeUpgrade + 2;
            strategy.reset();
        }
        const auto stopStart = std::chrono::steady_clock::now();
        (void)resources->StartStop();
        const bool isResourceStopped = resources->Stop(
            stopStart + std::chrono::seconds(5));
        const auto stopped = resources->GetResourceState();
        const bool isExecutorStopped = executor->Stop(
            stopStart + std::chrono::seconds(5));
        const auto elapsedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - stopStart).count();
        valid = valid && isScenarioValid && isResourceStopped
            && isExecutorStopped
            && stopped.pendingBytes == 0 && stopped.runningBytes == 0
            && elapsedMs < 5000;
        failureCount += GetCaseResult(valid,
            scenario == 0
                ? "Real executor teardown of a pending upgrade is bounded"
                : scenario == 1
                ? "Real executor renderer detach during pending upgrade is bounded"
                : "Real executor input change discards the stale pending upgrade")
            ? 0 : 1;
        resources.reset();
        executor.reset();
    }
    return failureCount;
}

std::shared_ptr<VolumeLodProduct> BuildCachedVolumeProduct(
    const vtkSmartPointer<vtkImageData>& image,
    const std::uint64_t revision,
    const std::uint64_t bytes)
{
    auto product = std::make_shared<VolumeLodProduct>();
    product->requestRevision = revision;
    product->inputStamp = { GetTestDataRef(1) };
    product->requestedQuality = VolumeQuality::High;
    product->outputDimensions = { 12, 12, 12 };
    product->volume = image;
    product->actualBytes = bytes;
    return product;
}

int GetSharedBuildAndDefaultPolicyFailCount()
{
    int failures = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>([lane](RenderLaneWork task) { return lane->Start(std::move(task)); });
    auto image = BuildIsoImage();
    auto first = resources->CreateTaskChannel(RenderProductKind::VolumeLod);
    auto second = resources->CreateTaskChannel(RenderProductKind::VolumeLod);
    auto request = GetVolumeRequest(image, nullptr, 1, VolumeQuality::High, {6, 6, 6}, false);
    request.resources = resources;
    int firstCalls = 0, secondCalls = 0;
    std::shared_ptr<const VolumeLodProduct> product;
    const auto a = resources->StartVolumeProduct(first, request, [&](auto, auto) { ++firstCalls; });
    request.requestRevision = 2;
    const auto b = resources->StartVolumeProduct(second, request, [&](auto result, auto) { ++secondCalls; product = result.product; });
    first->Stop();
    lane->SendOne();
    failures += GetCaseResult(a == RenderTaskAdmission::Accepted && b == RenderTaskAdmission::Replaced
        && lane->GetStartCount() == 1 && firstCalls == 0 && secondCalls == 1 && product
        && resources->GetVolumeProduct(request.key) == product
        && second->SetActiveBytes(2, product->actualBytes, product.get()) && second->CompleteActiveBytes(2),
        "Equal products build once; cancelling one waiter preserves others and CPU-ready cache") ? 0 : 1;
    auto isoRequest = GetIsoRequest(image, 3, VolumeQuality::High, 0.0);
    isoRequest.key.outputDimensions = {6, 6, 6}; isoRequest.resources = resources;
    auto iso = resources->CreateTaskChannel(RenderProductKind::IsoSurface);
    std::shared_ptr<const IsoSurfaceProduct> mesh;
    (void)resources->StartIsoSurfaceProduct(iso, isoRequest, [&](auto result, auto) { mesh = result.product; });
    lane->SendOne();
    auto scalar = resources->GetVolumeProduct(request.key);
    isoRequest.key.isoValue = 2.0; isoRequest.requestRevision = 4;
    (void)resources->StartIsoSurfaceProduct(iso, isoRequest, [&](auto result, auto) { mesh = result.product; });
    lane->SendOne();
    failures += GetCaseResult(mesh && scalar == product && resources->GetVolumeProduct(request.key) == product
        && resources->GetResourceState().scalarResampleBuildCount == 1
        && resources->GetResourceState().productBuildCount == 3
        && resources->GetResourceState().joinedBuildCount == 1,
        "ISO threshold changes reuse the same prepared scalar storage") ? 0 : 1;
    auto unrestricted = resources->CreateTaskChannel(RenderProductKind::VolumeLod);
    bool ran = false;
    RenderTaskRequest diagnostic;
    diagnostic.requestRevision = 1;
    diagnostic.estimatedBytes = std::numeric_limits<std::uint64_t>::max();
    diagnostic.work = [&](RenderTaskToken token) {
        ran = token.SetEstimatedBytes(std::numeric_limits<std::uint64_t>::max()) && token.SetActualBytes(16);
    };
    const auto accepted = unrestricted->StartTask(std::move(diagnostic)); lane->SendOne();
    failures += GetCaseResult(accepted == RenderTaskAdmission::Accepted && ran
        && unrestricted->SetActiveBytes(1, 16) && unrestricted->CompleteActiveBytes(1)
        && resources->GetResourceState().isCpuBudgetEnforced == false,
        "Default estimates never veto valid work or active commits") ? 0 : 1;
    unrestricted->Stop();
    failures += GetCaseResult(!unrestricted->SetCachedActive(2, 16), "Stopped channels cannot commit cached products") ? 0 : 1;
    return failures;
}

int GetResourceAccountingFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    const bool isBudgetSet = resources.SetCpuBudgetBytes(1000);
    auto first = resources.CreateTaskChannel(
        RenderProductKind::VolumeLod);
    auto second = resources.CreateTaskChannel(
        RenderProductKind::IsoSurface);
    bool isActualAdmitted = true;
    RenderTaskRequest firstRequest;
    firstRequest.requestRevision = 1;
    firstRequest.estimatedBytes = 400;
    firstRequest.work = [&isActualAdmitted](RenderTaskToken token) {
        isActualAdmitted = token.SetActualBytes(1200);
    };
    RenderTaskRequest secondRequest;
    secondRequest.requestRevision = 1;
    secondRequest.estimatedBytes = 300;
    secondRequest.work = [](RenderTaskToken token) {
        (void)token.SetActualBytes(300);
    };
    const bool isFirstAccepted = first->StartTask(
        std::move(firstRequest)) == RenderTaskAdmission::Accepted;
    const bool isSecondAccepted = second->StartTask(
        std::move(secondRequest)) == RenderTaskAdmission::Accepted;
    const auto preparingResources = resources.GetResourceState();
    const bool isFirstSent = lane->SendOne();
    const auto rejectedState = first->GetState();
    const bool isSecondStarted = resources.SendTasks();
    const bool isSecondSent = lane->SendOne();
    const auto readyResources = resources.GetResourceState();
    const bool isReadyReleased = second->SetReadyFailed(
        1, RenderProductFailure::BuildFailed,
        "The test builder rejected its ready product.");
    const auto failedResources = resources.GetResourceState();
    const auto failedState = second->GetState();
    failureCount += GetCaseResult(
        isBudgetSet && isFirstAccepted && isSecondAccepted
            && preparingResources.runningBytes == 400
            && preparingResources.pendingBytes == 0
            && preparingResources.runningBytes
                + preparingResources.pendingBytes
                <= preparingResources.cpuBudgetBytes
            && isFirstSent && !isActualAdmitted
            && rejectedState.status == RenderProductStatus::Failed
            && rejectedState.failureReason
                == RenderProductFailure::ResourceRejected
            && isSecondStarted && isSecondSent
            && readyResources.pendingBytes == 300
            && isReadyReleased
            && failedResources.pendingBytes == 0
            && failedState.status == RenderProductStatus::Failed
            && failedState.failureReason
                == RenderProductFailure::BuildFailed
            && readyResources.activeBytes
                + readyResources.runningBytes
                + readyResources.pendingBytes
                + readyResources.cacheBytes
                <= readyResources.cpuBudgetBytes,
        "Session CPU accounting re-admits actual bytes and releases rejection")
        ? 0 : 1;
    return failureCount;
}

int GetSharedCacheAndGpuFailCount()
{
    int failureCount = 0;
    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    const bool isBudgetSet = resources->SetCpuBudgetBytes(4096);
    auto image = BuildIsoImage();
    auto firstProduct = BuildCachedVolumeProduct(image, 1, 1024);
    auto firstRequest = GetVolumeRequest(
        image, nullptr, 1, VolumeQuality::High,
        { 12, 12, 12 }, false);
    const bool isFirstCached = resources->SetVolumeProduct(
        firstRequest.key, firstProduct);
    auto firstHit = resources->GetVolumeProduct(firstRequest.key);
    const bool isFirstPointerShared = firstHit == firstProduct;
    auto secondProduct = BuildCachedVolumeProduct(image, 2, 3500);
    auto secondKey = firstRequest.key;
    secondKey.outputDimensions = { 6, 6, 6 };
    const bool isProtected = !resources->SetVolumeProduct(
        secondKey, secondProduct);
    firstHit.reset();
    firstProduct.reset();
    const bool isEvictedForNew = resources->SetVolumeProduct(
        secondKey, secondProduct);
    const bool isOldEvicted =
        !resources->GetVolumeProduct(firstRequest.key);
    auto secondHit = resources->GetVolumeProduct(secondKey);

    int firstContext = 0;
    int secondContext = 0;
    int firstOwner = 0;
    int secondOwner = 0;
    const bool isFirstContextSet = resources->SetGpuContextBudget(
        &firstContext, 1000);
    const bool isFirstReservationSet = resources->SetGpuReservation(
        &firstContext, &firstOwner, 600);
    const bool isSameContextRejected = !resources->SetGpuReservation(
        &firstContext, &secondOwner, 500);
    const bool isSecondContextSet = resources->SetGpuContextBudget(
        &secondContext, 1000);
    const bool isSecondReservationSet = resources->SetGpuReservation(
        &secondContext, &secondOwner, 500);
    const auto firstGpu = resources->GetGpuResourceState(&firstContext);
    const auto secondGpu = resources->GetGpuResourceState(&secondContext);
    failureCount += GetCaseResult(
        isBudgetSet && isFirstCached && isFirstPointerShared
            && isProtected && isEvictedForNew && isOldEvicted
            && secondHit == secondProduct
            && resources->GetResourceState().cacheBytes == 3500
            && isFirstContextSet && isFirstReservationSet
            && isSameContextRejected
            && isSecondContextSet && isSecondReservationSet
            && firstGpu.reservedBytes == 600
            && firstGpu.reservationCount == 1
            && secondGpu.reservedBytes == 500
            && secondGpu.reservationCount == 1,
        "Typed LRU protects external owners and isolates GPU contexts")
        ? 0 : 1;

    auto evictionLane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator evictionResources(
        [evictionLane](RenderLaneWork work) {
            return evictionLane->Start(std::move(work));
        });
    const bool isEvictionBudgetSet =
        evictionResources.SetCpuBudgetBytes(1000);
    auto evictionProduct = BuildCachedVolumeProduct(image, 3, 600);
    auto evictionKey = firstRequest.key;
    evictionKey.outputDimensions = { 3, 3, 3 };
    const bool isEvictionCached = evictionResources.SetVolumeProduct(
        evictionKey, evictionProduct);
    evictionProduct.reset();
    auto evictionChannel = evictionResources.CreateTaskChannel(
        RenderProductKind::VolumeLod);
    RenderTaskRequest evictionRequest;
    evictionRequest.requestRevision = 1;
    evictionRequest.estimatedBytes = 500;
    evictionRequest.work = [](RenderTaskToken token) {
        (void)token.SetActualBytes(500);
    };
    const bool isAdmittedAfterEviction =
        evictionChannel->StartTask(std::move(evictionRequest))
            == RenderTaskAdmission::Accepted;
    const bool isEvictionSent = evictionLane->SendOne();
    failureCount += GetCaseResult(
        isEvictionBudgetSet && isEvictionCached
            && isAdmittedAfterEviction && isEvictionSent
            && !evictionResources.GetVolumeProduct(evictionKey),
        "Render admission evicts an unowned cache entry before rejection")
        ? 0 : 1;

    RenderResourceCoordinator sharedLeaseResources(
        [](RenderLaneWork) { return false; });
    const bool isSharedLeaseBudgetSet =
        sharedLeaseResources.SetCpuBudgetBytes(600);
    auto sharedLeaseProduct = BuildCachedVolumeProduct(
        image, 4, 600);
    auto sharedLeaseKey = firstRequest.key;
    sharedLeaseKey.outputDimensions = { 4, 4, 4 };
    const bool isSharedLeaseCached =
        sharedLeaseResources.SetVolumeProduct(
            sharedLeaseKey, sharedLeaseProduct);
    auto firstActive = sharedLeaseResources.CreateTaskChannel(
        RenderProductKind::VolumeLod);
    auto secondActive = sharedLeaseResources.CreateTaskChannel(
        RenderProductKind::VolumeLod);
    const bool isFirstActive = firstActive
        && firstActive->SetCachedActive(
            1, 600, sharedLeaseProduct.get())
        && firstActive->CompleteActiveBytes(1);
    const bool isSecondActive = secondActive
        && secondActive->SetCachedActive(
            1, 600, sharedLeaseProduct.get())
        && secondActive->CompleteActiveBytes(1);
    const auto sharedActiveState =
        sharedLeaseResources.GetResourceState();
    firstActive.reset();
    secondActive.reset();
    const auto sharedCachedState =
        sharedLeaseResources.GetResourceState();
    failureCount += GetCaseResult(
        isSharedLeaseBudgetSet && isSharedLeaseCached
            && isFirstActive && isSecondActive
            && sharedActiveState.activeBytes == 600
            && sharedActiveState.cacheBytes == 0
            && sharedCachedState.activeBytes == 0
            && sharedCachedState.cacheBytes == 600,
        "Shared active and cache leases count one physical CPU product")
        ? 0 : 1;

    auto sharedResources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) {
            return lane->Start(std::move(work));
        });
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = sharedResources;
    VolumeStrategy firstView(services);
    VolumeStrategy secondView(services);
    RenderParams initialParams;
    initialParams.volumeQuality = VolumeQuality::Auto;
    const bool isInitialQualitySet = firstView.SetVisualState(
        initialParams, UpdateFlags::Quality)
        && secondView.SetVisualState(initialParams, UpdateFlags::Quality);
    const RenderInputStamp stamp{ GetTestDataRef(9) };
    const bool isFirstStampSet = firstView.SetRenderInputStamp(stamp);
    const bool isSecondStampSet = secondView.SetRenderInputStamp(stamp);
    const bool isFirstInputSet = firstView.SetInputData(image, nullptr);
    const bool isFirstBuilt = lane->SendOne();
    const bool isFirstCommitted = firstView.SetProductCommit();
    const bool isSecondInputSet = secondView.SetInputData(image, nullptr);
    auto* firstVolume = vtkVolume::SafeDownCast(firstView.GetMainProp());
    auto* secondVolume = vtkVolume::SafeDownCast(secondView.GetMainProp());
    auto* firstMapper = firstVolume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(firstVolume->GetMapper())
        : nullptr;
    auto* secondMapper = secondVolume
        ? vtkGPUVolumeRayCastMapper::SafeDownCast(secondVolume->GetMapper())
        : nullptr;
    RenderParams ordinaryParams;
    ordinaryParams.volumeQuality = VolumeQuality::Auto;
    const auto planCount = firstView.GetLodPlanCount();
    const bool isOrdinaryStable = firstView.SetVisualState(
        ordinaryParams, UpdateFlags::Material)
        && firstView.GetLodPlanCount() == planCount;
    const bool isTopologyAdvanced =
        sharedResources->AdvanceTopologyRevision() != 0;
    const bool isTopologyRefreshed = firstView.SetVisualState(
        ordinaryParams, UpdateFlags::Material)
        && firstView.GetLodPlanCount() == planCount + 1;
    failureCount += GetCaseResult(
        isInitialQualitySet && isFirstStampSet && isSecondStampSet
            && isFirstInputSet && isFirstBuilt && isFirstCommitted
            && isSecondInputSet
            && firstMapper && secondMapper
            && firstMapper->GetInput() == secondMapper->GetInput()
            && secondView.GetTransitionState().stats.isCacheHit
            && isOrdinaryStable
            && isTopologyAdvanced
            && isTopologyRefreshed,
        "Volume products share across Views and Auto follows topology revisions")
        ? 0 : 1;
    return failureCount;
}

int GetWorkingSetFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    auto lane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator resources([lane](RenderLaneWork work) { return lane->Start(std::move(work)); });
    auto volume = VolumeLodBuildRequest{};
    volume.input = image;
    volume.requestRevision = 1;
    volume.key.outputDimensions = {2, 2, 2};
    const auto plainBytes = VolumeLodProductBuilder::GetEstimatedBytes(volume);
    volume.key.isDenoiseOn = true;
    const auto denoiseBytes = VolumeLodProductBuilder::GetEstimatedBytes(volume);
    auto channel = resources.CreateTaskChannel(RenderProductKind::VolumeLod);
    (void)resources.SetCpuBudgetBytes(*plainBytes + 1);
    VolumeLodBuildResult result;
    RenderTaskRequest task;
    task.requestRevision = 1;
    task.estimatedBytes = *plainBytes;
    task.work = [&](RenderTaskToken token) { result = VolumeLodProductBuilder().BuildProduct(volume, token); };
    const bool isStarted = channel->StartTask(std::move(task)) == RenderTaskAdmission::Accepted;
    (void)lane->SendOne();
    failures += GetCaseResult(denoiseBytes && *denoiseBytes > *plainBytes && isStarted
        && result.failureReason == RenderProductFailure::ResourceRejected && !result.product,
        "Low LOD admission still reserves full-resolution double diffusion workspace before Update") ? 0 : 1;

    auto isoLane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator isoResources([isoLane](RenderLaneWork work) { return isoLane->Start(std::move(work)); });
    const auto isoRequest = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0);
    const auto imageBytes = IsoSurfaceProductBuilder::GetEstimatedBytes(isoRequest);
    (void)isoResources.SetCpuBudgetBytes(*imageBytes);
    auto isoChannel = isoResources.CreateTaskChannel(RenderProductKind::IsoSurface);
    IsoSurfaceBuildResult isoResult;
    task = {};
    task.requestRevision = 1;
    task.estimatedBytes = *imageBytes;
    task.work = [&](RenderTaskToken token) { isoResult = IsoSurfaceProductBuilder().BuildProduct(isoRequest, token); };
    const bool isIsoStarted = isoChannel->StartTask(std::move(task)) == RenderTaskAdmission::Accepted;
    (void)isoLane->SendOne();
    failures += GetCaseResult(isIsoStarted && !isoResult.product
        && isoResult.failureReason == RenderProductFailure::ResourceRejected,
        "Iso counting reserves mesh and coexisting workspace before FlyingEdges allocation") ? 0 : 1;

    auto holdLane = std::make_shared<ManualRenderLane>();
    RenderResourceCoordinator holdResources([holdLane](RenderLaneWork work) { return holdLane->Start(std::move(work)); });
    (void)holdResources.SetCpuBudgetBytes(1000);
    auto holdChannel = holdResources.CreateTaskChannel(RenderProductKind::VolumeLod);
    std::shared_ptr<const int> product;
    bool hasPeak = false;
    bool hasDestructorPeak = false;
    struct Capture final {
        RenderResourceCoordinator* resources;
        bool* observed;
        ~Capture() { *observed = resources->GetResourceState().runningBytes == 800; }
    };
    auto capture = std::make_shared<Capture>();
    capture->resources = &holdResources;
    capture->observed = &hasDestructorPeak;
    task = {};
    task.requestRevision = 1;
    task.estimatedBytes = 800;
    task.work = [&, capture](RenderTaskToken token) {
        (void)token.SetActualBytes(16);
        product = std::make_shared<const int>(1);
        (void)token.SetProductOwner(product, 16);
        hasPeak = holdResources.GetResourceState().runningBytes == 800;
        (void)holdChannel->Stop();
    };
    capture.reset();
    (void)holdChannel->StartTask(std::move(task));
    (void)holdLane->SendOne();
    const auto held = holdResources.GetResourceState();
    product.reset();
    const auto released = holdResources.GetResourceState();
    failures += GetCaseResult(hasPeak && hasDestructorPeak && held.runningBytes == 0
        && held.pendingBytes == 16 && released.pendingBytes == 0,
        "Peak survives callable destruction and cancelled product stays charged until last reader exits") ? 0 : 1;
    RenderWorkBudget overflow;
    failures += GetCaseResult(!overflow.Add((std::numeric_limits<std::uint64_t>::max)(), 2)
        && !overflow.GetBytes(), "Working-set arithmetic rejects overflow") ? 0 : 1;
    vtkNew<vtkImageData> malformed;
    malformed->SetDimensions(2, 2, 2); malformed->AllocateScalars(VTK_FLOAT, 1);
    const bool validStorage = RenderWorkBudget::GetScalarStorageValid(malformed);
    malformed->GetPointData()->GetScalars()->SetNumberOfTuples(1);
    const bool rejectsTruncated = !RenderWorkBudget::GetScalarStorageValid(malformed);
    malformed->SetDimensions((std::numeric_limits<int>::max)(), (std::numeric_limits<int>::max)(), 3);
    failures += GetCaseResult(validStorage && rejectsTruncated
        && !RenderWorkBudget::GetScalarStorageValid(malformed),
        "Structural scalar checks reject truncated and overflowing grids without a budget cap") ? 0 : 1;
    return failures;
}

class CompositeMainProbe final : public BaseVisualStrategy {
public:
    void SetInputData(vtkSmartPointer<vtkDataObject> data) override
    {
        input = std::move(data);
    }

    bool SetVisualState(
        const RenderParams&,
        UpdateFlags) override
    {
        return isAccepting;
    }

    bool SetProductCommit() override
    {
        if (activateRevision != 0) {
            transition.status = RenderProductStatus::Active;
            transition.stats.activeRevision = activateRevision;
            transition.stats.requestRevision = activateRevision;
            activateRevision = 0;
        }
        return isCommitValid;
    }

    RenderTransitionState GetTransitionState() const override
    {
        return transition;
    }

    vtkSmartPointer<vtkDataObject> input;
    RenderTransitionState transition;
    std::uint64_t activateRevision = 0;
    bool isAccepting = true;
    bool isCommitValid = true;
};

vtkPlaneSource* GetCompositePlaneSource(
    CompositeStrategy& strategy,
    vtkRenderer* renderer,
    const int axis)
{
    auto* props = renderer ? renderer->GetViewProps() : nullptr;
    if (!props) return nullptr;
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        auto* actor = vtkActor::SafeDownCast(prop);
        if (!actor || strategy.GetPlaneAxis(actor) != axis) continue;
        auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
        return mapper
            ? vtkPlaneSource::SafeDownCast(mapper->GetInputAlgorithm())
            : nullptr;
    }
    return nullptr;
}

int GetCompositeAtomicFailCount()
{
    int failureCount = 0;
    auto main = std::make_shared<CompositeMainProbe>();
    CompositeStrategy strategy(main);
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    strategy.SetInputData(image);
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    strategy.AttachRenderer(renderer);
    RenderParams params;
    params.cursor = { 1.0, 1.0, 1.0 };
    const auto geometryFlags =
        UpdateFlags::Cursor | UpdateFlags::Transform;
    const bool isInitialSet = strategy.SetVisualState(
        params, geometryFlags);
    auto* plane = GetCompositePlaneSource(strategy, renderer, 0);
    const double initialX = plane ? plane->GetOrigin()[0] : -1.0;

    main->isAccepting = false;
    params.cursor[0] = 2.0;
    const bool isRejected = !strategy.SetVisualState(
        params, UpdateFlags::Cursor);
    const bool isRejectedStable = plane
        && plane->GetOrigin()[0] == initialX;

    main->isAccepting = true;
    main->transition.status = RenderProductStatus::Preparing;
    main->transition.stats.requestRevision = 7;
    params.cursor[0] = 2.5;
    const bool isPreparingAccepted = strategy.SetVisualState(
        params, UpdateFlags::Cursor);
    const bool isPreparingStable = plane
        && plane->GetOrigin()[0] == initialX;
    main->activateRevision = 7;
    const bool isCommitted = strategy.SetProductCommit();
    const bool isMatchingCommitted = plane
        && plane->GetOrigin()[0] == 2.5;

    main->transition.status = RenderProductStatus::Preparing;
    main->transition.stats.requestRevision = 8;
    params.cursor[0] = 0.5;
    const bool isFailureStaged = strategy.SetVisualState(
        params, UpdateFlags::Cursor);
    main->transition.status = RenderProductStatus::Failed;
    const bool isFailureRejected = !strategy.SetProductCommit();
    const bool isFailureStable = plane
        && plane->GetOrigin()[0] == 2.5;

    main->transition.status = RenderProductStatus::Preparing;
    main->transition.stats.requestRevision = 9;
    params.cursor[0] = 0.25;
    const bool isOlderStaged = strategy.SetVisualState(
        params, UpdateFlags::Cursor);
    main->transition.stats.requestRevision = 10;
    params.cursor[0] = 2.75;
    const bool isNewerStaged = strategy.SetVisualState(
        params, UpdateFlags::Cursor);
    main->activateRevision = 10;
    const bool isNewerCommitted = strategy.SetProductCommit();
    failureCount += GetCaseResult(
        isInitialSet && plane && initialX == 1.0
            && isRejected && isRejectedStable
            && isPreparingAccepted && isPreparingStable
            && isCommitted && isMatchingCommitted
            && isFailureStaged && isFailureRejected
            && isFailureStable
            && isOlderStaged && isNewerStaged
            && isNewerCommitted
            && plane->GetOrigin()[0] == 2.75,
        "Composite commits reference planes only for the matching main revision")
        ? 0 : 1;
    strategy.DetachRenderer(renderer);
    return failureCount;
}

int GetSliceTextFailCount()
{
    int failures = 0;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    const std::array<Orientation, 3> orientations{
        Orientation::Top_down, Orientation::Front_back, Orientation::Left_right};
    const std::array<const char*, 3> labels{
        u8"场景坐标系 33.789012 mm", u8"场景坐标系 22.456789 mm", u8"场景坐标系 11.123456 mm"};
    for (std::size_t index = 0; index < orientations.size(); ++index) {
        SliceStrategy slice(orientations[index]);
        auto renderer = vtkSmartPointer<vtkRenderer>::New();
        slice.AttachRenderer(renderer);
        vtkTextActor* text = nullptr;
        renderer->GetViewProps()->InitTraversal();
        while (auto* prop = renderer->GetViewProps()->GetNextProp())
            if (auto* candidate = vtkTextActor::SafeDownCast(prop)) text = candidate;
        const bool isInitiallyHidden = text && !text->GetVisibility();
        slice.SetInputData(image);
        const bool isPendingHidden = text && !text->GetVisibility();
        RenderParams params;
        params.cursor = {11.123456, 22.456789, 33.789012};
        // 模型平移不能被再次加到场景切片坐标上。
        params.modelMatrix[3] = 100;
        const bool isApplied = slice.SetVisualState(params, UpdateFlags::Transform | UpdateFlags::Cursor);
        const bool isWorldPosition = text && text->GetInput()
            && std::string(text->GetInput()) == labels[index]
            && text->GetVisibility() && !text->GetPickable();
        const bool hasChineseFont = text && text->GetTextProperty()->GetFontFamily() == VTK_FONT_FILE
            && text->GetTextProperty()->GetFontFile();
        slice.DetachRenderer(renderer);
        failures += GetCaseResult(isInitiallyHidden && isPendingHidden && isApplied && isWorldPosition
            && hasChineseFont && renderer->GetViewProps()->GetNumberOfItems() == 0,
            "Chinese slice text uses the actual world plane and detaches with its view") ? 0 : 1;
    }
    return failures;
}

int GetDegenerateReferencePlaneFailCount()
{
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(8, 6, 1);
    auto main = std::make_shared<CompositeMainProbe>();
    CompositeStrategy strategy(main);
    strategy.AttachRenderer(renderer);
    strategy.SetInputData(image);

    const auto getPlaneCounts = [&] {
        std::array<vtkIdType, 3> counts{};
        auto* props = renderer->GetViewProps();
        props->InitTraversal();
        while (auto* prop = props->GetNextProp()) {
            auto* actor = vtkActor::SafeDownCast(prop);
            const int axis = actor ? strategy.GetPlaneAxis(actor) : -1;
            if (axis < 0) continue;
            auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
            mapper->Update();
            counts[axis] = mapper->GetInput()->GetNumberOfCells();
        }
        return counts;
    };
    const auto flat = getPlaneCounts();
    image->SetDimensions(8, 6, 4);
    RenderParams params;
    const bool rebuilt = strategy.SetVisualState(params, UpdateFlags::Transform | UpdateFlags::Cursor);
    const auto volume = getPlaneCounts();
    strategy.SetInputData(vtkSmartPointer<vtkImageData>::New());
    const auto empty = getPlaneCounts();
    strategy.DetachRenderer(renderer);
    return GetCaseResult(flat == std::array<vtkIdType, 3>{0, 0, 1}
        && rebuilt && volume == std::array<vtkIdType, 3>{1, 1, 1}
        && empty == std::array<vtkIdType, 3>{0, 0, 0},
        "Reference planes omit collapsed geometry and recover after an in-place input change") ? 0 : 1;
}

int GetSliceAndPlaneCacheFailCount()
{
    int failureCount = 0;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(8, 6, 4);
    image->SetSpacing(0.5, 1.0, 1.5);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    RenderParams params;
    params.cursor = { 1.0, 2.0, 3.0 };

    ColoredPlanesStrategy planes;
    planes.SetInputData(image);
    const bool isPlanesInitial = planes.SetVisualState(
        params, UpdateFlags::Transform | UpdateFlags::Cursor);
    const auto planeBuilds = planes.GetWorldBoundsBuildCount();
    for (int index = 0; index < 100; ++index) {
        params.cursor[0] = static_cast<double>(index) * 0.01;
        (void)planes.SetVisualState(params, UpdateFlags::Cursor);
    }
    const bool isPlaneCursorCached =
        planes.GetWorldBoundsBuildCount() == planeBuilds;
    params.modelMatrix[3] = 2.0;
    const bool isPlaneTransformSet = planes.SetVisualState(
        params, UpdateFlags::Transform);
    const bool isPlaneTransformOnce =
        planes.GetWorldBoundsBuildCount() == planeBuilds + 1;
    image->Modified();
    const bool isPlaneInputRefresh = planes.SetVisualState(
        params, UpdateFlags::Cursor);
    const bool isPlaneInputInvalidated =
        planes.GetWorldBoundsBuildCount() == planeBuilds + 2;
    const bool isPlaneInputCachedAgain = planes.SetVisualState(
        params, UpdateFlags::Cursor)
        && planes.GetWorldBoundsBuildCount() == planeBuilds + 2;

    SliceStrategy slice(Orientation::Top_down);
    slice.SetInputData(image);
    const bool isSliceInitial = slice.SetVisualState(
        params, UpdateFlags::Transform | UpdateFlags::Cursor);
    const auto sliceBounds = slice.GetWorldBoundsBuildCount();
    const auto sliceInverse = slice.GetInverseBuildCount();
    for (int index = 0; index < 100; ++index) {
        params.cursor[1] = static_cast<double>(index) * 0.01;
        (void)slice.SetVisualState(params, UpdateFlags::Cursor);
    }
    const bool isSliceCursorCached =
        slice.GetWorldBoundsBuildCount() == sliceBounds
        && slice.GetInverseBuildCount() == sliceInverse;
    params.modelMatrix[7] = -1.0;
    const bool isSliceTransformSet = slice.SetVisualState(
        params, UpdateFlags::Transform);
    const bool isSliceTransformOnce =
        slice.GetWorldBoundsBuildCount() == sliceBounds + 1
        && slice.GetInverseBuildCount() == sliceInverse + 1;
    image->Modified();
    const bool isSliceInputRefresh = slice.SetVisualState(
        params, UpdateFlags::Cursor);
    const bool isSliceInputInvalidated =
        slice.GetWorldBoundsBuildCount() == sliceBounds + 2
        && slice.GetInverseBuildCount() == sliceInverse + 2;
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    const int oldDepthPeeling = renderer->GetUseDepthPeeling();
    slice.AttachRenderer(renderer);
    const bool isEnvironmentUnchanged =
        renderer->GetUseDepthPeeling() == oldDepthPeeling;
    slice.DetachRenderer(renderer);

    failureCount += GetCaseResult(
        isPlanesInitial && planeBuilds == 1
            && isPlaneCursorCached
            && isPlaneTransformSet && isPlaneTransformOnce
            && isPlaneInputRefresh && isPlaneInputInvalidated
            && isPlaneInputCachedAgain
            && isSliceInitial && sliceBounds == 1 && sliceInverse == 1
            && isSliceCursorCached
            && isSliceTransformSet && isSliceTransformOnce
            && isSliceInputRefresh && isSliceInputInvalidated
            && isEnvironmentUnchanged,
        "Slice and colored planes reuse transform caches on cursor-only updates")
        ? 0 : 1;
    return failureCount;
}

int GetInteractionPeelingSnapshotFailCount()
{
    int failureCount = 0;
    const auto isClose = [](double left, double right) {
        return std::abs(left - right) < 1.0e-9;
    };
    const auto isPeeling = [&](vtkRenderer* renderer, int peels, double occlusion) {
        return renderer && renderer->GetMaximumNumberOfPeels() == peels
            && isClose(renderer->GetOcclusionRatio(), occlusion);
    };
    // 1) 自定义非 4/0 值：交互期 2/0.5，静止恢复 7/0.2。
    {
        IsoSurfaceStrategy strategy;
        vtkSmartPointer<vtkRenderer> renderer = vtkSmartPointer<vtkRenderer>::New();
        renderer->SetUseDepthPeeling(1);
        renderer->SetMaximumNumberOfPeels(7);
        renderer->SetOcclusionRatio(0.2);
        strategy.AttachRenderer(renderer);
        RenderParams params;
        params.isInteracting = true;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        const bool lowered = isPeeling(renderer, 2, 0.5);
        params.isInteracting = false;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        failureCount += GetCaseResult(lowered && isPeeling(renderer, 7, 0.2),
            "Interaction peeling restores custom renderer peels/occlusion") ? 0 : 1;
    }
    // 2) 交互中关闭深度剥离，静止仍按快照恢复参数。
    {
        IsoSurfaceStrategy strategy;
        vtkSmartPointer<vtkRenderer> renderer = vtkSmartPointer<vtkRenderer>::New();
        renderer->SetUseDepthPeeling(1);
        renderer->SetMaximumNumberOfPeels(7);
        renderer->SetOcclusionRatio(0.2);
        strategy.AttachRenderer(renderer);
        RenderParams params;
        params.isInteracting = true;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        const bool lowered = isPeeling(renderer, 2, 0.5);
        renderer->SetUseDepthPeeling(0);
        params.isInteracting = false;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        failureCount += GetCaseResult(lowered && isPeeling(renderer, 7, 0.2),
            "Interaction peeling restores snapshot after depth peeling is disabled") ? 0 : 1;
    }
    // 3) 重复 Attach 同一 renderer 不能清掉已有快照。
    {
        IsoSurfaceStrategy strategy;
        vtkSmartPointer<vtkRenderer> renderer = vtkSmartPointer<vtkRenderer>::New();
        renderer->SetUseDepthPeeling(1);
        renderer->SetMaximumNumberOfPeels(7);
        renderer->SetOcclusionRatio(0.2);
        strategy.AttachRenderer(renderer);
        RenderParams params;
        params.isInteracting = true;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        strategy.AttachRenderer(renderer);
        params.isInteracting = false;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        failureCount += GetCaseResult(isPeeling(renderer, 7, 0.2),
            "Repeated attach with the same renderer keeps the peeling snapshot") ? 0 : 1;
    }
    // 4) 换 renderer 前先恢复旧 renderer，新 renderer 按自己的值快照。
    {
        IsoSurfaceStrategy strategy;
        vtkSmartPointer<vtkRenderer> first = vtkSmartPointer<vtkRenderer>::New();
        first->SetUseDepthPeeling(1);
        first->SetMaximumNumberOfPeels(7);
        first->SetOcclusionRatio(0.2);
        vtkSmartPointer<vtkRenderer> second = vtkSmartPointer<vtkRenderer>::New();
        second->SetUseDepthPeeling(1);
        second->SetMaximumNumberOfPeels(9);
        second->SetOcclusionRatio(0.1);
        strategy.AttachRenderer(first);
        RenderParams params;
        params.isInteracting = true;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        const bool firstLowered = isPeeling(first, 2, 0.5);
        strategy.AttachRenderer(second);
        const bool oldRestored = isPeeling(first, 7, 0.2);
        const bool secondUntouched = isPeeling(second, 9, 0.1);
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        const bool secondLowered = isPeeling(second, 2, 0.5);
        params.isInteracting = false;
        (void)strategy.SetVisualState(params, UpdateFlags::RenderRate);
        failureCount += GetCaseResult(firstLowered && oldRestored && secondUntouched
            && secondLowered && isPeeling(second, 9, 0.1),
            "Switching renderer restores the previous snapshot and snapshots the new one") ? 0 : 1;
    }
    return failureCount;
}

class UploadFenceProbe final : public SharedUploadContext::Fence {
public:
    bool IsSignaled() const override { return signaled; }
    bool Wait(int timeoutMs) override
    {
        lastTimeoutMs = timeoutMs;
        return signaled;
    }

    bool signaled = false;
    int lastTimeoutMs = -1;
};

class UploadContextProbe final : public SharedUploadContext {
public:
    bool IsAvailable() const override { return available && !stopped; }
    bool Start() override { return available && !stopped; }
    std::shared_ptr<Fence> Submit(std::vector<BufferUpload> uploads) override
    {
        ++submits;
        for (const auto& upload : uploads) {
            if (upload.kind == BufferKind::Index) {
                lastIndexHandle = upload.handle;
                lastIndexData = upload.data;
                lastIndexSize = upload.size;
            }
        }
        if (rejectSubmits > 0) {
            --rejectSubmits;
            ++rejectedSubmits;
            return nullptr;
        }
        lastFence = std::make_shared<UploadFenceProbe>();
        return lastFence;
    }
    void Stop() override
    {
        ++stops;
        stopped = true;
    }

    bool available = true;
    bool stopped = false;
    int submits = 0;
    int rejectSubmits = 0;
    int rejectedSubmits = 0;
    int stops = 0;
    std::uint32_t lastIndexHandle = 0;
    const void* lastIndexData = nullptr;
    std::size_t lastIndexSize = 0;
    std::shared_ptr<UploadFenceProbe> lastFence;
};

int GetSharedUploadContextFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    const auto request1 = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0.0);
    const auto request2 = GetIsoRequest(image, 2, VolumeQuality::Ultra, 0.5);
    const auto request3 = GetIsoRequest(image, 3, VolumeQuality::Ultra, 0.8);
    const auto product1 = IsoSurfaceProductBuilder().BuildProduct(
        request1, RenderTaskToken{}).product;
    const auto product2 = IsoSurfaceProductBuilder().BuildProduct(
        request2, RenderTaskToken{}).product;
    const auto product3 = IsoSurfaceProductBuilder().BuildProduct(
        request3, RenderTaskToken{}).product;
    if (!product1 || !product2 || !product3) {
        return GetCaseResult(false,
            "Shared upload fixture builds three iso products") ? 0 : 1;
    }

    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) { return lane->Start(std::move(work)); });
    auto provider = std::make_shared<UploadContextProbe>();
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    services->uploadContext = provider;
    IsoSurfaceStrategy strategy(services);
    RenderParams params;
    params.isoQuality = VolumeQuality::Ultra;
    params.isoValue = 0.0;
    const auto commit = [&](const IsoSurfaceBuildRequest& request,
                            const std::shared_ptr<const IsoSurfaceProduct>& product) {
        return resources->SetIsoSurfaceProduct(request.key, product)
            && strategy.SetRenderInputStamp(request.key.inputStamp)
            && strategy.SetVisualState(params,
                UpdateFlags::Quality | UpdateFlags::IsoValue)
            && strategy.SetInputData(image, nullptr)
            && strategy.SetProductCommit();
    };
    auto renderer1 = vtkSmartPointer<vtkRenderer>::New();
    auto window1 = vtkSmartPointer<vtkRenderWindow>::New();
    window1->SetOffScreenRendering(1);
    window1->SetSize(64, 64);
    window1->SetMultiSamples(0);
    window1->AddRenderer(renderer1);
    bool valid = commit(request1, product1);
    strategy.AttachRenderer(renderer1);
    renderer1->GetActiveCamera()->SetPosition(20, 18, 22);
    renderer1->ResetCamera();
    window1->Render();
    // 首帧由 VTK 建立 A 组；共享上传应在下一帧初始化。
    window1->Render();
    const int submitsAfterInit = provider->submits;
    params.isoValue = 0.5;
    valid = commit(request2, product2) && valid;
    window1->Render();
    const bool didSubmit = provider->submits == submitsAfterInit + 1;
    auto* pendingFence = provider->lastFence.get();

    auto renderer2 = vtkSmartPointer<vtkRenderer>::New();
    auto window2 = vtkSmartPointer<vtkRenderWindow>::New();
    window2->SetOffScreenRendering(1);
    window2->SetSize(64, 64);
    window2->SetMultiSamples(0);
    window2->AddRenderer(renderer2);
    strategy.AttachRenderer(renderer2);
    renderer2->GetActiveCamera()->SetPosition(20, 18, 22);
    renderer2->ResetCamera();
    const auto rebindStart = std::chrono::steady_clock::now();
    window2->Render();
    const auto rebindMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - rebindStart).count();
    const bool isBounded = pendingFence
        && pendingFence->lastTimeoutMs == 100 && rebindMs < 1000;

    params.isoValue = 0.8;
    const int submitsAfterFallback = provider->submits;
    valid = commit(request3, product3) && valid;
    window2->Render();
    const bool isNoResubmit = provider->submits == submitsAfterFallback;
    failures += GetCaseResult(valid && didSubmit && isBounded && isNoResubmit,
        "Shared upload waits boundedly on context rebind, falls back and stops submitting") ? 0 : 1;
    return failures;
}

int GetSharedUploadContextSwitchFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    const auto request1 = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0.0);
    const auto request2 = GetIsoRequest(image, 2, VolumeQuality::Ultra, 0.5);
    const auto request3 = GetIsoRequest(image, 3, VolumeQuality::Ultra, 0.8);
    const auto product1 = IsoSurfaceProductBuilder().BuildProduct(
        request1, RenderTaskToken{}).product;
    const auto product2 = IsoSurfaceProductBuilder().BuildProduct(
        request2, RenderTaskToken{}).product;
    const auto product3 = IsoSurfaceProductBuilder().BuildProduct(
        request3, RenderTaskToken{}).product;
    if (!product1 || !product2 || !product3) {
        return GetCaseResult(false,
            "Shared upload context-switch fixture builds three iso products") ? 0 : 1;
    }

    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) { return lane->Start(std::move(work)); });
    auto provider = std::make_shared<UploadContextProbe>();
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    services->uploadContext = provider;
    IsoSurfaceStrategy strategy(services);
    RenderParams params;
    params.isoQuality = VolumeQuality::Ultra;
    params.isoValue = 0.0;
    const auto commit = [&](const IsoSurfaceBuildRequest& request,
                            const std::shared_ptr<const IsoSurfaceProduct>& product) {
        return resources->SetIsoSurfaceProduct(request.key, product)
            && strategy.SetRenderInputStamp(request.key.inputStamp)
            && strategy.SetVisualState(params,
                UpdateFlags::Quality | UpdateFlags::IsoValue)
            && strategy.SetInputData(image, nullptr)
            && strategy.SetProductCommit();
    };
    auto renderer1 = vtkSmartPointer<vtkRenderer>::New();
    auto window1 = vtkSmartPointer<vtkRenderWindow>::New();
    window1->SetOffScreenRendering(1);
    window1->SetSize(64, 64);
    window1->SetMultiSamples(0);
    window1->AddRenderer(renderer1);
    bool valid = commit(request1, product1);
    strategy.AttachRenderer(renderer1);
    renderer1->GetActiveCamera()->SetPosition(20, 18, 22);
    renderer1->ResetCamera();
    window1->Render();
    window1->Render();
    const int submitsAfterInit = provider->submits;

    // 让一份上传在途，再切换 render window：CheckSharedUploadContext 必须
    // 识别上下文变化并永久回退（先有界等待 fence，再停止提交）。
    params.isoValue = 0.5;
    valid = commit(request2, product2) && valid;
    window1->Render();
    const bool didSubmit = provider->submits == submitsAfterInit + 1;
    auto* pendingFence = provider->lastFence.get();

    auto renderer2 = vtkSmartPointer<vtkRenderer>::New();
    auto window2 = vtkSmartPointer<vtkRenderWindow>::New();
    window2->SetOffScreenRendering(1);
    window2->SetSize(64, 64);
    window2->SetMultiSamples(0);
    window2->AddRenderer(renderer2);
    strategy.AttachRenderer(renderer2);
    renderer2->GetActiveCamera()->SetPosition(20, 18, 22);
    renderer2->ResetCamera();
    window2->Render();
    const bool isSwitchDetected = pendingFence
        && pendingFence->lastTimeoutMs == 100;
    const int submitsAfterSwitch = provider->submits;

    // 新窗口上继续提交不得恢复共享上传。
    params.isoValue = 0.8;
    valid = commit(request3, product3) && valid;
    window2->Render();
    window2->Render();
    const bool isStoppedOnNewWindow = provider->submits == submitsAfterSwitch;

    // 切回旧窗口也不得恢复：回退是永久的，不是按窗口临时禁用。
    strategy.AttachRenderer(renderer1);
    window1->Render();
    window1->Render();
    const bool isStoppedOnOldWindow = provider->submits == submitsAfterSwitch;

    failures += GetCaseResult(valid && didSubmit && isSwitchDetected
            && isStoppedOnNewWindow && isStoppedOnOldWindow,
        "Context switch permanently falls back and never resumes shared upload") ? 0 : 1;
    return failures;
}

int GetSharedUploadRetryFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    const auto request1 = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0.0);
    const auto request2 = GetIsoRequest(image, 2, VolumeQuality::Ultra, 0.5);
    const auto request3 = GetIsoRequest(image, 3, VolumeQuality::Ultra, 0.8);
    const auto product1 = IsoSurfaceProductBuilder().BuildProduct(
        request1, RenderTaskToken{}).product;
    const auto product2 = IsoSurfaceProductBuilder().BuildProduct(
        request2, RenderTaskToken{}).product;
    const auto product3 = IsoSurfaceProductBuilder().BuildProduct(
        request3, RenderTaskToken{}).product;
    if (!product1 || !product2 || !product3) {
        return GetCaseResult(false,
            "Shared upload retry fixture builds three iso products") ? 0 : 1;
    }

    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) { return lane->Start(std::move(work)); });
    auto provider = std::make_shared<UploadContextProbe>();
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    services->uploadContext = provider;
    IsoSurfaceStrategy strategy(services);
    RenderParams params;
    params.isoQuality = VolumeQuality::Ultra;
    params.isoValue = 0.0;
    const auto commit = [&](const IsoSurfaceBuildRequest& request,
                            const std::shared_ptr<const IsoSurfaceProduct>& product) {
        return resources->SetIsoSurfaceProduct(request.key, product)
            && strategy.SetRenderInputStamp(request.key.inputStamp)
            && strategy.SetVisualState(params,
                UpdateFlags::Quality | UpdateFlags::IsoValue)
            && strategy.SetInputData(image, nullptr)
            && strategy.SetProductCommit();
    };
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);
    window->SetSize(64, 64);
    window->SetMultiSamples(0);
    window->AddRenderer(renderer);
    bool valid = commit(request1, product1);
    strategy.AttachRenderer(renderer);
    renderer->GetActiveCamera()->SetPosition(20, 18, 22);
    renderer->ResetCamera();
    window->Render();
    window->Render();
    const int submitsAfterInit = provider->submits;

    params.isoValue = 0.5;
    valid = commit(request2, product2) && valid;
    // 队列满：第一次 Submit 返回 nullptr，但索引已被 take，必须保留重投。
    provider->rejectSubmits = 1;
    window->Render();
    const bool isRejected = provider->submits == submitsAfterInit + 1
        && provider->rejectedSubmits == 1;
    const auto rejectedData = provider->lastIndexData;
    const auto rejectedSize = provider->lastIndexSize;
    window->Render();
    const bool isRetried = provider->submits == submitsAfterInit + 2
        && provider->lastIndexData == rejectedData
        && provider->lastIndexSize == rejectedSize;
    auto* retryFence = provider->lastFence.get();
    const bool isPendingAfterRetry = retryFence != nullptr;
    if (retryFence) retryFence->signaled = true;
    window->Render();
    params.isoValue = 0.8;
    valid = commit(request3, product3) && valid;
    window->Render();
    const bool isStillShared = provider->submits == submitsAfterInit + 3;
    failures += GetCaseResult(valid && isRejected && isRetried
            && isPendingAfterRetry && isStillShared,
        "Shared upload retries a queue-full submit with the retained index buffer") ? 0 : 1;
    return failures;
}

int GetSharedUploadInFlightReleaseFailCount()
{
    int failures = 0;
    auto image = BuildIsoImage();
    const auto request1 = GetIsoRequest(image, 1, VolumeQuality::Ultra, 0.0);
    const auto request2 = GetIsoRequest(image, 2, VolumeQuality::Ultra, 0.5);
    const auto request3 = GetIsoRequest(image, 3, VolumeQuality::Ultra, 0.8);
    const auto request4 = GetIsoRequest(image, 4, VolumeQuality::Ultra, 0.2);
    const auto product1 = IsoSurfaceProductBuilder().BuildProduct(
        request1, RenderTaskToken{}).product;
    const auto product2 = IsoSurfaceProductBuilder().BuildProduct(
        request2, RenderTaskToken{}).product;
    const auto product3 = IsoSurfaceProductBuilder().BuildProduct(
        request3, RenderTaskToken{}).product;
    const auto product4 = IsoSurfaceProductBuilder().BuildProduct(
        request4, RenderTaskToken{}).product;
    if (!product1 || !product2 || !product3 || !product4) {
        return GetCaseResult(false,
            "Shared upload in-flight release fixture builds four iso products") ? 0 : 1;
    }

    auto lane = std::make_shared<ManualRenderLane>();
    auto resources = std::make_shared<RenderResourceCoordinator>(
        [lane](RenderLaneWork work) { return lane->Start(std::move(work)); });
    auto provider = std::make_shared<UploadContextProbe>();
    auto services = std::make_shared<RenderStrategyServices>();
    services->resources = resources;
    services->uploadContext = provider;
    IsoSurfaceStrategy strategy(services);
    RenderParams params;
    params.isoQuality = VolumeQuality::Ultra;
    params.isoValue = 0.0;
    const auto commit = [&](const IsoSurfaceBuildRequest& request,
                            const std::shared_ptr<const IsoSurfaceProduct>& product) {
        return resources->SetIsoSurfaceProduct(request.key, product)
            && strategy.SetRenderInputStamp(request.key.inputStamp)
            && strategy.SetVisualState(params,
                UpdateFlags::Quality | UpdateFlags::IsoValue)
            && strategy.SetInputData(image, nullptr)
            && strategy.SetProductCommit();
    };
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);
    window->SetSize(64, 64);
    window->SetMultiSamples(0);
    window->AddRenderer(renderer);
    bool valid = commit(request1, product1);
    strategy.AttachRenderer(renderer);
    renderer->GetActiveCamera()->SetPosition(20, 18, 22);
    renderer->ResetCamera();
    window->Render();
    window->Render();
    const int submitsAfterInit = provider->submits;

    // 第一次后台提交完成：activeSet 切到 1，下一份上传目标变成 A 组。
    params.isoValue = 0.5;
    valid = commit(request2, product2) && valid;
    window->Render();
    const bool isFirstSubmitted = provider->submits == submitsAfterInit + 1;
    auto* firstFence = provider->lastFence.get();
    if (firstFence) firstFence->signaled = true;
    window->Render();
    params.isoValue = 0.8;
    valid = commit(request3, product3) && valid;
    window->Render();
    const bool isASetInFlight = provider->submits == submitsAfterInit + 2;
    auto* inFlightFence = provider->lastFence.get();

    // activeSet=1 时在途目标是 A 组：释放图形资源必须等待 fence 超时后
    // 保留真正的在途组（A 组此时必须已是自有对象），不能先 move 固定 B 组。
    auto* actor = vtkActor::SafeDownCast(strategy.GetMainProp());
    auto* mapper = actor ? actor->GetMapper() : nullptr;
    const auto releaseStart = std::chrono::steady_clock::now();
    if (mapper) mapper->ReleaseGraphicsResources(window);
    const auto releaseMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - releaseStart).count();
    const bool isBounded = mapper && inFlightFence
        && inFlightFence->lastTimeoutMs == 100 && releaseMs < 1000;

    // 释放后策略状态完整复位：重新初始化并继续走共享上传。
    window->Render();
    params.isoValue = 0.2;
    valid = commit(request4, product4) && valid;
    window->Render();
    const bool isReinitialized = provider->submits == submitsAfterInit + 3;
    failures += GetCaseResult(valid && isFirstSubmitted && isASetInFlight
            && isBounded && isReinitialized,
        "Shared upload releases in-flight A-set safely and reinitializes") ? 0 : 1;
    return failures;
}

int GetSharedUploadTopologyFailCount()
{
    HostCoreServices core;
    core.sharedDataMgr = std::make_shared<RawVolumeDataManager>();
    core.sharedStateBroadcaster =
        std::make_shared<SharedStateBroadcaster>();
    core.sharedState = std::make_shared<SharedInteractionState>(
        core.sharedStateBroadcaster);
    const auto makeView = [](const char* id) {
        auto window = vtkSmartPointer<vtkRenderWindow>::New();
        auto interactor = vtkSmartPointer<vtkRenderWindowInteractor>::New();
        window->SetInteractor(interactor);
        interactor->SetRenderWindow(window);
        HostRenderViewConfig view;
        view.id = id;
        view.role = HostRenderViewRole::Primary3D;
        view.renderWindow = window;
        return view;
    };
    HostViewRuntimeRegistry views;
    auto provider = std::make_shared<UploadContextProbe>();
    const bool isInjected = views.SetSharedUploadContexts(
        { { "shared-upload-topology", provider } });
    const bool isBuilt = views.Build(
        core, { makeView("shared-upload-topology") });
    const bool isRebuilt = isBuilt && views.Build(
        core, { makeView("shared-upload-topology-rebuilt") });
    const bool isRejectedAfterBuild = !views.SetSharedUploadContexts(
        std::map<std::string, std::shared_ptr<SharedUploadContext>>{});
    const bool isStoppedOnce = provider->stops == 1;
    return GetCaseResult(isInjected && isBuilt && isRebuilt
            && isStoppedOnce && isRejectedAfterBuild,
        "Topology rebuild stops the shared upload provider before replacing views") ? 0 : 1;
}

} // namespace

int GetRenderProductFailCount()
{
    // test-only 精确子集：默认（环境变量为空）仍是完整 render 序列。
    // 未知 token 必须非零失败，不能静默通过。
    const auto subset = GetRenderSubsetEnvironment();
    if (subset.empty()) {
        return GetSharedBuildAndDefaultPolicyFailCount()
            + GetGpuHeadroomFailCount()
            + GetLatestTransitionFailCount()
            + GetWorkingSetFailCount()
            + GetTransitionValueFailCount()
            + GetDefaultStrategyFailCount()
            + GetInteractionPeelingSnapshotFailCount()
            + GetRenderLaneFailCount()
            + GetRenderStopFailCount()
            + GetOptionalCpuBudgetFailCount()
            + GetExecutorLaneFailCount()
            + GetInitialIsoStageFailCount()
            + GetStrategyReuseBarrierFailCount()
            + GetIsoBuilderFailCount()
            + GetIsoStrategyTaskFailCount()
            + GetIsoIndexFailCount()
            + GetSharedUploadContextFailCount()
            + GetSharedUploadContextSwitchFailCount()
            + GetSharedUploadRetryFailCount()
            + GetSharedUploadInFlightReleaseFailCount()
            + GetSharedUploadTopologyFailCount()
            + GetVolumeBuilderFailCount()
            + GetVolumeRangeFailCount()
            + GetVolumeStrategyTaskFailCount()
            + GetVolumePreviewQualitySwitchFailCount()
            + GetVolumePreviewQualityFailureRollbackFailCount()
            + GetVolumePreviewRapidSwitchFailCount()
            + GetVolumePreviewInputChangeFailCount()
            + GetVolumePreviewCancelFailCount()
            + GetVolumePreviewUpgradeFailureTerminalFailCount()
            + GetVolumeUpgradeTeardownFailCount()
            + GetResourceAccountingFailCount()
            + GetSharedCacheAndGpuFailCount()
            + GetCompositeAtomicFailCount()
            + GetSliceTextFailCount()
            + GetSliceAndPlaneCacheFailCount()
            + GetDegenerateReferencePlaneFailCount();
    }
    std::cerr << "[RenderSubset] SUBSET=" << subset << '\n';
    int failures = 0;
    int tokenCount = 0;
    std::size_t begin = 0;
    while (begin <= subset.size()) {
        const auto comma = subset.find(',', begin);
        std::string token = subset.substr(
            begin,
            comma == std::string::npos
                ? std::string::npos : comma - begin);
        const auto first = token.find_first_not_of(" \t");
        const auto last = token.find_last_not_of(" \t");
        token = first == std::string::npos
            ? std::string{} : token.substr(first, last - first + 1);
        if (!token.empty()) {
            ++tokenCount;
            std::cerr << "[RenderSubset] RUN=" << token << '\n';
            if (token == "degenerate-planes") {
                failures += GetDegenerateReferencePlaneFailCount();
            }
            else if (token == "gpu-headroom") {
                failures += GetGpuHeadroomFailCount();
            }
            else if (token == "latest-transition") {
                failures += GetLatestTransitionFailCount();
            }
            else if (token == "volume-strategy") {
                failures += GetVolumeStrategyTaskFailCount();
            }
            else if (token == "preview") {
                std::cerr << "[RenderSubset] RUN=preview-quality-switch\n";
                failures += GetVolumePreviewQualitySwitchFailCount();
                std::cerr << "[RenderSubset] RUN=preview-rollback\n";
                failures += GetVolumePreviewQualityFailureRollbackFailCount();
                std::cerr << "[RenderSubset] RUN=preview-rapid\n";
                failures += GetVolumePreviewRapidSwitchFailCount();
                std::cerr << "[RenderSubset] RUN=preview-input\n";
                failures += GetVolumePreviewInputChangeFailCount();
                std::cerr << "[RenderSubset] RUN=preview-cancel\n";
                failures += GetVolumePreviewCancelFailCount();
                std::cerr << "[RenderSubset] RUN=preview-upgrade-fail\n";
                failures += GetVolumePreviewUpgradeFailureTerminalFailCount();
            }
            else if (token == "preview-quality-switch") {
                failures += GetVolumePreviewQualitySwitchFailCount();
            }
            else if (token == "preview-rollback") {
                failures += GetVolumePreviewQualityFailureRollbackFailCount();
            }
            else if (token == "preview-rapid") {
                failures += GetVolumePreviewRapidSwitchFailCount();
            }
            else if (token == "preview-input") {
                failures += GetVolumePreviewInputChangeFailCount();
            }
            else if (token == "preview-cancel") {
                failures += GetVolumePreviewCancelFailCount();
            }
            else if (token == "preview-upgrade-fail") {
                failures += GetVolumePreviewUpgradeFailureTerminalFailCount();
            }
            else if (token == "upgrade-teardown") {
                failures += GetVolumeUpgradeTeardownFailCount();
            }
            else {
                std::cerr << "[RenderSubset] UNKNOWN=" << token << '\n';
                ++failures;
            }
        }
        if (comma == std::string::npos) break;
        begin = comma + 1;
    }
    if (tokenCount == 0) {
        std::cerr << "[RenderSubset] UNKNOWN=empty\n";
        ++failures;
    }
    std::cerr << "[RenderSubset] DONE failures=" << failures << '\n';
    return failures;
}
