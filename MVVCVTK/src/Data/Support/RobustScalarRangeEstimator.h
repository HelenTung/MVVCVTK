#pragma once

#include "Data/DataGraphTypes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// 默认体积传递函数使用的稳健值域：直接取 min/max 会被极少数离群体素拉偏——
// bottle 数据 96% 体素为 0、材料集中在值域 8%–33%，最大值只出现在 2 个体素上，
// 按 min/max 生成的默认斜坡会把整个材料映射到全透明区（3D 全黑）。
// 这里抽样估计背景峰，取其右侧第一个显著 bin 作为材料起点，按非背景样本的
// 99.5% 分位作为材料终点；扫描量固定有上限，不随体数据规模线性增长。
// 另外在平滑直方图上找背景峰右侧首个显著谷：当 (材料起点, 谷) 这条低值带
// 的人口达到背景人口的显著比例时，说明它是填充整个体数据的弥散噪声而非
// 薄壁材料，交给默认传递函数把该带完全透明（见 GetDefaultVolumeTransfer）。
struct RobustScalarRange final {
    double lower = 0.0;
    double upper = 0.0;
    // 背景峰右侧首个显著谷：低于它的体素按“背景噪声带”处理（默认传递函数里
    // 完全不透明）。没有可分辨噪声带时 hasNoiseBand=false，lower 即为材料起点。
    double noiseUpper = 0.0;
    bool hasNoiseBand = false;
};

// 后天估计状态：worker 只写结果，owner 只在完整更新 tick 读取。
struct RobustScalarRangeState final {
    std::atomic<bool> isCancelled{false};
    mutable std::mutex mutex;
    std::optional<RobustScalarRange> result;
    bool isFinished = false;
    std::string message;
};

// 与 vtkDataArray::GetComponent(index, 0) 相同的数值读取：冻结载荷按源类型
// 逐元素转换为 double，整数类型不经过浮点中转。
inline double ReadRobustScalarRangeValue(
    const ImageValueType type,
    const void* values,
    const std::size_t index) noexcept
{
    const auto* bytes = static_cast<const std::uint8_t*>(values);
    switch (type) {
    case ImageValueType::Int8: {
        std::int8_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    case ImageValueType::UInt8: {
        std::uint8_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    case ImageValueType::Int16: {
        std::int16_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    case ImageValueType::UInt16: {
        std::uint16_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    case ImageValueType::Int32: {
        std::int32_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    case ImageValueType::UInt32: {
        std::uint32_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    case ImageValueType::Int64: {
        std::int64_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value));
        return static_cast<double>(value);
    }
    case ImageValueType::UInt64: {
        std::uint64_t value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value));
        return static_cast<double>(value);
    }
    case ImageValueType::Float32: {
        float value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value));
        return static_cast<double>(value);
    }
    case ImageValueType::Float64: {
        double value; std::memcpy(&value, bytes + index * sizeof(value), sizeof(value)); return value;
    }
    default:
        return std::numeric_limits<double>::quiet_NaN();
    }
}

