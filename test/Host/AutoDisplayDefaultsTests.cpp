#include "App/Services/AppServiceFactory.h"
#include "App/Services/AppPorts.h"
#include "App/AppState.h"
#include "App/AppStateEvents.h"
#include "Data/DataConverters.h"
#include "Data/DataManager.h"
#include "Data/DataPayloads.h"
#include "Host/LoadCommitCoordinator.h"
#include "Render/Support/BaseVisualStrategy.h"
#include "../../MVVCVTK/src/Data/Support/RobustScalarRangeEstimator.h"

#include <vtkCamera.h>
#include <vtkImageData.h>
#include <vtkCubeSource.h>
#include <vtkDataArray.h>
#include <vtkPlaneSource.h>
#include <vtkPointData.h>
#include <vtkPolyDataMapper.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using ImageFactory = std::function<double(int, int, int)>;

class TestData final : public RawVolumeDataManager {
public:
    using BaseDataManager::SetOwnedImage;

    bool SetImageWithMask(
        vtkSmartPointer<vtkImageData> image,
        vtkSmartPointer<vtkImageData> mask)
    {
        if (!SetLoadImage(std::move(image), std::move(mask))) return false;
        const auto stage = GetLoadStage();
        VtkImageGridSnapshot published;
        return stage && SetLoadCommit(stage, published) && published;
    }
};

class PassiveStrategy final : public BaseVisualStrategy {
public:
    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}
    bool SetProductCommit() override { return true; }
    RenderTransitionState GetTransitionState() const override { return {}; }
};

// 产品替换回归：先在渲染器上挂一个很小的产品（初始等值面碎片），提交后再
// 换成覆盖整个数据的网格；用于验证裁剪范围按数据 bounds 重算而不是锁在碎片上。
class ProductCubeStrategy final : public BaseVisualStrategy {
public:
    explicit ProductCubeStrategy(const std::array<double, 6>& initial)
    {
        m_actor = vtkSmartPointer<vtkActor>::New();
        m_actor->SetMapper(MakeMapper(initial));
        AttachProp(m_actor);
    }

    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}

    void PrepareBox(const std::array<double, 6>& bounds)
    {
        m_pending = bounds;
        m_hasPending = true;
        ++m_requestRevision;
    }

    bool SetProductCommit() override
    {
        if (!m_hasPending) return true;
        m_actor->SetMapper(MakeMapper(m_pending));
        m_activeRevision = m_requestRevision;
        m_hasPending = false;
        return true;
    }

    RenderTransitionState GetTransitionState() const override
    {
        RenderTransitionState state;
        state.status = RenderProductStatus::Active;
        state.stats.activeRevision = m_activeRevision;
        state.stats.requestRevision = m_requestRevision;
        state.stats.isPreview = false;
        return state;
    }

private:
    static vtkSmartPointer<vtkPolyDataMapper> MakeMapper(const std::array<double, 6>& bounds)
    {
        auto source = vtkSmartPointer<vtkCubeSource>::New();
        source->SetBounds(bounds[0], bounds[1], bounds[2], bounds[3], bounds[4], bounds[5]);
        source->Update();
        auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
        mapper->SetInputData(source->GetOutput());
        return mapper;
    }

    vtkSmartPointer<vtkActor> m_actor;
    std::array<double, 6> m_pending{};
    bool m_hasPending = false;
    std::uint64_t m_requestRevision = 0;
    std::uint64_t m_activeRevision = 0;
};

class RenderWindowProbe final : public vtkRenderWindow {
public:
    static RenderWindowProbe* New() { return new RenderWindowProbe; }
    vtkTypeMacro(RenderWindowProbe, vtkRenderWindow);
    void Render() override { ++renderCount; }

    int renderCount = 0;
};

class WorkerGate final : public std::enable_shared_from_this<WorkerGate> {
public:
    std::thread Start(AppWorkerWork work)
    {
        const auto self = shared_from_this();
        {
            const std::lock_guard<std::mutex> lock(mutex);
            ++scheduled;
        }
        return std::thread([self, work = std::move(work)]() mutable {
            {
                std::unique_lock<std::mutex> lock(self->mutex);
                ++self->started;
                self->changed.notify_all();
                self->changed.wait(lock, [&] { return self->released; });
            }
            work();
        });
    }

    bool WaitForWorkers(const Clock::time_point deadline)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_until(lock, deadline, [&] { return started >= scheduled; });
    }

    void Release()
    {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        changed.notify_all();
    }

private:
    std::mutex mutex;
    std::condition_variable changed;
    std::size_t scheduled = 0;
    std::size_t started = 0;
    bool released = false;
};

class OwnerWake final {
public:
    void Notify()
    {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            ++generation;
        }
        changed.notify_all();
    }

    std::uint64_t GetGeneration() const
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return generation;
    }

    bool WaitForChange(const std::uint64_t previous, const Clock::time_point deadline)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_until(lock, deadline, [&] { return generation != previous; });
    }

    bool WaitForGeneration(const std::uint64_t target, const Clock::time_point deadline)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_until(lock, deadline, [&] { return generation >= target; });
    }

private:
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::uint64_t generation = 0;
};

class CaptureCerr final {
public:
    CaptureCerr() : previous(std::cerr.rdbuf(buffer.rdbuf())) {}
    ~CaptureCerr() { std::cerr.rdbuf(previous); std::cerr << buffer.str(); }
    std::string Text() const { return buffer.str(); }

private:
    std::ostringstream buffer;
    std::streambuf* previous;
};

vtkSmartPointer<vtkImageData> MakeImage(const ImageFactory& valueAt, const int side = 16)
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(4, 4 + side - 1, -2, -2 + side - 1, 1, side);
    image->SetSpacing(2.0, 3.0, 4.0);
    image->SetOrigin(10.0, 20.0, 30.0);
    const double direction[9]{0.0, -1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0};
    image->SetDirectionMatrix(direction);
    image->AllocateScalars(VTK_FLOAT, 1);
    auto* values = static_cast<float*>(image->GetScalarPointer());
    if (!values) return nullptr;
    for (int z = 0; z < side; ++z)
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                values[x + side * (y + side * z)] = static_cast<float>(valueAt(x, y, z));
    image->GetPointData()->GetScalars()->Modified();
    image->Modified();
    return image;
}

vtkSmartPointer<vtkImageData> MakeBimodalImage()
{
    return MakeImage([](const int x, const int y, const int z) {
        if (x == 2 && y == 2 && z == 2) return -900.0;
        return x < 8 ? 0.0 : 1000.0;
    });
}

vtkSmartPointer<vtkImageData> MakeShiftedBimodalImage()
{
    return MakeImage([](const int x, const int y, const int z) {
        if (x == 2 && y == 2 && z == 2) return -800.0;
        return x < 8 ? 100.0 : 1100.0;
    });
}

// 背景占绝对多数、材料集中在高值、另有极少数离群极大值：稳健值域
// [937.5, 1171.875] 与完整值域 [0, 60000] 明显不同，可用于区分两条路径。
vtkSmartPointer<vtkImageData> MakeBackgroundDominantImage(const int side = 24)
{
    auto image = MakeImage([&](const int x, const int, const int) {
        return x < side - 4 ? 0.0 : 1000.0;
    }, side);
    if (!image) return nullptr;
    auto* values = static_cast<float*>(image->GetScalarPointer());
    if (!values) return nullptr;
    values[0] = 60000.0f;
    values[1] = 60000.0f;
    image->GetPointData()->GetScalars()->Modified();
    image->Modified();
    return image;
}

vtkSmartPointer<vtkImageData> MakeValidityMask(vtkImageData* image)
{
    if (!image) return nullptr;
    auto mask = vtkSmartPointer<vtkImageData>::New();
    mask->CopyStructure(image);
    mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* bytes = static_cast<unsigned char*>(mask->GetScalarPointer());
    if (!bytes) return nullptr;
    std::fill_n(bytes, image->GetNumberOfPoints(), static_cast<unsigned char>(255));
    bytes[1] = 0;
    mask->GetPointData()->GetScalars()->Modified();
    mask->Modified();
    return mask;
}

bool SetBimodalSource(TestData& data, vtkSmartPointer<vtkImageData> image = {})
{
    if (!image) image = MakeBimodalImage();
    auto mask = MakeValidityMask(image);
    return mask && data.SetImageWithMask(std::move(image), std::move(mask));
}

bool SetBackgroundDominantSource(TestData& data)
{
    auto image = MakeBackgroundDominantImage();
    if (!image) return false;
    auto mask = MakeValidityMask(image);
    return mask && data.SetImageWithMask(std::move(image), std::move(mask));
}

bool SetShiftedBimodalSource(TestData& data)
{
    auto image = MakeShiftedBimodalImage();
    auto mask = MakeValidityMask(image);
    return mask && data.SetImageWithMask(std::move(image), std::move(mask));
}

vtkSmartPointer<vtkImageData> MakeSinglePeakImage()
{
    // 每个粗桶都有连续支持，避免稀疏离散灰阶本身产生多个分离尖峰。
    // 两端各至少 17 个体素，使范围探测的最多 16 个修剪不改变 [0,511]。
    constexpr std::size_t sampleCount = 32U * 32U * 32U;
    std::array<double, 512> density{};
    double total = 0;
    for (std::size_t i = 0; i < density.size(); ++i) {
        const double position = (static_cast<double>(i) - 255.5) / 80.0;
        density[i] = std::exp(-0.5 * position * position);
        total += density[i];
    }
    std::array<std::size_t, 512> populations{};
    std::size_t assigned = 0;
    for (std::size_t i = 0; i < populations.size() / 2; ++i) {
        const auto count = 17 + static_cast<std::size_t>((sampleCount - 17 * populations.size()) * density[i] / total);
        populations[i] = populations[populations.size() - 1 - i] = count;
        assigned += 2 * count;
    }
    for (std::size_t i = 0; assigned < sampleCount; ++i, assigned += 2) {
        ++populations[i % 256];
        ++populations[511 - i % 256];
    }
    std::vector<float> values;
    values.reserve(sampleCount);
    for (std::size_t i = 0; i < populations.size(); ++i)
        values.insert(values.end(), populations[i], static_cast<float>(i));
    std::size_t index = 0;
    return MakeImage([&](const int, const int, const int) { return values[index++]; }, 32);
}

