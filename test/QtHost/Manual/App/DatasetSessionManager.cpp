// 测试用途：按数据集归属宿主会话的薄管理器；阶段 1 仅单会话等价路径。
#include "DatasetSessionManager.h"

#include <chrono>
#include <cstdlib>
#include <iostream>

namespace Manual {
namespace {
std::int64_t NowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}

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

std::shared_ptr<VtkAppHostSession> DatasetSessionManager::BuildOrReuse(
    HostSessionConfig config, const std::string& datasetKey)
{
    if (!m_isEnabled) return nullptr;
    if (m_session) {
        // 阶段 1 只有一个数据集；不同 key 由阶段 2 的切换逻辑接管。
        return datasetKey == m_key ? m_session : nullptr;
    }
    const auto createStart = NowUs();
    auto session = std::make_shared<VtkAppHostSession>(std::move(config));
    const auto buildStart = NowUs();
    const bool isBuilt = session->BuildSession();
    const auto end = NowUs();
    std::cerr << "DATASET_SESSIONS enabled=1 key=" << datasetKey
        << " createUs=" << (buildStart - createStart)
        << " buildUs=" << (end - buildStart)
        << " totalUs=" << (end - createStart)
        << " built=" << (isBuilt ? 1 : 0) << '\n';
    if (!isBuilt) return nullptr;
    m_session = std::move(session);
    m_key = datasetKey;
    return m_session;
}

bool DatasetSessionManager::Stop()
{
    if (!m_session) return true;
    const bool isStopped = m_session->Stop();
    if (isStopped) {
        m_session.reset();
        m_key.clear();
    }
    return isStopped;
}

DatasetSessionManager::BuildTiming DatasetSessionManager::MeasureBuild(
    HostSessionConfig config)
{
    BuildTiming timing;
    const auto createStart = NowUs();
    auto session = std::make_shared<VtkAppHostSession>(std::move(config));
    const auto buildStart = NowUs();
    timing.isBuilt = session && session->BuildSession();
    const auto end = NowUs();
    timing.createUs = buildStart - createStart;
    timing.buildUs = end - buildStart;
    timing.totalUs = end - createStart;
    if (session) (void)session->Stop();
    return timing;
}
}
