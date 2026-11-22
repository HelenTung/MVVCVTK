#include "../../../../MVVCVTK/features/common/FeatureInputReads.h"
// 测试用途：为功能测试受控发布名义参考和二值掩码，保持真实数据图修订链。
#include "ReferenceDataSource.h"
#include "Modules/ModulePanel.h"
#include "Host/VtkAppHostSession.h"
#include "App/Services/FeatureViewService.h"
#include <algorithm>
#include <type_traits>
#include "JsonInput.h"
#ifdef MANUAL_ALIGNMENT
#include "Modules/AlignmentInput.h"
#include <cmath>
#endif
#include "Data/DataPayloads.h"
#ifdef MANUAL_GAP
#include "../../../../MVVCVTK/features/GapAnalysis/src/GapParentRecord.h"
#endif
#include <cstring>
#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include "App/Services/FeatureViewService.h"
namespace Manual {
bool ReferenceDataSource::AttachHost(const HostFeatureContext& context)
{
    m_data = context.data;
    m_views = context.views;
    return static_cast<bool>(m_data);
}
bool ReferenceDataSource::DetachHost()
{
    // 临时输入派生的测试参考/掩码须由本生产者退休；仍有消费者时保留状态以便重试。
    if (m_data && !m_resultScopes.Clear(*m_data)) return false;
    m_gapRangeSource = {};
    m_gapRange.reset();
    // 缓存只在本次挂载期有效；在途任务持有自己的缓存快照，不受影响。
    m_gapPeakCache.reset();
    m_data.reset(); m_views.reset();
    return true;
}
std::vector<std::uint64_t> ReferenceDataSource::GetRoiVertices(DataRevisionRef ref,
    DataRevisionRef source, DataRevisionRef meshRef) const
{
    if(!m_data)throw std::invalid_argument("区域读取入口未挂载");
    const auto graph=m_data->GetDataGraph();
    const auto roi=m_data->GetRoi(graph,ref,source);
    if(roi.error!=RoiError::None || !roi.roi)
        throw std::invalid_argument("区域不可读或源修订不匹配："+roi.message);
    const auto data=m_data->GetData(graph,meshRef);
    const auto mesh=data?std::dynamic_pointer_cast<const SurfaceMeshPayload>(data->payload):nullptr;
    if(!mesh)throw std::invalid_argument("区域选点的精确网格修订不可读");
    const auto& points=mesh->GetPointValues();std::vector<std::uint64_t> selected;
    for(std::size_t i=0;i<points.size()/3;++i)
        if(roi.roi->GetContains({points[3*i],points[3*i+1],points[3*i+2]}))selected.push_back(i);
    // 原生空顶点列表表示全网格；空 ROI 不能变成整件选区。
    if(selected.empty())throw std::invalid_argument("区域内没有网格顶点，未生成全网格选区");
    return selected;
}
QJsonObject ReferenceDataSource::GetViewTransforms()
{
    QJsonArray values;
    if (m_views) for (const auto& view:m_views->GetViews({{},{
        HostRenderViewRole::Primary3D,HostRenderViewRole::Composite3D,
        HostRenderViewRole::TopDownSlice,HostRenderViewRole::FrontBackSlice,HostRenderViewRole::LeftRightSlice}})) {
        const auto port=m_views->GetFeaturePort(view.id);
        const auto matrix=port ? port->GetModelToWorld() : std::optional<std::array<double,16>>{};
        if (matrix) values.append(QJsonObject{{"view",QString::fromStdString(view.id)},
            {"modelToWorld",GetValues(*matrix)}});
    }
    return {{"views",values}};
}
QJsonObject ReferenceDataSource::GetResultEvidence()
{
    QJsonArray outputs;
    if (!m_data) return {};
    const auto graph=m_data->GetDataGraph();
    for(const auto& data:graph.view->GetDataQuery({}).data) {
        if(!data->payload || !data->provenance)continue;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        const auto bytes=[&](const void* values,std::size_t size) {
            auto* p=static_cast<const char*>(values);
            while(size) {const auto chunk=std::min<std::size_t>(size,8U*1024U*1024U);hash.addData(p,static_cast<int>(chunk));p+=chunk;size-=chunk;}
        };
        const auto vector=[&](const auto& values) {
            const std::uint64_t count=values.size();bytes(&count,sizeof(count));
            using Value=typename std::decay_t<decltype(values)>::value_type;
            if constexpr(std::is_same_v<Value,std::string>) {
                for(const auto& value:values){const std::uint64_t length=value.size();bytes(&length,sizeof(length));bytes(value.data(),value.size());}
            } else if constexpr(std::is_same_v<std::decay_t<decltype(values)>,MeshReadArray<Value>>) {
                for(std::size_t offset=0;offset<values.size();){auto chunk=values.GetChunk(offset,1024*1024/sizeof(Value));
                    if(chunk.error!=MeshReadError::None)throw std::runtime_error("Mesh digest block read failed.");
                    bytes(chunk.values.data(),chunk.values.size()*sizeof(Value));offset=chunk.nextOffset;}
            } else if constexpr(std::is_same_v<std::decay_t<decltype(values)>,MeshAttributeValues>) {
                // 摘要仍按原 double 逻辑序列计算，与整数/区间物理布局无关。
                for(std::size_t offset=0;offset<values.size();) {
                    const auto chunk=values.GetChunk(offset,65536);bytes(chunk.data(),chunk.size()*sizeof(double));offset+=chunk.size();
                }
            } else bytes(values.data(),values.size()*sizeof(Value));
        };
        const auto geometry=[&](const GridGeometry3D& g) {
            bytes(g.extent.data(),sizeof(g.extent));bytes(g.spacing.data(),sizeof(g.spacing));
            bytes(g.origin.data(),sizeof(g.origin));bytes(g.direction.data(),sizeof(g.direction));
        };
        bool supported=true;
        QString schema;
        if(const auto* labels=dynamic_cast<const LabelMap3DPayload*>(data->payload.get())) {
            geometry(labels->GetGeometry());std::visit([&](const auto& values){vector(*values);},labels->GetValues());
        } else if(const auto* mesh=dynamic_cast<const SurfaceMeshPayload*>(data->payload.get())) {
            vector(mesh->GetPointValues());vector(mesh->GetTriangleIndices());
            for(const auto* attributes:{&mesh->GetPointFields(),&mesh->GetCellFields()})
                for(const auto& attribute:*attributes){bytes(attribute.name.data(),attribute.name.size());vector(attribute.values);}
        } else if(const auto* table=dynamic_cast<const RecordTablePayload*>(data->payload.get())) {
            schema=QString::fromStdString(table->GetSchemaName());
            for(const auto& column:table->GetColumns()) {
                const auto name=QString::fromStdString(column.name).toLower();
                // 计时/工作集是执行诊断，不作为数值精度对拍内容。
                if(name.contains("elapsed")||name.contains("duration")||name.contains("working-bytes"))continue;
                bytes(column.name.data(),column.name.size());
                std::visit(vector,column.values);
            }
        } else if(const auto* matrix=dynamic_cast<const Transform3DPayload*>(data->payload.get())) {
            bytes(matrix->GetSourceToTarget().data(),sizeof(matrix->GetSourceToTarget()));
        } else if(const auto* image=dynamic_cast<const ImageGrid3DPayload*>(data->payload.get())) {
            geometry(image->GetGeometry());
            const auto& values = *image->GetValues();
            const std::uint64_t count = values.size();
            bytes(&count, sizeof(count));
            bytes(values.data(), values.size());
        } else supported=false;
        if(supported) outputs.append(QJsonObject{{"producer",QString::fromStdString(data->provenance->producerId)},
            {"operation",QString::fromStdString(data->provenance->operationId)},
            {"type",QString::fromStdString(data->type.name)},{"schema",schema},
            {"sha256",QString::fromLatin1(hash.result().toHex())}});
    }
    return {{"outputs",outputs}};
}
QJsonObject ReferenceDataSource::ReadTransform()
{
    const auto view = m_views ? m_views->GetFeaturePort("primary-3d") : nullptr;
    const auto matrix = view ? view->GetModelToWorld() : std::nullopt;
    if (!matrix) throw std::runtime_error("model transform unavailable");
    return {{"modelToWorld", GetValues(*matrix)}};
}
QJsonObject ReferenceDataSource::ReadImageEvidence(DataRevisionRef source, const QString& maskPath, bool compareScalars)
{
    const auto graph = m_data->GetDataGraph();
    const auto data = m_data->GetData(graph, source);
    const auto image = data ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(data->payload) : nullptr;
    if (!image) throw std::invalid_argument("所选影像不可读");
    const auto& g = image->GetGeometry();
    std::size_t count = 1; for (const auto size : g.dimensions) count *= size;
    const auto& mask = image->GetValidityMask();
    const auto* maskData = mask ? reinterpret_cast<const char*>(mask->data()) : nullptr;
    std::uint64_t selected = mask ? 0 : count;
    if(mask)for (std::size_t i = 0; i < count; ++i) selected += maskData[i] != 0;
    const auto digest = [](const char* values, std::size_t size) {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (size) { const auto part = std::min<std::size_t>(size, 8U*1024U*1024U);
            hash.addData(values, static_cast<int>(part)); values += part; size -= part; }
        return QString::fromLatin1(hash.result().toHex());
    };
    if (!maskPath.isEmpty()) {
        if (!QDir().mkpath(QFileInfo(maskPath).absolutePath())) throw std::runtime_error("无法创建掩码输出目录");
        QFile file(maskPath);
        if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("无法保存有效域掩码");
        if(maskData){
            if(file.write(maskData,static_cast<qint64>(count))!=static_cast<qint64>(count))throw std::runtime_error("有效域掩码输出不完整");
        }else{
            // 原始全有效域分块输出，不额外分配一份整卷掩码。
            const QByteArray block(1024*1024,char(1));
            for(std::size_t offset=0;offset<count;){const auto part=std::min<std::size_t>(block.size(),count-offset);
                if(file.write(block.constData(),static_cast<qint64>(part))!=static_cast<qint64>(part))throw std::runtime_error("有效域掩码输出不完整");offset+=part;}
        }
    }
    QJsonObject result{{"source",GetRefText(source)},{"extent",GetValues(g.extent)},{"dimensions",GetValues(g.dimensions)},
        {"spacing",GetValues(g.spacing)},{"origin",GetValues(g.origin)},{"direction",GetValues(g.direction)},
        {"gridCount",static_cast<double>(count)},{"validCount",static_cast<double>(selected)}};
    if(compareScalars)result["scalarSha256"]=digest(reinterpret_cast<const char*>(image->GetValues()->data()),image->GetValues()->size());
    return result;
}

#ifdef MANUAL_GAP
DataRevisionRef ReferenceDataSource::PublishGapMaskedFixture(DataRevisionRef source)
{
    if (!m_data) return {};
    const auto data = m_data->GetData(m_data->GetDataGraph(), source);
    const auto* image = data ? dynamic_cast<const ImageGrid3DPayload*>(data->payload.get()) : nullptr;
    if (!image || image->GetGeometry().dimensions != std::array<int, 3>{64, 64, 64}
        || image->GetValueType() != ImageValueType::Float32 || image->GetComponentCount() != 1
        || image->GetValidityMask() || !image->GetValid()) return {};

    // Keep the sphere from the standard UI fixture and put outliers outside its valid domain.
    const auto& original = *image->GetValues();
    auto values = std::make_shared<std::vector<std::uint8_t>>(original.data(), original.data() + original.size());
    auto mask = std::make_shared<std::vector<std::uint8_t>>(values->size() / sizeof(float));
    for (int z = 0; z < 64; ++z) {
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const double dx = x - 31.5, dy = y - 31.5, dz = z - 31.5;
                const auto index = x + 64 * (y + 64 * z);
                (*mask)[index] = dx*dx + dy*dy + dz*dz < 28.0*28.0;
                float value;
                std::memcpy(&value, original.data() + index * sizeof(float), sizeof(value));
                if (value == 2000.0f) {
                    const float material = 14418.0f;
                    std::memcpy(values->data() + index * sizeof(float), &material, sizeof(material));
                }
            }
        }
    }
    const float outliers[]{-10000.0f, 50000.0f};
    std::memcpy(values->data(), outliers, sizeof(outliers));
    const auto payload = std::make_shared<const ImageGrid3DPayload>(image->GetGeometry(),
        ImageValueType::Float32, 1, values, mask, std::array<double, 2>{outliers[0], outliers[1]},
        image->GetMetadata());
    const DataRevisionRef output{m_data->CreateDataEntityId(), 1};
    DataTransaction transaction;
    transaction.outputs = {{output.entityId, 0, DataTypes::imageGrid3D, {{"source-volume", source}},
        payload, DataProvenance{"manual.reference-input", "gap-masked-fixture", "1", {}}}};
    return m_resultScopes.Commit(*m_data, std::move(transaction)).status == DataCommitStatus::Succeeded
        ? output : DataRevisionRef{};
}

