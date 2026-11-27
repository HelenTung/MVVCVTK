// 测试用途：协调功能测试中的计算占用、输入选择和交互结束，避免互斥操作并发。
#include "TestWorkflow.h"
#include "Support/JsonInput.h"
#include "Data/DataPayloads.h"
#include <QSet>
#include <stdexcept>
#include <algorithm>
namespace Manual {
namespace {
// 结果集内部辅助子产物：一次业务事务随结果提交的标签/网格/中间记录，
// 不是可单独显示或单独管理的正式结果。按 producer+operation+type 精确识别，
// 不按路径/名称猜测；新增同类输出时在此登记并补对应投影回归。
QString InternalAuxiliaryKind(const HostDataDescriptor& data)
{
    if (!data.provenance) return {};
    const auto& producer = data.provenance->producerId;
    const auto& operation = data.provenance->operationId;
    const auto hasInputRole = [&data](const char* role) {
        return std::any_of(data.inputs.begin(), data.inputs.end(),
            [role](const auto& input) { return input.role == role; });
    };
    if (data.type == DataTypes::surfaceMesh) {
        // 孔隙孔洞表面属于孔隙结果集；裁切网格输入与对齐名义参考网格只服务各自输入。
        if (producer == "GapAnalysis" && operation == "extract-void-surface")
            return QStringLiteral("gap-void-surface");
        if (producer == "OrthogonalCrop" && operation == "register-mesh-input")
            return QStringLiteral("crop-mesh-input");
        if (producer == "metrology-alignment" && operation == "import-stl"
            && hasInputRole("reference-source"))
            return QStringLiteral("alignment-reference-mesh");
        return {};
    }
    if (data.type == DataTypes::labelMap3D) {
        // 孔隙与零件分割的标签都随结果集提交，不是独立标签目录；正式切换走结果集节点。
        if (producer == "GapAnalysis"
            && (operation == "analyze-labels" || operation == "retain-parent-labels"))
            return QString::fromLatin1(operation == "analyze-labels" ? "gap-labels" : "gap-parent-labels");
        // 零件交互编辑提交的标签修订同样从属于结果集，不能平铺成独立标签目录。
        // 操作名来自上游 Host 的 provenance 白名单；新增编辑类型时在此登记并补投影回归。
        static const QSet<QString> partEditOperations{
            QStringLiteral("brush"), QStringLiteral("erase"), QStringLiteral("fill"),
            QStringLiteral("remove-islands"), QStringLiteral("grow"), QStringLiteral("split"),
            QStringLiteral("merge"), QStringLiteral("remove"), QStringLiteral("undo"),
            QStringLiteral("redo")};
        if (producer == "part-segmentation"
            && (operation == "edit-catalog" || operation.rfind("segment:", 0) == 0
                || partEditOperations.contains(QString::fromStdString(operation))))
            return QStringLiteral("part-labels");
    }
    return {};
}
}
bool TestWorkflow::StartOperation(std::uint64_t id, TestPolicy policy, bool exitTools, const QString& module)
{
    if (m_isClosing) return false;
    const bool isRead = policy == TestPolicy::Read || policy == TestPolicy::View || policy == TestPolicy::Stop;
    if (m_busyId && !isRead) return false;
    if (exitTools) for (const auto& exit : m_exits)
        if ((exit.first != module || policy == TestPolicy::Input) && !exit.second()) return false;
    if (policy == TestPolicy::Compute || policy == TestPolicy::Input) m_busyId = id;
    return true;
}
void TestWorkflow::SetComplete(std::uint64_t id)
{
    if (m_busyId == id) m_busyId = 0;
}
QJsonObject TestWorkflow::GetPublishedGraph(VtkAppHostSession& session)
{
    const auto catalog = session.GetDataCatalog();
    if (!catalog) return {};
    return BuildPublishedGraph(*catalog);
}
QJsonObject TestWorkflow::BuildPublishedGraph(const HostDataCatalog& catalog)
{
    QSet<QString> selectionMeshes;
    QHash<QString,QString> formalMeshes;
    QHash<QString,qint64> generationOrdinals, meshOrdinals;
    for (const auto& data : catalog.data) {
        const auto ref = GetRefText(data.revision);
        if (data.type == DataTypes::surfaceMesh &&
            std::any_of(data.inputs.begin(), data.inputs.end(),
                [](const auto& input) { return input.role == "measurement-parent"; }))
            selectionMeshes.insert(ref);
        if (data.type.name != "org.mvvcvtk.surface-determination.generation") continue;
        for (const auto& input : data.inputs) {
            if (input.role == "mesh") formalMeshes.insert(ref, GetRefText(input.source));
            else if (input.role == "selection-mesh") selectionMeshes.insert(GetRefText(input.source));
        }
        if (getSurfaceOrdinal) {
            const auto ordinal = getSurfaceOrdinal(ref);
            if (!ordinal) continue;
            generationOrdinals.insert(ref, static_cast<qint64>(*ordinal));
            const auto mesh = formalMeshes.value(ref);
            if (!mesh.isEmpty()) meshOrdinals.insert(mesh, static_cast<qint64>(*ordinal));
        }
    }
    QJsonArray nodes;
    for (const auto& data : catalog.data) {
        const auto ref = GetRefText(data.revision);
        if (!m_catalogOrder.count(ref)) m_catalogOrder[ref] = m_catalogOrder.size() + 1;
        QJsonArray parents;
        for (const auto& input : data.inputs)
            if (!parents.contains(GetRefText(input.source))) parents.append(GetRefText(input.source));
        auto node=QJsonObject{{"ref", ref}, {"type", QString::fromStdString(data.type.name)}, {"parents", parents},
            {"producer", data.provenance ? QString::fromStdString(data.provenance->producerId) : QString()},
            {"operation", data.provenance ? QString::fromStdString(data.provenance->operationId) : QString()},
            {"isRetained", getResultRetained && getResultRetained(data.revision)},
            {"isVolume", data.type == DataTypes::imageGrid3D}, {"order", QString::number(m_catalogOrder.at(ref))}};
        // 依赖图保留辅助网格，用户目录按正式 mesh role 投影。
        if (selectionMeshes.contains(ref)) node["isSurfaceSelectionMesh"] = true;
        if (data.provenance && data.provenance->operationId == "materialize-crop") {
            for (const auto& input : data.inputs) {
                if (input.role == "crop-parent-output") {
                    node["parentOutput"] = GetRefText(input.source);
                    break;
                }
                if (input.role == "source-data") node["parentOutput"] = GetRefText(input.source);
            }
        }
        if (formalMeshes.contains(ref)) node["surfaceMesh"] = formalMeshes.value(ref);
        // 内部辅助子产物随结果集提交，不进入用户场景树；整组管理由结果集节点承担。
        if (const auto auxiliary = InternalAuxiliaryKind(data); !auxiliary.isEmpty()) {
            node["isInternalAuxiliary"] = true;
            node["auxiliaryKind"] = auxiliary;
        }
        // I-04：产品序号随图节点下发；mesh 节点用所属 generation 的序号。
        if(generationOrdinals.contains(ref)) node["surfaceOrdinal"]=generationOrdinals.value(ref);
        else if(meshOrdinals.contains(ref)) node["surfaceOrdinal"]=meshOrdinals.value(ref);
        nodes.append(node);
    }
    return {{"commitId", QString::number(catalog.commitId)}, {"nodes", nodes}};
}
#if defined(MANUAL_WALL)
ThicknessStartRequest TestWorkflow::BuildThicknessRequest(VtkAppHostSession& session,
    const ThicknessInputSelection& selection, ThicknessParams params) const
{
    const auto current = session.GetImageDescriptor();
    const auto source = selection.source ? session.GetImageDescriptor(*selection.source) : current;
    if (!source) throw std::invalid_argument("所选体数据不可用");
    // 显式网格按 (mesh, source) 查同源正式表面；未选网格时只取所选源的当前测量表面。
    const auto surface = GetMeasurementSurface(selection.mesh, source->dataRevision);
    ThicknessInput input;
    input.source = source->dataRevision;
    input.labels = selection.labels.value_or(getPartLabels ? getPartLabels() : DataRevisionRef{});
    if (selection.mesh) input.mesh = *selection.mesh;
    else {
        if (!surface || surface->source != input.source)
            throw std::invalid_argument("请先生成同一输入的有效测量表面");
        input.mesh = surface->mesh;
    }
    if (!GetDataRevisionRefValid(input.labels) || !GetDataRevisionRefValid(input.mesh))
        throw std::invalid_argument("需要有效标签图和正式测量表面修订");
    const auto labels=session.GetDataCatalog();
    bool matched=false;
    if(labels)for(const auto& value:labels->data)if(value.revision==input.labels && value.type==DataTypes::labelMap3D)
        matched=std::any_of(value.inputs.begin(),value.inputs.end(),[&](const auto& dependency){return dependency.role=="source-volume" && dependency.source==input.source;});
    if(!matched)throw std::invalid_argument("所选材料标签与测量体数据的精确源修订不匹配");
    if (!params.materialThreshold && surface && surface->source == input.source
        && surface->mesh == input.mesh) params.materialThreshold = surface->threshold;
    if (!params.materialThreshold) throw std::invalid_argument("请显式提供原始灰度材料阈值");
    input.materialLabels = selection.materialLabels;
    input.unit = selection.unit;
    return {std::move(input), std::move(params), {}, {}};
}
#endif
}
