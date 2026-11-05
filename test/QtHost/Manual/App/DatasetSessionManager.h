// 测试用途：按数据集归属宿主会话的薄管理器。
// 阶段 2：按 key 持有多个 SessionRuntime（默认上限 2），活动 key 由调用方切换；
// 本类只做归属、上限与停止，不触碰 UI。降级开关 MVVCVTK_DATASET_SESSIONS=0
// 时调用方保持单运行时直连路径。
#pragma once

#include "SessionRuntime.h"

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Manual {
class DatasetSessionManager final {
public:
    DatasetSessionManager();

    // 环境变量只影响调用方是否经管理器持有运行时，不改任何核心契约。
    static bool GetIsEnabledByEnvironment();
    bool GetIsEnabled() const noexcept { return m_isEnabled; }
    void SetEnabled(const bool isEnabled) noexcept { m_isEnabled = isEnabled; }

    // 接管一个已创建好的运行时。成功时 runtime 被移入管理器并返回裸指针；
    // 失败（key 重复、上限已满、未启用）时保持调用方所有权，不做静默销毁。
    SessionRuntime* AdoptRuntime(
        const std::string& datasetKey, std::unique_ptr<SessionRuntime>& runtime);

    SessionRuntime* Find(const std::string& datasetKey) const;
    SessionRuntime* GetActive() const;
    // 按 key 字典序返回全部运行时，供后台 pump 与测试钩子遍历。
    std::vector<SessionRuntime*> GetRuntimes() const;
    // 测试侧源身份：同一数据文件可被两个 runtime 分别加载，datasetId 会重复；
    // runtime key 在会话内唯一，供多源树的 sourceDatasetId 组合出无碰撞身份。
    QString GetRuntimeKey(const SessionRuntime* runtime) const;
    const std::string& GetActiveKey() const noexcept { return m_activeKey; }
    bool SetActive(const std::string& datasetKey);

    std::size_t GetCount() const noexcept { return m_runtimes.size(); }
    std::size_t GetMaxSessions() const noexcept { return m_maxSessions; }
    void SetMaxSessions(const std::size_t maxSessions) noexcept
    {
        m_maxSessions = maxSessions == 0 ? 1 : maxSessions;
    }

    // 停止并移除一个运行时；若移除的是活动项，活动 key 清空。
    bool Remove(const std::string& datasetKey);
    // 停止所有运行时的泵与宿主会话，保留对象本身以便窗口收尾。
    void StopAll();

private:
    bool m_isEnabled = true;
    std::size_t m_maxSessions = 2;
    std::map<std::string, std::unique_ptr<SessionRuntime>> m_runtimes;
    std::string m_activeKey;
};
}
