#include "ModulePanel.h"
#include "Support/BusinessStep.h"
#include "Support/ParameterEditor.h"
#include "Support/UiText.h"
#include "Support/ActionPolicy.h"
#include <QGridLayout>
#include <QPushButton>
#include <QPointer>
#include <QTreeWidget>
#include <QTabWidget>
#include <QSignalBlocker>
#include <QToolButton>
#include <algorithm>
#include <cmath>
namespace Manual {
QJsonObject ModulePanel::GetActionParameters(const QString& action) const
{
    const auto* form=GetParameterEditor(action);
    return form ? form->GetValue().toObject() : QJsonObject{};
}
void ModulePanel::SendBusinessAction(const QString& action, bool usesOutput, Completion onComplete)
{
    try {
    if (action.startsWith("Open") && !m_entries.count(action)) {
        const auto module=action.mid(4);
        if(m_context.workflow.onNavigate) m_context.workflow.onNavigate(module,
            module=="Data" ? "Load" : module=="Roi" ? "Begin" : module=="Surface" ? "Determine" : "Start",{});
        return;
    }
    if(!m_entries.count(action)) return;
    auto params=GetActionParameters(action);
    // 孔隙结果页隐藏检测阈值控件，Evaluate 表单里的阈值键被判为不适用并洗回 schema
    // 默认值（0.5/null）。业务分派必须以 Start 当前生效参数覆盖，否则后端会因
    // 检测参数与当前结果不一致拒绝统计；用户改了 Start 未重跑时继承新草稿，
    // 后端仍会正常拒绝过时统计。
    if (m_name == "Gap" && action == "Evaluate") {
        const auto start = GetActionParameters("Start");
        const auto mode = start.value("isoMode").toString();
        if (!mode.isEmpty()) params["isoMode"] = mode;
        const auto copyNumber = [&](const char* key) {
            const auto value = start.value(key);
            if (value.isDouble() || value.isString()) params[key] = value;
        };
        copyNumber("backgroundMean");
        copyNumber("materialMean");
        // 两个阈值表示都必须保留为 schema 的完整键：GapTest 对 dataRangeRatio 使用
        // 严格 GetNumber，删除互斥键会在动作分发处抛“需要有限数字”。非当前模式的
        // 键保留 Evaluate 原有的有限默认（0.5/null），与 Start 表单的完整 schema 一致。
        copyNumber("dataRangeRatio");
        copyNumber("absoluteIsoValue");
    }
    if(m_name=="Crop" && action=="BuildResult" && params["inputRoi"].toString().isEmpty())params["nodeId"]=m_observed["appliedHead"];
    m_currentAction=action;
    if(m_forms.count(action) && m_forms.at(action)->GetHasInputs())m_parameterAction=action;
    if(m_name=="Surface" && (action=="Preview" || action=="Determine")) params=GetActionParameters("GlobalAutomatic");
    if(!usesOutput) {
        // 参数切换只打开草稿；无参数命令立即发出。阶段主动作始终使用该动作自己的表单。
        SendAction(action,params,std::move(onComplete));
        if(QStringList{"Result","Defects","InspectionResult","DeviationResult","VoxelVolumeResult"}.contains(action) && m_context.workflow.onShowStatistics)m_context.workflow.onShowStatistics(m_name);
        return;
    }
    const auto input=GetSession()->GetImageDescriptor();
    if(!input) return;
    const auto owner=QPointer<ModulePanel>(this);
    const auto operation=std::make_shared<std::uint64_t>(0);
    *operation=SendAction(action,params,[owner,operation,action,source=input->dataRevision,binding=input->bindingRevision,
        onComplete=std::move(onComplete)](const QString& status,const QJsonObject& result) {
        // 页面/调用者的终态回执先到，输出自动采用失败也不吞掉失败原因。
        if(onComplete)onComplete(status,result);
        if(!owner || owner->m_context.workflow.GetIsClosing() || status!="Published") return;
        const auto target=result["output"].isString() ? result["output"].toString() : result["correctedVolume"].toString();
        if(target.isEmpty()) return;
        const auto current=owner->GetSession()->GetImageDescriptor();
        const auto record=owner->m_context.records.GetRecord(*operation);
        const auto completed=record["current"].toObject();
        const auto completedBinding=completed["bindingRevision"].toString().toULongLong();
        const bool sourceAtCompletion=completed["available"].toBool() && completed["dataRevision"].toString()==GetRefText(source);
        // 裁剪重复发布会在同一事务中恢复源绑定；以该次完成值区分自身恢复和后来选择。
        const bool ownRestore=owner->m_name=="Crop" && action=="BuildResult" && result["source"].toString()==GetRefText(source)
            && completedBinding>binding && completedBinding-binding==1;
        // 发布与采用仍是两个真实事务。迟到发布不得把用户后来选择的输入覆盖回去。
        if(!sourceAtCompletion || (!ownRestore && completedBinding!=binding) || !current
            || current->dataRevision!=source || current->bindingRevision!=completedBinding) {
            owner->m_executionMessage->setText("结果已发布；当前输入已变化，自动采用未执行。可查看结果并显式选择使用。");
            owner->m_executionMessage->show();
            // 与 SetComplete 相同：提示可见后重算底栏高度，避免被 maximumHeight 裁剪。
            owner->SetCommandHeight();
            owner->Observe(); return;
        }
        owner->SendAction("UseData",{{"graphRevision",target}});
    });
    } catch(const std::exception& error){SetState({{"inputError",QString::fromUtf8(error.what())}});}
}
void ModulePanel::RefreshStatistics()
{
    try {
        if(!m_statistics->isVisible() || m_context.workflow.GetIsClosing())return;
        if(m_name=="Rotation") {
            m_statistics->SetMessage("模型姿态与变换历史","世界轴、世界中心和模型姿态独立于相机与计量对齐；此业务不使用灰度直方图。");
            m_statistics->SetTable({"量值","状态"},QJsonArray{QJsonArray{"旋转启用",m_observed["isEnabled"].toBool()?"是":"否"},QJsonArray{"可撤销记录",m_observed["undoCount"]}});
            return;
        }
        if(onStatistics && onStatistics())return;
        m_statistics->SetMessage("分析结果","当前工具尚无可显示结果，请执行主操作或查看场景。");
    } catch(const std::exception& error) {m_statistics->SetMessage("分析结果不可用",QString::fromUtf8(error.what()));}
}
void ModulePanel::RefreshGrayStatistics()
{
    try {
    if(!m_grayStatistics->isVisible() || m_context.workflow.GetIsClosing())return;
    if(onGrayStatistics && onGrayStatistics())return;
    const auto input=GetSession()->GetImageDescriptor();
    if(!input){m_grayStatistics->SetMessage("灰度分布","尚无当前输入。");return;}
    auto source=input->dataRevision;DataRevisionRef roi;
    if(m_name=="Crop" && m_observed["viewingOutput"].toBool() && !m_observed["output"].toString().isEmpty()) source=GetRef(m_observed["output"]);
    if(m_name=="Artifact" && m_observed["canSelectOutput"].toBool()) source=GetRef(m_observed["output"]);
    if(m_name=="Roi" && m_observed["isRoiCurrent"].toBool())roi=GetRef(m_observed["committedRoi"]);
    auto scope=getGrayScope ? getGrayScope() : GrayStatisticsScope{};
    if(GetDataRevisionRefValid(scope.source)){source=scope.source;roi=scope.roi;}
    const auto displayView=m_observed["displayView"].toString(),displayMode=m_observed["displayModeName"].toString(),parameterAction=m_parameterAction;
    const auto displayTarget=m_name=="View"?GetSession()->GetRenderViewState({displayView.toStdString()}):std::optional<HostRenderViewState>{};
    const auto targetStamp=displayTarget?GetRefText(displayTarget->dataRevision)+":"+QString::number(displayTarget->bindingRevision)+":"+QString::number(static_cast<int>(displayTarget->viewMode)):QString();
    const auto interactionContext=QString("input=%1;source=%2;roi=%3;scope=%4;view=%5;mode=%6;action=%7").arg(GetRefText(input->dataRevision),GetRefText(source),GetRefText(roi),scope.key,displayView,displayMode,parameterAction)+";target="+targetStamp;
    m_grayStatistics->SetInteractionContext(interactionContext);
    const auto read=m_context.workflow.readGraySamples;
    if(!read){m_grayStatistics->SetMessage("灰度分布","当前构建没有统计读取器。");return;}
    const auto owner=QPointer<ModulePanel>(this);
    // 只有零件/壁厚页把背景/材料标线当作可编辑的业务输入；显示页不再自己
    // 估一遍峰值（会与后端默认值矛盾），只显示后端已应用状态给出的标线。
    m_grayStatistics->SetDerivedGrayMarkers(m_name=="Part" || m_name=="Wall");
    // 灰度直方图横轴取当前输入数据的 scalarRange；看的是输出/历史修订时才回退到样本极值。
    const auto gapRange = m_name == "Gap" ? GetGapScalarRange(*input) : std::nullopt;
    if (m_name == "Gap" && !gapRange) {
        m_grayStatistics->SetMessage("灰度分布", "孔隙分析的输入没有可用灰度范围。");
        return;
    }
    const std::array<double, 2> axisRange = gapRange
        ? std::array<double, 2>{(*gapRange)[0], (*gapRange)[1]} : input->scalarRange;
    const bool axisFromInput = source == input->dataRevision
        && std::isfinite(axisRange[0]) && axisRange[1] > axisRange[0];
    m_grayStatistics->StartHistogram(GetRefText(source)+":"+GetRefText(roi)+":"+scope.key,scope.title.isEmpty() ? GetDataRevisionRefValid(roi) ? "正式 ROI 的有效灰度分布" : m_name=="Crop" && m_observed["viewingOutput"].toBool() ? "所看裁剪结果的有效灰度分布" : "当前输入有效域的灰度分布" : scope.title,
        "原始灰度（未自动标定为 HU）","体素数量",[owner,read,source,roi,scope](auto offset){
            if(!owner || owner->m_context.workflow.GetIsClosing())throw std::runtime_error("会话已停止");auto result=read(source,roi,offset,scope.filter);result.description+=" · "+scope.description;return result;
        },
        axisFromInput ? std::optional<std::array<double,2>>{axisRange} : std::nullopt);
    if(!m_grayStatistics->onInterval) m_grayStatistics->onInterval=[owner](double low,double high) {
        if(!owner)return;
        if(owner->m_name=="Part") owner->SetParameterPatch("Start",{{"threshold",(low+high)*0.5}});
        else if(owner->m_name=="Surface")owner->SetParameterPatch("GlobalAutomatic",{{"initialIsoValue",(low+high)*0.5}});
        else if(owner->m_name=="Gap")owner->SetParameterPatch("Start",{{"isoMode","AbsoluteValue"},{"absoluteIsoValue",(low+high)*0.5}});
        else if(owner->m_name=="Roi" && QStringList{"Threshold","Grow"}.contains(owner->m_parameterAction))owner->SetParameterPatch(owner->m_parameterAction,{{"grayRange",QJsonArray{low,high}}});
        else if(owner->m_name=="View") {
            const auto intent=owner->m_grayStatistics->GetInteractionMode();
            if(intent=="设置等值阈值")owner->SetParameterPatch("Set",{{"iso",(low+high)*0.5}});
            else if (intent == "设置窗宽窗位") {
                const auto target = owner->m_observed["displayView"].toString();
                if (!target.startsWith("slice-") || !std::isfinite(low) || !std::isfinite(high) || !(high > low)) return;
                const auto session = owner->GetSession();
                const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
                const auto state = session ? session->GetRenderViewState({target.toStdString()}) : std::optional<HostRenderViewState>{};
                if (!input || !state || state->dataRevision != input->dataRevision) return;
                owner->SendAction("Set", {{"viewId", target}, {"windowLevel", QJsonArray{high - low, low + (high - low) * 0.5}}});
                return;
            }
            else if(intent=="添加透明度节点") {
                auto transfer=owner->GetActionParameters("Set")["transfer"].toObject();if(transfer.isEmpty())transfer=owner->m_observed["appliedDisplay"].toObject()["transfer"].toObject();
                auto nodes=transfer["opacityNodes"].toArray();const auto value=(low+high)*0.5;bool inserted=false;
                for(int i=0;i<nodes.size();++i)if(nodes[i].toArray()[0].toDouble()==value){inserted=true;break;}else if(nodes[i].toArray()[0].toDouble()>value){nodes.insert(i,QJsonArray{value,0.5});inserted=true;break;}
                if(!inserted)nodes.append(QJsonArray{value,0.5});transfer["opacityNodes"]=nodes;owner->SetParameterPatch("Set",{{"transfer",transfer}});
            }
        }
        if(owner->onMessage)owner->onMessage("已选统计区间；通过主动作提交。");
    };
    if(m_name=="View") {
        const auto mode=m_observed["displayModeName"].toString();
        m_grayStatistics->SetTransferEditing(owner && owner->IsTransferMode());
        if(owner && owner->IsTransferMode()) {
            m_grayStatistics->SetInteractionModes({"编辑传递节点"});
            m_grayStatistics->SelectInteractionMode("编辑传递节点");
        } else {
            const auto modes=mode.contains("IsoSurface")?QStringList{"设置等值阈值"}:mode.startsWith("Slice")?QStringList{"设置窗宽窗位"}:QStringList{"添加透明度节点"};
            m_grayStatistics->SetInteractionModes(modes);if(mode.contains("IsoSurface"))m_grayStatistics->SelectInteractionMode("设置等值阈值");
        }
    }else if(m_name=="Part")m_grayStatistics->SetInteractionModes({"设置分割阈值"});
    else if(m_name=="Gap")m_grayStatistics->SetInteractionModes({"设置检出阈值"});
    else if(m_name=="Surface") {
        const auto* choice=findChild<QComboBox*>("surfaceParameterSource");const bool manual=choice && choice->currentData().toBool();
        m_grayStatistics->SetInteractionModes({"编辑表面初值"});m_grayStatistics->SelectInteractionMode("编辑表面初值");
        const auto params=GetActionParameters("GlobalAutomatic");
        m_grayStatistics->SetMarkers(QJsonArray{QJsonObject{{"label",manual?"手动初值":"自动初值"},{"key","initialIsoValue"},{"editable",true},{"value",GetInputNumber(params,"initialIsoValue",GetScalarMidpoint(*input))}}});
        const auto sourceAtPresentation=input->dataRevision;const auto bindingAtPresentation=input->bindingRevision;const auto roiAtPresentation=params["analysisRoi"];m_grayStatistics->onMarker=[owner,sourceAtPresentation,bindingAtPresentation,roiAtPresentation](const QString& key,double value){
            try {
            if(key!="initialIsoValue" || !owner || owner->m_context.workflow.GetIsClosing())return;
            const auto current=owner->GetSession()->GetImageDescriptor();if(!current || current->dataRevision!=sourceAtPresentation || current->bindingRevision!=bindingAtPresentation || owner->GetActionParameters("GlobalAutomatic")["analysisRoi"]!=roiAtPresentation)return;
            if(auto* sourceChoice=owner->findChild<QComboBox*>("surfaceParameterSource");sourceChoice && !sourceChoice->currentData().toBool()){const auto index=sourceChoice->findData(true);if(index>=0)sourceChoice->setCurrentIndex(index);}
            if(!owner || owner->m_context.workflow.GetIsClosing())return;
            owner->SetParameterPatch("GlobalAutomatic",{{"initialIsoValue",value}});
            owner->NotifyDraftChanged();
            if(owner && owner->onMessage)owner->onMessage("已修改手动初值；BG/M 未改，尚未生成正式表面。");
            }catch(const std::exception& error){if(owner)owner->SetFeedback(QString::fromUtf8(error.what()),"error");}
        };
    }else if(m_name=="Roi" && QStringList{"Threshold","Grow"}.contains(m_parameterAction)) {
        m_grayStatistics->SetInteractionModes({"编辑灰度范围"});
        const auto range=GetActionParameters(m_parameterAction)["grayRange"].toArray();
        m_grayStatistics->SetMarkers(QJsonArray{QJsonObject{{"label","灰度下限"},{"key",m_parameterAction+":lower"},{"editable",true},{"value",range[0]}},QJsonObject{{"label","灰度上限"},{"key",m_parameterAction+":upper"},{"editable",true},{"value",range[1]}}});
        m_grayStatistics->onMarker=[owner](const QString& key,double value){
            if(key=="iso"){if(!owner || owner->m_context.workflow.GetIsClosing() || !owner->m_context.workflow.applyDisplayIso)return;owner->m_context.workflow.applyDisplayIso(value);owner->m_grayStatistics->UpdateMarkerValue(key,value);return;}
            if(!owner || owner->m_context.workflow.GetIsClosing() || key.section(':',0,0)!=owner->m_parameterAction)return;auto range=owner->GetActionParameters(owner->m_parameterAction)["grayRange"].toArray();range[key.section(':',1)=="lower"?0:1]=value;
            if(range[0].toDouble()>=range[1].toDouble()){if(owner->onMessage)owner->onMessage("灰度下限必须小于上限；保持原值。");return;}owner->SetParameterPatch(owner->m_parameterAction,{{"grayRange",range}});owner->NotifyDraftChanged();};
    }else m_grayStatistics->SetInteractionModes({});
    if(m_name=="View"){
        // 主图不重复回显已应用的 ISO；可编辑的“显示 ISO”已给出同一数值。
        QJsonArray markers;
        // 切片灰度窗口：下/上限用蓝色折线与阈值带显示，取值来自当前切片视图的已应用窗口。
        const auto sliceId = displayView.startsWith("slice-") ? displayView.toStdString() : std::string("slice-top-down");
        if(auto slice=GetSession()->GetRenderViewState({sliceId})){
            const auto width=slice->windowLevel.windowWidth,center=slice->windowLevel.windowCenter;
            if(std::isfinite(width)&&width>0&&std::isfinite(center)){
                markers.append(QJsonObject{{"label","窗口下界"},{"tone","window"},{"value",center-width*0.5}});
                markers.append(QJsonObject{{"label","窗口上界"},{"tone","window"},{"value",center+width*0.5}});
            }
        }
        for(const auto value:m_observed["displayMarkers"].toArray()){
            auto item=value.toObject();
            const auto label=item["label"].toString();
            if(label.startsWith("已应用 ISO") || label.startsWith("窗口"))continue;
            // 传递函数节点改由直方图折线覆盖层绘制，阈值标线保持原样。
            if(owner && owner->IsTransferMode() && item["key"].toString().startsWith("transfer:"))continue;
            markers.append(item);
        }
        m_grayStatistics->SetMarkers(markers);
    }
    if(m_name=="View") {
        const auto expectedInput=GetRefText(input->dataRevision);const auto expectedBinding=input->bindingRevision;
        const auto expectedView=displayView,expectedMode=displayMode,expectedAction=parameterAction,expectedContext=interactionContext;
        m_grayStatistics->onMarker=[owner,expectedInput,expectedBinding,expectedView,expectedMode,expectedAction,expectedContext,targetStamp](const QString& key,double value){
            try {
            if(key.startsWith("transfer:")){
                if(!owner || !owner->onTransferMarker)return;
                if(owner->onTransferMarker(key,value))owner->m_grayStatistics->UpdateMarkerValue(key,value);
                return;
            }
            if(key!="iso" || !owner || owner->m_context.workflow.GetIsClosing())return;
            const auto current=owner->GetSession()->GetImageDescriptor();
            const auto target=owner->GetSession()->GetRenderViewState({expectedView.toStdString()});
            // 只要求同一视图仍指向当前输入；展示模式/修订号可由其它显示操作更新，不应阻止 ISO 拖动。
            if(!target || GetRefText(target->dataRevision)!=expectedInput)return;
            const auto draft=owner->GetActionParameters("Set");
            const auto draftView=draft["viewId"].toString();
            if(!current || GetRefText(current->dataRevision)!=expectedInput
                || (!draftView.isEmpty() && draftView!=expectedView)
                || owner->m_observed["displayView"].toString()!=expectedView || owner->m_observed["displayModeName"].toString()!=expectedMode
                || owner->m_parameterAction!=expectedAction || expectedMode.isEmpty())return;
            auto currentSource=current->dataRevision;DataRevisionRef currentRoi;
            if(owner->m_name=="Crop" && owner->m_observed["viewingOutput"].toBool() && !owner->m_observed["output"].toString().isEmpty())currentSource=GetRef(owner->m_observed["output"]);
            if(owner->m_name=="Artifact" && owner->m_observed["canSelectOutput"].toBool())currentSource=GetRef(owner->m_observed["output"]);
            if(owner->m_name=="Roi" && owner->m_observed["isRoiCurrent"].toBool())currentRoi=GetRef(owner->m_observed["committedRoi"]);
            const auto currentScope=owner->getGrayScope?owner->getGrayScope():GrayStatisticsScope{};
            if(GetDataRevisionRefValid(currentScope.source)){currentSource=currentScope.source;currentRoi=currentScope.roi;}
            const auto actual=QString("input=%1;source=%2;roi=%3;scope=%4;view=%5;mode=%6;action=%7").arg(GetRefText(current->dataRevision),GetRefText(currentSource),GetRefText(currentRoi),currentScope.key,owner->m_observed["displayView"].toString(),owner->m_observed["displayModeName"].toString(),owner->m_parameterAction)+";target="+targetStamp;
            if(actual!=expectedContext)return;
            owner->SetParameterPatch("Set",{{"iso",value}});
            if(owner && !owner->m_context.workflow.GetIsClosing())owner->SendBusinessAction("Set");
            owner->m_grayStatistics->UpdateMarkerValue("iso",value);
            if(owner)owner->NotifyDraftChanged();
            }catch(const std::exception& error){if(owner)owner->SetFeedback(QString::fromUtf8(error.what()),"error");}
        };
    }
    if(m_name=="Part"){const auto p=GetActionParameters("Start");m_grayStatistics->SetMarkers(QJsonArray{QJsonObject{{"label","材料阈值"},{"key","threshold"},{"editable",true},{"value",GetInputNumber(p,"threshold",GetScalarMidpoint(*input))}}});m_grayStatistics->onMarker=[owner](const QString& key,double value){if(owner && !owner->m_context.workflow.GetIsClosing()){owner->SetParameterPatch("Start",{{key,value}});owner->m_grayStatistics->UpdateMarkerValue(key,value);owner->NotifyDraftChanged();}};}
    if(m_name=="Wall"){const auto p=GetActionParameters("Start");m_grayStatistics->SetMarkers(QJsonArray{QJsonObject{{"label","材料阈值"},{"key","materialThreshold"},{"editable",true},{"value",GetInputNumber(p,"materialThreshold",GetScalarMidpoint(*input))}}});m_grayStatistics->onMarker=[owner](const QString& key,double value){if(owner && !owner->m_context.workflow.GetIsClosing()){owner->SetParameterPatch("Start",{{key,value}});owner->m_grayStatistics->UpdateMarkerValue(key,value);owner->NotifyDraftChanged();}};}
    if(m_name=="Gap"){
        const auto p=GetActionParameters("Start");
        const auto [low, high] = *gapRange;
        const double iso=p["isoMode"]=="AbsoluteValue"
            ? GetInputNumber(p,"absoluteIsoValue",low+0.5*(high-low))
            : low+GetInputNumber(p,"dataRangeRatio",0.5)*(high-low);
        m_grayStatistics->SetMarkers(QJsonArray{
            QJsonObject{{"label","背景"},{"key","backgroundMean"},{"editable",true},{"value",GetInputNumber(p,"backgroundMean",input->scalarRange[0])}},
            QJsonObject{{"label","材料"},{"key","materialMean"},{"editable",true},{"value",GetInputNumber(p,"materialMean",input->scalarRange[1])}},
            QJsonObject{{"label","检出阈值"},{"key","iso"},{"editable",true},{"value",iso}}});
        m_grayStatistics->onMarker=[owner](const QString& key,double value){
            if(!owner || owner->m_context.workflow.GetIsClosing())return;
            if(key=="backgroundMean" || key=="materialMean"){
                owner->SetParameterPatch("Start",{{key,value}});owner->m_grayStatistics->UpdateMarkerValue(key,value);owner->NotifyDraftChanged();
                // 直方图拖动等效用户手改：通知原型页锁定对应字段，异步峰估不得覆盖。
                if(owner->onGapHistogramMarkerEdit)owner->onGapHistogramMarkerEdit(key,value);
                return;
            }
            if(key!="iso")return;
            const auto input=owner->GetSession()?owner->GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
            if (!input) return;
            const auto range = owner->GetGapScalarRange(*input);
            if (!range || (*range)[1] <= (*range)[0]) return;
            const auto [low, high] = *range;
            // 等值线与比例/绝对值是同一阈值：两个字段同时回填，提交口径沿用当前 isoMode。
            owner->SetParameterPatch("Start",{{"dataRangeRatio",(value-low)/(high-low)},{"absoluteIsoValue",value}});
            owner->m_grayStatistics->UpdateMarkerValue(key,value);
            owner->NotifyDraftChanged();
            // 拖动后的阈值同样视为用户输入，避免迟到的峰估默认覆盖比例/绝对值。
            if(owner->onGapHistogramMarkerEdit)owner->onGapHistogramMarkerEdit(key,value);};
    }
    // 数据已载入时，未自带阈值线的页面统一显示同一条可拖动“显示 ISO”。
    // 值取显示页当前视图的已应用阈值，拖动仍走显示页的 Set 链，不另建提交入口。
    const auto displayIso=m_context.workflow.getDisplayIso ? m_context.workflow.getDisplayIso() : std::optional<double>{};
    if(displayIso && QStringList{"Data","Rotation","Artifact","Roi","Crop","Alignment"}.contains(m_name)){
        auto markers=m_grayStatistics->GetHistogram()["markers"].toArray();
        QJsonArray next;
        for(const auto value:markers)if(value.toObject()["key"].toString()!="iso")next.append(value);
        next.append(QJsonObject{{"label","ISO"},{"key","iso"},{"editable",true},{"value",*displayIso}});
        m_grayStatistics->SetMarkers(next);
        // ROI 的灰度上下限拖动仍由上面的分支处理；其余页面在这里补 ISO 的拖动与键盘提交。
        if(!(m_name=="Roi" && QStringList{"Threshold","Grow"}.contains(m_parameterAction)))
            m_grayStatistics->onMarker=[owner](const QString& key,double value){
                if(key!="iso" || !owner || owner->m_context.workflow.GetIsClosing() || !owner->m_context.workflow.applyDisplayIso)return;
                owner->m_context.workflow.applyDisplayIso(value);
                owner->m_grayStatistics->UpdateMarkerValue(key,value);
            };
    }
    } catch(const std::exception& error){m_grayStatistics->SetMessage("业务统计不可用",QString::fromUtf8(error.what()));}
}
void ModulePanel::ApplyDisplayIso(double value)
{
    if(m_name!="View" || m_context.workflow.GetIsClosing())return;
    SetParameterPatch("Set",{{"iso",value}});
    SendBusinessAction("Set");
    NotifyDraftChanged();
}
void ModulePanel::RefreshBusinessStep(const QJsonObject& state,const QJsonObject& input)
{
    auto step=GetBusinessStep(m_name,state,input,m_parameterAction);
    if(!step.action.isEmpty() && !m_entries.count(step.action)) {
        for(const auto& alternative:step.secondary)if(m_entries.count(alternative)){step.action=alternative;step.title=GetActionText(m_name,alternative);step.usesOutput=false;break;}
    }
    if(m_entries.empty()) step={"当前构建未启用此功能","请选择启用对应 Feature 的完整项目配置。","","不可用",{}};
    m_businessStage->setText(step.stage); m_businessNext->setText("下一步 · "+step.next);
    auto source=state["source"].toString();if(source.startsWith("00000000000000000000000000000000:"))source.clear();
    m_businessSource->setText(!source.isEmpty() && source!=input["dataRevision"].toString()
        ? "业务来源 · "+source.right(18)+"（与当前输入不同）"
        : input["available"].toBool() ? "输入 · "+input["datasetId"].toString() : "输入 · 尚未加载数据");
    m_businessSource->setToolTip(QString());
    m_businessSource->hide();
    QString display;
    if(state["hasResult"].toBool() && state.contains("isDisplayReady"))display=state["isDisplayReady"].toBool() ? "显示 · 已就绪" : "显示 · 尚未就绪；已发布结果与统计保留";
    else if(state["hasResult"].toBool() && state.contains("isOverlayVisible"))display=state["isOverlayVisible"].toBool() ? "显示 · 结果叠加可见" : "显示 · 结果叠加未显示；已发布结果与统计保留";
    m_businessDisplay->setText(display);m_businessDisplay->setVisible(!display.isEmpty());
    auto reason=GetActionRequirement(m_name,step.action,state,input["available"].toBool());
    if(m_context.workflow.GetBusyOperation()) reason="当前任务未完成，请等待或取消。";
    if(m_context.workflow.GetIsClosing()) reason="会话正在关闭。";
    m_primary->setText(step.title);
    m_primary->setProperty("businessAction",step.action);
    m_primary->setProperty("usesOutput",step.usesOutput);
    m_primary->setEnabled(!step.action.isEmpty() && m_entries.count(step.action) && reason.isEmpty());
    m_primary->setToolTip(reason.isEmpty() ? step.next : reason);
    if(!reason.isEmpty() && !step.action.isEmpty()) m_businessNext->setText("下一步 · "+step.next+"\n"+reason);
    m_businessNext->setVisible(m_help->isChecked() || (!reason.isEmpty() && !m_requirements.count(m_parameterAction)));
    findChild<QWidget*>("businessContext")->setVisible(!m_businessNext->isHidden() || !display.isEmpty());
    QStringList actions;
    for(const auto& action:step.secondary) {
        if(action==step.action) continue;
        if(m_entries.count(action)) actions.append(action);
        else if(action.startsWith("Open") && m_context.workflow.getActionAvailable) {
            const auto module=action.mid(4);
            const auto target=module=="Data" ? "Load" : module=="Roi" ? "Begin" : module=="Surface" ? "Determine" : "Start";
            if(m_context.workflow.getActionAvailable(module,target)) actions.append(action);
        }
    }
    // 保留本业务的有效出口；体积和报告不能因统一截断丢失。
    if(actions.size()!=m_nextActionIds.size() || !std::equal(actions.cbegin(),actions.cend(),m_nextActionIds.cbegin())) {
        while(auto* item=m_nextLayout->takeAt(0)){ delete item->widget(); delete item; }
        for(int index=0;index<actions.size();++index) {
            const auto action=actions[index];
            const auto actionTitle=action.startsWith("Open") && !m_entries.count(action) ? "进入"+GetModuleText(action.mid(4)) : GetActionText(m_name,action);
            auto text=actionTitle;
            if(m_name=="Roi") {
                if(action=="SetDraft")text="更新草稿";
                else if(action=="Cancel")text="取消草稿";
                else if(action=="Visibility")text="显示设置";
                else if(action=="SetMetadata")text="区域信息";
            }
            auto* button=new QPushButton(text,m_nextActions); button->setObjectName("next_"+action);
            button->setAccessibleName(text);button->setAccessibleDescription(actionTitle);
            connect(button,&QPushButton::clicked,this,[this,action] {
                if(m_forms.count(action) && m_forms.at(action)->GetHasInputs()) SelectAction(action);
                else SendBusinessAction(action);
            });
            const int columns=m_name=="Roi" ? 3 : 2;
            m_nextLayout->addWidget(button,index/columns,index%columns);
        }
        m_nextActionIds=actions;
    }
    for(const auto& action:actions) {
        auto* button=m_nextActions->findChild<QPushButton*>("next_"+action);
        const auto requirement=GetActionRequirement(m_name,action,state,input["available"].toBool());
        const bool parameter=m_forms.count(action) && m_forms.at(action)->GetHasInputs();
        const bool busy=m_context.workflow.GetBusyOperation() && m_entries.count(action)
            && m_entries.at(action).policy!=TestPolicy::Stop && m_entries.at(action).policy!=TestPolicy::Read && m_entries.at(action).policy!=TestPolicy::View;
        button->setEnabled(!m_context.workflow.GetIsClosing() && (parameter || (requirement.isEmpty() && !busy)));
        button->setVisible(!action.startsWith("Open") || button->isEnabled());
        button->setToolTip(requirement.isEmpty()?button->accessibleName():requirement);
    }
    m_nextActions->hide();
    auto* guidance=findChild<QWidget*>("nextStepNavigation");
    if(!guidance){guidance=new QWidget(this);guidance->setObjectName("nextStepNavigation");auto* grid=new QGridLayout(guidance);grid->setContentsMargins(0,0,0,0);grid->setSpacing(4);static_cast<QVBoxLayout*>(findChild<QWidget*>("businessContext")->layout())->addWidget(guidance);}
    QStringList links;for(const auto& action:actions)if(action.startsWith("Open"))links.append(action);
    const auto key=links.join('|');
    if(guidance->property("links").toString()!=key){while(auto* item=guidance->layout()->takeAt(0)){delete item->widget();delete item;}int i=0;for(const auto& action:links){auto* button=new QPushButton("进入"+GetModuleText(action.mid(4)),guidance);button->setObjectName("prepare_"+action);connect(button,&QPushButton::clicked,this,[this,action]{SendBusinessAction(action);});static_cast<QGridLayout*>(guidance->layout())->addWidget(button,i/2,i%2);++i;}guidance->setProperty("links",key);}
    guidance->hide();findChild<QWidget*>("businessContext")->setVisible(!m_businessNext->isHidden()||!display.isEmpty());
}
void ModulePanel::RefreshSources(const QJsonObject& graph,const QJsonObject& input)
{
    const auto selected=m_node["patches"].toObject()["GraphInfo"].toObject()["graphRevision"].toString();
    auto ref=!m_sourceRoot.isEmpty() ? m_sourceRoot : selected.isEmpty() ? input["dataRevision"].toString() : selected;
    const auto key=QString::number(graph["commitId"].toString().toULongLong())+":"+ref;
    if(m_sources->property("sourceKey").toString()==key) return;
    m_sources->setProperty("sourceKey",key); const QSignalBlocker blocker(m_sources); m_sources->clear();
    QMap<QString,QJsonObject> nodes;
    for(const auto value:graph["nodes"].toArray()) nodes[value.toObject()["ref"].toString()]=value.toObject();
    QSet<QString> path,expanded;
    const std::function<void(QTreeWidgetItem*,const QString&)> append=[&](QTreeWidgetItem* parent,const QString& current) {
        if(current.isEmpty() || current.startsWith("00000000000000000000000000000000:")) return;
        const auto node=nodes.value(current);
        if(node.isEmpty())return;
        auto* item=parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_sources);
        item->setText(0,node["operation"].toString("来源修订")); item->setText(1,current);
        item->setToolTip(0,node["producer"].toString()+" · "+node["type"].toString()); item->setToolTip(1,current);
        item->setExpanded(true);
        if(path.contains(current)){item->setText(0,"循环关系，停止展开");return;}
        if(expanded.contains(current)){item->setText(0,item->text(0)+"（共用祖先）");return;}expanded.insert(current);
        path.insert(current);
        for(const auto value:node["parents"].toArray()) append(item,value.toString());
        path.remove(current);
    };
    append(nullptr,ref);
}
void ModulePanel::ShowSources(DataRevisionRef root)
{
    m_sourceRoot=GetDataRevisionRefValid(root)?GetRefText(root):QString();
    m_sources->setProperty("sourceKey",QString());m_browser->setCurrentIndex(2);
    RefreshSources(m_context.workflow.getPublishedGraph?m_context.workflow.getPublishedGraph():QJsonObject(),GetDescriptor(GetSession()->GetImageDescriptor()));
}
}
