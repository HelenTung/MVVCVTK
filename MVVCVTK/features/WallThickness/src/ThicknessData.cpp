#include "FeatureSupport/WorkLimit.h"
#include "ThicknessData.h"
#include <algorithm>
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ThicknessData
{
bool SetType(TrustedDataPort &data)
{
    if (data.SetDataType({resultType,
                          {resultFacet},
                          [](const IDataPayload &payload, std::string &message)
                          {
                              const auto *p = dynamic_cast<const ResultPayload *>(&payload);
                              if (!p)
                              {
                                  message = "Invalid thickness result payload.";
                                  return false;
                              }
                              const auto &r = p->GetRecord();
                              const bool valid =
                                  r.field.samples && r.field.neighbors && r.field.nodes &&
                                  GetGridGeometryValid(r.field.geometry) && r.archive.schemaVersion == 3 &&
                                  r.field.samples->size() == r.field.neighbors->size() &&
                                  ThicknessAlgorithm::GetParamsValid(r.archive.params) &&
                                  ThicknessAlgorithm::GetEvaluationValid(r.archive.evaluation) &&
                                  ThicknessAlgorithm::GetConfigValid(r.archive.limits);
                              if (!valid)
                                  message = "Invalid thickness result schema.";
                              return valid;
                          }}))
        return true;
    const auto graph = data.GetDataGraph();
    return graph.view &&
           graph.view->GetDataFacets(resultType) == std::vector<DataFacetId>{resultFacet};
}
bool GetCurrent(const DataGraphSnapshot &graph, const std::vector<DataExpectation> &expectations)
{
    if (!graph.view)
        return false;
    for (const auto &e : expectations)
    {
        if (e.kind == DataExpectationKind::Binding)
        {
            const auto b =
                graph.view->GetDataBinding(e.binding).value_or(DataBinding{e.binding, {}, 0});
            if (b.revision != e.expectedBindingRevision ||
                (e.isTargetChecked && b.target != e.expectedTarget))
                return false;
        }
        else
        {
            if (!graph.view->GetData({e.entityId, e.expectedGeneration}))
                return false;
            if (e.expectedGeneration < std::numeric_limits<DataGeneration>::max() &&
                graph.view->GetData({e.entityId, e.expectedGeneration + 1}))
                return false;
        }
    }
    return true;
}
ThicknessAlgorithm::Work BuildWork(TrustedDataPort& port, const DataGraphSnapshot &graph, const ThicknessArchive &archive,
                                   std::vector<DataExpectation> &expectations)
{
    if (!graph.view)
        throw std::invalid_argument("No data graph.");
    const auto &input = archive.input;
    if (!GetDataRevisionRefValid(input.source) || !GetDataRevisionRefValid(input.labels) ||
        !GetDataRevisionRefValid(input.mesh) || std::find(input.materialLabels.begin(), input.materialLabels.end(), 0) != input.materialLabels.end() ||
        static_cast<unsigned>(input.unit) < 1 || static_cast<unsigned>(input.unit) > 2)
        throw std::invalid_argument(
            "Explicit input revisions, material and length unit are required.");
    const auto source = graph.view->GetData(input.source),
               labels = graph.view->GetData(input.labels), mesh = graph.view->GetData(input.mesh);
    ThicknessAlgorithm::Work work;
    work.archive = archive;
    work.source =
        source ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(source->payload) : nullptr;
    work.labels =
        labels ? std::dynamic_pointer_cast<const LabelMap3DPayload>(labels->payload) : nullptr;
    work.mesh = mesh ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(mesh->payload) : nullptr;
    if (!work.source || !work.labels || !work.mesh)
        throw std::invalid_argument("Input payload types differ.");
    std::set<DataRevisionRef> all;
    const auto collect = [&](const DataRevisionRef &root, bool resolveVolume = false)
    {
        std::set<DataRevisionRef> visited, volumes;
        std::vector<DataRevisionRef> pending{root};
        while (!pending.empty())
        {
            const auto ref = pending.back();
            pending.pop_back();
            if (!visited.insert(ref).second)
                continue;
            if (visited.size() > 4096)
                throw std::invalid_argument("Input lineage exceeds bounded traversal.");
            const auto data = graph.view->GetData(ref);
            if (!data)
                throw std::invalid_argument("Input lineage revision missing.");
            if (resolveVolume && std::dynamic_pointer_cast<const ImageGrid3DPayload>(data->payload))
            {
                volumes.insert(ref);
                continue;
            }
            for (const auto &upstream : data->inputs)
                if (!resolveVolume || upstream.role != "analysis-roi")
                    pending.push_back(upstream.source);
        }
        all.insert(visited.begin(), visited.end());
        return volumes.size() == 1 && *volumes.begin() == input.source;
    };
    if (!collect(input.labels, true) || !collect(input.mesh, true))
        throw std::invalid_argument("Labels and surface must derive from the exact source volume.");
    // The exact-volume walk stops at image inputs. Record every dependency for freshness.
    collect(input.labels);
    collect(input.mesh);
    collect(input.source);
    if(archive.params.evaluationRoi) {
        const auto roi=port.GetRoi(graph,*archive.params.evaluationRoi,input.source);
        if(roi.error!=RoiError::None || !roi.roi)
            throw std::invalid_argument("壁厚评价区域不可读或源修订不一致："+roi.message);
        work.evaluationRoi=roi.roi;
        collect(*archive.params.evaluationRoi);
        for(const auto& ref:roi.roi->GetDependencies())collect(ref);
    }
    expectations.clear();
    for (const auto &ref : all)
    {
        const auto data = graph.view->GetData(ref);
        // #489：历史 roiGeometry 祖先只作为标签/表面的冻结派生依据，经 UpdateTarget
        // 同实体升代不应使已按该历史修订派生的结果陈旧；显式评价 ROI 本身、
        // 精确源/标签/表面及所有非 ROI 载荷仍按实体头严格校验。
        if (data && data->type == DataTypes::roiGeometry &&
            (!archive.params.evaluationRoi || ref != *archive.params.evaluationRoi))
            continue;
        DataExpectation e;
        e.entityId = ref.entityId;
        e.expectedGeneration = ref.generation;
        expectations.push_back(std::move(e));
    }
    std::set<std::string> bindingNames;
    const auto addBinding = [&](const DataBinding &b)
    {
        if (!bindingNames.insert(b.name).second)
            return;
        DataExpectation e;
        e.kind = DataExpectationKind::Binding;
        e.binding = b.name;
        e.expectedBindingRevision = b.revision;
        e.isTargetChecked = true;
        e.expectedTarget = b.target;
        expectations.push_back(std::move(e));
    };
    // 捕获现有输入/上游绑定，换实体而不是同实体升代也能触发失效。
    for (const auto &b : graph.view->GetDataBindings())
        if (b.target && all.find(*b.target) != all.end())
            addBinding(b);
    const std::array<std::pair<std::string, DataRevisionRef>, 3> named{
        {{input.sourceBinding, input.source},
         {input.labelsBinding, input.labels},
         {input.meshBinding, input.mesh}}};
    for (const auto &namedBinding : named)
        if (!namedBinding.first.empty())
        {
            const auto b = graph.view->GetDataBinding(namedBinding.first);
            if (!b || b->target != namedBinding.second)
                throw std::invalid_argument("Explicit binding does not match input.");
            addBinding(*b);
        }
    if (!GetCurrent(graph, expectations))
        throw std::invalid_argument("Input lineage is stale.");
    work.cancelled = std::make_shared<std::atomic<bool>>(false);
    work.deadline = WorkLimit(archive.limits.deadlineMilliseconds).GetDeadline();
    return work;
}
DataBinding GetBinding(const DataGraphSnapshot &graph)
{
    return graph.view ? graph.view->GetDataBinding(bindingName)
                            .value_or(DataBinding{std::string(bindingName), {}, 0})
                      : DataBinding{std::string(bindingName), {}, 0};
}
std::shared_ptr<const ResultPayload> GetResult(const DataGraphSnapshot &graph,
                                               const DataRevisionRef &ref)
{
    const auto data = graph.view ? graph.view->GetData(ref) : nullptr;
    return data && data->type == resultType
               ? std::dynamic_pointer_cast<const ResultPayload>(data->payload)
               : nullptr;
}
std::string GetParameters(const ThicknessArchive &a)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    const auto ref = [&](const DataRevisionRef &value)
    {
        for (const auto byte : value.entityId.bytes)
            out << std::hex << std::setw(2) << std::setfill('0') << unsigned(byte);
        out << std::dec << ':' << value.generation << ';';
    };
    out << a.schemaVersion << ';' << std::quoted(a.algorithmVersion) << ';';
    ref(a.input.source);
    ref(a.input.labels);
    ref(a.input.mesh);
    out << std::quoted(a.input.sourceBinding) << ';' << std::quoted(a.input.labelsBinding) << ';'
        << std::quoted(a.input.meshBinding) << ';' << a.input.materialLabels.size() << ';';
    for (const auto label : a.input.materialLabels) out << label << ';';
    out << unsigned(a.input.unit) << ';';
    const auto &p = a.params;
    out << p.maxDistance << ';' << p.sampleSpacing << ';' << bool(p.materialThreshold) << ';';
    if (p.materialThreshold) out << *p.materialThreshold << ';';
    out << p.coneAngleDegrees << ';' << p.directionCount << ';'
        << p.maxBoundaryError << ';' << unsigned(p.boundaryPolicy) << ';' << bool(p.evaluationBounds) << ';';
    if (p.evaluationBounds)
        for (double v : *p.evaluationBounds)
            out << v << ';';
    out << bool(p.evaluationRoi) << ';';
    if(p.evaluationRoi)ref(*p.evaluationRoi);
    const auto &e = a.evaluation;
    out << e.lower << ';' << e.upper << ';' << e.histogramRange[0] << ';' << e.histogramRange[1]
        << ';' << e.histogramBins << ';' << e.minRegionArea << ';' << WorkLimit(a.limits.maxWorkingBytes)
        << ';' << WorkLimit(a.limits.maxSamples) << ';' << WorkLimit(a.limits.deadlineMilliseconds) << ';'
        << a.limits.stopTimeoutMilliseconds;
    return out.str();
}
} // namespace ThicknessData
