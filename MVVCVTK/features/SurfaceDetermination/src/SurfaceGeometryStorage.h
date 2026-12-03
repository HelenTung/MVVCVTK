#pragma once
#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceContracts.h"
#include "FeatureSupport/SpatialMeshSource.h"
#include "PagedArray.h"
#include "MeshVtkStorage.h"

#include <limits>
#include <new>
#include <stdexcept>
#include <vector>

struct SurfacePreparedGeometry final {
    MeshReadArray<SurfacePointRecord> points;
    MeshReadArray<std::uint32_t> triangles;
    MeshReadArray<std::uint8_t> validity;
    MeshReadArray<SurfaceObjectRecord> objects;
    MeshReadArray<SurfaceSelectionPiece> selection;
    std::shared_ptr<const SurfaceMeshPayload> mesh,selectionMesh;
    // SelectionOnly 的选区显示源；由计算 worker 预先把选片网格整理成可分批
    // 读取的显示源，owner 线程只做缓存绑定，不在这里重建几何。
    std::shared_ptr<const FeatureInternal::SpatialMeshSource> selectionDisplay;
};

inline std::shared_ptr<const SurfaceMeshPayload> BuildSurfaceObjectMesh(
    const SurfaceGenerationSnapshot& generation,const SurfaceObjectRecord& object,const SurfaceCancelCheck& cancelled)
{
    if(!generation.points || !generation.triangleIndices || object.firstPoint>generation.points->size()
        || object.pointCount>generation.points->size()-object.firstPoint
        || object.firstTriangle>generation.triangleIndices->size()/3
        || object.triangleCount>generation.triangleIndices->size()/3-object.firstTriangle)return {};
    const auto records=GetMeshRange(*generation.points,std::size_t(object.firstPoint),std::size_t(object.pointCount));
    const auto points=ConvertMeshArray<double>(records,3,[](const auto& point,std::size_t component){return point.positionModel[component];});
    const auto indices=GetMeshRange(*generation.triangleIndices,std::size_t(object.firstTriangle*3),std::size_t(object.triangleCount*3));
    const auto triangles=ConvertMeshArray<std::uint64_t>(indices,1,[first=object.firstPoint,count=object.pointCount](auto id,std::size_t){
        if(id<first || std::uint64_t(id)-first>=count)throw std::runtime_error("Surface object connectivity is outside its point range.");
        return std::uint64_t(id)-first;
    });
    // 只准备这个对象的连接数组；点仍共享原来的块来源，不扫描其余对象或重新提面。
    return MeshPayloadBuilder::Build(points,triangles,{},generation.coordinateFrame,{},cancelled);
}

inline vtkSmartPointer<vtkPolyData> BuildSurfaceObjectDisplay(
    const SurfaceGenerationSnapshot& generation,const SurfaceObjectRecord& object,const SurfaceCancelCheck& cancelled)
{
    const auto mesh=BuildSurfaceObjectMesh(generation,object,cancelled);
    return mesh?MeshVtkStorage::Build(*mesh,cancelled):nullptr;
}

