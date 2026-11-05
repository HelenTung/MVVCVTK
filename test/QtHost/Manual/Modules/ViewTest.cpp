// 测试用途：通过视图页面测试显示模式、质量、阈值、游标与视图重置。
#include "ModuleFactories.h"
#include "Support/UiText.h"
#include "Support/ParameterEditor.h"
#include <QPointer>
#include <QCheckBox>
#include <QHash>
#include <QLocale>
#include <QLineEdit>
#include <algorithm>
#include <cmath>
namespace Manual {
namespace {
// HostRenderViewState 的可见性位，分别对应 HostVisibilityParams 的各字段。
constexpr std::uint32_t planesBit = 1U, crosshairBit = 2U, grayImageBit = 8U;
HostRenderMode GetMode(const QJsonObject& params)
{
    return GetEnum<HostRenderMode>(params, "mode", {
        {"Volume", HostRenderMode::Volume}, {"IsoSurface", HostRenderMode::IsoSurface},
        {"CompositeVolume", HostRenderMode::CompositeVolume}, {"CompositeIsoSurface", HostRenderMode::CompositeIsoSurface},
        {"SliceTopDown", HostRenderMode::SliceTopDown}, {"SliceFrontBack", HostRenderMode::SliceFrontBack}, {"SliceLeftRight", HostRenderMode::SliceLeftRight}});
}
bool IsDisplayFieldApplicable(HostRenderMode mode, const QString& key, bool primary)
{
    const bool volume = mode == HostRenderMode::Volume || mode == HostRenderMode::CompositeVolume;
    const bool iso = mode == HostRenderMode::IsoSurface || mode == HostRenderMode::CompositeIsoSurface;
    if (key == "mode") return primary;
    if (key == "iso") return iso;
    if (key == "transfer") return volume;
    if (key == "quality" || key == "qualityIso" || key == "qualityVolume" || key == "opacity") return volume || iso;
    if (key == "windowLevel") return !volume && !iso;
    return true;
}
// 挡位已由核心按 isoQuality/volumeQuality 双槽承载；前端不再做按模式私有缓存。
QString ModeName(HostRenderMode mode)
{
    switch(mode){case HostRenderMode::Volume:return "Volume";case HostRenderMode::CompositeVolume:return "CompositeVolume";case HostRenderMode::IsoSurface:return "IsoSurface";case HostRenderMode::CompositeIsoSurface:return "CompositeIsoSurface";case HostRenderMode::SliceTopDown:return "SliceTopDown";case HostRenderMode::SliceFrontBack:return "SliceFrontBack";case HostRenderMode::SliceLeftRight:return "SliceLeftRight";}return {};
}
bool IsApplicable(HostRenderMode mode, std::uint32_t bit)
{
    const bool slice = mode == HostRenderMode::SliceTopDown || mode == HostRenderMode::SliceFrontBack || mode == HostRenderMode::SliceLeftRight;
    if (bit == crosshairBit || bit == grayImageBit) return slice;
    if (bit == planesBit) return mode == HostRenderMode::CompositeVolume || mode == HostRenderMode::CompositeIsoSurface;
    return !slice;
}
std::vector<HostRenderViewState> GetScope(ModulePanel* panel, const QString& scope)
{
    std::vector<HostRenderViewState> result;
    for (const auto& view : panel->GetSession()->GetRenderViewStates())
        if (scope == "all" || (scope == "slices" && QString::fromStdString(view.id).startsWith("slice-")) || view.id == scope.toStdString()) result.push_back(view);
    return result;
}
QJsonValue GetVisibility(const std::vector<HostRenderViewState>& views, std::uint32_t bit)
{
    QJsonValue first;
    for (const auto& view : views) if (IsApplicable(view.viewMode, bit)) {
        const bool visible = (view.visibilityMask & bit) != 0;
        if (first.isNull()) first = visible;
        else if (first.toBool() != visible) return {};
    }
    return first;
}
}
ModulePanel* CreateViewTest(TestContext context, QWidget* parent)
{
    auto* panel = new ModulePanel(context, "View", parent);
    auto hiddenOpacity=std::make_shared<std::pair<QString,double>>(QString(),1.);
    panel->AttachAction("SetVolumeVisible",{{"graphRevision",""},{"isVisible",true}},[panel,hiddenOpacity](auto id,const auto& params) {
        const auto input=panel->GetSession()->GetImageDescriptor();const auto view=panel->GetSession()->GetRenderViewState({"primary-3d"});
        const auto ref=GetText(params,"graphRevision");
        if(!input || !view || GetRefText(input->dataRevision)!=ref || GetRefText(view->dataRevision)!=ref)throw std::invalid_argument("此体数据未在当前三维视窗显示；显隐不会替换工作输入。");
        const bool visible=GetBool(params,"isVisible");
        if(!visible && view->material.opacity>0)*hiddenOpacity={ref,view->material.opacity};
        HostViewSetRequest request;request.targetView.viewId="primary-3d";
        request.opacity=visible?(view->material.opacity>0?view->material.opacity:hiddenOpacity->first==ref?hiddenOpacity->second:1.):0.;
        panel->SendHost(id,std::move(request));
    },TestPolicy::View);
    // 3D 底层体/等值面显隐：不改视图显隐与方向轴，只把体内容透明度压到 0 并记住原值。
    panel->AttachAction("SetContentVisible",{{"isVisible",true}},[panel,hiddenOpacity](auto id,const auto& params) {
        const auto view=panel->GetSession()->GetRenderViewState({"primary-3d"});
        if(!view)throw std::invalid_argument("当前没有可用的三维视图");
        const bool visible=GetBool(params,"isVisible");
        const auto ref=GetRefText(view->dataRevision);
        if(!visible && view->material.opacity>0)*hiddenOpacity={ref,view->material.opacity};
        HostViewSetRequest request;request.targetView.viewId="primary-3d";
        request.opacity=visible
            ? (view->material.opacity>0 ? view->material.opacity
                : (hiddenOpacity->first==ref && hiddenOpacity->second>0 ? hiddenOpacity->second : 1.))
            : 0.;
        panel->SendHost(id,std::move(request));
    },TestPolicy::View);
    // 2D 灰度图像显隐：只影响切片视图的灰度层，表面截线由 Surface 特性独立控制。
    panel->AttachAction("SetSliceGrayVisible",{{"isVisible",true}},[panel](auto id,const auto& params) {
        const auto views=GetScope(panel,"slices");
        if(views.empty())throw std::invalid_argument("当前没有可用的切片视图");
        const bool visible=GetBool(params,"isVisible");
        std::vector<HostViewSetRequest> requests;
        for(const auto& view:views){
            HostVisibilityParams visibility;
            visibility.isGrayImageVisible=visible;
            HostViewSetRequest request;request.targetView.viewId=view.id;request.visibility=visibility;
            requests.push_back(std::move(request));
        }
        struct Batch{std::size_t remaining;QStringList errors;QElapsedTimer timer;};
        auto batch=std::make_shared<Batch>();batch->remaining=requests.size();batch->timer.start();
        const QPointer<ModulePanel> owner(panel);bool accepted=false;
        for(auto& request:requests){
            const auto complete=[owner,batch,id](HostResult result){
                if(!owner)return;
                if(!result.isSucceeded)batch->errors.append(QString::fromStdString(result.message));
                if(--batch->remaining==0)owner->SetComplete(id,batch->errors.isEmpty()?"Succeeded":"Failed",
                    {{"message",batch->errors.isEmpty()?QString("已更新切片灰度显示"):batch->errors.join("；")},
                     {"ms",batch->timer.elapsed()}});
            };
            const auto admission=panel->GetSession()->SendRequest(std::move(request),complete);
            if(admission.status==HostAdmissionStatus::Accepted)accepted=true;
            else complete({false,admission.errorCode,admission.message});
        }
        panel->SetAdmission(id,accepted);
    },TestPolicy::View);
    auto gradientChosen = std::make_shared<bool>(false);
    panel->AttachAction("Set", GetJson(R"({"viewId":"primary-3d","mode":null,"iso":null,"isoAuto":null,"opacity":null,"quality":null,"qualityIso":null,"qualityVolume":null,"axes":null,"windowLevel":null,"windowLevelAuto":null,"transfer":null,"gradientEnabled":null,"gradientLower":null,"gradientUpper":null})"),
        [panel, gradientChosen](auto id, const auto& params) {
            HostViewSetRequest request;
            request.targetView.viewId = GetText(params, "viewId").toStdString();
            const auto current = panel->GetSession()->GetRenderViewState(request.targetView);
            if (!current) throw std::invalid_argument("当前没有可用视图");
            if (params.contains("mode") && !params["mode"].isNull()) request.mode = GetMode(params);
            const auto effectiveMode = request.mode.value_or(current->viewMode);
            for (const auto* key : {"mode", "iso", "opacity", "quality", "qualityIso", "qualityVolume", "windowLevel", "transfer"}) {
                if (params.contains(key) && !params[key].isNull()
                    && !IsDisplayFieldApplicable(effectiveMode, key, request.targetView.viewId == "primary-3d"))
                    throw std::invalid_argument((GetParameterText(key) + "不适用于当前视图模式").toStdString());
            }
            if (params.contains("iso") && !params["iso"].isNull()) request.iso = GetNumber(params, "iso");
            // 自动 ISO/自动窗宽窗位只转发意图，具体数值由 Host 计算并通过映射表读回；
            // 与显式 iso/windowLevel 同时提供时由 Host 判定为歧义并拒绝。
            if (params.contains("isoAuto") && !params["isoAuto"].isNull()) {
                if (!IsDisplayFieldApplicable(effectiveMode, "iso", request.targetView.viewId == "primary-3d"))
                    throw std::invalid_argument("自动 ISO 不适用于当前视图模式");
                request.isoAuto = GetBool(params, "isoAuto");
            }
            if (params.contains("windowLevelAuto") && !params["windowLevelAuto"].isNull()) {
                if (!IsDisplayFieldApplicable(effectiveMode, "windowLevel", request.targetView.viewId == "primary-3d"))
                    throw std::invalid_argument("自动窗宽窗位不适用于当前视图模式");
                request.windowLevelAuto = GetBool(params, "windowLevelAuto");
            }
            if (params.contains("opacity") && !params["opacity"].isNull()) request.opacity = GetNumber(params, "opacity");
            if (params.contains("axes") && !params["axes"].isNull()) request.isAxesVisible = GetBool(params, "axes");
            // quality 是旧的单值入口（体渲染），qualityIso/qualityVolume 为分离后的两个入口。
            if (params.contains("quality") && !params["quality"].isNull())
                request.volumeQuality = GetEnum<HostVolumeQuality>(params, "quality", {
                    {"Auto", HostVolumeQuality::Auto}, {"Low", HostVolumeQuality::Low}, {"High", HostVolumeQuality::High},
                    {"XHigh", HostVolumeQuality::XHigh}, {"Ultra", HostVolumeQuality::Ultra}});
            if (params.contains("qualityIso") && !params["qualityIso"].isNull())
                request.isoQuality = GetEnum<HostVolumeQuality>(params, "qualityIso", {
                    {"Auto", HostVolumeQuality::Auto}, {"Low", HostVolumeQuality::Low}, {"High", HostVolumeQuality::High},
                    {"XHigh", HostVolumeQuality::XHigh}, {"Ultra", HostVolumeQuality::Ultra}});
            if (params.contains("qualityVolume") && !params["qualityVolume"].isNull())
                request.volumeQuality = GetEnum<HostVolumeQuality>(params, "qualityVolume", {
                    {"Auto", HostVolumeQuality::Auto}, {"Low", HostVolumeQuality::Low}, {"High", HostVolumeQuality::High},
                    {"XHigh", HostVolumeQuality::XHigh}, {"Ultra", HostVolumeQuality::Ultra}});
            if (params.contains("windowLevel") && !params["windowLevel"].isNull()) {
                const auto value = GetArray<double, 2>(params["windowLevel"]);
                request.windowLevel = HostWindowLevelParams{value[0], value[1]};
            }
            if (params.contains("transfer") && !params["transfer"].isNull()) {
                const auto value = params["transfer"].toObject();
                HostVolumeTransferFunction transfer;
                for (const auto node : value["colorNodes"].toArray()) {
                    const auto point = GetArray<double, 4>(node);
                    transfer.colorNodes.push_back({point[0], point[1], point[2], point[3]});
                }
                for (const auto node : value["opacityNodes"].toArray()) {
                    const auto point = GetArray<double, 2>(node);
                    transfer.opacityNodes.push_back({point[0], point[1]});
                }
                request.volumeTransferFunction = transfer;
            }
            if (request.mode) {
                const auto mode = *request.mode;
                const bool sliceMode = mode == HostRenderMode::SliceTopDown || mode == HostRenderMode::SliceFrontBack || mode == HostRenderMode::SliceLeftRight;
                if (request.targetView.viewId != "primary-3d" || sliceMode)
                    throw std::invalid_argument("渲染模式仅作用于三维视窗；三个切片窗口保持各自方向");
            }
            // 梯度不透明度：体渲染的两点斜坡 [{下限,0},{上限,1}]。开关关闭时显式
            // 下发空数组回到 VTK 默认；两项都未填写且用户从未设置过时，按数据值域
            // 生成默认斜坡并回填到输入框，之后以用户输入为准。
            const bool isVolumeMode = effectiveMode == HostRenderMode::Volume
                || effectiveMode == HostRenderMode::CompositeVolume;
            if (isVolumeMode) {
                const QString lowText = params.contains("gradientLower")
                    ? params["gradientLower"].toString().trimmed() : QString();
                const QString highText = params.contains("gradientUpper")
                    ? params["gradientUpper"].toString().trimmed() : QString();
                const bool isGradientOn = !params.contains("gradientEnabled")
                    || params["gradientEnabled"].toBool(true);
                if (params.contains("gradientOpacity")) {
                    // 节点化入口：任意 {梯度幅值, 不透明度} 序列，按原顺序下发。
                    std::vector<HostGradientOpacityNode> nodes;
                    for (const auto node : params["gradientOpacity"].toArray()) {
                        const auto point = GetArray<double, 2>(node);
                        nodes.push_back({point[0], point[1]});
                    }
                    request.gradientOpacity = std::move(nodes);
                    *gradientChosen = true;
                }
                else if (params.contains("gradientEnabled") && !isGradientOn) {
                    request.gradientOpacity = std::vector<HostGradientOpacityNode>{};
                    *gradientChosen = true;
                }
                else if (!lowText.isEmpty() && !highText.isEmpty()) {
                    bool isLowValid = false, isHighValid = false;
                    const double low = QLocale::c().toDouble(lowText, &isLowValid);
                    const double high = QLocale::c().toDouble(highText, &isHighValid);
                    if (!isLowValid || !isHighValid || !std::isfinite(low) || !std::isfinite(high)
                        || low < 0.0 || high <= low)
                        throw std::invalid_argument("梯度不透明度的上限必须大于下限，且两者都不小于 0");
                    request.gradientOpacity = std::vector<HostGradientOpacityNode>{{low, 0.0}, {high, 1.0}};
                    *gradientChosen = true;
                }
                else if (!*gradientChosen) {
                    // 默认斜坡沿用当前已应用的传递函数值域（材料区间），避免直接
                    // 用原始 min/max 被离群体素拉偏；无传递函数时退回数据值域。
                    double rangeLow = 0.0;
                    double rangeHigh = 0.0;
                    const auto& nodes = current->volumeTransferFunction.opacityNodes;
                    if (nodes.size() >= 2) {
                        rangeLow = nodes.front().scalar;
                        rangeHigh = nodes.back().scalar;
                    }
                    else if (const auto input = panel->GetSession()->GetImageDescriptor()) {
                        rangeLow = input->scalarRange[0];
                        rangeHigh = input->scalarRange[1];
                    }
                    const double span = rangeHigh - rangeLow;
                    if (std::isfinite(span) && span > 0.0) {
                        const double low = rangeLow + 0.01 * span;
                        const double high = rangeLow + 0.05 * span;
                        request.gradientOpacity = std::vector<HostGradientOpacityNode>{{low, 0.0}, {high, 1.0}};
                        panel->SetParameterPatch("Set", QJsonObject{
                            {"gradientLower", QString::number(low, 'g', 6)},
                            {"gradientUpper", QString::number(high, 'g', 6)}});
                    }
                }
            }
            panel->SendHost(id, std::move(request));
        }, TestPolicy::View);
    panel->AttachAction("Visibility", {{"viewScope", "all"}, {"planes", QJsonValue()}, {"crosshair", QJsonValue()}, {"gray", QJsonValue()}},
        [panel](auto id, const auto& params) {
            const auto views = GetScope(panel, GetText(params, "viewScope"));
            if (views.empty()) throw std::invalid_argument("辅助显示作用范围没有可用视图");
            HostVisibilityParams visibility;
            if (!params["planes"].isNull()) visibility.isPlanes3DVisible = GetBool(params, "planes");
            if (!params["crosshair"].isNull()) visibility.isCrosshairVisible = GetBool(params, "crosshair");
            if (!params["gray"].isNull()) visibility.isGrayImageVisible = GetBool(params, "gray");
            std::vector<HostViewSetRequest> requests;
            for (const auto& view : views) {
                auto applicable = visibility;
                if (!IsApplicable(view.viewMode, planesBit)) applicable.isPlanes3DVisible.reset();
                if (!IsApplicable(view.viewMode, crosshairBit)) applicable.isCrosshairVisible.reset();
                if (!IsApplicable(view.viewMode, grayImageBit)) applicable.isGrayImageVisible.reset();
                if (!applicable.isPlanes3DVisible.has_value() && !applicable.isCrosshairVisible.has_value()
                    && !applicable.isGrayImageVisible.has_value()) continue;
                HostViewSetRequest request; request.targetView.viewId = view.id; request.visibility = applicable;
                requests.push_back(std::move(request));
            }
            if (requests.empty()) throw std::invalid_argument("当前范围没有可应用的修改，请明确设置适用于当前视图模式的项");
            struct Batch { std::size_t remaining; QStringList errors; QJsonArray targets; };
            auto batch = std::make_shared<Batch>(); batch->remaining = requests.size();
            for (const auto& request : requests) batch->targets.append(QString::fromStdString(request.targetView.viewId));
            const QPointer<ModulePanel> owner(panel); bool accepted = false;
            for (auto& request : requests) {
                const auto viewId = request.targetView.viewId;
                const auto complete = [owner, batch, id, viewId](HostResult result) {
                    if (!owner) return;
                    if (!result.isSucceeded) batch->errors.append(QString::fromStdString(viewId + ": " + result.message));
                    if (--batch->remaining == 0) owner->SetComplete(id, batch->errors.isEmpty() ? "Succeeded" : "Failed",
                        {{"views", batch->targets}, {"message", batch->errors.isEmpty() ? QString("已更新 %1 个视图的辅助显示").arg(batch->targets.size()) : batch->errors.join("；")}});
                };
                const auto admission = panel->GetSession()->SendRequest(std::move(request), complete);
                if (admission.status == HostAdmissionStatus::Accepted) accepted = true;
                else complete({false, admission.errorCode, admission.message});
            }
            panel->SetAdmission(id, accepted);
        }, TestPolicy::View);
    panel->AttachAction("Cursor", GetJson(R"({"world":[0,0,0],"axis":-1})"), [panel](auto id, const auto& params) {
        HostSessionSetRequest request;
        const auto axis = GetNumber(params, "axis");
        if (axis < -1 || axis > 2 || axis != std::trunc(axis)) throw std::invalid_argument("axis 必须为 -1..2 整数");
        request.cursor = HostCursorParams{GetArray<double, 3>(params["world"]), static_cast<int>(axis)};
        panel->SendHost(id, std::move(request));
    }, TestPolicy::View);
    panel->AttachAction("Reset", {{"viewId", "primary-3d"}}, [panel, gradientChosen](auto id, const auto& params) {
        HostViewResetRequest request;
        request.targetView.viewId = GetText(params, "viewId").toStdString();
        // 视图重置后梯度不透明度回到默认，允许下次 Set 重新生成按数据的默认斜坡。
        *gradientChosen = false;
        panel->SendHost(id, std::move(request));
    }, TestPolicy::View);
    panel->AttachAction("State", {}, [panel](auto id, const auto&) {
        QJsonArray views;
        for (const auto& view : panel->GetSession()->GetSceneViewStates())
            views.append(QJsonObject{{"viewId", QString::fromStdString(view.id)},
                {"sceneEpoch", QString::number(view.sceneEpoch)}, {"renderedEpoch", QString::number(view.renderedEpoch)}});
        panel->SetComplete(id, "Observed", {{"views", views}});
    }, TestPolicy::Read);
    struct DisplayContext { QString viewId; std::optional<HostRenderMode> mode; };
    auto displayContext = std::make_shared<DisplayContext>();
    auto observedDataRef = std::make_shared<QString>();
    panel->onObserve = [panel, displayContext, gradientChosen, observedDataRef] {
        // 换源后允许按新数据重新生成默认梯度斜坡；同源刷新不改。
        if (const auto input = panel->GetSession()->GetImageDescriptor()) {
            const auto dataRef = GetRefText(input->dataRevision);
            if (!dataRef.isEmpty() && *observedDataRef != dataRef) {
                *observedDataRef = dataRef;
                *gradientChosen = false;
            }
        }
        QJsonArray views;
        const auto labels = GetParameterChoices("View", "viewId");
        for (const auto& scene : panel->GetSession()->GetSceneViewStates()) {
            const auto id = QString::fromStdString(scene.id); QString name = id;
            for (const auto& label : labels) if (label.first == id) name = label.second;
            // 展示只关心这个视图的绘制需求；裁剪确认保留含 owner 队列的业务屏障。
            const auto pending = panel->GetContext().workflow.getViewRenderPending;
            const auto& applied = scene.presentation;
            views.append(QJsonObject{{"viewId", id}, {"name", name}, {"isCurrent", scene.isAvailable && (!pending || !pending(scene.id))},
                {"axes", applied ? QJsonValue(applied->isAxesVisible) : QJsonValue()},
                {"planes", applied && IsApplicable(applied->viewMode, planesBit) ? QJsonValue((applied->visibilityMask & planesBit) != 0) : QJsonValue()},
                {"crosshair", applied && IsApplicable(applied->viewMode, crosshairBit) ? QJsonValue((applied->visibilityMask & crosshairBit) != 0) : QJsonValue()}});
        }
        auto* display = panel->GetParameterEditor("Set");
        const auto viewId = display->GetField("viewId")->GetValue().toString();
        const auto applied = panel->GetSession()->GetRenderViewState({viewId.toStdString()});
        auto* modeField = display->GetField("mode");
        if (applied && (displayContext->viewId != viewId || displayContext->mode != applied->viewMode)) {
            // 外部工具栏切换或改选目标后，不把上一视图的模式草稿重新带回请求。
            modeField->SetValue(QJsonValue());
            displayContext->viewId = viewId; displayContext->mode = applied->viewMode;
        }
        auto effectiveMode = applied ? applied->viewMode : HostRenderMode::CompositeIsoSurface;
        if (!modeField->GetValue().isNull()) {
            try { effectiveMode = GetMode({{"mode", modeField->GetValue()}}); }
            catch (const std::invalid_argument&) { /* 非法导入草稿在提交时报告，观察仍使用当前模式。 */ }
        }
        QJsonObject applicability;
        for (const auto* key : {"mode", "iso", "opacity", "quality", "qualityIso", "qualityVolume", "windowLevel", "transfer", "axes"})
            applicability[key] = applied && IsDisplayFieldApplicable(effectiveMode, key, viewId == "primary-3d");
        display->SetFieldApplicability(applicability);
        auto* isoField = display->GetField("iso");
        if (applied && !isoField->findChild<QCheckBox*>("specified")->isChecked())
            isoField->SetDefaultValue(applied->isoThreshold);
        if(applied){
            display->GetField("mode")->SetDefaultValue(ModeName(applied->viewMode));
            display->GetField("opacity")->SetDefaultValue(applied->material.opacity);
            display->GetField("windowLevel")->SetDefaultValue(QJsonArray{applied->windowLevel.windowWidth,applied->windowLevel.windowCenter});
            QString quality;switch(applied->volumeQuality){case HostVolumeQuality::Auto:quality="Auto";break;case HostVolumeQuality::Low:quality="Low";break;case HostVolumeQuality::High:quality="High";break;case HostVolumeQuality::XHigh:quality="XHigh";break;case HostVolumeQuality::Ultra:quality="Ultra";break;}
            display->GetField("quality")->SetDefaultValue(quality);
            display->GetField("qualityVolume")->SetDefaultValue(quality);
            QString isoQuality;switch(applied->isoQuality){case HostVolumeQuality::Auto:isoQuality="Auto";break;case HostVolumeQuality::Low:isoQuality="Low";break;case HostVolumeQuality::High:isoQuality="High";break;case HostVolumeQuality::XHigh:isoQuality="XHigh";break;case HostVolumeQuality::Ultra:isoQuality="Ultra";break;}
            display->GetField("qualityIso")->SetDefaultValue(isoQuality);
        }
        display->GetField("axes")->SetAppliedBoolean(applied ? QJsonValue(applied->isAxesVisible) : QJsonValue(), viewId, applied ? QString() : "当前没有可用视图");
        auto* visibility = panel->GetParameterEditor("Visibility");
        const auto scope = visibility->GetField("viewScope")->GetValue().toString();
        const auto targets = GetScope(panel, scope);
        QString context = scope;
        for (const auto& target : targets) context += QString("/%1:%2").arg(QString::fromStdString(target.id)).arg(static_cast<int>(target.viewMode));
        for (const auto& entry : {std::make_pair("planes", planesBit), std::make_pair("crosshair", crosshairBit), std::make_pair("gray", grayImageBit)}) {
            const bool available = std::any_of(targets.begin(), targets.end(), [&](const auto& target) { return IsApplicable(target.viewMode, entry.second); });
            visibility->GetField(entry.first)->SetAppliedBoolean(GetVisibility(targets, entry.second), context, available ? QString() : "当前视图模式不支持此项");
        }
        bool dirty=false;QJsonArray markers;QJsonObject appliedValues;
        if(applied)try {
            const auto p=display->GetValue().toObject();
            const auto specified=[&](const char* key){return p.contains(key) && !p[key].isNull();};
            dirty=(specified("mode") && GetMode(p)!=applied->viewMode)
                || (specified("iso") && GetNumber(p,"iso")!=applied->isoThreshold)
                || (specified("opacity") && GetNumber(p,"opacity")!=applied->material.opacity)
                || (specified("axes") && GetBool(p,"axes")!=applied->isAxesVisible);
            if(specified("quality"))dirty=dirty || GetEnum<HostVolumeQuality>(p,"quality",{{"Auto",HostVolumeQuality::Auto},{"Low",HostVolumeQuality::Low},{"High",HostVolumeQuality::High},{"XHigh",HostVolumeQuality::XHigh},{"Ultra",HostVolumeQuality::Ultra}})!=applied->volumeQuality;
            if(specified("qualityIso"))dirty=dirty || GetEnum<HostVolumeQuality>(p,"qualityIso",{{"Auto",HostVolumeQuality::Auto},{"Low",HostVolumeQuality::Low},{"High",HostVolumeQuality::High},{"XHigh",HostVolumeQuality::XHigh},{"Ultra",HostVolumeQuality::Ultra}})!=applied->isoQuality;
            if(specified("qualityVolume"))dirty=dirty || GetEnum<HostVolumeQuality>(p,"qualityVolume",{{"Auto",HostVolumeQuality::Auto},{"Low",HostVolumeQuality::Low},{"High",HostVolumeQuality::High},{"XHigh",HostVolumeQuality::XHigh},{"Ultra",HostVolumeQuality::Ultra}})!=applied->volumeQuality;
            if(specified("windowLevel")){const auto window=GetArray<double,2>(p["windowLevel"]);dirty=dirty || window[0]!=applied->windowLevel.windowWidth || window[1]!=applied->windowLevel.windowCenter;}
            QJsonArray colors,opacities;for(const auto& node:applied->volumeTransferFunction.colorNodes)colors.append(QJsonArray{node.scalar,node.r,node.g,node.b});for(const auto& node:applied->volumeTransferFunction.opacityNodes)opacities.append(QJsonArray{node.scalar,node.opacity});
            const QJsonObject transfer{{"colorNodes",colors},{"opacityNodes",opacities}};if(specified("transfer"))dirty=dirty || p["transfer"].toObject()!=transfer;
            appliedValues={{"mode",ModeName(applied->viewMode)},{"iso",applied->isoThreshold},{"windowLevel",QJsonArray{applied->windowLevel.windowWidth,applied->windowLevel.windowCenter}},{"transfer",transfer}};
            if(ModeName(effectiveMode).contains("IsoSurface")){
                markers.append(QJsonObject{{"label","已应用 ISO"},{"value",applied->isoThreshold},{"style","dashed"}});
                markers.append(QJsonObject{{"label","ISO"},{"key","iso"},{"editable",true},{"value",specified("iso")?p["iso"]:QJsonValue(applied->isoThreshold)}});
            }
            else if(ModeName(effectiveMode).startsWith("Slice")){const auto width=applied->windowLevel.windowWidth,center=applied->windowLevel.windowCenter;markers.append(QJsonObject{{"label","窗口下界"},{"value",center-width*0.5}});markers.append(QJsonObject{{"label","窗口上界"},{"value",center+width*0.5}});}
            else {
                // 颜色/不透明度节点共用灰度横轴；key 供传输函数窗口与直方图联动。
                const auto& transfer = applied->volumeTransferFunction;
                for (size_t index = 0; index < transfer.colorNodes.size(); ++index)
                    markers.append(QJsonObject{{"label",QString("颜色节点 %1").arg(index+1)},{"key",QString("transfer:color:%1").arg(index)},
                        {"editable",true},{"value",transfer.colorNodes[index].scalar}});
                for (size_t index = 0; index < transfer.opacityNodes.size(); ++index)
                    markers.append(QJsonObject{{"label",QString("不透明度节点 %1").arg(index+1)},{"key",QString("transfer:opacity:%1").arg(index)},
                        {"editable",true},{"value",transfer.opacityNodes[index].scalar}});
            }
        }catch(const std::exception&){dirty=true;}
        panel->SetState({{"views", views}, {"displayMode", int(effectiveMode)}, {"displayModeName",ModeName(effectiveMode)}, {"displayView", viewId},{"parametersChanged",dirty},{"appliedDisplay",appliedValues},{"displayMarkers",markers}});
    };
    return panel;
}
}
