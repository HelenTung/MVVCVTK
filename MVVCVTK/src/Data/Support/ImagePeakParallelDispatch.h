#pragma once
#include "ImagePeakEstimator.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <thread>
#include <vector>

// 显示路径全卷估计的并行分派（HistogramConverter::StartAutoIso 专用）。
// 与 SurfaceDetermination 的 SurfaceCpu 独立：Data 层不依赖功能库，也不共享其配额。
// 上限固定为 min(6, 逻辑线程/4)，避免与表面测定的 12 线程叠加吃满机器；
// 任务仍在 exportLane worker 上执行，不进入界面线程。
inline unsigned GetImagePeakThreadLimit()
{
    const unsigned logical = std::max(1U, std::thread::hardware_concurrency());
    return std::max(1U, std::min(6U, logical / 4));
}

inline ImagePeakDispatch GetImagePeakDispatch()
{
    return [](const std::size_t pointCount, const unsigned limit,
              const std::function<bool()>& cancelled,
              const std::function<void(std::size_t, std::size_t)>& sample) -> unsigned {
        // 每线程至少 8192 个点，与 SurfaceCpu::RunPointSampling 同粒度。
        constexpr std::size_t minimumPointsPerThread = 8192;
        const auto requested = static_cast<unsigned>(std::min<std::size_t>(
            limit, std::max<std::size_t>(1, pointCount / minimumPointsPerThread)));
        if (requested <= 1) {
            sample(0, pointCount);
            return 1;
        }
        if (cancelled && cancelled()) return 0;
        std::vector<std::thread> workers;
        workers.reserve(requested - 1);
        std::vector<std::exception_ptr> failures(requested);
        unsigned started = 1;
        const auto run = [&](const unsigned worker) noexcept {
            try {
                const auto width = pointCount / requested;
                const auto extra = pointCount % requested;
                const auto begin = worker * width + std::min<std::size_t>(worker, extra);
                sample(begin, begin + width + (worker < extra ? 1 : 0));
            } catch (...) {
                failures[worker] = std::current_exception();
            }
        };
        for (; started < requested; ++started) {
            try {
                workers.emplace_back(run, started);
            } catch (...) {
                break;
            }
        }
        run(0);
        for (unsigned worker = started; worker < requested; ++worker) run(worker);
        for (auto& worker : workers)
            if (worker.joinable()) worker.join();
        for (const auto& failure : failures)
            if (failure) std::rethrow_exception(failure);
        return started;
    };
}
