// 测试用途：通过数据页面测试体数据加载、精确输入选择、导出、标签读取和掩码准备。
#include "ModuleFactories.h"
#include "App/TestWindow.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/Internal/HostLoadActivationRequest.h"
#include "Support/ReferenceDataSource.h"
#include "Support/ParameterEditor.h"
#include "Support/ThemeTokens.h"
#include "Support/VgmaxDialog.h"
#include "Support/VgmaxProgressBar.h"
#include "Support/WorkbenchStyle.h"
#include <QAbstractButton>
#include <QCoreApplication>
#include <QDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <array>
#include <QElapsedTimer>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QTimer>
#include <QVBoxLayout>
#include <chrono>
#include <cmath>
#include <limits>
#if defined(MANUAL_ROI)
#include "Host/RoiEditingHostFeature.h"
#endif
#include "../../../Host/FeatureInput.h"
namespace Manual {
namespace {
// Stage-15.3：加载浮窗的 VGMAX 暗黑卡片样式；主色/分割线经 audit 灰度链路派生。
QString LoadStageStyle()
{
    const auto& tokens = IndustrialDarkTokens();
    const auto hex = [](const QColor& color) {
        return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
    };
    QString qss = GetWorkbenchDialogStyle();
    qss += QStringLiteral(R"(
QDialog#loadStageDialog QLabel#loadStageHeading { color: %1; font-weight: 600; }
QDialog#loadStageDialog QLabel#loadStageStatusDot {
    background: %2; border: none; border-radius: 4px;
}
QFrame#loadStageDivider { background: %3; border: none; max-height: 1px; }
QDialog#loadStageDialog QProgressBar#loadStageBar {
    border: none; padding: 0px; background: transparent;
    min-height: 8px; max-height: 8px;
}
)").arg(hex(tokens.text), hex(tokens.primary), hex(tokens.divider));
    return qss;
}
// 文件加载阶段弹窗：只显示真实阶段名，进度条为不确定态；是否有百分比由后端进度信号决定。
struct LoadStageDialog final {
    QPointer<QDialog> dialog;
    QPointer<QLabel> label;
    QPointer<QProgressBar> bar;
    QPointer<QAbstractButton> importButton;

