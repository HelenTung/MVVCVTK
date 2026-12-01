// 测试用途：按构建开关创建并挂载可选功能，组合手动和自动化共用的测试页面。
#include "FeatureSetup.h"
#include "Modules/ModuleFactories.h"
#include "Support/ReferenceDataSource.h"
#include "Support/ResultRetention.h"
#include "Support/JsonInput.h"
#include "Support/BusinessReport.h"
#include "Support/CropRoiBridge.h"
#include <map>
#include <string>
#if defined(MANUAL_ROI)
#include "Host/RoiEditingHostFeature.h"
#endif
#include <cstdint>
#include <algorithm>
#include <limits>
#include <optional>
#if defined(MANUAL_CROP)
#include "Host/CropHostFeature.h"
#include "Routing/CropRouter.h"
#include "Data/DataPayloads.h"
#endif
#if defined(MANUAL_GAP)
#include "Host/GapHostFeature.h"
#endif
#if defined(MANUAL_PART)
#include "Host/PartSegmentationHostFeature.h"
#endif
#if defined(MANUAL_SURFACE)
#include "Host/SurfaceDeterminationHostFeature.h"
#endif
#if defined(MANUAL_ARTIFACT)
#include "Host/ArtifactReductionHostFeature.h"
#endif
#if defined(MANUAL_ROTATION)
#include "Host/ModelRotationHostFeature.h"
#endif
#if defined(MANUAL_WALL)
#include "Host/WallThicknessHostFeature.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <iostream>
#endif
#if defined(MANUAL_ALIGNMENT)
#include "Host/MetrologyAlignmentHostFeature.h"
#endif
namespace Manual {
#if defined(MANUAL_WALL)
namespace {
class TimedWallFeature final : public HostFeature
{
public:
    explicit TimedWallFeature(std::shared_ptr<WallThicknessHostFeature> wall) : m_wall(std::move(wall)) {}
    std::string_view GetFeatureId() const noexcept override { return m_wall->GetFeatureId(); }
    FeatureDataContract GetDataContract() const override { return m_wall->GetDataContract(); }
    bool AttachHost(const HostFeatureContext& context) override { return m_wall->AttachHost(context); }
    bool DetachHost() override { return m_wall->DetachHost(); }
    bool OnHostTick() override
    {
        const bool wasBusy = m_wall->GetState().isBusy;
        QElapsedTimer timer;
        timer.start();
        const bool ok = m_wall->OnHostTick();
        const auto elapsed = timer.nsecsElapsed();
        if (wasBusy && !m_wall->GetState().isBusy)
            std::cout << "WALL_PUBLISH_TICK_NS=" << elapsed << std::endl;
        return ok;
    }

private:
    std::shared_ptr<WallThicknessHostFeature> m_wall;
};
}
#endif

#if defined(MANUAL_PART)
DataRevisionRef ResolvePartLabels(
    const std::shared_ptr<const PartSetSnapshot>& partSet,
    const DataRevisionRef labelMap,
    const std::optional<ImageDescriptor>& image,
    const std::vector<LabelMapDescriptor>& labelMaps,
    const std::optional<HostDataCatalog>& catalog)
{
    if (!partSet || partSet->isStale) return DataRevisionRef{};
    if (!GetDataRevisionRefValid(labelMap) || !image) return DataRevisionRef{};
    // 快照自身记录的来源必须就是当前输入；切到新体数据后旧标签图不得继续下发。
    if (partSet->sourceRevision != image->dataRevision) return DataRevisionRef{};
    // 标签目录描述能给出精确 source-volume 时以它为准；不一致同样是跨源。
    for (const auto& descriptor : labelMaps) {
        if (descriptor.dataRevision != labelMap) continue;
        return descriptor.sourceRevision == image->dataRevision ? labelMap : DataRevisionRef{};
    }
    // 描述尚未投影时退回数据图的 source-volume 边（零件发布契约同时写该输入）。
    if (catalog) {
        for (const auto& entry : catalog->data) {
            if (entry.revision != labelMap) continue;
            const bool matched = std::any_of(entry.inputs.begin(), entry.inputs.end(),
                [&image](const DataInputRef& input) {
                    return input.role == "source-volume" && input.source == image->dataRevision;
                });
            return matched ? labelMap : DataRevisionRef{};
        }
    }
    // 目录尚不含该标签时，上面的快照来源校验已证明同源。
    return labelMap;
}

DataRevisionRef GetCurrentPartLabels(
    const std::shared_ptr<PartSegmentationHostFeature>& part,
    const std::weak_ptr<VtkAppHostSession>& session)
{
    if (!part) return DataRevisionRef{};
    const auto partSet = part->GetPartSetSnapshot();
    if (!partSet || partSet->isStale) return DataRevisionRef{};
    const auto host = session.lock();
    const auto image = host ? host->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!host || !image) return DataRevisionRef{};
    return ResolvePartLabels(partSet, part->GetState().labelMap, image,
        host->GetLabelMapDescriptors(), host->GetDataCatalog());
}
#endif

