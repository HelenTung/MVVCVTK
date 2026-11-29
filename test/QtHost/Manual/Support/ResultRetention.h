// 测试宿主通过现有可信数据口提供结果保留/卸载，不扩展 SDK 契约。
#pragma once
#include "Host/HostFeature.h"
#include <QJsonObject>
#include <QString>
#include <mutex>
#include <string>
#include <vector>
namespace Manual {
class ResultRetention final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override { return "manual.result-retention"; }
    bool AttachHost(const HostFeatureContext& context) override;
    bool DetachHost() override;
    bool OnHostTick() override;
    bool GetRetained(DataRevisionRef ref) const;
    DataCommitResult SetRetained(DataRevisionRef ref, bool retained);
    DataCommitResult UnloadResult(DataRevisionRef ref, bool releaseRetained);
    // 仅删除失败补偿使用：把表面结果绑定恢复到 generation；正常删除与其他测试不得调用。
    DataCommitResult RestoreBinding(const std::string& name, DataRevisionRef target);
    // 只读诊断：删除断言用；只读取数据图与 lifetime，不分配业务结果。
    QJsonObject GetRevisionLifetime(DataRevisionRef ref) const;
    QJsonObject GetScopeLifetime(const QString& scope) const;
private:
    std::shared_ptr<TrustedDataPort> m_data;
    DataObserverId m_observer = 0;
    struct ReleaseQueue {
        std::mutex mutex;
        std::vector<DataEntityId> scopes;
    };
    std::shared_ptr<ReleaseQueue> m_releasing;
};
}