std::optional<float> ReferenceDataSource::ReadGapDetectionIso(DataRevisionRef result) const
{
    if (!m_data) return std::nullopt;
    const auto graph = m_data->GetDataGraph();
    const auto data = m_data->GetData(graph, result);
    if (!data) return std::nullopt;
    for (const auto& input : data->inputs) {
        if (input.role != "parent-detection") continue;
        const auto parent = m_data->GetData(graph, input.source);
        const auto* record = parent ? dynamic_cast<const GapParentRecord*>(parent->payload.get()) : nullptr;
        if (record) return record->parameters.isoValue;
    }
    return std::nullopt;
}
#endif

QJsonObject ReferenceDataSource::ReadWallInputs(DataRevisionRef labelsRef, DataRevisionRef meshRef) const
{
    if (!m_data) throw std::invalid_argument("可信输入适配器尚未挂载");
    const auto graph = m_data->GetDataGraph();
    const auto labelData = m_data->GetData(graph, labelsRef);
    const auto meshData = m_data->GetData(graph, meshRef);
    const auto labels = labelData ? std::dynamic_pointer_cast<const LabelMap3DPayload>(labelData->payload) : nullptr;
    const auto mesh = meshData ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload) : nullptr;
    // 精确读取载荷，不能用目录中仍存在的元信息代替旧输入可用性。
    if (!labels || !labels->GetValid() || !mesh || !mesh->GetValid() || mesh->GetPointValues().empty()
        || mesh->GetTriangleIndices().empty()) throw std::invalid_argument("精确标签或网格载荷不可读");
    return {{"labels", GetRefText(labelsRef)}, {"mesh", GetRefText(meshRef)},
        {"labelValueCount", QString::number(labels->GetValueCount())},
        {"meshPointCount", QString::number(mesh->GetPointValues().size() / 3)},
        {"meshTriangleCount", QString::number(mesh->GetTriangleIndices().size() / 3)}};
}