namespace SurfacePrepDetail {
// 惰性/物化选择：默认大表面走惰性视图（只读 records，不复制 double 字段/索引）；
// 阈值以 04 同链 A/B 标定，MVVCVTK_SURFACE_PREPARE 可强制 lazy/materialize。
enum class PrepareMode { Auto, Lazy, Materialize };
inline constexpr std::size_t lazyPreparedPointThreshold = 2000000;
inline PrepareMode GetPrepareMode()
{
    char value[16]{};
    const auto count = GetEnvironmentVariableA("MVVCVTK_SURFACE_PREPARE", value, sizeof(value));
    const std::string mode(value, count >= sizeof(value) ? sizeof(value) - 1 : count);
    if (mode == "lazy") return PrepareMode::Lazy;
    if (mode == "materialize") return PrepareMode::Materialize;
    return PrepareMode::Auto;
}
inline bool AddBytes(std::size_t count,std::size_t bytesPerItem,std::size_t& total)
{
    if(bytesPerItem && count>(std::numeric_limits<std::size_t>::max()-total)/bytesPerItem)return false;
    total+=count*bytesPerItem;return true;
}
// 物化峰值：坐标 3×double/点、9 个点属性合计 11×double/点、拓扑 3 个索引/三角形、
// qualification 1×double/三角形；display 全量构建已删除，后两项保留为保守预留。
inline bool GetMaterializeBytes(std::size_t pointCount,std::size_t triangleIndexCount,std::size_t validityCount,std::size_t& required)
{
    required=0;
    return AddBytes(pointCount,3*sizeof(double),required)
        && AddBytes(pointCount,11*sizeof(double),required)
        && AddBytes(triangleIndexCount,sizeof(std::uint64_t),required)
        && AddBytes(validityCount,sizeof(double),required)
        && AddBytes(pointCount,3*sizeof(double),required)
        && AddBytes(triangleIndexCount,sizeof(std::int64_t),required)
        && AddBytes(triangleIndexCount/3+1,sizeof(std::int64_t),required);
}
struct PreparedMeshInputs final {
    MeshReadArray<double> points;
    MeshReadArray<std::uint64_t> triangles;
    std::vector<MeshField> fields;
    MeshReadArray<double> validity;
};
// 惰性路径：与改动前完全一致的 ConvertMeshArray 组合，作为预算不足/分配失败的回退。
inline void BuildPreparedInputsLazy(const SurfacePreparedGeometry& stored,SurfaceDeterminationMethod method,bool completeBoundary,PreparedMeshInputs& inputs)
{
    inputs.points=ConvertMeshArray<double>(stored.points,3,[](const auto& point,std::size_t c){return point.positionModel[c];});
    inputs.triangles=ConvertMeshArray<std::uint64_t>(stored.triangles,1,[](auto value,std::size_t){return std::uint64_t(value);});
    const auto normalLength=[](const SurfacePointRecord& point){double length=0;for(auto v:point.normalModel)length+=static_cast<double>(v)*v;return std::sqrt(length);};
    const auto quality=[normalLength](const SurfacePointRecord& point){
        const auto length=normalLength(point);
        return std::isfinite(point.fitResidual) && std::isfinite(point.validSupportRatio)
            && std::isfinite(point.estimatedLocalizationSigma) && std::isfinite(length) && length>1e-12
            && point.fitResidual>=0 && point.validSupportRatio>0 && point.validSupportRatio<=1 && point.estimatedLocalizationSigma>=0;
    };
    inputs.fields={
        {"measurement.valid",1,ConvertMeshArray<double>(stored.points,1,[method](const auto& p,std::size_t){return SurfaceContract::GetPointValid(p,method)?1.0:0.0;})},
        {"measurement.fit-residual",1,ConvertMeshArray<double>(stored.points,1,[quality](const auto& p,std::size_t){return quality(p)?double(p.fitResidual):0.0;})},
        {"measurement.support-ratio",1,ConvertMeshArray<double>(stored.points,1,[quality](const auto& p,std::size_t){return quality(p)?double(p.validSupportRatio):0.0;})},
        {"measurement.localization-sigma",1,ConvertMeshArray<double>(stored.points,1,[quality](const auto& p,std::size_t){return quality(p)?double(p.estimatedLocalizationSigma):0.0;})},
        {"measurement.normal",3,ConvertMeshArray<double>(stored.points,3,[quality,normalLength](const auto& p,std::size_t c){return quality(p)?p.normalModel[c]/normalLength(p):0.0;})},
        {"measurement.boundary-complete",1,ConvertMeshArray<double>(stored.points,1,[completeBoundary](const auto&,std::size_t){return completeBoundary?1.0:0.0;})},
        {"measurement.flags",1,ConvertMeshArray<double>(stored.points,1,[](const auto& p,std::size_t){return double(static_cast<std::uint32_t>(p.flags));})},
        {"surface.interface-index",1,ConvertMeshArray<double>(stored.points,1,[](const auto& p,std::size_t){return double(p.interfaceIndex);})},
        {"surface.override-index",1,ConvertMeshArray<double>(stored.points,1,[](const auto& p,std::size_t){return double(p.overrideIndex);})}
    };
    inputs.validity=ConvertMeshArray<double>(stored.validity,1,[](auto value,std::size_t){if(value>1)throw std::runtime_error("Invalid surface qualification.");return double(value);});
}
// 融合单趟：顺序分块读出点记录后一次算齐坐标与 9 个属性；公式、判定与除法
// 表达式与原逐字段实现一致。取消返回 false；读取/计数错误保持原有异常语义。
inline bool BuildPreparedInputsMaterialized(const SurfacePreparedGeometry& stored,SurfaceDeterminationMethod method,bool completeBoundary,const SurfaceCancelCheck& cancelled,PreparedMeshInputs& inputs)
{
    const std::size_t pointCount=stored.points.size();
    const std::size_t triangleIndexCount=stored.triangles.size();
    const std::size_t validityCount=stored.validity.size();
    if(triangleIndexCount%3)throw std::runtime_error("Surface triangle index count is invalid.");
    if(pointCount>std::numeric_limits<std::size_t>::max()/3)throw std::length_error("Surface point count overflows.");
    std::vector<double> positions(pointCount*3);
    std::vector<double> validField(pointCount),fitField(pointCount),supportField(pointCount),sigmaField(pointCount);
    std::vector<double> normalField(pointCount*3),boundaryField(pointCount),flagsField(pointCount);
    std::vector<double> interfaceField(pointCount),overrideField(pointCount);
    const auto normalLength=[](const SurfacePointRecord& point){double length=0;for(auto v:point.normalModel)length+=static_cast<double>(v)*v;return std::sqrt(length);};
    std::size_t index=0;
    for(std::size_t offset=0;offset<pointCount;){
        auto chunk=stored.points.GetChunk(offset,65536/sizeof(SurfacePointRecord)+1,cancelled);
        if(chunk.error==MeshReadError::Cancelled || (cancelled && cancelled()))return false;
        if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Converted mesh source read failed.");
        for(const auto& p:chunk.values){
            if(index>=pointCount)throw std::runtime_error("Surface point count changed during preparation.");
            positions[index*3]=p.positionModel[0];positions[index*3+1]=p.positionModel[1];positions[index*3+2]=p.positionModel[2];
            validField[index]=SurfaceContract::GetPointValid(p,method)?1.0:0.0;
            const auto length=normalLength(p);
            const bool quality=std::isfinite(p.fitResidual) && std::isfinite(p.validSupportRatio)
                && std::isfinite(p.estimatedLocalizationSigma) && std::isfinite(length) && length>1e-12
                && p.fitResidual>=0 && p.validSupportRatio>0 && p.validSupportRatio<=1 && p.estimatedLocalizationSigma>=0;
            fitField[index]=quality?double(p.fitResidual):0.0;
            supportField[index]=quality?double(p.validSupportRatio):0.0;
            sigmaField[index]=quality?double(p.estimatedLocalizationSigma):0.0;
            normalField[index*3]=quality?p.normalModel[0]/length:0.0;
            normalField[index*3+1]=quality?p.normalModel[1]/length:0.0;
            normalField[index*3+2]=quality?p.normalModel[2]/length:0.0;
            boundaryField[index]=completeBoundary?1.0:0.0;
            flagsField[index]=double(static_cast<std::uint32_t>(p.flags));
            interfaceField[index]=double(p.interfaceIndex);
            overrideField[index]=double(p.overrideIndex);
            ++index;
        }
        offset=chunk.nextOffset;
    }
    if(index!=pointCount)throw std::runtime_error("Surface point read count mismatch.");
    std::vector<std::uint64_t> triangles(triangleIndexCount);
    {
        std::size_t out=0;
        for(std::size_t offset=0;offset<triangleIndexCount;){
            auto chunk=stored.triangles.GetChunk(offset,65536,cancelled);
            if(chunk.error==MeshReadError::Cancelled || (cancelled && cancelled()))return false;
            if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Converted mesh source read failed.");
            for(auto value:chunk.values){if(out>=triangles.size())throw std::runtime_error("Surface triangle count changed during preparation.");triangles[out++]=std::uint64_t(value);}
            offset=chunk.nextOffset;
        }
        if(out!=triangleIndexCount)throw std::runtime_error("Surface triangle read count mismatch.");
    }
    std::vector<double> validity(validityCount);
    {
        std::size_t out=0;
        for(std::size_t offset=0;offset<validityCount;){
            auto chunk=stored.validity.GetChunk(offset,65536,cancelled);
            if(chunk.error==MeshReadError::Cancelled || (cancelled && cancelled()))return false;
            if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Converted mesh source read failed.");
            for(auto value:chunk.values){
                if(value>1)throw std::runtime_error("Invalid surface qualification.");
                if(out>=validity.size())throw std::runtime_error("Surface qualification count changed during preparation.");
                validity[out++]=double(value);
            }
            offset=chunk.nextOffset;
        }
        if(out!=validityCount)throw std::runtime_error("Surface qualification read count mismatch.");
    }
    inputs.points=MeshReadArray<double>(std::move(positions));
    inputs.triangles=MeshReadArray<std::uint64_t>(std::move(triangles));
    inputs.fields={
        {"measurement.valid",1,MeshReadArray<double>(std::move(validField))},
        {"measurement.fit-residual",1,MeshReadArray<double>(std::move(fitField))},
        {"measurement.support-ratio",1,MeshReadArray<double>(std::move(supportField))},
        {"measurement.localization-sigma",1,MeshReadArray<double>(std::move(sigmaField))},
        {"measurement.normal",3,MeshReadArray<double>(std::move(normalField))},
        {"measurement.boundary-complete",1,MeshReadArray<double>(std::move(boundaryField))},
        {"measurement.flags",1,MeshReadArray<double>(std::move(flagsField))},
        {"surface.interface-index",1,MeshReadArray<double>(std::move(interfaceField))},
        {"surface.override-index",1,MeshReadArray<double>(std::move(overrideField))}
    };
    inputs.validity=MeshReadArray<double>(std::move(validity));
    return true;
}
} // namespace SurfacePrepDetail

