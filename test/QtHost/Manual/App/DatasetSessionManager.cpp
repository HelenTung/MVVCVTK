// 测试用途：按数据集归属宿主会话的薄管理器；阶段 2 支持多 key 运行时。
#include "DatasetSessionManager.h"

#include <cstdlib>
#include <iostream>

namespace Manual {
DatasetSessionManager::DatasetSessionManager()
    : m_isEnabled(GetIsEnabledByEnvironment())
{
}

bool DatasetSessionManager::GetIsEnabledByEnvironment()
{
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
    const char* setting = std::getenv("MVVCVTK_DATASET_SESSIONS");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    // 未设置时启用；显式 "0" 走 A 之前的单会话旧路径（降级开关）。
    return !setting || std::string(setting) != "0";
}

SessionRuntime* DatasetSessionManager::AdoptRuntime(
    const std::string& datasetKey, std::unique_ptr<SessionRuntime>& runtime)
{
    if (!m_isEnabled || datasetKey.empty() || !runtime) return nullptr;
    if (m_runtimes.count(datasetKey) != 0 || m_runtimes.size() >= m_maxSessions) return nullptr;
    auto* raw = runtime.get();
    m_runtimes.emplace(datasetKey, std::move(runtime));
    if (m_activeKey.empty()) m_activeKey = datasetKey;
    std::cerr << "DATASET_SESSIONS adopt key=" << datasetKey
              << " count=" << m_runtimes.size()
              << " max=" << m_maxSessions
              << " active=" << m_activeKey << '\n';
    return raw;
}

SessionRuntime* DatasetSessionManager::Find(const std::string& datasetKey) const
{
    const auto found = m_runtimes.find(datasetKey);
    return found == m_runtimes.end() ? nullptr : found->second.get();
}

SessionRuntime* DatasetSessionManager::GetActive() const
{
    return Find(m_activeKey);
}

std::vector<SessionRuntime*> DatasetSessionManager::GetRuntimes() const
{
    std::vector<SessionRuntime*> runtimes;
    runtimes.reserve(m_runtimes.size());
    for (const auto& entry : m_runtimes)
        if (entry.second) runtimes.push_back(entry.second.get());
    return runtimes;
}
QString DatasetSessionManager::GetRuntimeKey(const SessionRuntime* runtime) const
{
    if (!runtime) return {};
    for (const auto& entry : m_runtimes)
        if (entry.second.get() == runtime) return QString::fromStdString(entry.first);
    return {};
}

bool DatasetSessionManager::SetActive(const std::string& datasetKey)
{
    if (Find(datasetKey) == nullptr) return false;
    m_activeKey = datasetKey;
    return true;
}

bool DatasetSessionManager::Remove(const std::string& datasetKey)
{
    const auto found = m_runtimes.find(datasetKey);
    if (found == m_runtimes.end()) return false;
    if (auto* runtime = found->second.get()) {
        runtime->pump.Stop();
        (void)runtime->runtime.Stop();
    }
    const bool wasActive = m_activeKey == datasetKey;
    m_runtimes.erase(found);
    if (wasActive) {
        m_activeKey.clear();
        if (!m_runtimes.empty()) m_activeKey = m_runtimes.begin()->first;
    }
    return true;
}

void DatasetSessionManager::StopAll()
{
    for (auto& entry : m_runtimes) {
        if (!entry.second) continue;
        entry.second->pump.Stop();
        (void)entry.second->runtime.Stop();
    }
}
}
