#include "SurfaceHistogramEstimator.h"
#include "SurfaceCpuSampling.h"
#include "Host/SurfaceDeterminationHostTypes.h"
#include "ImagePeakEstimator.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <numeric>
#include <utility>
#include <vector>

namespace {

using Point3 = std::array<double, 3>;

struct RoiSamplingBox final
{
    std::array<int, 3> minimum{};
    std::array<int, 3> maximum{};
    std::size_t count = 0;
};

Point3 GetRoiVoxelModelPoint(const SurfaceHistogramInput& input, const int x, const int y, const int z)
{
    const Point3 index{ double(x + input.extentMinimum[0]),
        double(y + input.extentMinimum[1]), double(z + input.extentMinimum[2]) };
    Point3 point{};
    for (std::size_t row = 0; row < 3; ++row)
        point[row] = input.origin[row] + input.indexToModel[row * 3] * index[0]
            + input.indexToModel[row * 3 + 1] * index[1]
            + input.indexToModel[row * 3 + 2] * index[2];
    return point;
}

std::size_t GetRoiTupleIndex(const SurfaceHistogramInput& input, const int x, const int y, const int z)
{
    return static_cast<std::size_t>(x)
        + static_cast<std::size_t>(input.dimensions[0])
            * (static_cast<std::size_t>(y)
                + static_cast<std::size_t>(input.dimensions[1]) * static_cast<std::size_t>(z));
}

// ROI 包围盒按源索引求交；体素中心落在范围外的直接排除。返回 false 仅表示
// 输入变换/范围不可用；区域为空时返回 true 且 count==0。
bool GetRoiSamplingBox(const SurfaceHistogramInput& input, const RoiReadView& roi, RoiSamplingBox& box)
{
    if (!std::isfinite(input.origin[0]) || !std::isfinite(input.origin[1])
        || !std::isfinite(input.origin[2]))
        return false;
    const auto bounds = roi.GetBounds();
    for (const double value : bounds) if (!std::isfinite(value)) return false;
    std::array<double, 3> low{ std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
        std::numeric_limits<double>::max() };
    std::array<double, 3> high{ std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::lowest() };
    for (int corner = 0; corner < 8; ++corner) {
        const Point3 model{ bounds[(corner & 1) ? 1 : 0], bounds[(corner & 2) ? 3 : 2],
            bounds[(corner & 4) ? 5 : 4] };
        const Point3 delta{ model[0] - input.origin[0], model[1] - input.origin[1],
            model[2] - input.origin[2] };
        Point3 index{};
        for (std::size_t row = 0; row < 3; ++row)
            index[row] = input.modelToIndex[row * 3] * delta[0]
                + input.modelToIndex[row * 3 + 1] * delta[1]
                + input.modelToIndex[row * 3 + 2] * delta[2];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(index[axis])) return false;
            low[axis] = std::min(low[axis], index[axis] - double(input.extentMinimum[axis]));
            high[axis] = std::max(high[axis], index[axis] - double(input.extentMinimum[axis]));
        }
    }
    box.count = 1;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double last = double(input.dimensions[axis] - 1);
        if (high[axis] < 0.0 || low[axis] > last) { box.count = 0; return true; }
        // 半体素裕量 + 1 个体素安全边界，保证边界体素中心仍被谓词判定。
        const auto first = std::clamp(std::floor(low[axis]) - 1.0, 0.0, last);
        const auto final = std::clamp(std::ceil(high[axis]) + 1.0, 0.0, last);
        box.minimum[axis] = static_cast<int>(first);
        box.maximum[axis] = static_cast<int>(final);
        const auto extent = static_cast<std::size_t>(box.maximum[axis] - box.minimum[axis] + 1);
        if (extent == 0 || box.count > std::numeric_limits<std::size_t>::max() / extent) return false;
        box.count *= extent;
    }
    return true;
}

enum class RoiScanStatus : std::uint8_t { Ok, Cancelled, QueryFailed };