inline std::shared_ptr<const SurfacePreparedGeometry> PrepareSurfaceGeometry(
    SurfaceAlgorithmResult& result,const std::string& frame,bool completeBoundary,const SurfaceCancelCheck& cancelled,
    const std::shared_ptr<const SurfacePreparedGeometry>& parent={},const WorkLimit& materializeBudget={},
    const MeshStorage::FlushPolicy flushPolicy=MeshStorage::FlushPolicy::Sync)
{
    if(cancelled && cancelled())return {};
    auto stored=std::make_shared<SurfacePreparedGeometry>();
    stored->points=result.points.GetReadSnapshot(flushPolicy);stored->triangles=result.triangleIndices.GetReadSnapshot(flushPolicy);
    stored->validity=result.triangleValidity.GetReadSnapshot(flushPolicy);stored->objects=result.objects.GetReadSnapshot(flushPolicy);
    stored->selection=result.selection.GetReadSnapshot(flushPolicy);
    if(parent){stored->mesh=parent->mesh;}
    else {
    SurfacePrepDetail::PreparedMeshInputs inputs;
    std::size_t required=0;
    const bool fits = SurfacePrepDetail::GetMaterializeBytes(
            stored->points.size(),stored->triangles.size(),stored->validity.size(),required)
        && (!materializeBudget.GetValue() || required<=*materializeBudget.GetValue());
    const auto prepareMode=SurfacePrepDetail::GetPrepareMode();
    const bool canMaterialize=fits && (prepareMode==SurfacePrepDetail::PrepareMode::Materialize
        || (prepareMode==SurfacePrepDetail::PrepareMode::Auto
            && stored->points.size()<SurfacePrepDetail::lazyPreparedPointThreshold));
    bool isMaterialized=canMaterialize;
    if(canMaterialize){
        try {
            if(!SurfacePrepDetail::BuildPreparedInputsMaterialized(*stored,result.method,completeBoundary,cancelled,inputs))return {};
        }
        catch(const std::bad_alloc&){isMaterialized=false;inputs=SurfacePrepDetail::PreparedMeshInputs{};}
        catch(const std::length_error&){isMaterialized=false;inputs=SurfacePrepDetail::PreparedMeshInputs{};}
    }
    // 预算不足、大表面默认惰性或物化分配失败时退回与改动前一致的惰性路径，不改变可完成性。
    if(!isMaterialized)SurfacePrepDetail::BuildPreparedInputsLazy(*stored,result.method,completeBoundary,inputs);
    stored->mesh=MeshPayloadBuilder::Build(std::move(inputs.points),std::move(inputs.triangles),std::move(inputs.fields),frame,{{"measurement.valid",1,std::move(inputs.validity),0}},cancelled);
    if(!stored->mesh || (cancelled && cancelled()))return {};
    }
    // 只有 SelectionOnly 才生成选片网格；LocalSurface 的 analysisRoi 是起轮廓域。
    if(result.hasSelection){
        const auto positions=ConvertMeshArray<double>(stored->selection,9,[](const auto& p,std::size_t c){return p.points[c/3][c%3];});
        const auto barycentric=ConvertMeshArray<double>(stored->selection,9,[](const auto& p,std::size_t c){return p.barycentric[c/3][c%3];});
        const auto parents=ConvertMeshArray<double>(stored->selection,1,[](const auto& p,std::size_t){return double(p.parentTriangle);});
        PagedArray<std::uint64_t> selectedTriangles;
        if(stored->selection.size()>selectedTriangles.max_size()/3)throw std::length_error("Selection triangle count overflows.");
        selectedTriangles.reserve(stored->selection.size()*3);
        for(std::size_t i=0;i<stored->selection.size()*3;++i){if((i&1023U)==0 && cancelled && cancelled())return {};selectedTriangles.push_back(i);}
        stored->selectionMesh=MeshPayloadBuilder::Build(positions,selectedTriangles.Finish(flushPolicy),{{"selection.barycentric",3,barycentric,0}},frame,{{"selection.parent-triangle",1,parents,0}},cancelled);
        if(!stored->selectionMesh)return {};
        // 选片显示源与正式结果同一 worker 构建；空选片或瞬态预览不建源，失败只
        // 关闭高亮，不影响已测得表面。
        if (!stored->selection.empty()
            && result.resolvedParams.purpose != SurfaceTaskPurpose::Preview) {
            try {
                stored->selectionDisplay=FeatureInternal::SpatialMeshSource::Build(
                    stored->selectionMesh,cancelled);
            }
            catch (...) {
                if(cancelled && cancelled())return {};
                stored->selectionDisplay.reset();
            }
        }
    }
    return stored;
}