std::function<QJsonObject(const ReadTaskContext&)> ReferenceDataSource::CreateRoiReadTask(
    DataRevisionRef ref, DataRevisionRef source, const QString& maskPath)
{
    if (!m_data) throw std::invalid_argument("可信输入适配器尚未挂载");
    const auto graph = m_data->GetDataGraph();
    const auto read = m_data->GetRoi(graph, ref, source);
    const auto data = m_data->GetData(graph, source);
    const auto image = data ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(data->payload) : nullptr;
    if (!read.roi || !image) throw std::runtime_error("ROI/source unavailable");
    // 不把适配器或 Host port 带到工作线程，源切换/Detach 后仍读同一冻结修订。
    return [roi=read.roi,grid=image->GetGeometry(),ref,source,maskPath](const ReadTaskContext& context) {
        context.checkpoint();
        RoiMaskRequest request; request.region.offset = {0,0,0};
        for (int a=0;a<3;++a) request.region.size[a]=grid.dimensions[a];
        request.chunkBytes=roiChunkBytes;
        // 底层按行检查取消/期限，外层检查点将停止原因恢复为对应终态。
        request.getCancelled=context.getCancelled;
        QSaveFile output(maskPath);
        if (!maskPath.isEmpty() && (!QDir().mkpath(QFileInfo(maskPath).absolutePath()) || !output.open(QIODevice::WriteOnly)))
            throw std::runtime_error("无法保存 ROI 掩码");
        std::uint64_t selected=0,total=0; QCryptographicHash hash(QCryptographicHash::Sha256);
        for (;;) {
            const auto chunk=roi->GetMaskChunk(request);
            context.checkpoint();
            if (chunk.error!=RoiError::None) throw std::runtime_error("ROI read failed");
            for (auto value:chunk.values) selected += value!=0;
            total+=chunk.values.size();
            if (!maskPath.isEmpty() && output.write(reinterpret_cast<const char*>(chunk.values.data()),static_cast<qint64>(chunk.values.size())) != static_cast<qint64>(chunk.values.size()))
                throw std::runtime_error("ROI 掩码输出不完整");
            hash.addData(reinterpret_cast<const char*>(chunk.values.data()),static_cast<int>(chunk.values.size()));
            if(chunk.isComplete)break;
            request.voxelOffset=chunk.nextOffset;
        }
        context.checkpoint();
        if (!maskPath.isEmpty()) context.commit([&output] {
            if (!output.commit()) throw std::runtime_error("ROI 掩码提交失败");
        });
        return QJsonObject{{"roi",GetRefText(ref)},{"source",GetRefText(source)}, {"bounds",GetValues(roi->GetBounds())},
            {"voxelCount",QString::number(selected)},{"gridCount",QString::number(total)},
            {"volumeMM3",selected*grid.spacing[0]*grid.spacing[1]*grid.spacing[2]},
            {"binaryMaskSha256",QString::fromLatin1(hash.result().toHex())}};
    };
}
#ifdef MANUAL_ALIGNMENT
namespace {
constexpr int referenceGridBins = 31;
constexpr std::size_t referenceGridCells = std::size_t{referenceGridBins} * referenceGridBins * referenceGridBins;
}