// 每个工作区间创建私有 ROI 查询：RoiQuery 由单一 worker 独占，不能跨线程共享。
template <class Body>
RoiScanStatus RunRoiQueries(const std::vector<const RoiReadView*>& rois,
    const RoiSamplingBox& box, const std::function<bool()>& cancelled,
    const bool allowParallel, Body&& body)
{
    std::atomic<bool> wasCancelled{ false };
    std::atomic<bool> queryFailed{ false };
    const auto runRange = [&](std::size_t begin, std::size_t end) {
        std::vector<RoiQueryResult> results(rois.size());
        std::vector<const RoiQuery*> queries;
        queries.reserve(rois.size());
        for (std::size_t index = 0; index < rois.size(); ++index) {
            results[index] = rois[index]->GetQuery();
            if (results[index].error != RoiError::None || !results[index].query) {
                queryFailed.store(true, std::memory_order_relaxed);
                return;
            }
            queries.push_back(results[index].query.get());
        }
        body(queries, begin, end);
    };
    try {
        if (allowParallel) {
            SurfaceCpu::RunPointSampling(box.count,
                SurfaceCpu::GetCpuSamplingPlan().threadLimit, cancelled, runRange);
        }
        else {
            runRange(std::size_t(0), box.count);
        }
    }
    catch (const SurfaceCpu::SurfaceCancelled&) {
        wasCancelled.store(true, std::memory_order_relaxed);
    }
    if (queryFailed.load(std::memory_order_relaxed)) return RoiScanStatus::QueryFailed;
    if (wasCancelled.load(std::memory_order_relaxed)) return RoiScanStatus::Cancelled;
    return RoiScanStatus::Ok;
}

struct RoiHistogramScale final
{
    double minimum = 0.0;
    double maximum = 0.0;
    double binWidth = 0.0;
    double scale = 0.0;
    double fineWidth = 0.0;
    double fineScale = 0.0;
};

RoiHistogramScale GetRoiHistogramScale(const double minimum, const double maximum,
    const std::size_t fineBinCount)
{
    RoiHistogramScale bins;
    bins.minimum = minimum;
    bins.maximum = maximum;
    bins.binWidth = (maximum - minimum) / double(ImagePeakDetail::histogramBinCount - 1);
    bins.scale = double(ImagePeakDetail::histogramBinCount - 1) / (maximum - minimum);
    bins.fineWidth = (maximum - minimum) / double(fineBinCount - 1);
    bins.fineScale = double(fineBinCount - 1) / (maximum - minimum);
    return bins;
}

std::size_t GetRoiCoarseBin(const RoiHistogramScale& bins, const double value)
{
    return static_cast<std::size_t>(std::clamp(
        std::llround((value - bins.minimum) * bins.scale), 0LL,
        static_cast<long long>(ImagePeakDetail::histogramBinCount - 1)));
}

std::size_t GetRoiFineBin(const RoiHistogramScale& bins, const double value, const std::size_t fineBinCount)
{
    return static_cast<std::size_t>(std::clamp(
        std::llround((value - bins.minimum) * bins.fineScale), 0LL,
        static_cast<long long>(fineBinCount - 1)));
}

// 与全卷估计同一粗核/细核口径；只换采样域，不改变峰对判定规则。
struct RoiPeak final
{
    std::size_t index = 0;
    double height = 0.0;
    std::size_t left = 0;
    std::size_t right = ImagePeakDetail::histogramBinCount;
};