class RuntimeFixture final {
public:
    RuntimeFixture(
        std::shared_ptr<TestData> source,
        std::shared_ptr<HistogramConverter> converter,
        bool holdWorkers = true,
        std::shared_ptr<SharedInteractionState> sharedState = nullptr,
        std::shared_ptr<SharedStateBroadcaster> sharedEvents = nullptr,
        std::function<std::shared_ptr<AbstractVisualStrategy>(VizMode)> customStrategy = {})
        : data(std::move(source)), histogram(std::move(converter)), gate(std::make_shared<WorkerGate>())
    {
        AppServiceArgs args;
        args.dataManager = data;
        // 多视图共享同一会话状态；单视图夹具自建状态。
        events = sharedEvents ? std::move(sharedEvents)
                              : std::make_shared<SharedStateBroadcaster>();
        state = sharedState ? std::move(sharedState)
                            : std::make_shared<SharedInteractionState>(events);
        args.interactionState = state;
        args.eventSource = events;
        args.histogram = histogram;
        args.onWorkAvailable = [wake = wake] { wake->Notify(); };
        if (holdWorkers) {
            args.workerStart = [workers = gate](AppWorkerWork work) {
                return workers->Start(std::move(work));
            };
        }
        if (customStrategy) {
            args.strategyCreate = std::move(customStrategy);
        }
        else {
            args.strategyCreate = [count = strategyCreations](const VizMode) -> std::shared_ptr<AbstractVisualStrategy> {
                ++*count;
                return std::make_shared<PassiveStrategy>();
            };
        }
        ports = CreateAppPorts(std::move(args));
        if (holdWorkers && !gate->WaitForWorkers(Clock::now() + std::chrono::seconds(5))) {
            gate->Release();
            if (ports.taskControl) {
                (void)ports.taskControl->SetTaskStopping();
                (void)ports.taskControl->StopTasks(Clock::now() + std::chrono::seconds(5));
            }
            throw std::runtime_error("app task workers did not reach the controlled gate");
        }

        renderer = vtkSmartPointer<vtkRenderer>::New();
        window = vtkSmartPointer<RenderWindowProbe>::New();
        if (!ports.renderBind->SetRenderTarget(window, renderer))
            throw std::runtime_error("passive render target binding failed");
    }

    ~RuntimeFixture()
    {
        // 析构执行器前先释放门，断言提前失败也不能留下阻塞的所属工作线程。
        gate->Release();
        if (ports.taskControl) {
            (void)ports.taskControl->SetTaskStopping();
            (void)ports.taskControl->StopTasks(Clock::now() + std::chrono::seconds(5));
        }
    }

    bool SetExplicitView()
    {
        PreInitConfig config;
        config.vizMode = VizMode::IsoSurface;
        config.hasIso = true;
        config.isoThreshold = 123.0;
        config.hasWindowLevel = true;
        config.windowLevel = {77.0, 66.0};
        config.hasVolumeTransferFunction = true;
        config.volumeTransferFunction = MakeExplicitTransferFunction();
        return ports.app.view->SetViewConfig(config);
    }

    static VolumeTransferFunction MakeExplicitTransferFunction()
    {
        VolumeTransferFunction transfer;
        transfer.colorNodes = {{-900.0, 0.1, 0.2, 0.3}, {1000.0, 0.8, 0.7, 0.6}};
        transfer.opacityNodes = {{-900.0, 0.0}, {1000.0, 0.75}};
        return transfer;
    }

    bool BeginCandidate(
        const VtkImageGridSnapshot& snapshot,
        const std::uint64_t revision)
    {
        if (ports.dataStage->StartDataStage(snapshot, revision) != DataStageStatus::Preparing)
            return false;
        const auto ready = ports.dataStage->SetDataStageReady(snapshot, revision);
        return ready == DataStageStatus::Ready;
    }

    bool CommitCandidate(const VtkImageGridSnapshot& snapshot, const std::uint64_t revision)
    {
        if (!ports.dataStage->SetViewStage(snapshot, revision)) return false;
        ports.dataStage->SetDataStageComplete(revision);
        // 完整 owner 更新只接纳独立默认候选；所有 worker 仍可被 gate 阻塞。
        (void)ports.interaction.update->SendUpdates();
        return true;
    }

    bool WaitForPresentation(const DataRevisionRef& revision)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        for (;;) {
            const auto before = wake->GetGeneration();
            (void)ports.interaction.update->SendUpdates();
            const auto state = ports.app.view->GetViewState();
            if (GetPeakResult() && state.dataRevision == revision && !state.isPresentationPending) return true;
            if (!wake->WaitForChange(before, deadline)) return false;
            if (Clock::now() >= deadline) return false;
        }
    }

    bool WaitForValues(
        const DataRevisionRef& revision,
        const double iso,
        const double width,
        const double center)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        for (;;) {
            const auto before = wake->GetGeneration();
            (void)ports.interaction.update->SendUpdates();
            const auto state = ports.app.view->GetViewState();
            if (GetPeakResult() && state.dataRevision == revision && !state.isPresentationPending
                && state.isoThreshold == iso && state.windowLevel.windowWidth == width
                && state.windowLevel.windowCenter == center) return true;
            if (!wake->WaitForChange(before, deadline)) return false;
            if (Clock::now() >= deadline) return false;
        }
    }

    bool WaitForPeakCompletion()
    {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        for (;;) {
            const auto before = wake->GetGeneration();
            if (GetPeakResult()) return true;
            if (!wake->WaitForChange(before, deadline)) return false;
            if (Clock::now() >= deadline) return false;
            if (wake->GetGeneration() == before) continue;
        }
    }

    // 后台稳健值域只改默认传递函数；等首节点标量到位即表示迟到结果已被应用。
    bool WaitForDefaultTransfer(
        const DataRevisionRef& revision,
        const double firstScalar,
        const std::size_t nodeCount)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        for (;;) {
            const auto before = wake->GetGeneration();
            (void)ports.interaction.update->SendUpdates();
            const auto state = ports.app.view->GetViewState();
            const auto& nodes = state.volumeTransferFunction.opacityNodes;
            if (state.dataRevision == revision && nodes.size() == nodeCount
                && !nodes.empty() && nodes.front().scalar == firstScalar) {
                return true;
            }
            if (Clock::now() >= deadline) return false;
            if (!wake->WaitForChange(before, deadline) && Clock::now() >= deadline)
                return false;
        }
    }

    std::optional<AutoIsoResult> GetPeakResult() const
    {
        const auto stamp = ports.featureView->GetRenderInputStamp();
        if (!stamp) return {};
        const auto snapshot = data->GetImageGrid(data->GetDataGraph(), stamp->dataRevision);
        const auto payload = snapshot
            ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(snapshot->data->payload) : nullptr;
        if (!payload) return {};
        std::shared_ptr<AutoIsoTask> task;
        // 只领取已有的请求/缓存；测试观察不允许启动计算。
        const auto admission = histogram->StartAutoIso(stamp->dataRevision, payload,
            [](RenderLaneWork) { return TaskAdmissionResult::InvalidRequest; }, task);
        return admission == TaskAdmissionResult::Accepted && task ? task->GetResult() : std::nullopt;
    }

    std::shared_ptr<TestData> data;
    std::shared_ptr<HistogramConverter> histogram;
    std::shared_ptr<WorkerGate> gate;
    std::shared_ptr<std::atomic<unsigned>> strategyCreations = std::make_shared<std::atomic<unsigned>>(0);
    std::shared_ptr<OwnerWake> wake = std::make_shared<OwnerWake>();
    std::shared_ptr<SharedStateBroadcaster> events = std::make_shared<SharedStateBroadcaster>();
    std::shared_ptr<SharedInteractionState> state;
    vtkSmartPointer<RenderWindowProbe> window;
    vtkSmartPointer<vtkRenderer> renderer;
    AppFactoryResult ports;
};

bool CheckCommittedInput(RuntimeFixture& fixture, const VtkImageGridSnapshot& snapshot)
{
    const auto state = fixture.ports.app.view->GetViewState();
    const auto input = fixture.ports.featureView->GetRenderInputStamp();
    const auto& model = fixture.ports.interaction.model;
    return snapshot && state.dataRevision == snapshot->data->self && input
        && input->dataRevision == snapshot->data->self
        && model->GetPointVisible({16.0, 28.0, 34.0})
        && !model->GetPointVisible({16.0, 30.0, 34.0})
        && !model->GetPointVisible({16.0, 100.0, 34.0});
}

bool Check(bool condition, const char* message, int& failures)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
}

bool CheckAutomaticValues(
    RuntimeFixture& fixture,
    const double expectedIso,
    const double expectedWidth,
    const double expectedCenter)
{
    const auto state = fixture.ports.app.view->GetViewState();
    return state.isoThreshold == expectedIso
        && state.windowLevel.windowWidth == expectedWidth
        && state.windowLevel.windowCenter == expectedCenter;
}