    void Build(QWidget* owner)
    {
        if (dialog) return;
        // 以顶层工作台窗口为父对象，避免把非原生面板/停靠区兄弟控件拉升为原生子窗。
        QWidget* const hostWindow = owner ? owner->window() : nullptr;
        dialog = new QDialog(hostWindow, Qt::Dialog | Qt::FramelessWindowHint);
        dialog->setObjectName("loadStageDialog");
        dialog->setWindowTitle("文件加载");
        dialog->setWindowModality(Qt::WindowModal);
        dialog->setAttribute(Qt::WA_StyledBackground, true);
        // Wave R4/v15：无边框紧凑工业浮窗；Stage-15.3：VGMAX 暗黑卡片与平滑往复进度条。
        dialog->setStyleSheet(LoadStageStyle());
        dialog->setMinimumWidth(380);
        dialog->setMaximumWidth(410);
        auto* layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(18, 16, 18, 16);
        layout->setSpacing(10);
        // Header：主色状态点 + 标题；1px 分割线与正文分层。
        auto* header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(8);
        auto* statusDot = new QLabel(dialog);
        statusDot->setObjectName("loadStageStatusDot");
        statusDot->setFixedSize(8, 8);
        statusDot->setAttribute(Qt::WA_TransparentForMouseEvents);
        header->addWidget(statusDot, 0);
        auto* heading = new QLabel(QStringLiteral("正在读取体数据"), dialog);
        heading->setObjectName("loadStageHeading");
        header->addWidget(heading, 1);
        layout->addLayout(header);
        auto* divider = new QFrame(dialog);
        divider->setObjectName("loadStageDivider");
        divider->setFrameShape(QFrame::NoFrame);
        divider->setFixedHeight(1);
        divider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        layout->addWidget(divider);
        label = new QLabel(dialog);
        label->setObjectName("loadStageLabel");
        label->setWordWrap(true);
        label->setMinimumWidth(0);
        layout->addWidget(label);
        bar = new VgmaxProgressBar(dialog);
        bar->setObjectName("loadStageBar");
        bar->setRange(0, 0);
        bar->setTextVisible(false);
        bar->setFixedHeight(8);
        bar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        layout->addWidget(bar);
        dialog->adjustSize();
    }
    void Show(QWidget* owner, const QString& stage, const QString& detail)
    {
        Build(owner);
        label->setText(detail.isEmpty() ? stage : stage + "\n" + detail);
        bar->setRange(0, 0);
        importButton = owner->window()->findChild<QAbstractButton*>("import-action");
        if (importButton) importButton->setEnabled(false);
        if (!dialog->isVisible()) dialog->show();
        // show() 之后才有原生顶层句柄；内部只读 internalWinId()，不强造句柄。
        if (dialog->internalWinId()) ApplyDarkTitleBar(dialog);
        dialog->raise();
        dialog->repaint();
        // repaint() 已同步绘制一帧；此处不得泵事件：操作已标记忙但尚未 dispatch，
        // 嵌套定时器工作会把 SendHost 推迟到事件泵返回之后。
    }
    void Close()
    {
        if (dialog) dialog->hide();
        if (importButton) importButton->setEnabled(true);
        importButton = nullptr;
    }
    bool GetIsVisible() const { return dialog && dialog->isVisible(); }
};
}
QDialog* TestWindow::CreateLoadStageDialogForTest(QWidget* owner)
{
    // Wave R4 探针：走真实 Build 路径创建加载浮窗，只读检查标题/对象名/几何不变量。
    LoadStageDialog stage;
    stage.Build(owner);
    return stage.dialog.data();
}
ModulePanel* CreateDataTest(TestContext context, std::shared_ptr<ReferenceDataSource> reference, QWidget* parent,
    std::shared_ptr<RoiEditingHostFeature> editor)
{
    auto* panel = new ModulePanel(context, "Data", parent);
    auto loadStage = std::make_shared<LoadStageDialog>();
    // Host 只回终点状态；弹窗在动作收口后关闭，失败信息由面板既有状态行显示。
    auto* loadStagePoll = new QTimer(panel);
    loadStagePoll->setInterval(150);
    QObject::connect(loadStagePoll, &QTimer::timeout, panel, [panel, loadStage, loadStagePoll] {
        if (!loadStage->GetIsVisible()) { loadStagePoll->stop(); return; }
        if (panel->GetHasPending()) return;
        loadStage->Close();
        loadStagePoll->stop();
    });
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
    panel->AttachAction("Load", GetJson(R"({"filePath":"","datasetId":"","importMode":"RawFile","dimensions":null,"spacingLPS":[1,1,1],"originLPS":[0,0,0],"directionLPS":[1,0,0,0,1,0,0,0,1],"sourceDigest":"","evidenceKind":"unconfigured"})"),
        [panel,activation,loadStage,loadStagePoll](auto id, const auto& params) {
            activation->event=id;activation->target={};
            const auto before=HostInternal::GetSessionSnapshot(*panel->GetSession());activation->acceptedBeforeLoad=before?before->load.acceptedRevision:DataRevisionRef{};
            const auto input=panel->GetSession()->GetImageDescriptor();activation->binding=input?input->bindingRevision:0;
            FeatureTestOptions options;
            const auto path = GetText(params, "filePath");
            const auto importMode = params.value("importMode").toString("RawFile");
            const bool tiffSeries = importMode == "TiffFolder";
            if (!tiffSeries && !QFileInfo::exists(path)) throw std::invalid_argument("输入文件不存在");
            QJsonArray scanDimensions;
            if (tiffSeries) {
                // 序列尺寸只认 TIFF 文件本身；手工 mm 间距继续沿用页面字段。
                const auto scan = ScanTiffSeriesFolder(path);
                scanDimensions = QJsonArray{scan.width, scan.height, scan.files};
            }
            QString format = GetText(params, "valueType").trimmed().toLower();
            if (tiffSeries) format = "tiff-series";
            else if (format == "float32") format = "float32-le-xfastest";
            else if (format == "uint16") format = "uint16-le-xfastest";
            else if (format == "float16") format = "float16-le-xfastest";
            if (format.isEmpty()) format = "float32-le-xfastest";
            const int valueBytes = format.startsWith("uint16") || format.startsWith("float16") ? 2 : 4;
            options.inputPath = path.toUtf8().toStdString();
            options.hasDimensions = true;
            options.dimensions = tiffSeries ? GetArray<int, 3>(scanDimensions)
                : GetInputDimensions(path,params["dimensions"],valueBytes);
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
            request.metadata.attributes.push_back({"manual.import-mode", importMode.toStdString()});
            loadStage->Show(panel, "读取文件", QFileInfo(path).fileName());
            loadStagePoll->start();
            panel->SendHost(id, std::move(request));
        }, TestPolicy::Input, true);
    panel->AttachAction("ActivateAccepted", {}, [panel,activation,loadStage,loadStagePoll](auto id, const auto&) {
        const auto snapshot = HostInternal::GetSessionSnapshot(*panel->GetSession());
        if (!snapshot || !GetDataRevisionRefValid(snapshot->load.acceptedRevision))
            throw std::invalid_argument("没有已接纳的数据可激活");
        HostInternal::HostLoadActivationRequest request;
        request.dataRevision = GetDataRevisionRefValid(activation->target)?activation->target:snapshot->load.acceptedRevision;
        request.expectedBindingRevision = snapshot->load.activeBindingRevision;
        // move 之前保存真实目标修订，随 admission 写入供证据链精确绑定本次激活。
        const auto admissionTarget = GetRefText(request.dataRevision);
        activation->event=id;activation->target=request.dataRevision;
        const auto input=panel->GetSession()->GetImageDescriptor();activation->binding=input?input->bindingRevision:0;
        loadStage->Show(panel, "准备显示", input?QString::fromStdString(input->metadata.identity.datasetId):QString());
        loadStagePoll->start();
        panel->SendHost(id, std::move(request), admissionTarget);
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
            const auto* modeField = load->GetField("importMode");
            const bool tiffSeries = modeField && modeField->GetValue().toString() == "TiffFolder";
            std::array<int, 3> dims{};
            if (tiffSeries) {
                const auto scan = ScanTiffSeriesFolder(path);
                dims = {scan.width, scan.height, scan.files};
            } else {
                try { dims = GetInputDimensions(path, QJsonValue(), 4); }
                catch (const std::exception&) { dims = GetInputDimensions(path, QJsonValue(), 2); }
            }
            load->GetField("dimensions")->SetDefaultValue(GetValues(dims));
        }
        catch (const std::exception&) { load->GetField("dimensions")->SetDefaultValue(QJsonArray{0,0,0}); }
        // Comparison exports below read immutable results through the public ports.
        QJsonArray labels;
        for (const auto& label : panel->GetSession()->GetLabelMapDescriptors()) labels.append(QJsonObject{{"id", QString::fromStdString(label.id)}, {"revision", GetRefText(label.dataRevision)}, {"source", GetRefText(label.sourceRevision)}});
        QJsonObject state{{"labels", labels}};
        if (const auto snapshot = HostInternal::GetSessionSnapshot(*panel->GetSession())) {
            state["acceptedRevision"] = GetRefText(snapshot->load.acceptedRevision);
            state["activeRevision"] = GetRefText(snapshot->load.activeRevision);
            state["activationPhase"] = static_cast<int>(snapshot->load.status);
            const auto event=panel->GetContext().records.GetRecord(activation->event);
            const bool failed=event["isTerminal"].toBool() && event["status"]=="Failed";
            // 加载失败只有当本次事件确实接纳了新修订，才能重试其激活。
            if(failed && event["action"]=="Load" && snapshot->load.status==DataInternal::LoadStatus::Failed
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
