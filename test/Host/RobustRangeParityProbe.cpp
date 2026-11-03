// 真实数据最终展示默认值的逐位对比探针（不注册为 CTest）。
// 用法：
//   RobustRangeParityProbe --raw <file> --dims X,Y,Z --spacing sx,sy,sz
//       --type Float32|UInt16 [--timeout-seconds N]
// 依次完成 RAW 加载、数据提交和后台默认值收敛，输出单行 JSON；
// 改动前后各运行一次，比较 transferNodes/colorNodes/iso/window 的精确文本。
#include "App/Services/AppServiceFactory.h"
#include "App/Services/AppPorts.h"
#include "App/AppState.h"
#include "App/AppStateEvents.h"
#include "Data/DataConverters.h"
#include "Data/DataManager.h"
#include "Data/DataPayloads.h"
#include "Render/Support/BaseVisualStrategy.h"
#include "../../MVVCVTK/src/Data/Support/RobustScalarRangeEstimator.h"

#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

class PassiveStrategy final : public BaseVisualStrategy {
public:
    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}
    bool SetProductCommit() override { return true; }
    RenderTransitionState GetTransitionState() const override { return {}; }
};

class RenderWindowProbe final : public vtkRenderWindow {
public:
    static RenderWindowProbe* New() { return new RenderWindowProbe; }
    vtkTypeMacro(RenderWindowProbe, vtkRenderWindow);
    void Render() override { ++renderCount; }
    int renderCount = 0;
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
private:
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::uint64_t generation = 0;
};

std::string FormatExact(const double value)
{
    char buffer[48]{};
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

std::optional<RobustScalarRange> GetExpectedRobustRange(vtkImageData* image)
{
    auto* scalars = image && image->GetPointData()
        ? image->GetPointData()->GetScalars() : nullptr;
    if (!scalars) return std::nullopt;
    const auto count = static_cast<std::size_t>(scalars->GetNumberOfTuples());
    return EstimateRobustScalarRange(count,
        [scalars](const std::size_t index) {
            return scalars->GetComponent(static_cast<vtkIdType>(index), 0);
        });
}

std::vector<std::string> Split(const std::string& text, const char separator)
{
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, separator)) parts.push_back(part);
    return parts;
}

bool ParseInts(const std::string& text, std::array<int, 3>& out)
{
    const auto parts = Split(text, ',');
    if (parts.size() != 3) return false;
    for (std::size_t i = 0; i < 3; ++i) {
        try { out[i] = std::stoi(parts[i]); } catch (...) { return false; }
        if (out[i] <= 0) return false;
    }
    return true;
}