void TestBimodalDefaultAndCache(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "bimodal source publication", failures);
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture first(data, histogram);
    const auto sourceA = data->GetPrimaryImage();
    Check(bool(sourceA), "bimodal snapshot exists", failures);
    Check(first.BeginCandidate(sourceA, 101), "first source stage becomes ready without histogram work", failures);
    Check(first.CommitCandidate(sourceA, 101), "first source commits while all workers remain gated", failures);
    const auto committedA = first.ports.app.view->GetViewState();
    Check(CheckCommittedInput(first, sourceA)
        && committedA.isoThreshold == 50.0
        && committedA.windowLevel.windowWidth == 1900.0
        && committedA.windowLevel.windowCenter == 50.0,
        "input identity, masked picking, and range midpoint are visible before peak work starts", failures);
    const auto beforeTicks = histogram->GetPeakBuildCount();
    for (int tick = 0; tick < 8; ++tick) (void)first.ports.interaction.update->SendUpdates();
    Check(histogram->GetPeakBuildCount() == beforeTicks
        && CheckCommittedInput(first, sourceA)
        && CheckAutomaticValues(first, 50.0, 1900.0, 50.0),
        "owner ticks do not wait for or rescan a held presentation estimate", failures);
    first.gate->Release();
    Check(first.WaitForPeakCompletion(), "the pure estimate can complete without an owner update", failures);
    (void)first.ports.interaction.update->SendPendingUpdates();
    Check(CheckAutomaticValues(first, 50.0, 1900.0, 50.0),
        "frame freeze consumes no late worker defaults and preserves the frozen presentation", failures);
    Check(first.WaitForValues(sourceA->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "completed bimodal estimate updates ISO and window center to T", failures);
    const auto peakBuilds = histogram->GetPeakBuildCount();
    Check(peakBuilds == beforeTicks,
        "one committed source creates one peak estimate", failures);

    DataReadyState current;
    current.dataRevision = sourceA->data->self;
    current.bindingRevision = sourceA->binding->revision;
    current.scalarRange = { -900.0, 1000.0 };
    current.spacing = { 2.0, 3.0, 4.0 };
    first.state->SetImageDataReady(current);
    bool resetAccepted = false;
    std::thread resetter([&] {
        AppViewUpdate reset;
        reset.windowLevelMode = WindowLevelMode::Auto;
        resetAccepted = first.ports.app.view->SendViewUpdate(reset);
    });
    resetter.join();
    Check(resetAccepted && first.WaitForValues(sourceA->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "a non-owner auto reset returns through owner presentation without reading owner-only peak state", failures);

    RuntimeFixture second(data, histogram);
    auto recordCopy = std::make_shared<DataRevision>(*sourceA->data);
    recordCopy->payload = sourceA->data->payload->CreateSnapshot();
    auto snapshotCopy = std::make_shared<VtkImageGridView>(*sourceA);
    snapshotCopy->data = recordCopy;
    Check(second.BeginCandidate(snapshotCopy, 102), "same-source reboxed stage becomes ready", failures);
    Check(second.CommitCandidate(snapshotCopy, 102), "same-source second view commits before release", failures);
    Check(CheckCommittedInput(second, snapshotCopy),
        "second view publishes the exact shared data revision immediately", failures);
    second.gate->Release();
    Check(second.WaitForValues(sourceA->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "same-source reboxed view reaches the cached automatic value", failures);
    Check(histogram->GetPeakBuildCount() == peakBuilds,
        "same source revision reuses one peak estimate across views and payload reboxing", failures);

    Check(SetShiftedBimodalSource(*data), "shifted source publication", failures);
    const auto sourceB = data->GetPrimaryImage();
    Check(bool(sourceB), "shifted source snapshot exists", failures);
    RuntimeFixture secondSource(data, histogram);
    Check(secondSource.BeginCandidate(sourceB, 103), "shifted source stage becomes ready", failures);
    Check(secondSource.CommitCandidate(sourceB, 103), "shifted source stage commits while its worker is held", failures);
    const auto sourceBState = secondSource.ports.app.view->GetViewState();
    Check(CheckCommittedInput(secondSource, sourceB)
        && sourceBState.isoThreshold == 150.0
        && sourceBState.windowLevel.windowWidth == 1900.0
        && sourceBState.windowLevel.windowCenter == 150.0,
        "source B identity and synchronous midpoint commit before its scan", failures);
    secondSource.gate->Release();
    Check(secondSource.WaitForValues(sourceB->data->self, 600.0, (1000.0 / (0.8 - 0.1)), 600.0),
        "new source revision recomputes the shared ISO and center", failures);
    Check(histogram->GetPeakBuildCount() == peakBuilds + 1,
        "new source revision invalidates the previous estimate exactly once", failures);

    RuntimeFixture restoredView(data, histogram);
    Check(restoredView.BeginCandidate(sourceA, 104), "retained source A can be staged again", failures);
    Check(restoredView.CommitCandidate(sourceA, 104), "retained source A stage commits before gate release", failures);
    const auto restoredA = restoredView.ports.app.view->GetViewState();
    Check(CheckCommittedInput(restoredView, sourceA)
        && restoredA.isoThreshold == 500.0
        && restoredA.windowLevel.windowCenter == 500.0,
        "restoring source A publishes its identity and consumes an already completed cached default", failures);
    restoredView.gate->Release();
    Check(restoredView.WaitForValues(sourceA->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "returning to source A restores its automatic peak value", failures);
    Check(histogram->GetPeakBuildCount() == peakBuilds + 1,
        "restoring source A reuses its previous estimate", failures);

    DataReadyState selected;
    selected.dataRevision = sourceB->data->self;
    selected.bindingRevision = sourceB->binding->revision;
    selected.scalarRange = { -800.0, 1100.0 };
    selected.spacing = { 2.0, 3.0, 4.0 };
    first.state->SetImageDataReady(selected);
    AppViewUpdate reset;
    reset.windowLevelMode = WindowLevelMode::Auto;
    Check(first.ports.app.view->SendViewUpdate(reset)
        && first.ports.app.view->GetViewState().windowLevel.windowCenter == 150.0
        && first.ports.app.view->GetViewState().windowLevel.windowWidth == 1900.0,
        "auto reset between Data.Select and view commit uses the new range instead of the old peak center", failures);
    Check(first.window->renderCount == 0 && second.window->renderCount == 0
        && secondSource.window->renderCount == 0 && restoredView.window->renderCount == 0,
        "default calculation and view staging never call Render", failures);
}

void TestPeakFallbacks(int& failures)
{
    const auto runFallback = [&](vtkSmartPointer<vtkImageData> image,
                                 const double low, const double high,
                                 const char* label) {
        auto data = std::make_shared<TestData>();
        Check(data->SetOwnedImage(std::move(image)), label, failures);
        RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
        const auto snapshot = data->GetPrimaryImage();
        CaptureCerr diagnostic;
        const bool began = fixture.BeginCandidate(snapshot, 201);
        const bool committed = began && fixture.CommitCandidate(snapshot, 201);
        const double midpoint = low * 0.5 + high * 0.5;
        const auto committedState = fixture.ports.app.view->GetViewState();
        Check(committed && committedState.dataRevision == snapshot->data->self
            && committedState.isoThreshold == midpoint
            && committedState.windowLevel.windowWidth == std::max(0.01, high - low)
            && committedState.windowLevel.windowCenter == midpoint,
            "fallback input commits with synchronous midpoint while workers remain gated", failures);
        fixture.gate->Release();
        const bool completed = committed
            && fixture.WaitForPresentation(snapshot->data->self);
        Check(completed,
            "fallback completion wake drains before inspecting its diagnostic", failures);
        Check(CheckAutomaticValues(fixture, midpoint, std::max(0.01, high - low), midpoint),
            label, failures);
        const auto fallbackState = fixture.ports.app.view->GetViewState();
        Check(!fallbackState.autoIsoThreshold.has_value()
            && !fallbackState.autoBackgroundValue.has_value()
            && !fallbackState.autoMaterialValue.has_value(),
            "unreliable peaks leave the automatic ISO and background/material readback empty "
            "instead of publishing the range midpoint", failures);
        Check(diagnostic.Text().find("自动峰值不可用，沿用范围中点") != std::string::npos,
            "peak fallback emits its diagnostic", failures);
        Check(fixture.window->renderCount == 0, "fallback path never calls Render", failures);
    };

    runFallback(MakeImage([](const int, const int, const int) { return 10.0; }),
        10.0, 10.0, "constant source falls back to its scalar-range midpoint");
    runFallback(MakeSinglePeakImage(), 0.0, 511.0,
        "unimodal source falls back to its distinct scalar-range midpoint");
}

void TestExplicitAndInFlightOverride(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "explicit source publication", failures);
    RuntimeFixture explicitFixture(data, std::make_shared<HistogramConverter>());
    Check(explicitFixture.SetExplicitView(), "explicit view parameters configure", failures);
    const auto source = data->GetPrimaryImage();
    Check(explicitFixture.BeginCandidate(source, 301), "explicit stage starts", failures);
    Check(explicitFixture.CommitCandidate(source, 301), "explicit stage commits", failures);
    const auto explicitState = explicitFixture.ports.app.view->GetViewState();
    Check(explicitState.isoThreshold == 123.0
        && explicitState.windowLevel.windowWidth == 77.0
        && explicitState.windowLevel.windowCenter == 66.0
        && !explicitState.isTransferAuto
        && explicitState.volumeTransferFunction.colorNodes.size() == 2
        && explicitState.volumeTransferFunction.colorNodes[0].scalar == -900.0
        && explicitState.volumeTransferFunction.colorNodes[1].scalar == 1000.0
        && explicitState.volumeTransferFunction.opacityNodes.size() == 2,
        "explicit ISO, window, and transfer function are visible at commit", failures);
    explicitFixture.gate->Release();
    Check(explicitFixture.window->renderCount == 0, "explicit path never calls Render", failures);

    auto pendingData = std::make_shared<TestData>();
    Check(SetBimodalSource(*pendingData), "in-flight source publication", failures);
    RuntimeFixture pending(pendingData, std::make_shared<HistogramConverter>());
    const auto pendingSource = pendingData->GetPrimaryImage();
    Check(pending.BeginCandidate(pendingSource, 302)
        && pending.CommitCandidate(pendingSource, 302),
        "auto source stage commits while peak worker is still gated", failures);
    const auto preEdit = pending.ports.app.view->GetViewState();
    Check(preEdit.dataRevision == pendingSource->data->self
        && preEdit.isoThreshold == 50.0
        && preEdit.windowLevel.windowWidth == 1900.0
        && preEdit.windowLevel.windowCenter == 50.0,
        "synchronous midpoint presentation and source identity precede background T", failures);
    AppViewUpdate edit;
    edit.isoThreshold = 321.0;
    edit.windowLevel = WindowLevelParams{88.0, 44.0};
    edit.volumeTransferFunction = RuntimeFixture::MakeExplicitTransferFunction();
    Check(pending.ports.app.view->SendViewUpdate(edit), "manual values update during peak computation", failures);
    pending.gate->Release();
    // 显式值本来就满足，不能只等值立即返回；先确认 owner 已消费后台完成
    // （自动默认值可读回 500）再驱动一个完整 tick，确保延迟应用/迟到的默认
    // 值不会在断言之后才生效。
    bool isPeakConsumed = false;
    {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        for (;;) {
            const auto before = pending.wake->GetGeneration();
            (void)pending.ports.interaction.update->SendUpdates();
            const auto state = pending.ports.app.view->GetViewState();
            if (state.autoIsoThreshold && *state.autoIsoThreshold == 500.0) {
                isPeakConsumed = true;
                break;
            }
            if (Clock::now() >= deadline) break;
            if (!pending.wake->WaitForChange(before, deadline)
                && Clock::now() >= deadline) {
                break;
            }
        }
    }
    if (isPeakConsumed)
        (void)pending.ports.interaction.update->SendUpdates();
    Check(isPeakConsumed
        && pending.WaitForPresentation(pendingSource->data->self)
        && CheckAutomaticValues(pending, 321.0, 88.0, 44.0),
        "cancelled automatic result drains after an in-flight user edit", failures);
    const auto finalState = pending.ports.app.view->GetViewState();
    Check(finalState.isoThreshold == 321.0
        && finalState.windowLevel.windowWidth == 88.0
        && finalState.windowLevel.windowCenter == 44.0
        && !finalState.isTransferAuto
        && finalState.volumeTransferFunction.colorNodes.size() == 2
        && finalState.volumeTransferFunction.colorNodes[0].scalar == -900.0
        && finalState.autoIsoThreshold.has_value()
        && *finalState.autoIsoThreshold == 500.0,
        "late automatic result preserves user ISO/window and explicit TF, while the automatic default stays readable", failures);
    Check(pending.window->renderCount == 0, "in-flight override path never calls Render", failures);

    RuntimeFixture readyEdit(data, std::make_shared<HistogramConverter>());
    Check(readyEdit.BeginCandidate(source, 303)
        && readyEdit.CommitCandidate(source, 303),
        "late window edit input commits before statistics", failures);
    const auto created = readyEdit.strategyCreations->load();
    AppViewUpdate windowEdit;
    windowEdit.windowLevel = WindowLevelParams{99.0, 33.0};
    const bool edited = readyEdit.ports.app.view->SendViewUpdate(windowEdit);
    readyEdit.gate->Release();
    const bool completed = edited
        && readyEdit.WaitForValues(source->data->self, 500.0, 99.0, 33.0)
        && CheckAutomaticValues(readyEdit, 500.0, 99.0, 33.0);
    const auto editedState = readyEdit.ports.app.view->GetViewState();
    Check(completed && editedState.windowLevel.windowWidth == 99.0
        && editedState.windowLevel.windowCenter == 33.0
        && readyEdit.strategyCreations->load() == created && readyEdit.window->renderCount == 0,
        "manual window edit after data commit remains authoritative without rebuilding strategy", failures);
}

void TestSuppliedAutoWindowAndSourceReset(int& failures)
{
    for (const bool fromWorker : {false, true}) {
        auto data = std::make_shared<TestData>();
        Check(SetBimodalSource(*data), "supplied Auto source publication", failures);
        RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
        const auto source = data->GetPrimaryImage();
        Check(fixture.BeginCandidate(source, 901) && fixture.CommitCandidate(source, 901),
            "supplied Auto input commits while peak worker remains held", failures);
        AppViewUpdate update;
        update.windowLevelMode = WindowLevelMode::Auto;
        update.windowLevel = WindowLevelParams{77.0, 66.0};
        bool accepted = false;
        if (fromWorker) {
            std::thread sender([&] { accepted = fixture.ports.app.view->SendViewUpdate(update); });
            sender.join();
        } else accepted = fixture.ports.app.view->SendViewUpdate(update);
        const auto before = fixture.ports.app.view->GetViewState();
        Check(accepted && before.windowLevelMode == WindowLevelMode::Auto
            && before.windowLevel.windowWidth == 77.0 && before.windowLevel.windowCenter == 66.0,
            "Auto plus a concrete window accepts both supplied values", failures);
        fixture.gate->Release();
        Check(fixture.WaitForPresentation(source->data->self),
            "supplied Auto case consumes the completed peak result", failures);
        // 先等自动 ISO 真正应用 500，再读 supplied 的 WW/WC：owner 尚未消费
        // 后台完成（延迟应用）时读到的是回退值，不能当作最终态断言。
        Check(fixture.WaitForValues(source->data->self, 500.0, 77.0, 66.0),
            "supplied Auto waits for the applied automatic ISO", failures);
        const auto after = fixture.ports.app.view->GetViewState();
        std::cout << "Auto supplied (" << (fromWorker ? "non-owner" : "owner")
            << "): accepted=" << before.windowLevel.windowWidth << ',' << before.windowLevel.windowCenter
            << " completed=" << after.windowLevel.windowWidth << ',' << after.windowLevel.windowCenter << '\n';
        Check(after.windowLevelMode == WindowLevelMode::Auto
            && after.windowLevel.windowWidth == 77.0 && after.windowLevel.windowCenter == 66.0
            && after.isoThreshold == 500.0,
            "late peaks preserve supplied Auto width and center while automatic ISO still updates", failures);

        if (!fromWorker) {
            Check(SetShiftedBimodalSource(*data), "supplied Auto later source publication", failures);
            const auto next = data->GetPrimaryImage();
            Check(fixture.BeginCandidate(next, 902) && fixture.CommitCandidate(next, 902)
                && fixture.WaitForValues(next->data->self, 600.0, (1000.0 / (0.8 - 0.1)), 600.0)
                && fixture.ports.app.view->GetViewState().windowLevelMode == WindowLevelMode::Auto,
                "normal new-source Auto reset retains c722 behavior rather than making a supplied value permanent", failures);
        } else {
            fixture.state->SetScalarRange(100.0, 177.0);
            AppViewUpdate pureAuto;
            pureAuto.windowLevelMode = WindowLevelMode::Auto;
            Check(fixture.ports.app.view->SendViewUpdate(pureAuto)
                && fixture.WaitForValues(source->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
                "a later pure Auto request resumes automatic width and center defaults", failures);
        }
        Check(fixture.window->renderCount == 0, "supplied Auto regression never calls Render", failures);
    }
}

void TestAutoWindowSnapshotRestore(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "Auto snapshot source publication", failures);
    RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
    const auto source = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(source, 903) && fixture.CommitCandidate(source, 903),
        "Auto snapshot input commits while peak worker remains held", failures);
    AppViewUpdate supplied;
    supplied.windowLevelMode = WindowLevelMode::Auto;
    supplied.windowLevel = WindowLevelParams{91.0, 73.0};
    Check(fixture.ports.app.view->SendViewUpdate(supplied), "saved Auto values are accepted", failures);
    const auto saved = fixture.ports.app.view->GetViewState();
    AppViewUpdate pureAuto;
    pureAuto.windowLevelMode = WindowLevelMode::Auto;
    Check(fixture.ports.app.view->SendViewUpdate(pureAuto), "pure Auto changes the values before restoration", failures);
    const auto changed = fixture.ports.app.view->GetViewState();
    Check(fixture.ports.app.view->SetViewState(saved, changed.revision),
        "actual saved Auto snapshot restores through SetViewState", failures);
    const auto restored = fixture.ports.app.view->GetViewState();
    Check(restored.windowLevelMode == WindowLevelMode::Auto
        && restored.windowLevel.windowWidth == 91.0 && restored.windowLevel.windowCenter == 73.0,
        "Auto snapshot values are visible before releasing the worker", failures);
    fixture.gate->Release();
    Check(fixture.WaitForPresentation(source->data->self), "Auto snapshot drains the peak completion", failures);
    const auto after = fixture.ports.app.view->GetViewState();
    std::cout << "Auto snapshot: restored=" << restored.windowLevel.windowWidth << ','
        << restored.windowLevel.windowCenter << " completed=" << after.windowLevel.windowWidth << ','
        << after.windowLevel.windowCenter << '\n';
    Check(after.windowLevelMode == WindowLevelMode::Auto
        && after.windowLevel.windowWidth == 91.0 && after.windowLevel.windowCenter == 73.0
        && after.dataRevision == saved.dataRevision,
        "late peak completion preserves both window values restored from an Auto snapshot", failures);
    Check(fixture.window->renderCount == 0, "Auto snapshot regression never calls Render", failures);
}

void TestPureAutoPreservesWindowWidth(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "pure Auto width source publication", failures);
    RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
    const auto source = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(source, 904) && fixture.CommitCandidate(source, 904),
        "pure Auto width input commits while peak worker remains held", failures);
    // c722 的无参 Auto 从共享范围选择窗宽；迟到选峰不得改回 payload 的全范围窗宽。
    fixture.state->SetScalarRange(100.0, 177.0);
    AppViewUpdate pureAuto;
    pureAuto.windowLevelMode = WindowLevelMode::Auto;
    Check(fixture.ports.app.view->SendViewUpdate(pureAuto), "pure Auto without concrete values is accepted", failures);
    const auto before = fixture.ports.app.view->GetViewState();
    Check(before.windowLevelMode == WindowLevelMode::Auto
        && before.windowLevel.windowWidth == 77.0 && before.windowLevel.windowCenter == 138.5,
        "pure Auto uses the unchanged c722 range policy before peak completion", failures);
    fixture.gate->Release();
    Check(fixture.WaitForPresentation(source->data->self), "pure Auto width drains the peak completion", failures);
    const auto after = fixture.ports.app.view->GetViewState();
    std::cout << "Pure Auto: accepted=" << before.windowLevel.windowWidth << ',' << before.windowLevel.windowCenter
        << " completed=" << after.windowLevel.windowWidth << ',' << after.windowLevel.windowCenter << '\n';
    Check(after.windowLevelMode == WindowLevelMode::Auto
        && after.windowLevel.windowWidth == (1000.0 / (0.8 - 0.1)) && after.windowLevel.windowCenter == 500.0,
        "late pure Auto peak updates automatic width and center", failures);
    Check(fixture.window->renderCount == 0, "pure Auto width regression never calls Render", failures);
}

