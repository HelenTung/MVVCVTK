// 测试用途：通过数据页面测试体数据加载、精确输入选择、导出、标签读取和掩码准备。
#include "ModuleFactories.h"
#include "Support/ReferenceDataSource.h"
#include "Support/ParameterEditor.h"
#include <QFileInfo>
#include <array>
#include <QElapsedTimer>
#include <chrono>
#include <cmath>
#include <limits>
#if defined(MANUAL_ROI)
#include "Host/RoiEditingHostFeature.h"
#endif
#include "../../../Host/FeatureInput.h"
namespace Manual {
ModulePanel* CreateDataTest(TestContext context, std::shared_ptr<ReferenceDataSource> reference, QWidget* parent,
    std::shared_ptr<RoiEditingHostFeature> editor)
{
    auto* panel = new ModulePanel(context, "Data", parent);
    struct Activation { std::uint64_t event=0,binding=0; DataRevisionRef target,acceptedBeforeLoad; };
    auto activation=std::make_shared<Activation>();
#if defined(MANUAL_ROI)
    if (!editor) throw std::invalid_argument("数据测试入口缺少组合的 ROI 编辑器");
    panel->AttachAction("EditRoiBox",{{"matrix",GetValues(roiIdentityMatrix)}},[panel,editor](auto id,const auto& p){
        const auto source=panel->GetSession()->GetImageDescriptor();if(!source)throw std::runtime_error("source unavailable");
        RoiRequest draft;draft.definition.source=source->dataRevision;draft.metadata.name="comparison-half-box";
        RoiNode box;box.primitive.localToSource=GetAffineMatrix(p["matrix"]);draft.definition.nodes.push_back(box);
        const auto catalog=panel->GetSession()->GetRoiDescriptors(true);draft.expectedCatalogRevision=catalog.empty()?0:catalog.front().catalogRevision;
        RoiEditingRequest begin;begin.action=RoiEditingAction::Begin;begin.draft=draft;
        const auto first=editor->SendRequest(begin);
        if(first.error!=RoiError::None)throw std::runtime_error("ROI Begin failed");
        const bool hadDraft=editor->GetState().hasDraft;
        RoiEditingRequest commit;commit.action=RoiEditingAction::Commit;const auto result=editor->SendRequest(commit);
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"draftBeforeCommit",hadDraft},{"draftAfterCommit",editor->GetState().hasDraft},{"roi",result.roi?GetRefText(result.roi->revision):QString()},{"error",int(result.error)}});
    },TestPolicy::Compute);
#else
    (void)editor;
