// 测试用途：按数据集归属宿主会话的薄管理器。
// 阶段 1 只建立“单会话经管理器创建”的等价路径，并提供所有绑定到会话的
// 状态（显示参数/相机/特性结果）以后按数据集隔离的落点；多数据集切换在
// 阶段 2 才启用。降级开关 MVVCVTK_DATASET_SESSIONS=0 时调用方走旧路径。
#pragma once

#include "Host/VtkAppHostSession.h"

#include <cstdint>
#include <memory>
#include <string>

namespace Manual {
class DatasetSessionManager final {
public:
    DatasetSessionManager();

    // 环境变量只影响“是否经管理器创建会话”，不改任何核心契约。
    static bool GetIsEnabledByEnvironment();
    bool GetIsEnabled() const noexcept { return m_isEnabled; }
    void SetEnabled(const bool isEnabled) noexcept { m_isEnabled = isEnabled; }

    // 阶段 1：同一 key 复用；不同 key 返回 nullptr（多数据集在阶段 2 接管）。
    std::shared_ptr<VtkAppHostSession> BuildOrReuse(
        HostSessionConfig config, const std::string& datasetKey);

    std::shared_ptr<VtkAppHostSession> GetSession() const noexcept
    {
        return m_session;
    }
    const std::string& GetDatasetKey() const noexcept { return m_key; }

    // 只关闭自己创建过的会话；不重复 Stop 外部已停止的对象。
    bool Stop();

    struct BuildTiming final {
        std::int64_t createUs = 0;
        std::int64_t buildUs = 0;
        std::int64_t totalUs = 0;
        bool isBuilt = false;
    };
    // 测试证据：构造与 BuildSession 各自耗时；失败也返回已测得的部分。
    static BuildTiming MeasureBuild(HostSessionConfig config);

private:
    bool m_isEnabled = true;
    std::shared_ptr<VtkAppHostSession> m_session;
    std::string m_key;
};
}