void TestRejectedAutoWindowPreservesIntent(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "rejected Auto source publication", failures);
    RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
    const auto source = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(source, 905) && fixture.CommitCandidate(source, 905),
        "rejected Auto input commits while peak worker remains held", failures);
    const auto before = fixture.ports.app.view->GetViewState();
    AppViewUpdate rejected;
    rejected.windowLevelMode = WindowLevelMode::Auto;
    rejected.windowLevel = WindowLevelParams{77.0, 66.0};
    VolumeTransferFunction outsideRange;
    outsideRange.colorNodes = {{2000.0, 0.0, 0.0, 0.0}, {3000.0, 1.0, 1.0, 1.0}};
    outsideRange.opacityNodes = {{2000.0, 0.0}, {3000.0, 1.0}};
    rejected.volumeTransferFunction = outsideRange;
    Check(!fixture.ports.app.view->SendViewUpdate(rejected),
        "compound update rejects a transfer function that does not overlap the data range", failures);
    const auto rolledBack = fixture.ports.app.view->GetViewState();
    Check(rolledBack.windowLevelMode == before.windowLevelMode
        && rolledBack.windowLevel.windowWidth == before.windowLevel.windowWidth
        && rolledBack.windowLevel.windowCenter == before.windowLevel.windowCenter,
        "rejected compound update restores the previous window values", failures);
    fixture.gate->Release();
    Check(fixture.WaitForPresentation(source->data->self), "rejected Auto case drains peak completion", failures);
    // 拒绝不得改变 Auto 来源；再等合法后台默认真正应用，而不是只等峰 future。
    Check(fixture.ports.app.view->GetViewState().windowLevelMode == WindowLevelMode::Auto,
        "rejected update keeps the Auto window source", failures);
    Check(fixture.WaitForValues(source->data->self, 500.0, 1000.0 / (0.8 - 0.1), 500.0),
        "rejected Auto waits for the applied automatic defaults", failures);
    const auto after = fixture.ports.app.view->GetViewState();
    std::cout << "Rejected Auto: completed=" << after.windowLevel.windowWidth << ','
        << after.windowLevel.windowCenter << '\n';
    Check(after.windowLevelMode == WindowLevelMode::Auto
        && after.windowLevel.windowWidth == (1000.0 / (0.8 - 0.1)) && after.windowLevel.windowCenter == 500.0,
        "rejected supplied values do not replace the previous pure Auto intent", failures);
    Check(fixture.window->renderCount == 0, "rejected Auto regression never calls Render", failures);
}

