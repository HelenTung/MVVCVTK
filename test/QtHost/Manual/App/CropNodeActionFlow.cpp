// 测试用途：按 nodeId 精确推进裁切节点动作；忙态/超时/失败守卫全部在本文件，
// TestWindow 只保留最小分发胶水，不扩 CropHostTestAccess。
#include "CropNodeActionFlow.h"
#include "Modules/ModulePanel.h"
#include "Support/JsonInput.h"
#include <QHash>
#include <QJsonArray>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <cstdint>
#include <exception>
#include <memory>
#include <utility>
namespace Manual {
namespace {
constexpr int kSelectionTimeoutMs = 15000;
struct FlowState final {
    QPointer<ModulePanel> panel;
    std::uint64_t node = 0;
    std::uint64_t previousHead = 0;
    QString nodeOrdinal;
    QJsonObject params;
    CropNodeActionFlow::Completion complete;
    const ModulePanel* activeKey = nullptr;
    bool selectionCompleted = false;
    bool finished = false;
    ~FlowState();
    void Finish(bool ok, const QString& message, const QJsonObject& result = QJsonObject{});
};
// 多步异步动作的单飞注册表：同一 panel 同一时刻只允许一个未结束的流程，
// 覆盖 FinishEditing/Node 等步骤之间 isBusy 短暂回落的间隙。
QHash<const ModulePanel*, std::weak_ptr<FlowState>>& ActiveFlows()
{
    static QHash<const ModulePanel*, std::weak_ptr<FlowState>> flows;
    return flows;
}
// 从注册表释放本流；activeKey 为空表示该流从未登记（例如被 ValidateStart
// 拒绝的新流），绝不能误删同一 panel 上已登记的活跃流。
void ReleaseFlow(FlowState& state)
{
    if (!state.activeKey) {
        return;
    }
    auto& flows = ActiveFlows();
    auto it = flows.find(state.activeKey);
    if (it != flows.end()) {
        const auto existing = it.value().lock();
        if (existing == nullptr || existing.get() == &state) {
            flows.erase(it);
        }
    }
    state.activeKey = nullptr;
}
FlowState::~FlowState()
{
    ReleaseFlow(*this);
}
void FlowState::Finish(bool ok, const QString& message, const QJsonObject& result)
{
    if (finished) {
        return;
    }
    finished = true;
    ReleaseFlow(*this);
    if (complete) {
        complete(ok, message, result);
    }
}
QString FailureMessage(const QJsonObject& result, const QString& fallback)
{
    const auto message = result.value(QStringLiteral("message")).toString();
    return message.isEmpty() ? fallback : message;
}
// 节点动作完成后立即重建裁切目录场景节点：即使用户停留在 display 等非 crop 页，
// 后台 Crop 面板也必须在下一次 TestWindow::RefreshObjects 之前拿到新节点。
void RebuildSceneNodes(const std::shared_ptr<FlowState>& flow)
{
    if (auto* owner = flow->panel.data()) {
        owner->Observe(true);
    }
}
bool ValidateStart(const std::shared_ptr<FlowState>& flow, QString* error)
{
    auto* panel = flow->panel.data();
    if (!panel) {
        *error = QStringLiteral("裁切模块已关闭。");
        return false;
    }
    // 多步动作单飞：先清理同一 panel 下已结束/过期的登记，再标记仍在进行的
    // 流程。必须在 Observe(false) 之前完成，避免与面板忙态之间出现新的空隙。
    bool hasActiveFlow = false;
    {
        auto& flows = ActiveFlows();
        for (auto it = flows.begin(); it != flows.end();) {
            if (it.key() != panel) {
                ++it;
                continue;
            }
            const auto existing = it.value().lock();
            if (!existing || existing->finished) {
                it = flows.erase(it);
                continue;
            }
            hasActiveFlow = true;
            break;
        }
    }
    panel->Observe(false);
    const auto state = panel->GetObservedState();
    if (hasActiveFlow || panel->GetHasPending()
        || state.value(QStringLiteral("isBusy")).toBool()) {
        *error = QStringLiteral("请等待当前裁切操作完成。");
        return false;
    }
    const int documentStatus = state.value(QStringLiteral("documentStatus")).toInt();
    if (documentStatus >= 4) {
        *error = QStringLiteral("当前裁切文档正在关闭，暂不能操作。");
        return false;
    }
    const auto documentId = state.value(QStringLiteral("documentId")).toString();
    if (documentId.isEmpty() || documentId == QLatin1String("0")) {
        *error = QStringLiteral("请先创建裁切文档。");
        return false;
    }
    const auto requestedDocument = flow->params.value(QStringLiteral("documentId")).toString();
    if (!requestedDocument.isEmpty() && requestedDocument != documentId) {
        *error = QStringLiteral("所选裁切预览节点不属于当前文档。");
        return false;
    }
    const auto target = QString::number(flow->node);
    bool found = false;
    for (const auto& value : state.value(QStringLiteral("nodes")).toArray()) {
        const auto node = value.toObject();
        if (node.value(QStringLiteral("nodeId")).toString() != target) {
            continue;
        }
        found = true;
        if (node.value(QStringLiteral("parentNodeId")).toString() == QLatin1String("0")) {
            *error = QStringLiteral("原始体数据节点不能保存为 ROI 或生成体数据对象。");
            return false;
        }
        break;
    }
    if (!found) {
        *error = QStringLiteral("所选裁切预览节点不在当前文档页内。");
        return false;
    }
    flow->previousHead =
        state.value(QStringLiteral("appliedHead")).toString().toULongLong();
    flow->nodeOrdinal = CropNodeActionFlow::PreviewNodeOrdinal(state, target);
    return true;
}
void SelectNode(const std::shared_ptr<FlowState>& flow, std::function<void()> next)
{
    auto* panel = flow->panel.data();
    if (!panel) {
        flow->Finish(false, QStringLiteral("裁切模块已关闭。"));
        return;
    }
    // 只给节点选择阶段设 15s 期限；后续业务动作按 Host 实际耗时完成，不中断。
    QTimer::singleShot(kSelectionTimeoutMs, panel, [flow] {
        // 只约束节点选择阶段；选择成功后让 BuildResult/SaveRoi 按 Host 实际耗时完成。
        if (flow->selectionCompleted || flow->finished) {
            return;
        }
        flow->Finish(false, QStringLiteral("等待裁切节点选择超时，请重试。"));
    });
    panel->SendAction(QStringLiteral("Node"),
        QJsonObject{{QStringLiteral("nodeId"), QString::number(flow->node)}},
        [flow, next](const QString& status, const QJsonObject& result) {
            if (flow->finished) {
                return;
            }
            if (status != QStringLiteral("Succeeded")) {
                flow->Finish(false, FailureMessage(result, QStringLiteral("裁切节点选择失败。")));
                return;
            }
            const auto applied = result.value(QStringLiteral("nodeId")).toString();
            if (applied != QString::number(flow->node)) {
                flow->Finish(false, QStringLiteral("裁切节点选择未生效，已停止后续操作。"));
                return;
            }
            // L3-A：保留所点击节点为 appliedHead；Node 选择会结束页内草稿跟踪。
            if (flow->previousHead != flow->node
                && flow->panel && flow->panel->onMessage) {
                const auto label = flow->nodeOrdinal.isEmpty()
                    ? QString::number(flow->node) : flow->nodeOrdinal;
                flow->panel->onMessage(
                    QStringLiteral("已切换到节点 %1，当前页草稿保留为历史分支").arg(label));
            }
            flow->selectionCompleted = true;
            next();
        });
}
std::shared_ptr<FlowState> CreateFlow(ModulePanel* panel, const QJsonObject& params,
    CropNodeActionFlow::Completion complete)
{
    auto flow = std::make_shared<FlowState>();
    flow->panel = panel;
    flow->params = params;
    flow->complete = std::move(complete);
    try {
        flow->node = GetId(params.value(QStringLiteral("nodeId")));
    } catch (const std::exception& error) {
        flow->Finish(false, QString::fromUtf8(error.what()));
        return {};
    }
    if (!flow->node) {
        flow->Finish(false, QStringLiteral("所选裁切预览节点无效。"));
        return {};
    }
    QString error;
    if (!ValidateStart(flow, &error)) {
        flow->Finish(false, error);
        return {};
    }
    // 登记必须早于 SelectNode 发出第 1 步：步骤回调之间 isBusy 会短暂回落，
    // 后续 SaveRoi/BuildResult 只能依靠这里的跨步骤单飞锁拒绝。
    flow->activeKey = panel;
    ActiveFlows().insert(panel, flow);
    return flow;
}
}
void CropNodeActionFlow::SaveRoiForNode(ModulePanel* panel, const QJsonObject& params,
    Completion complete)
{
    auto flow = CreateFlow(panel, params, std::move(complete));
    if (!flow) {
        return;
    }
    SelectNode(flow, [flow] {
        auto* owner = flow->panel.data();
        if (!owner) {
            flow->Finish(false, QStringLiteral("裁切模块已关闭。"));
            return;
        }
        const QJsonObject request{
            {QStringLiteral("name"), flow->params.value(QStringLiteral("name")).toString()},
            {QStringLiteral("nodeId"), QString::number(flow->node)}};
        owner->SendAction(QStringLiteral("SaveRoi"), request,
            [flow](const QString& status, const QJsonObject& result) {
                if (flow->finished) {
                    return;
                }
                if (status == QStringLiteral("Succeeded")) {
                    RebuildSceneNodes(flow);
                    flow->Finish(true, result.value(QStringLiteral("message")).toString(), result);
                    return;
                }
                flow->Finish(false, FailureMessage(result, QStringLiteral("保存 ROI 失败。")),
                    result);
            });
    });
}
void CropNodeActionFlow::BuildResultForNode(ModulePanel* panel, const QJsonObject& params,
    Completion complete)
{
    auto flow = CreateFlow(panel, params, std::move(complete));
    if (!flow) {
        return;
    }
    SelectNode(flow, [flow] {
        auto* owner = flow->panel.data();
        if (!owner) {
            flow->Finish(false, QStringLiteral("裁切模块已关闭。"));
            return;
        }
        // 右键物化必须严格按 clicked nodeId：先清掉页面残留的 ROI 约束，
        // 否则 FinishEditing 记录非空 confirmedInputRoi，BuildResult 又会把
        // request.nodeId 改回 rootNodeId，劫持本次目标节点。
        owner->SetParameterPatch(QStringLiteral("BuildResult"),
            QJsonObject{{QStringLiteral("inputRoi"), QStringLiteral("")}});
        owner->SendAction(QStringLiteral("FinishEditing"), QJsonObject{},
            [flow](const QString& status, const QJsonObject& result) {
                if (flow->finished) {
                    return;
                }
                if (status != QStringLiteral("PreviewConfirmed")) {
                    flow->Finish(false,
                        FailureMessage(result,
                            QStringLiteral("请重新确认当前裁切预览后再生成结果。")));
                    return;
                }
                auto* panel = flow->panel.data();
                if (!panel) {
                    flow->Finish(false, QStringLiteral("裁切模块已关闭。"));
                    return;
                }
                QJsonObject request = flow->params;
                request[QStringLiteral("nodeId")] = QString::number(flow->node);
                request[QStringLiteral("inputRoi")] = QStringLiteral("");
                panel->SendAction(QStringLiteral("BuildResult"), request,
                    [flow](const QString& buildStatus, const QJsonObject& result) {
                        if (flow->finished) {
                            return;
                        }
                        if (buildStatus == QStringLiteral("Published")) {
                            RebuildSceneNodes(flow);
                            flow->Finish(true,
                                result.value(QStringLiteral("message")).toString(), result);
                            return;
                        }
                        flow->Finish(false,
                            FailureMessage(result, QStringLiteral("生成裁切结果失败。")),
                            result);
                    });
            });
    });
}
QString CropNodeActionFlow::PreviewNodeOrdinal(const QJsonObject& state, const QString& nodeId)
{
    QSet<QString> published;
    for (const auto& value : state.value(QStringLiteral("results")).toArray()) {
        published.insert(value.toObject().value(QStringLiteral("node")).toString());
    }
    for (const auto& value : state.value(QStringLiteral("catalogResults")).toArray()) {
        published.insert(value.toObject().value(QStringLiteral("node")).toString());
    }
    int ordinal = 0;
    for (const auto& value : state.value(QStringLiteral("nodes")).toArray()) {
        const auto node = value.toObject();
        if (node.value(QStringLiteral("parentNodeId")).toString() == QLatin1String("0")) {
            continue;
        }
        if (published.contains(node.value(QStringLiteral("nodeId")).toString())) {
            continue;
        }
        ++ordinal;
        if (node.value(QStringLiteral("nodeId")).toString() == nodeId) {
            return QString::number(ordinal);
        }
    }
    return {};
}
}
