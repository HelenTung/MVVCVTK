#include "ThicknessCpuPath.h"
#include "ThicknessRayMath.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace ThicknessCpuPath
{
namespace
{
class Implementation final : public ThicknessCudaPath::Client
{
    using Field = ThicknessFieldView::Field;
    Field m_field;
    const std::size_t m_workerCount;
    static constexpr std::size_t MeasurementBatch = 4096 * 9;
    // Dynamic chunks keep per-request order local while amortising scheduling.
    static constexpr std::size_t ChunkSize = 64;
    static constexpr std::size_t ParallelThreshold = 2 * ChunkSize;

    struct Job final
    {
        const Field *field = nullptr;
        const std::vector<ThicknessCudaPath::Measurement> *requests = nullptr;
        const ThicknessCudaPath::Params *params = nullptr;
        std::vector<ThicknessCudaPath::Value> *results = nullptr;
        const std::function<void()> *check = nullptr;
        std::atomic<std::size_t> next{0};
        std::atomic<bool> failed{false};
        std::mutex errorMutex;
        std::exception_ptr error;
    };

    std::mutex m_jobMutex;
    std::condition_variable m_jobReady;
    std::condition_variable m_jobDone;
    std::vector<std::thread> m_workers;
    std::size_t m_epoch = 0;
    std::size_t m_pendingWorkers = 0;
    bool m_stopping = false;
    bool m_isPoolStarted = false;
    Job *m_activeJob = nullptr;

    static void Fail(Job &job, std::exception_ptr error)
    {
        {
            std::lock_guard<std::mutex> lock(job.errorMutex);
            if (!job.error) job.error = std::move(error);
        }
        job.failed.store(true, std::memory_order_relaxed);
    }

    // 单个请求内部保持原 Prepare / 逐方向 MeasureRay / FinishValue 顺序，
    // 结果只写各自下标，因此任意工作线程数都与原串行路径逐位一致。
    static void MeasureRange(const Job &job, std::size_t begin, std::size_t end,
                             std::vector<ThicknessRayMath::RayValue> &rays)
    {
        const auto &params = *job.params;
        const auto &requests = *job.requests;
        auto &results = *job.results;
        for (std::size_t index = begin; index < end; ++index)
        {
            (*job.check)();
            const auto prepared =
                ThicknessRayMath::Prepare(*job.field, requests[index].source, params);
            if (!prepared.valid)
                continue;
            for (unsigned di = 0; di < params.directionCount; ++di)
            {
                (*job.check)();
                rays[di] = ThicknessRayMath::MeasureRay(*job.field, requests[index].source,
                                                        prepared, di, params);
            }
            results[index] = ThicknessRayMath::FinishValue(prepared, rays.data(), 1, params);
        }
    }

    static void RunJob(Job &job) noexcept
    {
        try
        {
            std::vector<ThicknessRayMath::RayValue> rays((*job.params).directionCount);
            while (!job.failed.load(std::memory_order_relaxed))
            {
                const auto begin = job.next.fetch_add(ChunkSize, std::memory_order_relaxed);
                const auto size = job.requests->size();
                if (begin >= size)
                    break;
                const auto end = std::min(size, begin + ChunkSize);
                MeasureRange(job, begin, end, rays);
            }
        }
        catch (...)
        {
            try
            {
                Fail(job, std::current_exception());
            }
            catch (...)
            {
                // 错误通道自身无法记录时仍标记失败，等待的主线程不会悬挂。
                job.failed.store(true, std::memory_order_relaxed);
            }
        }
    }

    void WorkerMain() noexcept
    {
        std::size_t seen = 0;
        for (;;)
        {
            Job *job = nullptr;
            {
                std::unique_lock<std::mutex> lock(m_jobMutex);
                m_jobReady.wait(lock, [&] { return m_stopping || m_epoch != seen; });
                if (m_stopping)
                    return;
                seen = m_epoch;
                job = m_activeJob;
            }
            if (job)
                RunJob(*job);
            {
                std::lock_guard<std::mutex> lock(m_jobMutex);
                if (m_pendingWorkers)
                    --m_pendingWorkers;
            }
            m_jobDone.notify_all();
        }
    }

    void StartWorkers()
    {
        if (m_isPoolStarted)
            return;
        const auto helperCount = m_workerCount > 1 ? m_workerCount - 1 : 0;
        if (!helperCount)
        {
            m_isPoolStarted = true;
            return;
        }
        try
        {
            m_workers.reserve(helperCount);
            for (std::size_t index = 0; index < helperCount; ++index)
                m_workers.emplace_back([this] { WorkerMain(); });
            m_isPoolStarted = true;
        }
        catch (...)
        {
            {
                std::lock_guard<std::mutex> lock(m_jobMutex);
                m_stopping = true;
            }
            m_jobReady.notify_all();
            for (auto &worker : m_workers)
                if (worker.joinable())
                    worker.join();
            m_workers.clear();
            {
                std::lock_guard<std::mutex> lock(m_jobMutex);
                m_stopping = false;
            }
            throw;
        }
    }

  public:
    explicit Implementation(const ThicknessCudaPath::Input &input, std::size_t workerCount)
        : m_field(Field::FromInput(input)),
          m_workerCount(workerCount
                            ? std::min<std::size_t>(32, workerCount)
                            : std::min<std::size_t>(
                                  32, std::max<unsigned>(1U, std::thread::hardware_concurrency())))
    {
        if (m_field.scalarType == ThicknessFieldView::ScalarType::Unknown)
            throw std::invalid_argument("Invalid CPU wall scalar type.");
    }

    ~Implementation() override
    {
        {
            std::lock_guard<std::mutex> lock(m_jobMutex);
            m_stopping = true;
        }
        m_jobReady.notify_all();
        for (auto &worker : m_workers)
            if (worker.joinable())
                worker.join();
    }

    std::vector<ThicknessCudaPath::Value> Measure(
        const std::vector<ThicknessCudaPath::Measurement> &requests,
        const ThicknessCudaPath::Params &params,
        const std::function<void()> &check) override
    {
        if (!params.directionCount || params.directionCount > 17)
            throw std::runtime_error("Invalid CPU wall direction count.");
        std::vector<ThicknessCudaPath::Value> results(requests.size());
        Job job;
        job.field = &m_field;
        job.requests = &requests;
        job.params = &params;
        job.results = &results;
        job.check = &check;
        // 单线程或极小请求保持零线程开销的直通路径（原批界限仅用于取消检查粒度）。
        if (m_workerCount <= 1 || requests.size() < ParallelThreshold)
        {
            std::vector<ThicknessRayMath::RayValue> rays(params.directionCount);
            for (std::size_t begin = 0; begin < requests.size(); begin += MeasurementBatch)
            {
                const auto end = std::min(requests.size(), begin + MeasurementBatch);
                MeasureRange(job, begin, end, rays);
            }
            return results;
        }
        StartWorkers();
        {
            std::lock_guard<std::mutex> lock(m_jobMutex);
            m_activeJob = &job;
            ++m_epoch;
            m_pendingWorkers = m_workers.size();
        }
        m_jobReady.notify_all();
        RunJob(job);
        {
            // 本批所有工作线程同步结束后才重抛或返回，下一次 Measure 看到洁净状态。
            std::unique_lock<std::mutex> lock(m_jobMutex);
            m_jobDone.wait(lock, [&] { return m_pendingWorkers == 0; });
            m_activeJob = nullptr;
        }
        if (job.error)
            std::rethrow_exception(job.error);
        return results;
    }
};
} // namespace

std::unique_ptr<ThicknessCudaPath::Client> Create(const ThicknessCudaPath::Input &input,
                                                  std::size_t workerCount)
{
    return std::make_unique<Implementation>(input, workerCount);
}
} // namespace ThicknessCpuPath