void TestCancellationAndStop(int& failures)
{
    auto changingData = std::make_shared<TestData>();
    Check(SetBimodalSource(*changingData), "switching source A publication", failures);
    RuntimeFixture changing(changingData, std::make_shared<HistogramConverter>());
    const auto sourceA = changingData->GetPrimaryImage();
    Check(changing.BeginCandidate(sourceA, 390)
        && changing.CommitCandidate(sourceA, 390),
        "source A data transaction commits while its estimate is held", failures);
    const auto visibleA = changing.ports.app.view->GetViewState();
    Check(CheckCommittedInput(changing, sourceA)
        && visibleA.isoThreshold == 50.0 && visibleA.windowLevel.windowCenter == 50.0,
        "source A identity and midpoint are visible before releasing its estimate", failures);
    Check(SetShiftedBimodalSource(*changingData),
        "source B replaces A before its estimate completes", failures);
    const auto sourceB = changingData->GetPrimaryImage();
    Check(changing.BeginCandidate(sourceB, 391)
        && changing.CommitCandidate(sourceB, 391),
        "source B data transaction commits while both estimates are still gated", failures);
    const auto visibleB = changing.ports.app.view->GetViewState();
    Check(CheckCommittedInput(changing, sourceB)
        && visibleB.dataRevision == sourceB->data->self
        && visibleB.isoThreshold == 150.0
        && visibleB.windowLevel.windowWidth == 1900.0
        && visibleB.windowLevel.windowCenter == 150.0,
        "source B identity and synchronous midpoint replace A before T is available", failures);
    changing.gate->Release();
    Check(changing.WaitForValues(sourceB->data->self, 600.0, (1000.0 / (0.8 - 0.1)), 600.0),
        "the committed source B result is applied independently of the cancelled A task", failures);
    Check(changing.ports.taskControl->StopTasks(Clock::now() + std::chrono::seconds(10)),
        "all old-source workers exit before the stale-result assertion", failures);
    (void)changing.ports.interaction.update->SendUpdates();
    Check(CheckAutomaticValues(changing, 600.0, (1000.0 / (0.8 - 0.1)), 600.0)
        && changing.ports.app.view->GetViewState().dataRevision == sourceB->data->self,
        "late A result cannot overwrite the committed B ISO or window center", failures);
    Check(changing.window->renderCount == 0, "source replacement never calls Render", failures);

    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "cancel source publication", failures);
    RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
    const auto original = fixture.ports.app.view->GetViewState();
    const auto snapshot = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(snapshot, 401), "uncommitted candidate becomes ready", failures);
    Check(fixture.ports.app.view->GetViewState().dataRevision != snapshot->data->self,
        "ready candidate has not changed visible input identity", failures);
    Check(fixture.ports.dataStage->ClearDataStage(401), "pending data stage cancellation succeeds", failures);
    fixture.gate->Release();
    for (int tick = 0; tick < 4; ++tick) (void)fixture.ports.interaction.update->SendUpdates();
    const auto afterCancel = fixture.ports.app.view->GetViewState();
    Check(afterCancel.dataRevision == original.dataRevision
        && afterCancel.isoThreshold == original.isoThreshold
        && afterCancel.windowLevel.windowCenter == original.windowLevel.windowCenter,
        "cancelling an uncommitted data stage publishes no automatic presentation candidate", failures);
    Check(fixture.histogram->GetPeakBuildCount() == 0,
        "uncommitted candidate never starts histogram work", failures);
    Check(fixture.window->renderCount == 0, "cancel path never calls Render", failures);
    Check(SetShiftedBimodalSource(*data), "retry source publication after cancellation", failures);
    const auto retrySource = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(retrySource, 403)
        && fixture.CommitCandidate(retrySource, 403),
        "new source retries and commits before the worker gate opens", failures);
    Check(CheckCommittedInput(fixture, retrySource)
        && fixture.ports.app.view->GetViewState().isoThreshold == 150.0,
        "retry input identity and midpoint are immediately visible", failures);
    fixture.gate->Release();
    Check(fixture.WaitForValues(retrySource->data->self, 600.0, (1000.0 / (0.8 - 0.1)), 600.0),
        "retry publishes defaults for the new source instead of stale cancelled output", failures);

    auto stopData = std::make_shared<TestData>();
    Check(SetBimodalSource(*stopData), "stop source publication", failures);
    RuntimeFixture stopping(stopData, std::make_shared<HistogramConverter>());
    const auto stopSnapshot = stopData->GetPrimaryImage();
    Check(stopping.BeginCandidate(stopSnapshot, 402)
        && stopping.CommitCandidate(stopSnapshot, 402),
        "stop source formally commits before stopping its automatic estimate", failures);
    const auto beforeStop = stopping.ports.app.view->GetViewState();
    Check(CheckCommittedInput(stopping, stopSnapshot)
        && beforeStop.isoThreshold == 50.0
        && beforeStop.windowLevel.windowCenter == 50.0,
        "Stop begins with the formally visible input and synchronous midpoint", failures);
    const bool stoppingAccepted = stopping.ports.taskControl
        && stopping.ports.taskControl->SetTaskStopping();
    stopping.gate->Release();
    const bool stopped = stopping.ports.taskControl
        && stopping.ports.taskControl->StopTasks(Clock::now() + std::chrono::seconds(10));
    Check(stoppingAccepted && stopped, "StopTasks joins held workers before its absolute deadline", failures);
    (void)stopping.ports.interaction.update->SendUpdates();
    const auto afterStop = stopping.ports.app.view->GetViewState();
    Check(afterStop.dataRevision == stopSnapshot->data->self
        && afterStop.isoThreshold == beforeStop.isoThreshold
        && afterStop.windowLevel.windowCenter == beforeStop.windowLevel.windowCenter,
        "stopped worker cannot write back pending automatic values", failures);
    Check(stopping.window->renderCount == 0, "stop path never calls Render", failures);
}

void TestCancelledCacheRetry(int& failures)
{
    auto data = std::make_shared<TestData>();
    if (!Check(SetBimodalSource(*data), "cancelled cache source publication", failures)) return;
    const auto source = data->GetPrimaryImage();
    const auto payload = std::dynamic_pointer_cast<const ImageGrid3DPayload>(source->data->payload);
    if (!Check(bool(payload), "cancelled cache retains the same frozen source", failures)) return;

    for (const bool completeCancelledWork : {false, true}) {
        HistogramConverter histogram;
        RenderLaneWork pending;
        unsigned scheduled = 0;
        const auto start = [&](RenderLaneWork work) {
            ++scheduled;
            pending = std::move(work);
            return TaskAdmissionResult::Accepted;
        };
        std::shared_ptr<AutoIsoTask> task;
        if (!Check(histogram.StartAutoIso(source->data->self, payload, start, task)
                == TaskAdmissionResult::Accepted && task && pending.valid(),
                "cancelled cache first request is admitted", failures)) return;
        if (completeCancelledWork) {
            TaskStopSource stop;
            stop.Stop();
            pending(stop.GetToken());
            const auto cancelled = task->GetResult();
            Check(cancelled && cancelled->isCancelled && !cancelled->isoValue,
                "stopped peak work publishes a cancelled result", failures);
        }
        const std::weak_ptr<AutoIsoTask> abandoned = task;
        task.reset();
        pending = RenderLaneWork{};
        // 不保留 future 或工作闭包，确保缓存是含互斥量状态的最后持有者。
        Check(abandoned.expired(), "cancelled cache request and queued work release their ownership", failures);
        if (!Check(histogram.StartAutoIso(source->data->self, payload, start, task)
                == TaskAdmissionResult::Accepted && task && pending.valid()
                && scheduled == 2 && histogram.GetPeakBuildCount() == 2,
                "same-source retry replaces an abandoned or cancelled cache entry", failures)) return;
        Check(!task->GetResult(), "same-source retry exposes no stale cancelled result", failures);
        pending(TaskStopToken{});
        pending = RenderLaneWork{};
        const auto result = task->GetResult();
        Check(result && !result->isCancelled && result->isoValue == 500.0,
            "same-source retry computes the independent bimodal peak", failures);
        task.reset();
        Check(histogram.StartAutoIso(source->data->self, payload,
                [](RenderLaneWork) { return TaskAdmissionResult::InvalidRequest; }, task)
                == TaskAdmissionResult::Accepted && task && task->GetResult()
                && task->GetResult()->isoValue == 500.0 && histogram.GetPeakBuildCount() == 2,
            "completed retry remains cached without scheduling more work", failures);
    }
}

void TestPreparationOwnership(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "automatic refresh source publication", failures);
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture automatic(data, histogram);
    const auto source = data->GetPrimaryImage();
    AppViewUpdate refresh;
    refresh.mode = VizMode::Volume;
    Check(automatic.ports.app.view->SendViewUpdate(refresh), "refresh trigger switches away from the initial mode", failures);
    refresh.mode = VizMode::IsoSurface;
    Check(automatic.ports.app.view->SendViewUpdate(refresh), "refresh trigger restores the requested ISO mode", failures);
    for (int tick = 0; tick < 4; ++tick) (void)automatic.ports.interaction.update->SendUpdates();
    const auto heldState = automatic.ports.app.view->GetViewState();
    const auto buildsBeforeRelease = histogram->GetPeakBuildCount();
    const auto strategiesBeforeRelease = automatic.strategyCreations->load();
    Check(heldState.dataRevision == source->data->self
        && heldState.isoThreshold == 50.0
        && heldState.windowLevel.windowWidth == 1900.0
        && heldState.windowLevel.windowCenter == 50.0
        && !heldState.isPresentationPending,
        "mode reset commits the source and exposes its midpoint while its worker is held", failures);
    for (int tick = 0; tick < 8; ++tick) (void)automatic.ports.interaction.update->SendUpdates();
    Check(histogram->GetPeakBuildCount() == buildsBeforeRelease,
        "repeated owner ticks do not scan the same pending source", failures);
    automatic.gate->Release();
    const bool presented = automatic.WaitForValues(source->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0);
    const auto completedBuilds = histogram->GetPeakBuildCount();
    for (int tick = 0; tick < 8; ++tick) (void)automatic.ports.interaction.update->SendUpdates();
    Check(presented && completedBuilds == buildsBeforeRelease
        && histogram->GetPeakBuildCount() == completedBuilds
        && automatic.strategyCreations->load() == strategiesBeforeRelease
        && CheckAutomaticValues(automatic, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "completed same-source reset is not rescanned or rebuilt by later owner ticks", failures);

    auto externalData = std::make_shared<TestData>();
    Check(SetBimodalSource(*externalData), "external stage source publication", failures);
    RuntimeFixture external(externalData, std::make_shared<HistogramConverter>());
    const auto externalSource = externalData->GetPrimaryImage();
    Check(external.BeginCandidate(externalSource, 701), "external candidate reaches ready without stats", failures);
    AppViewUpdate background;
    background.background = BackgroundColor{0.1, 0.2, 0.3};
    Check(external.ports.app.view->SendViewUpdate(background), "external ready stage receives an ordinary visual update", failures);
    for (int tick = 0; tick < 4; ++tick) (void)external.ports.interaction.update->SendUpdates();
    const bool kept = external.ports.dataStage->GetDataStageStatus(701) == DataStageStatus::Ready
        && external.ports.app.view->GetViewState().dataRevision != externalSource->data->self;
    external.gate->Release();
    // 本轮普通背景更新也参与峰到灰度的映射；迟到自动窗宽随当前视口背景比例推导。
    const double expectedWidth = 1000.0
        / (0.8 - (0.2126 * 0.1 + 0.7152 * 0.2 + 0.0722 * 0.3));
    Check(kept && external.CommitCandidate(externalSource, 701)
        && external.WaitForValues(externalSource->data->self, 500.0, expectedWidth, 500.0),
        "ordinary updates cannot take ownership of an external ready data-stage transaction", failures);
    Check(automatic.window->renderCount == 0 && external.window->renderCount == 0,
        "ownership regression never calls Render", failures);
}
} // namespace

// 新来源加载期间用户再改传递函数：提交不得用新数据默认值覆盖这次编辑；
// 未编辑时换源仍回到新数据的默认节点。
void TestLoadTimeEditSurvivesNewSource(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "load-time edit source A publication", failures);
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture fixture(data, histogram);
    const auto sourceA = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(sourceA, 401)
        && fixture.CommitCandidate(sourceA, 401),
        "source A commits before the load-time edit case", failures);

    Check(SetShiftedBimodalSource(*data),
        "load-time edit source B publication", failures);
    const auto sourceB = data->GetPrimaryImage();
    const bool isBegan = fixture.BeginCandidate(sourceB, 402);
    AppViewUpdate edit;
    edit.volumeTransferFunction =
        RuntimeFixture::MakeExplicitTransferFunction();
    const bool isEdited = fixture.ports.app.view->SendViewUpdate(edit);
    const bool isCommitted = isBegan
        && fixture.CommitCandidate(sourceB, 402);
    const auto editedState = fixture.ports.app.view->GetViewState();
    const auto& editedNodes = editedState.volumeTransferFunction.opacityNodes;
    Check(isBegan && isEdited && isCommitted
        && !editedState.isTransferAuto
        && editedNodes.size() == 2
        && editedNodes[0].scalar == -900.0
        && editedNodes[1].scalar == 1000.0,
        "an explicit transfer function set while a new source loads survives its commit",
        failures);

    // 再换回来源 A 且加载期间不再编辑：应回到 A 的默认节点。
    Check(SetBimodalSource(*data),
        "load-time edit source A republish", failures);
    const auto sourceA2 = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(sourceA2, 403)
        && fixture.CommitCandidate(sourceA2, 403),
        "source A recommits without a load-time edit", failures);
    const auto resetState = fixture.ports.app.view->GetViewState();
    Check(resetState.isTransferAuto
        && resetState.volumeTransferFunction.opacityNodes.size() == 4,
        "a new source without a load-time edit resets to its computed default",
        failures);
}