QString ReferenceDataSource::GetMeshCoordinateFrame(DataRevisionRef ref) const
{
    const auto node = m_data ? m_data->GetData(m_data->GetDataGraph(), ref) : nullptr;
    const auto* mesh = node ? dynamic_cast<const SurfaceMeshPayload*>(node->payload.get()) : nullptr;
    if (!mesh || !mesh->GetValid()) throw std::invalid_argument("需要已发布的表面网格");
    return QString::fromStdString(mesh->GetCoordinateFrame());
}

std::function<ReferenceInput(const ReadTaskContext&)> ReferenceDataSource::CreateMeshReferenceTask(
    DataRevisionRef source, DataRevisionRef mesh, DataRevisionRef nominal,
    const QString& targetFrame, double voxelSpacing) const
{
    if (!m_data) throw std::runtime_error("可信输入适配器尚未挂载");
    const auto graph = m_data->GetDataGraph();
    const auto getMesh = [&](DataRevisionRef ref) {
        const auto node = m_data->GetData(graph, ref);
        const auto payload = node ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(node->payload) : nullptr;
        if (!payload || !payload->GetValid() || payload->GetPointValues().size() < 9)
            throw std::invalid_argument("表面网格不可用");
        return payload;
    };
    const auto sourceMesh = getMesh(mesh);
    const auto targetMesh = getMesh(nominal);
    const auto coordinateFrame = QString::fromStdString(sourceMesh->GetCoordinateFrame());
    auto readers = FeatureInternal::StartInputReads(graph,
        std::vector<DataRevisionRef>{source, mesh, nominal}, "manual-alignment-reference");
    if (!readers) throw std::runtime_error("Unable to retain alignment reference revisions.");
    return [source, mesh, nominal, targetFrame, voxelSpacing, sourceMesh, targetMesh,
            coordinateFrame, readers = std::move(*readers)](const ReadTaskContext& context) -> ReferenceInput {
        const auto bounds = [&](const auto& points) {
            std::array<double, 3> low{points[0], points[1], points[2]}, high = low;
            for (std::size_t index = 0; index < points.size(); ++index) {
                if ((index % 4096) == 0) context.checkpoint();
                low[index % 3] = std::min(low[index % 3], points[index]);
                high[index % 3] = std::max(high[index % 3], points[index]);
            }
            return std::make_pair(low, high);
        };
        const auto [sourceLow, sourceHigh] = bounds(sourceMesh->GetPointValues());
        const auto [targetLow, targetHigh] = bounds(targetMesh->GetPointValues());
        const double diagonal = std::hypot(targetHigh[0] - targetLow[0], targetHigh[1] - targetLow[1],
            targetHigh[2] - targetLow[2]);
        if (!(diagonal > 0) || !std::isfinite(diagonal) || !(voxelSpacing > 0) || !std::isfinite(voxelSpacing))
            throw std::invalid_argument("参考尺寸或源体素间距无效");

        // 求解器按总表面积检查覆盖率，测量无效的面仍计入分母。
        // 从显式质量字段估计可用面积，再要求匹配其中的大部分。
        const auto validity = [](const auto& fields) -> const MeshField* {
            for (const auto& field : fields)
                if (field.name == "measurement.valid" && field.componentCount == 1) return &field;
            return nullptr;
        };
        const auto* faceValidity = validity(sourceMesh->GetCellFields());
        const auto* pointValidity = validity(sourceMesh->GetPointFields());
        double validAreaRatio = 1.;
        if (faceValidity || pointValidity) {
            const auto& vertices = sourceMesh->GetPointValues();
            const auto& triangles = sourceMesh->GetTriangleIndices();
            double totalArea = 0., validArea = 0.;
            for (std::size_t i = 0; i < triangles.size(); i += 3) {
                if ((i % 4096) == 0) context.checkpoint();
                const auto a = triangles[i], b = triangles[i + 1], c = triangles[i + 2];
                const auto x = vertices[3*b] - vertices[3*a], y = vertices[3*b + 1] - vertices[3*a + 1];
                const auto z = vertices[3*b + 2] - vertices[3*a + 2];
                const auto u = vertices[3*c] - vertices[3*a], v = vertices[3*c + 1] - vertices[3*a + 1];
                const auto w = vertices[3*c + 2] - vertices[3*a + 2];
                const double crossX = y*w - z*v, crossY = z*u - x*w, crossZ = x*v - y*u;
                const double area = std::sqrt(crossX*crossX + crossY*crossY + crossZ*crossZ) * 0.5;
                totalArea += area;
                if ((!faceValidity || faceValidity->values[i / 3] != 0)
                    && (!pointValidity || (pointValidity->values[a] != 0 && pointValidity->values[b] != 0
                        && pointValidity->values[c] != 0))) validArea += area;
            }
            if (!(validArea > 0) || !std::isfinite(totalArea))
                throw std::invalid_argument("被测网格缺少有效测量表面");
            validAreaRatio = validArea / totalArea;
        }
        // 保留体素分辨率下限，并按工件尺寸限制每级采样密度。
        const double fine = std::max(diagonal / 160., std::min(voxelSpacing, diagonal / 24.));
        AlignmentRecipe recipe;
        recipe.id = "stl-surface-fit";
        recipe.targetFrameId = targetFrame.toStdString();
        recipe.method = AlignmentMethod::ConstrainedBestFit;
        recipe.unit = AlignmentUnit::Millimeter;
        recipe.nominalData = nominal;
        recipe.exactMesh = mesh;
        recipe.datumCount = 0;
        recipe.lengthScale = diagonal;
        recipe.solveTolerance = fine * 0.02;
        recipe.maxPairDistance = fine * 16;
        recipe.maxAlignmentRms = fine * 2;
        recipe.minPairCoverage = validAreaRatio * 0.65;
        recipe.huberDistance = fine;
        recipe.surfaceFit = AlignmentSurfaceFit{};
        recipe.surfaceFit->scales = {{fine * 4, fine * 16, 25}, {fine * 2, fine * 8, 20}, {fine, fine * 4, 20}};

        // STL 不含坐标系声明。以粗网格重叠选择同轴的右手姿态，再交给 ICP 精配准。
        // 在包围盒中心比较，允许 RAS 与反向坐标轴的场景导出共享同一流程。
        constexpr int bins = referenceGridBins;
        constexpr int middle = bins / 2;
        const std::array<double, 3> sourceCenter{(sourceLow[0] + sourceHigh[0]) * 0.5,
            (sourceLow[1] + sourceHigh[1]) * 0.5, (sourceLow[2] + sourceHigh[2]) * 0.5};
        const std::array<double, 3> targetCenter{(targetLow[0] + targetHigh[0]) * 0.5,
            (targetLow[1] + targetHigh[1]) * 0.5, (targetLow[2] + targetHigh[2]) * 0.5};
        const auto occupy = [&](const auto& points, const std::array<double, 3>& center) {
            std::vector<std::uint8_t> grid(referenceGridCells, 0);
            for (std::size_t i = 0; i < points.size(); i += 3) {
                if ((i % 4096) == 0) context.checkpoint();
                std::array<int, 3> cell;
                for (int axis = 0; axis < 3; ++axis) {
                    const double coordinate = (points[i + axis] - center[axis]) * (bins - 1) / diagonal;
                    cell[axis] = middle + static_cast<int>(std::round(std::clamp(coordinate, -double(middle), double(middle))));
                }
                grid[cell[0] + bins * (cell[1] + bins * cell[2])] = true;
            }
            return grid;
        };
        const auto sourceGrid = occupy(sourceMesh->GetPointValues(), sourceCenter);
        const auto targetGrid = occupy(targetMesh->GetPointValues(), targetCenter);
        const std::array<std::array<int, 3>, 4> rotations{{{1, 1, 1}, {-1, -1, 1}, {1, -1, -1}, {-1, 1, -1}}};
        std::size_t bestOverlap = 0;
        auto best = rotations.front();
        for (const auto& signs : rotations) {
            context.checkpoint();
            std::size_t overlap = 0;
            for (int z = 0; z < bins; ++z)
                for (int y = 0; y < bins; ++y)
                    for (int x = 0; x < bins; ++x) {
                        if (!sourceGrid[x + bins * (y + bins * z)]) continue;
                        const int tx = middle + signs[0] * (x - middle);
                        const int ty = middle + signs[1] * (y - middle);
                        const int tz = middle + signs[2] * (z - middle);
                        overlap += targetGrid[tx + bins * (ty + bins * tz)];
                    }
            if (overlap > bestOverlap) {
                bestOverlap = overlap;
                best = signs;
            }
        }
        auto initial = alignmentIdentity;
        for (int axis = 0; axis < 3; ++axis) {
            initial[axis * 5] = best[axis];
            initial[axis * 4 + 3] = targetCenter[axis] - best[axis] * sourceCenter[axis];
        }
        context.checkpoint();
        return {source, mesh, nominal, source, coordinateFrame,
            {{"sourceFrameId", "scan-model"}, {"scope", "stl-surface-fit"}, {"unit", "Millimeter"},
                {"evidenceKind", "stl-reference"}, {"recipe", GetRecipeJson(recipe)},
                {"validAreaRatio", validAreaRatio}, {"initialPose", GetValues(initial)}}};
    };
}