bool SelectRoiPeakPair(const std::array<std::uint64_t, ImagePeakDetail::histogramBinCount>& coarse,
    const std::uint64_t validCount, RoiPeak& background, RoiPeak& material)
{
    using ImagePeakDetail::GetSmoothCount;
    constexpr std::size_t binCount = ImagePeakDetail::histogramBinCount;
    std::array<double, binCount> smooth{};
    for (std::size_t index = 0; index < binCount; ++index)
        smooth[index] = GetSmoothCount(coarse, index);
    std::vector<RoiPeak> peaks;
    peaks.reserve(binCount);
    for (std::size_t index = 0; index < binCount; ++index) {
        const double left = index == 0 ? -1.0 : smooth[index - 1];
        const double right = index + 1 == binCount ? -1.0 : smooth[index + 1];
        if (smooth[index] >= left && smooth[index] >= right && smooth[index] > 0.0)
            peaks.push_back({ index, smooth[index] });
    }
    std::sort(peaks.begin(), peaks.end(), [](const RoiPeak& left, const RoiPeak& right) {
        if (left.height != right.height) return left.height > right.height;
        return left.index < right.index;
    });
    if (peaks.empty()) return false;
    const std::size_t minimumSeparation = binCount / 10;
    const double minimumPeakHeight = std::max(2.0, double(validCount) * 1.0e-5);
    std::vector<RoiPeak> groups;
    for (const auto& peak : peaks) {
        if (peak.height < minimumPeakHeight) continue;
        const bool separated = std::all_of(groups.begin(), groups.end(), [&](const RoiPeak& group) {
            const auto low = std::min(peak.index, group.index);
            const auto high = std::max(peak.index, group.index);
            if (high - low < minimumSeparation) return false;
            const auto valley = *std::min_element(smooth.begin() + low, smooth.begin() + high + 1);
            const auto lowerPeak = std::min(peak.height, group.height);
            return valley <= 0.7 * lowerPeak
                || lowerPeak - valley >= ImagePeakDetail::peakCountMargin * std::sqrt(lowerPeak + valley);
        });
        if (separated) groups.push_back(peak);
    }
    if (groups.size() < 2) return false;
    std::sort(groups.begin(), groups.end(), [](const RoiPeak& left, const RoiPeak& right) {
        return left.index < right.index;
    });
    std::vector<std::uint64_t> counts(groups.size());
    for (std::size_t index = 0; index < groups.size(); ++index) {
        const auto left = index == 0 ? std::ptrdiff_t{ 0 }
            : std::min_element(smooth.begin() + groups[index - 1].index,
                smooth.begin() + groups[index].index + 1) - smooth.begin();
        const auto right = index + 1 < groups.size()
            ? std::min_element(smooth.begin() + groups[index].index,
                smooth.begin() + groups[index + 1].index + 1) - smooth.begin()
            : static_cast<std::ptrdiff_t>(binCount);
        groups[index].left = static_cast<std::size_t>(left);
        groups[index].right = static_cast<std::size_t>(right);
        counts[index] = std::accumulate(coarse.begin() + left, coarse.begin() + right,
            std::uint64_t{ 0 });
    }
    const auto maximumCount = *std::max_element(counts.begin(), counts.end());
    std::size_t backgroundIndex = 0;
    while (backgroundIndex < groups.size()
        && (groups[backgroundIndex].height < 0.01 * peaks.front().height
            || counts[backgroundIndex] < 0.05 * maximumCount)) ++backgroundIndex;
    std::uint64_t largestCount = 0;
    bool found = false;
    for (std::size_t index = backgroundIndex + 1; index < groups.size(); ++index) {
        if (counts[index] > largestCount) {
            largestCount = counts[index];
            material = groups[index];
            background = groups[backgroundIndex];
            found = true;
        }
    }
    return found;
}

std::optional<double> RefineRoiPeak(const RoiPeak& peak,
    const std::vector<std::uint64_t>& fineHistogram, const RoiHistogramScale& bins,
    const std::function<bool()>& cancelled)
{
    constexpr std::size_t binCount = ImagePeakDetail::histogramBinCount;
    const auto fineRadius = static_cast<std::size_t>(std::ceil(std::sqrt(8.0)
        * double(fineHistogram.size() - 1) / double(binCount - 1)));
    const double valleyLeft = peak.left == 0 ? bins.minimum
        : bins.minimum + (double(peak.left) - 0.5) * bins.binWidth;
    const double valleyRight = peak.right == binCount ? bins.maximum
        : bins.minimum + (double(peak.right) - 0.5) * bins.binWidth;
    const double halfDistance = 0.5 * double(binCount / 10);
    const double left = std::max(valleyLeft,
        bins.minimum + (double(peak.index) - halfDistance) * bins.binWidth);
    const double right = std::min(valleyRight,
        bins.minimum + (double(peak.index) + halfDistance) * bins.binWidth);
    const auto first = static_cast<std::size_t>(std::clamp(
        std::ceil((left - bins.minimum) / bins.fineWidth), 0.0, double(fineHistogram.size() - 1)));
    const auto last = static_cast<std::size_t>(std::clamp(
        std::floor((right - bins.minimum) / bins.fineWidth), 0.0, double(fineHistogram.size() - 1)));
    double height = 0.0;
    auto selectedIndex = first;
    for (auto index = first; index <= last; ++index) {
        if ((index & 63U) == 0 && cancelled && cancelled()) return std::nullopt;
        const auto value = ImagePeakDetail::GetSmoothCount(fineHistogram, index, fineRadius, false);
        if (value > height) { height = value; selectedIndex = index; }
    }
    return height > 0.0
        ? std::optional<double>{ bins.minimum + double(selectedIndex) * bins.fineWidth }
        : std::nullopt;
}

} // namespace

