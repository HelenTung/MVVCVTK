// 测试用途：统一联动刷新口；一次快照、一次修订签名，按页面映射把 Host 原始值回填控件。
#pragma once
#include <QString>
#include <QVector>
namespace Manual {
class ModulePanel;
class PrototypePage;
class HostFieldSync final {
public:
    // 签名变化且无在途请求时执行一次回填；返回是否真正执行。
    bool Refresh(ModulePanel* panel, const QVector<PrototypePage*>& pages);
    const QString& GetSignature() const { return m_signature; }
private:
    QString m_signature;
    bool m_refreshing = false;
};
}
