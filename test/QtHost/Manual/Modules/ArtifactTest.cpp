// 测试用途：通过伪影页面测试环形校正、扩散、候选发布与校正数据选择。
#include "ModuleFactories.h"
#include "Support/ReferenceDataSource.h"
#include "Support/RoiSelection.h"
#include "Host/ArtifactReductionHostFeature.h"
#include <algorithm>
namespace Manual {
namespace {
QString GetArtifactErrorText(ArtifactError error)
{
    switch (error) {
    case ArtifactError::None: return {};
    case ArtifactError::Unavailable: return "伪影功能当前不可用";
    case ArtifactError::WrongThread: return "请求未在会话所属线程执行";
    case ArtifactError::Busy: return "已有伪影任务或候选，请先完成、发布或丢弃";
    case ArtifactError::InvalidRequest: return "伪影参数无效，请检查灰度范围、阈值、迭代次数和超时";
    case ArtifactError::InvalidData: return "输入数据或掩码网格不匹配";
    case ArtifactError::UnsupportedType: return "当前数据类型不支持伪影校正";
    case ArtifactError::SourceChanged: return "计算期间源数据已变化";
    case ArtifactError::TooLarge: return "工作集或单次发布超过本次显式测试预算，请检查所设上限";
    case ArtifactError::Cancelled: return "伪影任务已取消";
    case ArtifactError::TimedOut: return "伪影计算超过所设超时";
    case ArtifactError::InsufficientEvidence: return "校正质量检查未通过，不能发布候选";
    case ArtifactError::CommitFailed: return "校正结果发布失败";
    case ArtifactError::UnsupportedGeometry: return "环形几何不受支持：中心应位于截面内部，并为环宽保留足够半径";
    case ArtifactError::UnsupportedValidity: return "当前有效性掩码不受支持";
    case ArtifactError::KernelFailed: return "伪影算法内核执行失败";
    }
    return "未知伪影错误";
}
QJsonObject GetArtifact(const ArtifactState& state)
{
    const auto& q = state.quality;
    return {{"status", static_cast<int>(state.status)}, {"errorCode", static_cast<int>(state.error)}, {"message", GetArtifactErrorText(state.error)},
        {"requestId", QString::number(state.requestId)}, {"progressPercent", static_cast<int>(state.progressPercent)},
        {"requiredBytes", QString::number(state.requiredBytes)}, {"publishedBytes", QString::number(state.publishedBytes)},
        {"commitStatus", static_cast<int>(state.commitStatus)},
        {"correctedVolume", state.correctedVolume ? GetRefText(*state.correctedVolume) : QString()},
        {"qualityReport", state.qualityReport ? GetRefText(*state.qualityReport) : QString()},
        {"quality", QJsonObject{{"validCount", QString::number(q.validCount)}, {"changedCount", QString::number(q.changedCount)},
            {"meanBefore", q.meanBefore}, {"meanAfter", q.meanAfter}, {"meanDelta", q.meanDelta},
            {"rmsDelta", q.rmsDelta}, {"maxDelta", q.maxDelta}, {"materialCount", QString::number(q.materialCount)},
            {"hasMaterial", q.hasMaterial}, {"materialMeanBefore", q.materialMeanBefore}, {"materialMeanAfter", q.materialMeanAfter},
            {"materialStdBefore", q.materialStdBefore}, {"materialStdAfter", q.materialStdAfter},
            {"gradientDeltaRms", q.gradientDeltaRms}, {"ringCorrectionRms", q.ringCorrectionRms}, {"fidelityVerified", q.fidelityVerified}}}};
}
int GetInt(const QJsonObject& p, const char* key)
{
    const auto value = GetNumber(p, key);
    if (value != std::trunc(value) || value < 0 || value > 1000000) throw std::invalid_argument("整数参数越界");
    return static_cast<int>(value);
}
}
ModulePanel* CreateArtifactTest(TestContext context, std::shared_ptr<ArtifactReductionHostFeature> feature, QWidget* parent)
{
    auto* panel = new ModulePanel(context, "Artifact", parent);
    struct Pending { std::uint64_t operation = 0,binding=0; DataRevisionRef source; DataRevisionRef output; ArtifactInputMode mode=ArtifactInputMode::CurrentPrimary; QString action; QJsonObject parameters; };
    auto pending = std::make_shared<Pending>();
    const auto defaults = GetJson(R"({"source":"current","processingRoi":"","protectionRoi":"","qualityRoi":"","timeoutMs":null,"ring":{"axis":2,"centerIndex":null,"threshMin":0,"threshMax":1,"threshold":1,"angularMin":30,"ringWidth":3,"mode":"Wrap","strength":1,"maxCorrection":1},"diffusion":{"iterations":4,"threshold":1,"factor":0.25,"slabDepth":8}})");
    const auto prepare=[panel,feature,pending](std::uint64_t id,const QJsonObject& p,const QString& combination) {
            ArtifactRequest prepare;
            if (GetText(p, "source") == "current") {
                const auto descriptor = panel->GetSession()->GetImageDescriptor();
                if (!descriptor) throw std::invalid_argument("未加载输入");
                prepare.source = descriptor->dataRevision;
            } else { prepare.source = GetRef(p["source"]); prepare.inputMode = ArtifactInputMode::ExplicitRevision; }
            prepare.processingRoi = GetSelectedRoi(*panel->GetSession(), p["processingRoi"], prepare.source);
            prepare.protectionRoi = GetSelectedRoi(*panel->GetSession(), p["protectionRoi"], prepare.source);
            prepare.qualityRoi = GetSelectedRoi(*panel->GetSession(), p["qualityRoi"], prepare.source);
            if (!p["timeoutMs"].isNull()) prepare.timeoutMs = GetInt(p, "timeoutMs");
            if (combination != "Diffusion") {
                const auto r = p["ring"].toObject();
                ArtifactRingParams ring;
                ring.axis = GetInt(r, "axis");
                if (ring.axis > 2) throw std::invalid_argument("处理轴必须为 0、1 或 2");
                if (r["centerIndex"].isNull()) {
                    const auto input = panel->GetSession()->GetImageDescriptor();
                    if (!input || input->dataRevision != prepare.source) throw std::invalid_argument("自动中心需要先将该源数据选为当前输入，或显式提供截面中心");
                    int coordinate = 0;
                    for (int axis = 0; axis < 3; ++axis) if (axis != ring.axis) ring.centerIndex[coordinate++] = (static_cast<double>(input->extent[axis*2]) + input->extent[axis*2+1])*0.5;
                } else ring.centerIndex = GetArray<double, 2>(r["centerIndex"]);
                ring.threshMin = GetNumber(r, "threshMin"); ring.threshMax = GetNumber(r, "threshMax");
                ring.threshold = GetNumber(r, "threshold"); ring.angularMin = GetInt(r, "angularMin");
                ring.ringWidth = GetInt(r, "ringWidth"); ring.strength = GetNumber(r, "strength");
                ring.maxCorrection = GetNumber(r, "maxCorrection");
                ring.mode = GetEnum<ArtifactRingMode>(r, "mode", {{"Wrap", ArtifactRingMode::Wrap}, {"Reflect", ArtifactRingMode::Reflect}});
                prepare.ring = ring;
            }
            if (combination != "Ring") {
                const auto d = p["diffusion"].toObject();
                prepare.diffusion = ArtifactDiffusionParams{GetInt(d, "iterations"), GetNumber(d, "threshold"), GetNumber(d, "factor"), GetInt(d, "slabDepth")};
            }
            ArtifactHostRequest request; request.action = ArtifactAction::Prepare; request.prepare = prepare;
            QJsonObject detail{{"workingBudgetBytes", QString::number(panel->GetContext().workflow.resources.workingBytes)}, {"publishBudgetBytes", QString::number(panel->GetContext().workflow.resources.publishBytes)}};
            if (prepare.ring) detail["ringCenterIndex"] = GetValues(prepare.ring->centerIndex);
            const auto admission = feature->SendRequest(std::move(request));
            if (admission.error == ArtifactError::None) { pending->operation = id; pending->source = prepare.source; pending->output = {};pending->mode=prepare.inputMode;pending->action=combination;pending->parameters=p;
                const auto input=panel->GetSession()->GetImageDescriptor();pending->binding=input?input->bindingRevision:0; }
            detail["errorCode"] = static_cast<int>(admission.error); detail["message"] = GetArtifactErrorText(admission.error);
            detail["requestId"] = QString::number(admission.requestId);
            panel->SetAdmission(id, admission.error == ArtifactError::None, detail);
    };
    for (const QString combination : {QString("Ring"), QString("Diffusion"), QString("Combined")}) {
        auto parameters=defaults;if(combination=="Ring")parameters.remove("diffusion");if(combination=="Diffusion")parameters.remove("ring");
        panel->AttachAction(combination,parameters,[prepare,combination](auto id,const auto& p){prepare(id,p,combination);},TestPolicy::Compute,true);
    }
    panel->AttachAction("Recompute",{},[panel,feature,pending,prepare](auto id,const auto&) {
        if(pending->action.isEmpty())throw std::invalid_argument("没有可重新计算的候选方法");
        const auto params=pending->parameters;ArtifactHostRequest discard;discard.action=ArtifactAction::Discard;
        const auto admission=feature->SendRequest(discard);if(admission.error!=ArtifactError::None){panel->SetComplete(id,"Rejected",GetArtifact(feature->GetState()));return;}
        prepare(id,params,pending->action);
    },TestPolicy::Compute,true);
    for (const auto& action : std::vector<std::pair<QString, ArtifactAction>>{
        {"Cancel", ArtifactAction::Cancel}, {"Discard", ArtifactAction::Discard}, {"Commit", ArtifactAction::Commit}}) {
        panel->AttachAction(action.first, action.second == ArtifactAction::Commit ? QJsonObject{{"requestId", "current"}} : QJsonObject{},
            [panel, feature, pending, action](auto id, const auto& p) {
                ArtifactHostRequest request; request.action = action.second;
                if (request.action == ArtifactAction::Commit)
                    request.requestId = GetText(p, "requestId") == "current" ? feature->GetState().requestId : GetId(p["requestId"]);
                const auto admission = feature->SendRequest(request);
                const auto state = feature->GetState();
                if (admission.error == ArtifactError::None && request.action == ArtifactAction::Commit && state.correctedVolume)
                    pending->output = *state.correctedVolume;
                auto result = GetArtifact(state);
                result["source"]=GetDataRevisionRefValid(pending->source)?GetRefText(pending->source):QString();
                if (admission.error != ArtifactError::None) { result["errorCode"] = static_cast<int>(admission.error); result["message"] = GetArtifactErrorText(admission.error); }
                panel->SetComplete(id, admission.error != ArtifactError::None ? "Rejected"
                    : request.action == ArtifactAction::Commit ? "Published" : "Accepted", result);
            }, action.second == ArtifactAction::Cancel ? TestPolicy::Stop : TestPolicy::Change);
    }
    for (const bool restore : {false, true}) panel->AttachAction(restore ? "RestoreSource" : "SelectOutput", {},
        [panel, pending, restore](auto id, const auto&) {
            const auto ref = restore ? pending->source : pending->output;
            if (!GetDataRevisionRefValid(ref)) throw std::invalid_argument("当前没有可选择的修订");
            panel->SetInput(id, ref);
        }, TestPolicy::Input, true);
    panel->onObserve = [panel, feature, pending] {
        const auto state = feature->GetState();
        auto summary = GetArtifact(state);
        const auto input = panel->GetSession()->GetImageDescriptor();
        summary["isBusy"] = state.status == ArtifactStatus::Running || state.status == ArtifactStatus::Cancelling;
        summary["hasCandidate"] = state.status == ArtifactStatus::Ready;
        summary["isCandidateCurrent"] = pending->mode==ArtifactInputMode::ExplicitRevision ? panel->GetSession()->GetImageDescriptor(pending->source).has_value()
            : input && input->dataRevision == pending->source && input->bindingRevision==pending->binding;
        summary["source"] = GetDataRevisionRefValid(pending->source)?GetRefText(pending->source):QString(); summary["output"] = GetDataRevisionRefValid(pending->output)?GetRefText(pending->output):QString();
        summary["candidateMode"]=pending->mode==ArtifactInputMode::CurrentPrimary?"CurrentPrimary":"ExplicitRevision";summary["candidateBindingRevision"]=QString::number(pending->binding);
        summary["canSelectOutput"] = input && GetDataRevisionRefValid(pending->output) && input->dataRevision != pending->output;
        summary["isOutputCurrent"] = input && GetDataRevisionRefValid(pending->output) && input->dataRevision == pending->output;
        summary["displayedVolume"] = input ? GetRefText(input->dataRevision) : QString();
        QJsonArray views;
        for (const auto& view:panel->GetSession()->GetRenderViewStates())
            views.append(QJsonObject{{"view",QString::fromStdString(view.id)},
                {"opacity",view.material.opacity},{"iso",view.isoThreshold},
                {"cursorWorld",GetValues(view.cursorWorld)}});
        summary["displaySettings"]=views;
        if (pending->operation && state.status != ArtifactStatus::Running && state.status != ArtifactStatus::Cancelling) {
            panel->SetComplete(pending->operation, state.status == ArtifactStatus::Ready ? "Ready"
                : state.error == ArtifactError::Cancelled ? "Cancelled" : "Failed", summary);
            pending->operation = 0;
        }
        panel->SetState(summary);
    };
    panel->getAlgorithmProgress = [feature](const QString& requestId) -> std::optional<double> {
        const auto state = feature->GetState();
        if (requestId != QString::number(state.requestId)) return std::nullopt;
        return state.progressPercent / 100.0;
    };
    panel->onStop = [panel] { panel->SendAction("Cancel", {}); };
    panel->onStatistics=[panel,feature,pending] {
        const auto state=feature->GetState();if(state.status!=ArtifactStatus::Ready)return false;
        const auto source=panel->GetSession()->GetImageDescriptor(pending->source);if(!source)return false;
        std::size_t voxels=1;for(auto side:source->dims)voxels*=static_cast<std::size_t>(side);
        const auto stride=ReferenceDataSource::GetGraySampleStride(voxels,source->dims);const auto total=(voxels+stride-1)/stride;
        panel->GetStatisticsWidget()->StartHistogram("candidate:"+QString::number(state.requestId),"校正候选与源数据的灰度对照","原始灰度","抽样频数（蓝：源，橙：候选）",
            [feature,request=state.requestId,source=pending->source,stride,total](std::size_t offset) {
                const auto count=std::min<std::size_t>(4096,total-offset);const auto pairs=feature->GetCandidateSamples(request,offset*stride,stride,count);
                if(!pairs)throw std::runtime_error("候选已发布、丢弃或来源不可读，旧候选统计已停止");
                StatisticsSamples result;result.total=total;result.next=offset+count;result.excluded=count-pairs->size();
                result.description="固定源 "+GetRefText(source)+QString(" · 候选请求 %1 · 规则抽样步长 %2 · 源有效域；质量统计不能单独证明保真").arg(request).arg(stride);
                for(const auto& pair:*pairs){result.values.push_back(pair[0]);result.groups.push_back(0);result.values.push_back(pair[1]);result.groups.push_back(1);}return result;
            });
        const auto& q=state.quality;panel->GetStatisticsWidget()->SetTable({"质量量值","源数据","候选"},QJsonArray{
            QJsonArray{"整体均值",q.meanBefore,q.meanAfter},QJsonArray{"材料均值",q.hasMaterial ? QJsonValue(q.materialMeanBefore):QJsonValue(),q.hasMaterial ? QJsonValue(q.materialMeanAfter):QJsonValue()},
            QJsonArray{"材料标准差",q.hasMaterial ? QJsonValue(q.materialStdBefore):QJsonValue(),q.hasMaterial ? QJsonValue(q.materialStdAfter):QJsonValue()}});
        return true;
    };
    return panel;
}
}