// readValue(index) 返回第 index 个 tuple 的首分量，与 vtkDataArray::GetComponent(index, 0)
// 逐一相同；同一实现同时供后续版本的后台任务与诊断复用，避免两套抽样逻辑漂移。
// 取消检查按固定间隔进行，不改变抽样集合与统计结果。
template <class ReadValue>
std::optional<RobustScalarRange> EstimateRobustScalarRange(
    const std::size_t count,
    ReadValue&& readValue,
    const std::function<bool()>& isCancelled = {},
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::time_point::max())
{
    if (count == 0) return std::nullopt;
    const auto hasDeadline =
        deadline != std::chrono::steady_clock::time_point::max();
    const auto stopped = [&isCancelled, hasDeadline, deadline] {
        if (isCancelled && isCancelled()) return true;
        return hasDeadline
            && std::chrono::steady_clock::now() >= deadline;
    };
    constexpr std::size_t cancelCheckInterval = 65536;
    const std::size_t stride = std::max<std::size_t>(1, count / 2000000);
    std::vector<double> sample;
    sample.reserve(static_cast<std::size_t>(count / stride) + 1);
    std::size_t sampled = 0;
    for (std::size_t index = 0; index < count; index += stride) {
        if (sampled % cancelCheckInterval == 0 && stopped()) return std::nullopt;
        ++sampled;
        const double value = readValue(index);
        if (std::isfinite(value)) sample.push_back(value);
    }
    if (stopped() || sample.size() < 16) return std::nullopt;
    const auto [minIt, maxIt] = std::minmax_element(sample.begin(), sample.end());
    const double minimum = *minIt;
    const double maximum = *maxIt;
    const double width = maximum - minimum;
    if (!std::isfinite(width) || width <= 0.0) return std::nullopt;
    constexpr int binCount = 256;
    std::vector<std::uint64_t> histogram(binCount, 0);
    for (const double value : sample) {
        const int bin = std::clamp(
            static_cast<int>((value - minimum) / width * binCount), 0, binCount - 1);
        ++histogram[bin];
    }
    const int backgroundBin = static_cast<int>(
        std::max_element(histogram.begin(), histogram.end()) - histogram.begin());
    double materialStart = minimum + width * backgroundBin / binCount;
    for (int bin = backgroundBin + 1; bin < binCount; ++bin) {
        if (histogram[bin] >= histogram[backgroundBin] / 100) {
            materialStart = minimum + width * bin / binCount;
            break;
        }
    }
    std::uint64_t materialCount = 0;
    for (int bin = 0; bin < binCount; ++bin) {
        if (bin != backgroundBin) materialCount += histogram[bin];
    }
    double materialEnd = maximum;
    std::uint64_t accumulated = 0;
    for (int bin = 0; bin < binCount; ++bin) {
        if (bin == backgroundBin) continue;
        accumulated += histogram[bin];
        if (static_cast<long double>(accumulated)
            >= static_cast<long double>(materialCount) * 0.995L) {
            materialEnd = minimum + width * (bin + 1) / binCount;
            break;
        }
    }
    if (!(materialEnd > materialStart)) return std::nullopt;

    RobustScalarRange range;
    range.lower = materialStart;
    range.upper = materialEnd;
    // 背景噪声带：3 bin 平滑后背景峰右侧的第一个局部极小；谷相对背景峰要
    // 足够深，且 (材料起点, 谷) 的低值带人口相对背景人口要足够大，避免把
    // 薄壁材料的肩部当成噪声切掉。这些比例都是相对统计量，随数据变化。
    constexpr double valleyDepthRatio = 0.05;
    constexpr double bandPopulationRatio = 0.25;
    // 谷之后必须出现明显抬升，才算“背景峰/材料峰”之间的分离；否则只是材料
    // 分布内部的浅坑（bottle 的薄壁肩部），不能把谷以下当成噪声切掉。
    constexpr double materialRiseRatio = 3.0;
    std::vector<double> smoothed(binCount, 0.0);
    for (int bin = 0; bin < binCount; ++bin) {
        double sum = static_cast<double>(histogram[bin]);
        int weight = 1;
        if (bin > 0) { sum += static_cast<double>(histogram[bin - 1]); ++weight; }
        if (bin + 1 < binCount) { sum += static_cast<double>(histogram[bin + 1]); ++weight; }
        smoothed[bin] = sum / weight;
    }
    int valleyBin = -1;
    for (int bin = backgroundBin + 1; bin + 1 < binCount; ++bin) {
        if (smoothed[bin] <= smoothed[bin - 1]
            && smoothed[bin] <= smoothed[bin + 1]) {
            valleyBin = bin;
            break;
        }
    }
    if (valleyBin > backgroundBin
        && static_cast<double>(histogram[valleyBin])
            <= static_cast<double>(histogram[backgroundBin]) * valleyDepthRatio) {
        const auto peakIt = std::max_element(
            histogram.begin() + valleyBin + 1, histogram.end());
        const std::uint64_t materialPeak =
            peakIt != histogram.end() ? *peakIt : 0;
        if (static_cast<double>(materialPeak)
            < static_cast<double>(histogram[valleyBin]) * materialRiseRatio) {
            return range;
        }
        const double valleyScalar = minimum + width * valleyBin / binCount;
        std::uint64_t bandCount = 0;
        std::uint64_t backgroundCount = 0;
        for (const double value : sample) {
            if (value < materialStart) ++backgroundCount;
            else if (value < valleyScalar) ++bandCount;
        }
        if (backgroundCount > 0
            && static_cast<long double>(bandCount)
                >= static_cast<long double>(backgroundCount)
                    * bandPopulationRatio) {
            range.noiseUpper = valleyScalar;
            range.hasNoiseBand = true;
        }
    }
    // 最终写入结果前再核对墙钟期限：超时不得把结果当作成功统计返回。
    if (hasDeadline && std::chrono::steady_clock::now() >= deadline)
        return std::nullopt;
    return range;
}
