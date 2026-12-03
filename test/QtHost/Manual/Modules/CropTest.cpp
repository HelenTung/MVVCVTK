// 测试用途：验证裁剪控件调整、预览确认、历史导航、发布结果及恢复源数据的业务闭环。
#include "ModuleFactories.h"
#include "App/CropNodeActionFlow.h"
#include "Host/CropHostFeature.h"
#include "Interaction/CropPreviewInternal.h"
#include "Support/CropFailureText.h"
#include <iostream>
#include <map>
#include <QHash>
#include <QSet>
#include <utility>
#include "Support/RoiSelection.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <vector>
#include <vtkNew.h>
#include <vtkPLYReader.h>
#include <vtkPolyData.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
namespace Manual {
namespace {
CropHostTarget GetCropTarget()
{
    CropHostTarget target;
    target.inputBinding = std::string(primaryVolumeBinding);
    target.referenceView.viewId = "primary-3d"; target.targetViews = GetAllViews();
    return target;
}
bool GetFramesReady(ModulePanel* panel)
{
    const auto session = panel ? panel->GetSession() : nullptr;
    if (!session || panel->GetContext().workflow.GetIsClosing()) return false;
    const auto input = session->GetImageDescriptor();
    if (!input) return false;
    for (const auto& id : GetAllViews().viewIds) {
        const auto scene = session->GetSceneViewState({id});
        if (!scene || !scene->isAvailable || !scene->presentation || scene->presentation->isInteracting
            || scene->presentation->dataRevision != input->dataRevision
            || (panel->GetContext().workflow.getRenderPending && panel->GetContext().workflow.getRenderPending(id)))
            return false;
    }
    return true;
}
QString GetDisplayProblem(ModulePanel* panel)
{
    const auto primary = panel->GetSession()->GetRenderViewState({"primary-3d"});
    if (primary && (primary->viewMode == HostRenderMode::IsoSurface || primary->viewMode == HostRenderMode::CompositeIsoSurface)
        && !(primary->isoThreshold > primary->scalarRange[0] && primary->isoThreshold < primary->scalarRange[1]))
        return QString("等值阈值 %1 超出灰度范围 (%2, %3)，请先在“显示”页调整阈值或切换体渲染。")
            .arg(primary->isoThreshold).arg(primary->scalarRange[0]).arg(primary->scalarRange[1]);
    if(primary && (primary->viewMode==HostRenderMode::IsoSurface || primary->viewMode==HostRenderMode::CompositeIsoSurface) && primary->material.opacity<=0)
        return "三维表面当前已隐藏，请先在“显示”页开启体数据显示或切换体渲染。";
    return {};
}
// 默认 ROI 名改为“裁切预览 N ROI”：N 与对象树预览序号一致；同源重名追加 (2)、(3)。
QString GetUniqueCropRoiName(const std::vector<RoiDescriptor>& descriptors,
    const DataRevisionRef& source, const QString& base)
{
    QSet<QString> names;
    for (const auto& descriptor : descriptors) {
        if (descriptor.definition.source == source) {
            names.insert(QString::fromStdString(descriptor.metadata.name));
        }
    }
    if (!names.contains(base)) {
        return base;
    }
    for (int index = 2; ; ++index) {
        const auto candidate = QStringLiteral("%1 (%2)").arg(base).arg(index);
        if (!names.contains(candidate)) {
            return candidate;
        }
    }
}
QString GetCropRoiName(ModulePanel* panel, const CropHistorySnapshot& history, CropNodeId node)
{
    const auto ordinal = CropNodeActionFlow::PreviewNodeOrdinal(panel->GetObservedState(),
        QString::number(node));
    const auto base = ordinal.isEmpty() ? QStringLiteral("裁切预览 ROI")
        : QStringLiteral("裁切预览 %1 ROI").arg(ordinal);
    return GetUniqueCropRoiName(panel->GetSession()->GetRoiDescriptors(true),
        history.sourceRevision, base);
}
// 建立裁切文档（Crop.Start/PrepareRoi）前协调唯一的 3D RenderEffect 槽。
// ROI 独立体渲染会占用该槽；若直接发起文档转场，AppRuntime 会拒绝效果替换并把
// 失败映射为 CropFailure::PreviewNotReady。工作台（TestWindow）用正式
// Roi.SetPresentation 暂停当前源上启用独立体渲染的 ROI（保留其余显示设置）并同步
// ROI 页勾选态；这里等三维渲染收口后再继续提交，避免两模块互卡，也不在测试里绕开。
void ReleaseRoiVolumeBeforeCrop(ModulePanel* panel, std::function<void()> next)
{
    QPointer<ModulePanel> owner(panel);
    // 退出/会话已释放时不再暂停也不再提交，避免定时器回调触碰已重置的会话。
    if (!owner || owner->GetContext().workflow.GetIsClosing() || !owner->GetSession()) return;
    auto& workflow = owner->GetContext().workflow;
    const int paused = workflow.pauseRoiVolumeForCrop ? workflow.pauseRoiVolumeForCrop() : 0;
    if (paused <= 0) { next(); return; }
    if (owner->onMessage)
        owner->onMessage(QStringLiteral("已暂停 ROI 独立体渲染，正在准备裁切预览。"));
    // SetPresentation 已同步解除效果绑定；这里等三维帧真正收口（异步渲染完成）
    // 再发起 Crop.Start，避免把渲染释放中的短暂状态当成业务失败。
    auto* timer = new QTimer(owner);
    timer->setInterval(50);
    auto deadline = std::make_shared<QElapsedTimer>();
    deadline->start();
    QObject::connect(timer, &QTimer::timeout, owner, [owner, timer, deadline, next] {
        // 关闭路径会先重置会话；回调只停表销毁，不调用 GetFramesReady，也不推进 next()。
        const bool abandoned = !owner || owner->GetContext().workflow.GetIsClosing()
            || !owner->GetSession();
        if (abandoned) { timer->stop(); timer->deleteLater(); return; }
        const bool ready = GetFramesReady(owner);
        if (ready || deadline->elapsed() > 120000) {
            timer->stop();
            timer->deleteLater();
            if (!ready && owner->onMessage)
                owner->onMessage(QStringLiteral("三维渲染释放等待超时，继续启动裁切预览。"));
            next();
        }
    });
    timer->start();
}

void ResetInitialCamera(ModulePanel* panel, bool first)
{
    if (!first) return;
    HostViewResetRequest request; request.targetView.viewId = "primary-3d";
    (panel->GetSession()->SendRequest(std::move(request), [owner = QPointer<ModulePanel>(panel)](HostResult result) {
        if (owner && !result.isSucceeded && owner->onMessage) owner->onMessage("裁切工具已启用，但主三维定位失败，请重置视图后拖动。");
    }).status == HostAdmissionStatus::Accepted);
}
struct CropFlow {
    DataRevisionRef input;
    DataRevisionRef viewedOutput;
    bool roiOnly=false;
    bool isConfirmed=false;
    CropDocumentId confirmedDocument=0;
    CropNodeId confirmedNode=0;
    std::uint64_t confirmedRevision=0;
    QString confirmedInputRoi;
    std::uint64_t pending=0;
    std::uint64_t starting=0;
    struct Opening final {
        CropDocumentId document = 0;
        std::uint64_t revision = 0;
        CropRequestId closeRequest = 0;
        std::vector<std::uint64_t> waiters;
    };
    std::optional<Opening> opening;
    std::uint64_t historyRequest=0;
    std::uint64_t documentStop=0;
    // 后端真正执行 DetachPageDraft 的次数：页面据此区分“显式切换基底”与
    // SetInputSource/ResetInputSource 的输入源切换（后者必须保留页草稿供
    // DiscardPreview 序列化清理）。
    std::uint64_t detachedDraftGeneration=0;
    struct DraftDiscard final { std::uint64_t action; CropDocumentId document; CropNodeId anchor; };
    std::optional<DraftDiscard> discard;
    CropNodeId historyAfter=0;
    std::optional<CropNodeId> expectedNode;
    // 工作台“继续裁切”基底：选中预览节点后，页面下一次几何追加以该节点为父，
    // 与已发布结果的输入源绑定相互独立（结果绑定优先在页面侧判定）。
    CropNodeId baseNode=0;
    CropDocumentId baseDocument=0;
    CropRemovalMode preferredMode=CropRemovalMode::KeepInside;
    QHash<QString,int> publishedModeCounts;
    QHash<QString,QString> publishedTitles;

