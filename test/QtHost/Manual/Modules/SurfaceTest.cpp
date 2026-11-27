// 测试用途：材料等值面、结果用途、阈值复制与有界采样。
#include "ModuleFactories.h"
#include "Host/SurfaceDeterminationHostFeature.h"
#include "Support/ParameterEditor.h"
#include "Support/ReferenceDataSource.h"
#include "Support/RoiSelection.h"
#include "Support/ReportDocument.h"
#include "Support/SurfaceRead.h"
#include "Support/SurfaceProperties.h"
#include "FeatureSupport/SpatialFaceOrder.h"
#include "PagedArray.h"
#include "MappedArrayStorage.h"
#include <QPointer>
#include <QSet>
#include <QComboBox>
#include <QHash>
#include <QFile>
#include <QSaveFile>
#include <QTextStream>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QLocale>
#include <cmath>
#include <algorithm>
#include <limits>
namespace Manual {
namespace {
QJsonObject GetIsoEstimate(const SurfaceIsoEstimate& value)
{
    QJsonObject result{{"iso",value.isoValue},{"samples",QString::number(value.sampleCount)},{"isAutomatic",value.sampleCount>0}};
    if(value.sampleCount){result["background"]=value.backgroundValue;result["material"]=value.materialValue;}
    else result["providedRange"]=QJsonArray{value.backgroundValue,value.materialValue};
    return result;
}
// 表面积/体积只汇总后端逐对象原生量值：面积取 areaModelUnit2，体积取
// volumeValidity==Valid 的 volumeModelUnit3；不适用/无效对象的量值后端本就不提供，
// 这里单独计数，避免把缺失量值当作零参与合计。
struct SurfaceObjectTotals final
{
    double areaModelUnit2 = 0.0;
    double totalAreaModelUnit2 = 0.0;
    double volumeModelUnit3 = 0.0;
    double totalVolumeModelUnit3 = 0.0;
    std::uint64_t areaCount = 0;
    std::uint64_t validAreaCount = 0;
    std::uint64_t volumeCount = 0;
    std::uint64_t validVolumeCount = 0;
    std::uint64_t truncatedCount = 0;
    std::uint64_t closedVolumeCount = 0;
    double closedVoxelSignedMaxRelDiff = 0.0;
};
SurfaceObjectTotals SumSurfaceObjects(const SurfaceGenerationSnapshot& snapshot)
{
    SurfaceObjectTotals totals;
    if (!snapshot.objects) return totals;
    for (std::size_t index = 0; index < snapshot.objects->size(); ++index) {
        const auto object = (*snapshot.objects)[index];
        if (object.totalAreaModelUnit2) totals.totalAreaModelUnit2 += *object.totalAreaModelUnit2;
        else if (object.areaModelUnit2) totals.totalAreaModelUnit2 += *object.areaModelUnit2;
        if (object.areaModelUnit2) { totals.areaModelUnit2 += *object.areaModelUnit2; ++totals.areaCount; }
        if (object.areaValidity == SurfaceMetricValidity::Valid) ++totals.validAreaCount;
        if (object.volumeModelUnit3) { totals.totalVolumeModelUnit3 += *object.volumeModelUnit3; ++totals.volumeCount; }
        if (object.volumeValidity == SurfaceMetricValidity::Valid && object.volumeModelUnit3) {
            totals.volumeModelUnit3 += *object.volumeModelUnit3;
            ++totals.validVolumeCount;
        }
        if (object.isTruncated) ++totals.truncatedCount;
        if (object.volumeMethod == SurfaceVolumeMethod::Signed && object.volumeModelUnit3 && object.voxelVolumeModelUnit3
            && *object.volumeModelUnit3 > 0) {
            ++totals.closedVolumeCount;
            totals.closedVoxelSignedMaxRelDiff = std::max(totals.closedVoxelSignedMaxRelDiff,
                std::abs(*object.voxelVolumeModelUnit3 - *object.volumeModelUnit3) / *object.volumeModelUnit3);
        }
    }
    return totals;
}
// 正式快照的请求参数回填：历史选择与 active 结果共用同一口径，只读展示。
QJsonObject GetFormalParameters(const SurfaceGenerationSnapshot& snapshot)
{
    const auto& p=snapshot.requestedParams;
    QJsonObject formal;
    // RoiMeanIso50 的阈值来自样本 ROI 均值，既非手动也非全卷自动估计。
    formal["source"]=p.method==SurfaceDeterminationMethod::RoiMeanIso50
        ?QStringLiteral("roiSamples")
        :(p.initialIsoValue.has_value()||p.materialRange.has_value())?QStringLiteral("manual"):QStringLiteral("auto");
    formal["componentSelection"]=p.componentSelection==SurfaceComponentSelection::Largest?"Largest":p.componentSelection==SurfaceComponentSelection::Seeded?"Seeded":"All";
    formal["initialIsoValue"]=p.initialIsoValue?QJsonValue(*p.initialIsoValue):QJsonValue();
    formal["materialRange"]=p.materialRange?QJsonValue(GetValues(*p.materialRange)):QJsonValue();
    if(p.componentSelection==SurfaceComponentSelection::Seeded)formal["seedModelPoint"]=p.seedModelPoint?QJsonValue(GetValues(*p.seedModelPoint)):QJsonValue();
    formal["minimumObjectVoxels"]=QString::number(p.minimumObjectVoxels);
    formal["analysisRoi"]=p.analysisRoi?GetRefText(*p.analysisRoi):QString();
    // 三类 ROI 语义与阈值方法：与 Track 4 宿主 UI 的五个 JSON 键逐字一致。
    formal["method"]=p.method==SurfaceDeterminationMethod::RoiMeanIso50
        ?QStringLiteral("RoiMeanIso50"):QStringLiteral("GlobalAutomatic");
    formal["roiUsage"]=p.surfaceRoiMode==SurfaceRoiMode::LocalSurface
        ?QStringLiteral("LocalSurface"):QStringLiteral("SelectionOnly");
    formal["backgroundSampleRoi"]=p.backgroundSampleRoi?GetRefText(*p.backgroundSampleRoi):QString();
    formal["materialSampleRoi"]=p.materialSampleRoi?GetRefText(*p.materialSampleRoi):QString();
    formal["searchDistanceMM"]=p.searchDistanceMm?QJsonValue(*p.searchDistanceMm):QJsonValue();
    // 完整请求快照：历史重算按该代当时的父结果重建，不能混入当前草稿。
    formal["parentGeneration"]=p.parentGeneration?GetRefText(*p.parentGeneration):QString();
    return formal;
}
QJsonObject GetSurface(const std::shared_ptr<SurfaceDeterminationHostFeature>& feature,QJsonObject& formalStatistics,
    std::size_t objectOffset=0,std::size_t objectLimit=256,std::shared_ptr<const SurfaceGenerationSnapshot> anchored={})
{
    const auto state = feature->GetState();
    QJsonObject summary{{"stage", static_cast<int>(state.stage)}, {"failureReason", static_cast<int>(state.failureReason)},
        {"requestId", QString::number(state.requestId)}, {"source", GetRefText(state.sourceRevision)},
        {"resultRevision", QString::number(state.resultRevision)}, {"progress", state.progress01},
        {"points", QString::number(state.pointCount)}, {"acceptedPoints", QString::number(state.acceptedPointCount)},
        {"lowContrastPoints", QString::number(state.lowContrastPointCount)}, {"rejectedPoints", QString::number(state.rejectedPointCount)},
        {"truncatedPoints", QString::number(state.truncatedPointCount)}, {"error", QString::fromStdString(state.errorMessage)}};
    summary["purpose"] = static_cast<int>(state.purpose);
    summary["isDisplayComplete"]=state.isDisplayComplete;summary["hasDisplayFailure"]=state.hasDisplayFailure;
    summary["displayRequestedBatches"]=QString::number(state.displayRequestedBatches);summary["displayLoadedBatches"]=QString::number(state.displayLoadedBatches);
    summary["displayMessage"]=QString::fromStdString(state.displayMessage);
    summary["hasDisplayGeometry"]=state.displayLoadedBatches>0;
    summary["selectionGeneration"]=GetRefText(state.selectionGeneration);
    summary["selectedObject"]=state.selectedObject?QJsonValue(QString::number(*state.selectedObject)):QJsonValue();
    summary["isSelectionIsolated"]=state.isSelectionIsolated;summary["isObjectPickingEnabled"]=state.isObjectPickingEnabled;
    summary["taskDiagnostics"]=QJsonObject{{"points",summary["points"]},{"acceptedPoints",summary["acceptedPoints"]},{"rejectedPoints",summary["rejectedPoints"]},{"purpose",summary["purpose"]}};
    if (state.isoEstimate) summary["isoEstimate"] = GetIsoEstimate(*state.isoEstimate);
    const auto preview = feature->GetPreviewSnapshot();
    summary["previewRequestId"] = preview ? QString::number(preview->requestId) : QString();
    summary["previewPoints"]=preview && preview->points?QString::number(preview->points->size()):QString();
    // 只在当前调用范围持有正式网格；预览和估计不替换正式结果身份。
    const auto snapshot = anchored ? anchored : feature->GetSurfaceSnapshot();
    if (!snapshot) return summary;
    if(anchored) {
        const auto currentTask=summary;
        summary={{"currentTask",currentTask},{"requestId",QString::number(snapshot->requestId)},
            {"source",GetRefText(snapshot->sourceRevision)},{"purpose",static_cast<int>(snapshot->purpose)},
            {"stage",static_cast<int>(SurfaceDeterminationStage::Ready)},{"progress",1.0},
            {"failureReason",static_cast<int>(SurfaceFailureReason::None)},{"error",QString()}};
        if(snapshot->isoEstimate)summary["isoEstimate"]=GetIsoEstimate(*snapshot->isoEstimate);
    }
    summary["mesh"] = GetRefText(snapshot->meshRevision);
    // 仅正式测定结果提供表面积/体积合计；预览和估计不冒充实测值。
    if (snapshot->purpose == SurfaceTaskPurpose::Determine && snapshot->objects) {
        const auto totals = SumSurfaceObjects(*snapshot);
        summary["surfaceAreaMM2"] = totals.areaModelUnit2;
        summary["surfaceVolumeMM3"] = totals.volumeModelUnit3;
        summary["totalSurfaceAreaMM2"] = totals.totalAreaModelUnit2;
        summary["totalSurfaceVolumeMM3"] = totals.totalVolumeModelUnit3;
        summary["validSurfaceAreaMM2"] = totals.areaModelUnit2;
        summary["validSurfaceVolumeMM3"] = totals.volumeModelUnit3;
        summary["surfaceAreaObjectCount"] = QString::number(totals.areaCount);
        summary["surfaceVolumeObjectCount"] = QString::number(totals.volumeCount);
        summary["validSurfaceAreaObjectCount"] = QString::number(totals.validAreaCount);
        summary["validSurfaceVolumeObjectCount"] = QString::number(totals.validVolumeCount);
        summary["truncatedSurfaceObjectCount"] = QString::number(totals.truncatedCount);
        summary["closedSurfaceVolumeObjectCount"] = QString::number(totals.closedVolumeCount);
        summary["closedVoxelSignedMaxRelDiff"] = totals.closedVoxelSignedMaxRelDiff;
    }
    summary["generation"]=GetRefText(snapshot->dataRevision);summary["selectedAreaMM2"]=snapshot->selectedAreaMM2;summary["selectionToleranceMM"]=snapshot->selectionToleranceMM;summary["selectionMesh"]=GetRefText(snapshot->selectionMeshRevision);
    summary["formalSource"]=GetRefText(snapshot->sourceRevision);
    summary["canonicalParameters"]=QString::fromStdString(snapshot->canonicalParameters);
    QJsonArray inputs;
    for(const auto& input:snapshot->inputs)inputs.append(QJsonObject{{"role",QString::fromStdString(input.role)},{"revision",GetRefText(input.source)}});
    summary["inputs"]=inputs;
    summary["points"]=snapshot->points?QString::number(snapshot->points->size()):QString();
    if(state.purpose==SurfaceTaskPurpose::Determine && state.requestId==snapshot->requestId)
        formalStatistics={{"mesh",summary["mesh"]},{"acceptedPoints",QString::number(state.acceptedPointCount)},{"lowContrastPoints",QString::number(state.lowContrastPointCount)},{"rejectedPoints",QString::number(state.rejectedPointCount)},{"truncatedPoints",QString::number(state.truncatedPointCount)}};
    for(const auto* key:{"acceptedPoints","lowContrastPoints","rejectedPoints","truncatedPoints"})summary[key]=formalStatistics["mesh"]==summary["mesh"]?formalStatistics[key]:QJsonValue();
    summary["method"] = static_cast<int>(snapshot->method);
    if (!state.isoEstimate && snapshot->isoEstimate) summary["isoEstimate"] = GetIsoEstimate(*snapshot->isoEstimate);
    QJsonArray objects;
    const auto objectCount=snapshot->objects?snapshot->objects->size():0;
    if(objectOffset>objectCount)throw std::invalid_argument("对象分页偏移超过完整对象数量");
    const auto objectEnd=objectOffset+std::min(objectLimit,objectCount-objectOffset);
    const auto page=snapshot->GetObjectPage(objectOffset,objectLimit);
    if(!page)throw std::invalid_argument("对象页不可读");
    for(const auto& object:page->objects) {
        objects.append(QJsonObject{{"objectIndex", QString::number(object.objectIndex)}, {"closed", object.isClosed},
            {"manifold", object.isManifold}, {"truncated", object.isTruncated}, {"orientationValid", object.isOrientationValid},
            {"areaValidity", static_cast<int>(object.areaValidity)}, {"volumeValidity", static_cast<int>(object.volumeValidity)},
            {"area", object.areaModelUnit2 ? QJsonValue(*object.areaModelUnit2) : QJsonValue()},
            {"totalArea", object.totalAreaModelUnit2 ? QJsonValue(*object.totalAreaModelUnit2) : QJsonValue()},
            {"volume", object.volumeModelUnit3 ? QJsonValue(*object.volumeModelUnit3) : QJsonValue()},
            {"voxelVolume", object.voxelVolumeModelUnit3 ? QJsonValue(*object.voxelVolumeModelUnit3) : QJsonValue()},
            {"volumeMethod", static_cast<int>(object.volumeMethod)},
            {"firstPoint",QString::number(object.firstPoint)},{"pointCount",QString::number(object.pointCount)},
            {"firstTriangle",QString::number(object.firstTriangle)},{"triangleCount",QString::number(object.triangleCount)},
            {"boundsModel",GetValues(object.boundsModel)}});
    }
    summary["objects"] = objects;
    summary["objectCount"] = GetReportCountValue(static_cast<quint64>(objectCount));
    summary["objectSummaryLimit"] = static_cast<int>(objectLimit);
    summary["objectOffset"]=QString::number(objectOffset);summary["nextObjectOffset"]=QString::number(objectEnd);
    summary["objectsComplete"]=objectEnd==objectCount;
    return summary;
}
}
ModulePanel* CreateSurfaceTest(TestContext context, std::shared_ptr<SurfaceDeterminationHostFeature> feature, QWidget* parent)
{
    auto* panel = new ModulePanel(context, "Surface", parent);
    const auto parameters = GetJson(R"({"method":"GlobalAutomatic","roiUsage":"SelectionOnly","componentSelection":"All","initialIsoValue":null,"materialRange":null,"seedModelPoint":null,"analysisRoi":"","backgroundSampleRoi":"","materialSampleRoi":"","searchDistanceMM":null,"parentGeneration":"","minimumObjectVoxels":"0"})");
    auto requestedParameters=std::make_shared<QJsonObject>();
    auto formalStatistics=std::make_shared<QJsonObject>();
    auto listedSurface=std::make_shared<std::shared_ptr<const SurfaceGenerationSnapshot>>();
    // I-16 阶段 A：正式结果按 dataRevision 选择；历史选择只读，不改 active 绑定。
    auto selectedSurface=std::make_shared<DataRevisionRef>();
    auto selectedPinned=std::make_shared<bool>(false);
    auto lastCurrentSurface=std::make_shared<DataRevisionRef>();
    const auto getPublishedGraph=context.workflow.getPublishedGraph;
    struct SurfaceResultEntry final { QString generation; QString mesh; qulonglong order=0; };
    const auto listSurfaceResults=[getPublishedGraph]() {
        std::vector<SurfaceResultEntry> results;
        if(!getPublishedGraph)return results;
        const auto graph=getPublishedGraph();
        QHash<QString,QJsonObject> nodes;
        for(const auto& value:graph["nodes"].toArray()){const auto node=value.toObject();nodes.insert(node["ref"].toString(),node);}
        for(auto it=nodes.cbegin();it!=nodes.cend();++it){
            const auto node=it.value();
            if(node["type"].toString()!=QStringLiteral("org.mvvcvtk.surface-determination.generation"))continue;
            const auto mesh = node["surfaceMesh"].toString();
            const auto meshNode = nodes.value(mesh);
            if (meshNode["type"].toString() == QStringLiteral("org.mvvcvtk.surface-mesh")
                && !meshNode["isSurfaceSelectionMesh"].toBool())
                results.push_back({it.key(), mesh, meshNode["order"].toString().toULongLong()});
        }
        std::sort(results.begin(),results.end(),[](const auto& a,const auto& b){return a.order!=b.order?a.order<b.order:a.generation<b.generation;});
        return results;
    };
    const auto describeSelection=[panel,feature,selectedSurface,selectedPinned,lastCurrentSurface,listSurfaceResults](QJsonObject& summary) {
        const auto input=panel->GetSession()->GetImageDescriptor();
        const auto current=feature->GetSurfaceSnapshot();
        // 新 active 正式结果落地时自动选最新；显式历史选择只在仍可读时保留。
        if(current&&current->dataRevision!=*lastCurrentSurface){
            *lastCurrentSurface=current->dataRevision;
            *selectedSurface=current->dataRevision;
            *selectedPinned=false;
        }
        if(!GetDataRevisionRefValid(*selectedSurface)&&current)*selectedSurface=current->dataRevision;
        const auto results=listSurfaceResults();
        QJsonArray items;int selectedIndex=-1;QJsonObject ordinals;
        QSet<QString> representedMeshes;
        for(std::size_t index=0;index<results.size();++index){
            const auto snapshot=feature->GetSurfaceSnapshot(GetRef(results[index].generation));
            if(!snapshot)continue;
            const auto ordinal=feature->GetSurfaceDisplayOrdinal(snapshot->dataRevision).value_or(0);
            const auto generationText=GetRefText(snapshot->dataRevision);
            const auto meshText=GetRefText(snapshot->meshRevision);
            const auto visibility = feature->GetGenerationVisibility(snapshot->dataRevision);
            const auto treeRef = representedMeshes.contains(meshText) ? generationText : meshText;
            representedMeshes.insert(meshText);
            items.append(QJsonObject{{"generation",generationText},{"mesh",meshText},
                {"treeRef",treeRef},{"isVisible",visibility && visibility->isVisible},
                {"hasIso",snapshot->isoEstimate.has_value()},
                {"ordinal",static_cast<qint64>(ordinal)},
                {"index",static_cast<int>(index)+1},{"isActive",current&&current->dataRevision==snapshot->dataRevision},
                {"isStale",!input||snapshot->sourceRevision!=input->dataRevision},
                {"hasMeasurement",feature->GetResultValidity(snapshot->dataRevision).canMeasure}});
            // 树/页面按产品序号显示“表面N”；generation 与 mesh 都可反查。
            if(ordinal){
                ordinals.insert(generationText,static_cast<qint64>(ordinal));
                ordinals.insert(meshText,static_cast<qint64>(ordinal));
            }
            if(snapshot->dataRevision==*selectedSurface)selectedIndex=static_cast<int>(index);
        }
        summary["surfaceResults"]=items;
        summary["surfaceOrdinals"]=ordinals;
        // 选择不存在时回落到 active 正式结果；预览不作为正式选择。
        auto selected=GetDataRevisionRefValid(*selectedSurface)?feature->GetSurfaceSnapshot(*selectedSurface):std::shared_ptr<const SurfaceGenerationSnapshot>{};
        if(!selected)selected=current;
        if(!selected)return;
        *selectedSurface=selected->dataRevision;
        summary["activeGeneration"]=current?GetRefText(current->dataRevision):QString();
        summary["activeMesh"]=current?GetRefText(current->meshRevision):QString();
        summary["selectedGeneration"]=GetRefText(selected->dataRevision);
        summary["selectedMesh"]=GetRefText(selected->meshRevision);
        summary["selectedIndex"]=selectedIndex>=0?selectedIndex+1:std::max(1,items.size());
        summary["selectedIsActive"]=current&&current->dataRevision==selected->dataRevision;
        summary["selectedHasMeasurement"]=feature->GetResultValidity(selected->dataRevision).canMeasure;
        summary["selectedIsStale"]=!input||selected->sourceRevision!=input->dataRevision;
        summary["selectedParameters"]=GetFormalParameters(*selected);
        if (const auto visibility = feature->GetGenerationVisibility(selected->dataRevision)) {
            summary["selectedVisible"] = visibility->isVisible;
            summary["selected3DVisible"] = visibility->is3DVisible.value_or(true);
            summary["selectedSliceVisible"] = visibility->isSliceVisible.value_or(true);
        }
        summary["selectedPinned"]=*selectedPinned;
    };
    struct SortedObjects final {
        DataRevisionRef revision;
        std::vector<SurfaceObjectRecord> objects;
        std::size_t limit=100;
    };
    auto sortedObjects=std::make_shared<std::shared_ptr<SortedObjects>>();
    const auto getEstimateSnapshot=[panel,feature]() -> std::shared_ptr<const SurfaceGenerationSnapshot>{
        auto snapshot=feature->GetPreviewSnapshot();const auto formal=feature->GetSurfaceSnapshot();
        if(!snapshot||(formal&&formal->requestId>snapshot->requestId))snapshot=formal;
        const auto input=panel->GetSession()->GetImageDescriptor();if(!snapshot||!input||snapshot->sourceRevision!=input->dataRevision)return {};
        const auto roi=snapshot->requestedParams.analysisRoi?GetRefText(*snapshot->requestedParams.analysisRoi):QString();
        const auto parameters=panel->GetActionParameters("GlobalAutomatic");
        if(roi!=parameters["analysisRoi"].toString())return {};
        // 样本 ROI 变化后不得继续展示旧估计直方图。
        const auto background=snapshot->requestedParams.backgroundSampleRoi
            ?GetRefText(*snapshot->requestedParams.backgroundSampleRoi):QString();
        const auto material=snapshot->requestedParams.materialSampleRoi
            ?GetRefText(*snapshot->requestedParams.materialSampleRoi):QString();
        if(background!=parameters["backgroundSampleRoi"].toString()
            ||material!=parameters["materialSampleRoi"].toString())return {};
        return snapshot;
    };
    panel->getGrayScope=[panel]{
        GrayStatisticsScope scope;const auto input=panel->GetSession()->GetImageDescriptor();if(!input)return scope;scope.source=input->dataRevision;
        const QJsonValue value=panel->GetActionParameters("GlobalAutomatic")["analysisRoi"];
        if(const auto roi=GetSelectedRoi(*panel->GetSession(),value,input->dataRevision)){scope.roi=*roi;scope.key=GetRefText(*roi);scope.title="当前表面分析范围的灰度分布";scope.description="按当前表面分析 ROI 统计；预览前不使用其他范围的旧估计。";}
        return scope;
    };
    // 选择只改页面读取目标；不启动计算、不写 DataGraph、不改 active 绑定。
    panel->AttachAction("SelectSurfaceResult",{{"generation",""}},[panel,feature,selectedSurface,selectedPinned](auto id,const auto& p){
        const auto text=p["generation"].toString();
        std::cout<<"SURFACE_SELECT_HANDLER revision="<<text.toStdString()<<'\n';
        if(text.isEmpty()){*selectedSurface={};*selectedPinned=false;panel->SetComplete(id,"Observed",{{"generation",QString()}});return;}
        try {
            const auto revision=GetRef(text);
            const auto snapshot=feature->GetSurfaceSnapshot(revision);
            const auto currentForLog=feature->GetSurfaceSnapshot();
            std::cout<<"SURFACE_SELECT_HANDLER snapshot="<<(snapshot?1:0)
                     <<" active="<<(currentForLog?GetRefText(currentForLog->dataRevision):QString()).toStdString()<<'\n';
            if(!snapshot)throw std::invalid_argument("所选正式表面修订不可读");
            *selectedSurface=revision;
            std::cout<<"SURFACE_SELECT_HANDLER selected="<<GetRefText(*selectedSurface).toStdString()<<'\n';
            const auto current=feature->GetSurfaceSnapshot();
            *selectedPinned=!(current&&current->dataRevision==revision);
            const auto input=panel->GetSession()->GetImageDescriptor();
            panel->SetComplete(id,"Observed",{{"generation",GetRefText(revision)},{"mesh",GetRefText(snapshot->meshRevision)},
                {"isActive",current&&current->dataRevision==revision},
                {"isStale",!input||snapshot->sourceRevision!=input->dataRevision},
                {"isPinned",*selectedPinned}});
        } catch(const std::exception& error) {
            std::cout<<"SURFACE_SELECT_HANDLER error="<<error.what()<<'\n';
            throw;
        }
    },TestPolicy::Read);
    panel->AttachAction("ReadObjects",{{"pageOffset","0"},{"pageSize","256"},{"generation","current"}},
        [panel,feature,formalStatistics,listedSurface,sortedObjects,selectedSurface](auto id,const auto& p) {
            const auto offset=GetId(p["pageOffset"]),count=GetId(p["pageSize"]);
            if(!count||count>4096)throw std::invalid_argument("对象分页大小必须为 1～4096");
            DataRevisionRef revision;
            if(!p["generation"].toString().isEmpty()&&p["generation"]!="current")revision=GetRef(p["generation"]);
            else if(offset)revision=GetRef(panel->property("surfaceObjectsGeneration").toString());
            else if(GetDataRevisionRefValid(*selectedSurface))revision=*selectedSurface;
            else { const auto snapshot=feature->GetSurfaceSnapshot();if(snapshot)revision=snapshot->dataRevision; }
            const auto snapshot=*listedSurface&&(*listedSurface)->dataRevision==revision?*listedSurface:feature->GetSurfaceSnapshot(revision);
            if(!GetDataRevisionRefValid(revision)||!snapshot)throw std::invalid_argument("正式表面修订不可读；请从第一页显式刷新");
            *listedSurface=snapshot;
            panel->setProperty("surfaceObjectsGeneration",GetRefText(revision));
            // 前端列表层：全量按体积倒序（无体积时依次用总面积、点数），默认只显示前 100 个。
            if(!*sortedObjects||(*sortedObjects)->revision!=revision){
                auto list=std::make_shared<SortedObjects>();list->revision=revision;
                std::size_t cursor=0;
                for(;;){
                    const auto chunk=snapshot->GetObjectPage(cursor,4096);
                    if(!chunk)break;
                    list->objects.insert(list->objects.end(),chunk->objects.begin(),chunk->objects.end());
                    cursor=chunk->next;
                    if(cursor>=chunk->total||chunk->objects.empty())break;
                }
                std::sort(list->objects.begin(),list->objects.end(),[](const SurfaceObjectRecord& a,const SurfaceObjectRecord& b){
                    const double av=a.volumeModelUnit3.value_or(0.0),bv=b.volumeModelUnit3.value_or(0.0);
                    if(av!=bv)return av>bv;
                    const double aa=a.totalAreaModelUnit2.value_or(a.areaModelUnit2.value_or(0.0));
                    const double ba=b.totalAreaModelUnit2.value_or(b.areaModelUnit2.value_or(0.0));
                    if(aa!=ba)return aa>ba;
                    return a.pointCount>b.pointCount;
                });
                *sortedObjects=list;
            }
            auto list=*sortedObjects;
            const auto shown=std::min(list->objects.size(),list->limit);
            QJsonArray rows,ids;
            for(std::size_t index=0;index<shown;++index){
                const auto& object=list->objects[index];
                rows.append(QJsonArray{QString::number(object.objectIndex),QString::number(object.pointCount),QString::number(object.triangleCount),
                    object.areaModelUnit2?QJsonValue(*object.areaModelUnit2):QJsonValue(),
                    object.totalAreaModelUnit2?QJsonValue(*object.totalAreaModelUnit2):QJsonValue(),
                    object.volumeModelUnit3?QJsonValue(*object.volumeModelUnit3):QJsonValue(),
                    static_cast<int>(object.areaValidity),static_cast<int>(object.volumeValidity),
                    static_cast<int>(object.volumeMethod)});
                ids.append(QString::number(object.objectIndex));
            }
            auto* widget=panel->GetStatisticsWidget();widget->SetTable({"对象编号","点数","三角形数","有效面积","总面积","体积","面积有效性","体积有效性","体积方法"},rows);widget->ShowTable();
            widget->setProperty("surfaceObjectIds",ids);widget->setProperty("surfaceObjectNext",QString::number(shown));
            widget->setProperty("surfaceObjectTotal",QString::number(list->objects.size()));
            widget->setProperty("surfaceObjectGeneration",GetRefText(revision));
            widget->onRow=[panel,widget](int row){const auto ids=widget->property("surfaceObjectIds").toJsonArray();if(row<0||row>=ids.size())return;
                panel->SendAction("SelectObject",{{"objectIndex",ids[row]},{"generation",widget->property("surfaceObjectGeneration").toString()}});};
            panel->SetComplete(id,"Observed",GetSurface(feature,*formalStatistics,static_cast<std::size_t>(offset),static_cast<std::size_t>(count),snapshot));
        },TestPolicy::Read);
    panel->AttachAction("NextObjectPage",{},[panel,sortedObjects](auto id,const auto&){
        auto* widget=panel->GetStatisticsWidget();
        if(!*sortedObjects||(*sortedObjects)->limit>=(*sortedObjects)->objects.size())
            throw std::invalid_argument("当前已是表面对象列表末页");
        (*sortedObjects)->limit+=100;
        auto parameters=panel->GetActionParameters("ReadObjects");
        parameters["pageOffset"]="0";
        parameters["generation"]=widget->property("surfaceObjectGeneration").toString();
        panel->SendAction("ReadObjects",parameters);panel->SetComplete(id,"Observed",{{"limit",QString::number((*sortedObjects)->limit)}});
    },TestPolicy::Read);
    const auto getObjectSnapshot=[panel,feature,listedSurface](const QJsonObject& p){
        const auto text=p["generation"].toString();
        const auto revision=text=="current"?DataRevisionRef{}:GetRef(text=="listed"?panel->property("surfaceObjectsGeneration").toString():text);
        const auto snapshot=text=="current"?feature->GetSurfaceSnapshot():*listedSurface&&(*listedSurface)->dataRevision==revision?*listedSurface:feature->GetSurfaceSnapshot(revision);
        if(!snapshot)throw std::invalid_argument("所选正式表面修订不可读");return snapshot;
    };
    const auto getObjectIndex=[](const QJsonObject& p){const auto index=GetId(p["objectIndex"]);if(index>UINT32_MAX)throw std::invalid_argument("表面对象编号越界");return static_cast<std::uint32_t>(index);};
    for(const bool isolated:{false,true})panel->AttachAction(isolated?"IsolateObject":"SelectObject",{{"generation","listed"},{"objectIndex","0"}},
        [panel,feature,getObjectSnapshot,getObjectIndex,isolated](auto id,const auto& p){
            const auto snapshot=getObjectSnapshot(p);const auto object=getObjectIndex(p);
            const auto admission=feature->SendRequest(SurfaceObjectSelectionRequest{snapshot->dataRevision,object,isolated});
            const bool accepted=admission.status==SurfaceAdmissionStatus::Accepted;
            panel->SetComplete(id,accepted?"Succeeded":"Rejected",{{"generation",GetRefText(snapshot->dataRevision)},{"objectIndex",QString::number(object)},{"isIsolated",isolated}});
            if(accepted)panel->SendAction("LocateObject",{{"generation",GetRefText(snapshot->dataRevision)},{"objectIndex",QString::number(object)}});
        },TestPolicy::View);
    panel->AttachAction("ClearObjectSelection",{},[panel,feature](auto id,const auto&){
        const auto snapshot=feature->GetSurfaceSnapshot();
        const bool accepted=snapshot&&feature->SendRequest(SurfaceObjectSelectionRequest{snapshot->dataRevision,{},false}).status==SurfaceAdmissionStatus::Accepted;
        panel->SetComplete(id,accepted?"Succeeded":"Rejected");
    },TestPolicy::View);
    panel->AttachAction("ObjectPicking",{{"isEnabled",false}},[panel,feature](auto id,const auto& p){
        const bool accepted=feature->SendRequest(SurfaceObjectPickModeRequest{GetBool(p,"isEnabled")}).status==SurfaceAdmissionStatus::Accepted;
        panel->SetComplete(id,accepted?"Succeeded":"Rejected",{{"isObjectPickingEnabled",feature->GetState().isObjectPickingEnabled}});
    },TestPolicy::View);
    panel->AttachAction("LocateObject",{{"generation","listed"},{"objectIndex","0"}},[panel,getObjectSnapshot,getObjectIndex](auto id,const auto& p){
        const auto snapshot=getObjectSnapshot(p);const auto page=snapshot->GetObjectPoints(getObjectIndex(p),0,1);
        if(!page||page->points.empty())throw std::invalid_argument("该对象没有可定位的正式网格点");
        const auto world=panel->GetContext().workflow.getModelWorldPosition(snapshot->sourceRevision,page->points[0].positionModel);
        HostSessionSetRequest request;request.cursor=HostCursorParams{world,-1};panel->SendHost(id,std::move(request));
    },TestPolicy::View);
    for(const bool points:{true,false})panel->AttachAction(points?"ReadObjectPoints":"ReadObjectTriangles",
        {{"generation","listed"},{"objectIndex","0"},{"pageOffset","0"},{"pageSize","128"}},
        [panel,getObjectSnapshot,getObjectIndex,points](auto id,const auto& p){
            const auto snapshot=getObjectSnapshot(p);const auto object=getObjectIndex(p);const auto offset=GetId(p["pageOffset"]),count=GetId(p["pageSize"]);
            if(!count||count>4096)throw std::invalid_argument("明细页大小必须为 1～4096");
            QJsonArray rows;std::uint64_t next=0,total=0,first=0;
            if(points){const auto page=snapshot->GetObjectPoints(object,offset,static_cast<std::size_t>(count));if(!page)throw std::invalid_argument("对象点范围不可读");
                first=page->firstPoint;next=page->next;total=page->total;
                for(std::size_t i=0;i<page->points.size();++i){const auto& point=page->points[i];rows.append(QJsonObject{{"pointId",QString::number(first+i)},{"position",GetValues(point.positionModel)},{"flags",QString::number(static_cast<std::uint32_t>(point.flags))}});}
            }else{const auto page=snapshot->GetObjectTriangles(object,offset,static_cast<std::size_t>(count));if(!page)throw std::invalid_argument("对象三角形范围不可读");
                first=page->firstTriangle;next=page->next;total=page->total;
                for(std::size_t i=0;i<page->triangles.size();++i){const auto& triangle=page->triangles[i];rows.append(QJsonObject{{"triangleId",QString::number(first+i)},
                    {"vertices",QJsonArray{QString::number(triangle.vertices[0]),QString::number(triangle.vertices[1]),QString::number(triangle.vertices[2])}},{"validity",triangle.validity}});}}
            panel->SetComplete(id,"Observed",{{"generation",GetRefText(snapshot->dataRevision)},{"objectIndex",QString::number(object)},
                {"first",QString::number(first)},{"next",QString::number(next)},{"total",QString::number(total)},{"rows",rows}});
        },TestPolicy::Read);
    context.workflow.highlightSurfaceObject=[feature](DataRevisionRef generation,std::uint32_t object) {
        return feature->SendRequest(SurfaceObjectSelectionRequest{generation,object,false,GetAllViews()}).status==SurfaceAdmissionStatus::Accepted;
    };
    panel->AttachAction("HighlightObject",{{"generation",""},{"objectIndex","0"}},[panel,feature,formalStatistics](auto id,const auto& p) {
        const auto snapshot=p["generation"].toString().isEmpty()?feature->GetSurfaceSnapshot():feature->GetSurfaceSnapshot(GetRef(p["generation"]));
        if(!snapshot)throw std::invalid_argument("指定修订没有正式表面对象");
        const auto index=GetId(p["objectIndex"]);if(index>std::numeric_limits<std::uint32_t>::max())throw std::invalid_argument("对象编号超出声明类型");
        const QPointer<ModulePanel> owner(panel);const auto revision=snapshot->dataRevision;
        const auto admission=feature->SendRequest(SurfaceObjectSelectionRequest{revision,static_cast<std::uint32_t>(index),false,GetAllViews()},
            [owner,feature,formalStatistics,id,revision,index](SurfaceDeterminationResult result) {
                if(!owner)return;auto summary=GetSurface(feature,*formalStatistics,static_cast<std::size_t>(index),1,feature->GetSurfaceSnapshot(revision));
                summary["generation"]=GetRefText(revision);summary["formalSource"]=GetRefText(result.sourceRevision);
                summary["selectedObject"]=QString::number(index);summary["message"]=QString::fromStdString(result.message);
                owner->SetComplete(id,result.status==SurfaceResultStatus::Succeeded?"Succeeded":result.status==SurfaceResultStatus::Cancelled?"Cancelled":"Failed",summary);
            });
        panel->SetAdmission(id,admission.status==SurfaceAdmissionStatus::Accepted,{{"requestId",QString::number(admission.requestId)}});
    },TestPolicy::View);
    panel->AttachAction("ClearObjectHighlight",{},[panel,feature](auto id,const auto&) {
        const QPointer<ModulePanel> owner(panel);const auto admission=feature->SendRequest(SurfaceObjectSelectionRequest{},[owner,id](auto result){
            if(owner)owner->SetComplete(id,result.status==SurfaceResultStatus::Succeeded?"Succeeded":result.status==SurfaceResultStatus::Cancelled?"Cancelled":"Failed",{{"message",QString::fromStdString(result.message)}});
        });panel->SetAdmission(id,admission.status==SurfaceAdmissionStatus::Accepted,{{"requestId",QString::number(admission.requestId)}});
    },TestPolicy::View);
    {
        const auto send=[panel, feature,requestedParameters,formalStatistics,selectedSurface,selectedPinned](std::uint64_t id, const QJsonObject& params, SurfaceTaskPurpose purpose) {
            SurfaceDeterminationStartParams start;
            start.purpose=purpose;
            start.targetViews = GetAllViews();
            start.modelUnit = "mm";
            const auto source = panel->GetSession()->GetImageDescriptor();
            if (!source) throw std::invalid_argument("请先选择体数据输入");
            start.sourceVolume = source->dataRevision;
            if (params.contains("componentSelection")) start.componentSelection = GetEnum<SurfaceComponentSelection>(params, "componentSelection", {
                {"Largest", SurfaceComponentSelection::Largest}, {"Seeded", SurfaceComponentSelection::Seeded}, {"All", SurfaceComponentSelection::All}});
            if (params.contains("method") && !params["method"].isNull())
                start.method = GetEnum<SurfaceDeterminationMethod>(params, "method", {
                    {"GlobalAutomatic", SurfaceDeterminationMethod::GlobalAutomatic},
                    {"RoiMeanIso50", SurfaceDeterminationMethod::RoiMeanIso50}});
            if (params.contains("roiUsage") && !params["roiUsage"].isNull())
                start.surfaceRoiMode = GetEnum<SurfaceRoiMode>(params, "roiUsage", {
                    {"SelectionOnly", SurfaceRoiMode::SelectionOnly},
                    {"LocalSurface", SurfaceRoiMode::LocalSurface}});
            if (params.contains("searchDistanceMM") && !params["searchDistanceMM"].isNull())
                start.searchDistanceMm = GetNumber(params, "searchDistanceMM");
            start.backgroundSampleRoi = GetSelectedRoi(*panel->GetSession(), params["backgroundSampleRoi"], source->dataRevision);
            start.materialSampleRoi = GetSelectedRoi(*panel->GetSession(), params["materialSampleRoi"], source->dataRevision);
            if (params.contains("materialRange") && !params["materialRange"].isNull()) start.materialRange = GetArray<double, 2>(params["materialRange"]);
            // 缺省键与显式 null 都表示“按自动估计”；只有明确给出数值才作为手动初值。
            const auto isoParam = params.value("initialIsoValue");
            if (!isoParam.isUndefined() && !isoParam.isNull()) start.initialIsoValue = GetNumber(params, "initialIsoValue");
            if (start.componentSelection == SurfaceComponentSelection::Seeded && !params["seedModelPoint"].isNull()) start.seedModelPoint = GetArray<double, 3>(params["seedModelPoint"]);
            if(!params["parentGeneration"].toString().isEmpty())start.parentGeneration=GetRef(params["parentGeneration"]);
            start.analysisRoi = GetSelectedRoi(*panel->GetSession(), params["analysisRoi"], source->dataRevision);
            start.minimumObjectVoxels = GetId(params["minimumObjectVoxels"]);
            SurfaceStartRequest request{start};
            const QPointer<ModulePanel> owner(panel);
            const auto admission = feature->SendRequest(std::move(request), [owner, feature, id,requestedParameters,params,purpose,formalStatistics,selectedSurface,selectedPinned](SurfaceDeterminationResult result) {
                if (!owner) return;
                if(result.status==SurfaceResultStatus::Succeeded && purpose==SurfaceTaskPurpose::Determine){
                    *requestedParameters=params;
                    // 正式完成后自动选中新结果；显式历史选择在下一次新结果落地时让位。
                    if(GetDataRevisionRefValid(result.dataRevision)){
                        *selectedSurface=result.dataRevision;
                        *selectedPinned=false;
                    }
                }
                auto summary = GetSurface(feature,*formalStatistics);
                // 取消后可保留旧正式快照，完成记录仍须属于本次回调请求。
                summary["requestId"] = QString::number(result.requestId);
                summary["failureReason"] = static_cast<int>(result.failureReason);
                summary["status"] = static_cast<int>(result.status);
                summary["message"] = result.status == SurfaceResultStatus::Cancelled
                    ? QString("表面测定已取消。") : QString::fromStdString(result.message);
                owner->SetComplete(id, result.status == SurfaceResultStatus::Succeeded ? "Succeeded"
                    : result.status == SurfaceResultStatus::Cancelled ? "Cancelled" : "Failed", summary);
            });
            panel->SetAdmission(id, admission.status == SurfaceAdmissionStatus::Accepted,
                {{"status", static_cast<int>(admission.status)}, {"requestId", QString::number(admission.requestId)}});
        };
        panel->AttachAction("GlobalAutomatic",parameters,[send](auto id,const auto& p){send(id,p,SurfaceTaskPurpose::Determine);},TestPolicy::Compute,true);
        for(const auto& action:std::vector<std::pair<QString,SurfaceTaskPurpose>>{{"Preview",SurfaceTaskPurpose::Preview},{"Determine",SurfaceTaskPurpose::Determine}})
            panel->AttachAction(action.first,{},[panel,send,action](auto id,const auto& p){
                send(id,p.isEmpty() ? panel->GetActionParameters("GlobalAutomatic") : p,action.second);
            },TestPolicy::Compute,true);
        // 轻量轮廓预览：只读体数据、按当前阈值提取一至三个切片平面的 2D 等值线；
        // 不占用 Compute busy，不写数据图、不产生结果节点。
        panel->AttachAction("ContourPreview", {{"iso",0.0},{"cursor",QJsonArray{0.0,0.0,0.0}}},
            [panel,feature](auto id,const auto& p){
                const auto image=panel->GetSession()->GetImageDescriptor();
                if(!image){panel->SetComplete(id,"Rejected",{{"message","当前没有可用体数据"}});return;}
                SurfaceContourPreviewRequest request;
                request.source=image->dataRevision;
                request.iso=GetNumber(p,"iso");
                request.planeRole=static_cast<HostRenderViewRole>(p.value("planeRole").toInt(2));
                const auto cursor=p.value("cursor").toArray();
                for(int axis=0;axis<3 && axis<cursor.size();++axis)
                    request.cursorWorld[axis]=cursor[axis].toDouble();
                const auto targetViews=p.value("targetViews").toArray();
                if(!targetViews.isEmpty()) {
                    for(const auto& value:targetViews) {
                        const auto id=value.toString();
                        if(!id.isEmpty()) request.targetViews.viewIds.push_back(id.toStdString());
                        if(request.targetViews.viewIds.size()==3) break;
                    }
                } else {
                    const auto targetView=p.value("targetView").toString();
                    if(!targetView.isEmpty()) request.targetViews.viewIds.push_back(targetView.toStdString());
                }
                const auto admission=feature->SendRequest(std::move(request),{});
                if(admission.status==SurfaceAdmissionStatus::Accepted)
                    panel->SetComplete(id,"Succeeded",{{"message","轮廓预览已更新"}});
                else
                    panel->SetComplete(id,"Rejected",{{"message","轮廓预览不可用，请等待当前计算结束"}});
            },TestPolicy::View);
    }
    for (const QString action : {QString("Stop"), QString("Visibility"), QString("Clear"), QString("ClearPreview")}) {
        QJsonObject defaults;
        if (action == "Visibility") defaults = {{"isVisible", true}};
        if (action == "Stop") defaults = {{"targetRequestId", "0"}};
        panel->AttachAction(action, defaults, [panel, feature, action, selectedSurface, selectedPinned, lastCurrentSurface](auto id, const auto& params) {
            SurfaceDeterminationRequest request = SurfaceClearRequest{};
            if (action == "Visibility") {
                SurfaceVisibilityRequest visibility;
                visibility.isVisible = GetBool(params, "isVisible");
                const auto generation = params["generation"].toString();
                if (!generation.isEmpty()) visibility.generation = GetRef(generation);
                if (params.contains("is3DVisible") && !params["is3DVisible"].isNull())
                    visibility.is3DVisible = GetBool(params, "is3DVisible");
                if (params.contains("isSliceVisible") && !params["isSliceVisible"].isNull())
                    visibility.isSliceVisible = GetBool(params, "isSliceVisible");
                request = visibility;
            }
            else if (action == "Stop") { panel->CancelReadTasks();request = SurfaceStopRequest{GetId(params["targetRequestId"])}; }
            else if (action == "ClearPreview") request = SurfaceClearPreviewRequest{};
            const QPointer<ModulePanel> owner(panel);
            const auto admission = feature->SendRequest(std::move(request), [owner, id, action, selectedSurface, selectedPinned, lastCurrentSurface](SurfaceDeterminationResult result) {
                // 清除正式表面成功后回到“无正式结果”态：旧代仍留在图历史里可浏览/整删，
                // 但不能继续充当历史选中，否则 run 会被“历史表面只读”永久禁用。
                if (action == "Clear" && result.status == SurfaceResultStatus::Succeeded) {
                    *selectedSurface = DataRevisionRef{};
                    *selectedPinned = false;
                    *lastCurrentSurface = DataRevisionRef{};
                }
                if (owner) owner->SetComplete(id, result.status == SurfaceResultStatus::Succeeded ? "Succeeded"
                    : result.status == SurfaceResultStatus::Cancelled ? "Cancelled" : "Failed",
                    {{"requestId", QString::number(result.requestId)}, {"message", QString::fromStdString(result.message)}});
            });
            panel->SetAdmission(id, admission.status == SurfaceAdmissionStatus::Accepted,
                {{"requestId", QString::number(admission.requestId)}, {"admission", static_cast<int>(admission.status)}});
        }, action == "Stop" ? TestPolicy::Stop
            : action == "ClearPreview" ? TestPolicy::View : TestPolicy::Change);
    }
    // 表面图层显隐：3D 网格与 2D 截线独立开关，走同一 SurfaceVisibilityRequest。
    // 验证树修正：Set3DVisible 必须驱动 is3DVisible，SetSliceVisible 驱动 isSliceVisible；
    // 图层开关不得把叠加层总可见性 isVisible 置 false（否则会整体 RemoveDisplay）。
    for (const auto& layer : {std::make_pair(QString("Set3DVisible"), true),
                              std::make_pair(QString("SetSliceVisible"), false)}) {
        panel->AttachAction(layer.first, {{"isVisible", true}},
            [panel, feature, is3D = layer.second](auto id, const auto& params) {
                SurfaceVisibilityRequest visibility;
                const bool layerVisible = params.contains("layerVisible")
                    ? GetBool(params, "layerVisible") : GetBool(params, "isVisible");
                const auto generation = params["generation"].toString();
                const auto state = feature->GetState();
                visibility.isVisible = state.isOverlayVisible;
                if (!generation.isEmpty()) {
                    visibility.generation = GetRef(generation);
                    const auto current = feature->GetGenerationVisibility(visibility.generation);
                    if (!current) throw std::invalid_argument("正式表面已不可用");
                    visibility.isVisible = current->isVisible;
                }
                if (is3D) visibility.is3DVisible = layerVisible;
                else visibility.isSliceVisible = layerVisible;
                const QPointer<ModulePanel> owner(panel);
                const auto admission = feature->SendRequest(std::move(visibility),
                    [owner, id](SurfaceDeterminationResult result) {
                        if (owner) owner->SetComplete(id,
                            result.status == SurfaceResultStatus::Succeeded ? "Succeeded"
                            : result.status == SurfaceResultStatus::Cancelled ? "Cancelled" : "Failed",
                            {{"requestId", QString::number(result.requestId)},
                             {"message", QString::fromStdString(result.message)}});
                    });
                panel->SetAdmission(id, admission.status == SurfaceAdmissionStatus::Accepted,
                    {{"requestId", QString::number(admission.requestId)},
                     {"admission", static_cast<int>(admission.status)}});
            }, TestPolicy::Change);
    }
    for (const QString destination : {QString("Display"), QString("Gap"), QString("Part")})
        panel->AttachAction("CopyIsoTo" + destination, {}, [panel, feature, destination](auto id, const auto& p) {
            const auto target = p["generation"].toString();
            const auto state = feature->GetState();
            const auto generation = target.isEmpty() ? nullptr : feature->GetSurfaceSnapshot(GetRef(target));
            if (!target.isEmpty() && !generation) throw std::invalid_argument("正式表面已不可用");
            const auto estimate = generation ? generation->isoEstimate : state.isoEstimate;
            const auto source = generation ? generation->sourceRevision : state.sourceRevision;
            const auto current = panel->GetSession()->GetImageDescriptor();
            if (!estimate || !current || source != current->dataRevision)
                throw std::invalid_argument("当前输入没有有效 ISO 估计");
            const auto iso = estimate->isoValue;
            if (destination == "Display") {
                const auto view = panel->GetSession()->GetRenderViewState({"primary-3d"});
                if (!view || (view->viewMode != HostRenderMode::IsoSurface && view->viewMode != HostRenderMode::CompositeIsoSurface))
                    throw std::invalid_argument("主三维当前不是等值面模式，请先切换显示模式");
                HostViewSetRequest request; request.targetView.viewId = "primary-3d"; request.iso = iso;
                panel->SendHost(id, std::move(request));
            } else {
                const auto copy = panel->GetContext().workflow.onCopyParameters;
                if (!copy) throw std::invalid_argument("参数目标不可用");
                copy(destination, "Start", destination == "Gap" ? QJsonObject{{"isoMode", "AbsoluteValue"}, {"absoluteIsoValue", iso}} : QJsonObject{{"threshold", iso}});
                panel->SetComplete(id, "ParametersCopied", {{"iso", iso}});
            }
        });
    panel->AttachAction("SamplePoints", {{"maxPoints", "128"}}, [panel, feature, selectedSurface](auto id, const auto& p) {
        const auto limit = GetId(p["maxPoints"]);
        if (limit == 0 || limit > 4096) throw std::invalid_argument("最大采样点数必须为 1～4096");
        const auto input = panel->GetSession()->GetImageDescriptor();
        // 采样跟随页面所选正式修订；未显式选择时才回落到 active/预览。
        const auto ref = p["generation"].toString();
        const auto revision = ref.isEmpty() ? *selectedSurface : GetRef(ref);
        const bool anchored = GetDataRevisionRefValid(revision);
        auto snapshot = anchored ? feature->GetSurfaceSnapshot(revision) : feature->GetSurfaceSnapshot();
        if (!anchored && (!snapshot || !input || snapshot->sourceRevision != input->dataRevision))
            snapshot = feature->GetPreviewSnapshot();
        if (!snapshot || !snapshot->points || (!anchored && (!input || snapshot->sourceRevision != input->dataRevision)))
            throw std::invalid_argument("当前输入没有网格点");
        const auto& points = *snapshot->points;
        const auto stride = std::max<std::size_t>(1, (points.size() + limit - 1) / limit);
        QJsonArray samples;
        for (std::size_t index = 0; index < points.size(); index += stride)
            samples.append(QJsonObject{{"vertexId", QString::number(index)}, {"sourcePoint", GetValues(points[index].positionModel)},
                {"normal", GetValues(points[index].normalModel)}, {"flags", static_cast<int>(points[index].flags)},
                {"validSupportRatio", points[index].validSupportRatio}, {"fitResidual", points[index].fitResidual},
                {"localizationSigma", points[index].estimatedLocalizationSigma}});
        QJsonArray inputs;
        for(const auto& input:snapshot->inputs)inputs.append(QJsonObject{{"role",QString::fromStdString(input.role)},{"revision",GetRefText(input.source)}});
        panel->SetComplete(id, "Observed", {{"mesh", GetRefText(snapshot->meshRevision)}, {"source", GetRefText(snapshot->sourceRevision)},
            {"generation",GetRefText(snapshot->dataRevision)},{"canonicalParameters",QString::fromStdString(snapshot->canonicalParameters)},{"inputs",inputs},
            {"samples", samples}, {"totalPoints", QString::number(points.size())}});
    }, TestPolicy::Read);
    // 表面节点右键“属性”：摘要一次读取，对象明细按页读取，避免为大量对象一次创建全部行控件。
    const auto surfaceProperties = std::make_shared<QPointer<SurfacePropertiesDialog>>();
    panel->AttachAction("SurfaceProperties", {}, [panel, feature, formalStatistics, surfaceProperties, selectedSurface](auto id, const auto& p) {
        if (!*surfaceProperties) *surfaceProperties = new SurfacePropertiesDialog(panel);
        auto* dialog = surfaceProperties->data();
        const auto current = panel->GetSession()->GetImageDescriptor();
        // 属性读取跟随页面所选 dataRevision；历史选择只读展示，不改 active。
        const auto ref = p["generation"].toString();
        const auto revision = ref.isEmpty() ? *selectedSurface : GetRef(ref);
        auto target = GetDataRevisionRefValid(revision)
            ? feature->GetSurfaceSnapshot(revision) : feature->GetSurfaceSnapshot();
        if (!target && !ref.isEmpty()) throw std::invalid_argument("正式表面已不可用");
        if (!target) target = feature->GetSurfaceSnapshot();
        const auto active = feature->GetSurfaceSnapshot();
        const bool anchored = target && (!active || target->dataRevision != active->dataRevision);
        const std::shared_ptr<const SurfaceGenerationSnapshot> anchoredTarget = anchored ? target : nullptr;
        const auto read = [feature, formalStatistics, current, target, active, anchoredTarget](std::uint64_t offset, std::size_t count) {
            auto summary = GetSurface(feature, *formalStatistics, static_cast<std::size_t>(offset), count, anchoredTarget);
            const auto snapshot = anchoredTarget ? target : active;
            if (!snapshot) return summary;
            summary["purpose"] = static_cast<int>(snapshot->purpose);
            summary["source"] = GetRefText(snapshot->sourceRevision);
            summary["formalSource"] = GetRefText(snapshot->sourceRevision);
            summary["generation"] = GetRefText(snapshot->dataRevision);
            summary["mesh"] = GetRefText(snapshot->meshRevision);
            summary["resultRevision"] = QString::number(snapshot->resultRevision);
            summary["requestId"] = QString::number(snapshot->requestId);
            summary["modelUnit"] = QString::fromStdString(snapshot->modelUnit);
            summary["coordinateFrame"] = QString::fromStdString(snapshot->coordinateFrame);
            summary["resultScope"] = QString::fromStdString(snapshot->resultScope);
            summary["algorithmRevision"] = QString::number(snapshot->algorithmRevision);
            summary["parameterFingerprint"] = QString::number(snapshot->parameterFingerprint);
            summary["isCurrentInput"] = current && snapshot->sourceRevision == current->dataRevision;
            return summary;
        };
        dialog->ShowProperties(read);
        const auto snapshot = target;
        panel->SetComplete(id, "Observed", snapshot ? QJsonObject{{"mesh", GetRefText(snapshot->meshRevision)}, {"source", GetRefText(snapshot->sourceRevision)}} : QJsonObject{});
    }, TestPolicy::Read);
    panel->AttachAction("ExportNominalMeshFixture", {{"outputPath", ""}, {"transform", GetValues(roiIdentityMatrix)}, {"selectionOnly", true}},
        [panel, feature, selectedSurface](auto id, const auto& p) {
            const auto input = panel->GetSession()->GetImageDescriptor();
            // 显式选中历史修订时按历史快照导出（只读）；未选择时保持 active 口径与源一致性校验。
            const bool anchored=GetDataRevisionRefValid(*selectedSurface);
            const auto snapshot = anchored?feature->GetSurfaceSnapshot(*selectedSurface):feature->GetSurfaceSnapshot();
            if (!snapshot || !snapshot->points || !snapshot->triangleIndices || snapshot->triangleIndices->empty()
                || (!anchored && (!input || snapshot->sourceRevision != input->dataRevision)))
                throw std::invalid_argument("当前输入没有正式测量表面");
            const auto transform = GetAffineMatrix(p["transform"], true);
            const auto path = GetText(p, "outputPath");
            const auto selectionOnly=GetBool(p,"selectionOnly");
            panel->StartReadTask(id,"Exported",[snapshot,transform,path,selectionOnly](const ReadTaskContext& context){
                const auto count=ExportSurfaceFixture(path,*snapshot,transform,selectionOnly,context.checkpoint,context.commit);
                return QJsonObject{{"mesh",GetRefText(snapshot->meshRevision)},{"source",GetRefText(snapshot->sourceRevision)},
                    {"generation",GetRefText(snapshot->dataRevision)},{"triangleCount",QString::number(count)}};
            });
        }, TestPolicy::Read);
    struct MeasurementState final {
        std::uint64_t requested=0,completed=0;
        std::shared_ptr<const SurfaceMeasurementSelection> selection;
    };
    const auto measurement=std::make_shared<MeasurementState>();
    panel->AttachAction("CancelRead",{},[panel](auto id,const auto&){const auto accepted=panel->CancelReadTasks();panel->SetComplete(id,"Observed",{{"acceptedTasks",QString::number(accepted)}});},TestPolicy::Stop);
    panel->AttachAction("MeasurementSelection", {{"minSupportRatio", .5}, {"maxLocalizationSigma", .5}, {"maxSurfaceFitResidual", 1.}},
        [panel,feature,measurement,selectedSurface](auto id,const auto& p) {
            const bool anchored=GetDataRevisionRefValid(*selectedSurface);
            const auto snapshot=anchored?feature->GetSurfaceSnapshot(*selectedSurface):feature->GetSurfaceSnapshot();
            const auto input=panel->GetSession()->GetImageDescriptor();
            if(!snapshot||(!anchored&&(!input||snapshot->sourceRevision!=input->dataRevision)))
                throw std::invalid_argument("当前输入没有正式测量表面");
            SurfaceMeasurementCriteria criteria{GetNumber(p,"minSupportRatio"),GetNumber(p,"maxLocalizationSigma"),GetNumber(p,"maxSurfaceFitResidual")};
            auto output=std::make_shared<std::shared_ptr<const SurfaceMeasurementSelection>>();
            panel->StartReadTask(id,"Observed",[snapshot,criteria,p,id,output](const ReadTaskContext& context){
                const auto selected=ReadSurfaceMeasurement(*snapshot,criteria,context.checkpoint);*output=selected;
                QJsonArray vertices,triangles;
                for(std::size_t i=0;i<std::min<std::size_t>(256,selected->vertices.size());++i)vertices.append(QString::number(selected->vertices[i]));
                for(std::size_t i=0;i<std::min<std::size_t>(256,selected->triangles.size());++i)triangles.append(QString::number(selected->triangles[i]));
                return QJsonObject{{"source",GetRefText(selected->source)},{"mesh",GetRefText(selected->mesh)},
                    {"generation",GetRefText(selected->generation)},{"selectionId",QString::number(id)},
                    {"vertexIds",vertices},{"triangleIds",triangles},{"idPageLimit",256},
                    {"nextVertexOffset",QString::number(vertices.size())},{"nextTriangleOffset",QString::number(triangles.size())},
                    {"verticesComplete",static_cast<std::size_t>(vertices.size())==selected->vertices.size()},
                    {"trianglesComplete",static_cast<std::size_t>(triangles.size())==selected->triangles.size()},
                    {"totalVertices",QString::number(selected->totalVertices)},{"selectedVertices",QString::number(selected->vertices.size())},
                    {"totalTriangles",QString::number(selected->totalTriangles)},{"selectedTriangles",QString::number(selected->triangles.size())},
                    {"degenerateTriangles",QString::number(selected->degenerate)},{"rejectedQualityTriangles",QString::number(selected->rejectedQuality)},{"criteria",p}};
            },[measurement,output,id]{if(measurement->requested==id){measurement->completed=id;measurement->selection=*output;}});
            measurement->requested=id;
        },TestPolicy::Read);
    panel->AttachAction("ReadMeasurementSelection",{{"selectionId","latest"},{"kind","Triangles"},{"pageOffset","0"},{"pageSize","256"}},
        [panel,measurement](auto id,const auto& p){
            const auto selected=measurement->selection;const auto selectionId=p["selectionId"]=="latest"?measurement->completed:GetId(p["selectionId"]);
            if(!selected||selectionId!=measurement->completed)throw std::invalid_argument("筛选编号已失效，请显式重新读取测量选区");
            const auto kind=GetText(p,"kind");if(kind!="Triangles"&&kind!="Vertices")throw std::invalid_argument("编号种类无效");
            const auto& ids=kind=="Triangles"?selected->triangles:selected->vertices;
            const auto offset=GetId(p["pageOffset"]),count=GetId(p["pageSize"]);
            if(offset>ids.size()||!count||count>4096)throw std::invalid_argument("编号分页范围无效，页大小应为 1～4096");
            const auto end=offset+std::min<std::uint64_t>(count,ids.size()-offset);QJsonArray page;
            for(auto i=offset;i<end;++i)page.append(QString::number(ids[static_cast<std::size_t>(i)]));
            panel->SetComplete(id,"Observed",{{"selectionId",QString::number(selectionId)},{"generation",GetRefText(selected->generation)},
                {"kind",kind},{"ids",page},{"next",QString::number(end)},{"total",QString::number(ids.size())},{"complete",end==ids.size()}});
        },TestPolicy::Read);
    panel->AttachAction("ExportComparison", {{"outputPath",""}}, [panel,feature,selectedSurface](auto id,const auto& p){
        const bool anchored=GetDataRevisionRefValid(*selectedSurface);
        auto snapshot=anchored?feature->GetSurfaceSnapshot(*selectedSurface):feature->GetSurfaceSnapshot();
        if(!snapshot&&!anchored)snapshot=feature->GetPreviewSnapshot();
        if(!snapshot||!snapshot->points)throw std::runtime_error("表面点不可用");
        const auto path=GetText(p,"outputPath");
        panel->StartReadTask(id,"Exported",[snapshot,path](const ReadTaskContext& context){
            ExportSurfaceComparison(path,*snapshot,context.checkpoint,context.commit);
            return QJsonObject{{"points",QString::number(snapshot->points->size())},{"triangles",QString::number(snapshot->triangleIndices?snapshot->triangleIndices->size()/3:0)},
                {"canonicalParameters",QString::fromStdString(snapshot->canonicalParameters)},{"objectCount",QString::number(snapshot->objects?snapshot->objects->size():0)},
                {"generation",GetRefText(snapshot->dataRevision)},{"coordinateFrame",QString::fromStdString(snapshot->coordinateFrame)}};
        });
    },TestPolicy::Read);

    // 方案 B：不落大文件，按与文件导出相同的列/顺序/17 位精度流式计算 SHA-256。
    panel->AttachAction("ExportComparisonDigest", {{"outputPath",""}, {"transform", GetValues(roiIdentityMatrix)}}, [panel,feature,selectedSurface](auto id,const auto& p){
        const auto input=panel->GetSession()->GetImageDescriptor();
        const bool anchored=GetDataRevisionRefValid(*selectedSurface);
        const auto snapshot=anchored?feature->GetSurfaceSnapshot(*selectedSurface):feature->GetSurfaceSnapshot();
        if(!snapshot||(!anchored&&(!input||snapshot->sourceRevision!=input->dataRevision))||!snapshot->points||!snapshot->triangleIndices)
            throw std::invalid_argument("当前输入没有正式测量表面");
        const auto path=GetText(p,"outputPath");
        const auto transform=GetAffineMatrix(p["transform"], true);
        panel->StartReadTask(id,"Exported",[snapshot,path,transform](const ReadTaskContext& context){
            const auto csv=DigestSurfaceComparisonBody(*snapshot,context.checkpoint);
            const auto ply=DigestSurfaceFixture(*snapshot,transform,false,context.checkpoint);
            QString body;
            QTextStream out(&body);out.setLocale(QLocale::c());
            out<<"csv_body_sha256="<<QString::fromLatin1(csv)<<'\n';
            out<<"ply_sha256="<<QString::fromLatin1(ply)<<'\n';
            out<<"points="<<qulonglong(snapshot->points->size())<<'\n';
            out<<"triangles="<<qulonglong(snapshot->triangleIndices->size()/3)<<'\n';
            out<<"objects="<<qulonglong(snapshot->objects?snapshot->objects->size():0)<<'\n';
            out.flush();
            QSaveFile file(path);
            if(!file.open(QIODevice::WriteOnly|QIODevice::Text))throw std::runtime_error("无法写表面摘要文件");
            if(file.write(body.toUtf8())<0)throw std::runtime_error("表面摘要写入失败");
            context.commit([&file]{ if(!file.commit())throw std::runtime_error("表面摘要提交失败"); });
            return QJsonObject{{"csvBodySha256",QString::fromLatin1(csv)},{"plySha256",QString::fromLatin1(ply)},
                {"points",QString::number(snapshot->points->size())},{"triangles",QString::number(snapshot->triangleIndices->size()/3)}};
        });
    },TestPolicy::Read);

    // P1 验收：旧/新实现都要给出显示空间索引的全量哈希（order 与 inverse 逐项），
    // 只读正式测量网格，不改变产品行为。
    panel->AttachAction("ExportOrderDigest", {{"outputPath",""}}, [panel,feature,selectedSurface](auto id,const auto& p){
        const bool anchored=GetDataRevisionRefValid(*selectedSurface);
        const auto snapshot=anchored?feature->GetSurfaceSnapshot(*selectedSurface):feature->GetSurfaceSnapshot();
        if(!snapshot||!snapshot->points||!snapshot->triangleIndices)throw std::invalid_argument("没有正式测量表面");
        const auto path=GetText(p,"outputPath");
        panel->StartReadTask(id,"Exported",[snapshot,path](const ReadTaskContext& context){
            const auto pointCount=snapshot->points->size();
            const auto& triangles=*snapshot->triangleIndices;
            auto positions=std::make_shared<DataArray<double>>(pointCount*3);
            for(std::size_t i=0;i<pointCount;++i){if(i%4096==0)context.checkpoint();
                const auto& position=(*snapshot->points)[i].positionModel;
                (*positions)[3*i]=position[0];(*positions)[3*i+1]=position[1];(*positions)[3*i+2]=position[2];}
            auto indices=std::make_shared<DataArray<std::uint64_t>>(triangles.size());
            for(std::size_t i=0;i<triangles.size();++i){if(i%4096==0)context.checkpoint();(*indices)[i]=triangles[i];}
            const auto mesh=MeshPayloadBuilder::Build(std::move(positions),std::move(indices));
            if(!mesh)throw std::runtime_error("显示网格重建失败");
            const auto order=FeatureInternal::SpatialFaceOrder::Build(*mesh,[&]{return context.getCancelled && context.getCancelled();});
            const auto faces=mesh->GetTriangleIndices().size()/3;
            QCryptographicHash orderHash(QCryptographicHash::Sha256),inverseHash(QCryptographicHash::Sha256);
            for(std::size_t i=0;i<faces;++i){
                if(i%4096==0)context.checkpoint();
                const std::uint64_t face=order.GetFace(i);
                orderHash.addData(reinterpret_cast<const char*>(&face),int(sizeof(face)));
                const std::uint64_t spatial=order.GetSpatial(i);
                inverseHash.addData(reinterpret_cast<const char*>(&spatial),int(sizeof(spatial)));
            }
            // 测试侧校验：严格逆排列 inverse[order[i]]==i 与 order[inverse[f]]==f。
            bool permutationOk=true;std::uint64_t permutationFail=UINT64_MAX;
            for(std::size_t i=0;i<faces;++i){
                if(i%4096==0)context.checkpoint();
                const auto face=order.GetFace(i);
                if(face>=faces || order.GetSpatial(face)!=static_cast<std::uint64_t>(i)){
                    permutationOk=false;permutationFail=i;break;
                }
            }
            if(permutationOk)for(std::size_t f=0;f<faces;++f){
                if(f%4096==0)context.checkpoint();
                const auto spatial=order.GetSpatial(f);
                if(spatial>=faces || order.GetFace(spatial)!=static_cast<std::uint64_t>(f)){
                    permutationOk=false;permutationFail=f;break;
                }
            }
            // 测试侧校验：GetRange 窗口与 order 顺序一致（整页覆盖与中点分割两种）。
            bool rangeOk=true;std::uint64_t rangeFail=UINT64_MAX;
            const auto page=FeatureInternal::SpatialFaceOrder::pageFaces;
            for(std::size_t begin=0;begin<faces;begin+=page){
                const auto end=std::min<std::size_t>(faces,begin+page);
                std::uint64_t low=UINT64_MAX,high=0;
                for(auto i=begin;i<end;++i){
                    if(i%4096==0)context.checkpoint();
                    const auto face=order.GetFace(i);
                    low=std::min(low,face);high=std::max(high,face);
                }
                const auto all=order.GetRange(begin,end,low,high+1);
                if(all.first!=begin||all.second!=end){rangeOk=false;rangeFail=begin;break;}
                if(low<high){
                    const auto middle=low+(high-low)/2;
                    auto expect=begin;
                    while(expect<end&&order.GetFace(expect)<middle)++expect;
                    const auto part=order.GetRange(begin,end,middle,high+1);
                    if(part.first!=expect||part.second!=end){rangeOk=false;rangeFail=begin;break;}
                }
            }
            QString body;
            QTextStream out(&body);out.setLocale(QLocale::c());
            out<<"order_sha256="<<QString::fromLatin1(orderHash.result().toHex())<<'\n';
            out<<"inverse_sha256="<<QString::fromLatin1(inverseHash.result().toHex())<<'\n';
            out<<"permutation_ok="<<(permutationOk?1:0)<<'\n';
            out<<"permutation_fail="<<qulonglong(permutationFail)<<'\n';
            out<<"range_ok="<<(rangeOk?1:0)<<'\n';
            out<<"range_fail="<<qulonglong(rangeFail)<<'\n';
            out<<"faces="<<qulonglong(faces)<<'\n';
            out<<"points="<<qulonglong(pointCount)<<'\n';
            out.flush();
            QSaveFile file(path);
            if(!file.open(QIODevice::WriteOnly|QIODevice::Text))throw std::runtime_error("无法写显示序摘要文件");
            if(file.write(body.toUtf8())<0)throw std::runtime_error("显示序摘要写入失败");
            context.commit([&file]{ if(!file.commit())throw std::runtime_error("显示序摘要提交失败"); });
            return QJsonObject{{"orderSha256",QString::fromLatin1(orderHash.result().toHex())},
                {"inverseSha256",QString::fromLatin1(inverseHash.result().toHex())},
                {"permutationOk",permutationOk},{"rangeOk",rangeOk},{"faces",QString::number(faces)}};
        });
    },TestPolicy::Read);
#if defined(MANUAL_ALIGNMENT)
    panel->AttachAction("OpenAlignment", {}, [panel,feature](auto id, const auto& p) {
        const auto ref = p["generation"].toString();
        const auto surface = ref.isEmpty() ? feature->GetSurfaceSnapshot() : feature->GetSurfaceSnapshot(GetRef(ref));
        if (!surface) throw std::invalid_argument("正式测量表面不可用");
        if (panel->GetContext().workflow.onNavigate) panel->GetContext().workflow.onNavigate("Alignment", "ImportReference", {{"source",GetRefText(surface->sourceRevision)},{"mesh",GetRefText(surface->meshRevision)}});
        panel->SetComplete(id, "ParametersCopied", {{"source",GetRefText(surface->sourceRevision)},{"mesh",GetRefText(surface->meshRevision)},{"message", "已带入正式网格；请准备该目标的名义参考"}});
    }, TestPolicy::Read);
#endif
#if defined(MANUAL_WALL)
    panel->AttachAction("OpenWall",{},[panel,feature](auto id,const auto&) {
        const auto surface=feature->GetSurfaceSnapshot();
        if(!surface) throw std::invalid_argument("正式测量表面不可用");
        const auto labels=panel->GetContext().workflow.getPartLabels ? panel->GetContext().workflow.getPartLabels() : DataRevisionRef{};
        QJsonObject patch{{"source",GetRefText(surface->sourceRevision)},{"mesh",GetRefText(surface->meshRevision)}};
        if(GetDataRevisionRefValid(labels)) patch["labels"]=GetRefText(labels);
        if(surface->resolvedParams.initialIsoValue) patch["materialThreshold"]=*surface->resolvedParams.initialIsoValue;
        if(panel->GetContext().workflow.onNavigate) panel->GetContext().workflow.onNavigate("Wall","Start",patch);
        panel->SetComplete(id,"ParametersCopied",{{"message",GetDataRevisionRefValid(labels) ? "已带入同源测量表面，请核对材料标签。" : "已带入测量表面，仍需生成同源零件标签。"}});
    },TestPolicy::Read);
#endif
    panel->observeInBackground = true;
    panel->onObserve = [panel, feature,requestedParameters,formalStatistics,selectedPinned,getEstimateSnapshot,describeSelection] {
        const auto image = panel->GetSession()->GetImageDescriptor();
        if (image) {
            auto* form = panel->GetParameterEditor("GlobalAutomatic");
            auto range = image->scalarRange;
            try {
                const auto requested = form->GetField("materialRange")->GetValue();
                if (!requested.isNull()) range = GetArray<double,2>(requested);
            } catch (const std::exception&) { /* 未完成的手工输入留给提交校验。 */ }
            form->GetField("initialIsoValue")->SetDefaultValue(range[0] * 0.5 + range[1] * 0.5);
            form->GetField("materialRange")->SetDefaultValue(GetValues(image->scalarRange));
        }
        auto summary = GetSurface(feature,*formalStatistics);
        const auto state = feature->GetState();
        // R2-4：渐进显示批次在业务终态之后才完成；仅当当前显示字段确实属于同一次
        // 正式 Determine（无预览接管、无历史显示代覆盖、未被显式钉住）时才合并。
        // 预览/新请求/历史显示代会让 state 显示字段归属别的视域，严禁串写旧记录。
        const auto formalSnapshot = feature->GetSurfaceSnapshot();
        const auto workflowHistorical = panel->GetContext().workflow.isHistoricalSurfaceDisplayed;
        const bool historicalDisplayed = workflowHistorical && workflowHistorical();
        const bool displayOwnedByFormal = formalSnapshot
            && formalSnapshot->purpose == SurfaceTaskPurpose::Determine
            && !feature->GetPreviewSnapshot()
            && state.purpose == SurfaceTaskPurpose::Determine
            && state.requestId == formalSnapshot->requestId
            && !*selectedPinned
            && !historicalDisplayed;
        if (displayOwnedByFormal
            && (state.hasDisplayFailure
                || (state.isDisplayComplete && state.displayLoadedBatches > 0))) {
            panel->GetContext().records.UpdateSurfaceDisplayState(
                QString::number(formalSnapshot->requestId),
                QJsonObject{{"isDisplayComplete", state.isDisplayComplete},
                    {"hasDisplayFailure", state.hasDisplayFailure},
                    {"displayLoadedBatches", QString::number(state.displayLoadedBatches)},
                    {"displayRequestedBatches", QString::number(state.displayRequestedBatches)},
                    {"displayMessage", QString::fromStdString(state.displayMessage)},
                    {"hasDisplayGeometry", state.displayLoadedBatches > 0}});
        }
        const auto snapshot = formalSnapshot;
        const auto input = panel->GetSession()->GetImageDescriptor();
        const auto preview = feature->GetPreviewSnapshot();
        const bool current = input && snapshot && snapshot->sourceRevision == input->dataRevision;
        const bool hasPreview = input && preview && preview->sourceRevision == input->dataRevision;
        const bool measured = current && GetDataRevisionRefValid(snapshot->meshRevision)
            && snapshot->purpose == SurfaceTaskPurpose::Determine && feature->GetResultValidity(snapshot->dataRevision).canMeasure;
        const auto estimateSnapshot=getEstimateSnapshot();
        summary["hasIso"] = estimateSnapshot&&(estimateSnapshot->isoEstimate.has_value()||estimateSnapshot->resolvedParams.initialIsoValue.has_value());
        if(estimateSnapshot){
            if(estimateSnapshot->isoEstimate)summary["isoEstimate"]=GetIsoEstimate(*estimateSnapshot->isoEstimate);
            else if(estimateSnapshot->resolvedParams.initialIsoValue)summary["isoEstimate"]=QJsonObject{{"iso",*estimateSnapshot->resolvedParams.initialIsoValue}};
        }else summary.remove("isoEstimate");
        const auto display = panel->GetSession()->GetRenderViewState({"primary-3d"});
        summary["canApplyIsoToDisplay"] = display && (display->viewMode == HostRenderMode::IsoSurface || display->viewMode == HostRenderMode::CompositeIsoSurface);
        summary["hasPreview"] = hasPreview;
        summary["hasInput"] = image.has_value();
        summary["hasResult"] = current || hasPreview || summary["hasIso"].toBool();
        summary["hasMesh"] = (current && GetDataRevisionRefValid(snapshot->meshRevision)) || hasPreview;
        summary["isOverlayVisible"] = state.isOverlayVisible;
        summary["is3DVisible"] = state.is3DVisible;
        summary["isSliceVisible"] = state.isSliceVisible;
        const auto displayKey = hasPreview ? QString::number(preview->requestId) : summary["mesh"].toString();
        panel->GetParameterEditor("Visibility")->GetField("isVisible")->SetAppliedBoolean(summary["hasMesh"].toBool() ? QJsonValue(state.isOverlayVisible) : QJsonValue(), displayKey, summary["hasMesh"].toBool() ? QString() : "当前没有可用表面");
        panel->GetParameterEditor("ObjectPicking")->GetField("isEnabled")->SetAppliedBoolean(state.isObjectPickingEnabled,GetRefText(state.selectionGeneration));
        summary["hasMeasurement"] = measured;
        summary["isFormalCurrent"]=current;
        try {
            const auto draft=panel->GetActionParameters("GlobalAutomatic");
            QJsonObject formal=*requestedParameters;
            if(snapshot) {
                const auto& p=snapshot->requestedParams;
                formal["componentSelection"]=p.componentSelection==SurfaceComponentSelection::Largest?"Largest":p.componentSelection==SurfaceComponentSelection::Seeded?"Seeded":"All";
                formal["initialIsoValue"]=p.initialIsoValue?QJsonValue(*p.initialIsoValue):QJsonValue();
                formal["materialRange"]=p.materialRange?QJsonValue(GetValues(*p.materialRange)):QJsonValue();
                if(p.componentSelection==SurfaceComponentSelection::Seeded)formal["seedModelPoint"]=p.seedModelPoint?QJsonValue(GetValues(*p.seedModelPoint)):QJsonValue();
                else formal.remove("seedModelPoint");
                formal["minimumObjectVoxels"]=QString::number(p.minimumObjectVoxels);
                formal["analysisRoi"]=p.analysisRoi?GetRefText(*p.analysisRoi):QString();
                formal["method"]=p.method==SurfaceDeterminationMethod::RoiMeanIso50
                    ?QStringLiteral("RoiMeanIso50"):QStringLiteral("GlobalAutomatic");
                formal["roiUsage"]=p.surfaceRoiMode==SurfaceRoiMode::LocalSurface
                    ?QStringLiteral("LocalSurface"):QStringLiteral("SelectionOnly");
                formal["backgroundSampleRoi"]=p.backgroundSampleRoi?GetRefText(*p.backgroundSampleRoi):QString();
                formal["materialSampleRoi"]=p.materialSampleRoi?GetRefText(*p.materialSampleRoi):QString();
                formal["searchDistanceMM"]=p.searchDistanceMm?QJsonValue(*p.searchDistanceMm):QJsonValue();
                summary["formalMesh"]=GetRefText(snapshot->meshRevision);
                summary["formalParameterFingerprint"]=QString::number(snapshot->parameterFingerprint);
            }
            // draft 不含 source 键：必须先完成草稿判等，再加入仅供回显的 source 快照。
            summary["parametersChanged"]=current && draft!=formal;
            if(snapshot) {
                const auto& p=snapshot->requestedParams;
                formal["source"]=p.method==SurfaceDeterminationMethod::RoiMeanIso50
                    ?QStringLiteral("roiSamples")
                    :(p.initialIsoValue.has_value()||p.materialRange.has_value())
                        ?QStringLiteral("manual"):QStringLiteral("auto");
                summary["formalParameters"]=formal;
            }
        }
        catch(const std::exception&){summary["parametersChanged"]=true;}
        summary["isBusy"] = state.stage == SurfaceDeterminationStage::Preparing || state.stage == SurfaceDeterminationStage::ThresholdEstimation
            || state.stage == SurfaceDeterminationStage::SeedExtraction || state.stage == SurfaceDeterminationStage::SubvoxelRefinement
            || state.stage == SurfaceDeterminationStage::TopologyValidation || state.stage == SurfaceDeterminationStage::Committing || state.stage == SurfaceDeterminationStage::Stopping;
        // 正式结果列表、选中身份与只读判定随观察一并落定，原型页据此启停控件。
        describeSelection(summary);
        panel->SetState(summary);
    };
    panel->getAlgorithmProgress = [feature](const QString& requestId) -> std::optional<double> {
        const auto state = feature->GetState();
        if (requestId != QString::number(state.requestId)) return std::nullopt;
        return state.progress01;
    };
    panel->onStop = [panel] { panel->SendAction("Stop", {{"targetRequestId", "0"}}); };
    const QPointer<ModulePanel> grayOwner(panel);
    grayOwner->onGrayStatistics=[grayOwner,getEstimateSnapshot] {
        if(!grayOwner || grayOwner->GetContext().workflow.GetIsClosing())return false;
        const auto snapshot=getEstimateSnapshot();const auto estimate=snapshot?snapshot->isoEstimate:std::optional<SurfaceIsoEstimate>{};const auto source=snapshot?snapshot->sourceRevision:DataRevisionRef{};
        const auto input=grayOwner->GetSession()->GetImageDescriptor();
        if(!estimate || estimate->sampleCount==0 || !input || source!=input->dataRevision)return false;
        QJsonArray counts,edges;for(auto value:estimate->histogramCounts)counts.append(static_cast<double>(value));for(auto value:estimate->histogramEdges)edges.append(value);
        const auto estimateRoi=snapshot->requestedParams.analysisRoi?GetRefText(*snapshot->requestedParams.analysisRoi):QString();
        // 样本 ROI 定阈值与局部起轮廓使用不同采样域，描述必须对应真实统计范围。
        const auto& requested=snapshot->requestedParams;
        QString scopeText;
        if(requested.method==SurfaceDeterminationMethod::RoiMeanIso50){
            const auto background=requested.backgroundSampleRoi?GetRefText(*requested.backgroundSampleRoi):QString("全部有效域");
            const auto material=requested.materialSampleRoi?GetRefText(*requested.materialSampleRoi):QString("全部有效域");
            scopeText="样本范围 背景 "+background+" / 材料 "+material;
        }else if(requested.surfaceRoiMode==SurfaceRoiMode::LocalSurface){
            scopeText="局部起轮廓 "+(estimateRoi.isEmpty()?QString("全部有效域"):estimateRoi);
        }else{
            scopeText="分析范围 "+(estimateRoi.isEmpty()?QString("全部有效域"):estimateRoi);
        }
        const auto description="来源 当前输入 · "+scopeText+QString(" · 最近预览/测定的原始估计 · 512 桶最近中心分桶 · 采样步长 %1/%2/%3 · 有效 %4 · 排除 %5")
            .arg(estimate->histogramSampleSteps[0]).arg(estimate->histogramSampleSteps[1]).arg(estimate->histogramSampleSteps[2]).arg(estimate->sampleCount).arg(estimate->excludedSampleCount);
        const auto cacheMaterial=QJsonDocument(QJsonObject{{"source",GetRefText(source)},{"roi",estimateRoi},{"sampleCount",QString::number(estimate->sampleCount)},
            {"excluded",QString::number(estimate->excludedSampleCount)},{"steps",QJsonArray{QString::number(estimate->histogramSampleSteps[0]),QString::number(estimate->histogramSampleSteps[1]),QString::number(estimate->histogramSampleSteps[2])}},
            {"background",estimate->backgroundValue},{"material",estimate->materialValue},{"iso",estimate->isoValue},{"counts",counts},{"edges",edges}}).toJson(QJsonDocument::Compact);
        const auto cacheKey=QString::fromLatin1(QCryptographicHash::hash(cacheMaterial,QCryptographicHash::Sha256).toHex());
        const auto histogramKey=GetRefText(source)+":"+cacheKey;
        if(grayOwner->GetGrayStatisticsWidget()->GetHistogram()["cacheKey"]!=histogramKey)grayOwner->GetGrayStatisticsWidget()->SetHistogram({{"cacheKey",histogramKey},{"title","表面初始灰度估计分布"},{"description",description},{"counts",counts},{"edges",edges},
            {"xUnit","原始灰度"},{"yUnit","算法估计样本次数"},{"markers",QJsonArray{
                QJsonObject{{"label","BG"},{"value",estimate->backgroundValue}},QJsonObject{{"label","M"},{"value",estimate->materialValue}},QJsonObject{{"label","ISO"},{"value",estimate->isoValue}}}}});
        const auto parameters=grayOwner->GetActionParameters("GlobalAutomatic");
        const auto* sourceChoice=grayOwner->findChild<QComboBox*>("surfaceParameterSource");
        const bool manual=sourceChoice && sourceChoice->currentData().toBool();
        auto* statistics=grayOwner->GetGrayStatisticsWidget();statistics->SetInteractionModes({"编辑表面初值"});statistics->SelectInteractionMode("编辑表面初值");
        statistics->SetInteractionContext(GetRefText(source)+":"+QString::number(input->bindingRevision)+":"+grayOwner->GetParameterAction()+":"+parameters["analysisRoi"].toString()+":"+QString::number(manual)+":"+QString::number(snapshot->requestId));
        const auto iso=parameters["initialIsoValue"].isDouble()?parameters["initialIsoValue"].toDouble():estimate->isoValue;
        statistics->SetMarkers(QJsonArray{QJsonObject{{"label","BG"},{"value",estimate->backgroundValue}},QJsonObject{{"label","M"},{"value",estimate->materialValue}},
            QJsonObject{{"label",manual?"手动初值（待预览）":"自动初值"},{"key","initialIsoValue"},{"editable",true},{"value",iso}}});
        const auto sourceAtPresentation=source;const auto bindingAtPresentation=input->bindingRevision;const auto roiAtPresentation=parameters["analysisRoi"];const auto requestAtPresentation=snapshot->requestId;const QPointer<ModulePanel> owner(grayOwner);
        statistics->onMarker=[owner,sourceAtPresentation,bindingAtPresentation,roiAtPresentation,requestAtPresentation,getEstimateSnapshot](const QString& key,double value){
            try {
            if(key!="initialIsoValue" || !owner || owner->GetContext().workflow.GetIsClosing())return;
            const auto current=owner->GetSession()->GetImageDescriptor();if(!current || current->dataRevision!=sourceAtPresentation || current->bindingRevision!=bindingAtPresentation || owner->GetActionParameters("GlobalAutomatic")["analysisRoi"]!=roiAtPresentation)return;
            const auto presented=getEstimateSnapshot();if(!presented||presented->requestId!=requestAtPresentation)return;
            auto* sourceChoice=owner->findChild<QComboBox*>("surfaceParameterSource");
            if(sourceChoice && !sourceChoice->currentData().toBool()){const auto index=sourceChoice->findData(true);if(index>=0)sourceChoice->setCurrentIndex(index);}
            if(!owner || owner->GetContext().workflow.GetIsClosing())return;
            owner->SetParameterPatch("GlobalAutomatic",{{"initialIsoValue",value}});
            if(owner && owner->onMessage)owner->onMessage("已修改手动初值；BG/M 未改，尚未生成正式表面。");
            }catch(const std::exception& error){if(owner)owner->SetFeedback(QString::fromUtf8(error.what()),"error");}
        };
        statistics->onInterval={};
        return true;
    };
    panel->onSessionClosing=[listedSurface,measurement,selectedSurface,selectedPinned,lastCurrentSurface] {
        listedSurface->reset();measurement->selection.reset();
        *selectedSurface={};*selectedPinned=false;*lastCurrentSurface={};
    };
    return panel;
}
}
