// 测试用途：为手动和自动化测试持有单个宿主会话及功能对象，验证统一停止和资源释放。
#pragma once
#include "Host/VtkAppHostSession.h"
#include "Host/HostFeature.h"
#include <memory>
#include <vector>
namespace Manual {
class TestSession final {
public:
    bool BuildSession(HostSessionConfig config);
    // 阶段 1：会话由 DatasetSessionManager 构建后交给既有调用方继续使用。
    bool AdoptSession(std::shared_ptr<VtkAppHostSession> session);
    bool AttachFeature(const std::shared_ptr<HostFeature>& feature);
    bool Stop();
    // Owner-thread automation only: borrow the already attached test feature.
    std::shared_ptr<HostFeature> GetTestFeature(std::string_view id) const {
        for(const auto& feature:m_features)if(feature->GetFeatureId()==id)return feature;
        return {};
    }
    std::shared_ptr<VtkAppHostSession> GetSession() const { return m_session; }
private:
    std::shared_ptr<VtkAppHostSession> m_session;
    std::vector<std::shared_ptr<HostFeature>> m_features;
};
}