std::vector<ModulePanel*> BuildModules(TestContext context, QWidget* parent)
{
    std::vector<ModulePanel*> modules;
    auto reference = std::make_shared<ReferenceDataSource>();
    if (!context.runtime.AttachFeature(reference)) throw std::runtime_error("测试输入适配器挂载失败");
    const std::weak_ptr<VtkAppHostSession> session = context.runtime.GetSession();
    auto retention = std::make_shared<ResultRetention>();
    if (!context.runtime.AttachFeature(retention)) throw std::runtime_error("结果保留入口挂载失败");
    context.workflow.getResultRetained = [retention](DataRevisionRef ref) { return retention->GetRetained(ref); };
    context.workflow.setResultRetained = [retention](DataRevisionRef ref, bool retained) { return retention->SetRetained(ref,retained); };
    context.workflow.unloadResult = [retention](DataRevisionRef ref, bool releaseRetained) {
        return retention->UnloadResult(ref,releaseRetained);
    };
    context.workflow.restoreResultBinding = [retention](const std::string& name, DataRevisionRef target) {
        return retention->RestoreBinding(name,target);
    };
    context.workflow.getResultLifetime = [retention](DataRevisionRef ref) { return retention->GetRevisionLifetime(ref); };
    context.workflow.getScopeLifetime = [retention](const QString& scope) { return retention->GetScopeLifetime(scope); };
    context.workflow.getPublishedGraph = [session, &workflow = context.workflow] {
        const auto host = session.lock();
        return host ? workflow.GetPublishedGraph(*host) : QJsonObject{};
    };
    context.workflow.getImageInput = [session](DataRevisionRef source) {
        const auto host = session.lock();
        return host ? host->GetImageDescriptor(source) : std::optional<ImageDescriptor>{};
    };
    context.workflow.getViewTransforms = [reference] { return reference->GetViewTransforms(); };
    context.workflow.readGraySamples=[reference](auto source,auto roi,auto offset,auto filter){return reference->ReadGraySamples(source,roi,offset,std::move(filter));};
    context.workflow.readRecordSamples=[reference](auto ref,const std::string& column,auto offset){return reference->ReadRecordSamples(ref,column,offset);};
    context.workflow.readRecordPage=[reference](auto ref,auto offset,auto count,auto range){return reference->ReadRecordPage(ref,offset,count,range);};
    context.workflow.getRecordLocation=[reference](auto table,auto row,auto source){return reference->GetRecordLocation(table,row,source);};
    context.workflow.getModelWorldPosition=[reference](auto source,const auto& model){return reference->GetModelWorldPosition(source,model);};
    std::shared_ptr<RoiEditingHostFeature> roi;
#if defined(MANUAL_ROI)
    RoiEditingConfig roiConfig; roiConfig.referenceView.viewId="primary-3d"; roiConfig.targetViews=GetAllViews();
    roi=std::make_shared<RoiEditingHostFeature>(roiConfig);
    if (!context.runtime.AttachFeature(roi)) throw std::runtime_error("ROI 编辑器挂载失败");
#endif
    // 数据比较入口和区域页面共用一个已挂载实例，保持草稿与输入注册的一致性。
    modules.push_back(CreateDataTest(context, reference, parent, roi));
    modules.push_back(CreateViewTest(context, parent));
#if defined(MANUAL_ROI)
    modules.push_back(CreateRoiTest(context,roi,parent));
#endif
    const auto unavailable = [&](const QString& name) {
        auto* page = new ModulePanel(context, name, parent);
        page->SetNotice("当前构建未启用此功能。"); modules.push_back(page);
    };
    const auto attach = [&](const std::shared_ptr<HostFeatureEntry>& feature) {
        if (!context.runtime.AttachFeature(feature)) throw std::runtime_error("功能挂载失败：" + std::string(feature->GetFeatureId()));
    };
#if defined(MANUAL_CROP)
    auto crop = std::make_shared<CropHostFeature>(); attach(crop); modules.push_back(CreateCropTest(context, crop, parent));
    // 裁切直通区域：分析页 ROI 选择器直接列出活动裁切文档；选中时才按同一解析配方
    // 同步 SaveRoi（零体素重算）生成正式 ROI，不要求用户先手点“保存为区域”。
    if (const auto host = session.lock()) {
        const std::weak_ptr<CropHostFeature> weakCrop = crop;
        const std::weak_ptr<VtkAppHostSession> weakSession = session;
        struct CropRoiCache final { std::map<QString, DataRevisionRef> saved; };
        const auto cache = std::make_shared<CropRoiCache>();
        // 当前生效裁切链（root→appliedHead）的操作，用于匹配同一定义的正式 ROI。
        const auto getAppliedOperations = [](const CropHistorySnapshot& history) {
            std::map<CropNodeId, const CropNodeSnapshot*> nodes;
            for (const auto& node : history.nodes) nodes.emplace(node.nodeId, &node);
            std::vector<CropOpItem> operations;
            auto node = nodes.find(history.appliedHead);
            while (node != nodes.end() && node->second && node->second->operation) {
                operations.push_back(*node->second->operation);
                if (node->second->parentNodeId == node->second->nodeId) break;
                node = nodes.find(node->second->parentNodeId);
            }
            std::reverse(operations.begin(), operations.end());
            return operations;
        };
        const auto getModeText = [](const std::vector<CropOpItem>& operations) {
            if (operations.empty()) return QStringLiteral("当前裁切");
            switch (operations.back().geometryType) {
            case CropShape::Box: return QStringLiteral("盒形模式");
            case CropShape::Plane: return QStringLiteral("平面模式");
            case CropShape::Sphere: return QStringLiteral("球形模式");
            case CropShape::Cylinder: return QStringLiteral("圆柱模式");
            }
            return QStringLiteral("当前裁切");
        };
        // 该裁切定义是否已有同源、同几何的正式 ROI（直通物化或手工保存）。
        const auto getSavedRoi = [weakSession](const DataRevisionRef& source,
            const std::vector<CropOpItem>& operations) -> std::optional<DataRevisionRef> {
            const auto owner = weakSession.lock();
            if (!owner || operations.empty()) return std::nullopt;
            for (const auto& roi : owner->GetRoiDescriptors(false)) {
                if (roi.metadata.isArchived || roi.definition.source != source) continue;
                if (CropRouter::GetRecipeSame(RoiGeometryPayload(roi.definition), operations))
                    return roi.revision;
            }
            return std::nullopt;
        };
        CropRoiBridge::Install(*host,
            [weakCrop, getAppliedOperations, getModeText, getSavedRoi](const DataRevisionRef& source) {
                std::vector<CropRoiChoice> choices;
                const auto feature = weakCrop.lock();
                if (!feature || !GetDataRevisionRefValid(source)) return choices;
                // 同模式在多文档下按出现顺序编号；编号只用于友好区分，不暴露
                // 文档 id 与历史步数等内部信息。
                std::map<QString, int> modeCounts;
                for (const auto documentId : feature->GetDocuments()) {
                    const auto state = feature->GetState(documentId);
                    // 源修订与节点数只存在于裁切历史快照；状态里的 sourceRevision
                    // 仅在发布裁切结果后才写入，不能作为选择器过滤条件。
                    const auto history = feature->GetHistory(documentId);
                    // appliedHead==rootNodeId 表示尚无裁切操作，不进入选择器。
                    if (state.documentStatus != CropDocumentStatus::Ready
                        || !history.rootNodeId || history.appliedHead == history.rootNodeId
                        || history.sourceRevision != source) continue;
                    const auto operations = getAppliedOperations(history);
                    const auto mode = getModeText(operations);
                    const auto ordinal = ++modeCounts[mode];
                    // 当前生效裁切已保存为同源同几何的正式 ROI 时不再重复列出
                    // 直通项；裁切继续推进/撤回后定义变化且未重新保存时重新出现。
                    if (getSavedRoi(source, operations)) continue;
                    choices.push_back({QStringLiteral("crop:%1:%2")
                        .arg(QString::number(documentId), QString::number(history.stateRevision)),
                        QStringLiteral("当前裁切（%1 %2）").arg(mode).arg(ordinal)});
                }
                return choices;
            },
            [weakCrop, weakSession, cache, getAppliedOperations, getModeText](const QString& id, const DataRevisionRef& source)
                -> std::optional<DataRevisionRef> {
                const auto feature = weakCrop.lock();
                const auto host = weakSession.lock();
                if (!feature || !host) return {};
                const auto parts = id.split(QLatin1Char(':'));
                if (parts.size() != 3 || parts[0] != QStringLiteral("crop")) return {};
                bool ok = false;
                const auto documentId = parts[1].toULongLong(&ok);
                if (!ok) return {};
                const auto revision = parts[2].toULongLong(&ok);
                if (!ok) return {};
                // 文档必须仍是同一状态：关闭、回退或源变更后旧令牌不得继续映射几何。
                const auto state = feature->GetState(documentId);
                const auto history = feature->GetHistory(documentId);
                if (state.documentStatus != CropDocumentStatus::Ready
                    || !history.rootNodeId || history.appliedHead == history.rootNodeId
                    || history.stateRevision != revision || history.sourceRevision != source)
                    return {};
                const auto found = cache->saved.find(id);
                if (found != cache->saved.end() && host->GetRoiDescriptor(found->second)) return found->second;
                // 名称与选择器一致，只保留模式级可读描述，不含文档 id / 步数。
                const auto mode = getModeText(getAppliedOperations(history));
                CropDocumentRequest request;
                request.action = CropDocumentAction::SaveRoi;
                request.documentId = documentId;
                request.requestId = CropHostFeature::CreateRequestId();
                request.target = CropHostTarget{std::string(primaryVolumeBinding), {"primary-3d"}, GetAllViews()};
                request.roiMetadata = RoiMetadata{QStringLiteral("当前裁切（%1）").arg(mode).toStdString()};
                const auto catalog = host->GetRoiDescriptors(true);
                request.expectedCatalogRevision = catalog.empty() ? 0 : catalog.front().catalogRevision;
                std::optional<DataRevisionRef> saved;
                const auto admission = feature->SendRequest(request, [&saved](CropDocumentOutcome outcome) {
                    if (outcome.status == CropEditStatus::Succeeded && GetDataRevisionRefValid(outcome.roiRevision))
                        saved = outcome.roiRevision;
                });
                if (!admission.isAccepted || !saved) return {};
                cache->saved[id] = *saved;
                return saved;
            });
    }
#else
    unavailable("Crop");
#endif
    context.workflow.getRoiVertices = [reference](auto ref,auto source,auto mesh) {return reference->GetRoiVertices(ref,source,mesh);};
#if defined(MANUAL_GAP)
    GapHostConfig gapConfig; gapConfig.defaultStart.targetViews = GetAllViews();
    gapConfig.inputViews = GetAllViews();
    gapConfig.keys.switchOverlay.keySym = "F9";
    gapConfig.keys.exit.keySym = "Escape";
    auto gap = std::make_shared<GapHostFeature>(gapConfig); attach(gap); modules.push_back(CreateGapTest(context, gap, parent));
#else
    unavailable("Gap");
#endif
#if defined(MANUAL_PART)
    PartSegmentationConfig partConfig; partConfig.defaultStart.targetViews = GetPartViews();
    if (context.workflow.resources.hasExplicitWorkingLimit) partConfig.maxWorkingBytes = context.workflow.resources.workingBytes;
    if (context.workflow.resources.hasExplicitWorkingLimit) partConfig.maxHistoryBytes = context.workflow.resources.publishBytes;
    // 比较测试可显式覆盖历史保留预算；只有显式工作预算才参与上限校验。
    if (const auto configured = qgetenv("MVVCVTK_TEST_HISTORY_MIB"); !configured.isEmpty()) {
        const auto mib = configured.toULongLong();
        if (!mib || mib > std::numeric_limits<std::uint64_t>::max() / (1024ULL*1024ULL)
            || (context.workflow.resources.hasExplicitWorkingLimit
                && mib > context.workflow.resources.workingBytes / (1024ULL*1024ULL)))
            throw std::invalid_argument("history budget exceeds available working budget");
        partConfig.maxHistoryBytes = mib * 1024ULL * 1024ULL;
    }
    // 整卷编辑的时限包含表面重建和不可变标签冻结，测试宿主显式给出完整阶段预算。
    auto part = std::make_shared<PartSegmentationHostFeature>(partConfig); attach(part);
    context.workflow.getPartLabels = [part, session] { return GetCurrentPartLabels(part, session); };
    modules.push_back(CreatePartTest(context, part, parent));
#else
    unavailable("Part");
#endif
#if defined(MANUAL_SURFACE)
    SurfaceDeterminationConfig surfaceConfig; surfaceConfig.defaultStart.targetViews = GetAllViews();
    if (context.workflow.resources.hasExplicitWorkingLimit) surfaceConfig.maxWorkingBytes = context.workflow.resources.workingBytes;
    auto surface = std::make_shared<SurfaceDeterminationHostFeature>(surfaceConfig); attach(surface);
    // I-04：图节点标题使用产品序号；查询失败时保持无序号（树回退旧标题）。
    context.workflow.getSurfaceOrdinal = [surface](const QString& ref) {
        try { return surface->GetSurfaceDisplayOrdinal(GetRef(ref)); }
        catch(const std::exception&) { return std::optional<std::uint64_t>{}; }
    };
    context.workflow.getMeasurementSurface = [surface, session](
        std::optional<DataRevisionRef> preferredMesh,
        std::optional<DataRevisionRef> preferredSource) -> std::optional<MeasurementSurface> {
        const auto isMeasureable = [&surface](const std::shared_ptr<const SurfaceGenerationSnapshot>& snapshot) {
            return snapshot && snapshot->purpose == SurfaceTaskPurpose::Determine
                && GetDataRevisionRefValid(snapshot->meshRevision)
                && surface->GetResultValidity(snapshot->dataRevision).canMeasure;
        };
        const auto describe = [](const std::shared_ptr<const SurfaceGenerationSnapshot>& snapshot) {
            return MeasurementSurface{snapshot->sourceRevision, snapshot->meshRevision,
                snapshot->resolvedParams.initialIsoValue};
        };
        const auto host = session.lock();
        const auto image = host ? host->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        const auto targetSource = preferredSource && GetDataRevisionRefValid(*preferredSource)
            ? preferredSource
            : (image ? std::optional<DataRevisionRef>(image->dataRevision) : std::nullopt);
        // 显式选择的历史/其它网格：只在数据目录里按同源正式测量表面查表。
        // 外部网格、非正式表面或跨源网格一律不猜（调用方回退灰度中值）。
        if (preferredMesh && GetDataRevisionRefValid(*preferredMesh)) {
            if (!host || !targetSource) return std::nullopt;
            const auto catalog = host->GetDataCatalog();
            if (!catalog) return std::nullopt;
            for (const auto& data : catalog->data) {
                if (data.type.name != "org.mvvcvtk.surface-determination.generation") continue;
                const auto snapshot = surface->GetSurfaceSnapshot(data.revision);
                if (!isMeasureable(snapshot) || snapshot->meshRevision != *preferredMesh) continue;
                if (snapshot->sourceRevision != *targetSource) continue;
                return describe(snapshot);
            }
            return std::nullopt;
        }
        // 活跃表面仍是目标体数据的有效正式表面时直接采用（原契约）。
        const auto active = surface->GetSurfaceSnapshot();
        if (isMeasureable(active) && (!targetSource || active->sourceRevision == *targetSource))
            return describe(active);
        // Data.UseData 切回旧体数据后，活跃表面仍可能属于上一代数据：按目录取
        // 当前体数据的最新有效同源正式测量表面，避免壁厚页误取另一代的正式表面。
        if (!host || !targetSource) return std::nullopt;
        const auto catalog = host->GetDataCatalog();
        if (!catalog) return std::nullopt;
        std::shared_ptr<const SurfaceGenerationSnapshot> best;
        std::optional<std::uint64_t> bestOrdinal;
        for (const auto& data : catalog->data) {
            if (data.type.name != "org.mvvcvtk.surface-determination.generation") continue;
            const auto snapshot = surface->GetSurfaceSnapshot(data.revision);
            if (!isMeasureable(snapshot) || snapshot->sourceRevision != *targetSource) continue;
            const auto ordinal = surface->GetSurfaceDisplayOrdinal(data.revision);
            if (!best || (ordinal && (!bestOrdinal || *ordinal > *bestOrdinal))) {
                best = snapshot;
                bestOrdinal = ordinal;
            }
        }
        return best ? std::optional<MeasurementSurface>{describe(best)} : std::nullopt;
    };
    modules.push_back(CreateSurfaceTest(context, surface, parent));
#else
    unavailable("Surface");
#endif
#if defined(MANUAL_ARTIFACT)
    ArtifactConfig artifactConfig; if (context.workflow.resources.hasExplicitWorkingLimit) artifactConfig.memoryBudgetBytes = context.workflow.resources.workingBytes;
    if (context.workflow.resources.hasExplicitWorkingLimit) artifactConfig.publishBudgetBytes = context.workflow.resources.publishBytes;
    auto artifact = std::make_shared<ArtifactReductionHostFeature>(artifactConfig); attach(artifact); modules.push_back(CreateArtifactTest(context, artifact, parent));
#else
    unavailable("Artifact");
#endif
#if defined(MANUAL_ROTATION)
    auto rotation = std::make_shared<ModelRotationHostFeature>(); attach(rotation); modules.push_back(CreateRotationTest(context, rotation, parent));
#else
    unavailable("Rotation");
#endif
#if defined(MANUAL_ALIGNMENT)
    AlignmentConfig alignmentConfig; alignmentConfig.targetViews = GetMainViews();
    auto alignment = std::make_shared<MetrologyAlignmentHostFeature>(alignmentConfig); attach(alignment);
    modules.push_back(CreateAlignmentTest(context, alignment, reference, parent));
#else
    unavailable("Alignment");
#endif
#if defined(MANUAL_WALL)
    ThicknessConfig thicknessConfig; if (context.workflow.resources.hasExplicitWorkingLimit) thicknessConfig.maxWorkingBytes = context.workflow.resources.workingBytes;
    auto wall = std::make_shared<WallThicknessHostFeature>(thicknessConfig);
    if (QCoreApplication::instance()->property("measureWallPublication").toBool())
        attach(std::make_shared<TimedWallFeature>(wall));
    else
        attach(wall);
    modules.push_back(CreateWallTest(context, wall, parent));
#else
    unavailable("Wall");
#endif
#if defined(MANUAL_GAP)
    AttachReportSource(context.workflow,gap);
#endif
#if defined(MANUAL_ARTIFACT)
    AttachReportSource(context.workflow,artifact);
#endif
#if defined(MANUAL_SURFACE)
    AttachReportSource(context.workflow,surface);
#endif
#if defined(MANUAL_ALIGNMENT)
    AttachReportSource(context.workflow,alignment);
#endif
#if defined(MANUAL_WALL)
    AttachReportSource(context.workflow,wall);
#endif
    return modules;
}
}
