#pragma once
#include "FeatureSupport/WorkLimit.h"

#include "Algorithms/ClassicalPartSegmenter.h"
#include "Algorithms/PartLabelEditor.h"
#include "Host/TrustedDataPort.h"
#include "Data/DataPayloads.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/PartSegmentationHostTypes.h"
#include "Model/PartLineageMatcher.h"
#include "Render/Internal/PartSurfaceProductBuilder.h"

#include <array>
#include <atomic>
#include <functional>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct PartLabelCandidate final {
    std::uint64_t requestId = 0;
    DataRevisionRef sourceRevision;
    DataBindingRevision sourceBindingRevision = 0;
    PartResultStatus status = PartResultStatus::Failed;
    PartFailureReason failureReason = PartFailureReason::InternalError;
    std::string message;
    std::array<int, 6> extent{};
    std::array<int, 3> dimensions{};
    std::array<double, 3> spacing{ 1.0, 1.0, 1.0 };
    std::array<double, 3> origin{};
    std::array<double, 9> direction{
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0
    };
    std::shared_ptr<const std::vector<PartLabelId>> labels;
    // worker 已完成目录校验与标签冻结；owner 只做版本 CAS 和轻量显示挂载。
    std::shared_ptr<const LabelMap3DPayload> labelPayload;
    vtkSmartPointer<vtkImageData> labelImage;
    std::shared_ptr<const PartCatalog> catalog;
    std::uint64_t expectedResultRevision = 0;
    std::uint64_t expectedCatalogRevision = 0;
    // 独立 Start（无 previous）允许在已有 catalog 上发布新 PartSet；
    // 编辑/撤销仍走 expected 版本校验。
    bool isIndependentStart = false;
    std::shared_ptr<const PartSurfaceProduct> surface;
    std::size_t surfaceBytes = 0;
    std::size_t requiredBytes = 0;
    PartAlgorithmMetrics metrics;
};

struct PartEditJob final {
    VtkImageGridSnapshot source;
    PartHistorySnapshot previous;
    PartEditRequest request;
    RoiReadSnapshot editRoi;
    RoiReadSnapshot protectionRoi;
    PartHistorySnapshot restored;
    std::shared_ptr<const LabelMap3DPayload> restoredPayload;
    WorkLimit maxWorkingBytes {};
    std::size_t retainedBytes = 0;
    std::uint64_t requestId = 0;
    WorkLimit timeoutMs{};
};

struct PartSurfaceCompletion final {
    DataRevisionRef labels;
    std::uint64_t requestId = 0;
    PartSurfaceBuildResult result;
};

class PartSegmentationService final {
public:
    explicit PartSegmentationService(std::function<void()> onWorkAvailable = {});
    ~PartSegmentationService() noexcept;

    PartSegmentationService(const PartSegmentationService&) = delete;
    PartSegmentationService& operator=(
        const PartSegmentationService&) = delete;

    PartAdmissionStatus Start(
        VtkImageGridSnapshot source,
        PartSegmentationStartParams params,
        WorkLimit maxWorkingBytes,
        std::uint64_t requestId,
        PartHistorySnapshot previous = {},
        std::uint64_t expectedResultRevision = 0,
        std::uint64_t expectedCatalogRevision = 0,
        std::size_t retainedSurfaceBytes = 0);
    PartAdmissionStatus StartEdit(PartEditJob edit);
    bool StartSurface(PartSurfaceBuildRequest request, DataRevisionRef labels, std::uint64_t requestId);
    std::optional<PartSurfaceCompletion> RemoveSurfaceComplete();
    void StopSurface() noexcept;
    void StopRequest() noexcept;
    std::optional<PartLabelCandidate> GetComplete();
    std::optional<double> GetProgress(
        std::uint64_t requestId) const noexcept;
    bool GetIsBusy() const; // 业务准入；可选显示工作可被后续业务替换。
    bool GetIsSurfaceBusy() const;
    std::optional<HostInternal::FeatureOperationState> GetExecutionState(std::uint64_t requestId) const;
    bool Stop(std::chrono::steady_clock::time_point deadline) noexcept;

private:
    struct Job final {
        VtkImageGridSnapshot source;
        PartSegmentationStartParams params;
        WorkLimit maxWorkingBytes {};
        std::uint64_t requestId = 0;
        PartHistorySnapshot previous;
        std::uint64_t expectedResultRevision = 0;
        std::uint64_t expectedCatalogRevision = 0;
        bool isIndependentStart = false;
        std::size_t retainedSurfaceBytes = 0;
        std::optional<PartEditJob> edit;
    };

    struct SurfaceJob final {
        PartSurfaceBuildRequest request;
        DataRevisionRef labels;
        std::uint64_t requestId = 0;
        std::shared_ptr<std::atomic<bool>> cancelled;
    };
    std::optional<SurfaceJob> m_surfaceJob;
    std::optional<PartSurfaceCompletion> m_surfaceComplete;
    std::shared_ptr<std::atomic<bool>> m_surfaceCancel;
    bool m_isSurfaceBusy = false;
    void WorkerLoop() noexcept;
    PartLabelCandidate BuildCandidate(const Job& job) noexcept;
    void SetProgress(
        std::uint64_t requestId,
        double progress) noexcept;

    const std::function<void()> m_onWorkAvailable;
    mutable std::mutex m_mutex;
    std::condition_variable m_workReady;
    std::condition_variable m_workerExited;
    std::optional<Job> m_job;
    std::optional<PartLabelCandidate> m_complete;
    std::thread m_worker;
    std::atomic<bool> m_cancelRequested{ false };
    std::atomic<std::uint64_t> m_progressRequestId{ 0 };
    std::atomic<std::uint32_t> m_progressPermille{ 0 };
    PartIdentityFactory m_identities;
    bool m_isBusy = false;
    bool m_isStopping = false;
    bool m_hasExited = false;
    std::uint64_t m_executionRevision = 0;
};
