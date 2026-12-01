// 测试用途：通过对齐页面测试参考导入、方案保存、求解、结果应用与归档恢复。
#include "ModuleFactories.h"
#include "Support/ParameterEditor.h"
#include "Support/RoiSelection.h"
#include "AlignmentInput.h"
#include "Host/MetrologyAlignmentHostFeature.h"
#include <QPointer>
#include <QFileInfo>
#include <algorithm>
namespace Manual {
namespace {
QJsonObject ResolveAlignmentRecipe(const QJsonValue& recipe, const ReferenceInput& reference)
{
    if (recipe.isNull() || recipe.isUndefined()) return reference.document.value("recipe").toObject();
    if (!recipe.isObject()) throw std::invalid_argument("对齐方案必须为对象");
    return recipe.toObject();
}
}
ModulePanel* CreateAlignmentTest(TestContext context, std::shared_ptr<MetrologyAlignmentHostFeature> feature,
    std::shared_ptr<ReferenceDataSource> dataSource, QWidget* parent)
{
    auto* panel = new ModulePanel(context, "Alignment", parent);
    struct ReferenceRead { std::uint64_t requestId = 0; };
    struct State { std::optional<ReferenceInput> reference; DataRevisionRef recipe; DataRevisionRef result; QJsonObject savedParameters,startParameters; bool isReviewed = false; std::shared_ptr<ReferenceRead> referenceRead; };
    auto state = std::make_shared<State>();
    const auto requireReferenceIdle = [panel, state] {
        if (panel->property("readTasksBusy").toBool() || state->referenceRead)
            throw std::runtime_error("请等待当前读取任务完成或取消后重试");
    };
    const auto sendReference = [panel, state, feature](std::uint64_t id, AlignmentRequest request, auto finish) {
        struct Dispatch {
            bool isAdmitted = false;
            std::optional<AlignmentResult> inlineResult;
        };
        auto read = std::make_shared<ReferenceRead>();
        auto dispatch = std::make_shared<Dispatch>();
        state->referenceRead = read;
        const auto clearRead = [state, read] {
            if (state->referenceRead == read) state->referenceRead.reset();
        };
        const auto deliver = [state, read, finish = std::move(finish), clearRead](const AlignmentResult& result) {
            finish(state->referenceRead == read && read->requestId == result.requestId, clearRead, result);
        };
        const auto onComplete = [dispatch, deliver](AlignmentResult result) {
            if (dispatch->isAdmitted) deliver(result);
            else dispatch->inlineResult = std::move(result);
        };
        AlignmentAdmission admission;
        try {
            // One-shot test injection for the host's inline terminal callback contract.
            const auto probe = panel->property("alignmentInlineReferenceCompletion");
            if (probe.isValid()) {
                panel->setProperty("alignmentInlineReferenceCompletion", QVariant{});
                AlignmentResult result;
                result.requestId = 1;
                result.status = static_cast<AlignmentStatus>(probe.toInt());
                onComplete(std::move(result));
                admission = {AlignmentAdmissionStatus::Accepted, 1};
            } else {
                admission = feature->SendRequest(std::move(request), onComplete);
            }
        } catch (...) {
            clearRead();
            throw;
        }
        const bool accepted = admission.status == AlignmentAdmissionStatus::Accepted;
        if (accepted) read->requestId = admission.requestId;
        else clearRead();
        panel->SetAdmission(id, accepted,
            {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
        dispatch->isAdmitted = accepted;
        if (accepted && dispatch->inlineResult) deliver(*dispatch->inlineResult);
    };
    for (const auto& method : std::vector<std::pair<QString, AlignmentMethod>>{
        {"SequentialPlanes", AlignmentMethod::SequentialPlanes}, {"PlaneTwoHoles", AlignmentMethod::PlaneTwoHoles},
        {"Rps", AlignmentMethod::Rps}, {"ConstrainedBestFit", AlignmentMethod::ConstrainedBestFit}}) {
        panel->AttachAction("Export" + method.first + "Template", {{"outputPath", ""}, {"reference", GetReferenceTemplate(method.second)}},
            [panel](auto id, const auto& p) {
                ExportJson(GetText(p, "outputPath"), p["reference"].toObject());
                panel->SetComplete(id, "TemplateExported", {{"requiresInput", true}});
            }, TestPolicy::Read);
    }
    panel->AttachAction("ImportReference", {{"filePath", ""}, {"source", "current"}, {"mesh", "surface"}},
        [panel, dataSource, state, feature, requireReferenceIdle, sendReference](auto id, const auto& p) {
            requireReferenceIdle();
            const auto session = panel->GetSession();
            const auto descriptor = session->GetImageDescriptor();
            if (!descriptor) throw std::invalid_argument("需要源输入");
            const auto source = GetText(p, "source") == "current" ? descriptor->dataRevision : GetRef(p["source"]);
            // 本测试流程激活到当前主输入；历史体先经 Data.Select 显式切换。
            if (source != descriptor->dataRevision) throw std::invalid_argument("请先在“数据输入 → 选择当前输入”中选择参考源体");
            const auto surface = panel->GetContext().workflow.GetMeasurementSurface();
            const auto mesh = GetText(p, "mesh") == "surface" ? (surface ? surface->mesh : DataRevisionRef{}) : GetRef(p["mesh"]);
            if (GetText(p, "mesh") == "surface" && (!surface || surface->source != source))
                throw std::invalid_argument("已生成表面不属于选定源数据版本");
            const auto path = GetText(p, "filePath");
            if (path.isEmpty()) throw std::invalid_argument("请先选择参考文件");
            const auto suffix = QFileInfo(path).suffix().toLower();
            // 明确拒绝 VTP 等其它格式，避免被当成 JSON 解析后只报“JSON 对象无效”。
            if (suffix != QLatin1String("stl") && suffix != QLatin1String("json"))
                throw std::invalid_argument("参考文件只支持 STL 网格或 JSON 参考文档；VTP 等格式请先转换为 STL。");
            if (suffix == QLatin1String("stl")) {
                const auto frame = dataSource->GetMeshCoordinateFrame(mesh);
                const auto spacing = *std::min_element(descriptor->spacing.begin(), descriptor->spacing.end());
                const QString targetFrame = "nominal-frame";
                AlignmentRequest request;
                request.action = AlignmentAction::ImportReference;
                request.reference = AlignmentReferenceRequest{QFileInfo(path).absoluteFilePath().toUtf8().toStdString(),
                    targetFrame.toStdString(), frame.toStdString(), AlignmentUnit::Millimeter, AlignmentUnit::Millimeter};
                sendReference(id, std::move(request),
                    [owner = QPointer<ModulePanel>(panel), state, feature, dataSource, id, source, mesh,
                     spacing, targetFrame, session, usesActiveMesh = GetText(p, "mesh") == "surface"]
                    (bool current, auto clearRead, const AlignmentResult& result) {
                        if (!owner) return;
                        if (!current) {
                            owner->SetComplete(id, "Stale", GetAlignmentResult(result));
                            return;
                        }
                        if (result.status != AlignmentStatus::FullyDetermined
                            || !GetDataRevisionRefValid(result.referenceMesh)) {
                            clearRead();
                            owner->SetComplete(id, result.status == AlignmentStatus::Cancelled ? "Cancelled" : "Failed",
                                GetAlignmentResult(result));
                            return;
                        }
                        try {
                            const auto descriptor = owner->GetSession()->GetImageDescriptor();
                            if (!descriptor || descriptor->dataRevision != source)
                                throw std::invalid_argument("导入 STL 时源输入已改变");
                            const auto metadata = feature->GetReference(result.referenceMesh);
                            if (!metadata) throw std::runtime_error("STL 参考元数据不可读");
                            auto prepared = std::make_shared<std::optional<ReferenceInput>>();
                            ReadTaskConfig config;
                            config.onFinished = clearRead;
                            owner->StartReadTask(id, "ReferencePublished",
                                [prepared, work = dataSource->CreateMeshReferenceTask(source, mesh,
                                    result.referenceMesh, targetFrame, spacing), metadata = *metadata](const ReadTaskContext& context) {
                                    prepared->emplace(work(context));
                                    const auto& reference = **prepared;
                                    return QJsonObject{{"input", GetInputJson(GetAlignmentInput(reference))},
                                        {"recipe", reference.document["recipe"]},
                                        {"initialPose", reference.document["initialPose"]},
                                        {"validAreaRatio", reference.document["validAreaRatio"]},
                                        {"nominal", GetRefText(reference.nominal)}, {"evidenceKind", "stl-reference"},
                                        {"sha256", QString::fromStdString(metadata.sha256)},
                                        {"points", QString::number(metadata.pointCount)},
                                        {"triangles", QString::number(metadata.triangleCount)}};
                                },
                                [owner, session, state, prepared, dataSource, id, request = result.requestId,
                                 usesActiveMesh, read = state->referenceRead, clearRead] {
                                    if (state->referenceRead != read || !owner || owner->GetSession() != session || owner->GetContext().workflow.GetIsClosing())
                                        throw std::runtime_error("Alignment reference session changed.");
                                    const auto current = session->GetImageDescriptor();
                                    const auto surface = owner->GetContext().workflow.GetMeasurementSurface();
                                    const auto record = owner->GetContext().records.GetRecord(id);
                                    const auto& reference = **prepared;
                                    if (!current || current->dataRevision != reference.source ||
                                        (usesActiveMesh && (!surface || surface->source != reference.source || surface->mesh != reference.mesh)) ||
                                        record["isTerminal"].toBool() ||
                                        record["admission"].toObject()["requestId"].toString() != QString::number(request) ||
                                        !dataSource->GetMeshReferenceCurrent(reference))
                                        throw std::runtime_error("Alignment reference inputs changed.");
                                    state->reference = std::move(**prepared);
                                    state->recipe = {}; state->result = {}; state->savedParameters = {};
                                    state->startParameters = {}; state->isReviewed = false;
                                    clearRead();
                                }, std::move(config));
                        } catch (const std::exception& error) {
                            clearRead();
                            owner->SetComplete(id, "Failed", {{"message", QString::fromUtf8(error.what())}});
                        }
                    });
                return;
            }
            auto reference = dataSource->LoadReference(path, source, mesh);
            state->reference = std::move(reference);
            state->recipe = {}; state->result = {}; state->savedParameters={};state->startParameters={};state->isReviewed = false;
            panel->SetComplete(id, "ReferencePublished", {{"input", GetInputJson(GetAlignmentInput(*state->reference))},
                {"recipe", state->reference->document["recipe"]},
                {"nominal", GetRefText(state->reference->nominal)}, {"evidenceKind", state->reference->document["evidenceKind"]},
                {"provenance", state->reference->document["provenance"]}, {"validationRoute", "trusted-input + public-feature"}});
        }, TestPolicy::Change, true);
    const auto complete = [owner = QPointer<ModulePanel>(panel), state, feature](std::uint64_t id, AlignmentResult result) {
        if (!owner) return;
        const auto action = owner->GetContext().records.GetRecord(id)["action"].toString();
        if (result.status == AlignmentStatus::FullyDetermined && (action == "SaveRecipe" || action == "Restore")) {
            // 公开 Restore 恢复的是方案，必须重新求解，不能继续显示上一次结果为本方案结果。
            state->result = {}; state->isReviewed = false;
        }
        if (GetDataRevisionRefValid(result.recipe)) state->recipe = result.recipe;
        if (GetDataRevisionRefValid(result.result)) {
            if (state->result != result.result) state->isReviewed = false;
            state->result = result.result;
        }
        auto summary = GetAlignmentResult(result);
        if (const auto archive = feature->GetArchive(result.result)) summary["sourceToTarget"] = GetValues(archive->sourceToTarget);
        const auto status = result.status == AlignmentStatus::FullyDetermined ? "FullyDetermined"
            : result.status == AlignmentStatus::Cancelled ? "Cancelled"
            : result.status == AlignmentStatus::Underconstrained ? "Underconstrained"
            : result.status == AlignmentStatus::Degenerate ? "Degenerate"
            : result.status == AlignmentStatus::Conflicting ? "Conflicting"
            : result.status == AlignmentStatus::NotConverged ? "NotConverged"
            : result.status == AlignmentStatus::Stale ? "Stale" : "Failed";
        owner->SetComplete(id, status, summary);
    };
    panel->AttachAction("ImportNominalMesh", GetJson(R"({"filePath":"","frameId":"nominal-frame","coordinateFrame":"RAS","fileUnit":"Millimeter","unit":"Millimeter"})"),
        [state, complete, requireReferenceIdle, sendReference](auto id, const auto& p) {
            requireReferenceIdle();
            if (!state->reference) throw std::invalid_argument("先导入参考方案，再导入其名义网格");
            AlignmentReferenceRequest reference; reference.filePath = GetText(p, "filePath").toUtf8().toStdString();
            reference.frameId = GetText(p, "frameId").toStdString(); reference.coordinateFrame = GetText(p, "coordinateFrame").toStdString();
            const auto unit = [&](const char* key) { return GetEnum<AlignmentUnit>(p, key, {{"ModelUnit", AlignmentUnit::ModelUnit}, {"Millimeter", AlignmentUnit::Millimeter}, {"Meter", AlignmentUnit::Meter}}); };
            reference.fileUnit = unit("fileUnit"); reference.unit = unit("unit");
            if (reference.unit != GetAlignmentInput(*state->reference).unit || reference.coordinateFrame != state->reference->coordinateFrame.toStdString())
                throw std::invalid_argument("名义网格与参考方案的单位/坐标约定不一致");
            AlignmentRequest request; request.action = AlignmentAction::ImportReference; request.reference = reference;
            sendReference(id, std::move(request), [state, complete, id](bool current, auto clearRead, AlignmentResult result) {
                if (!current) {
                    result.status = AlignmentStatus::Stale;
                } else {
                    clearRead();
                    if (result.status == AlignmentStatus::FullyDetermined && GetDataRevisionRefValid(result.referenceMesh)) {
                        state->reference->nominal = result.referenceMesh; state->recipe = {}; state->result = {};state->savedParameters={};state->startParameters={}; state->isReviewed = false;
                    }
                }
                complete(id, result);
            });
        }, TestPolicy::Change, true);
    panel->AttachAction("SaveRecipe", {{"recipe", QJsonValue()},{"inputRoi",""}}, [panel, state, feature, complete](auto id, const auto& p) {
        if (!state->reference) throw std::invalid_argument("请先导入参考文件");
        const auto json = ResolveAlignmentRecipe(p.value("recipe"), *state->reference);
        AlignmentRequest request; request.action = AlignmentAction::SaveRecipe;
        request.recipe = GetRecipe(json, state->reference->mesh, state->reference->nominal);
        const QJsonObject normalized{{"recipe", GetRecipeJson(*request.recipe)}, {"inputRoi", p.value("inputRoi").toString()}};
        const auto input=GetAlignmentInput(*state->reference);
        if (const auto roi=GetSelectedRoi(*panel->GetSession(),p["inputRoi"],input.source)) {
            for(auto& geometry:request.recipe->geometries)SetRegionRoi(geometry.region,*roi,input.mesh);
            if(request.recipe->surfaceFit) {
                if(!request.recipe->surfaceFit->sourceRegion)request.recipe->surfaceFit->sourceRegion=AlignmentRegion{};
                SetRegionRoi(*request.recipe->surfaceFit->sourceRegion,*roi,input.mesh);
            }
            if(!request.recipe->fitPairs.empty()) {
                const auto vertices=panel->GetContext().workflow.getRoiVertices(*roi,input.source,input.mesh);
                auto& pairs=request.recipe->fitPairs;
                pairs.erase(std::remove_if(pairs.begin(),pairs.end(),[&](const auto& pair){
                    return !std::binary_search(vertices.begin(),vertices.end(),pair.vertexId);
                }),pairs.end());
                if(pairs.empty() && !request.recipe->surfaceFit)throw std::invalid_argument("区域内没有配准对应点");
            }
            panel->GetContext().records.SetAdmission(id,{{"inputRoi",GetRefText(*roi)}});
        }
        if (request.recipe->unit != GetAlignmentInput(*state->reference).unit) throw std::invalid_argument("配方与参考单位不一致");
        panel->GetContext().records.SetAdmission(id, {{"resolvedRecipe", GetRecipeJson(*request.recipe)}});
        const auto admission = feature->SendRequest(std::move(request), [complete, id,state,normalized](auto result) {if(result.status==AlignmentStatus::FullyDetermined)state->savedParameters=normalized; complete(id, result); });
        panel->SetAdmission(id, admission.status == AlignmentAdmissionStatus::Accepted,
            {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
    });
    panel->AttachAction("Start", {{"initialPoses", QJsonArray{QJsonValue(GetValues(alignmentIdentity))}}},
        [panel, feature, state, complete](auto id, const auto& p) {
            if (!state->reference || !GetDataRevisionRefValid(state->recipe)) throw std::invalid_argument("需要已保存配方和有效输入");
            AlignmentRequest request; request.action = AlignmentAction::Start; request.recipeRef = state->recipe;
            request.input = GetAlignmentInput(*state->reference); request.isActivationRequested = false;
            const auto initialPoses = p.value("initialPoses").toArray();
            if (initialPoses.isEmpty()) throw std::invalid_argument("需要至少一个初始姿态矩阵");
            request.initialPoses.clear();
            QJsonArray poses;
            for (const auto pose : initialPoses) {
                request.initialPoses.push_back(GetAffineMatrix(pose, true));
                poses.append(GetValues(request.initialPoses.back()));
            }
            const QJsonObject normalized{{"initialPoses", poses}};
            const auto admission = feature->SendRequest(std::move(request), [complete, id,state,normalized](auto result) {if(result.status==AlignmentStatus::FullyDetermined)state->startParameters=normalized; complete(id, result); });
            panel->SetAdmission(id, admission.status == AlignmentAdmissionStatus::Accepted,
                {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
        }, TestPolicy::Compute, true);
    for (const auto& action : std::vector<std::pair<QString, AlignmentAction>>{{"Cancel", AlignmentAction::Cancel},
        {"Activate", AlignmentAction::Activate}, {"Deactivate", AlignmentAction::Deactivate}, {"Visibility", AlignmentAction::SetVisibility}}) {
        QJsonObject defaults;
        if (action.second == AlignmentAction::Cancel) defaults["targetRequestId"] = "0";
        if (action.second == AlignmentAction::Activate) defaults["result"] = "current";
        if (action.second == AlignmentAction::SetVisibility) defaults["isVisible"] = true;
        panel->AttachAction(action.first, defaults, [panel, feature, state, complete, action](auto id, const auto& p) {
            AlignmentRequest request; request.action = action.second;
            if (request.action == AlignmentAction::Cancel) {
                request.targetRequestId = GetId(p["targetRequestId"]);
                if (panel->property("readTasksBusy").toBool() && state->referenceRead
                    && (!request.targetRequestId || request.targetRequestId == state->referenceRead->requestId)) {
                    const bool cancelled = panel->CancelReadTasks() != 0;
                    panel->SetComplete(id, cancelled ? "Cancelled" : "Rejected",
                        {{"targetRequestId", QString::number(request.targetRequestId)}});
                    return;
                }
            }
            if (request.action == AlignmentAction::Activate) request.resultRef = GetText(p, "result") == "current" ? state->result : GetRef(p["result"]);
            if (request.action == AlignmentAction::Deactivate) {
                const auto active = feature->GetArchive(feature->GetState().activeResult);
                if (active) request.input = active->input;
                else if (state->reference) request.input = GetAlignmentInput(*state->reference);
                else throw std::invalid_argument("没有可停用的对齐结果输入");
            }
            if (request.action == AlignmentAction::SetVisibility) request.isVisible = GetBool(p, "isVisible");
            const auto admission = feature->SendRequest(std::move(request), [complete, id](auto result) { complete(id, result); });
            panel->SetAdmission(id, admission.status == AlignmentAdmissionStatus::Accepted,
                {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
        }, action.second == AlignmentAction::Cancel ? TestPolicy::Stop : TestPolicy::Change);
    }
    panel->AttachAction("ExportArchive", {{"outputPath", ""}, {"result", "current"}}, [panel, feature, state](auto id, const auto& p) {
        const auto result = GetText(p, "result") == "current" ? state->result : GetRef(p["result"]);
        const auto archive = feature->GetArchive(result);
        if (!archive) throw std::invalid_argument("归档不存在");
        const QJsonObject json{{"schemaVersion", static_cast<int>(archive->schemaVersion)},
            {"algorithmVersion", QString::fromStdString(archive->algorithmVersion)}, {"recipe", GetRecipeJson(archive->recipe)},
            {"input", GetInputJson(archive->input)}, {"sourceToTarget", GetValues(archive->sourceToTarget)}};
        ExportJson(GetText(p, "outputPath"), json);
        panel->SetComplete(id, "ArchiveExported", json);
    }, TestPolicy::Read);
    panel->AttachAction("Restore", {{"archivePath", ""}}, [panel, state, feature, complete](auto id, const auto& p) {
        if (!state->reference) throw std::invalid_argument("恢复归档前必须导入本次映射参考");
        const auto json = LoadJson(GetText(p, "archivePath"));
        AlignmentArchive archive;
        if (GetNumber(json, "schemaVersion") != archive.schemaVersion ||
            GetText(json, "algorithmVersion").toStdString() != archive.algorithmVersion)
            throw std::invalid_argument("归档版本不支持");
        archive.recipe = GetRecipe(json["recipe"].toObject(), {}, state->reference->nominal);
        archive.sourceToTarget = GetAffineMatrix(json["sourceToTarget"], true);
        AlignmentRequest request; request.action = AlignmentAction::Restore; request.archive = archive;
        request.input = GetAlignmentInput(*state->reference); request.restoredNominal = state->reference->nominal;
        const auto admission = feature->SendRequest(std::move(request), [complete, id](auto result) { complete(id, result); });
        panel->SetAdmission(id, admission.status == AlignmentAdmissionStatus::Accepted,
            {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
    });
    panel->AttachAction("Result", {{"result", "current"}}, [panel, feature, state](auto id, const auto& p) {
        const auto ref = GetText(p, "result") == "current" ? state->result : GetRef(p["result"]);
        const auto result = feature->GetResult(ref);
        const auto archive = feature->GetArchive(ref);
        if (!result) throw std::invalid_argument("结果不存在");
        if (ref == state->result) state->isReviewed = true;
        QJsonArray residuals, geometries;
        for (const auto& r : result->residuals) residuals.append(QJsonObject{{"id", QString::fromStdString(r.id)},
            {"value", r.value}, {"tolerance", r.tolerance}, {"kind", static_cast<int>(r.kind)}, {"isUsed", r.isUsed}});
        for (const auto& g : result->geometries) geometries.append(QJsonObject{{"id", QString::fromStdString(g.id)},
            {"kind", static_cast<int>(g.kind)}, {"sourceCenter", GetValues(g.sourceCenter)}, {"sourceDirection", GetValues(g.sourceDirection)},
            {"radius", g.radius}, {"fitRms", g.fitRms}, {"fitMax", g.fitMax}, {"sampleCount", QString::number(g.sampleCount)}});
        panel->SetComplete(id, "Observed", {{"result", GetRefText(ref)}, {"isCurrent", result->isCurrent}, {"residuals", residuals}, {"geometries", geometries},
            {"sourceToTarget", archive ? QJsonValue(GetValues(archive->sourceToTarget)) : QJsonValue()}});
    }, TestPolicy::Read);
    panel->onObserve = [panel, feature, state] {
        const auto current = feature->GetState();
        const auto input = panel->GetSession()->GetImageDescriptor();
        DataRevisionRef desiredSource,desiredMesh;
        try {const auto target=panel->GetActionParameters("ImportReference");desiredSource=target["source"]=="current" && input?input->dataRevision:GetRef(target["source"]);
            const auto surface=panel->GetContext().workflow.GetMeasurementSurface();desiredMesh=target["mesh"]=="surface" ? surface?surface->mesh:DataRevisionRef{} : GetRef(target["mesh"]);
        }catch(const std::exception&){}
        const bool referenceCurrent = input && state->reference && state->reference->source==desiredSource && state->reference->mesh==desiredMesh && desiredSource==input->dataRevision;
        bool recipeChanged=false,poseChanged=false;
        if (referenceCurrent) try {
            const auto draft = panel->GetActionParameters("SaveRecipe");
            const auto json = ResolveAlignmentRecipe(draft.value("recipe"), *state->reference);
            const auto recipe = GetRecipe(json, state->reference->mesh, state->reference->nominal);
            recipeChanged = !state->savedParameters.isEmpty()
                && QJsonObject{{"recipe", GetRecipeJson(recipe)}, {"inputRoi", draft.value("inputRoi").toString()}}
                    != state->savedParameters;
            QJsonArray poses;
            for (const auto pose : panel->GetActionParameters("Start")["initialPoses"].toArray())
                poses.append(GetValues(GetAffineMatrix(pose, true)));
            poseChanged = !state->startParameters.isEmpty()
                && QJsonObject{{"initialPoses", poses}} != state->startParameters;
        } catch (const std::exception&) { recipeChanged = true; }
        ParameterChoices results;
        const auto graph = panel->GetContext().workflow.getPublishedGraph ? panel->GetContext().workflow.getPublishedGraph() : QJsonObject();
        for (const auto value : graph["nodes"].toArray()) {
            const auto node = value.toObject();
            if (node["producer"] != "metrology-alignment") continue;
            const auto ref = GetRef(node["ref"]);
            if (feature->GetResult(ref)) results.append({GetRefText(ref),"对齐结果 · #" + node["order"].toString()});
        }
        QJsonObject selectedResults;
        for (const auto* action : {"Result","Activate","ExportArchive","InspectSection","InspectGeometry","EvaluateSurface","ApplyModelPose","SetSceneDisplay","ExportReport"})
            if (auto* form = panel->GetParameterEditor(action))
                if (auto* field = form->GetField("result")) {
                    field->SetReferenceChoices(results);
                    // 报告也可以仅包含独立体素体积等结果；完整请求由报告入口校验。
                    if (QString(action) == "ExportReport") continue;
                    const auto chosen = field->GetValue();
                    try { selectedResults[action] = feature->GetResult(chosen == "current" ? state->result : GetRef(chosen)).has_value(); }
                    catch (const std::invalid_argument&) { selectedResults[action] = false; }
                }
        const auto choice = panel->GetParameterEditor("Activate")->GetField("result")->GetValue();
        DataRevisionRef selectedRef;
        try { selectedRef = choice == "current" ? state->result : GetRef(choice); } catch (const std::invalid_argument&) {}
        const auto result = feature->GetResult(selectedRef);
        const bool active = current.isCurrent && GetDataRevisionRefValid(current.activeResult);
        const bool displayAvailable = active && (!current.isOverlayVisible || current.isDisplayReady);
        panel->GetParameterEditor("Visibility")->GetField("isVisible")->SetAppliedBoolean(displayAvailable ? QJsonValue(current.isOverlayVisible) : QJsonValue(), GetRefText(current.activeResult),
            displayAvailable ? QString() : active ? "叠加未就绪，请重新应用结果" : "请先应用当前对齐结果");
        panel->SetState({{"isBusy", current.isBusy || panel->property("readTasksBusy").toBool()}, {"isCurrent", current.isCurrent}, {"isDisplayReady", current.isDisplayReady},
            {"isOverlayVisible", current.isOverlayVisible},
            {"hasReference", state->reference.has_value()}, {"isReferenceCurrent", referenceCurrent},
            {"nominal", state->reference ? GetRefText(state->reference->nominal) : QString()},
            {"hasRecipe", GetDataRevisionRefValid(state->recipe) && referenceCurrent}, {"hasResult", GetDataRevisionRefValid(state->result) && referenceCurrent},
            {"recipeParametersChanged",recipeChanged},{"poseParametersChanged",poseChanged},{"targetSource",GetDataRevisionRefValid(desiredSource)?GetRefText(desiredSource):QString()},{"targetMesh",GetDataRevisionRefValid(desiredMesh)?GetRefText(desiredMesh):QString()},
            {"hasReadableResult", !results.isEmpty()},
            {"selectedResults", selectedResults},
            {"isResultCurrent", result && result->isCurrent}, {"isReviewed", state->isReviewed},
            {"isApplied", active},
            {"lastStatus", static_cast<int>(current.lastStatus)}, {"activeResult", GetRefText(current.activeResult)},
            {"savedRecipe", GetRefText(state->recipe)}, {"lastResult", GetRefText(state->result)}});
    };
    AttachInspectionActions(panel, feature, [state] { return state->result; });
    panel->onStop = [panel] { panel->SendAction("Cancel", {{"targetRequestId", "0"}}); };
    return panel;
}
}