SurfaceFailureReason SurfaceHistogramEstimator::BuildEstimate(const SurfaceHistogramInput& input,
    const std::function<bool()>& cancelled,
    std::optional<SurfaceIsoEstimate>& estimate, std::string& message,
    SurfaceHistogramStats* statistics)
{
    estimate.reset();
    message.clear();

    ImagePeakStats peakStats;
    peakStats.workingBytes = GetWorkingBytes();
    struct StatsGuard final {
        SurfaceHistogramStats* output;
        const ImagePeakStats& value;
        ~StatsGuard()
        {
            if (output) {
                *output = {value.rangeMs, value.countMs, value.peakMs,
                    value.workers, value.workingBytes};
            }
        }
    } statsGuard{statistics, peakStats};

    const ImagePeakInput peakInput{
        input.dimensions, input.values, input.readScalar, input.validity};
    std::function<unsigned()> getThreadLimit;
    ImagePeakDispatch dispatch;
    if (input.allowParallel) {
        // 与原实现一样，在输入/取消检查和范围探测后才查询 CPU 规划。
        getThreadLimit = [] { return SurfaceCpu::GetCpuSamplingPlan().threadLimit; };
        dispatch = [](const std::size_t pointCount, const unsigned limit,
            const std::function<bool()>& stopRequested,
            const std::function<void(std::size_t, std::size_t)>& sample) {
            try {
                return SurfaceCpu::RunPointSampling(pointCount, limit, stopRequested, sample);
            } catch (const SurfaceCpu::SurfaceCancelled&) {
                return 0U;
            }
        };
    }

    std::optional<ImagePeakEstimate> peakEstimate;
    const auto failure = ImagePeakEstimator::BuildEstimate(
        peakInput, cancelled, peakEstimate, message, &peakStats, 1, std::move(dispatch), getThreadLimit);
    if (peakEstimate) {
        SurfaceIsoEstimate surfaceEstimate{
            peakEstimate->isoValue,
            peakEstimate->backgroundValue,
            peakEstimate->materialValue,
            peakEstimate->sampleCount,
            peakEstimate->excludedSampleCount,
            peakEstimate->separationRatio};
        surfaceEstimate.histogramCounts = peakEstimate->histogramCounts;
        surfaceEstimate.histogramEdges = peakEstimate->histogramEdges;
        surfaceEstimate.histogramSampleSteps = peakEstimate->histogramSampleSteps;
        estimate = std::move(surfaceEstimate);
    }

    switch (failure) {
    case ImagePeakFailure::None: return SurfaceFailureReason::None;
    case ImagePeakFailure::InvalidSource: return SurfaceFailureReason::InvalidSource;
    case ImagePeakFailure::InvalidGeometry: return SurfaceFailureReason::InvalidGeometry;
    case ImagePeakFailure::ThresholdUnreliable: return SurfaceFailureReason::ThresholdUnreliable;
    case ImagePeakFailure::Cancelled: return SurfaceFailureReason::Cancelled;
    }
    return SurfaceFailureReason::InternalError;
}