    std::uint64_t TakeHistoryRequest()
    {
        expectedNode.reset();
        return std::exchange(historyRequest, 0);
    }
};
}
ModulePanel* CreateCropTest(TestContext context,std::shared_ptr<CropHostFeature> feature,QWidget* parent)
{
    auto* panel=new ModulePanel(context,"Crop",parent);
    auto flow=std::make_shared<CropFlow>();
    auto* deadline=new QTimer(panel);deadline->setSingleShot(true);
    const auto finishExit = [owner=QPointer<ModulePanel>(panel),flow,deadline] {
        if (!owner) return;
        flow->isConfirmed = false;
        // Clear both owners before recording either terminal result. A late
        // Host callback cannot arm Start or reenter a cancelled history wait.
        const auto start = flow->starting;
        if (flow->pending == start) flow->pending = 0;
        flow->starting = 0;
        const auto history = flow->TakeHistoryRequest();
        deadline->stop();
        if (start) owner->SetComplete(start, "Cancelled");
        if (history) owner->SetComplete(history, "Cancelled");
    };
    const auto sendExit = [feature] {
        return CropHostTestAccess::ExitWidget(*feature);
    };
    const auto exitCrop = [sendExit,finishExit] {
        if (!sendExit()) return false;
        finishExit();
        return true;
    };
    const auto notifyToolsExited = [owner=QPointer<ModulePanel>(panel)] {
        if (owner && owner->onCropToolsExited) owner->onCropToolsExited();
    };
    const auto cancelOpening = [owner=QPointer<ModulePanel>(panel), weak=std::weak_ptr<CropHostFeature>(feature),
        flow, finishExit, notifyToolsExited](std::uint64_t exitId) {
        const auto feature = weak.lock();
        if (!owner || !feature || !flow->opening) return false;
        auto& opening = *flow->opening;
        const auto state = feature->GetState();
        if (state.history.documentId || state.isActive) return false;
        if (exitId) opening.waiters.push_back(exitId);
        if (opening.closeRequest) return true;

        CropDocumentRequest close;
        close.action = CropDocumentAction::CloseDocument;
        close.documentId = opening.document;
        close.expectedRevision = opening.revision;
        close.requestId = CropHostFeature::CreateRequestId();
        opening.closeRequest = close.requestId;
        const auto admitted = feature->SendRequest(close, [owner,flow](CropDocumentOutcome outcome) {
            if (!flow->opening || flow->opening->document != outcome.documentId
                || flow->opening->closeRequest != outcome.requestId) return;
            const auto waiters = std::move(flow->opening->waiters);
            flow->opening.reset();
            if (!owner) return;
            const bool closed = outcome.status == CropEditStatus::Succeeded
                && outcome.documentStatus == CropDocumentStatus::Closed;
            for (const auto waiter : waiters) owner->SetComplete(waiter, closed ? "Exited" : "Failed",
                {{"documentId",QString::number(outcome.documentId)},{"failureReason",int(outcome.failureReason)},
                 {"message",closed?QString():GetCropFailureText(outcome.failureReason)}});
        });
        if (admitted.isAccepted) {
            notifyToolsExited();
            finishExit();
            return true;
        }
        if (flow->opening && flow->opening->closeRequest == close.requestId) {
            flow->opening->closeRequest = 0;
            const auto waiters = std::exchange(flow->opening->waiters, {});
            for (const auto waiter : waiters) owner->SetComplete(waiter,"Rejected",
                {{"failureReason",int(admitted.failureReason)},
                 {"message",GetCropFailureText(admitted.failureReason)}});
        }
        return exitId != 0;
    };
    CropHostTestAccess::SetPendingViewCancelHandler(*feature, [owner=QPointer<ModulePanel>(panel),flow,cancelOpening]
        (CropDocumentId document,std::uint64_t revision) {
        if (!owner || !flow->opening || flow->opening->document != document || flow->opening->revision != revision)
            return false;
        const auto& isActive = owner->GetContext().workflow.getIsCropPageActive;
        return isActive && isActive() && cancelOpening(0);
    });
    CropHostTestAccess::SetViewCancelHandler(*feature, [finishExit,notifyToolsExited] {
        finishExit();
        notifyToolsExited();
    });
    context.workflow.AttachExit("Crop",[feature,flow,exitCrop] {
        return (!feature->GetState().isActive && !flow->starting && !flow->historyRequest) || exitCrop();
    });
    QObject::connect(deadline,&QTimer::timeout,panel,[panel,feature,flow] {
        const auto id = flow->TakeHistoryRequest();
        if (!id) return;
        QJsonArray views;
        for(const auto& view:CropHostTestAccess::GetViewPreviews(*feature)) {
            const auto endpoint=panel->GetSession()->GetRenderViewEndpoint(view.viewId);
            const auto window=endpoint&&endpoint->renderer?endpoint->renderer->GetRenderWindow():nullptr;
            views.append(QJsonObject{{"viewId",QString::fromStdString(view.viewId)},{"appliedHead",QString::number(view.appliedHead)},
                {"renderedHead",QString::number(view.renderedHead)},{"pending",view.isRenderPending},{"swapBuffers",window?window->GetSwapBuffers():-1},
                {"effectStatus",int(view.effect.status)},{"fencePending",view.effect.isRenderPending},{"effectMessage",QString::fromStdString(view.effect.message)},{"activeRevision",QString::number(view.effect.activeRevision)},{"renderedRevision",QString::number(view.effect.renderedRevision)}});
        }
        if(id&&!panel->GetContext().workflow.GetIsClosing())panel->SetComplete(id,"Failed",{{"message","历史已接纳，但等待视图完成超时，请检查隐藏视图。"},{"views",views},{"framesReady",GetFramesReady(panel)}});
    });
    const auto startWidget=[panel,feature,flow](std::uint64_t id,CropShape shape,CropRemovalMode mode) {
        bool accepted=CropHostTestAccess::StartWidget(*feature,GetCropTarget(),shape);
        if(accepted)accepted=CropHostTestAccess::StartWidget(*feature,GetCropTarget(),std::nullopt,mode);
        flow->pending=0;flow->preferredMode=mode;flow->isConfirmed=false;flow->viewedOutput={};flow->roiOnly=false;
        panel->SetParameterPatch("BuildResult",{{"inputRoi",""}});
        panel->SetComplete(id,accepted?"Succeeded":"Rejected",{{"message",accepted?"裁切工具已启用":"未启用"}});
    };
    const auto openDocument = [panel,feature,flow](std::uint64_t id, DataRevisionRef source, bool initial,
        CropDocumentCallback onComplete) {
        CropDocumentRequest request;
        request.action = CropDocumentAction::CreateDocument;
        request.requestId = CropHostFeature::CreateRequestId();
        request.target = GetCropTarget();
        request.sourceRevision = source;
        flow->pending = flow->starting = id;
        auto complete = [owner=QPointer<ModulePanel>(panel),flow,id,onComplete=std::move(onComplete)](CropDocumentOutcome value) {
            if (flow->opening && flow->opening->document == value.documentId) {
                if (flow->opening->closeRequest) return;
                flow->opening.reset();
            }
            if (!owner || flow->starting != id || flow->pending != id) return;
            flow->pending = flow->starting = 0;
            onComplete(std::move(value));
        };
        // 文档转场要替换 3D RenderEffect；先让占用同槽的 ROI 独立体渲染异步退出。
        // 释放期间保持 flow->starting，同一动作的后续点击不会并发开出第二个文档。
        const auto submit = [owner=QPointer<ModulePanel>(panel),feature,flow,id,initial,request,complete] {
            // 关闭路径可能已重置会话；此时不再向 Feature 提交文档转场。
            if (!owner || owner->GetContext().workflow.GetIsClosing() || !owner->GetSession()
                || flow->starting != id) return;
            const auto admission = initial
                ? CropHostTestAccess::StartInitialDocument(*feature, request, complete)
                : feature->SendRequest(request, complete);
            if (!admission) flow->pending = flow->starting = 0;
            else if (initial && flow->starting == id)
                flow->opening = CropFlow::Opening{admission.documentId,admission.stateRevision,0,{}};
            owner->SetAdmission(id,admission.isAccepted);
        };
        ReleaseRoiVolumeBeforeCrop(panel, submit);
    };
    panel->AttachAction("Start",{{"shape","Box"},{"removalMode","KeepInside"},{"prepareOnly",false}},[panel,feature,flow,startWidget,openDocument](auto id,const auto& p) {
        const auto shape=GetEnum<CropShape>(p,"shape",{{"Box",CropShape::Box},{"Plane",CropShape::Plane},{"Sphere",CropShape::Sphere},{"Cylinder",CropShape::Cylinder}});
        const auto mode=GetEnum<CropRemovalMode>(p,"removalMode",{{"None",CropRemovalMode::None},{"KeepInside",CropRemovalMode::KeepInside},{"RemoveInside",CropRemovalMode::RemoveInside}});
        const auto input=panel->GetSession()->GetImageDescriptor();
        if(!input){panel->SetComplete(id,"Rejected",{{"message","请先选择源体数据。"}});return;}
        const auto history=feature->GetHistory();
        const auto ready = [owner=QPointer<ModulePanel>(panel),startWidget,id,shape,mode,prepareOnly=p["prepareOnly"].toBool()] {
            if (!owner) return;
            if (prepareOnly) owner->SetComplete(id, "Succeeded");
            else startWidget(id, shape, mode);
        };
        if (history.documentId && history.sourceRevision == input->dataRevision && feature->GetState().blockers.empty()) {
            ready();
            return;
        }
        openDocument(id,input->dataRevision,!history.documentId,
            [owner=QPointer<ModulePanel>(panel),feature,flow,id,source=input->dataRevision,ready](CropDocumentOutcome value) {
                if (!owner) return;
                if (value.status != CropEditStatus::Succeeded) {
                    owner->SetComplete(id,"Failed",{{"failureReason",int(value.failureReason)},
                        {"message",GetCropFailureText(value.failureReason)}});
                    return;
                }
                const auto current = feature->GetHistory(0,0,1);
                if (flow->documentStop || current.documentId != value.documentId || current.sourceRevision != source
                    || owner->GetContext().workflow.GetIsClosing()) {
                    owner->SetComplete(id,"Cancelled");
                    return;
                }
                ResetInitialCamera(owner,true);
                ready();
            });
    },TestPolicy::Interaction,true);
    panel->AttachAction("PrepareRoi",{{"inputRoi",""}},[panel,feature,flow,openDocument](auto id,const auto& p) {
        const auto input=panel->GetSession()->GetImageDescriptor();if(!input)throw std::invalid_argument("请先选择源体数据");
        const auto roi=GetSelectedRoi(*panel->GetSession(),p["inputRoi"],input->dataRevision);if(!roi)throw std::invalid_argument("请选择已有区域");
        if(panel->GetContext().workflow.ensureCropViews)panel->GetContext().workflow.ensureCropViews();
        panel->SetParameterPatch("BuildResult",{{"inputRoi",GetRefText(*roi)},{"nodeId","0"}});
        flow->roiOnly=true;flow->isConfirmed=false;flow->viewedOutput={};
        const auto history=feature->GetHistory();
        if(history.documentId && history.sourceRevision==input->dataRevision && feature->GetState().blockers.empty()
            && (history.appliedHead==history.rootNodeId || history.results.empty())) {
            const auto ready=[owner=QPointer<ModulePanel>(panel),flow,id,roi=*roi] {
                if(!owner)return;flow->pending=0;
                owner->SetComplete(id,"ParametersCopied",{{"roi",GetRefText(roi)},{"message","按文档源数据的 ROI 生成；保留交互历史，不叠加之前的裁切范围。"}});
            };
            if(history.appliedHead==history.rootNodeId){ready();return;}
            // 只切回源预览节点，保留全部历史分支；确认与正式 ROI 构建使用同一 Root。
            CropEditRequest request;request.kind=CropEditKind::Select;request.documentId=history.documentId;
            request.nodeId=history.rootNodeId;request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=history.stateRevision;
            flow->pending=id;const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),flow,id,ready](CropEditOutcome outcome) {
                if(!owner)return;if(outcome.status==CropEditStatus::Succeeded)ready();
                else{flow->pending=0;owner->SetComplete(id,"Failed",{{"failureReason",int(outcome.failureReason)},
                    {"message",GetCropFailureText(outcome.failureReason)}});}
            });if(!admission)flow->pending=0;panel->SetAdmission(id,admission.isAccepted);return;
        }
        if (!history.documentId) {
            openDocument(id,input->dataRevision,true,[owner=QPointer<ModulePanel>(panel),id](CropDocumentOutcome outcome) {
                if (owner) owner->SetComplete(id,outcome.status==CropEditStatus::Succeeded?"ParametersCopied":"Failed",
                    {{"documentId",QString::number(outcome.documentId)},{"failureReason",int(outcome.failureReason)},
                     {"message",outcome.status==CropEditStatus::Succeeded?QString():
                         GetCropFailureText(outcome.failureReason)}});
            });
            return;
        }
        // 现存非 Root 文档若有生成结果，另建文档，避免 Root 返回事务释放原结果。
        CropDocumentRequest request;request.action=CropDocumentAction::CreateDocument;request.requestId=CropHostFeature::CreateRequestId();request.target=GetCropTarget();request.sourceRevision=input->dataRevision;
        flow->pending=id;const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),flow,id](CropDocumentOutcome outcome) {
            if(!owner)return;flow->pending=0;
            owner->SetComplete(id,outcome.status==CropEditStatus::Succeeded?"ParametersCopied":"Failed",
                {{"documentId",QString::number(outcome.documentId)},{"failureReason",int(outcome.failureReason)},
                 {"message",outcome.status==CropEditStatus::Succeeded?QString():
                     GetCropFailureText(outcome.failureReason)}});
        });if(!admission)flow->pending=0;panel->SetAdmission(id,admission.isAccepted);
    },TestPolicy::Compute,true);
    for(const auto& action:std::vector<std::pair<QString,CropShape>>{{"Box",CropShape::Box},{"Plane",CropShape::Plane},{"Sphere",CropShape::Sphere},{"Cylinder",CropShape::Cylinder}})
        panel->AttachAction(action.first,{},[startWidget,flow,action](auto id,const auto&){startWidget(id,action.second,flow->preferredMode);},TestPolicy::Interaction,true);
    panel->AttachAction("Mode",{{"removalMode","KeepInside"}},[panel,feature,flow](auto id,const auto& p){
        const auto removalMode=GetEnum<CropRemovalMode>(p,"removalMode",{{"None",CropRemovalMode::None},{"KeepInside",CropRemovalMode::KeepInside},{"RemoveInside",CropRemovalMode::RemoveInside}});
        const auto accepted=CropHostTestAccess::StartWidget(*feature,GetCropTarget(),std::nullopt,removalMode);
        if(accepted){flow->preferredMode=removalMode;flow->isConfirmed=false;flow->viewedOutput={};}
        panel->SetComplete(id,accepted?"Succeeded":"Rejected");
    },TestPolicy::Interaction,true);
    panel->AttachAction("AppendExact",GetJson(R"({"parentNodeId":"Root","shape":"Box","removalMode":"KeepInside","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"center":[0,0,0],"axis":[0,0,1],"radius":1,"height":1})"),[panel,feature,flow](auto id,const auto& p){
        const auto history=feature->GetHistory();
        CropEditRequest request;request.documentId=history.documentId;request.nodeId=history.rootNodeId;
        const auto parent = GetText(p, "parentNodeId");
        if (parent == "Input") {
            if (const auto source = CropHostTestAccess::GetInputSource(*feature)) request.nodeId = source->nodeId;
        } else if (parent == "Applied") request.nodeId = history.appliedHead;
        else if (parent != "Root") request.nodeId = GetId(p["parentNodeId"]);
        request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=history.stateRevision;request.kind=CropEditKind::Append;
        auto& op=request.operation;
        op.geometryType=GetEnum<CropShape>(p,"shape",{{"Box",CropShape::Box},{"Plane",CropShape::Plane},{"Sphere",CropShape::Sphere},{"Cylinder",CropShape::Cylinder}});
        op.removalMode=GetEnum<CropRemovalMode>(p,"removalMode",{{"KeepInside",CropRemovalMode::KeepInside},{"RemoveInside",CropRemovalMode::RemoveInside}});
        op.boxToInputModelMatrix=GetAffineMatrix(p["matrix"]);
        op.centerInInputModel=GetArray<double,3>(p["center"]);op.planeCenterInInputModel=op.centerInInputModel;
        op.axisInInputModel=GetArray<double,3>(p["axis"]);op.planeNormalInInputModel=op.axisInInputModel;
        op.radius=GetNumber(p,"radius");op.height=GetNumber(p,"height");
        auto complete = [owner=QPointer<ModulePanel>(panel),id](CropEditOutcome result){
            if(owner && result.status!=CropEditStatus::Queued)owner->SetComplete(id,result.status==CropEditStatus::Succeeded?"Succeeded":"Failed",
                {{"nodeId",QString::number(result.nodeId)},{"failureReason",int(result.failureReason)},
                 {"message",result.status==CropEditStatus::Succeeded?QString():GetCropFailureText(result.failureReason)}});
        };
        const auto admission = p["pageDraft"].toBool()
            ? CropHostTestAccess::SendPagePreview(*feature, request, std::move(complete))
            : feature->SendRequest(request, std::move(complete));
        const auto failure = admission.failureReason;
        QJsonObject details{{"failureReason", int(failure)}};
        if (failure == CropFailure::Busy) details["message"] = QStringLiteral("裁切操作或请求仍在进行，请结束后重试。");
        panel->SetAdmission(id,admission.isAccepted,details);
        if(admission.isAccepted){flow->isConfirmed=false;flow->viewedOutput={};}
    },TestPolicy::Compute);
    for(const auto& mode:std::vector<std::pair<QString,CropRemovalMode>>{{"KeepInside",CropRemovalMode::KeepInside},{"RemoveInside",CropRemovalMode::RemoveInside},{"PositionOnly",CropRemovalMode::None}})
        panel->AttachAction(mode.first,{},[panel,feature,flow,mode](auto id,const auto&){
            const bool accepted=CropHostTestAccess::StartWidget(*feature,GetCropTarget(),std::nullopt,mode.second);
            if(accepted){flow->preferredMode=mode.second;flow->isConfirmed=false;flow->viewedOutput={};}
            panel->SetComplete(id,accepted?"Succeeded":"Rejected");
        },TestPolicy::Interaction,true);
    for(const auto& action:std::vector<std::pair<QString,CropEditKind>>{{"Previous",CropEditKind::Select},{"Next",CropEditKind::Select},{"Node",CropEditKind::Select},{"ResetPreview",CropEditKind::Select},{"PruneSubtree",CropEditKind::Prune},{"PruneDescendants",CropEditKind::Prune},{"PruneOutsidePaths",CropEditKind::Prune}}) {
        QJsonObject defaults;if(action.first=="Node"||action.second==CropEditKind::Prune)defaults={{"nodeId","0"}};
        panel->AttachAction(action.first,defaults,[panel,feature,flow,deadline,action](auto id,const auto& p) {
            const auto history=feature->GetHistory();
            CropEditRequest request;request.kind=action.second;request.documentId=history.documentId;
            request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=history.stateRevision;
            if(action.second==CropEditKind::Select) {
                if(action.first=="Previous") {
                    const auto page=feature->GetHistory(history.documentId,history.appliedHead-1,1);
                    if(!page.nodes.empty()&&page.nodes.front().nodeId==history.appliedHead)request.nodeId=page.nodes.front().parentNodeId;
                } else if(action.first=="Next") {
                    std::vector<CropNodeId> children;auto page=history;
                    for(;;){for(const auto& node:page.nodes)if(node.parentNodeId==history.appliedHead)children.push_back(node.nodeId);
                        if(children.size()>1||!page.nextPageAfter)break;page=feature->GetHistory(history.documentId,page.nextPageAfter);}
                    if(children.size()==1)request.nodeId=children.front();
                } else request.nodeId=action.first=="ResetPreview"?history.rootNodeId:GetId(p["nodeId"]);
                if(!request.nodeId){panel->SetComplete(id,"Rejected",{{"message","没有唯一的相邻节点，请使用节点 ID 选择分支。"}});return;}
            }
            if(action.second==CropEditKind::Prune) {
                request.prune.scope=action.first=="PruneSubtree"?CropPruneScope::Subtrees:action.first=="PruneDescendants"?CropPruneScope::Descendants:CropPruneScope::OutsidePaths;
                request.prune.nodeIds={GetId(p["nodeId"])};request.prune.fallback=CropPruneFallback::NearestSurvivingAncestor;
                const auto impact=feature->GetPruneImpact(history.documentId,request.prune);
                if(impact.failureReason!=CropFailure::None){panel->SetComplete(id,"Rejected",
                    {{"failureReason",int(impact.failureReason)},
                     {"message",GetCropFailureText(impact.failureReason)}});return;}
            }
            const auto document=history.documentId;const auto targetNode=request.nodeId;
            flow->historyRequest=id;flow->isConfirmed=false;flow->viewedOutput={};
            const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),feature,flow,deadline,id,action,document,targetNode](CropEditOutcome value) {
                if (!owner || flow->historyRequest != id) return;
                if (value.status == CropEditStatus::Succeeded) {
                    // 目录/选择器明确选择预览节点即“从此处继续”：下一次页面几何追加以它为父。
                    if(action.first=="Node"){
                        CropHostTestAccess::DetachPageDraft(*feature);
                        ++flow->detachedDraftGeneration;
                        flow->baseNode=targetNode;flow->baseDocument=document;
                    }
                    else if(action.first=="ResetPreview"){flow->baseNode=0;flow->baseDocument=0;}
                    flow->expectedNode = feature->GetState().history.appliedHead;
                    deadline->start(15000);
                } else {
                    (void)flow->TakeHistoryRequest();
                    owner->SetComplete(id,value.status==CropEditStatus::Cancelled?"Cancelled":"Failed",
                        {{"failureReason",int(value.failureReason)},
                         {"message",value.status==CropEditStatus::Cancelled?QString():
                             GetCropFailureText(value.failureReason)}});
                }
            });
            if (!admission && flow->historyRequest == id) (void)flow->TakeHistoryRequest();
            panel->SetAdmission(id,admission.isAccepted);
        },TestPolicy::Compute);
    }
    const auto discardWhenReady = [owner=QPointer<ModulePanel>(panel),feature,flow] {
        if (!owner || !flow->discard) return;
        const auto state = feature->GetState();
        const auto discard = *flow->discard;
        if (state.history.documentId != discard.document || owner->GetContext().workflow.GetIsClosing()) {
            flow->discard.reset();
            owner->SetComplete(discard.action, "Cancelled", {{"message","当前裁切操作已不属于该文档。"}});
            return;
        }
        // A released widget may still own a queued shader commit. Resolve
        // the whole draft only after those accepted edits have settled.
        if (state.history.hasPendingEdits || state.history.isDragging || state.isPublishing || flow->documentStop)
            return;
        flow->discard.reset();
        const auto admission = CropHostTestAccess::DiscardPreview(*feature, discard.document, discard.anchor,
            [owner,discard](CropEditOutcome outcome) {
                if (owner) owner->SetComplete(discard.action, outcome.status == CropEditStatus::Succeeded ? "Succeeded" : "Failed",
                    {{"failureReason",int(outcome.failureReason)},
                     {"message",outcome.status == CropEditStatus::Succeeded?QString():
                         GetCropFailureText(outcome.failureReason)}});
            });
        if (admission.failureReason == CropFailure::Busy) {
            flow->discard = discard;
            return;
        }
        if (admission.failureReason == CropFailure::NodeNotFound) {
            owner->SetComplete(discard.action, "Succeeded");
            return;
        }
        owner->SetAdmission(discard.action, admission.isAccepted, {{"failureReason",int(admission.failureReason)},
            {"message",GetCropFailureText(admission.failureReason)}});
    };
    panel->AttachAction("DiscardPreview",{{"documentId","0"},{"nodeId","0"}},[panel,flow,discardWhenReady](auto id,const auto& p) {
        const auto document = GetId(p["documentId"]);
        const auto node = GetId(p["nodeId"]);
        if (!document || !node || flow->discard) {
            panel->SetComplete(id, "Rejected");
            return;
        }
        flow->discard = CropFlow::DraftDiscard{id, document, node};
        discardWhenReady();
    },TestPolicy::Stop);
    for(const auto& action:std::vector<std::pair<QString,CropDocumentAction>>{{"CreateDocument",CropDocumentAction::CreateDocument},{"ActivateDocument",CropDocumentAction::ActivateDocument},{"CloseDocument",CropDocumentAction::CloseDocument},{"RestoreSource",CropDocumentAction::ReturnToSource}}) {
        QJsonObject defaults;if(action.second==CropDocumentAction::ActivateDocument)defaults={{"documentId","0"}};
        panel->AttachAction(action.first,defaults,[panel,feature,flow,action,exitCrop](auto id,const auto& p){
            const bool stopping = action.second == CropDocumentAction::ReturnToSource || action.second == CropDocumentAction::CloseDocument;
            const auto history=feature->GetHistory();CropDocumentRequest request;request.action=action.second;request.requestId=CropHostFeature::CreateRequestId();
            if(action.second==CropDocumentAction::CreateDocument){const auto input=panel->GetSession()->GetImageDescriptor();if(!input){panel->SetComplete(id,"Rejected");return;}request.target=GetCropTarget();request.sourceRevision=input->dataRevision;}
            else {request.documentId=action.second==CropDocumentAction::ActivateDocument?GetId(p["documentId"]):history.documentId;request.expectedRevision=feature->GetHistory(request.documentId).stateRevision;}
            if(action.second==CropDocumentAction::ActivateDocument)request.target=GetCropTarget();
            // A Stop never takes the slot of an accepted Compute. Its own ID
            // stays live until the document callback, even after history exits.
            auto& pending = stopping ? flow->documentStop : flow->pending;
            pending = id;
            if (stopping) {
                if (panel->onCropDocumentStopping) panel->onCropDocumentStopping();
                if (!exitCrop()) {
                    pending = 0;
                    panel->SetComplete(id, "Rejected");
                    return;
                }
            }
            flow->isConfirmed=false;
            const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),flow,id,action,stopping](CropDocumentOutcome value){
                if (!owner) return;
                auto& pending = stopping ? flow->documentStop : flow->pending;
                if (pending == id) pending = 0;
                if (stopping && value.status == CropEditStatus::Succeeded && owner->onCropDocumentStopped)
                    owner->onCropDocumentStopped(QString::number(value.documentId));
                if(value.status==CropEditStatus::Succeeded&&action.second==CropDocumentAction::CreateDocument)ResetInitialCamera(owner,true);
                QJsonArray blockers;QStringList references;
                for(const auto& blocker:value.blockers){
                    const auto revision=GetRefText(blocker.revision);
                    const auto name=blocker.owner=="DerivedRevision"?QString("下游结果"):QString::fromStdString(blocker.owner);
                    blockers.append(QJsonObject{{"revision",revision},{"owner",QString::fromStdString(blocker.owner)}});
                    references.append(name+" "+revision);
                }
                const auto message=value.status==CropEditStatus::Succeeded?QString()
                    :value.failureReason==CropFailure::ResultInUse
                    ? "裁切输出仍被引用，已保留，暂不能释放："+references.join("、")+"。对应源数据和下游结果仍可查询；结束会话会统一清理资源。"
                    : GetCropFailureText(value.failureReason);
                owner->SetComplete(id,value.status==CropEditStatus::Succeeded?"Succeeded":"Failed",{{"documentId",QString::number(value.documentId)},{"failureReason",int(value.failureReason)},{"blockerCount",int(value.blockers.size())},{"blockers",blockers},{"message",message}});
            });
            if (!admission && pending == id) pending = 0;
            panel->SetAdmission(id,admission.isAccepted);
        },action.second==CropDocumentAction::CloseDocument||action.second==CropDocumentAction::ReturnToSource?TestPolicy::Stop:TestPolicy::Compute);
    }
    panel->AttachAction("Exit",{},[panel,feature,flow,exitCrop,sendExit,finishExit,notifyToolsExited,cancelOpening](auto id,const auto& p) {
        const bool keepIntent = p["keepPageIntent"].toBool();
        if ((!keepIntent || p["cancelOpening"].toBool()) && cancelOpening(id)) return;
        if (keepIntent) {
            // A shape switch can only take a live tool down. It leaves a first
            // document preparation available to the current preview.
            panel->SetComplete(id, (flow->opening || exitCrop()) ? "Exited" : "Rejected");
            return;
        }
        const auto state = feature->GetState();
        notifyToolsExited();
        finishExit();
        const bool exited = sendExit() || (!state.history.documentId && !state.isActive);
        panel->SetComplete(id, exited ? "Exited" : "Rejected");
    },TestPolicy::Stop);
    panel->AttachAction("FinishEditing",{},[panel,feature,flow](auto id,const auto&){
        const bool accepted=!feature->GetState().isActive || CropHostTestAccess::ExitWidget(*feature);
        if(accepted) {
            const auto history=feature->GetHistory();
            const auto roiText=panel->GetActionParameters("BuildResult")["inputRoi"].toString();
            const auto roi=roiText.isEmpty()?std::optional<RoiDescriptor>{}:panel->GetSession()->GetRoiDescriptor(GetRef(roiText));
            const bool roiRoot=roi && !roi->metadata.isArchived && roi->definition.source==history.sourceRevision;
            flow->isConfirmed=feature->GetState().history.nodeCount>0 || roiRoot;
            flow->confirmedDocument=history.documentId;flow->confirmedNode=history.appliedHead;flow->confirmedRevision=history.stateRevision;
            flow->confirmedInputRoi=panel->GetActionParameters("BuildResult")["inputRoi"].toString();
            // 目录跳转曾带入旧节点；确认新分支预览后，发布目标必须指向本次确认的节点。
            if(flow->isConfirmed)panel->SetParameterPatch("BuildResult",{{"nodeId",QString::number(history.appliedHead)}});
        }
        panel->SetComplete(id,accepted?(flow->isConfirmed?"PreviewConfirmed":"Exited"):"Rejected");
    },TestPolicy::Change);
    panel->AttachAction("BuildResult",{{"nodeId","0"},{"inputRoi",""}},[panel,feature,flow](auto id,const auto& p){
        const auto history=feature->GetHistory();CropBuildRequest request;
        request.documentId=history.documentId;request.nodeId=GetId(p["nodeId"]);if(!request.nodeId)request.nodeId=history.appliedHead;
        request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=history.stateRevision;
        request.inputRoi=GetSelectedRoi(*panel->GetSession(),p["inputRoi"],history.sourceRevision);
        if(request.inputRoi)request.nodeId=history.rootNodeId;
        flow->pending=id;
        const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),flow,id](CropBuildResult result){
            if(!owner)return;if(flow->pending==id)flow->pending=0;if(result.isSucceeded)flow->viewedOutput=result.outputRevision;
            const auto message=result.isSucceeded?QString():result.message.empty()
                ?GetCropFailureText(result.failureReason):QString::fromStdString(result.message);
            owner->SetComplete(id,result.isSucceeded?"Published":result.failureReason==CropFailure::Cancelled ? "Cancelled":"Failed",{{"failureReason",int(result.failureReason)},{"message",message},
                {"source",GetRefText(result.sourceRevision)},{"output",GetRefText(result.outputRevision)},{"recipe",GetRefText(result.recipeRevision)},{"commitId",QString::number(result.commitId)}});
        });
        if(!admission)flow->pending=0;panel->SetAdmission(id,admission.isAccepted);
    },TestPolicy::Compute);
    panel->AttachAction("SaveRoi", {{"name", ""}}, [panel, feature](auto id, const auto& p) {
        const auto history = feature->GetHistory();
        // 显式 nodeId 必须是当前 appliedHead；不静默回退到别的节点导出。
        CropNodeId targetNode = 0;
        if (p.contains("nodeId")) {
            targetNode = GetId(p.value("nodeId"));
        }
        if (targetNode && history.appliedHead != targetNode) {
            panel->SetComplete(id, "Rejected",
                {{"message", QStringLiteral("所选裁切预览节点不是当前预览节点，请先切换到该节点再保存。")}});
            return;
        }
        auto name = p.value("name").toString().trimmed();
        if (name.isEmpty()) {
            name = GetCropRoiName(panel, history,
                targetNode ? targetNode : history.appliedHead);
        }
        CropDocumentRequest request;
        request.action = CropDocumentAction::SaveRoi;
        request.documentId = history.documentId;
        request.requestId = CropHostFeature::CreateRequestId();
        request.target = GetCropTarget();
        request.roiMetadata = RoiMetadata{name.toStdString()};
        const auto catalog=panel->GetSession()->GetRoiDescriptors(true);request.expectedCatalogRevision=catalog.empty()?0:catalog.front().catalogRevision;
        const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),id](CropDocumentOutcome result){
            if(owner)owner->SetComplete(id,result.status==CropEditStatus::Succeeded?"Succeeded":"Failed",
                {{"recipe",GetRefText(result.recipeRevision)},{"failureReason",int(result.failureReason)},
                 {"message",result.status==CropEditStatus::Succeeded?QString():
                     GetCropFailureText(result.failureReason)}});});
        panel->SetAdmission(id,admission.isAccepted);
    },TestPolicy::Compute);
    for (const bool reset : {false, true}) {
        QJsonObject defaults{{"documentId","0"}};
        if (!reset) defaults["revision"] = "";
        panel->AttachAction(reset?"ResetInputSource":"SetInputSource",defaults,[panel,feature,flow,reset](auto id,const auto& p) {
            std::optional<DataRevisionRef> output;
            if (!reset) output = GetRef(p["revision"]);
            const auto accepted = CropHostTestAccess::SetInputSource(*feature, GetId(p["documentId"]), output);
            if (accepted) { flow->isConfirmed = false; flow->baseNode = 0; flow->baseDocument = 0; }
            panel->SetComplete(id,accepted?"Succeeded":"Rejected",{{"message",accepted
                ? (output ? "已设置为裁切输入源。" : "已恢复原始裁切输入源。")
                : "请等待裁切操作完成，并选择当前文档可用的裁切结果。"}});
        },TestPolicy::Change);
    }
    // 对象树“删除结果”：裁切结果由本文档作用域持有，由特性原子退役单个输出；
    // 用户保留绑定与输出绑定同一事务清空；仍被下游/读取器占用时整体拒绝并保留。
    panel->AttachAction("UnloadResult",{{"graphRevision",""}},[panel,feature,flow](auto id,const auto& p){
        DataRevisionRef output;
        try { output=GetRef(GetText(p,"graphRevision")); }
        catch(const std::exception&) { panel->SetComplete(id,"InvalidInput",{{"message",QStringLiteral("所选裁切结果不可读。")}}); return; }
        std::vector<CropRetireBinding> retained;
        if(panel->GetContext().workflow.getResultLifetime){
            const auto lifetime=panel->GetContext().workflow.getResultLifetime(output);
            for(const auto& value:lifetime["bindings"].toArray()){
                const auto entry=value.toObject();const auto name=entry["name"].toString();
                if(!name.startsWith(QStringLiteral("manual.retained.")))continue;
                const auto target=GetRef(entry["target"]);
                if(name!=QStringLiteral("manual.retained.")+GetRefText(target))continue;
                bool valid=false;const auto revision=entry["revision"].toString().toULongLong(&valid);
                if(valid)retained.push_back({name.toStdString(),target,revision});
            }
        }
        std::vector<std::string> blockers;
        const bool retired=CropHostTestAccess::RetirePublishedResult(*feature,output,retained,&blockers);
        QStringList blockerText;
        for(const auto& blocker:blockers)
            blockerText.append(blocker=="DerivedRevision"?QStringLiteral("下游结果"):QString::fromStdString(blocker));
        panel->SetComplete(id,retired?"Succeeded":"Failed",{{"blockers",QJsonArray::fromStringList(blockerText)},
            {"message",retired?QStringLiteral("已删除裁切结果。"):blockerText.isEmpty()
                ?QStringLiteral("所选裁切结果当前无法删除。")
                :QStringLiteral("删除被以下依赖阻止：")+blockerText.join(QStringLiteral("、"))}});
        if(retired){
            flow->isConfirmed=false;
            if(GetDataRevisionRefValid(flow->viewedOutput)&&flow->viewedOutput==output)flow->viewedOutput={};
            panel->Observe();
        }
    },TestPolicy::Change);
    panel->AttachAction("ViewOutput",{{"revision",""}},[panel,flow](auto id,const auto& p){const auto ref=GetRef(p["revision"]);if(!panel->GetSession()->GetImageDescriptor(ref))throw std::invalid_argument("所选裁切结果已不可读");flow->viewedOutput=ref;panel->SetComplete(id,"Observed",{{"output",GetRefText(ref)}});},TestPolicy::Read);
    panel->AttachAction("SelectOutput",{{"revision",""}},[panel,feature,flow](auto id,const auto& p){const auto explicitRef=GetText(p,"revision");panel->SetInput(id,!explicitRef.isEmpty()?GetRef(p["revision"]):GetDataRevisionRefValid(flow->viewedOutput)?flow->viewedOutput:feature->GetState().outputRevision);},TestPolicy::Input,true);
    // 对象树勾选：预览节点切换“该步骤是否叠加在当前预览”，结果节点切换“该结果体数据
    // 是否作为当前工作输入显示”。两者都以 Host 观察状态回读，树端不保留本地显隐真源。
    panel->AttachAction("Visibility",{{"isVisible",true},{"nodeId","0"},{"parentNodeId","0"},
        {"revision",""},{"fallbackRevision",""},{"documentId","0"},{"node","0"}},
        [panel,feature,flow,deadline](auto id,const auto& p) {
        const bool visible=GetBool(p,"isVisible");
        const auto revision=GetText(p,"revision");
        const auto fallback=GetText(p,"fallbackRevision");
        if(!revision.isEmpty()||!fallback.isEmpty()) {
            // 裁切结果：勾选=设为当前工作输入；取消=回到该文档的原始体数据。
            const auto target=visible?revision:fallback;
            if(target.isEmpty()||!panel->GetSession()->GetImageDescriptor(GetRef(target))) {
                panel->SetComplete(id,"Rejected",{{"message",QStringLiteral("所选裁切结果已不可读，无法切换显示。")}});
                return;
            }
            panel->SetInput(id,GetRef(target));
            return;
        }
        const auto history=feature->GetHistory();
        auto target=GetId(p["nodeId"]);
        if(!visible) {
            target=GetId(p["parentNodeId"]);
            if(!target)target=history.rootNodeId;
        }
        if(!history.documentId||!target) {
            panel->SetComplete(id,"Rejected",{{"message",QStringLiteral("请先创建裁切文档。")}});
            return;
        }
        const auto document=history.documentId;const auto root=history.rootNodeId;
        // 勾选=该节点成为后续追加基底；取消=退到父节点，若父为原始状态则回到默认原始体。
        // 显式勾选同样结束页内草稿跟踪：旧页草稿保留为历史分支，新追加以所选节点为父。
        const auto settleBase=[feature,flow,document,root,target,visible] {
            CropHostTestAccess::DetachPageDraft(*feature);
            ++flow->detachedDraftGeneration;
            if(!visible||target==0||target==root){flow->baseNode=0;flow->baseDocument=0;return;}
            flow->baseNode=target;flow->baseDocument=document;
        };
        if(target==history.appliedHead) {
            settleBase();
            panel->SetComplete(id,"Succeeded");
            return;
        }
        CropEditRequest request;request.kind=CropEditKind::Select;request.documentId=document;
        request.nodeId=target;request.requestId=CropHostFeature::CreateRequestId();request.expectedRevision=history.stateRevision;
        flow->historyRequest=id;flow->isConfirmed=false;flow->viewedOutput={};
        const auto admission=feature->SendRequest(request,[owner=QPointer<ModulePanel>(panel),feature,flow,deadline,id,settleBase](CropEditOutcome value) {
            if(!owner||flow->historyRequest!=id)return;
            if(value.status==CropEditStatus::Succeeded) {
                settleBase();
                flow->expectedNode=feature->GetState().history.appliedHead;
                deadline->start(15000);
            } else {
                (void)flow->TakeHistoryRequest();
                owner->SetComplete(id,value.status==CropEditStatus::Cancelled?"Cancelled":"Failed",
                    {{"failureReason",int(value.failureReason)},
                     {"message",value.status==CropEditStatus::Cancelled?QString():
                         GetCropFailureText(value.failureReason)}});
            }
        });
        if(!admission&&flow->historyRequest==id)(void)flow->TakeHistoryRequest();
        panel->SetAdmission(id,admission.isAccepted);
    },TestPolicy::Compute);
    panel->AttachAction("SetMeshInput", {{"plyPath", ""}}, [panel, feature, flow](auto id, const auto& p) {
        vtkNew<vtkPLYReader> reader; const auto path = GetText(p, "plyPath").toUtf8(); reader->SetFileName(path.constData()); reader->Update();
        if (!reader->GetOutput() || !reader->GetOutput()->GetNumberOfPoints()) throw std::invalid_argument("PLY 网格为空");
        const auto accepted = CropHostTestAccess::SetMeshInput(*feature, reader->GetOutput());
        if (accepted) { flow->isConfirmed=false; }
        panel->SetComplete(id, accepted ? "Succeeded" : "Rejected", {{"message", "网格接口输入已设置；体数据引导流程请重新开始裁切"}});
    });
    panel->AttachAction("ClearMeshInput", {}, [panel, feature, flow](auto id, const auto&) {
        const auto accepted = CropHostTestAccess::ClearMeshInput(*feature);
        if (accepted) { flow->isConfirmed=false; }
        panel->SetComplete(id, accepted ? "Succeeded" : "Rejected");
    });
    for(const bool next:{false,true})panel->AttachAction(next?"NextHistoryPage":"FirstHistoryPage",{},[panel,feature,flow,next](auto id,const auto&){
        flow->historyAfter=next?feature->GetHistory(0,flow->historyAfter).nextPageAfter:0;
        panel->SetComplete(id,"Observed");
    },TestPolicy::Read);
    panel->validateAction=[panel,flow,feature](const QString& action,const QJsonObject& p)->QString{
        if (action == "Exit") return {};
        if (flow->documentStop || (flow->opening && flow->opening->closeRequest))
            return "请等待当前裁切文档操作完成。";
        if ((flow->pending || flow->historyRequest) && action!="DiscardPreview" && action!="RestoreSource" && action!="CloseDocument")
            return "请等待当前裁切请求完成。";
        if(action=="Start"||action=="Box"||action=="Plane"||action=="Sphere"||action=="Cylinder"||action=="KeepInside"||action=="RemoveInside")return GetDisplayProblem(panel);
        if(action=="BuildResult") {
            const auto history=feature->GetHistory(); const auto node=GetId(p["nodeId"]);
            if(!flow->isConfirmed || history.documentId!=flow->confirmedDocument || history.appliedHead!=flow->confirmedNode
                || history.stateRevision!=flow->confirmedRevision || (node && node!=flow->confirmedNode) || p["inputRoi"].toString()!=flow->confirmedInputRoi)
                return "请重新确认本次文档、源数据和预览节点，再生成裁切结果。";
        }
        return {};
    };
    panel->observeInBackground=true;
    panel->onObserve=[panel,feature,flow,deadline,discardWhenReady]{
        discardWhenReady();
        const auto input=panel->GetSession()->GetImageDescriptor();const auto current=input?input->dataRevision:DataRevisionRef{};
        if(current!=flow->input){flow->input=current;flow->isConfirmed=false;}
        const auto state=feature->GetState();const auto history=feature->GetHistory(0,flow->historyAfter);const bool framesReady=GetFramesReady(panel);
        // 基底节点只属于产生它的文档；换文档/关闭文档后旧节点身份不再可追加。
        if(flow->baseDocument&&flow->baseDocument!=history.documentId){flow->baseNode=0;flow->baseDocument=0;}
        // 只等真实渲染完成事件：帧未就绪时保持禁用，不用固定超时放行。
        if(flow->isConfirmed && (history.documentId!=flow->confirmedDocument || history.appliedHead!=flow->confirmedNode
            || history.stateRevision!=flow->confirmedRevision || panel->GetActionParameters("BuildResult")["inputRoi"].toString()!=flow->confirmedInputRoi)) flow->isConfirmed=false;
        if(flow->historyRequest&&flow->expectedNode&&framesReady&&state.history.appliedHead==*flow->expectedNode&&state.history.renderedHead==*flow->expectedNode){
            const auto id = flow->TakeHistoryRequest();
            deadline->stop();
            panel->SetComplete(id,"Succeeded",{{"nodeId",QString::number(state.history.appliedHead)},{"message","历史与已呈现画面均已更新。"}});
        }
        QJsonObject disabled;
        const auto displayProblem=GetDisplayProblem(panel);
        if(!displayProblem.isEmpty())for(const auto* action:{"Start","Box","Plane","Sphere","Cylinder","KeepInside","RemoveInside"})disabled[action]=displayProblem;
        const auto openingPhase = flow->opening
            ? CropHostTestAccess::GetOpeningPhase(*feature,flow->opening->document) : CropOpeningPhase::None;
        const auto* openingStage = openingPhase == CropOpeningPhase::Pending ? "Pending"
            : openingPhase == CropOpeningPhase::Active ? "Active"
            : openingPhase == CropOpeningPhase::Closing ? "Closing" : "None";
        const bool busy=flow->pending||flow->historyRequest||flow->documentStop||flow->discard
            ||(flow->opening && flow->opening->closeRequest)||state.isPublishing
            ||state.history.hasPendingEdits||state.history.isDragging;
        // 单飞/发布中/拖动只拦所有动作；视图帧就绪只约束“所见即所确认”的 FinishEditing，
        // 发布与保存基于已提交历史，不再等全部视图呈现。
        if(busy)for(const auto* action:{"Start","Previous","Next","Node","ResetPreview","FinishEditing","PruneSubtree","PruneDescendants","PruneOutsidePaths","BuildResult","SaveRoi"})disabled[action]="请等待当前操作与视图完成。";
        else if(!framesReady)disabled["FinishEditing"]="请等待当前操作与视图完成。";
        // 新历史可先提交、后呈现；此时旧视图的就绪位不能让确认按钮提前可点。
        if(state.history.appliedHead!=state.history.renderedHead)
            disabled["FinishEditing"]="请等待当前裁切预览在所有视图中更新完成。";
        if(!history.documentId)for(const auto* action:{"Box","Plane","Sphere","Cylinder","Previous","Next","Node","BuildResult","SaveRoi","CloseDocument","RestoreSource"})disabled[action]="请先创建裁切文档。";
        if(!GetDataRevisionRefValid(state.outputRevision) && !GetDataRevisionRefValid(flow->viewedOutput))disabled["SelectOutput"]="当前文档没有可用的结果。";
        if(!flow->isConfirmed)disabled["BuildResult"]="请先确认当前裁切预览；切换节点或来源后须重新确认。";
        const auto roiText=panel->GetActionParameters("BuildResult")["inputRoi"].toString();
        const auto roi=roiText.isEmpty()?std::optional<RoiDescriptor>{}:panel->GetSession()->GetRoiDescriptor(GetRef(roiText));
        const bool roiRoot=roi && !roi->metadata.isArchived && roi->definition.source==history.sourceRevision;
        if(!state.history.nodeCount && !roiRoot)disabled["FinishEditing"]="当前路径没有裁切操作；请调整控件，或选择同源 ROI。";
        bool outputMatches=false;
        QJsonArray results, catalogResults, documents;
        const auto selectedSource = history.sourceRevision == current
            ? CropHostTestAccess::GetInputSource(*feature) : std::nullopt;
        // 显式预览节点基底优先：此时“裁切输入源”是节点而非已发布结果。
        const bool baseActive = flow->baseNode != 0 && flow->baseDocument == history.documentId;
        const auto inputOutput = baseActive ? QString()
            : selectedSource ? GetRefText(selectedSource->outputRevision) : GetRefText(current);
        std::map<CropResultId, QJsonObject> published;
        const auto appendResults = [&](const CropHistorySnapshot& document) {
            const bool currentDocument = document.documentId == history.documentId;
            for (const auto& result : document.results) {
                if (result.status != CropResultStatus::Published) continue;
                const auto inputRoi = result.inputRoi ? GetRefText(*result.inputRoi) : QString();
                const auto output = GetRefText(result.outputRevision);
                const auto parentOutput = CropHostTestAccess::GetParentOutput(*feature, document.documentId, result.nodeId);
                const auto shape = CropHostTestAccess::GetNodeShape(*feature, document.documentId, result.nodeId);
                QString mode = QStringLiteral("ROI模式");
                if (!result.inputRoi && shape) {
                    switch (*shape) {
                    case CropShape::Box: mode = QStringLiteral("盒形模式"); break;
                    case CropShape::Plane: mode = QStringLiteral("平面模式"); break;
                    case CropShape::Sphere: mode = QStringLiteral("球形模式"); break;
                    case CropShape::Cylinder: mode = QStringLiteral("圆柱模式"); break;
                    }
                }
                const auto source = GetRefText(result.sourceRevision);
                const QJsonObject entry{{"node",QString::number(result.nodeId)},{"output",output},
                    {"source",source},{"inputRoi",inputRoi},{"parentOutput",parentOutput ? GetRefText(*parentOutput) : source},
                    {"mode",mode},{"documentId",QString::number(document.documentId)},
                    {"canSetInputSource",currentDocument && !result.inputRoi},
                    {"isPinnedInput",selectedSource && selectedSource->outputRevision == result.outputRevision},
                    {"isInputSource",output == inputOutput}};
                published.emplace(result.resultId, entry);
                if (!currentDocument) continue;
                results.append(entry);
                if (result.outputRevision == state.outputRevision)
                    outputMatches = result.nodeId == (roiRoot ? history.rootNodeId : history.appliedHead)
                        && inputRoi == roiText && result.sourceRevision == history.sourceRevision;
            }
        };
        if (history.documentId) appendResults(history);
        for (const auto document : feature->GetDocuments()) {
            documents.append(QString::number(document));
            if (document != history.documentId) appendResults(feature->GetHistory(document));
        }
        QSet<QString> seenOutputs;
        QString inputSourceTitle;
        for (auto& [resultId, entry] : published) {
            const auto output = entry["output"].toString();
            if (seenOutputs.contains(output)) continue;
            seenOutputs.insert(output);
            const auto mode = entry.take("mode").toString();
            auto& title=flow->publishedTitles[output];
            if(title.isEmpty())title=QStringLiteral("%1 %2").arg(mode).arg(++flow->publishedModeCounts[mode]);
            entry["title"] = title;
            if (output == inputOutput) inputSourceTitle = title;
            catalogResults.append(entry);
        }
        QJsonArray nodes;for(const auto& node:history.nodes)nodes.append(QJsonObject{{"nodeId",QString::number(node.nodeId)},{"parentNodeId",QString::number(node.parentNodeId)}});
        QJsonArray appliedPath;
        for(const auto node:CropHostTestAccess::GetAppliedPath(*feature))appliedPath.append(QString::number(node));
        QString rootNode;
        for(const auto& node:history.nodes)if(!node.parentNodeId){rootNode=QString::number(node.nodeId);break;}
        QJsonObject appliedOperation;
        for (const auto& node : history.nodes) if (node.nodeId == history.appliedHead && node.operation) {
            const auto& op = *node.operation;
            const auto shape = op.geometryType == CropShape::Box ? "Box" : op.geometryType == CropShape::Plane ? "Plane"
                : op.geometryType == CropShape::Sphere ? "Sphere" : "Cylinder";
            appliedOperation = {{"shape", shape}, {"removalMode", int(op.removalMode)},
                {"matrix", GetValues(op.boxToInputModelMatrix)},
                {"center", GetValues(op.geometryType == CropShape::Plane ? op.planeCenterInInputModel : op.centerInInputModel)},
                {"axis", GetValues(op.geometryType == CropShape::Plane ? op.planeNormalInInputModel : op.axisInInputModel)},
                {"radius", op.radius}, {"height", op.height}};
        }
        panel->SetState({{"openingStage",QString::fromLatin1(openingStage)},
            {"previewDisplayProblem",displayProblem},
            {"openingDocumentId",QString::number(flow->opening ? flow->opening->document : 0)},
            {"nextPageAfter",QString::number(history.nextPageAfter)},{"documents",documents},{"documentId",QString::number(history.documentId)},{"nodes",nodes},
            {"requestedHead",QString::number(state.history.requestedHead)},
            {"appliedHead",QString::number(state.history.appliedHead)},{"renderedHead",QString::number(state.history.renderedHead)},
            {"isActive",state.isActive},{"isBusy",busy},{"nodeCount",QString::number(state.history.nodeCount)},{"operationCount",QString::number(state.history.operationCount)},
            {"framesReady",framesReady},{"editMode",int(state.history.editMode)},{"isConfirmed",flow->isConfirmed},{"source",GetDataRevisionRefValid(history.sourceRevision)?GetRefText(history.sourceRevision):QString()},{"output",GetDataRevisionRefValid(state.outputRevision)?GetRefText(state.outputRevision):QString()},
            {"documentStatus",int(state.documentStatus)},{"failureReason",int(state.failureReason)},{"blockerCount",int(state.blockers.size())},{"disabled",disabled},
            {"outputMatchesPreview",outputMatches},{"viewingOutput",GetDataRevisionRefValid(flow->viewedOutput)},{"viewedOutput",GetDataRevisionRefValid(flow->viewedOutput)?GetRefText(flow->viewedOutput):QString()},
            {"hasCurrentPreview",state.history.nodeCount>0 || roiRoot},{"roiOnly",roiRoot},{"results",results},{"catalogResults",catalogResults},
            {"inputSourceNode",QString::number(selectedSource?selectedSource->nodeId:history.rootNodeId)},
            {"inputSourceOutput",selectedSource?GetRefText(selectedSource->outputRevision):QString()},
            {"inputSourceTitle",inputSourceTitle},
            {"appliedPath",appliedPath},{"rootNodeId",rootNode.isEmpty()?QString::number(history.rootNodeId):rootNode},
            {"cropBaseNode",QString::number(flow->baseNode)},{"cropBaseDocument",QString::number(flow->baseDocument)},
            {"appliedPageDraftAnchor",QString::number(CropHostTestAccess::GetAppliedPageDraftAnchor(*feature))},
            {"appliedOperation",appliedOperation},
            {"detachedDraftGeneration",QString::number(flow->detachedDraftGeneration)}});
    };
    panel->onStop=[panel]{panel->SendAction("RestoreSource",{});};
    panel->onSessionClosing=[panel] {
        if (panel->onCropDocumentStopping) panel->onCropDocumentStopping();
    };
    panel->stopDescription="返回源体、结束预览并尝试释放本次裁切输出；下游仍引用时保留结果。已有生成任务需要先结束，此动作不是单独的取消生成操作。";
    panel->getGrayScope=[panel,feature,flow] {
        GrayStatisticsScope scope;const auto state=feature->GetState();const auto history=feature->GetHistory();
        if(GetDataRevisionRefValid(flow->viewedOutput)){scope.source=flow->viewedOutput;scope.title="正在查看的裁切结果";scope.key=GetRefText(flow->viewedOutput);return scope;}
        if(!history.documentId)return scope;
        const auto roi=panel->GetActionParameters("BuildResult")["inputRoi"].toString();
        if(!roi.isEmpty()) {scope.source=history.sourceRevision;scope.roi=GetRef(roi);
            scope.title="用于生成裁切结果的已有区域灰度分布";scope.description="区域 ∩ 文档源有效范围；交互裁切历史不叠加";return scope;}
        if(!state.history.nodeCount)return scope;
        scope.source=history.sourceRevision;scope.title="当前裁切预览保留区的灰度分布";
        scope.key=QString("preview:%1:%2:%3").arg(history.documentId).arg(history.renderedHead).arg(history.stateRevision);
        scope.description=QString("预览文档 %1 · 节点 %2 · 确定保留区 ∩ 源有效域；边界带与无法保证精度的样本单列排除").arg(history.documentId).arg(history.renderedHead);
        if(!roi.isEmpty())scope.roi=GetRef(roi);
        if(!state.history.nodeCount)return scope;
        scope.filter=[feature,document=history.documentId,node=history.renderedHead,revision=history.stateRevision](const auto& points) {
            const auto precision=feature->GetPreviewPrecision(document,"primary-3d",points);
            if(precision.failureReason!=CropFailure::None || precision.renderedHead!=node || precision.stateRevision!=revision)throw std::runtime_error("预览节点或已呈现范围已变化，等待重新统计");
            std::vector<bool> kept;kept.reserve(precision.samples.size());for(auto value:precision.samples)kept.push_back(value==CropPointClassification::Kept);return kept;
        };
        return scope;
    };
    return panel;
}
}
