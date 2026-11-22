#pragma once

#include <cstdint>
#include <memory>

class GapHostFeature;
class FeatureHostControl;
namespace FeatureInternal { class ReadTaskQueue; }

namespace GapInternal {
enum class WorkerExitArmFailure { CreateWork, DuplicateHandle, CreateWait };

// Owner-thread test hook. Arm consumes the pointer once when set.
inline thread_local const WorkerExitArmFailure* workerExitArmFailureForTest = nullptr;

struct HostDiagnostics final {
    bool isExitPending = false;
    std::uint64_t displayRequestedBatches = 0;
    std::uint64_t displayLoadedBatches = 0;
    std::weak_ptr<FeatureInternal::ReadTaskQueue> readQueue;
    bool isClosing = false;
    std::weak_ptr<FeatureHostControl> host;
    // 取消终态：操作状态已被取消且没有正常结果发布；只用于记录/诊断映射，不改公开结果枚举。
    bool isCancelledTerminal = false;
};

HostDiagnostics GetHostDiagnostics(const GapHostFeature& feature);
}
