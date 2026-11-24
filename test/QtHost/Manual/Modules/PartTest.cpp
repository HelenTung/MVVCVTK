// 测试用途：通过零件页面测试分割、目录查询、稳定身份与展示状态修改。
#include "ModuleFactories.h"
#include "PartInput.h"
#include "Support/ParameterEditor.h"
#include <QPointer>
#include <QSet>
#include <algorithm>
namespace Manual {
namespace {
// 分割预览与原始灰度对照使用同一视图；保存用户材质，只在业务状态改变时提交请求。
struct PartPreviewDisplay : std::enable_shared_from_this<PartPreviewDisplay> {
    struct View {
        std::optional<double> savedOpacity;
        std::uint64_t savedOpacityIntent = 0;
        std::optional<bool> requested;
        DataRevisionRef requestedSource;
        std::uint64_t requestedPreview = 0;
        bool pending = false;
        QString error;
    };
    std::map<std::string, View> views;
    std::uint64_t previewIntent = 0;

    void RequestPreview(std::uint64_t id)
    {
        previewIntent = std::max(previewIntent, id);
        RetryFailed();
    }

    void Observe(ModulePanel* panel, bool previewEnabled)
    {
        // 计算/输入事务包含临时视图准备与恢复，自动材质更新须等该事务完成。
        const auto& workflow = panel->GetContext().workflow;
        if (workflow.GetIsClosing() || workflow.GetBusyOperation() != 0) return;
        for (const auto* id : {"primary-3d"}) {
            auto& view = views[id];
            if (view.pending) continue;
            const auto current = panel->GetSession()->GetRenderViewState({id});
            if (!current) continue;
            const auto& explicitIntent = workflow.primaryOpacityIntent;
            const auto opacityIntent = explicitIntent.source == current->dataRevision ? explicitIntent.operation : 0;
            // 在途显隐可能失败；保持恢复值和预览请求，等视图终态后的观察再处理。
            if (std::any_of(workflow.pendingOpacityIntents.begin(), workflow.pendingOpacityIntents.end(),
                    [&](const auto& pending) {
                        return pending.first > opacityIntent && pending.second.source == current->dataRevision;
                    }))
                continue;
            // 用户改过显隐后，退出自动预览也不能恢复此前保存的材质。
            if (view.savedOpacity && opacityIntent > view.savedOpacityIntent) view.savedOpacity.reset();
            const bool enabled = previewEnabled && (current->viewMode == HostRenderMode::IsoSurface || current->viewMode == HostRenderMode::CompositeIsoSurface);
            if (view.requested == enabled && view.requestedSource == current->dataRevision
                && (!enabled || view.requestedPreview == previewIntent)) continue;
            view.requested = enabled;
            view.requestedSource = current->dataRevision;
            view.requestedPreview = previewIntent;
            view.error.clear();
            double opacity = 0;
            if (enabled) {
                // 显示结果可能晚于标签发布。按请求先后判断，保留同源更晚的显隐操作。
                if (opacityIntent > previewIntent) continue;
                if (!view.savedOpacity) {
                    // 表面自动显示可能已将体内容压到 0；隐藏值不是可恢复基线，
                    // 保存后退出预览会把体内容永久留在 0（D0 回切不可见）。
                    if (current->material.opacity <= 0) continue;
                    view.savedOpacity = current->material.opacity;
                    view.savedOpacityIntent = opacityIntent;
                }
            } else {
                if (!view.savedOpacity) continue;
                // 用户在预览期间主动修改了材质时，保留用户的新值。
                if (current->material.opacity != 0) { view.savedOpacity.reset(); continue; }
                opacity = *view.savedOpacity;
            }
            HostViewSetRequest request; request.targetView.viewId = id; request.opacity = opacity;
            view.pending = true;
            const QPointer<ModulePanel> owner(panel);
            // 回调持有显示状态；页面销毁后只释放状态，不再访问 UI。
            auto* state = &view;
            const auto complete = [owner, lifetime = shared_from_this(), state, enabled](HostResult result) {
                if (!owner) return;
                state->pending = false;
                if (result.isSucceeded) { if (!enabled) state->savedOpacity.reset(); }
                else {
                    state->error = QString::fromStdString(result.message);
                    if (owner->onMessage) owner->onMessage("切换零件预览显示失败：" + state->error);
                }
            };
            if (!(panel->GetSession()->SendRequest(std::move(request), complete).status == HostAdmissionStatus::Accepted)) {
                view.pending = false; view.error = "视图请求未接受";
                if (panel->onMessage) panel->onMessage("切换零件预览显示失败：" + view.error);
            }
        }
    }
    bool GetReady() const
    {
        return views.size() == 1 && std::all_of(views.begin(), views.end(),
            [](const auto& entry) { return !entry.second.pending && entry.second.error.isEmpty(); });
    }
    QString GetError() const
    {
        for (const auto& entry : views) if (!entry.second.error.isEmpty())
            return QString::fromStdString(entry.first) + "：" + entry.second.error;
        return {};
    }
    void RetryFailed()
    {
        // 仅用户再次提交或输入修订改变时重试；稳定失败不持续投递重绘。
        for (auto& entry : views) if (!entry.second.pending && !entry.second.error.isEmpty())
            entry.second.requested.reset();
    }
};
}
ModulePanel* CreatePartTest(TestContext context, std::shared_ptr<PartSegmentationHostFeature> feature, QWidget* parent)
{
    auto* panel = new ModulePanel(context, "Part", parent);
    auto partListLimit=std::make_shared<unsigned>(100);
    // 批次只在本会话保存：一次多输出运行一个节点，成员按稳定键记录，换数据后按来源隐藏。
    auto partBatches=std::make_shared<QJsonArray>();
    auto partBatchCounters=std::make_shared<QMap<QString,int>>();
    panel->AttachAction("ShowMoreParts",{},[panel,partListLimit](auto id,const auto&){
        *partListLimit+=100;panel->Observe();panel->SetComplete(id,"Observed",{{"limit",QString::number(*partListLimit)}});
    },TestPolicy::View);
    panel->observeInBackground = true;
    auto preview = std::make_shared<PartPreviewDisplay>();
    auto segmentationParameters=std::make_shared<QJsonObject>();
    panel->AttachAction("Start", GetJson(R"({"threshold":null,"minPartVoxels":"1"})"), [panel, feature, preview,segmentationParameters,partBatches,partBatchCounters](auto id, const auto& params) {
        const auto source = panel->GetSession()->GetImageDescriptor();
        if (!source) throw std::invalid_argument("请先选择体数据输入");
        const auto threshold = GetInputNumber(params, "threshold", GetScalarMidpoint(*source));
        PartSegmentationRequest request; request.action = PartSegmentationAction::Start;
        request.start = PartSegmentationStartParams{GetPartViews(), threshold, GetId(params["minPartVoxels"])};
        const QPointer<ModulePanel> owner(panel);
        const auto normalized=QJsonObject{{"source",GetRefText(source->dataRevision)},{"threshold",threshold},{"minPartVoxels",QString::number(GetId(params["minPartVoxels"]))}};
        const auto admission = feature->SendRequest(std::move(request), [owner, id, preview, threshold,segmentationParameters,normalized,feature,partBatches,partBatchCounters](PartSegmentationResult result) {
            if (owner) {
                if(result.status==PartResultStatus::Succeeded || result.status==PartResultStatus::SucceededWithDisplayFailure)*segmentationParameters=normalized;
                // 分割一次即一个批次；Start 会替换整个零件集，旧批次按目录身份自然隐藏。
                if ((result.status == PartResultStatus::Succeeded || result.status == PartResultStatus::SucceededWithDisplayFailure)) {
                    preview->RequestPreview(id);
                    if (const auto catalog = feature->GetPartSetSnapshot()) {
                        QStringList members;
                        for (const auto& part : catalog->parts) members.append(GetPartStableKey(part.binding));
                        AppendPartBatch(*partBatches, *partBatchCounters, "segmentation",
                            GetRefText(catalog->sourceRevision), catalog->partSetId, members);
                    }
                }
                auto detail = GetPartResult(result);
                detail["threshold"] = threshold;
                owner->SetComplete(id, result.status == PartResultStatus::Succeeded ? "Succeeded"
                    : result.status == PartResultStatus::SucceededWithDisplayFailure ? "SucceededWithDisplayFailure"
                    : result.status == PartResultStatus::Cancelled ? "Cancelled" : "Failed", detail);
            }
        });
        panel->SetAdmission(id, admission.status == PartAdmissionStatus::Accepted,
            {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
    }, TestPolicy::Compute, true);
    for (const auto& action : std::vector<std::pair<QString, PartSegmentationAction>>{
        {"Stop", PartSegmentationAction::Stop}, {"Visibility", PartSegmentationAction::SetVisibility}, {"Clear", PartSegmentationAction::Clear}}) {
        panel->AttachAction(action.first, action.second == PartSegmentationAction::SetVisibility ? QJsonObject{{"isVisible", true}} : QJsonObject{},
            [panel, feature, action, preview](auto id, const auto& params) {
                PartSegmentationRequest request; request.action = action.second;
                if (request.action == PartSegmentationAction::SetVisibility) request.isVisible = GetBool(params, "isVisible");
                const bool showPreview = request.action == PartSegmentationAction::SetVisibility
                    && request.isVisible.value_or(false);
                const auto admission = feature->SendRequest(std::move(request));
                if (admission.status == PartAdmissionStatus::Accepted) {
                    if (showPreview) preview->RequestPreview(id);
                    else preview->RetryFailed();
                }
                panel->SetComplete(id, admission.status == PartAdmissionStatus::Accepted ? "Accepted" : "Rejected",
                    {{"admission", static_cast<int>(admission.status)}});
            }, action.second == PartSegmentationAction::Stop ? TestPolicy::Stop : TestPolicy::Change);
    }
    const auto patchDefaults = GetJson(R"({"target":"selected","expectedCatalogRevision":"current","name":null,"isVisible":null,"isSelected":true,"isReviewed":null,"opacity":null,"colorRGBA":null})");
    panel->AttachAction("SetState", patchDefaults, [panel, feature](auto id, const auto& params) {
        const auto catalog = feature->GetPartSetSnapshot();
        if (!catalog) throw std::invalid_argument("零件目录不存在");
        const auto target = GetPart(params["target"], *catalog);
        PartStatePatch patch;
        if (!params["name"].isNull()) patch.name = GetText(params, "name").toStdString();
        if (!params["isVisible"].isNull()) patch.isVisible = GetBool(params, "isVisible");
        if (!params["isSelected"].isNull()) patch.isSelected = GetBool(params, "isSelected");
        if (!params["isReviewed"].isNull()) patch.isReviewed = GetBool(params, "isReviewed");
        if (!params["opacity"].isNull()) patch.opacity = GetNumber(params, "opacity");
        if (!params["colorRGBA"].isNull()) patch.color = PartColorPatch{PartColorUse::Custom, GetArray<double, 4>(params["colorRGBA"])};
        const auto expected = GetText(params, "expectedCatalogRevision") == "current" ? catalog->catalogRevision : GetId(params["expectedCatalogRevision"]);
        const auto result = feature->SetPartState(target, patch, expected);
        panel->SetComplete(id, result.status == PartMutationStatus::Succeeded ? "Succeeded" : "Failed", {
            {"status", static_cast<int>(result.status)}, {"binding", GetPartRef(target)},
            {"expectedCatalogRevision", QString::number(expected)}, {"catalogRevision", QString::number(result.catalogRevision)}});
    });
    panel->AttachAction("SetPartVisible", {{"target", "selected"}, {"expectedCatalogRevision", "current"}, {"isVisible", true}},
        [panel, feature](auto id, const auto& params) {
            const auto catalog = feature->GetPartSetSnapshot();
            if (!catalog || catalog->isStale) throw std::invalid_argument("请先生成有效零件目录");
            const auto target = GetPart(params["target"], *catalog);
            PartStatePatch patch; patch.isVisible = GetBool(params, "isVisible");
            const auto expected = GetText(params, "expectedCatalogRevision") == "current" ? catalog->catalogRevision : GetId(params["expectedCatalogRevision"]);
            const auto result = feature->SetPartState(target, patch, expected);
            panel->SetComplete(id, result.status == PartMutationStatus::Succeeded ? "Succeeded" : "Failed", {
                {"status", static_cast<int>(result.status)}, {"binding", GetPartRef(target)}, {"isVisible", *patch.isVisible},
                {"catalogRevision", QString::number(result.catalogRevision)}});
        });
    panel->AttachAction("RenameBatch", {{"batchId", ""}, {"name", ""}}, [panel, partBatches](auto id, const auto& params) {
        const auto batchId = GetText(params, "batchId");
        const auto name = GetText(params, "name").trimmed();
        bool found = false;
        for (int index = 0; index < partBatches->size(); ++index) {
            auto batch = (*partBatches)[index].toObject();
            if (batch["id"].toString() != batchId) continue;
            if (!name.isEmpty()) batch["name"] = name;
            (*partBatches)[index] = batch; found = true; break;
        }
        panel->SetComplete(id, found ? "Renamed" : "Failed", {{"batchId", batchId}, {"name", name}});
        panel->Observe();
    }, TestPolicy::View);
    panel->AttachAction("SetBatchVisible", {{"batchId", ""}, {"isVisible", true}}, [panel, feature, partBatches](auto id, const auto& params) {
        const auto catalog = feature->GetPartSetSnapshot();
        if (!catalog || catalog->isStale) throw std::invalid_argument("请先生成有效零件目录");
        const auto batchId = GetText(params, "batchId");
        const bool visible = GetBool(params, "isVisible");
        const bool unbatched = batchId == "parts-unbatched";
        const auto source = GetRefText(catalog->sourceRevision);
        const auto setHigh = QString::number(catalog->partSetId.high);
        const auto setLow = QString::number(catalog->partSetId.low);
        QSet<QString> members;
        bool found = unbatched;
        for (const auto value : *partBatches) {
            const auto batch = value.toObject();
            if (batch["source"] != source || batch["setHigh"] != setHigh || batch["setLow"] != setLow) continue;
            if (!unbatched && batch["id"] != batchId) continue;
            found = true;
            for (const auto member : batch["members"].toArray()) members.insert(member.toString());
            if (!unbatched) break;
        }
        if (!found) {
            panel->SetComplete(id, "Failed", {{"batchId", batchId}, {"message", "批次已不存在"}});
            return;
        }
        int changed = 0; QStringList failures;
        auto revision = catalog->catalogRevision;
        for (const auto& part : catalog->parts) {
            if (members.contains(GetPartStableKey(part.binding)) == unbatched) continue;
            // 已是目标状态的成员跳过，避免无变化提交。
            if (part.presentation.isVisible == visible) continue;
            PartStatePatch patch; patch.isVisible = visible;
            const auto result = feature->SetPartState(part.binding, patch, revision);
            if (result.status == PartMutationStatus::Succeeded) {
                revision = result.catalogRevision;
                ++changed;
            }
            else { failures << QString::number(static_cast<int>(result.status)); break; }
        }
        // 合法批次但已无当前成员或全部已是目标状态，与“批次不存在”区分。
        const auto status = !failures.isEmpty() ? "Failed" : changed ? "Succeeded" : "Unchanged";
        panel->SetComplete(id, status,
            {{"batchId", batchId}, {"isVisible", visible}, {"changed", changed}, {"failures", QJsonArray::fromStringList(failures)}});
    });
    panel->AttachAction("Catalog", {}, [panel, feature](auto id, const auto&) { panel->SetComplete(id, "Observed", GetCatalog(*feature)); }, TestPolicy::Read);
    // 历史零件结果激活：只切换当前结果与显示，不新建/合并结果。
    panel->AttachAction("ActivateResult", {{"resultSet", ""}}, [panel, feature, preview](auto id, const auto& params) {
        const auto ref = GetRef(params["resultSet"]);
        const auto admission = feature->SendActivateResult(ref, [panel, id, preview](PartSegmentationResult result) {
            if (result.status == PartResultStatus::Succeeded) preview->RequestPreview(id);
            panel->SetComplete(id, result.status == PartResultStatus::Succeeded ? "Succeeded" : "Failed",
                {{"resultSet", GetRefText(result.resultSet)}, {"labelMap", GetRefText(result.labelMap)},
                 {"catalogRevision", QString::number(result.catalogRevision)},
                 {"partCount", QString::number(result.partCount)},
                 {"message", QString::fromStdString(result.message)}});
        });
        panel->SetAdmission(id, admission.status == PartAdmissionStatus::Accepted,
            {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
    }, TestPolicy::View);
    for (const auto& action : {QString("Highlight"), QString("ClearHighlight")}) {
        panel->AttachAction(action, {{"target", "selected"}}, [panel, feature, action, preview](auto id, const auto& params) {
            const auto catalog = feature->GetPartSetSnapshot();
            if (!catalog || catalog->isStale) throw std::invalid_argument("请先生成有效零件目录");
            const auto target = GetPart(params["target"], *catalog);
            PartStatePatch patch; patch.isSelected = action == "Highlight";
            if (*patch.isSelected) patch.isVisible = true;
            const QPointer<ModulePanel> owner(panel);
            const auto apply = [owner, feature, id, target, patch, expected = catalog->catalogRevision] {
                if (!owner || owner->GetContext().workflow.GetIsClosing()) return;
                const auto result = feature->SetPartState(target, patch, expected);
                owner->SetComplete(id, result.status == PartMutationStatus::Succeeded ? "Succeeded" : "Failed", {
                    {"status", static_cast<int>(result.status)}, {"binding", GetPartRef(target)}, {"isSelected", *patch.isSelected},
                    {"catalogRevision", QString::number(result.catalogRevision)}});
            };
            if (*patch.isSelected && !feature->GetState().isOverlayVisible) {
                PartSegmentationRequest request; request.action = PartSegmentationAction::SetVisibility; request.isVisible = true;
                const auto admission = feature->SendRequest(std::move(request), [owner, id, apply, preview](PartSegmentationResult result) {
                    if (!owner) return;
                    if (result.status == PartResultStatus::Succeeded) {
                        preview->RequestPreview(id);
                        apply();
                    } else owner->SetComplete(id, "Failed", GetPartResult(result));
                });
                panel->SetAdmission(id, admission.status == PartAdmissionStatus::Accepted,
                    {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
                return;
            }
            apply();
        });
    }
    panel->AttachAction("EditSelected", {{"target", "selected"}}, [panel, feature](auto id, const auto& p) {
        const auto catalog = feature->GetPartSetSnapshot();
        if (!catalog || catalog->isStale) throw std::invalid_argument("请先生成有效零件目录");
        const auto target = GetPart(p["target"], *catalog);
        // 目录在一次事务内清除旧选择并选中新目标，避免中途暴露零选择状态。
        PartStatePatch patch; patch.isSelected = true;
        const auto result = feature->SetPartState(target, patch, catalog->catalogRevision);
        if (result.status != PartMutationStatus::Succeeded) throw std::runtime_error("选择目标时目录已变化，请重新选择零件");
        panel->GetContext().workflow.partEditContext = {{"source", GetRefText(catalog->sourceRevision)},
            {"targets", QJsonArray{GetPartRef(target)}}, {"status", "待编辑"}};
        if (panel->GetContext().workflow.onNavigate) panel->GetContext().workflow.onNavigate("Part", "Paint", {{"target", GetPartRef(target)}});
        panel->SetComplete(id, "ParametersCopied", {{"message", "已选择唯一编辑目标并进入零件编辑"}, {"binding", GetPartRef(target)}});
    });
    AttachPartEditActions(panel, feature, partBatches, partBatchCounters);
    panel->onStatistics=[panel,feature] {
        if(panel->GetObservedState()["parametersChanged"].toBool())return false;
        const auto catalog=feature->GetPartSetSnapshot();if(!catalog)return false;
        const auto input=panel->GetSession()->GetImageDescriptor();if(!input || catalog->sourceRevision!=input->dataRevision || catalog->isStale)return false;
        auto* widget=panel->GetStatisticsWidget();const auto key=GetRefText(catalog->sourceRevision)+":"+QString::number(catalog->catalogRevision);
        if(widget->property("partStatisticsKey").toString()==key && widget->GetHistogram()["title"]=="零件体积分布")return true;
        widget->setProperty("partStatisticsKey",key);
        std::vector<double> volumes;for(const auto& part:catalog->parts)volumes.push_back(part.metrics.physicalVolumeMM3);
        panel->GetStatisticsWidget()->SetHistogram(BuildHistogram(volumes,{},"零件体积分布",
            "来源 "+GetRefText(catalog->sourceRevision)+" · 标签目录修订 "+QString::number(catalog->catalogRevision)+" · 全量正式零件；不替换灰度输入","体积 / mm³","零件数量"));
        return true;
    };
    panel->onObserve = [panel, feature, preview,segmentationParameters,partListLimit,partBatches] {
        auto summary = GetCatalog(*feature);
        summary["partListLimit"]=QString::number(*partListLimit);
        summary["batches"]=*partBatches;
        const auto input = panel->GetSession()->GetImageDescriptor();
        try {const auto p=panel->GetActionParameters("Start");summary["parametersChanged"]=input && !segmentationParameters->isEmpty() && QJsonObject{{"source",GetRefText(input->dataRevision)},{"threshold",GetInputNumber(p,"threshold",GetScalarMidpoint(*input))},{"minPartVoxels",QString::number(GetId(p["minPartVoxels"]))}}!=*segmentationParameters;}
        catch(const std::exception&){summary["parametersChanged"]=true;}
        if (input) panel->GetParameterEditor("Start")->GetField("threshold")->SetDefaultValue(GetScalarMidpoint(*input));
        summary["hasCurrentParts"] = summary["hasCurrentParts"].toBool() && input && GetRefText(input->dataRevision) == summary["source"].toString();
        const auto catalog = feature->GetPartSetSnapshot();
        const auto candidate = feature->GetEditPreview();
        summary["hasPreview"] = candidate && input && candidate->sourceRevision == input->dataRevision;
        summary["formalLabelMap"] = summary["labelMap"];
        if (summary["hasPreview"].toBool()) {
            summary["previewId"] = QString::number(candidate->previewId);
            summary["baseLabels"] = GetRefText(candidate->baseLabels);
            summary["candidatePartCount"] = QString::number(candidate->parts ? candidate->parts->parts.size() : 0);
            if (candidate->parts && catalog) summary["previewChanges"] = GetPreviewChanges(*catalog, *candidate->parts);
        }
        summary["editingParts"] = catalog ? GetEditingParts(panel->GetContext().workflow.partEditContext, *catalog) : QJsonArray{};
        summary["editingStatus"] = panel->GetContext().workflow.partEditContext["status"];
        auto* form = panel->GetParameterEditor("SetState");
        QJsonObject target; QString targetKey;
        if (catalog && summary["hasCurrentParts"].toBool()) try {
            const auto value = form->GetField("target")->GetValue();
            // 状态观察允许尚无唯一选择；只有提交操作才将缺少目标作为参数错误。
            const bool hasTarget = value != "selected" || std::count_if(catalog->parts.begin(), catalog->parts.end(),
                [](const auto& part) { return part.presentation.isSelected; }) == 1;
            if (hasTarget) {
                const auto binding = GetPart(value, *catalog); targetKey = GetJsonText(GetPartRef(binding));
                for (const auto& part : catalog->parts) if (part.binding == binding) target = {{"isVisible", part.presentation.isVisible}, {"isSelected", part.presentation.isSelected}, {"isReviewed", part.userState.isReviewed}};
            }
        } catch (const std::exception&) {}
        for (const auto* key : {"isVisible", "isSelected", "isReviewed"}) form->GetField(key)->SetAppliedBoolean(target.value(key), targetKey, target.isEmpty() ? "请选择当前零件" : QString());
        summary["isOverlayVisible"] = feature->GetState().isOverlayVisible;
        const auto display = feature->GetState();
        summary["isDisplayPreparing"] = display.isDisplayPreparing;
        summary["isDisplayReady"] = display.isDisplayReady;
        summary["displayPartCount"] = QString::number(display.displayPartCount);
        summary["isDisplayPartial"] = display.isDisplayPartial;
        summary["displayStatus"] = display.isDisplayPreparing ? "正在准备零件表面"
            : display.failureReason == PartFailureReason::DisplayFailed ? "表面显示失败，标签与目录已保留，可重试显示"
            : display.isDisplayPartial ? "当前显示部分零件表面；高亮其它零件可更新显示，完整标签与目录已保留"
            : display.isDisplayReady ? "零件表面已就绪" : "零件表面未显示";
        // 标签发布成功不等于后台表面已就绪；替代显示可用前保留源模型。
        preview->Observe(panel, summary["hasCurrentParts"].toBool()
            && summary["isOverlayVisible"].toBool() && display.isDisplayReady);
        summary["sourcePreviewReady"] = preview->GetReady();
        summary["sourcePreviewError"] = preview->GetError();
        panel->GetParameterEditor("Visibility")->GetField("isVisible")->SetAppliedBoolean(summary["hasCurrentParts"].toBool() ? summary["isOverlayVisible"] : QJsonValue(), summary["labelMap"].toString(), summary["hasCurrentParts"].toBool() ? QString() : "当前没有可用零件");
        panel->SetState(summary);
    };
    panel->onStop = [panel] { panel->SendAction("Stop", {}); };
    return panel;
}
}
