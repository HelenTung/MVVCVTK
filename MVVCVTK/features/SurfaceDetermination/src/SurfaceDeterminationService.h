#pragma once
#include "FeatureSupport/WorkLimit.h"
#include "FeatureSupport/ReadTaskQueue.h"

#include "Host/Internal/FeatureOperationState.h"
#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceMeshPreparation.h"

#include <atomic>
#include <functional>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

struct SurfaceRequestProgress final {
    SurfaceDeterminationStage stage = SurfaceDeterminationStage::Preparing;
    double progress01 = 0.0;
};

struct SurfaceJobComplete final {
    std::uint64_t requestId = 0;
    SurfaceAlgorithmResult result;
    SurfacePreparedMeshes meshes;
};

class SurfaceDeterminationService final {
public:
    explicit SurfaceDeterminationService(std::function<void()> onWorkAvailable = {});
    ~SurfaceDeterminationService() noexcept;

    SurfaceDeterminationService(
        const SurfaceDeterminationService&) = delete;
    SurfaceDeterminationService& operator=(
        const SurfaceDeterminationService&) = delete;

    SurfaceAdmissionStatus Start(VtkImageGridSnapshot source, SurfaceDeterminationStartParams params,
                                 WorkLimit maxWorkingBytes, std::uint64_t requestId,
                                 SurfaceAlgorithmInputs inputs = {});
    bool StopRequest(std::uint64_t requestId) noexcept;
    std::optional<SurfaceJobComplete> GetComplete();
    std::optional<SurfaceRequestProgress> GetProgress(
        std::uint64_t requestId) const noexcept;
    bool GetIsBusy() const;
    std::shared_ptr<FeatureInternal::ReadTaskQueue> GetReadQueue() const noexcept {return m_reads;}
    HostInternal::FeatureOperationState GetExecutionState(std::uint64_t requestId) const;
    bool Stop(std::chrono::steady_clock::time_point deadline) noexcept;

private:
    struct Job final {
        SurfaceAlgorithmInputs inputs;
        VtkImageGridSnapshot source;
        SurfaceDeterminationStartParams params;
        WorkLimit maxWorkingBytes {};
        std::uint64_t requestId = 0;
        std::shared_ptr<std::atomic<bool>> isCancelled;
        // 作业接纳时冻结的刷盘策略；默认 Sync，未设/="0" 与旧路径一致。
        MeshStorage::FlushPolicy flushPolicy = MeshStorage::FlushPolicy::Sync;
    };

    static SurfaceJobComplete BuildCancelled(const Job& job);
    void WorkerLoop() noexcept;
    // 只消费显示读取任务；与计算 worker 共用读取队列和唤醒条件。
    void ReadWorkerLoop() noexcept;
    void SetProgress(
        std::uint64_t requestId,
        SurfaceDeterminationStage stage,
        double progress) noexcept;

    const std::function<void()> m_onWorkAvailable;
    // 显示批次解码的专用只读 worker 数。线程预算：1(计算) + 3(读取) +
    // 12(SurfaceCpu 上限) + 6(SpatialFaceOrder 分派上限) = 22 <= 24。
    static constexpr std::size_t readWorkerCount = 3;
    const std::shared_ptr<FeatureInternal::ReadTaskQueue> m_reads=std::make_shared<FeatureInternal::ReadTaskQueue>();
    std::mutex& m_mutex=m_reads->mutex;
    std::condition_variable& m_workReady=m_reads->ready;
    std::condition_variable m_workerExited;
    std::deque<Job> m_pendingJobs;
    std::string m_activeScope;
    SurfaceTaskPurpose m_activePurpose = SurfaceTaskPurpose::Determine;
    std::vector<SurfaceJobComplete> m_complete;
    std::thread m_worker;
    std::vector<std::thread> m_readWorkers;
    std::shared_ptr<std::atomic<bool>> m_activeCancel;
    std::uint64_t m_activeRequestId = 0;
    std::uint64_t m_latestRequestId = 0;
    std::atomic<std::uint64_t> m_progressRequestId{ 0 };
    std::atomic<std::uint32_t> m_progressPermille{ 0 };
    std::atomic<std::uint8_t> m_progressStage{
        static_cast<std::uint8_t>(SurfaceDeterminationStage::Preparing) };
    bool m_isStopping = false;
    bool m_hasExited = false;
    std::size_t m_readersExited = 0;
    std::uint64_t m_executionRevision = 0;
};