void TestAutoIsoResetAndReadback(int& failures)
{
    auto data = std::make_shared<TestData>();
    Check(SetBimodalSource(*data), "auto reset source publication", failures);
    RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
    const auto source = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(source, 501)
        && fixture.CommitCandidate(source, 501),
        "auto reset source commits while the peak worker is held", failures);
    const auto pendingState = fixture.ports.app.view->GetViewState();
    Check(!pendingState.autoIsoThreshold.has_value(),
        "automatic ISO readback stays empty until the estimate completes", failures);
    // 无峰值时的回退由共享自动默认值来源决定；这里只要求“自动重置”等于数据路径已应用值，
    // 不写死中点（执行者17 的单峰/无峰中位数规则合入后自动跟随）。
    const double fallbackIso = pendingState.isoThreshold;
    // 峰值未就绪时重置为自动：清显式来源，沿用同一自动默认值，晚到峰值仍可覆盖。
    AppViewUpdate pendingReset;
    pendingReset.resetIso = true;
    const bool isResetSent = fixture.ports.app.view->SendViewUpdate(pendingReset);
    Check(isResetSent
        && !fixture.ports.app.view->GetViewState().hasExplicitIso
        && fixture.ports.app.view->GetViewState().isoThreshold == fallbackIso,
        "automatic reset before the estimate reuses the shared fallback ISO", failures);
    fixture.gate->Release();
    Check(fixture.WaitForValues(source->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "a late automatic peak fills ISO after an automatic reset", failures);
    const auto autoState = fixture.ports.app.view->GetViewState();
    Check(autoState.autoIsoThreshold.has_value()
        && *autoState.autoIsoThreshold == 500.0
        && autoState.autoBackgroundValue.has_value()
        && autoState.autoMaterialValue.has_value()
        && *autoState.autoBackgroundValue < *autoState.autoMaterialValue
        && autoState.isoThreshold == 500.0,
        "automatic ISO and background/material defaults are readable", failures);

    // 手动 ISO 不覆盖自动默认值读回，便于前端继续提供“自动”入口。
    AppViewUpdate manual;
    manual.isoThreshold = 321.0;
    Check(fixture.ports.app.view->SendViewUpdate(manual),
        "manual ISO update is accepted", failures);
    const auto manualState = fixture.ports.app.view->GetViewState();
    Check(manualState.isoThreshold == 321.0
        && manualState.autoIsoThreshold.has_value()
        && *manualState.autoIsoThreshold == 500.0,
        "manual ISO does not overwrite the automatic default", failures);
    AppViewUpdate reset;
    reset.resetIso = true;
    Check(fixture.ports.app.view->SendViewUpdate(reset)
        && fixture.ports.app.view->GetViewState().isoThreshold == 500.0
        && !fixture.ports.app.view->GetViewState().hasExplicitIso,
        "automatic reset restores the automatic ISO value", failures);

    // 换数据：自动来源下按新数据重算自动 ISO。
    Check(SetShiftedBimodalSource(*data),
        "auto reset shifted source publication", failures);
    const auto shifted = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(shifted, 502)
        && fixture.CommitCandidate(shifted, 502),
        "shifted source commits after an automatic reset", failures);
    Check(fixture.WaitForValues(shifted->data->self, 600.0, (1000.0 / (0.8 - 0.1)), 600.0),
        "a new source recomputes automatic ISO after an automatic reset", failures);
    const auto shiftedState = fixture.ports.app.view->GetViewState();
    Check(shiftedState.autoIsoThreshold.has_value()
        && *shiftedState.autoIsoThreshold == 600.0
        && shiftedState.isoThreshold == 600.0,
        "the shifted source exposes its own automatic ISO default", failures);
}

void TestIdleCompletionApplies(int& failures)
{
    // 估计在界面空闲时完成：完成后第一次 owner tick 必须应用迟到默认值。
    auto data = std::make_shared<TestData>();
    if (!Check(SetBimodalSource(*data), "idle completion source publication", failures)) return;
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture fixture(data, histogram);
    const auto source = data->GetPrimaryImage();
    if (!Check(fixture.BeginCandidate(source, 701)
            && fixture.CommitCandidate(source, 701),
            "idle completion commits with workers gated", failures)) return;
    // 释放门后不再主动 tick，模拟界面空闲；完成只依赖工作通知。
    fixture.gate->Release();
    if (!Check(fixture.WaitForPeakCompletion(),
            "idle completion estimate finishes without owner ticks", failures)) return;
    (void)fixture.ports.interaction.update->SendUpdates();
    Check(CheckAutomaticValues(fixture, 500.0, 1000.0 / (0.8 - 0.1), 500.0),
        "idle completion is applied on the following owner tick", failures);
}

void TestPublishedDataViewKeepsDefaults(int& failures)
{
    // 视图没有自己的新提交事务，只跟随会话已发布数据：会话修订被另一个视图
    // 推进后，本视图的候选容器会被丢弃，下一次 owner tick 必须按当前
    // renderSnapshot 重建，否则迟到的峰值永远不会被应用。
    auto data = std::make_shared<TestData>();
    if (!Check(SetBimodalSource(*data), "published data source publication", failures)) return;
    auto events = std::make_shared<SharedStateBroadcaster>();
    auto state = std::make_shared<SharedInteractionState>(events);
    auto histogramA = std::make_shared<HistogramConverter>();
    RuntimeFixture first(data, histogramA, true, state, events);
    const auto sourceA = data->GetPrimaryImage();
    if (!Check(first.BeginCandidate(sourceA, 1001)
            && first.CommitCandidate(sourceA, 1001),
            "published data view commits its own source", failures)) return;
    // 第二个视图把会话修订推进到 B；第一个视图此后没有自己的提交事务。
    auto histogramB = std::make_shared<HistogramConverter>();
    RuntimeFixture second(data, histogramB, true, state, events);
    if (!Check(SetShiftedBimodalSource(*data),
            "session revision moves to the shifted source", failures)) return;
    const auto sourceB = data->GetPrimaryImage();
    if (!Check(second.BeginCandidate(sourceB, 1002)
            && second.CommitCandidate(sourceB, 1002),
            "second view publishes the shifted source", failures)) return;
    second.gate->Release();
    for (int tick = 0; tick < 4; ++tick) (void)second.ports.interaction.update->SendUpdates();
    // 共享修订已变为 B：第一个视图的候选容器被丢弃并按自己的 renderSnapshot 重建。
    for (int tick = 0; tick < 4; ++tick) (void)first.ports.interaction.update->SendUpdates();
    first.gate->Release();
    Check(first.WaitForValues(sourceA->data->self, 500.0, (1000.0 / (0.8 - 0.1)), 500.0),
        "a view without its own commit still applies its late automatic defaults", failures);
}

