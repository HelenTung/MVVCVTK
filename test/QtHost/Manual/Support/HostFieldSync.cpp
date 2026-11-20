// 测试用途：统一联动刷新口；一次快照、一次修订签名，按页面映射把 Host 原始值回填控件。
#include "HostFieldSync.h"
#include "Host/Internal/HostSessionAccess.h"
#include "PrototypePage.h"
#include "JsonInput.h"
#include "Modules/ModulePanel.h"
#include "Host/VtkAppHostSession.h"
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <cmath>
#include <cstdio>
#include <iostream>
namespace Manual {
namespace {
QJsonValue JsonPath(const QJsonObject& object, const QStringList& parts)
{
    QJsonValue current(object);
    for (const auto& part : parts) {
        if (!current.isObject()) return QJsonValue();
        current = current.toObject().value(part);
    }
    return current;
}
}
bool HostFieldSync::Refresh(ModulePanel* panel, const QVector<QPointer<PrototypePage>>& pages)
{
    if (m_refreshing || !panel || panel->GetHasPending()) return false;
    const auto session = panel->GetSession();
    if (!session) return false;
    const auto descriptor = session->GetImageDescriptor();
    const auto snapshot = HostInternal::GetSessionSnapshot(*session);
    const auto observed = panel->GetObservedState();
    QString signature = descriptor ? GetRefText(descriptor->dataRevision) : QString();
    if (descriptor) signature += QString("|%1").arg(descriptor->bindingRevision);
    if (snapshot) {
        signature += QString("|%1").arg(snapshot->graphCommitId);
        for (const auto& scene : snapshot->scenes)
            signature += QString("|%1:%2:%3").arg(QString::fromStdString(scene.scene.id))
                .arg(scene.scene.presentationRevision).arg(scene.sceneEpoch);
    }
    signature += "|" + observed.value("syncRevision").toString();
    if (signature == m_signature) return false;
    m_signature = signature;
    QString viewId = "primary-3d";
    const auto setParams = panel->GetActionParameters("Set");
    if (!setParams.value("viewId").toString().isEmpty())
        viewId = setParams.value("viewId").toString();
    // 一次刷新内每个 viewId 只取一次视图快照。
    QHash<QString, std::optional<HostRenderViewState>> viewCache;
    const auto viewState = [&](const QString& id) -> std::optional<HostRenderViewState> {
        auto it = viewCache.find(id);
        if (it != viewCache.end()) return *it;
        it = viewCache.insert(id, session->GetRenderViewState({id.toStdString()}));
        return *it;
    };
    const auto resolve = [&](const QString& source, PrototypePage* page) -> QJsonValue {
        const auto parts = source.split(':');
        // 已应用显示值只经由页面唯一读取实现（与 3eda83fb 默认值同一处），
        // 视图快照在本次刷新内按 viewId 复用。
        if (parts.size() == 2 && parts[0] == "applied") {
            if (!page) return {};
            const auto value = page->GetAppliedDisplayValue(parts[1],
                viewState("primary-3d"), viewState("slice-top-down"));
            return value ? QJsonValue(*value) : QJsonValue();
        }
        if (parts.size() >= 3 && parts[0] == "view") {
            const auto id = parts[1] == "current" ? viewId : parts[1];
            const auto state = viewState(id);
            if (!state) return {};
            const auto path = parts.mid(2).join(':');
            if (path == "isoThreshold") return state->isoThreshold;
            if (path == "material.opacity") return state->material.opacity;
            if (path == "windowLevel.0") return state->windowLevel.windowWidth;
            if (path == "windowLevel.1") return state->windowLevel.windowCenter;
            if (path.startsWith("cursorWorld.")) {
                const int axis = path.mid(12).toInt();
                if (axis >= 0 && axis < 3) return state->cursorWorld[axis];
            }
            if (path == "visibilityMask") return static_cast<double>(state->visibilityMask);
            if (path == "isAxesVisible") return state->isAxesVisible;
            if (path == "viewMode") return static_cast<int>(state->viewMode);
            if (path == "volumeQuality") return static_cast<int>(state->volumeQuality);
            if (path == "isoQuality") return static_cast<int>(state->isoQuality);
            return {};
        }
        if (parts.size() == 2 && parts[0] == "input" && descriptor) {
            const auto key = parts[1];
            const auto indexOf = [&key](const QString& prefix, int& index) {
                if (!key.startsWith(prefix)) return false;
                index = key.mid(prefix.size()).toInt();
                return index >= 0 && index < 3;
            };
            int index = -1;
            if (indexOf("dims.", index)) return descriptor->dims[index];
            if (indexOf("spacing.", index)) return descriptor->spacing[index];
            if (indexOf("origin.", index)) return descriptor->origin[index];
            if (indexOf("scalarRange.", index)) return descriptor->scalarRange[index];
            return {};
        }
        if (parts.size() >= 2 && parts[0] == "observed")
            return JsonPath(observed, parts.mid(1).join(':').split('.'));
        return {};
    };
    m_refreshing = true;
    QElapsedTimer clock;
    clock.start();
    int applied = 0;
    // 先清理登记表中的空项，避免静态表只增不减。
    PrototypePage::PruneSyncPages();
    for (const auto& guard : pages) {
        PrototypePage* page = guard.data();
        if (!page) continue;
        // 映射条目先拷贝为局部值；Prepare 可能触发面板重建。
        const auto bindings = page->GetHostBindings();
        if (bindings.isEmpty() && page->GetPageId() != "gap") continue;
        page->PrepareHostSync(session);
        // Prepare 期间页面可能已被销毁，使用前重新检查。
        if (guard.isNull()) continue;
        page = guard.data();
        for (const auto& binding : bindings) {
            if (guard.isNull()) break;
            page = guard.data();
            const auto value = resolve(binding.second, page);
            if (!value.isDouble() && !value.isBool()) continue;
            page->ApplyHostModelValue(binding.first, value);
            ++applied;
        }
    }
    m_refreshing = false;
    // 仅计时开关或联动探针下输出，且不强制刷盘。
    if (qEnvironmentVariableIsSet("MVVCVTK_INTERACTION_TIMING")
        || qEnvironmentVariableIsSet("MVVCVTK_SYNC_PROBE"))
        std::cout << "SYNC_REFRESH_MS " << clock.elapsed() << " pages=" << pages.size()
                  << " bindings=" << applied << '\n';
    return true;
}
}