bool ParseDoubles(const std::string& text, std::array<double, 3>& out)
{
    const auto parts = Split(text, ',');
    if (parts.size() != 3) return false;
    for (std::size_t i = 0; i < 3; ++i) {
        try { out[i] = std::stod(parts[i]); } catch (...) { return false; }
        if (!std::isfinite(out[i]) || out[i] <= 0.0) return false;
    }
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    std::string rawPath;
    std::string dims;
    std::string spacing;
    std::string type = "Float32";
    int timeoutSeconds = 300;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string key = argv[i];
        const std::string value = argv[i + 1];
        if (key == "--raw") { rawPath = value; ++i; }
        else if (key == "--dims") { dims = value; ++i; }
        else if (key == "--spacing") { spacing = value; ++i; }
        else if (key == "--type") { type = value; ++i; }
        else if (key == "--timeout-seconds") { timeoutSeconds = std::stoi(value); ++i; }
    }
    std::array<int, 3> dimensions{};
    std::array<double, 3> voxelSpacing{};
    if (rawPath.empty() || !ParseInts(dims, dimensions)
        || !ParseDoubles(spacing, voxelSpacing)) {
        std::cerr << "missing or invalid --raw/--dims/--spacing\n";
        return 2;
    }
    ImageValueType sourceType = ImageValueType::Float32;
    if (type == "UInt16") sourceType = ImageValueType::UInt16;
    else if (type == "Float16") sourceType = ImageValueType::Float16;
    else if (type != "Float32") {
        std::cerr << "unsupported --type\n";
        return 2;
    }

    auto data = std::make_shared<RawVolumeDataManager>();
    ImageMetadata metadata;
    metadata.identity.datasetId = "robust-range-parity-probe";
    metadata.source.kind = ImageSourceKind::RawFile;
    metadata.source.uri = rawPath;
    metadata.sourceValueType = sourceType;
    const std::array<double, 9> direction{
        1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 };
    const auto layout = VolumeLayout::Create(
        dimensions, voxelSpacing, { 0.0, 0.0, 0.0 }, direction, metadata);
    if (!layout || !data->SetDataLoaded(rawPath, *layout)) {
        std::cerr << "RAW load failed\n";
        return 3;
    }
    VtkImageGridSnapshot published;
    if (!data->SetLoadCommit(data->GetLoadStage(), published) || !published) {
        std::cerr << "RAW publish failed\n";
        return 3;
    }

    auto wake = std::make_shared<OwnerWake>();
    auto events = std::make_shared<SharedStateBroadcaster>();
    auto state = std::make_shared<SharedInteractionState>(events);
    auto histogram = std::make_shared<HistogramConverter>();
    AppServiceArgs args;
    args.dataManager = data;
    args.interactionState = state;
    args.eventSource = events;
    args.histogram = histogram;
    args.onWorkAvailable = [wake] { wake->Notify(); };
    args.strategyCreate = [](const VizMode) -> std::shared_ptr<AbstractVisualStrategy> {
        return std::make_shared<PassiveStrategy>();
    };
    auto ports = CreateAppPorts(std::move(args));
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto window = vtkSmartPointer<RenderWindowProbe>::New();
    if (!ports.renderBind->SetRenderTarget(window, renderer)) {
        std::cerr << "render target binding failed\n";
        return 4;
    }
    const auto snapshot = data->GetPrimaryImage();
    if (!snapshot) {
        std::cerr << "published snapshot missing\n";
        return 4;
    }

    constexpr std::uint64_t revision = 1;
    if (ports.dataStage->StartDataStage(snapshot, revision) != DataStageStatus::Preparing) {
        std::cerr << "stage start failed\n";
        return 4;
    }
    if (ports.dataStage->SetDataStageReady(snapshot, revision) != DataStageStatus::Ready) {
        std::cerr << "stage ready failed\n";
        return 4;
    }
    if (!ports.dataStage->SetViewStage(snapshot, revision)) {
        std::cerr << "view stage failed\n";
        return 4;
    }
    ports.dataStage->SetDataStageComplete(revision);

    const auto deadline = Clock::now() + std::chrono::seconds(timeoutSeconds);
    const auto expected = GetExpectedRobustRange(snapshot->image);
    const double expectedFirst = expected
        ? (expected->hasNoiseBand ? expected->noiseUpper : expected->lower) : 0.0;
    std::shared_ptr<AutoIsoTask> peakTask;
    bool peakSettled = false;
    int stableTicks = 0;
    std::string lastTransfer;
    const auto converged = [&] {
        const auto view = ports.app.view->GetViewState();
        if (!view.volumeTransferFunction.opacityNodes.empty()) {
            std::stringstream text;
            for (const auto& node : view.volumeTransferFunction.opacityNodes)
                text << FormatExact(node.scalar) << ';';
            if (text.str() != lastTransfer) {
                lastTransfer = text.str();
                stableTicks = 0;
            }
            else {
                ++stableTicks;
            }
        }
        if (expected && !view.volumeTransferFunction.opacityNodes.empty()
            && view.volumeTransferFunction.opacityNodes.front().scalar != expectedFirst) {
            return false;
        }
        return expected ? stableTicks >= 20 : stableTicks >= 200;
    };
    while (Clock::now() < deadline) {
        const auto before = wake->GetGeneration();
        (void)ports.interaction.update->SendUpdates();
        if (!peakSettled && !peakTask) {
            const auto payload = std::dynamic_pointer_cast<const ImageGrid3DPayload>(
                snapshot->data->payload);
            if (payload) {
                (void)histogram->StartAutoIso(snapshot->data->self, payload,
                    [](RenderLaneWork) { return TaskAdmissionResult::InvalidRequest; },
                    peakTask);
            }
        }
        if (peakTask && peakTask->GetResult()) peakSettled = true;
        if (peakSettled && converged()) break;
        (void)wake->WaitForChange(
            before, std::min(deadline, Clock::now() + std::chrono::milliseconds(50)));
    }
    for (int tick = 0; tick < 20; ++tick)
        (void)ports.interaction.update->SendUpdates();

    const auto view = ports.app.view->GetViewState();
    std::ostringstream output;
    output << '{'
        << "\"raw\":\"" << rawPath << "\","
        << "\"type\":\"" << type << "\","
        << "\"dims\":\"" << dims << "\","
        << "\"revision\":" << view.dataRevision.generation << ','
        << "\"dataReady\":" << (view.dataRevision == snapshot->data->self ? "true" : "false") << ','
        << "\"transferAuto\":" << (view.isTransferAuto ? "true" : "false") << ','
        << "\"opacityNodes\":[";
    for (std::size_t i = 0; i < view.volumeTransferFunction.opacityNodes.size(); ++i) {
        const auto& node = view.volumeTransferFunction.opacityNodes[i];
        if (i) output << ',';
        output << '[' << FormatExact(node.scalar) << ',' << FormatExact(node.opacity) << ']';
    }
    output << "],\"colorNodes\":[";
    for (std::size_t i = 0; i < view.volumeTransferFunction.colorNodes.size(); ++i) {
        const auto& node = view.volumeTransferFunction.colorNodes[i];
        if (i) output << ',';
        output << '[' << FormatExact(node.scalar) << ',' << FormatExact(node.r)
               << ',' << FormatExact(node.g) << ',' << FormatExact(node.b) << ']';
    }
    output << "],"
        << "\"iso\":" << FormatExact(view.isoThreshold) << ','
        << "\"windowWidth\":" << FormatExact(view.windowLevel.windowWidth) << ','
        << "\"windowCenter\":" << FormatExact(view.windowLevel.windowCenter) << ','
        << "\"windowMode\":" << (view.windowLevelMode == WindowLevelMode::Auto ? "\"Auto\"" : "\"Manual\"") << ','
        << "\"autoIso\":";
    if (view.autoIsoThreshold) output << FormatExact(*view.autoIsoThreshold);
    else output << "null";
    output << ",\"autoBackground\":";
    if (view.autoBackgroundValue) output << FormatExact(*view.autoBackgroundValue);
    else output << "null";
    output << ",\"autoMaterial\":";
    if (view.autoMaterialValue) output << FormatExact(*view.autoMaterialValue);
    else output << "null";
    output << ",\"expectedRobust\":";
    if (expected) {
        output << '[' << FormatExact(expected->lower) << ','
               << FormatExact(expected->upper) << ','
               << FormatExact(expected->noiseUpper) << ','
               << (expected->hasNoiseBand ? "true" : "false") << ']';
    }
    else {
        output << "null";
    }
    output << ",\"wakeLevel\":" << (peakSettled ? 1 : 0)
        << ",\"renderCalls\":" << window->renderCount
        << '}';
    std::cout << output.str() << std::endl;

    if (ports.taskControl)
        (void)ports.taskControl->StopTasks(
            Clock::now() + std::chrono::seconds(30));
    return 0;
}
