#pragma once

#include "SurfaceRecipe.h"
#include "Host/RoiReadTypes.h"

#include <array>
#include <functional>

enum class SurfaceFailureReason : std::uint8_t;

// 借用一次同步计算内不变的原始标量与可选有效域；不持有 Host/VTK identity。
struct SurfaceHistogramInput final
{
    std::array<int, 3> dimensions{};
    const void* values = nullptr;
    double (*readScalar)(const void*, std::size_t) = nullptr;
    const unsigned char* validity = nullptr;
    // 仅当读取函数及取消检查可并发调用时启用；自定义有状态读取默认串行。
    bool allowParallel = false;
    // 可选局部 ROI 采样：仅当 roi 非空时启用。体素元组按 dimensions 零基
    // 索引，extentMinimum 给出对应源索引原点，索引变换用于把体素中心映射
    // 回源坐标系并调用 ROI 谓词。空 roi 保持原全卷估计路径逐位不变。
    const RoiReadView* roi = nullptr;
    std::array<int, 3> extentMinimum{};
    std::array<double, 3> origin{};
    std::array<double, 9> indexToModel{};
    std::array<double, 9> modelToIndex{};
};

struct SurfaceHistogramStats final
{
    double rangeMs = 0, countMs = 0, peakMs = 0;
    unsigned workers = 1;
    std::size_t workingBytes = 0;
};

class SurfaceHistogramEstimator final
{
public:
    // 一个归并输出，加上并行时每个区间的私有桶；不包含输入映射和线程栈。
    static constexpr std::size_t GetWorkingBytes(unsigned histogramCount = 1) noexcept { return 64U * 1024U + fineBinCount*sizeof(std::uint64_t)
        + (histogramCount-1)*(fineBinCount+512)*sizeof(std::uint64_t); }
    static SurfaceFailureReason BuildEstimate(const SurfaceHistogramInput& input,
        const std::function<bool()>& cancelled, std::optional<SurfaceIsoEstimate>& estimate,
        std::string& message, SurfaceHistogramStats* statistics = nullptr);
    // 局部起轮廓：只在 ROI 包围盒内按源坐标谓词采样，仅统计 ROI 内有效体素；
    // 直方图与峰对选择口径与全卷估计一致。
    static SurfaceFailureReason BuildRoiEstimate(const SurfaceHistogramInput& input,
        const std::function<bool()>& cancelled, std::optional<SurfaceIsoEstimate>& estimate,
        std::string& message, SurfaceHistogramStats* statistics = nullptr);
    // RoiMeanIso50：精确统计两个样本 ROI 的体素均值；直方图覆盖二者并集。
    // 失败时显式返回 InvalidRoi/ThresholdUnreliable，不回退全卷估计。
    static SurfaceFailureReason BuildRoiMeanEstimate(const SurfaceHistogramInput& input,
        const RoiReadView& backgroundRoi, const RoiReadView& materialRoi,
        const std::function<bool()>& cancelled, SurfaceIsoEstimate& estimate,
        std::string& message, SurfaceHistogramStats* statistics = nullptr);
private:
    static constexpr std::size_t fineBinCount = 65536;
};