void TestSustainedCancellationNoSpin(int& failures)
{
    // 峰值估计持续处于停止/取消状态：重试次数必须有上限，耗尽后不再自我
    // 唤醒，展示停在范围中点，而不是每个 owner tick 都重新调度估计。
    auto data = std::make_shared<TestData>();
    if (!Check(SetBimodalSource(*data), "sustained cancellation source publication", failures)) return;
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture fixture(data, histogram);
    const auto source = data->GetPrimaryImage();
    if (!Check(fixture.BeginCandidate(source, 1003)
            && fixture.CommitCandidate(source, 1003),
            "sustained cancellation commits with the estimate gated", failures)) return;
    const auto buildsBefore = histogram->GetPeakBuildCount();
    const bool isStopSet = fixture.ports.taskControl
        && fixture.ports.taskControl->SetTaskStopping();
    fixture.gate->Release();
    if (!Check(isStopSet, "sustained cancellation stop is requested", failures)) return;
    for (int tick = 0; tick < 16; ++tick) {
        (void)fixture.ports.interaction.update->SendUpdates();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto retryBuilds = histogram->GetPeakBuildCount() - buildsBefore;
    Check(retryBuilds <= 3, "sustained cancellation retries stay within the budget", failures);
    const auto settled = fixture.ports.app.view->GetViewState();
    Check(settled.isoThreshold == 50.0
        && settled.windowLevel.windowWidth == 1900.0
        && settled.windowLevel.windowCenter == 50.0,
        "cancelled estimates fall back to the range midpoint", failures);
    // 再空闲若干轮：不得再调度估计，也不得再改动展示值。
    for (int tick = 0; tick < 8; ++tick) {
        (void)fixture.ports.interaction.update->SendUpdates();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto idle = fixture.ports.app.view->GetViewState();
    Check(histogram->GetPeakBuildCount() - buildsBefore == retryBuilds
        && idle.isoThreshold == settled.isoThreshold
        && idle.windowLevel.windowWidth == settled.windowLevel.windowWidth
        && idle.windowLevel.windowCenter == settled.windowLevel.windowCenter,
        "retry exhaustion stops self-waking owner ticks", failures);
}

void TestNonImageCommitKeepsNoCandidate(int& failures)
{
    // 非图像快照（纯网格）提交后 SetDataStageComplete 会清空候选；后续 owner
    // tick 不得按当前 renderSnapshot 重建候选，也不得启动峰值估计。
    auto data = std::make_shared<TestData>();
    if (!Check(SetBimodalSource(*data), "non-image case source publication", failures)) return;
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture fixture(data, histogram);
    const auto source = data->GetPrimaryImage();
    if (!Check(fixture.BeginCandidate(source, 1101)
            && fixture.CommitCandidate(source, 1101),
            "non-image case commits the image first", failures)) return;
    fixture.gate->Release();
    if (!Check(fixture.WaitForValues(source->data->self, 500.0, 1000.0 / (0.8 - 0.1), 500.0),
            "non-image case starts from the applied image defaults", failures)) return;
    const auto beforeState = fixture.ports.app.view->GetViewState();
    const auto buildsBefore = histogram->GetPeakBuildCount();

    auto plane = vtkSmartPointer<vtkPlaneSource>::New();
    plane->SetOrigin(-1, -1, -1);
    plane->SetPoint1(1, -1, 0);
    plane->SetPoint2(-1, 1, 1);
    plane->Update();
    const auto entity = data->CreateDataEntityId();
    const DataRevisionRef meshRef{entity, 1};
    DataTransaction create;
    create.outputs.push_back({entity, 0, DataTypes::surfaceMesh, {},
        DataInternal::VtkPreparedDataView::BuildMeshPayload(plane->GetOutput()), {}});
    if (!Check(data->SetDataCommit(std::move(create)).status == DataCommitStatus::Succeeded,
            "non-image case publishes a mesh payload", failures)) return;
    const auto graph = data->GetDataGraph();
    const auto mesh = VtkRenderInputView::FromMesh(graph,
        DataBinding{std::string(primaryVolumeBinding), meshRef,
            source->binding ? source->binding->revision + 1 : 1},
        data->GetSurfaceMesh(graph, meshRef));
    if (!Check(mesh && mesh->mesh && !mesh->image && !mesh->imageView,
            "non-image case snapshot carries no image", failures)) return;

    LoadCommitCoordinator coordinator(data);
    LoadCommitRequest request;
    request.ownerId = 7;
    request.transactionRevision = 1102;
    request.sourceRevision = meshRef;
    request.renderInput = mesh;
    request.stages.push_back(fixture.ports.dataStage);
    request.onPublish = [&] {
        DataTransaction binding;
        binding.bindings.push_back({std::string(primaryVolumeBinding),
            source->binding ? source->binding->revision : 0, true,
            source->data->self, meshRef});
        return data->SetDataCommit(std::move(binding)).status == DataCommitStatus::Succeeded;
    };
    auto result = coordinator.SetLoadCommit(request);
    for (int tick = 0; tick < 200 && result.status == LoadCommitStatus::Preparing; ++tick) {
        (void)fixture.ports.interaction.update->SendUpdates();
        result = coordinator.SetLoadCommit(request);
    }
    if (!Check(result.status == LoadCommitStatus::Succeeded,
            "non-image case commits the mesh snapshot", failures)) return;
    // 之后多轮 owner tick：不得重建候选或启动估计。
    for (int tick = 0; tick < 8; ++tick) (void)fixture.ports.interaction.update->SendUpdates();
    const auto afterState = fixture.ports.app.view->GetViewState();
    Check(afterState.dataRevision == meshRef,
        "non-image input becomes the visible revision", failures);
    Check(histogram->GetPeakBuildCount() == buildsBefore,
        "non-image commits schedule no peak estimate", failures);
    Check(afterState.isoThreshold == beforeState.isoThreshold
        && afterState.windowLevel.windowWidth == beforeState.windowLevel.windowWidth
        && afterState.windowLevel.windowCenter == beforeState.windowLevel.windowCenter,
        "non-image commits keep the last image defaults", failures);
}

bool ClipCoversBounds(vtkRenderer* renderer, const double bounds[6])
{
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return false;
    double clip[2] = { 0.0, 0.0 };
    camera->GetClippingRange(clip);
    double direction[3] = { 0.0, 0.0, 0.0 };
    camera->GetDirectionOfProjection(direction);
    const double* position = camera->GetPosition();
    bool hasFrontCorner = false;
    for (int corner = 0; corner < 8; ++corner) {
        const double point[3] = {
            bounds[(corner & 1) ? 1 : 0],
            bounds[(corner & 2) ? 3 : 2],
            bounds[(corner & 4) ? 5 : 4]};
        // DirectionOfProjection 是“相机位置 → 焦点”，沿视线进入场景，
        // 相机前方角点的深度为正。
        const double depth =
            (point[0] - position[0]) * direction[0]
            + (point[1] - position[1]) * direction[1]
            + (point[2] - position[2]) * direction[2];
        if (depth <= 0.0) continue;
        hasFrontCorner = true;
        if (depth < clip[0] - 1e-6 || depth > clip[1] + 1e-6) return false;
    }
    // 与产品实现一致：没有前方角点视为未覆盖。
    return hasFrontCorner;
}

void TestClipCoverageDetectsUncoveredRange(int& failures)
{
    // 相机在 (0,0,10) 看向原点，数据角点深度为 8..10；远裁剪面在 5 时必须
    // 判为未覆盖，否则覆盖检查会恒真。
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto camera = vtkSmartPointer<vtkCamera>::New();
    renderer->SetActiveCamera(camera);
    camera->SetPosition(0.0, 0.0, 10.0);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    const double bounds[6] = { -1.0, 1.0, -1.0, 1.0, 0.0, 2.0 };
    camera->SetClippingRange(0.1, 5.0);
    Check(!ClipCoversBounds(renderer, bounds),
        "clip ending before the data is detected as uncovered", failures);
    camera->SetClippingRange(0.1, 20.0);
    Check(ClipCoversBounds(renderer, bounds),
        "clip spanning the data is detected as covered", failures);
}

void TestProductReplacementRefreshesClip(int& failures)
{
    // 初始产品是远角的一个小碎片（等价于初始等值面碎片），提交后替换成覆盖
    // 整个数据的网格：裁剪范围必须覆盖数据 bounds，且相机位置/焦点不变。
    auto data = std::make_shared<TestData>();
    if (!Check(SetBimodalSource(*data), "clip refresh source publication", failures)) return;
    const auto source = data->GetPrimaryImage();
    double dataBounds[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    source->image->GetBounds(dataBounds);
    const double span = std::max({dataBounds[1] - dataBounds[0],
        dataBounds[3] - dataBounds[2], dataBounds[5] - dataBounds[4]});
    const double tiny = (std::max)(span * 0.01, 1e-6);
    auto strategy = std::make_shared<ProductCubeStrategy>(std::array<double, 6>{
        dataBounds[0], dataBounds[0] + tiny,
        dataBounds[2], dataBounds[2] + tiny,
        dataBounds[5] - tiny, dataBounds[5]});
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture fixture(data, histogram, true, nullptr, nullptr,
        [strategy](VizMode) -> std::shared_ptr<AbstractVisualStrategy> {
            return strategy;
        });
    // 先提交初始小碎片让策略完成挂载（SetModeCamera 会自行取景），再按数据
    // 中心重新取景并把 clip 设成明显不覆盖数据的窄范围：产品换成完整网格时
    // 必须由覆盖检查触发扩展，且相机位置/焦点保持不变。
    if (!Check(fixture.BeginCandidate(source, 1201)
            && fixture.CommitCandidate(source, 1201),
            "clip refresh commits with the tiny initial product", failures)) return;
    for (int tick = 0; tick < 3; ++tick) (void)fixture.ports.interaction.update->SendUpdates();
    const double center[3] = {
        (dataBounds[0] + dataBounds[1]) * 0.5,
        (dataBounds[2] + dataBounds[3]) * 0.5,
        (dataBounds[4] + dataBounds[5]) * 0.5};
    auto* camera = fixture.renderer->GetActiveCamera();
    camera->SetFocalPoint(center);
    camera->SetPosition(center[0], center[1], center[2] + span * 3.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetClippingRange(1e-3, 2e-3);
    Check(!ClipCoversBounds(fixture.renderer, dataBounds),
        "narrow clip does not cover the data before replacement", failures);
    const double beforePosition[3] = {
        camera->GetPosition()[0], camera->GetPosition()[1], camera->GetPosition()[2]};
    const double beforeFocal[3] = {
        camera->GetFocalPoint()[0], camera->GetFocalPoint()[1], camera->GetFocalPoint()[2]};
    strategy->PrepareBox(std::array<double, 6>{
        dataBounds[0], dataBounds[1], dataBounds[2], dataBounds[3],
        dataBounds[4], dataBounds[5]});
    for (int tick = 0; tick < 3; ++tick) (void)fixture.ports.interaction.update->SendUpdates();
    Check(ClipCoversBounds(fixture.renderer, dataBounds),
        "clip covers the data bounds after the product replacement", failures);
    bool isCameraUnchanged = true;
    for (int axis = 0; axis < 3; ++axis) {
        isCameraUnchanged = isCameraUnchanged
            && camera->GetPosition()[axis] == beforePosition[axis]
            && camera->GetFocalPoint()[axis] == beforeFocal[axis];
    }
    Check(isCameraUnchanged,
        "product replacement only refreshes the clip, not the camera", failures);
}

// 稳健值域不得在界面线程扫描：提交先写完整值域默认，后台结果迟到后只替换
// 仍为默认派生的传递函数；显式节点与 WW/WC/ISO 不受影响。
void TestRobustRangeOffUI(int& failures)
{
    constexpr double fullRangeFirst = 0.0;
    constexpr double fullRangeLast = 60000.0;
    constexpr double robustFirst = 937.5;
    constexpr double robustLast = 1171.875;

    auto data = std::make_shared<TestData>();
    Check(SetBackgroundDominantSource(*data), "robust range source publication", failures);
    RuntimeFixture fixture(data, std::make_shared<HistogramConverter>());
    const auto source = data->GetPrimaryImage();
    Check(fixture.BeginCandidate(source, 801)
        && fixture.CommitCandidate(source, 801),
        "robust range source commits while all workers remain gated", failures);
    const auto committed = fixture.ports.app.view->GetViewState();
    Check(committed.isTransferAuto
        && committed.volumeTransferFunction.opacityNodes.size() == 4
        && committed.volumeTransferFunction.opacityNodes.front().scalar == fullRangeFirst
        && committed.volumeTransferFunction.opacityNodes.back().scalar == fullRangeLast,
        "commit uses the full-range default without scanning the volume on the UI thread",
        failures);
    const double committedIso = committed.isoThreshold;
    const double committedWidth = committed.windowLevel.windowWidth;
    const double committedCenter = committed.windowLevel.windowCenter;
    for (int tick = 0; tick < 4; ++tick)
        (void)fixture.ports.interaction.update->SendUpdates();
    const auto held = fixture.ports.app.view->GetViewState();
    Check(held.volumeTransferFunction.opacityNodes.front().scalar == fullRangeFirst
        && held.isoThreshold == committedIso
        && held.windowLevel.windowWidth == committedWidth
        && held.windowLevel.windowCenter == committedCenter,
        "repeated owner ticks neither rescan nor replace the held default transfer", failures);
    fixture.gate->Release();
    Check(fixture.WaitForDefaultTransfer(source->data->self, robustFirst, 4),
        "late robust range replaces the default transfer function", failures);
    const auto applied = fixture.ports.app.view->GetViewState();
    // H051：峰值结果先应用时，默认传递函数顶部对齐材料峰 1000.0；峰值未就绪时
    // 顶部仍是稳健上界。两种调度先后都合法，但顶部必须与 autoMaterialValue 来源一致。
    const bool isTransferTopExpected = applied.autoMaterialValue.has_value()
        ? (*applied.autoMaterialValue == 1000.0
            && applied.volumeTransferFunction.opacityNodes.back().scalar == 1000.0)
        : applied.volumeTransferFunction.opacityNodes.back().scalar == robustLast;
    Check(isTransferTopExpected
        && applied.volumeTransferFunction.colorNodes.size() == 4
        && applied.isTransferAuto,
        "applied robust range keeps the automatic transfer source", failures);
    // 稳健值域只拥有传递函数：峰值完成后 ISO 与窗宽窗位必须是 AutoDisplayDefaults
    // 的选峰结果，不能因为稳健值域的迟到应用而改变。
    Check(fixture.WaitForPeakCompletion(), "peak completion after late transfer", failures);
    for (int tick = 0; tick < 10; ++tick)
        (void)fixture.ports.interaction.update->SendUpdates();
    Check(CheckAutomaticValues(fixture, 500.0, 1000.0 / (0.8 - 0.1), 500.0),
        "late robust range leaves ISO and window defaults to AutoDisplayDefaults", failures);
    const auto afterPeak = fixture.ports.app.view->GetViewState();
    Check(afterPeak.volumeTransferFunction.opacityNodes.front().scalar == robustFirst,
        "automatic ISO/window application does not restore the full-range transfer", failures);

    // 同一数据修订、不同绑定（切页/重绑）必须在提交时直接复用缓存值：
    // 若按绑定重新估计，提交瞬间只能得到完整值域回退节点。
    auto recordCopy = std::make_shared<DataRevision>(*source->data);
    recordCopy->payload = source->data->payload->CreateSnapshot();
    auto snapshotCopy = std::make_shared<VtkImageGridView>(*source);
    snapshotCopy->data = recordCopy;
    snapshotCopy->binding->revision = source->binding->revision + 1;
    Check(fixture.BeginCandidate(snapshotCopy, 803)
        && fixture.CommitCandidate(snapshotCopy, 803),
        "same-revision rebind commits while all workers remain gated", failures);
    const auto rebound = fixture.ports.app.view->GetViewState();
    Check(rebound.dataRevision == source->data->self
        && rebound.volumeTransferFunction.opacityNodes.size() == 4
        && rebound.volumeTransferFunction.opacityNodes.front().scalar == robustFirst
        && rebound.volumeTransferFunction.opacityNodes.back().scalar == robustLast,
        "same data revision reuses the cached robust range on rebind without rescanning",
        failures);

    // 显式传递函数：迟到结果不得覆盖；随后 Reset 能用缓存结果同步重建默认节点。
    auto explicitData = std::make_shared<TestData>();
    Check(SetBackgroundDominantSource(*explicitData),
        "robust range explicit source publication", failures);
    RuntimeFixture explicitFixture(explicitData, std::make_shared<HistogramConverter>());
    Check(explicitFixture.SetExplicitView(),
        "robust range explicit view parameters configure", failures);
    const auto explicitSource = explicitData->GetPrimaryImage();
    Check(explicitFixture.BeginCandidate(explicitSource, 802)
        && explicitFixture.CommitCandidate(explicitSource, 802),
        "robust range explicit source commits while workers remain gated", failures);
    explicitFixture.gate->Release();
    for (int tick = 0; tick < 20; ++tick) {
        const auto before = explicitFixture.wake->GetGeneration();
        (void)explicitFixture.ports.interaction.update->SendUpdates();
        (void)explicitFixture.wake->WaitForChange(
            before, Clock::now() + std::chrono::milliseconds(50));
    }
    const auto explicitState = explicitFixture.ports.app.view->GetViewState();
    Check(!explicitState.isTransferAuto
        && explicitState.volumeTransferFunction.opacityNodes.size() == 2
        && explicitState.volumeTransferFunction.opacityNodes.front().scalar == -900.0
        && explicitState.volumeTransferFunction.opacityNodes.back().scalar == 1000.0,
        "late robust range never overwrites an explicit transfer function", failures);
    AppViewUpdate reset;
    reset.resetTransfer = true;
    Check(explicitFixture.ports.app.view->SendViewUpdate(reset),
        "explicit transfer reset is accepted", failures);
    Check(explicitFixture.WaitForDefaultTransfer(explicitSource->data->self, robustFirst, 4),
        "a cached robust range rebuilds the default transfer without rescanning", failures);
    Check(fixture.window->renderCount == 0 && explicitFixture.window->renderCount == 0,
        "robust range regressions never call Render", failures);

    // 显式设置与完整值域回退逐位相同的节点：数值相等但来源是显式，迟到结果不得覆盖。
    auto equalData = std::make_shared<TestData>();
    Check(SetBackgroundDominantSource(*equalData),
        "robust range equal explicit source publication", failures);
    RuntimeFixture equalFixture(equalData, std::make_shared<HistogramConverter>());
    const auto equalSource = equalData->GetPrimaryImage();
    Check(equalFixture.BeginCandidate(equalSource, 805)
        && equalFixture.CommitCandidate(equalSource, 805),
        "robust range equal explicit source commits while workers remain gated", failures);
    VolumeTransferFunction fallbackTransfer;
    fallbackTransfer.colorNodes = {
        { 0.0, 0.75, 0.75, 0.75 }, { 18000.0, 0.75, 0.75, 0.75 },
        { 42000.0, 0.75, 0.75, 0.75 }, { 60000.0, 0.75, 0.75, 0.75 } };
    fallbackTransfer.opacityNodes = {
        { 0.0, 0.0 }, { 18000.0, 0.5 }, { 42000.0, 0.9 }, { 60000.0, 1.0 } };
    AppViewUpdate equalEdit;
    equalEdit.volumeTransferFunction = fallbackTransfer;
    const bool isEdited = equalFixture.ports.app.view->SendViewUpdate(equalEdit);
    const auto edited = equalFixture.ports.app.view->GetViewState();
    Check(isEdited && !edited.isTransferAuto
        && edited.volumeTransferFunction.opacityNodes.front().scalar == 0.0,
        "an explicit transfer equal to the fallback reports explicit provenance", failures);
    equalFixture.gate->Release();
    for (int tick = 0; tick < 40; ++tick) {
        const auto before = equalFixture.wake->GetGeneration();
        (void)equalFixture.ports.interaction.update->SendUpdates();
        (void)equalFixture.wake->WaitForChange(
            before, Clock::now() + std::chrono::milliseconds(50));
    }
    const auto equalState = equalFixture.ports.app.view->GetViewState();
    Check(!equalState.isTransferAuto
        && equalState.volumeTransferFunction.opacityNodes.size() == 4
        && equalState.volumeTransferFunction.opacityNodes.front().scalar == 0.0
        && equalState.volumeTransferFunction.opacityNodes.back().scalar == 60000.0,
        "late robust range never overwrites an explicit transfer equal to the fallback",
        failures);
    Check(equalFixture.window->renderCount == 0,
        "equal explicit transfer regression never calls Render", failures);
}

// 默认视线跟随体数据最短轴：ResetCamera(bounds) 保留上一次的 view plane normal，
// 所以先看最短 X、再换成最短 Z 的数据、并从切片返回 3D 时，必须重新按 Z 取景。
void TestDefaultCameraFollowsShortestAxis(int& failures)
{
    auto makeSource = [](const std::array<double, 3>& spacing,
                          std::shared_ptr<TestData>& data) {
        auto image = MakeBimodalImage();
        if (!image) return VtkImageGridSnapshot{};
        image->SetSpacing(spacing[0], spacing[1], spacing[2]);
        const double direction[9]{
            1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
        image->SetDirectionMatrix(direction);
        image->Modified();
        auto mask = MakeValidityMask(image);
        if (!mask || !data->SetImageWithMask(std::move(image), std::move(mask)))
            return VtkImageGridSnapshot{};
        return data->GetPrimaryImage();
    };
    auto data = std::make_shared<TestData>();
    auto histogram = std::make_shared<HistogramConverter>();
    RuntimeFixture fixture(data, histogram);
    auto source = makeSource({1.0, 10.0, 10.0}, data);
    if (!Check(source != nullptr, "camera axis source publication", failures)) return;
    if (!Check(fixture.BeginCandidate(source, 1401)
            && fixture.CommitCandidate(source, 1401),
            "camera axis X-shortest source commits", failures)) return;
    auto* camera = fixture.renderer->GetActiveCamera();
    const auto isAlongAxis = [&](const int axis) {
        const double* position = camera->GetPosition();
        const double* focal = camera->GetFocalPoint();
        const double delta[3]{
            position[0] - focal[0], position[1] - focal[1], position[2] - focal[2]};
        const double length = std::sqrt(
            delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        return length > 0.0 && std::abs(delta[axis]) >= length * 0.999;
    };
    Check(isAlongAxis(0),
        "default camera looks along the shortest X axis", failures);

    // 换成最短 Z 的数据，并经切片返回 3D（同一渲染器，旧朝向会残留）。
    auto zSource = makeSource({10.0, 10.0, 1.0}, data);
    if (!Check(zSource != nullptr
            && fixture.BeginCandidate(zSource, 1402)
            && fixture.CommitCandidate(zSource, 1402),
            "camera axis Z-shortest source commits", failures)) return;
    AppViewUpdate toSlice;
    toSlice.mode = VizMode::SliceFront_back;
    Check(fixture.ports.app.view->SendViewUpdate(toSlice),
        "camera axis slice mode is accepted", failures);
    (void)fixture.ports.interaction.update->SendUpdates();
    AppViewUpdate to3D;
    to3D.mode = VizMode::IsoSurface;
    Check(fixture.ports.app.view->SendViewUpdate(to3D),
        "camera axis 3D mode is accepted", failures);
    (void)fixture.ports.interaction.update->SendUpdates();
    Check(isAlongAxis(2),
        "returning to 3D looks along the shortest Z axis, not the stale slice direction",
        failures);
    const double* viewUp = camera->GetViewUp();
    Check(std::abs(viewUp[0]) < 1e-9 && std::abs(viewUp[1] - 1.0) < 1e-9
        && std::abs(viewUp[2]) < 1e-9,
        "default Z view keeps Y up", failures);
}

// 真正墙钟期限谓词：已过期不读数据返回空；未来期限与无期限结果逐项相同。
void TestRobustRangeDeadline(int& failures)
{
    using Clock = std::chrono::steady_clock;
    std::size_t reads = 0;
    const auto expired = Clock::now() - std::chrono::seconds(1);
    const auto empty = EstimateRobustScalarRange(
        64, [&](const std::size_t) { ++reads; return 1.0; },
        {}, expired);
    Check(!empty && reads == 0,
        "an already expired deadline returns no range without reading data", failures);

    std::vector<double> values;
    values.reserve(64);
    for (int index = 0; index < 64; ++index)
        values.push_back(index < 50 ? 0.0 : (index < 62 ? 1000.0 : 60000.0));
    const auto read = [&](const std::size_t index) { return values[index]; };
    const auto future = EstimateRobustScalarRange(
        values.size(), read, {}, Clock::now() + std::chrono::hours(1));
    const auto plain = EstimateRobustScalarRange(values.size(), read);
    Check(future && plain
        && future->lower == plain->lower
        && future->upper == plain->upper
        && future->noiseUpper == plain->noiseUpper
        && future->hasNoiseBand == plain->hasNoiseBand,
        "a future deadline produces the same range as no deadline", failures);
}

int GetAutoDisplayDefaultsFailCount()
{
    int failures = 0;
    TestBimodalDefaultAndCache(failures);
    TestPeakFallbacks(failures);
    TestExplicitAndInFlightOverride(failures);
    TestSuppliedAutoWindowAndSourceReset(failures);
    TestAutoWindowSnapshotRestore(failures);
    TestPureAutoPreservesWindowWidth(failures);
    TestRejectedAutoWindowPreservesIntent(failures);
    TestCancellationAndStop(failures);
    TestCancelledCacheRetry(failures);
    TestIdleCompletionApplies(failures);
    TestPublishedDataViewKeepsDefaults(failures);
    TestSustainedCancellationNoSpin(failures);
    TestNonImageCommitKeepsNoCandidate(failures);
    TestProductReplacementRefreshesClip(failures);
    TestClipCoverageDetectsUncoveredRange(failures);
    TestDefaultCameraFollowsShortestAxis(failures);
    TestPreparationOwnership(failures);
    TestLoadTimeEditSurvivesNewSource(failures);
    TestAutoIsoResetAndReadback(failures);
    TestRobustRangeOffUI(failures);
    TestRobustRangeDeadline(failures);
    return failures;
}