SurfaceFailureReason SurfaceHistogramEstimator::BuildRoiEstimate(const SurfaceHistogramInput& input,
    const std::function<bool()>& cancelled, std::optional<SurfaceIsoEstimate>& estimate,
    std::string& message, SurfaceHistogramStats* statistics)
{
    estimate.reset();
    message.clear();
    const auto started = std::chrono::steady_clock::now();
    SurfaceHistogramStats stats;
    stats.workingBytes = GetWorkingBytes();
    struct StatsGuard final {
        SurfaceHistogramStats& value;
        SurfaceHistogramStats* output;
        ~StatsGuard() { if (output) *output = value; }
    } statsGuard{ stats, statistics };

    if (!input.roi || !input.values || !input.readScalar) {
        message = "Surface analysis ROI histogram input is unavailable.";
        return SurfaceFailureReason::InvalidSource;
    }
    std::size_t voxelCount = 1;
    for (const int dimension : input.dimensions) {
        if (dimension < 2
            || voxelCount > std::numeric_limits<std::size_t>::max() / std::size_t(dimension)) {
            message = "Surface analysis ROI histogram geometry is invalid.";
            return SurfaceFailureReason::InvalidGeometry;
        }
        voxelCount *= static_cast<std::size_t>(dimension);
    }
    RoiSamplingBox box;
    if (!GetRoiSamplingBox(input, *input.roi, box)) {
        message = "Surface analysis ROI geometry could not be mapped to the source grid.";
        return SurfaceFailureReason::InvalidGeometry;
    }
    if (!box.count) {
        message = "Surface analysis ROI covers no source voxels.";
        return SurfaceFailureReason::InvalidRoi;
    }
    // 区间内部观察到的取消必须显式上报，不能把部分扫描当作完整统计。
    std::atomic<bool> scanCancelled{ false };
    const auto isCancelled = [&] {
        const bool value = cancelled && cancelled();
        if (value) scanCancelled.store(true, std::memory_order_relaxed);
        return value;
    };
    if (isCancelled()) {
        message = "Surface analysis ROI histogram estimation was cancelled.";
        return SurfaceFailureReason::Cancelled;
    }

    struct Totals final {
        std::uint64_t valid = 0, excluded = 0;
        double minimum = std::numeric_limits<double>::max();
        double maximum = std::numeric_limits<double>::lowest();
    };
    Totals totals;
    std::mutex mergeMutex;
    const std::vector<const RoiReadView*> rois{ input.roi };
    auto scanStatus = RunRoiQueries(rois, box, isCancelled, input.allowParallel,
        [&](const std::vector<const RoiQuery*>& queries, const std::size_t begin, const std::size_t end) {
            Totals local;
            const auto& query = *queries.front();
            const auto width = static_cast<std::size_t>(box.maximum[0] - box.minimum[0] + 1);
            const auto height = static_cast<std::size_t>(box.maximum[1] - box.minimum[1] + 1);
            const auto plane = width * height;
            for (std::size_t linear = begin; linear < end; ++linear) {
                if ((linear & 65535U) == 0 && isCancelled()) return;
                const auto x = box.minimum[0] + static_cast<int>(linear % width);
                const auto y = box.minimum[1] + static_cast<int>((linear / width) % height);
                const auto z = box.minimum[2] + static_cast<int>(linear / plane);
                if (!query.GetContains(GetRoiVoxelModelPoint(input, x, y, z))) continue;
                const auto index = GetRoiTupleIndex(input, x, y, z);
                const auto value = input.readScalar(input.values, index);
                if ((input.validity && input.validity[index] == 0) || !std::isfinite(value)) {
                    ++local.excluded;
                    continue;
                }
                ++local.valid;
                local.minimum = std::min(local.minimum, value);
                local.maximum = std::max(local.maximum, value);
            }
            const std::lock_guard<std::mutex> lock(mergeMutex);
            totals.valid += local.valid;
            totals.excluded += local.excluded;
            totals.minimum = std::min(totals.minimum, local.minimum);
            totals.maximum = std::max(totals.maximum, local.maximum);
        });
    if (scanCancelled.load(std::memory_order_relaxed) || scanStatus == RoiScanStatus::Cancelled) {
        message = "Surface analysis ROI histogram estimation was cancelled.";
        return SurfaceFailureReason::Cancelled;
    }
    if (scanStatus == RoiScanStatus::QueryFailed) {
        message = "Surface analysis ROI predicate is unavailable.";
        return SurfaceFailureReason::InvalidRoi;
    }
    stats.rangeMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();
    if (totals.valid < 16) {
        message = "Surface analysis ROI requires at least 16 valid voxels for an automatic threshold.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    if (!std::isfinite(totals.minimum) || !std::isfinite(totals.maximum)
        || !std::isfinite(totals.maximum - totals.minimum)
        || totals.maximum - totals.minimum <= ImagePeakDetail::geometryEpsilon
            * std::max({ 1.0, std::abs(totals.minimum), std::abs(totals.maximum) })) {
        message = "Surface analysis ROI has a degenerate scalar range.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }

    const auto bins = GetRoiHistogramScale(totals.minimum, totals.maximum, fineBinCount);
    std::array<std::uint64_t, ImagePeakDetail::histogramBinCount> coarse{};
    std::vector<std::uint64_t> fine(fineBinCount);
    const auto countStarted = std::chrono::steady_clock::now();
    scanStatus = RunRoiQueries(rois, box, isCancelled, input.allowParallel,
        [&](const std::vector<const RoiQuery*>& queries, const std::size_t begin, const std::size_t end) {
            std::array<std::uint64_t, ImagePeakDetail::histogramBinCount> localCoarse{};
            std::vector<std::uint64_t> localFine(fineBinCount);
            const auto& query = *queries.front();
            const auto width = static_cast<std::size_t>(box.maximum[0] - box.minimum[0] + 1);
            const auto height = static_cast<std::size_t>(box.maximum[1] - box.minimum[1] + 1);
            const auto plane = width * height;
            for (std::size_t linear = begin; linear < end; ++linear) {
                if ((linear & 65535U) == 0 && isCancelled()) return;
                const auto x = box.minimum[0] + static_cast<int>(linear % width);
                const auto y = box.minimum[1] + static_cast<int>((linear / width) % height);
                const auto z = box.minimum[2] + static_cast<int>(linear / plane);
                if (!query.GetContains(GetRoiVoxelModelPoint(input, x, y, z))) continue;
                const auto index = GetRoiTupleIndex(input, x, y, z);
                const auto value = input.readScalar(input.values, index);
                if ((input.validity && input.validity[index] == 0) || !std::isfinite(value)
                    || value < totals.minimum || value > totals.maximum) continue;
                ++localCoarse[GetRoiCoarseBin(bins, value)];
                ++localFine[GetRoiFineBin(bins, value, fineBinCount)];
            }
            const std::lock_guard<std::mutex> lock(mergeMutex);
            for (std::size_t index = 0; index < coarse.size(); ++index) coarse[index] += localCoarse[index];
            for (std::size_t index = 0; index < fine.size(); ++index) fine[index] += localFine[index];
        });
    if (scanCancelled.load(std::memory_order_relaxed) || scanStatus == RoiScanStatus::Cancelled) {
        message = "Surface analysis ROI histogram estimation was cancelled.";
        return SurfaceFailureReason::Cancelled;
    }
    if (scanStatus == RoiScanStatus::QueryFailed) {
        message = "Surface analysis ROI predicate is unavailable.";
        return SurfaceFailureReason::InvalidRoi;
    }
    stats.countMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - countStarted).count();

    const auto peakStarted = std::chrono::steady_clock::now();
    RoiPeak background, material;
    if (!SelectRoiPeakPair(coarse, totals.valid, background, material)) {
        message = "Surface analysis ROI could not identify two reliable peaks."
            " (set the ISO threshold manually or enlarge the ROI.)";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    const auto backgroundPeak = RefineRoiPeak(background, fine, bins, isCancelled);
    const auto materialPeak = RefineRoiPeak(material, fine, bins, isCancelled);
    if (!backgroundPeak || !materialPeak) {
        if (scanCancelled.load(std::memory_order_relaxed)) {
            message = "Surface analysis ROI histogram estimation was cancelled.";
            return SurfaceFailureReason::Cancelled;
        }
        message = "Surface analysis ROI peak refinement failed.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    if (!std::isfinite(*backgroundPeak) || !std::isfinite(*materialPeak)
        || !(*backgroundPeak < *materialPeak)) {
        message = "Surface analysis ROI produced an invalid threshold.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    SurfaceIsoEstimate result;
    result.backgroundValue = *backgroundPeak;
    result.materialValue = *materialPeak;
    result.isoValue = 0.5 * result.backgroundValue + 0.5 * result.materialValue;
    result.sampleCount = totals.valid;
    result.excludedSampleCount = totals.excluded;
    result.separationRatio = (result.materialValue - result.backgroundValue)
        / (totals.maximum - totals.minimum);
    result.histogramCounts = coarse;
    result.histogramEdges.front() = totals.minimum;
    result.histogramEdges.back() = totals.maximum;
    for (std::size_t index = 1; index < ImagePeakDetail::histogramBinCount; ++index)
        result.histogramEdges[index] = totals.minimum
            + (double(index) - 0.5) * bins.binWidth;
    result.histogramSampleSteps = { 1, 1, 1 };
    estimate = std::move(result);
    stats.peakMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - peakStarted).count();
    stats.workers = input.allowParallel ? SurfaceCpu::GetCpuSamplingPlan().threadLimit : 1;
    stats.workingBytes = GetWorkingBytes(1 + std::max(1U, stats.workers));
    return SurfaceFailureReason::None;
}

SurfaceFailureReason SurfaceHistogramEstimator::BuildRoiMeanEstimate(const SurfaceHistogramInput& input,
    const RoiReadView& backgroundRoi, const RoiReadView& materialRoi,
    const std::function<bool()>& cancelled, SurfaceIsoEstimate& estimate,
    std::string& message, SurfaceHistogramStats* statistics)
{
    message.clear();
    const auto started = std::chrono::steady_clock::now();
    SurfaceHistogramStats stats;
    stats.workingBytes = GetWorkingBytes();
    struct StatsGuard final {
        SurfaceHistogramStats& value;
        SurfaceHistogramStats* output;
        ~StatsGuard() { if (output) *output = value; }
    } statsGuard{ stats, statistics };

    if (!input.values || !input.readScalar) {
        message = "Surface sample ROI histogram input is unavailable.";
        return SurfaceFailureReason::InvalidSource;
    }
    std::size_t voxelCount = 1;
    for (const int dimension : input.dimensions) {
        if (dimension < 2
            || voxelCount > std::numeric_limits<std::size_t>::max() / std::size_t(dimension)) {
            message = "Surface sample ROI histogram geometry is invalid.";
            return SurfaceFailureReason::InvalidGeometry;
        }
        voxelCount *= static_cast<std::size_t>(dimension);
    }
    // 两个样本 ROI 必须同源且各自可映射；每个 ROI 只扫自己的 AABB，
    // 避免远距样本把并集包围盒放大成整卷扫描。
    RoiSamplingBox backgroundBox, materialBox;
    if (!GetRoiSamplingBox(input, backgroundRoi, backgroundBox)
        || !GetRoiSamplingBox(input, materialRoi, materialBox)) {
        message = "Surface sample ROI geometry could not be mapped to the source grid.";
        return SurfaceFailureReason::InvalidRoi;
    }
    if (!backgroundBox.count || !materialBox.count) {
        message = "Surface sample ROI covers no source voxels.";
        return SurfaceFailureReason::InvalidRoi;
    }
    // 区间内部观察到的取消必须显式上报，不能把部分样本当作完整均值。
    std::atomic<bool> scanCancelled{ false };
    const auto isCancelled = [&] {
        const bool value = cancelled && cancelled();
        if (value) scanCancelled.store(true, std::memory_order_relaxed);
        return value;
    };
    if (isCancelled()) {
        message = "Surface sample ROI estimation was cancelled.";
        return SurfaceFailureReason::Cancelled;
    }
    const std::array<const RoiReadView*, 2> rois{ &backgroundRoi, &materialRoi };
    const std::array<RoiSamplingBox, 2> boxes{ backgroundBox, materialBox };
    struct RoiTotals final {
        long double sum = 0.0L;
        std::uint64_t count = 0, excluded = 0;
        double minimum = std::numeric_limits<double>::max();
        double maximum = std::numeric_limits<double>::lowest();
    };
    std::array<RoiTotals, 2> totals;
    for (std::size_t slot = 0; slot < 2; ++slot) {
        std::mutex mergeMutex;
        const std::vector<const RoiReadView*> single{ rois[slot] };
        const auto box = boxes[slot];
        const auto status = RunRoiQueries(single, box, isCancelled, input.allowParallel,
            [&](const std::vector<const RoiQuery*>& queries, const std::size_t begin,
                const std::size_t end) {
                RoiTotals local;
                const auto& query = *queries.front();
                const auto width = static_cast<std::size_t>(box.maximum[0] - box.minimum[0] + 1);
                const auto height = static_cast<std::size_t>(box.maximum[1] - box.minimum[1] + 1);
                const auto plane = width * height;
                for (std::size_t linear = begin; linear < end; ++linear) {
                    if ((linear & 65535U) == 0 && isCancelled()) return;
                    const auto x = box.minimum[0] + static_cast<int>(linear % width);
                    const auto y = box.minimum[1] + static_cast<int>((linear / width) % height);
                    const auto z = box.minimum[2] + static_cast<int>(linear / plane);
                    if (!query.GetContains(GetRoiVoxelModelPoint(input, x, y, z))) continue;
                    const auto index = GetRoiTupleIndex(input, x, y, z);
                    const auto value = input.readScalar(input.values, index);
                    if ((input.validity && input.validity[index] == 0) || !std::isfinite(value)) {
                        ++local.excluded;
                        continue;
                    }
                    local.sum += static_cast<long double>(value);
                    ++local.count;
                    local.minimum = std::min(local.minimum, value);
                    local.maximum = std::max(local.maximum, value);
                }
                const std::lock_guard<std::mutex> lock(mergeMutex);
                totals[slot].sum += local.sum;
                totals[slot].count += local.count;
                totals[slot].excluded += local.excluded;
                totals[slot].minimum = std::min(totals[slot].minimum, local.minimum);
                totals[slot].maximum = std::max(totals[slot].maximum, local.maximum);
            });
        if (scanCancelled.load(std::memory_order_relaxed) || status == RoiScanStatus::Cancelled) {
            message = "Surface sample ROI estimation was cancelled.";
            return SurfaceFailureReason::Cancelled;
        }
        if (status == RoiScanStatus::QueryFailed) {
            message = "Surface sample ROI predicate is unavailable.";
            return SurfaceFailureReason::InvalidRoi;
        }
    }
    stats.rangeMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();
    if (totals[0].count == 0) {
        message = "Surface background sample ROI contains no valid voxels.";
        return SurfaceFailureReason::InvalidRoi;
    }
    if (totals[1].count == 0) {
        message = "Surface material sample ROI contains no valid voxels.";
        return SurfaceFailureReason::InvalidRoi;
    }
    const double backgroundMean = double(totals[0].sum / static_cast<long double>(totals[0].count));
    const double materialMean = double(totals[1].sum / static_cast<long double>(totals[1].count));
    if (!std::isfinite(backgroundMean) || !std::isfinite(materialMean)) {
        message = "Surface sample ROI means are not finite.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    // 样本必须真正分开背景与材料；倒置/重叠直接拒绝，绝不回退全卷估计。
    if (!(backgroundMean < materialMean)) {
        message = "Surface sample ROI means must satisfy backgroundMean < materialMean.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }
    const double minimum = std::min(totals[0].minimum, totals[1].minimum);
    const double maximum = std::max(totals[0].maximum, totals[1].maximum);
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || !(maximum > minimum)) {
        message = "Surface sample ROI has a degenerate scalar range.";
        return SurfaceFailureReason::ThresholdUnreliable;
    }

    const auto bins = GetRoiHistogramScale(minimum, maximum, fineBinCount);
    std::array<std::uint64_t, ImagePeakDetail::histogramBinCount> coarse{};
    const auto countStarted = std::chrono::steady_clock::now();
    for (std::size_t slot = 0; slot < 2; ++slot) {
        std::mutex mergeMutex;
        const std::vector<const RoiReadView*> single{ rois[slot] };
        const auto box = boxes[slot];
        const auto status = RunRoiQueries(single, box, isCancelled, input.allowParallel,
            [&](const std::vector<const RoiQuery*>& queries, const std::size_t begin,
                const std::size_t end) {
                std::array<std::uint64_t, ImagePeakDetail::histogramBinCount> localCoarse{};
                const auto& query = *queries.front();
                const auto width = static_cast<std::size_t>(box.maximum[0] - box.minimum[0] + 1);
                const auto height = static_cast<std::size_t>(box.maximum[1] - box.minimum[1] + 1);
                const auto plane = width * height;
                for (std::size_t linear = begin; linear < end; ++linear) {
                    if ((linear & 65535U) == 0 && isCancelled()) return;
                    const auto x = box.minimum[0] + static_cast<int>(linear % width);
                    const auto y = box.minimum[1] + static_cast<int>((linear / width) % height);
                    const auto z = box.minimum[2] + static_cast<int>(linear / plane);
                    if (!query.GetContains(GetRoiVoxelModelPoint(input, x, y, z))) continue;
                    const auto index = GetRoiTupleIndex(input, x, y, z);
                    const auto value = input.readScalar(input.values, index);
                    if ((input.validity && input.validity[index] == 0) || !std::isfinite(value)
                        || value < minimum || value > maximum) continue;
                    ++localCoarse[GetRoiCoarseBin(bins, value)];
                }
                const std::lock_guard<std::mutex> lock(mergeMutex);
                for (std::size_t index = 0; index < coarse.size(); ++index)
                    coarse[index] += localCoarse[index];
            });
        if (scanCancelled.load(std::memory_order_relaxed) || status == RoiScanStatus::Cancelled) {
            message = "Surface sample ROI estimation was cancelled.";
            return SurfaceFailureReason::Cancelled;
        }
        if (status == RoiScanStatus::QueryFailed) {
            message = "Surface sample ROI predicate is unavailable.";
            return SurfaceFailureReason::InvalidRoi;
        }
    }
    stats.countMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - countStarted).count();

    estimate.backgroundValue = backgroundMean;
    estimate.materialValue = materialMean;
    estimate.isoValue = 0.5 * backgroundMean + 0.5 * materialMean;
    // 样本体素按两个 ROI 的样本集合并计；几何重叠的体素各自计入对应样本。
    estimate.sampleCount = totals[0].count + totals[1].count;
    estimate.excludedSampleCount = totals[0].excluded + totals[1].excluded;
    estimate.separationRatio = (materialMean - backgroundMean) / (maximum - minimum);
    estimate.histogramCounts = coarse;
    estimate.histogramEdges.front() = minimum;
    estimate.histogramEdges.back() = maximum;
    for (std::size_t index = 1; index < ImagePeakDetail::histogramBinCount; ++index)
        estimate.histogramEdges[index] = minimum + (double(index) - 0.5) * bins.binWidth;
    estimate.histogramSampleSteps = { 1, 1, 1 };
    // 精确均值路径不细化峰位；工作集只含一个粗桶。
    stats.workers = input.allowParallel ? SurfaceCpu::GetCpuSamplingPlan().threadLimit : 1;
    stats.workingBytes = GetWorkingBytes();
    return SurfaceFailureReason::None;
}
