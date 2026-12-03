// 测试用途：为同一零件业务页添加标签编辑、候选确认、丢弃及历史操作。
#include "ModuleFactories.h"
#include "PartInput.h"
#include "Support/ReferenceDataSource.h"
#include "Support/RoiSelection.h"
#include <iostream>
#include <QPointer>
#include <QSet>
#include <type_traits>
namespace Manual {
void AttachPartEditActions(ModulePanel* panel, std::shared_ptr<PartSegmentationHostFeature> feature,
    std::shared_ptr<QJsonArray> batches, std::shared_ptr<QMap<QString, int>> batchCounters)
{
    // 提交前的成员稳定键：只有提交成功后差异出的新零件才属于本次运行。
    auto commitBefore = std::make_shared<QSet<QString>>();
    auto commitOperation = std::make_shared<QString>();
    const auto complete = [owner = QPointer<ModulePanel>(panel), feature, batches, batchCounters, commitBefore, commitOperation](std::uint64_t id, PartSegmentationResult result) {
        if (!owner) return;
        auto summary = GetPartResult(result);
        // 原始失败原因只进日志，界面保持中文摘要（与状态行策略一致）。
        std::cout<<"PARTEDIT status="<<static_cast<int>(result.status)
                 <<" failure="<<static_cast<int>(result.failureReason)
                 <<" message="<<result.message<<'\n';
        if (result.status == PartResultStatus::PreviewReady) {
            const auto preview = feature->GetEditPreview();
            if (preview) summary["previewId"] = QString::number(preview->previewId);
            if (preview && preview->parts) if (const auto current = feature->GetPartSetSnapshot()) {
                QJsonArray outputs;
                for (const auto value : GetPreviewChanges(*current, *preview->parts)["changed"].toArray()) outputs.append(value.toObject()["binding"]);
                owner->GetContext().workflow.partEditContext["candidateTargets"] = outputs;
            }
        }
        auto& editContext = owner->GetContext().workflow.partEditContext;
        const bool unchanged = result.failureReason == PartFailureReason::NoChange;
        editContext["status"] = result.status == PartResultStatus::PreviewReady ? "候选待确认"
            : result.status == PartResultStatus::Succeeded ? "已完成" : unchanged ? "无标签变化" : "本次编辑未完成";
        if (result.status == PartResultStatus::Succeeded) if (const auto catalog = feature->GetPartSetSnapshot()) {
            if (owner->GetContext().records.GetRecord(id)["action"] == "Commit")
                editContext["targets"] = editContext["candidateTargets"];
            const auto currentParts = GetEditingParts(editContext, *catalog); QJsonArray targets;
            for (const auto value : currentParts) targets.append(value.toObject()["binding"]);
            editContext["targets"] = targets;
            editContext.remove("candidateTargets");
        }
        // 提交后差异出新零件：拆分且至少两件才构成一个“零件拆分结果”。
        if ((result.status == PartResultStatus::Succeeded || result.status == PartResultStatus::SucceededWithDisplayFailure)
            && owner->GetContext().records.GetRecord(id)["action"] == "Commit") {
            if (const auto catalog = feature->GetPartSetSnapshot()) {
                QStringList added;
                for (const auto& part : catalog->parts) {
                    const auto key = GetPartStableKey(part.binding);
                    if (!commitBefore->contains(key)) added.append(key);
                }
                if (*commitOperation == "Split" && added.size() >= 2)
                    AppendPartBatch(*batches, *batchCounters, "split",
                        GetRefText(catalog->sourceRevision), catalog->partSetId, added);
            }
            commitBefore->clear(); commitOperation->clear();
        }
        if (unchanged) summary["message"] = "没有标签发生变化：所选范围可能已属于目标零件，或没有符合操作条件的体素。已保存结果保持不变。";
        owner->SetComplete(id, unchanged ? "Unchanged" : result.status == PartResultStatus::PreviewReady ? "PreviewReady"
            : result.status == PartResultStatus::Succeeded ? "Succeeded"
            : result.status == PartResultStatus::SucceededWithDisplayFailure ? "SucceededWithDisplayFailure"
            : result.status == PartResultStatus::Cancelled ? "Cancelled" : "Failed", summary);
        owner->Observe();
        if (result.status == PartResultStatus::PreviewReady)
            owner->SelectNodeGroup("edit-preview:" + summary["previewId"].toString());
        else if (const auto catalog = feature->GetPartSetSnapshot()) {
            // 编辑目标由唯一零件节点的 isEditingTarget 标记承载，不再有镜像目录。
            const auto editing = GetEditingParts(owner->GetContext().workflow.partEditContext, *catalog);
            for (const auto value : editing)
                if (owner->SelectPartTarget(value.toObject()["binding"].toObject())) break;
        }
    };
    for (const QString operation : {QString("Paint"), QString("Erase"), QString("Fill"), QString("Island"),
        QString("Grow"), QString("Split"), QString("Merge"), QString("Remove"), QString("Undo"), QString("Redo")}) {
        auto defaults = GetJson(R"({"target":"selected","expectedLabelMap":"current","expectedCatalogRevision":"current","editRoi":"","protectionRoi":"","protectedParts":[]})");
        if (operation == "Undo" || operation == "Redo") defaults = {{"expectedLabelMap", "current"}, {"expectedCatalogRevision", "current"}};
        if (operation == "Merge") defaults.remove("target");
        if (operation == "Paint" || operation == "Erase") {
            defaults["sourcePointsMM"] = QJsonArray{QJsonValue(QJsonArray{0, 0, 0})}; defaults["radiusMM"] = 1.0;
            defaults["slice"] = QJsonValue(); defaults["overwriteParts"] = QJsonArray{}; defaults["isBackgroundAllowed"] = true;
        } else if (operation == "Fill") defaults["seed"] = QJsonArray{0, 0, 0};
        else if (operation == "Island") defaults["minIslandVoxels"] = "1";
        else if (operation == "Grow") {
            defaults["seeds"] = QJsonArray{QJsonValue(QJsonArray{0, 0, 0})}; defaults["minimum"] = 0.0; defaults["maximum"] = 1.0;
            defaults["overwriteParts"] = QJsonArray{}; defaults["isBackgroundAllowed"] = true;
        } else if (operation == "Split") {
            defaults["seeds"] = GetJson(R"({"value":[{"imageIndex":[0,0,0],"target":"1"},{"imageIndex":[1,1,1],"target":"2"}]})")["value"];
            defaults["barriers"] = QJsonArray{};
        } else if (operation == "Merge") defaults["parts"] = QJsonArray{};
        panel->AttachAction(operation, defaults, [panel, feature, complete, operation](auto id, const auto& p) {
            const auto catalog = feature->GetPartSetSnapshot();
            if (!catalog) throw std::invalid_argument("需要有效零件目录");
            PartEditRequest request;
            request.expectedLabelMap = GetText(p, "expectedLabelMap") == "current" ? feature->GetState().labelMap : GetRef(p["expectedLabelMap"]);
            request.expectedCatalogRevision = GetText(p, "expectedCatalogRevision") == "current" ? catalog->catalogRevision : GetId(p["expectedCatalogRevision"]);
            if (operation != "Undo" && operation != "Redo") {
                request.scope.editRoi = GetSelectedRoi(*panel->GetSession(), p["editRoi"], feature->GetState().sourceRevision);
                request.scope.protectionRoi = GetSelectedRoi(*panel->GetSession(), p["protectionRoi"], feature->GetState().sourceRevision);
                request.scope.protectedParts = GetParts(p["protectedParts"], *catalog);
            }
            if (operation == "Paint" || operation == "Erase") {
                PartBrushEdit edit; edit.target = GetPart(p["target"], *catalog); edit.isErase = operation == "Erase";
                edit.radiusMM = GetNumber(p, "radiusMM");
                for (const auto point : p["sourcePointsMM"].toArray()) edit.sourcePoints.push_back(GetArray<double, 3>(point));
                if (!p["slice"].isNull()) {
                    const auto slice = p["slice"].toObject();
                    edit.slice = PartBrushPlane{GetArray<double, 3>(slice["origin"]), GetArray<double, 3>(slice["normal"]), GetNumber(slice, "thicknessMM")};
                }
                edit.overwriteParts = GetParts(p["overwriteParts"], *catalog); edit.isBackgroundAllowed = GetBool(p, "isBackgroundAllowed");
                request.operation = edit;
            } else if (operation == "Fill") request.operation = PartFillEdit{GetPart(p["target"], *catalog), GetArray<int, 3>(p["seed"])};
            else if (operation == "Island") request.operation = PartIslandEdit{GetPart(p["target"], *catalog), GetId(p["minIslandVoxels"])};
            else if (operation == "Grow") {
                PartGrowEdit edit; edit.target = GetPart(p["target"], *catalog);
                for (const auto seed : p["seeds"].toArray()) edit.seeds.push_back(GetArray<int, 3>(seed));
                edit.minimum = GetNumber(p, "minimum"); edit.maximum = GetNumber(p, "maximum");
                edit.overwriteParts = GetParts(p["overwriteParts"], *catalog); edit.isBackgroundAllowed = GetBool(p, "isBackgroundAllowed");
                request.operation = edit;
            } else if (operation == "Split") {
                PartSplitEdit edit; edit.target = GetPart(p["target"], *catalog);
                for (const auto seed : p["seeds"].toArray()) {
                    const auto value = seed.toObject(); const auto target = GetId(value["target"]);
                    if (target > std::numeric_limits<std::uint32_t>::max()) throw std::invalid_argument("拆分目标编号越界");
                    edit.seeds.push_back({GetArray<int, 3>(value["imageIndex"]), static_cast<std::uint32_t>(target)});
                }
                for (const auto barrier : p["barriers"].toArray()) {
                    const auto value = barrier.toObject(); const auto axis = GetNumber(value, "axis");
                    if (axis < 0 || axis > 2 || std::trunc(axis) != axis) throw std::invalid_argument("屏障轴必须为 0、1 或 2");
                    edit.barriers.push_back({GetArray<int, 3>(value["imageIndex"]), static_cast<std::uint8_t>(axis)});
                }
                request.operation = edit;
            } else if (operation == "Merge") request.operation = PartMergeEdit{GetParts(p["parts"], *catalog)};
            else if (operation == "Remove") request.operation = PartRemoveEdit{GetPart(p["target"], *catalog)};
            else request.operation = PartHistoryEdit{operation == "Redo"};
            panel->GetContext().records.SetAdmission(id, {{"expectedLabelMap", GetRefText(request.expectedLabelMap)},
                {"expectedCatalogRevision", QString::number(request.expectedCatalogRevision)}});
            QJsonArray targets;
            std::visit([&](const auto& edit) {
                using Edit = std::decay_t<decltype(edit)>;
                if constexpr (std::is_same_v<Edit, PartMergeEdit>) for (const auto& part : edit.parts) targets.append(GetPartRef(part));
                else if constexpr (!std::is_same_v<Edit, PartHistoryEdit>) targets.append(GetPartRef(edit.target));
            }, request.operation);
            const auto admission = feature->SendEditRequest(std::move(request), [complete, id](auto result) { complete(id, result); });
            if (admission.status == PartAdmissionStatus::Accepted && !targets.isEmpty())
                panel->GetContext().workflow.partEditContext = {{"source", GetRefText(catalog->sourceRevision)},
                    {"targets", targets}, {"status", "正在计算"}, {"operation", operation}};
            else if (admission.status == PartAdmissionStatus::Accepted)
                panel->GetContext().workflow.partEditContext["status"] = "正在计算";
            panel->SetAdmission(id, admission.status == PartAdmissionStatus::Accepted,
                {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
        }, TestPolicy::Compute, true);
    }
    for (const bool commit : {true, false}) panel->AttachAction(commit ? "Commit" : "Discard", {{"previewId", "current"}},
        [panel, feature, complete, commit, commitBefore, commitOperation](auto id, const auto& p) {
            const auto preview = feature->GetEditPreview();
            const auto previewId = GetText(p, "previewId") == "current" ? (preview ? preview->previewId : 0) : GetId(p["previewId"]);
            if (commit) {
                // 提交成功后才可判定新零件；先冻结当前目录成员与本轮操作名。
                commitBefore->clear();
                if (const auto current = feature->GetPartSetSnapshot())
                    for (const auto& part : current->parts) commitBefore->insert(GetPartStableKey(part.binding));
                *commitOperation = panel->GetContext().workflow.partEditContext["operation"].toString();
                const auto admission = feature->SetEditCommit(previewId, [complete, id](auto result) { complete(id, result); });
                panel->SetAdmission(id, admission.status == PartAdmissionStatus::Accepted,
                    {{"status", static_cast<int>(admission.status)}, {"previewId", QString::number(previewId)}});
            } else {
                const auto result = feature->ClearEditPreview(previewId);
                panel->SetComplete(id, result.status == PartMutationStatus::Succeeded ? "Discarded" : "Failed", {{"status", static_cast<int>(result.status)}});
                if (result.status == PartMutationStatus::Succeeded) {
                    panel->GetContext().workflow.partEditContext["status"] = "候选已丢弃";
                    panel->GetContext().workflow.partEditContext.remove("candidateTargets");
                }
                panel->Observe();
                if (const auto catalog = feature->GetPartSetSnapshot()) {
                    const auto editing = GetEditingParts(panel->GetContext().workflow.partEditContext, *catalog);
                    for (const auto value : editing)
                        if (panel->SelectPartTarget(value.toObject()["binding"].toObject())) break;
                }
            }
        });
}
}