bool ReferenceDataSource::GetMeshReferenceCurrent(const ReferenceInput& reference) const
{
    if (!m_data) return false;
    const auto graph = m_data->GetDataGraph();
    const auto isCurrentMesh = [&](const DataRevisionRef& revision) {
        if (!m_data->GetData(graph, revision)) return false;
        DataQuery query;
        query.entityId = revision.entityId;
        const auto candidates = graph.view->GetDataQuery(query);
        return std::none_of(candidates.data.begin(), candidates.data.end(), [&](const auto& item) {
            return item->self.generation > revision.generation;
        });
    };
    return m_data->GetData(graph, reference.source) && isCurrentMesh(reference.mesh)
        && isCurrentMesh(reference.nominal);

}
#endif

ReferenceInput ReferenceDataSource::LoadReference(const QString& path, DataRevisionRef source, DataRevisionRef mesh)
{
    if (!m_data) throw std::runtime_error("可信输入适配器尚未挂载");
    const auto document = LoadJson(path);
    for (const auto key : {"sourceFrameId", "scope", "unit", "evidenceKind", "provenance"})
        if (GetText(document, key).isEmpty()) throw std::invalid_argument(std::string("参考声明不能为空: ") + key);
    if (GetText(document, "evidenceKind") == "unconfigured-template")
        throw std::invalid_argument("请填写参考来源和配方，并将 evidenceKind 声明为 real-reference 或 synthetic-regression");
    if (!document["recipe"].isObject()) throw std::invalid_argument("参考文件需要 recipe 对象");
    const auto graph = m_data->GetDataGraph();
    const auto sourceData = m_data->GetData(graph, source);
    const auto meshData = m_data->GetData(graph, mesh);
    const auto payload = meshData ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload) : nullptr;
    if (!sourceData || !payload) throw std::invalid_argument("参考输入需要已发布的源数据与网格");
    const auto coordinateFrame = GetText(document, "coordinateFrame");
    if (coordinateFrame.toStdString() != payload->GetCoordinateFrame()) throw std::invalid_argument("参考声明的源坐标系与网格不一致");
    const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
    const auto digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    const DataRevisionRef nominal{m_data->CreateDataEntityId(), 1};
    const DataRevisionRef scope{m_data->CreateDataEntityId(), 1};
    const std::vector<DataInputRef> inputs{{"source-volume", source}, {"source-mesh", mesh}};
    const DataProvenance provenance{"manual.reference-input", "import-reference", "1",
        (QFileInfo(path).absoluteFilePath() + "; canonical-json-sha256=" + digest + "; " + GetText(document, "provenance")).toStdString()};
    // 冻结导入文档，而不是从当前网格制造名义坐标；原始配方可追溯。
    auto nominalPayload = std::make_shared<const RecordTablePayload>(DataTypes::recordTable, "manual-reference-1",
        std::vector<RecordColumn>{{"document", std::vector<std::string>{bytes.toStdString()}},
            {"unit", std::vector<std::string>{GetText(document, "unit").toStdString()}}});
    auto scopePayload = std::make_shared<const RecordTablePayload>(DataTypes::recordTable, "manual-scope-1",
        std::vector<RecordColumn>{{"scope", std::vector<std::string>{GetText(document, "scope").toStdString()}},
            {"sourceFrameId", std::vector<std::string>{GetText(document, "sourceFrameId").toStdString()}},
            {"coordinateFrame", std::vector<std::string>{coordinateFrame.toStdString()}}});
    DataTransaction transaction;
    transaction.outputs = {{nominal.entityId, 0, DataTypes::recordTable, inputs, nominalPayload, provenance},
        {scope.entityId, 0, DataTypes::recordTable, inputs, scopePayload, provenance}};
    if (m_resultScopes.Commit(*m_data, std::move(transaction)).status != DataCommitStatus::Succeeded)
        throw std::runtime_error("参考数据发布失败");
    return {source, mesh, nominal, scope, coordinateFrame, document};
}
DataRevisionRef ReferenceDataSource::CreateMask(DataRevisionRef source, const QJsonObject& params)
{
    if (!m_data) throw std::runtime_error("可信输入适配器尚未挂载");
    const auto data = m_data->GetData(m_data->GetDataGraph(), source);
    const auto image = data ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(data->payload) : nullptr;
    if (!image) throw std::invalid_argument("掩码源必须是已发布的图像网格");
    const auto& geometry = image->GetGeometry();
    const auto count = GetGridVoxelCount(geometry);
    if (!count || *count > 64U * 1024U * 1024U) throw std::invalid_argument("测试掩码只支持最多64 Mi体素；请使用真实ROI");
    auto values = std::make_shared<std::vector<std::uint8_t>>(*count, GetBool(params, "defaultValue") ? 1 : 0);
    const auto inside = GetBool(params, "boxValue") ? 1 : 0;
    if (!params["indexBoxes"].isArray()) throw std::invalid_argument("indexBoxes 必须为含端点范围数组");
    for (const auto boxValue : params["indexBoxes"].toArray()) {
        const auto box = GetArray<int, 6>(boxValue);
        for (int axis = 0; axis < 3; ++axis)
            if (box[axis * 2] < geometry.extent[axis * 2] || box[axis * 2 + 1] > geometry.extent[axis * 2 + 1]
                || box[axis * 2] > box[axis * 2 + 1]) throw std::invalid_argument("掩码范围超出源网格");
        for (int z = box[4]; z <= box[5]; ++z) for (int y = box[2]; y <= box[3]; ++y) for (int x = box[0]; x <= box[1]; ++x) {
            const auto offset = static_cast<std::size_t>(x - geometry.extent[0]) + static_cast<std::size_t>(geometry.dimensions[0])
                * (static_cast<std::size_t>(y - geometry.extent[2]) + static_cast<std::size_t>(geometry.dimensions[1]) * (z - geometry.extent[4]));
            (*values)[offset] = static_cast<std::uint8_t>(inside);
        }
    }
    const DataRevisionRef output{m_data->CreateDataEntityId(), 1};
    const auto payload = std::make_shared<const BinaryMask3DPayload>(geometry, values);
    DataTransaction transaction;
    transaction.outputs = {{output.entityId, 0, DataTypes::binaryMask3D, {{"source-volume", source}}, payload,
        DataProvenance{"manual.reference-input", "parameterized-mask", "1", GetJsonText(params).toStdString()}}};
    if (m_resultScopes.Commit(*m_data, std::move(transaction)).status != DataCommitStatus::Succeeded) throw std::runtime_error("掩码发布失败");
    return output;
}
}