#endif
    panel->AttachAction("Load", GetJson(R"({"filePath":"","datasetId":"","dimensions":null,"spacingLPS":[1,1,1],"originLPS":[0,0,0],"directionLPS":[1,0,0,0,1,0,0,0,1],"sourceDigest":"","evidenceKind":"unconfigured"})"),
        [panel,activation](auto id, const auto& params) {
            activation->event=id;activation->target={};
            const auto before=panel->GetSession()->GetStateSnapshot();activation->acceptedBeforeLoad=before?before->load.acceptedRevision:DataRevisionRef{};
            const auto input=panel->GetSession()->GetImageDescriptor();activation->binding=input?input->bindingRevision:0;
            FeatureTestOptions options;
            const auto path = GetText(params, "filePath");
            if (!QFileInfo::exists(path)) throw std::invalid_argument("输入文件不存在");
            QString format = GetText(params, "valueType").trimmed().toLower();
            if (format == "float32") format = "float32-le-xfastest";
            else if (format == "uint16") format = "uint16-le-xfastest";
            else if (format == "float16") format = "float16-le-xfastest";
            if (format.isEmpty()) format = "float32-le-xfastest";
            const int valueBytes = format.startsWith("uint16") || format.startsWith("float16") ? 2 : 4;
            options.inputPath = path.toUtf8().toStdString();
            options.hasDimensions = true;
            options.dimensions = GetInputDimensions(path,params["dimensions"],valueBytes);
            options.spacing = GetArray<double, 3>(params["spacingLPS"]);
            options.origin = GetArray<double, 3>(params["originLPS"]);
            options.direction = GetDirectionMatrix(params["directionLPS"]);
            options.datasetId = GetText(params, "datasetId").toStdString();
            if (options.datasetId.empty()) options.datasetId = QFileInfo(path).completeBaseName().toStdString();
            options.inputDigest = GetText(params, "sourceDigest").toStdString();
            options.inputFrame = "LPS";
            options.inputUnit = "mm";
            options.inputFormat = format.toStdString();
            auto request = GetFeatureLoadRequest(options, false);
            request.metadata.attributes.push_back({"manual.evidence", GetText(params, "evidenceKind").toStdString()});
            panel->SendHost(id, std::move(request));
        }, TestPolicy::Input, true);
    panel->AttachAction("ActivateAccepted", {}, [panel,activation](auto id, const auto&) {
        const auto snapshot = panel->GetSession()->GetStateSnapshot();
        if (!snapshot || !GetDataRevisionRefValid(snapshot->load.acceptedRevision))
            throw std::invalid_argument("没有已接纳的数据可激活");
        HostLoadActivationRequest request;
        request.dataRevision = GetDataRevisionRefValid(activation->target)?activation->target:snapshot->load.acceptedRevision;
        request.expectedBindingRevision = snapshot->load.activeBindingRevision;
        activation->event=id;activation->target=request.dataRevision;
        const auto input=panel->GetSession()->GetImageDescriptor();activation->binding=input?input->bindingRevision:0;
        panel->SendHost(id, std::move(request));
    }, TestPolicy::Input, true);
    panel->AttachAction("Descriptor", {}, [panel](auto id, const auto&) {
        panel->SetComplete(id, "Observed", GetDescriptor(panel->GetSession()->GetImageDescriptor()));
    }, TestPolicy::Read);
    panel->AttachAction("ResultEvidence",{},[panel,reference](auto id,const auto&) {
        panel->SetComplete(id,"Observed",reference->GetResultEvidence());
    },TestPolicy::Read);
    panel->AttachAction("ImageEvidence",{{"revision","current"},{"maskPath",""},{"compareScalars",false}},[panel,reference](auto id,const auto& p) {
        const auto input = panel->GetSession()->GetImageDescriptor();
        if (!input) throw std::invalid_argument("没有当前影像");
        const auto ref = GetText(p,"revision") == "current" ? input->dataRevision : GetRef(p["revision"]);
        panel->SetComplete(id,"Observed",reference->ReadImageEvidence(ref,GetText(p,"maskPath"),GetBool(p,"compareScalars")));
    },TestPolicy::Read);
    panel->AttachAction("Select", {{"revision", ""}, {"expectedBindingRevision", "current"}},
        [panel](auto id, const auto& params) {
            const auto ref = GetRef(params["revision"]);
            if (GetText(params, "expectedBindingRevision") == "current") panel->SetInput(id, ref);
            else {
                HostDataSelectRequest request;
                request.dataRevision = ref;
                request.expectedBindingRevision = GetId(params["expectedBindingRevision"]);
                panel->SendHost(id, std::move(request));
            }
        }, TestPolicy::Input, true);
    panel->AttachAction("ExportData", {{"outputPath", ""}, {"viewId", "primary-3d"}, {"format", "Ply"}},
        [panel](auto id, const auto& params) {
            HostDataExportRequest request;
            request.outputPath = GetText(params, "outputPath").toUtf8().toStdString();
            request.sourceView.viewId = GetText(params, "viewId").toStdString();
            request.format = GetEnum<HostDataExportFormat>(params, "format", {{"Raw", HostDataExportFormat::Raw},
                {"Ply", HostDataExportFormat::Ply}, {"Stl", HostDataExportFormat::Stl}, {"Obj", HostDataExportFormat::Obj}});
            panel->SendHost(id, std::move(request));
        }, TestPolicy::Compute);
    panel->AttachAction("ExportSlices", {{"outputDir", ""}, {"viewId", "slice-top-down"}, {"angleDeg", QJsonValue()}},
        [panel](auto id, const auto& params) {
            HostSliceExportRequest request; request.outputDir = GetText(params, "outputDir").toUtf8().toStdString();
            request.sourceView.viewId = GetText(params, "viewId").toStdString();
            if (!params["angleDeg"].isNull()) request.angleDeg = GetNumber(params, "angleDeg");
            panel->SendHost(id, std::move(request));
        }, TestPolicy::Compute);
    panel->AttachAction("LabelDescriptors", {}, [panel](auto id, const auto&) {
        QJsonArray labels;
        for (const auto& value : panel->GetSession()->GetLabelMapDescriptors())
            labels.append(QJsonObject{{"id", QString::fromStdString(value.id)},
                {"revision", GetRefText(value.dataRevision)}, {"source", GetRefText(value.sourceRevision)},
                {"dims", GetValues(value.dims)}});
        panel->SetComplete(id, "Observed", {{"labels", labels}});
    }, TestPolicy::Read);
    panel->AttachAction("RoiDescriptors", {{"namePrefix", ""}}, [panel](auto id, const auto& params) {
        QJsonArray rois;
        for (const auto& value : panel->GetSession()->GetRoiDescriptors()) {
            if (!QString::fromStdString(value.metadata.name).startsWith(GetText(params, "namePrefix"))) continue;
            rois.append(QJsonObject{{"roi", GetRefText(value.revision)},
                {"source", GetRefText(value.definition.source)},
                {"name", QString::fromStdString(value.metadata.name)}});
        }
        panel->SetComplete(id, "Observed", {{"rois", rois}, {"count", rois.size()}});
    }, TestPolicy::Read);
    panel->AttachAction("ReadWallInputs", {{"labels", ""}, {"mesh", ""}}, [panel, reference](auto id, const auto& params) {
        panel->SetComplete(id, "Observed", reference->ReadWallInputs(GetRef(params["labels"]), GetRef(params["mesh"])));
    }, TestPolicy::Read);
    panel->AttachAction("ReadLabelRegion", GetJson(R"({"id":"","revision":"","offset":[0,0,0],"size":[1,1,1]})"),
        [panel](auto id, const auto& params) {
            LabelMapReadRequest request;
            request.id = GetText(params, "id").toStdString();
            request.expectedRevision = GetRef(params["revision"]);
            request.region = ImageReadRegion{GetArray<std::size_t, 3>(params["offset"]), GetArray<std::size_t, 3>(params["size"])};
            request.maxBytes = 1024 * 1024;
            const auto result = panel->GetSession()->GetLabelMapReadResult(request);
            QByteArray bytes;
            if (result.state && result.state->values) {
                const auto& values = *result.state->values;
                bytes = QByteArray(reinterpret_cast<const char*>(values.data()), static_cast<int>(values.size()));
            }
            panel->SetComplete(id, result.error == LabelMapError::None ? "Succeeded" : "Failed",
                {{"error", static_cast<int>(result.error)}, {"requiredBytes", QString::number(result.requiredBytes)},
                    {"nativeBytesHex", QString::fromLatin1(bytes.toHex())}});
        }, TestPolicy::Read);
    panel->AttachAction("CreateMask", GetJson(R"({"defaultValue":false,"boxValue":true,"indexBoxes":[[0,0,0,0,0,0]],"purpose":"作用区域或保护掩码测试"})"),
        [panel, reference](auto id, const auto& params) {
            const auto descriptor = panel->GetSession()->GetImageDescriptor();
            if (!descriptor) throw std::invalid_argument("未加载掩码源");
            const auto mask = reference->CreateMask(descriptor->dataRevision, params);
            panel->SetComplete(id, "MaskPublished", {{"mask", GetRefText(mask)},
                {"source", GetRefText(descriptor->dataRevision)}, {"validationRoute", "trusted-input"}});
        }, TestPolicy::Compute, true);
    panel->onObserve = [panel,activation] {
        auto* load = panel->GetParameterEditor("Load");
        try {
            const auto path = load->GetField("filePath")->GetValue().toString();
            std::array<int, 3> dims{};
            try { dims = GetInputDimensions(path, QJsonValue(), 4); }
            catch (const std::exception&) { dims = GetInputDimensions(path, QJsonValue(), 2); }
            load->GetField("dimensions")->SetDefaultValue(GetValues(dims));
        }
        catch (const std::exception&) { load->GetField("dimensions")->SetDefaultValue(QJsonArray{0,0,0}); }
        // Comparison exports below read immutable results through the public ports.
        QJsonArray labels;
        for (const auto& label : panel->GetSession()->GetLabelMapDescriptors()) labels.append(QJsonObject{{"id", QString::fromStdString(label.id)}, {"revision", GetRefText(label.dataRevision)}, {"source", GetRefText(label.sourceRevision)}});
        QJsonObject state{{"labels", labels}};
        if (const auto snapshot = panel->GetSession()->GetStateSnapshot()) {
            state["acceptedRevision"] = GetRefText(snapshot->load.acceptedRevision);
            state["activeRevision"] = GetRefText(snapshot->load.activeRevision);
            state["activationPhase"] = static_cast<int>(snapshot->load.status);
            const auto event=panel->GetContext().records.GetRecord(activation->event);
            const bool failed=event["isTerminal"].toBool() && event["status"]=="Failed";
            // 加载失败只有当本次事件确实接纳了新修订，才能重试其激活。
            if(failed && event["action"]=="Load" && snapshot->load.status==DataLoadStatus::Failed
                && GetDataRevisionRefValid(snapshot->load.requestedRevision) && snapshot->load.requestedRevision==snapshot->load.acceptedRevision
                && activation->acceptedBeforeLoad!=snapshot->load.acceptedRevision)activation->target=snapshot->load.requestedRevision;
            const auto input=panel->GetSession()->GetImageDescriptor();
            state["activationFailed"] = failed && (input?input->bindingRevision:0)==activation->binding && GetDataRevisionRefValid(activation->target)
                && panel->GetSession()->GetImageDescriptor(activation->target).has_value();
            state["activationTarget"] = GetDataRevisionRefValid(activation->target)?GetRefText(activation->target):QString();
        }
        panel->SetState(state);
    };
    panel->AttachAction("ReadTransform", {}, [panel, reference](auto id,const auto&) {
        panel->SetComplete(id,"Observed",reference->ReadTransform());
    },TestPolicy::Read);
    panel->AttachAction("ReadRoi", {{"roi","latest"},{"maskPath",""}}, [panel, reference](auto id,const auto& p) {
        QElapsedTimer preparation;preparation.start();
        const auto input=panel->GetSession()->GetImageDescriptor();
        if(!input)throw std::runtime_error("source unavailable");
        const auto catalog=panel->GetSession()->GetRoiDescriptors();
        if(catalog.empty())throw std::runtime_error("ROI unavailable");
        const auto ref=GetText(p,"roi")=="latest"?catalog.back().revision:GetRef(p["roi"]);
        const auto work=reference->CreateRoiReadTask(ref,input->dataRevision,GetText(p,"maskPath"));
        ReadTaskConfig config;config.preparationTime=std::chrono::nanoseconds(preparation.nsecsElapsed());
        if(p.contains("readTimeoutMs")) {
            const auto timeout=GetNumber(p,"readTimeoutMs");
            if(timeout<1 || timeout>std::numeric_limits<int>::max() || timeout!=std::trunc(timeout))
                throw std::invalid_argument("读取任务 readTimeoutMs 必须为正的毫秒整数");
            config.timeout=std::chrono::milliseconds(static_cast<int>(timeout));
        }
        panel->StartReadTask(id,"Observed",work,{},config);
    },TestPolicy::Read);
    return panel;
}
}
