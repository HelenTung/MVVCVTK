#include "RoiArchiveTestReader.h"
#include "Support/RoiOperationDiagnostics.h"
#include <queue>
#include <deque>
#include <array>
#include <cstring>
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/RoiService.h"
#include "Geometry/RoiEvaluator.h"
#include <set>
#include <iostream>
#include <stdexcept>
#include <cmath>
#include <future>
#include <chrono>
#include <climits>
#include <random>
#include <fstream>
#include <thread>
#include <atomic>

int RunRoiTransformTests();

namespace {
void Require(bool value,const char* message) {if (!value) throw std::runtime_error(message);}
struct Fixture {
    DataGraphStore store;RoiService service{store};GridGeometry3D grid;
    DataRevisionRef source{store.CreateDataEntityId(),1};
    explicit Fixture(std::array<double,9> direction={1,0,0,0,1,0,0,0,1}) {
        grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,2,3};
        grid.direction=direction;
        DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::UInt8,1,std::make_shared<const std::vector<std::uint8_t>>(729,10))}};
        Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"source fixture failed");
    }
    Fixture(GridGeometry3D geometry,std::vector<std::uint8_t> values,DataBytes mask={}):grid(std::move(geometry)) {
        DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},
            std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::UInt8,1,
                std::make_shared<const std::vector<std::uint8_t>>(std::move(values)),std::move(mask))}};
        Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"source fixture failed");
    }
    RoiDescriptor Create(std::vector<RoiVoxel> voxels,std::string name="A") {
        RoiNode node;node.primitive.shape=RoiShape::VoxelSet;node.primitive.voxels=MakeRoiVoxelFixture(voxels);
        RoiRequest request;request.definition={source,{node}};request.metadata.name=std::move(name);const auto result=service.SetRoi(request);
        Require(result.error==RoiError::None && result.roi,"ROI fixture failed");return *result.roi;
    }
    RoiReadSnapshot Read(const RoiDescriptor& roi) {auto read=RoiEvaluator::GetRoi(store.GetDataGraph(),roi.revision,roi.definition.source);Require(read.error==RoiError::None && read.roi,"ROI read failed");return read.roi;}
    std::size_t Count(const RoiDescriptor& roi) {auto read=Read(roi);RoiMaskRequest r;r.region={{0,0,0},{std::size_t(grid.dimensions[0]),std::size_t(grid.dimensions[1]),std::size_t(grid.dimensions[2])}};const auto mask=read->GetMaskChunk(r);Require(mask.error==RoiError::None,"mask read failed");std::size_t count=0;for (auto v:mask.values) count+=v;return count;}
    RoiOperationRequest Operation(const RoiDescriptor& target,RoiOperationParams params) {RoiOperationRequest r;r.source=source;r.target=target.revision;r.params=std::move(params);return r;}
};
void Morphology() {
    Fixture f;auto a=f.Create({{{4,4,4},1}});
    auto request=f.Operation(a,RoiMorphologyParams{RoiMorphologyOperation::Dilate,2,RoiRadiusUnit::Millimetres});request.output=RoiOutputMode::CreateNew;
    const auto before=f.store.GetDataGraph().commitId;auto grown=f.service.SetOperation(request);
    Require(grown.error==RoiError::None && grown.rois.size()==1 && f.Count(grown.rois[0])==7,"physical sphere neighbourhood must contain 5 X and 2 Y neighbours");
    Require(f.store.GetDataGraph().commitId==before+1 && f.Count(a)==1,"morphology did not publish atomically or changed its input");
    request.params=RoiMorphologyParams{RoiMorphologyOperation::Close,2,RoiRadiusUnit::Millimetres};
    auto closed=f.service.SetOperation(request);Require(closed.error==RoiError::None && f.Count(closed.rois[0])==1,"closing a singleton changed its discrete support");
    auto boundary=f.Create({{{0,0,0},1}},"edge");request=f.Operation(boundary,RoiMorphologyParams{RoiMorphologyOperation::Close,1,RoiRadiusUnit::Voxels});
    closed=f.service.SetOperation(request);Require(closed.error==RoiError::None && f.Count(closed.rois[0])==1,"closing clipped its intermediate halo at the source boundary");
    request=f.Operation(a,RoiMorphologyParams{RoiMorphologyOperation::Dilate,2,RoiRadiusUnit::Millimetres});request.getCancelled=[] {return true;};
    const auto cancelledBefore=f.store.GetDataGraph().commitId;Require(f.service.SetOperation(request).error==RoiError::Cancelled && f.store.GetDataGraph().commitId==cancelledBefore,"cancelled morphology published partial output");
}
void ComponentsAndHoles() {
    Fixture f;auto a=f.Create({{{1,1,1},1},{{2,1,1},1},{{3,1,1},1},{{7,7,7},1}});
    RoiComponentParams split;split.operation=RoiComponentOperation::Split;
    const auto before=f.store.GetDataGraph().commitId;auto result=f.service.SetOperation(f.Operation(a,split));
    Require(result.error==RoiError::None && result.rois.size()==2 && f.store.GetDataGraph().commitId==before+1,"split was not one complete batch");
    Require(f.Count(result.rois[0])==3 && f.Count(result.rois[1])==1 && f.Count(a)==4,"split counts or input retention are wrong");
    Require(result.rois[0].definition.nodes[0].primitive.voxels==result.rois[1].definition.nodes[0].primitive.voxels,"split copied its shared label support");
    RoiComponentParams clean;clean.minimumVolume=12;
    result=f.service.SetOperation(f.Operation(a,clean));Require(result.error==RoiError::None && f.Count(result.rois[0])==3,"component cleaning did not use global mm^3 volume");
    std::vector<RoiVoxel> shell;for (int z=2;z<=6;++z) for (int y=2;y<=6;++y) for (int x=2;x<=6;++x) if (x!=4 || y!=4 || z!=4) shell.push_back({{x,y,z},1});
    auto hollow=f.Create(shell,"hollow");RoiComponentParams fill;fill.operation=RoiComponentOperation::FillHoles;
    result=f.service.SetOperation(f.Operation(hollow,fill));Require(result.error==RoiError::None && f.Count(result.rois[0])==125,"closed cavity was not filled");
    shell.erase(std::remove_if(shell.begin(),shell.end(),[](const auto& v){return v.index[1]==4 && v.index[2]==4 && v.index[0]<4;}),shell.end());
    auto open=f.Create(shell,"open");result=f.service.SetOperation(f.Operation(open,fill));Require(result.error==RoiError::None && f.Count(result.rois[0])==shell.size(),"background connected to the exterior was filled");
}
void LocalConflictAndHistory() {
    Fixture f;auto a=f.Create({{{4,4,4},1}}),b=f.Create({{{1,1,1},1}},"B");
    RoiRequest rename;rename.action=RoiAction::SetMetadata;rename.expectedRoi=b.revision;rename.metadata.name="renamed B";
    Require(f.service.SetRoi(rename).error==RoiError::None,"rename failed");auto request=f.Operation(a,RoiClearParams{});
    auto cleared=f.service.SetOperation(request);Require(cleared.error==RoiError::None && cleared.rois[0].revision.entityId==a.revision.entityId && f.Count(cleared.rois[0])==0,"an unrelated rename blocked a local ROI update");
    const auto before=f.store.GetDataGraph().commitId;Require(f.service.SetOperation(request).error==RoiError::RevisionConflict && f.store.GetDataGraph().commitId==before,"stale target overwrote a newer ROI");
    auto pinned=f.Read(a);RoiRequest remove;remove.action=RoiAction::Remove;remove.expectedRoi=cleared.rois[0].revision;
    Require(f.service.SetRoi(remove).error==RoiError::None && pinned->GetContains({4,8,12}) && !RoiService::GetDescriptor(f.store.GetDataGraph(),a.revision),"catalog deletion destroyed an existing immutable read view");
}
void ShapesAndTriangles() {
    Fixture f;RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.depth={11,13};
    contour.contours={{{1,2},{7,2},{7,14},{4,14},{4,8},{1,8}}};
    auto read=RoiEvaluator::GetPreview(f.store.GetDataGraph(),{f.source,{{RoiNodeKind::Primitive,contour}}});
    Require(read.roi && read.roi->GetContains({6,12,12}) && !read.roi->GetContains({2,12,12}) && !read.roi->GetContains({6,12,14}),"concave contour or finite depth was reduced to a box");
    RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={4,8,12};sphere.radius=.6;
    read=RoiEvaluator::GetPreview(f.store.GetDataGraph(),{f.source,{{RoiNodeKind::Primitive,sphere}}});
    const std::array<std::array<double,3>,3> triangle{{{1,2,12},{7,2,12},{4,14,12}}};
    for (const auto& point:triangle) Require(!read.roi->GetContains(point),"triangle fixture has an interior vertex");
    const auto selection=read.roi->GetTriangleSelection(triangle);Require(selection.error==RoiError::None && !selection.triangles.empty() && selection.boundaryTolerance<=.15,"ROI wholly inside a triangle was missed");
    for (const auto& piece:selection.triangles) for (const auto& point:piece) Require(std::abs(point[2]-12)<1e-12,"ROI selection displaced the measurement surface");
}
void Archive() {
    Fixture f;auto a=f.Create({{{2,3,4},1},{{6,7,8},2}});auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{a.revision,"ct"}});
    Require(archive.error==RoiError::None&&archive.reader&&archive.reader->GetMetadata().voxels.size()==1
        &&!archive.reader->GetMetadata().rois[0].nodes[0].primitive.voxels,"sparse archive retained a process pointer or lost its data");
    Fixture other;auto restored=other.service.LoadArchiveReader(*archive.reader,{{"ct",other.source}});
    Require(restored.error==RoiError::None&&restored.rois.size()==1&&other.Count(restored.rois[0])==2,"sparse archive did not restore exact membership");
    const DataRevisionRef labels{f.store.CreateDataEntityId(),1};auto values=std::make_shared<std::vector<std::uint64_t>>(729,0);(*values)[364]=0x100000001ULL;
    DataTransaction tx;tx.outputs={{labels.entityId,0,DataTypes::labelMap3D,{},std::make_shared<const LabelMap3DPayload>(f.grid,std::shared_ptr<const std::vector<std::uint64_t>>(values))}};Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"wide labels failed");
    RoiPrimitive primitive;primitive.shape=RoiShape::MaskReference;primitive.mask=labels;primitive.labels={0x100000001ULL};RoiRequest request;request.metadata.name="wide";request.definition={f.source,{{RoiNodeKind::Primitive,primitive}}};auto made=f.service.SetRoi(request);
    archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{made.roi->revision,"ct"}});RoiArchiveChunkRequest chunk;chunk.elementOffset=364;chunk.chunkElements=1;
    Require(archive.reader&&archive.reader->GetMaskChunk(chunk).values==std::vector<std::uint64_t>{0x100000001ULL},"archive truncated a 64-bit label");
    restored=other.service.LoadArchiveReader(*archive.reader,{{"ct",other.source}});
    Require(restored.rois.size()==1&&other.Count(restored.rois[0])==1,"restored wide label selector changed its membership");
}
void ArchiveBundleAndTransform() {
    Fixture f;auto input=f.Create({{{1,1,1},1},{{6,6,6},1}},std::string(256,'A'));RoiComponentParams split;split.operation=RoiComponentOperation::Split;
    const auto parts=f.service.SetOperation(f.Operation(input,split));Require(parts.error==RoiError::None && parts.rois.size()==2,"long-name split failed");
    std::vector<RoiArchiveSelection> selection;for(const auto& roi:parts.rois){Require(roi.metadata.name.size()<=256,"split name exceeds the metadata limit");selection.push_back({roi.revision,"ct"});}
    const auto saved=RoiService::GetArchiveReader(f.store.GetDataGraph(),selection);
    Require(saved.reader && saved.reader->GetMetadata().voxels.size()==1 && saved.reader->GetMetadata().rois.size()==2,"bundle duplicated a shared split payload");
    Fixture target;const auto before=target.store.GetDataGraph().commitId;
    const auto restored=target.service.LoadArchiveReader(*saved.reader,{{"ct",target.source}});
    Require(restored.error==RoiError::None && restored.rois.size()==2 && restored.revisionMapping.size()==2 && target.store.GetDataGraph().commitId==before+1,"bundle restore was not one atomic mapping transaction");
    Require(target.Count(restored.rois[0])==1 && target.Count(restored.rois[1])==1 && restored.rois[0].definition.nodes[0].primitive.voxels==restored.rois[1].definition.nodes[0].primitive.voxels,"bundle restore lost shared membership");
    RoiArchiveTestReader bad(saved.reader);bad.metadata.rois.back().voxels[0].sharedPayload=1234;const auto stable=target.store.GetDataGraph().commitId;
    Require(target.service.LoadArchiveReader(bad,{{"ct",target.source}}).error!=RoiError::None && target.store.GetDataGraph().commitId==stable,"invalid bundle published a partial batch");
    RoiPrimitive sphere;sphere.shape=RoiShape::Sphere;sphere.origin={4,8,12};sphere.radius=.6;RoiRequest create;create.metadata.name="sphere";create.definition={f.source,{{RoiNodeKind::Primitive,sphere}}};const auto roi=f.service.SetRoi(create);
    RoiTransformParams transform;transform.sourceToTarget[3]=1.1;auto request=f.Operation(*roi.roi,transform);request.output=RoiOutputMode::CreateNew;
    const auto moved=f.service.SetOperation(request);Require(moved.error==RoiError::None && f.Read(moved.rois[0])->GetContains({5.1,8,12}) && !f.Read(moved.rois[0])->GetContains({4,8,12}),"analytic transform silently rasterized a sub-voxel sphere");
    request=f.Operation(input,transform);const auto noResample=f.store.GetDataGraph().commitId;Require(f.service.SetOperation(request).error==RoiError::UnsupportedRoi && f.store.GetDataGraph().commitId==noResample,"voxel transform did not require an explicit precision choice");
    const auto original=f.Operation(input,RoiClearParams{});const auto prepared=RoiService::GetOperation(f.store.GetDataGraph(),original);auto changed=f.Operation(input,RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels});
    Require(f.service.SetOperationCommit(changed,prepared,FeatureInternal::ComputeRoiPreparedSignature(original,prepared)).error==RoiError::InvalidRequest,"prepared output was submitted with different operation parameters");
    const auto emptyCommit=f.store.GetDataGraph().commitId;
    Require(f.service.SetOperationCommit(changed,prepared,std::string{}).error==RoiError::InvalidRequest && f.store.GetDataGraph().commitId==emptyCommit,"missing prepared evidence was accepted");
    transform.rasterize=true;request.params=transform;request.output=RoiOutputMode::CreateNew;Require(f.service.SetOperation(request).error==RoiError::None,"explicit voxel resampling failed");
    auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{moved.rois[0].revision,"ct"}});Require(archive.reader && archive.reader->GetMetadata().rois[0].provenance.operationId=="transform-analytic" && !archive.reader->GetMetadata().rois[0].provenance.canonicalParameters.empty(),"archive operation provenance or parameters were lost");
}

void MeshAndProjection(){
    Fixture f;std::vector<double> points;std::vector<std::uint64_t> triangles;
    const auto cube=[&](double low,double high){const auto base=points.size()/3;for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){points.push_back(x?high:low);points.push_back((y?high:low)*2);points.push_back((z?high:low)*3);}for(auto vertex:std::vector<std::uint64_t>{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5})triangles.push_back(base+vertex);};
    cube(1.5,6.5);cube(3.5,4.5);const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};DataTransaction tx;tx.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)});Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"mesh ROI fixture failed");
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;RoiMeshParams params;params.mesh=mesh;request.params=params;
    const auto made=f.service.SetOperation(request);Require(made.error==RoiError::None && f.Count(made.rois[0])==124 && !f.Read(made.rois[0])->GetContains({4,8,12}),"nested closed shells lost their cavity");
    const DataRevisionRef open{f.store.CreateDataEntityId(),1};triangles.resize(3);tx={};tx.outputs.push_back({open.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)});Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"open mesh fixture failed");params.mesh=open;request.params=params;const auto before=f.store.GetDataGraph().commitId;Require(f.service.SetOperation(request).error==RoiError::InvalidGeometry && f.store.GetDataGraph().commitId==before,"open surface was accepted as interior");
    params.mode=RoiMeshMode::Layer;params.inward=1;params.outward=1;request.params=params;Require(f.service.SetOperation(request).error==RoiError::None,"symmetric layer rejected an open surface");
    const DataRevisionRef scaledMesh{f.store.CreateDataEntityId(),1};tx={};tx.outputs.push_back({scaledMesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(std::vector<double>{0,0,4,10,0,4,0,10,4},std::vector<std::uint64_t>{0,1,2})});Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"scaled layer fixture failed");
    params={};params.mesh=scaledMesh;params.mode=RoiMeshMode::Layer;params.meshToSource[0]=2;params.meshToSource[5]=2;params.meshToSource[10]=3;params.outward=1.5;request.params=params;
    const auto layer=f.service.SetOperation(request);Require(layer.error==RoiError::None && f.Read(layer.rois[0])->GetContains({4,8,12}) && !f.Read(layer.rois[0])->GetContains({4,8,9}),"layer distance used mesh coordinates or nearest vertices");
    params.outward=4;request.params=params;const auto thick=f.service.SetOperation(request);Require(thick.error==RoiError::None && f.Read(thick.rois[0])->GetContains({4,8,9}),"thickness-only change reused an obsolete selection");
    params.outward=1.5;params.meshToSource[11]=3;request.params=params;const auto shifted=f.service.SetOperation(request);Require(shifted.error==RoiError::None && f.Read(shifted.rois[0])->GetContains({4,8,15}) && !f.Read(shifted.rois[0])->GetContains({4,8,12}),"mesh transform did not invalidate the spatial index");
    RoiPrimitive projected;projected.shape=RoiShape::ProjectedContour;projected.contours={{{-1,-1},{1,-1},{0,1}}};projected.depth={1,10};projected.viewToClip={};Require(RoiEvaluator::GetPreview(f.store.GetDataGraph(),{f.source,{{RoiNodeKind::Primitive,projected}}}).error==RoiError::InvalidGeometry,"singular frozen projection was accepted");
    RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.contours={{{0,0},{1,1},{2,2}}};Require(RoiEvaluator::GetPreview(f.store.GetDataGraph(),{f.source,{{RoiNodeKind::Primitive,contour}}}).error==RoiError::InvalidGeometry,"collinear contour was accepted");
}

void MeshIndexConcurrentFirstGet(){
    // Two legitimate workers must be able to build the first ROI mesh index
    // for the same immutable mesh payload without racing the source-only impl.
    Fixture f;std::vector<double> points;std::vector<std::uint64_t> triangles;
    const auto cube=[&](double low,double high){const auto base=points.size()/3;for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){points.push_back(x?high:low);points.push_back((y?high:low)*2);points.push_back((z?high:low)*3);}for(auto vertex:std::vector<std::uint64_t>{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5})triangles.push_back(base+vertex);};
    cube(1.5,6.5);cube(3.5,4.5);
    const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)});
    Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"concurrent mesh index fixture failed");
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;
    RoiMeshParams params;params.mesh=mesh;request.params=params;
    const auto graph=f.store.GetDataGraph();
    std::atomic<int> ready{0};
    std::array<RoiOperationResult,2> results;
    const auto run=[&](int index){
        ready.fetch_add(1,std::memory_order_acq_rel);
        while(ready.load(std::memory_order_acquire)<2)std::this_thread::yield();
        results[std::size_t(index)]=RoiService::GetOperation(graph,request);
    };
    std::thread first(run,0);std::thread second(run,1);
    first.join();second.join();
    Require(results[0].error==RoiError::None && results[1].error==RoiError::None
        && results[0].rois.size()==1 && results[1].rois.size()==1
        && results[0].rois.front().definition.nodes.size()==results[1].rois.front().definition.nodes.size(),
        "concurrent first mesh index build changed the operation result");
}
void MeshIndexReleasedWithScope(){
    // 带生命周期作用域的网格进入 ROI 索引缓存后，释放作用域必须立即清空该槽，
    // 不需要再触发 4 次新 ROI 运算把该网格 LRU 淘汰。
    Fixture f;std::vector<double> points;std::vector<std::uint64_t> triangles;
    const auto cube=[&](double low,double high){const auto base=points.size()/3;for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){points.push_back(x?high:low);points.push_back((y?high:low)*2);points.push_back((z?high:low)*3);}for(auto vertex:std::vector<std::uint64_t>{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5})triangles.push_back(base+vertex);};
    cube(1.5,6.5);
    const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
    const DataEntityId scope=f.store.CreateDataEntityId();
    DataTransaction tx;tx.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},
        std::make_shared<const SurfaceMeshPayload>(points,triangles),std::nullopt,scope});
    // 左值事务会保留 payload 强引用并正常阻挡退役探针；这里交出版本事务所有权。
    Require(f.store.SetDataCommit(std::move(tx)).status==DataCommitStatus::Succeeded,"scoped mesh index fixture failed");
    Require(RoiOperationDiagnostics::GetMeshIndexCacheCount()==0,"mesh index cache was not empty before the scoped operation");
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;
    RoiMeshParams params;params.mesh=mesh;request.params=params;
    const auto made=RoiService::GetOperation(f.store.GetDataGraph(),request);
    Require(made.error==RoiError::None && made.rois.size()==1,"scoped mesh ROI operation failed");
    Require(RoiOperationDiagnostics::GetMeshIndexCacheCount()==1,"ROI mesh index was not cached for the scoped mesh");
    Require(f.store.ReleaseData(scope).outcome==DataReleaseOutcome::Released,"scoped mesh release was rejected");
    Require(RoiOperationDiagnostics::GetMeshIndexCacheCount()==0,"released scope left the ROI mesh index cached");
}
void PrecisionAndLimits(){
    Fixture f;RoiPrimitive ellipse;ellipse.shape=RoiShape::EllipticCylinder;ellipse.localToSource={.03,0,0,4.2,0,.05,0,8.3,0,0,1,12,0,0,0,1};ellipse.depth={-.1,.1};
    auto read=RoiEvaluator::GetPreview(f.store.GetDataGraph(),{f.source,{{RoiNodeKind::Primitive,ellipse}}});Require(read.roi && read.roi->GetContains({4.2,8.3,12}) && !read.roi->GetContains({4.24,8.3,12}),"finite ellipse predicate is invalid");
    const std::array<std::array<double,3>,3> triangle{{{1,2,12},{7,2,12},{4,14,12}}};const auto pieces=read.roi->GetTriangleSelection(triangle);
    Require(pieces.error==RoiError::None && !pieces.triangles.empty() && pieces.boundaryTolerance<=.03/4,"sub-voxel ellipse wholly inside a triangle was missed");
    double area=0;for(const auto& piece:pieces.triangles){const auto& a=piece[0];const auto& b=piece[1];const auto& c=piece[2];area+=std::abs((b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]))*.5;}
    Require(area>.003 && area<.0065,"triangle sampling counted both sides of a shared sub-cell face");
    auto a=f.Create({{{4,4,4},1}});auto request=f.Operation(a,RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels});request.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,-1,RoiRadiusUnit::Voxels};const auto before=f.store.GetDataGraph().commitId;
    Require(f.service.SetOperation(request).error==RoiError::InvalidRequest && f.store.GetDataGraph().commitId==before,"invalid morphology changed the original ROI");
    request.params=RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels};request.deadline=std::chrono::steady_clock::now();Require(f.service.SetOperation(request).error==RoiError::DeadlineExceeded,"expired ROI deadline was ignored");
    RoiThresholdParams grow;grow.mode=RoiThresholdMode::SeedGrow;grow.range={10,10};request=f.Operation(a,grow);Require(f.service.SetOperation(request).error==RoiError::InvalidRequest,"missing seed became a whole threshold domain");
    grow.seeds={{4,8,12}};request.params=grow;const auto grown=f.service.SetOperation(request);Require(grown.error==RoiError::None && f.Count(grown.rois[0])==1,"seed growth escaped its fixed permitted ROI");
    RoiMaskRequest block;block.region={{0,0,0},{9,9,9}};block.chunkBytes=3;Require(f.Read(a)->GetBlockClassification(block).classification==RoiBlockClassification::Boundary,"block classification lost mixed membership across chunks");block.getCancelled=[](){return true;};Require(f.Read(a)->GetBlockClassification(block).classification==RoiBlockClassification::Unavailable,"cancelled block was classified as an empty ROI");
}

void ProcessingRegression(){
    Fixture f;
    RoiComponentParams split;split.operation=RoiComponentOperation::Split;
    auto ordered=f.Create({{{2,1,1},1},{{1,7,7},1},{{2,7,7},1}});
    auto parts=f.service.SetOperation(f.Operation(ordered,split));
    Require(parts.error==RoiError::None && parts.componentVoxelCounts==std::vector<std::size_t>{2,1}
        && f.Read(parts.rois.front())->GetContains({1,14,21}),"compressed components changed lexicographic label order");
    auto diagonal=f.Create({{{1,1,1},1},{{2,2,2},1}});
    parts=f.service.SetOperation(f.Operation(diagonal,split));Require(parts.rois.size()==2,"face connectivity joined diagonal voxels");
    split.connectivity=RoiConnectivity::Full;parts=f.service.SetOperation(f.Operation(diagonal,split));
    Require(parts.error==RoiError::None && parts.componentVoxelCounts==std::vector<std::size_t>{2},"full connectivity separated corner neighbours");

    // 独立的离散集合真值，包含空洞与源边界；开闭仅在最终输出裁回有效域。
    using Cell=std::array<int,3>;std::set<Cell> input;std::vector<RoiVoxel> voxels;
    for(int z=2;z<=6;++z)for(int y=2;y<=6;++y)for(int x=2;x<=6;++x)if(Cell{x,y,z}!=Cell{3,3,3} && Cell{x,y,z}!=Cell{5,4,4})input.insert({x,y,z});
    input.insert({0,0,0});for(const auto& cell:input)voxels.push_back({cell,1});const auto original=f.Create(std::move(voxels));
    std::vector<Cell> kernel{{0,0,0},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    const auto reference=[&](const std::set<Cell>& cells,bool dilate){std::set<Cell> result;
        for(const auto& cell:cells){bool kept=true;for(const auto& offset:kernel){Cell point{cell[0]+offset[0],cell[1]+offset[1],cell[2]+offset[2]};
            if(dilate)result.insert(point);else if(!cells.count(point))kept=false;}if(!dilate && kept)result.insert(cell);}return result;};
    for(const auto operation:{RoiMorphologyOperation::Dilate,RoiMorphologyOperation::Erode,RoiMorphologyOperation::Open,RoiMorphologyOperation::Close}){
        auto expected=reference(input,operation==RoiMorphologyOperation::Dilate || operation==RoiMorphologyOperation::Close);
        if(operation==RoiMorphologyOperation::Open || operation==RoiMorphologyOperation::Close)expected=reference(expected,operation==RoiMorphologyOperation::Open);
        auto request=f.Operation(original,RoiMorphologyParams{operation,1,RoiRadiusUnit::Voxels});request.output=RoiOutputMode::CreateNew;
        const auto result=f.service.SetOperation(request);Require(result.error==RoiError::None && result.rois.size()==1,"interval morphology failed");
        const auto query=f.Read(result.rois.front())->GetQuery();Require(query.query!=nullptr,"morphology query unavailable");
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)
            Require(query.query->GetContains({double(x),double(y*2),double(z*3)})==bool(expected.count({x,y,z})),"interval morphology differs from discrete neighbourhood truth");
    }
    Fixture skewed({1,.2,0,0,1,.3,0,0,1});std::vector<RoiVoxel> skewedInput;for(const auto& cell:input)skewedInput.push_back({cell,1});
    const auto skewedRoi=skewed.Create(std::move(skewedInput));kernel.clear();
    const auto physical=[&](Cell index){std::array<double,3> p{};for(int r=0;r<3;++r)for(int a=0;a<3;++a)p[r]+=skewed.grid.direction[r*3+a]*skewed.grid.spacing[a]*index[a];return p;};
    // 3 mm 半径的独立逐偏移真值；此网格逆矩阵给出的各轴包围范围均小于 4。
    for(int z=-4;z<=4;++z)for(int y=-4;y<=4;++y)for(int x=-4;x<=4;++x){const auto p=physical({x,y,z});if(std::hypot(p[0],p[1],p[2])<=3)kernel.push_back({x,y,z});}
    for(const auto operation:{RoiMorphologyOperation::Dilate,RoiMorphologyOperation::Erode,RoiMorphologyOperation::Open,RoiMorphologyOperation::Close}) {
        auto expected=reference(input,operation==RoiMorphologyOperation::Dilate||operation==RoiMorphologyOperation::Close);
        if(operation==RoiMorphologyOperation::Open||operation==RoiMorphologyOperation::Close)expected=reference(expected,operation==RoiMorphologyOperation::Open);
        auto request=skewed.Operation(skewedRoi,RoiMorphologyParams{operation,3,RoiRadiusUnit::Millimetres});request.output=RoiOutputMode::CreateNew;
        const auto result=skewed.service.SetOperation(request);Require(result.error==RoiError::None&&!result.rois.empty(),"physical interval kernel failed");
        const auto query=skewed.Read(result.rois.front())->GetQuery();
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)
            Require(query.query->GetContains(physical({x,y,z}))==bool(expected.count({x,y,z})),"compressed physical kernel changed shear or radius inclusion");
    }

    const DataRevisionRef gray{f.store.CreateDataEntityId(),1};std::vector<float> values(729,10);
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)values[4+9*(y+9*z)]=0;
    values[7+9*(7+9*7)]=std::numeric_limits<float>::quiet_NaN();
    auto bytes=std::make_shared<std::vector<std::uint8_t>>(values.size()*sizeof(float));std::memcpy(bytes->data(),values.data(),bytes->size());
    DataTransaction transaction;transaction.outputs={{gray.entityId,0,DataTypes::imageGrid3D,{},
        std::make_shared<const ImageGrid3DPayload>(f.grid,ImageValueType::Float32,1,bytes)}};
    Require(f.store.SetDataCommit(transaction).status==DataCommitStatus::Succeeded,"gray growth fixture failed");
    RoiOperationRequest grow;grow.source=gray;grow.output=RoiOutputMode::CreateNew;RoiThresholdParams parameters;parameters.mode=RoiThresholdMode::SeedGrow;parameters.range={10,10};parameters.seeds={{1,2,3},{1,2,3}};grow.params=parameters;
    const auto before=f.store.GetDataGraph().commitId;
    Require(f.service.SetOperation(grow).error==RoiError::InvalidGeometry && f.store.GetDataGraph().commitId==before,"unreachable invalid gray no longer rejects the permitted domain");
    auto mask=std::make_shared<std::vector<std::uint8_t>>(729,1);(*mask)[7+9*(7+9*7)]=0;
    transaction.outputs={{gray.entityId,1,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(f.grid,ImageValueType::Float32,1,bytes,mask)}};
    Require(f.store.SetDataCommit(transaction).status==DataCommitStatus::Succeeded,"masked growth fixture failed");grow.source.generation=2;
    const auto grown=f.service.SetOperation(grow);Require(grown.error==RoiError::None && f.Count(grown.rois.front())==4*9*9,"frontier growth crossed a gray barrier or duplicated seeds");
    parameters.seeds={{7,14,21}};grow.params=parameters;Require(f.service.SetOperation(grow).error==RoiError::InvalidRequest,"invalid source-mask seed was accepted");

    std::weak_ptr<const void> meshStorage;std::weak_ptr<const DataRevision> meshRevision;
    {Fixture owner;const DataRevisionRef mesh{owner.store.CreateDataEntityId(),1};
        auto payload=std::make_shared<const SurfaceMeshPayload>(std::vector<double>{1,2,12,7,2,12,4,14,12},std::vector<std::uint64_t>{0,1,2});
        meshStorage=payload->GetDataResources().front();DataTransaction data;data.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},payload}};
        Require(owner.store.SetDataCommit(data).status==DataCommitStatus::Succeeded,"mesh lifetime fixture failed");meshRevision=owner.store.GetDataGraph().view->GetData(mesh);
        RoiOperationRequest request;request.source=owner.source;request.output=RoiOutputMode::CreateNew;RoiMeshParams selection;selection.mesh=mesh;selection.mode=RoiMeshMode::Layer;selection.outward=.5;request.params=selection;
        const auto first=owner.service.SetOperation(request),second=owner.service.SetOperation(request);
        Require(first.error==RoiError::None && second.error==RoiError::None && owner.Count(first.rois.front())==owner.Count(second.rois.front()) && owner.Count(first.rois.front())>0,"repeated mesh selection changed membership");
    }
    Require(meshStorage.expired() && meshRevision.expired(),"ROI index cache retained mesh data after its graph owner was destroyed");
}

void Compressed() {
    std::vector<RoiVoxelRun> owned{{{0,0,0},31,3},{{0,1,0},31,4}};const auto* address=owned.data();RoiVoxelSet adopted(std::move(owned));
    Require(adopted.GetRuns().data()==address&&adopted.GetVoxelCount()==64,"ordered runs were copied instead of adopted");
    for(std::size_t width:{1,3,17}){
        RoiVoxelBuilder builder;
        std::vector<RoiVoxel> batch;for(int x=31;x>=0;--x){batch.push_back({{x,2,3},5});if(batch.size()==width){builder.AppendVoxels(batch);batch.clear();}}
        if(!batch.empty())builder.AppendVoxels(batch);const auto compressed=builder.Finish();
        Require(compressed->GetRuns().size()==1&&compressed->GetVoxelCount()==32&&compressed->GetLabel({17,2,3})==5,"voxel input blocks changed compression or membership");
    }
    RoiVoxelBuilder failed;failed.AppendRuns({{{0,0,0},2,1}});bool duplicate=false,unpublished=false;
    try{failed.AppendRuns({{{2,0,0},4,1}});}catch(const std::invalid_argument&){duplicate=true;}
    try{failed.Finish();}catch(const std::logic_error&){unpublished=true;}
    Require(duplicate&&unpublished,"failed incremental candidate remained publishable");
    // 十亿成员由一条区间表示；仅取末尾三项，不物化完整体素向量。
    RoiVoxelSet large(std::vector<RoiVoxelRun>{{{0,1,2},999999999,7}});
    Require(large.GetRuns().size()==1&&large.GetVoxelCount()==1000000000,"dense ROI lost compressed storage");
    const auto tail=large.GetVoxelChunk(999999997,3);
    Require(tail.size()==3&&tail[0].index==std::array<int,3>{999999997,1,2}&&tail[2].index[0]==999999999
        &&large.GetLabel({999999999,1,2})==7&&large.GetLabel({1000000000,1,2})==0,"compressed chunk or label boundary changed");
    RoiVoxelSet small(std::vector<RoiVoxelRun>{{{-3,2,1},3,4},{{2,0,0},4,9},{{4,2,1},5,4}});
    Require(small.GetRuns().size()==2&&small.GetVoxelCount()==12,"adjacent runs were not coalesced");
    const auto read=[&]{return small.GetVoxelChunk(2,3);};
    auto first=std::async(std::launch::async,read),second=std::async(std::launch::async,read);
    const auto chunkA=first.get(),chunkB=second.get();Require(chunkA.size()==3&&chunkB.size()==3
        &&chunkA.front().index==chunkB.front().index&&small.GetRuns().size()==2,"concurrent bounded reads changed compressed payload");
    bool rejected=false;try{RoiVoxelSet invalid(std::vector<RoiVoxelRun>{{{0,0,0},3,1},{{3,0,0},4,2}});}catch(const std::invalid_argument&){rejected=true;}
    Require(rejected,"overlapping labels were accepted");
    Fixture f;RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=RoiThresholdParams{RoiThresholdMode::Threshold,{10,10}};
    const auto result=f.service.SetOperation(request);
    Require(result.error==RoiError::None&&result.rois.size()==1&&f.Count(result.rois.front())==729,"dense threshold publication changed membership");
    const auto payload=result.rois.front().definition.nodes.front().primitive.voxels;
    Require(payload&&payload->GetRuns().size()==81&&payload->GetVoxelCount()==729,"operation output expanded row intervals");
    const auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{result.rois.front().revision,"dense"}});
    Require(archive.error==RoiError::None&&archive.reader&&archive.reader->GetVoxelPayloadCount(0)==81,"compressed archive count failed");
    RoiArchiveChunkRequest chunk;chunk.chunkElements=7;std::size_t count=0;
    do {const auto page=archive.reader->GetVoxelPayloadChunk(chunk);Require(page.error==RoiError::None,"compressed archive chunk failed");
        for(const auto& run:page.runs)count+=std::size_t(std::int64_t(run.last)-run.first[0]+1);chunk.elementOffset=page.nextOffset;if(page.isComplete)break;}while(true);
    Require(count==729&&payload->GetRuns().size()==81,"archive paging lost members or changed compressed storage");
    std::cout<<"ROI compressed: members="<<large.GetVoxelCount()<<" runs="<<large.GetRuns().size()<<" publishedMembers=729 publishedRuns="<<payload->GetRuns().size()<<'\n';
}
void Islands() {
    // 分散到不同的行并打乱 X 顺序，独立核对编号；耗时只作同条件比较，不设机器相关门限。
    for(const int count:{4000,8000,16000}) {
        GridGeometry3D grid;grid.extent={0,2,0,count*2-1,0,0};grid.dimensions={3,count*2,1};
        Fixture f(grid,std::vector<std::uint8_t>(std::size_t(count)*6,10));
        std::vector<RoiVoxel> voxels;std::vector<std::array<int,3>> ordered;
        for(int i=0;i<count;++i){const std::array<int,3> point{(count-i)%3,i*2,0};voxels.push_back({point,1});ordered.push_back(point);}
        std::sort(ordered.begin(),ordered.end());const auto input=f.Create(std::move(voxels));
        RoiComponentParams params;params.operation=RoiComponentOperation::RemoveSmall;
        auto request=f.Operation(input,params);request.output=RoiOutputMode::CreateNew;
        const auto start=std::chrono::steady_clock::now();
        const auto result=RoiService::GetOperation(f.store.GetDataGraph(),request);
        const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        Require(result.error==RoiError::None && result.rois.size()==1 && result.componentVoxelCounts==std::vector<std::size_t>(count,1),"island membership/counts changed");
        const auto& payload=result.rois.front().definition.nodes.front().primitive.voxels;
        Require(payload && payload->GetRuns().size()==std::size_t(count),"islands lost compressed storage");
        for(int i=0;i<count;++i)Require(payload->GetLabel(ordered[i])==std::uint32_t(i+1),"island labels changed lexicographic order");
        std::cout<<"ROI islands="<<count<<" elapsedMs="<<elapsed<<std::endl;
    }
}
void ComponentSuccessors() {
    using Cell=std::array<int,3>;
    for(const auto connectivity:{RoiConnectivity::Faces,RoiConnectivity::Full})for(int pattern=0;pattern<3;++pattern) {
        std::size_t previous=0;
        for(const int count:{128,256,512}) {
            GridGeometry3D grid;grid.extent={0,count*2,0,4,0,2};grid.dimensions={count*2+1,5,3};
            if(pattern==1){grid.extent={0,2,0,count*2-1,0,0};grid.dimensions={3,count*2,1};}
            Fixture f(grid,std::vector<std::uint8_t>(std::size_t(grid.dimensions[0])*grid.dimensions[1]*grid.dimensions[2],10));std::set<Cell> input;
            for(int i=0;i<count;++i)input.insert(pattern==1?Cell{i%3,i*2,0}:Cell{i*2,0,0});
            if(pattern==2){for(int x=count/2;x<count;++x)input.insert({x,1,0});for(int i=0;i<count/4;++i)input.insert({i*3,3,2});}
            std::vector<RoiVoxel> voxels;for(const auto& cell:input)voxels.push_back({cell,1});auto remaining=input;
            std::vector<std::set<Cell>> expected;
            while(!remaining.empty()) {
                std::set<Cell> component;std::queue<Cell> queue;queue.push(*remaining.begin());remaining.erase(remaining.begin());
                while(!queue.empty()){const auto cell=queue.front();queue.pop();component.insert(cell);
                    for(int z=-1;z<=1;++z)for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){
                        if(!(x||y||z)||(connectivity==RoiConnectivity::Faces && std::abs(x)+std::abs(y)+std::abs(z)!=1))continue;
                        const Cell next{cell[0]+x,cell[1]+y,cell[2]+z};const auto found=remaining.find(next);if(found!=remaining.end()){queue.push(next);remaining.erase(found);}}}
                expected.push_back(std::move(component));
            }
            std::sort(expected.begin(),expected.end(),[](const auto& a,const auto& b){return *a.begin()<*b.begin();});
            const auto original=f.Create(voxels);RoiComponentParams params;params.operation=RoiComponentOperation::RemoveSmall;params.connectivity=connectivity;
            RoiOperationDiagnostics::Reset();const auto result=RoiService::GetOperation(f.store.GetDataGraph(),f.Operation(original,params));const auto counters=RoiOperationDiagnostics::Get();
            Require(result.error==RoiError::None && result.rois.size()==1 && result.componentVoxelCounts.size()==expected.size(),"successor components changed population");
            const auto payload=result.rois.front().definition.nodes.front().primitive.voxels;
            Require(payload && payload->GetVoxelCount()==input.size(),"successor components lost or added members");
            for(std::size_t i=0;i<expected.size();++i){Require(result.componentVoxelCounts[i]==expected[i].size(),"successor component size/order differs from BFS");
                for(const auto& cell:expected[i])Require(payload->GetLabel(cell)==std::uint32_t(i+1),"successor component membership/number differs from BFS");}
            const auto work=counters.componentComparisons+counters.componentSuccessorSteps;
            // 本组每行至多 512 个区间，8 邻行查询及 successor 跳转采用离散访问上界，独立于机器耗时。
            Require(counters.componentConsumedRuns>0 && work<256*input.size(),"component interval accesses grew beyond the logarithmic search bound");
            if(previous && pattern!=1)Require(work<=previous*3+128,"doubling islands caused quadratic interval access growth");previous=work;
        }
    }
}
void FinalClipping() {
    // 带孔洞有效域的独立集合真值：中间运算不裁剪，最后才求源域交集。
    GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};
    auto mask=std::make_shared<std::vector<std::uint8_t>>(729,1);(*mask)[4+9*(4+9*4)]=0;(*mask)[0]=0;
    Fixture f(grid,std::vector<std::uint8_t>(729,10),mask);using Cell=std::array<int,3>;std::set<Cell> input;std::vector<RoiVoxel> voxels;
    for(int z=0;z<6;++z)for(int y=0;y<6;++y)for(int x=0;x<6;++x){voxels.push_back({{x,y,z},1});if((*mask)[x+9*(y+9*z)])input.insert({x,y,z});}
    const auto original=f.Create(voxels);const std::array<Cell,7> kernel{{{0,0,0},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}};
    const auto morph=[&](const std::set<Cell>& cells,bool dilate){std::set<Cell> out;for(const auto& cell:cells){bool keep=true;for(const auto& d:kernel){const Cell at{cell[0]+d[0],cell[1]+d[1],cell[2]+d[2]};if(dilate)out.insert(at);else if(!cells.count(at))keep=false;}if(!dilate&&keep)out.insert(cell);}return out;};
    for(const auto operation:{RoiMorphologyOperation::Dilate,RoiMorphologyOperation::Erode,RoiMorphologyOperation::Open,RoiMorphologyOperation::Close}) {
        auto expected=morph(input,operation==RoiMorphologyOperation::Dilate||operation==RoiMorphologyOperation::Close);
        if(operation==RoiMorphologyOperation::Open||operation==RoiMorphologyOperation::Close)expected=morph(expected,operation==RoiMorphologyOperation::Open);
        const auto result=RoiService::GetOperation(f.store.GetDataGraph(),f.Operation(original,RoiMorphologyParams{operation,1,RoiRadiusUnit::Voxels}));
        Require(result.error==RoiError::None && result.rois.size()==1,"final masked clipping failed");const auto payload=result.rois.front().definition.nodes.front().primitive.voxels;
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)Require(bool(payload->GetLabel({x,y,z}))==(expected.count({x,y,z}) && (*mask)[x+9*(y+9*z)]),"final clipping changed morphology boundary/mask membership");
    }
    constexpr int width=131100;GridGeometry3D line;line.extent={0,width-1,0,0,0,0};line.dimensions={width,1,1};
    for(const bool masked:{false,true}) {
        auto validity=masked?std::make_shared<std::vector<std::uint8_t>>(width,1):std::shared_ptr<std::vector<std::uint8_t>>{};
        if(validity)for(const int x:{0,65535,65536,65537,width-1})(*validity)[x]=0;
        Fixture owner(line,std::vector<std::uint8_t>(width,10),validity);RoiNode node;node.primitive.shape=RoiShape::VoxelSet;
        node.primitive.voxels=std::make_shared<const RoiVoxelSet>(std::vector<RoiVoxelRun>{{{0,0,0},width-1,1}});
        RoiRequest create;create.metadata.name="final-line";create.definition={owner.source,{node}};const auto roi=owner.service.SetRoi(create);Require(roi.roi.has_value(),"line clip fixture failed");
        auto request=owner.Operation(*roi.roi,RoiMorphologyParams{RoiMorphologyOperation::Dilate,2,RoiRadiusUnit::Voxels});request.output=RoiOutputMode::CreateNew;
        RoiOperationDiagnostics::Reset();const auto result=RoiService::GetOperation(owner.store.GetDataGraph(),request);const auto stats=RoiOperationDiagnostics::Get();
        Require(result.error==RoiError::None && result.rois.size()==1,"long final interval clipping failed");const auto payload=result.rois.front().definition.nodes.front().primitive.voxels;
        for(int x=0;x<width;++x)Require(bool(payload->GetLabel({x,0,0}))==(!validity||(*validity)[x]),"mask chunk boundary changed final membership");
        if(!masked)Require(stats.clipMaskValues==0 && stats.clipRuns==1,"unmasked final crop expanded its full interval");
        else {Require(stats.clipMaskValues==width && stats.clipCheckpoints>=3,"masked clipping did not visit the complete bounded chunks");
            RoiOperationDiagnostics::Reset();const auto before=owner.store.GetDataGraph().commitId;
            request.getCancelled=[] {return RoiOperationDiagnostics::Get().clipMaskValues>0;};
            const auto cancelled=owner.service.SetOperation(request);
            Require(cancelled.error==RoiError::Cancelled && cancelled.rois.empty() && owner.store.GetDataGraph().commitId==before,"cancellation during final clipping published a partial candidate");}
    }
}
template<class T> void GrayCase(ImageValueType type,const std::vector<T>& values,std::array<double,2> range,const std::vector<bool>& expected) {
    Fixture owner;GridGeometry3D grid;grid.extent={0,int(values.size())-1,0,0,0,0};grid.dimensions={int(values.size()),1,1};
    auto bytes=std::make_shared<std::vector<std::uint8_t>>(values.size()*sizeof(T));std::memcpy(bytes->data(),values.data(),bytes->size());
    const DataRevisionRef source{owner.store.CreateDataEntityId(),1};DataTransaction transaction;transaction.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,type,1,bytes)}};
    Require(owner.store.SetDataCommit(transaction).status==DataCommitStatus::Succeeded,"typed gray fixture failed");
    RoiThresholdParams params;params.range=range;RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto threshold=RoiService::GetOperation(owner.store.GetDataGraph(),request);Require(threshold.error==RoiError::None && threshold.rois.size()==1,"typed threshold failed");
    const auto payload=threshold.rois.front().definition.nodes.front().primitive.voxels;
    for(std::size_t i=0;i<values.size();++i){Require(bool(payload->GetLabel({int(i),0,0}))==expected[i],"typed threshold rounded an original scalar");
        params.mode=RoiThresholdMode::SeedGrow;params.seeds={{{double(i),0,0}}};request.params=params;
        const auto grown=RoiService::GetOperation(owner.store.GetDataGraph(),request);
        if(!expected[i])Require(grown.error==RoiError::InvalidRequest,"seed range disagrees with integer threshold rejection");
        else {Require(grown.error==RoiError::None && grown.rois.size()==1,"valid typed seed rejected");const auto members=grown.rois.front().definition.nodes.front().primitive.voxels;
            Require(members->GetLabel({int(i),0,0})!=0,"typed seed omitted itself");for(std::size_t j=0;j<values.size();++j)Require(!members->GetLabel({int(j),0,0})||expected[j],"typed seed grew through a value rejected by threshold");}}
}
void IntegerRanges() {
    GrayCase<std::int8_t>(ImageValueType::Int8,{-2,-1,0,1,2},{-1.9,.9},{false,true,true,false,false});
    GrayCase<std::uint8_t>(ImageValueType::UInt8,{0,1,2,255},{-.9,1.1},{true,true,false,false});
    GrayCase<std::int16_t>(ImageValueType::Int16,{-32768,0,32767},{-1e20,1e20},{true,true,true});
    GrayCase<std::uint16_t>(ImageValueType::UInt16,{0,1,65535},{.1,.9},{false,false,false});
    GrayCase<std::int32_t>(ImageValueType::Int32,{INT_MIN,0,INT_MAX},{double(INT_MIN),double(INT_MAX)},{true,true,true});
    GrayCase<std::uint32_t>(ImageValueType::UInt32,{0,1,UINT32_MAX},{double(UINT32_MAX),1e20},{false,false,true});
    constexpr std::int64_t exact=9007199254740992LL;const auto low=std::numeric_limits<std::int64_t>::min(),high=std::numeric_limits<std::int64_t>::max();
    GrayCase<std::int64_t>(ImageValueType::Int64,{exact-1,exact,exact+1,exact+2},{double(exact),double(exact)},{false,true,false,false});
    GrayCase<std::int64_t>(ImageValueType::Int64,{-exact-2,-exact-1,-exact,-exact+1},{-double(exact),-double(exact)},{false,false,true,false});
    GrayCase<std::uint64_t>(ImageValueType::UInt64,{std::uint64_t(exact-1),std::uint64_t(exact),std::uint64_t(exact+1),std::uint64_t(exact+2)},{double(exact),double(exact)},{false,true,false,false});
    GrayCase<std::int64_t>(ImageValueType::Int64,{low,low+1,0,high},{-std::ldexp(1.,63),-std::ldexp(1.,63)},{true,false,false,false});
    GrayCase<std::int64_t>(ImageValueType::Int64,{low,0,high-1024,high-1023,high},{std::ldexp(1.,63)-1024,std::ldexp(1.,63)},{false,false,false,true,true});
    GrayCase<std::int64_t>(ImageValueType::Int64,{low,high},{std::ldexp(1.,63),std::ldexp(1.,63)},{false,false});
    constexpr auto maximum=std::numeric_limits<std::uint64_t>::max();
    GrayCase<std::uint64_t>(ImageValueType::UInt64,{0,maximum-2048,maximum-2047,maximum-1,maximum},{std::ldexp(1.,64)-2048,std::ldexp(1.,64)},{false,false,true,true,true});
    GrayCase<std::uint64_t>(ImageValueType::UInt64,{0,maximum},{std::ldexp(1.,64),std::ldexp(1.,64)},{false,false});
    GrayCase<float>(ImageValueType::Float32,{1,1.5f,2,2.5f,3},{1.5,2.5},{false,true,true,true,false});
    GrayCase<double>(ImageValueType::Float64,{1,1.5,2,2.5,3},{1.5,2.5},{false,true,true,true,false});
}
void IndexEndpoints() {
    for(const int low:{INT_MIN,INT_MAX-2}) {
        GridGeometry3D grid;grid.extent={low,low+2,low,low+2,low,low+2};grid.dimensions={3,3,3};
        grid.origin={-double(low),-double(low),-double(low)};Fixture f(grid,std::vector<std::uint8_t>(27,10));
        const auto center=f.Create({{{low+1,low+1,low+1},1}});
        const auto countOperation=[&](const RoiDescriptor& roi,RoiOperationParams params){auto request=f.Operation(roi,std::move(params));request.output=RoiOutputMode::CreateNew;const auto result=f.service.SetOperation(request);Require(result.error==RoiError::None && result.rois.size()==1,"legal endpoint ROI operation failed");return f.Count(result.rois.front());};
        Require(countOperation(center,RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels})==7,"endpoint dilation changed neighbourhood");
        Require(countOperation(center,RoiMorphologyParams{RoiMorphologyOperation::Erode,1,RoiRadiusUnit::Voxels})==0,"endpoint erosion changed neighbourhood");
        Require(countOperation(center,RoiMorphologyParams{RoiMorphologyOperation::Open,1,RoiRadiusUnit::Voxels})==0,"endpoint opening changed support");
        for(const int index:{low,low+2}) {
            const auto corner=f.Create({{{index,index,index},1}});
            Require(countOperation(corner,RoiMorphologyParams{RoiMorphologyOperation::Close,1,RoiRadiusUnit::Voxels})==1,"endpoint closing clipped intermediate halo");
            Require(countOperation(corner,RoiMorphologyParams{RoiMorphologyOperation::Dilate,1,RoiRadiusUnit::Voxels})==4,"endpoint dilation did not clip final support");
        }
        const auto corners=f.Create({{{low,low,low},1},{{low+2,low+2,low+2},1}});
        for(const auto connectivity:{RoiConnectivity::Faces,RoiConnectivity::Full}) {
            RoiComponentParams split;split.operation=RoiComponentOperation::Split;split.connectivity=connectivity;
            const auto result=f.service.SetOperation(f.Operation(corners,split));
            Require(result.error==RoiError::None && result.componentVoxelCounts==std::vector<std::size_t>{1,1}
                && f.Read(result.rois.front())->GetContains({0,0,0}),"endpoint components or numbering changed");
            RoiThresholdParams grow;grow.mode=RoiThresholdMode::SeedGrow;grow.range={10,10};grow.seeds={{2,2,2}};grow.connectivity=connectivity;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=grow;
            const auto grown=f.service.SetOperation(request);Require(grown.error==RoiError::None && f.Count(grown.rois.front())==27,"endpoint seed growth rejected legal terminal index");
        }
        std::vector<RoiVoxel> shell;
        for(int z=0;z<3;++z)for(int y=0;y<3;++y)for(int x=0;x<3;++x)
            if(std::array<int,3>{x,y,z}!=std::array<int,3>{1,1,1} && std::array<int,3>{x,y,z}!=std::array<int,3>{2,2,2})shell.push_back({{low+x,low+y,low+z},1});
        RoiComponentParams fill;fill.operation=RoiComponentOperation::FillHoles;
        Require(countOperation(f.Create(std::move(shell)),fill)==26,"endpoint fill did not distinguish cavity from exterior");
    }
}
void VgGrowth() {
    GridGeometry3D grid;grid.extent={0,8,0,0,0,0};grid.dimensions={9,1,1};grid.spacing={1,1,1};
    Fixture f(grid,{0,10,20,30,40,50,60,70,100});
    RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.seeds={{0,0,0}};params.grow=RoiGrowParams{};
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;
    unsigned growCase=0;const auto run=[&](const RoiThresholdParams& p){++growCase;request.params=p;const auto result=f.service.SetOperation(request);
        if(result.error!=RoiError::None || result.rois.size()!=1)throw std::runtime_error("VG gray grow case "+std::to_string(growCase)+" failed: "+std::to_string(int(result.error))+" "+result.message);return result.rois.front();};
    // 独立一维序列：全局范围100，25%容差=25。Static停在20，均值模式停在40，局部模式停在70。
    Require(f.Count(run(params))==3,"static reference must use seed gray and 25 percent data range");
    params.grow->mode=RoiGrowMode::Dynamic;Require(f.Count(run(params))==5,"dynamic reference must use current region mean");
    params.grow->mode=RoiGrowMode::Adaptive;Require(f.Count(run(params))==8,"adaptive reference must use local grown neighbours");
    params.grow->mode=RoiGrowMode::Static;params.seeds.push_back({8,0,0});
    Require(f.Count(run(params))==4,"multiple seeds must keep independent references");
    params.seeds.resize(1);params.grow->maximumRadiusMm=1;
    Require(f.Count(run(params))==2,"maximum physical radius must include the sphere boundary");
    params.grow->maximumRadiusMm.reset();params.grow->tolerancePercent=0;
    Require(f.Count(run(params))==1,"zero tolerance must not include a different gray value");

    params.grow->tolerancePercent=100;const auto domain=f.Create({{{0,0,0},1},{{1,0,0},1},{{2,0,0},1}});
    params.grow->domain=domain.revision;Require(f.Count(run(params))==3,"Stay in ROI must restrict growth");
    const auto barrier=f.Create({{{1,0,0},1}});params.grow->excludedRois={barrier.revision};
    const auto selected=run(params);Require(f.Count(selected)==1,"excluded ROI must stop connected growth");
    const auto graph=f.store.GetDataGraph();const auto stored=graph.view->GetData(selected.revision);
    Require(stored && std::any_of(stored->inputs.begin(),stored->inputs.end(),[&](const auto& i){return i.source==domain.revision;})
        && std::any_of(stored->inputs.begin(),stored->inputs.end(),[&](const auto& i){return i.source==barrier.revision;}),"grow ROI dependencies were not preserved");
    request.params=params;auto candidate=RoiService::GetOperation(graph,request);const auto signature=FeatureInternal::ComputeRoiPreparedSignature(request,candidate);const auto before=graph.commitId;
    params.grow->tolerancePercent=50;request.params=params;
    Require(f.service.SetOperationCommit(request,candidate,signature).error==RoiError::InvalidRequest && f.store.GetDataGraph().commitId==before,"prepared grow candidate accepted different parameters");

    params.grow.reset();params.range={0,15};Require(f.Count(run(params))==2,"legacy absolute range grow changed by default");
    params.grow=RoiGrowParams{};params.grow->tolerancePercent=-1;request.params=params;
    Require(RoiService::GetOperation(f.store.GetDataGraph(),request).error==RoiError::InvalidRequest,"invalid percentage was accepted");
    params.grow->tolerancePercent=25;params.grow->maximumRadiusMm=NAN;request.params=params;
    Require(RoiService::GetOperation(f.store.GetDataGraph(),request).error==RoiError::InvalidRequest,"undefined radius was accepted");
    params.grow->maximumRadiusMm.reset();params.mode=RoiThresholdMode::Threshold;params.seeds.clear();request.params=params;
    Require(RoiService::GetOperation(f.store.GetDataGraph(),request).error==RoiError::InvalidRequest,"grow options accepted outside SeedGrow");

    // 高位uint64相邻灰度不能在计算差值前舍入成相同double。
    const DataRevisionRef wide{f.store.CreateDataEntityId(),1};auto bytes=std::make_shared<std::vector<std::uint8_t>>(9*sizeof(std::uint64_t));
    for(std::uint64_t i=0;i<9;++i){const auto value=(std::uint64_t(1)<<63)+i;std::memcpy(bytes->data()+i*sizeof(value),&value,sizeof(value));}
    DataTransaction tx;tx.outputs={{wide.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::UInt64,1,bytes)}};
    Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"wide gray source failed");
    params={};params.mode=RoiThresholdMode::SeedGrow;params.seeds={{0,0,0}};params.grow=RoiGrowParams{};request.source=wide;
    request.params=params;auto wideResult=f.service.SetOperation(request);
    Require(wideResult.error==RoiError::None && f.Count(wideResult.rois.front())==3,"percentage grow lost uint64 gray range precision");
    params.grow->tolerancePercent=0;request.params=params;wideResult=f.service.SetOperation(request);
    Require(wideResult.error==RoiError::None && f.Count(wideResult.rois.front())==1,"zero grow tolerance merged distinct uint64 values");

    // 初次拒绝的右端30，在左支把区域均值抬到22.5后必须重新考虑。
    GridGeometry3D branchGrid;branchGrid.extent={0,5,0,0,0,0};branchGrid.dimensions={6,1,1};branchGrid.spacing={1,1,1};
    Fixture branch(branchGrid,{40,30,20,0,30,100});
    const auto branchDomain=branch.Create({{{0,0,0},1},{{1,0,0},1},{{2,0,0},1},{{3,0,0},1},{{4,0,0},1}});
    params={};params.mode=RoiThresholdMode::SeedGrow;params.seeds={{3,0,0}};params.grow=RoiGrowParams{};
    params.grow->mode=RoiGrowMode::Dynamic;params.grow->domain=branchDomain.revision;request.source=branch.source;request.params=params;
    const auto reconsidered=branch.service.SetOperation(request);
    Require(reconsidered.error==RoiError::None && branch.Count(reconsidered.rois.front())==5,"dynamic grow permanently rejected a now-valid connected boundary");

    grid.extent={-1,1,4,6,10,12};grid.dimensions={3,3,3};grid.spacing={1,2,3};
    grid.origin={10,20,30};grid.direction={0,-1,0,1,0,0,0,0,1};Fixture rotated(grid,std::vector<std::uint8_t>(27,10));
    params={};params.mode=RoiThresholdMode::SeedGrow;params.seeds={{0,20,63}};params.grow=RoiGrowParams{};
    params.grow->slice=RoiGrowSlice{2,11};request.source=rotated.source;request.params=params;
    auto result=rotated.service.SetOperation(request);
    Require(result.error==RoiError::None && rotated.Count(result.rois.front())==9,"2D must use source index slice for a rotated nonzero grid");
    params.grow->maximumRadiusMm=2;request.params=params;result=rotated.service.SetOperation(request);
    Require(result.error==RoiError::None && rotated.Count(result.rois.front())==5,"physical sphere used voxel radius or ignored anisotropic spacing");
    params.grow->slice=RoiGrowSlice{2,10};request.params=params;
    Require(RoiService::GetOperation(rotated.store.GetDataGraph(),request).error==RoiError::InvalidRequest,"off-slice seed was accepted");
    params.grow->slice.reset();params.grow->maximumRadiusMm.reset();request.params=params;request.getCancelled=[]{return true;};
    Require(RoiService::GetOperation(rotated.store.GetDataGraph(),request).error==RoiError::Cancelled,"grow cancellation was ignored");
}

// 大体积静态全范围生长计时：并行 run 级连通域的可扩展性证据。
void GrowParallelBenchmark(int n) {
    GridGeometry3D grid;grid.extent={0,n-1,0,n-1,0,n-1};grid.dimensions={n,n,n};grid.spacing={1,1,1};
    std::vector<std::uint8_t> values(std::size_t(n)*std::size_t(n)*std::size_t(n));
    for(std::size_t i=0;i<values.size();++i){
        const auto x=double(i%std::size_t(n)),y=double((i/std::size_t(n))%std::size_t(n)),z=double(i/std::size_t(n)/std::size_t(n));
        const auto value=100.0+70.0*std::sin(x*0.13)+50.0*std::cos(y*0.17)+40.0*std::sin(z*0.21);
        values[i]=static_cast<std::uint8_t>(std::max(0.0,std::min(200.0,value)));
    }
    Fixture f(grid,values);
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;
    const auto measure=[&](double percent){
        RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.grow=RoiGrowParams{};
        params.grow->mode=RoiGrowMode::Static;params.grow->tolerancePercent=percent;
        params.connectivity=RoiConnectivity::Faces;
        params.seeds.push_back({double(n/2),double(n/2),double(n/2)});
        request.params=params;
        const auto start=std::chrono::steady_clock::now();
        const auto result=f.service.SetOperation(request);
        const auto seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        Require(result.error==RoiError::None && result.rois.size()==1,"parallel grow benchmark failed");
        auto read=f.Read(result.rois.front());
        RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(n),std::size_t(n),std::size_t(n)}};
        std::size_t count=0;
        for(;;){
            const auto chunk=read->GetMaskChunk(maskRequest);
            Require(chunk.error==RoiError::None,"parallel grow benchmark mask read failed");
            for(const auto value:chunk.values)count+=value?1:0;
            if(chunk.isComplete)break;
            Require(chunk.nextOffset>maskRequest.voxelOffset,"parallel grow benchmark chunk did not advance");
            maskRequest.voxelOffset=chunk.nextOffset;
        }
        std::cout<<"GROW_BENCH n="<<n<<" voxels="<<values.size()<<" percent="<<percent<<" seconds="<<seconds
                 <<" count="<<count<<std::endl;
    };
    measure(100);
    measure(10);
}
// 整卷 Float32 全范围静态生长：直接读 RAW，计时只覆盖 ROI 操作本身。
void GrowParallelBenchmarkRaw(const std::string& path,int nx,int ny,int nz){
    const std::size_t voxels=std::size_t(nx)*std::size_t(ny)*std::size_t(nz);
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    Require(stream.good(),"raw benchmark file cannot be opened");
    const auto bytes=std::size_t(stream.tellg());
    Require(bytes==voxels*sizeof(float),"raw benchmark file size does not match dimensions");
    std::vector<std::uint8_t> values(bytes);
    stream.seekg(0);stream.read(reinterpret_cast<char*>(values.data()),std::streamsize(bytes));
    Require(stream.good(),"raw benchmark file read failed");
    GridGeometry3D grid;grid.extent={0,nx-1,0,ny-1,0,nz-1};grid.dimensions={nx,ny,nz};grid.spacing={1,1,1};
    DataGraphStore store;RoiService service{store};DataRevisionRef source{store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},
        std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float32,1,
            std::make_shared<const std::vector<std::uint8_t>>(std::move(values)))}};
    Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"raw benchmark fixture failed");
    RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.grow=RoiGrowParams{};
    params.grow->mode=RoiGrowMode::Static;params.grow->tolerancePercent=100;
    params.connectivity=RoiConnectivity::Faces;
    params.seeds.push_back({double(nx/2),double(ny/2),double(nz/2)});
    RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto start=std::chrono::steady_clock::now();
    const auto result=service.SetOperation(request);
    const auto seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    Require(result.error==RoiError::None && result.rois.size()==1,"raw benchmark grow failed");
    std::cout<<"GROW_BENCH_RAW path="<<path<<" dims="<<nx<<","<<ny<<","<<nz
             <<" voxels="<<voxels<<" seconds="<<seconds<<std::endl;
}
// 阈值主扫描的 mask 指纹，用于改造前后逐位比对。
void ThresholdMaskHash(const std::string& path,int nx,int ny,int nz,double low,double high){
    const std::size_t voxels=std::size_t(nx)*std::size_t(ny)*std::size_t(nz);
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    Require(stream.good(),"threshold hash fixture cannot be opened");
    Require(std::size_t(stream.tellg())==voxels*sizeof(float),"threshold hash fixture size mismatch");
    std::vector<std::uint8_t> values(voxels*sizeof(float));
    stream.seekg(0);stream.read(reinterpret_cast<char*>(values.data()),std::streamsize(values.size()));
    Require(stream.good(),"threshold hash fixture read failed");
    GridGeometry3D grid;grid.extent={0,nx-1,0,ny-1,0,nz-1};grid.dimensions={nx,ny,nz};grid.spacing={1,1,1};
    DataGraphStore store;RoiService service{store};DataRevisionRef source{store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},
        std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float32,1,
            std::make_shared<const std::vector<std::uint8_t>>(std::move(values)))}};
    Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"threshold hash fixture commit failed");
    RoiThresholdParams params;params.mode=RoiThresholdMode::Threshold;params.range={low,high};params.connectivity=RoiConnectivity::Faces;
    RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto result=service.SetOperation(request);
    Require(result.error==RoiError::None && result.rois.size()==1,"threshold hash fixture operation failed");
    auto read=RoiEvaluator::GetRoi(store.GetDataGraph(),result.rois.front().revision,result.rois.front().definition.source);
    Require(read.error==RoiError::None && read.roi,"threshold hash fixture ROI read failed");
    RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(nx),std::size_t(ny),std::size_t(nz)}};
    std::uint64_t hash=1469598103934665603ULL;std::size_t count=0;
    for(;;){
        const auto chunk=read.roi->GetMaskChunk(maskRequest);
        Require(chunk.error==RoiError::None,"threshold hash fixture mask read failed");
        for(const auto value:chunk.values){hash^=value?1:0;hash*=1099511628211ULL;count+=value?1:0;}
        if(chunk.isComplete)break;
        Require(chunk.nextOffset>maskRequest.voxelOffset,"threshold hash fixture chunk did not advance");
        maskRequest.voxelOffset=chunk.nextOffset;
    }
    std::cout<<"THRESHOLD_HASH path="<<path<<" dims="<<nx<<","<<ny<<","<<nz<<" range="<<low<<","<<high
             <<" count="<<count<<" hash="<<std::hex<<hash<<std::dec<<std::endl;
}
// 连通分量处理的 mask 指纹：先做阈值 ROI，再取最大分量。
void ComponentMaskHash(const std::string& path,int nx,int ny,int nz,double low,double high){
    const std::size_t voxels=std::size_t(nx)*std::size_t(ny)*std::size_t(nz);
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    Require(stream.good(),"component hash fixture cannot be opened");
    Require(std::size_t(stream.tellg())==voxels*sizeof(float),"component hash fixture size mismatch");
    std::vector<std::uint8_t> values(voxels*sizeof(float));
    stream.seekg(0);stream.read(reinterpret_cast<char*>(values.data()),std::streamsize(values.size()));
    Require(stream.good(),"component hash fixture read failed");
    GridGeometry3D grid;grid.extent={0,nx-1,0,ny-1,0,nz-1};grid.dimensions={nx,ny,nz};grid.spacing={1,1,1};
    DataGraphStore store;RoiService service{store};DataRevisionRef source{store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},
        std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float32,1,
            std::make_shared<const std::vector<std::uint8_t>>(std::move(values)))}};
    Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"component hash fixture commit failed");
    RoiThresholdParams threshold;threshold.mode=RoiThresholdMode::Threshold;threshold.range={low,high};threshold.connectivity=RoiConnectivity::Faces;
    RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=threshold;
    const auto base=service.SetOperation(request);
    Require(base.error==RoiError::None && base.rois.size()==1,"component hash threshold failed");
    RoiComponentParams components;components.operation=RoiComponentOperation::KeepLargest;components.connectivity=RoiConnectivity::Faces;
    request.target=base.rois.front().revision;request.params=components;
    const auto result=service.SetOperation(request);
    Require(result.error==RoiError::None && result.rois.size()==1,"component hash operation failed");
    auto read=RoiEvaluator::GetRoi(store.GetDataGraph(),result.rois.front().revision,result.rois.front().definition.source);
    Require(read.error==RoiError::None && read.roi,"component hash ROI read failed");
    RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(nx),std::size_t(ny),std::size_t(nz)}};
    std::uint64_t hash=1469598103934665603ULL;std::size_t count=0;
    for(;;){
        const auto chunk=read.roi->GetMaskChunk(maskRequest);
        Require(chunk.error==RoiError::None,"component hash mask read failed");
        for(const auto value:chunk.values){hash^=value?1:0;hash*=1099511628211ULL;count+=value?1:0;}
        if(chunk.isComplete)break;
        Require(chunk.nextOffset>maskRequest.voxelOffset,"component hash chunk did not advance");
        maskRequest.voxelOffset=chunk.nextOffset;
    }
    std::cout<<"COMPONENT_HASH path="<<path<<" dims="<<nx<<","<<ny<<","<<nz<<" range="<<low<<","<<high
             <<" count="<<count<<" hash="<<std::hex<<hash<<std::dec<<std::endl;
}

// 同一 RAW 的静态生长 mask 指纹，用于改造前后逐位比对。
void GrowMaskHash(const std::string& path,int nx,int ny,int nz,double percent,bool full,int sx,int sy,int sz){
    const std::size_t voxels=std::size_t(nx)*std::size_t(ny)*std::size_t(nz);
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    Require(stream.good(),"hash fixture cannot be opened");
    Require(std::size_t(stream.tellg())==voxels*sizeof(float),"hash fixture size mismatch");
    std::vector<std::uint8_t> values(voxels*sizeof(float));
    stream.seekg(0);stream.read(reinterpret_cast<char*>(values.data()),std::streamsize(values.size()));
    Require(stream.good(),"hash fixture read failed");
    GridGeometry3D grid;grid.extent={0,nx-1,0,ny-1,0,nz-1};grid.dimensions={nx,ny,nz};grid.spacing={1,1,1};
    DataGraphStore store;RoiService service{store};DataRevisionRef source{store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},
        std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float32,1,
            std::make_shared<const std::vector<std::uint8_t>>(std::move(values)))}};
    Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"hash fixture commit failed");
    RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.grow=RoiGrowParams{};
    params.grow->mode=RoiGrowMode::Static;params.grow->tolerancePercent=percent;
    params.connectivity=full?RoiConnectivity::Full:RoiConnectivity::Faces;
    params.seeds.push_back({double(sx),double(sy),double(sz)});
    RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto result=service.SetOperation(request);
    Require(result.error==RoiError::None && result.rois.size()==1,"hash fixture grow failed");
    auto read=RoiEvaluator::GetRoi(store.GetDataGraph(),result.rois.front().revision,result.rois.front().definition.source);
    Require(read.error==RoiError::None && read.roi,"hash fixture ROI read failed");
    RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(nx),std::size_t(ny),std::size_t(nz)}};
    std::uint64_t hash=1469598103934665603ULL;std::size_t count=0;
    for(;;){
        const auto chunk=read.roi->GetMaskChunk(maskRequest);
        Require(chunk.error==RoiError::None,"hash fixture mask read failed");
        for(const auto value:chunk.values){hash^=value?1:0;hash*=1099511628211ULL;count+=value?1:0;}
        if(chunk.isComplete)break;
        Require(chunk.nextOffset>maskRequest.voxelOffset,"hash fixture chunk did not advance");
        maskRequest.voxelOffset=chunk.nextOffset;
    }
    std::cout<<"GROW_HASH path="<<path<<" dims="<<nx<<","<<ny<<","<<nz<<" percent="<<percent
             <<" full="<<(full?1:0)<<" seed="<<sx<<","<<sy<<","<<sz
             <<" count="<<count<<" hash="<<std::hex<<hash<<std::dec<<std::endl;
}
// UI 默认静态生长（SeedGrow + 绝对灰度区间，不启用参考灰度生长）的 mask 指纹，
// 用于位图 BFS 改造前后逐位比对。
void SeedGrowMaskHash(const std::string& path,int nx,int ny,int nz,double low,double high,int sx,int sy,int sz){
    const std::size_t voxels=std::size_t(nx)*std::size_t(ny)*std::size_t(nz);
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    Require(stream.good(),"seed hash fixture cannot be opened");
    Require(std::size_t(stream.tellg())==voxels*sizeof(float),"seed hash fixture size mismatch");
    std::vector<std::uint8_t> values(voxels*sizeof(float));
    stream.seekg(0);stream.read(reinterpret_cast<char*>(values.data()),std::streamsize(values.size()));
    Require(stream.good(),"seed hash fixture read failed");
    GridGeometry3D grid;grid.extent={0,nx-1,0,ny-1,0,nz-1};grid.dimensions={nx,ny,nz};grid.spacing={1,1,1};
    DataGraphStore store;RoiService service{store};DataRevisionRef source{store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},
        std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float32,1,
            std::make_shared<const std::vector<std::uint8_t>>(values))}};
    Require(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"seed hash fixture commit failed");
    RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.range={low,high};
    params.connectivity=RoiConnectivity::Faces;
    params.seeds.push_back({double(sx),double(sy),double(sz)});
    RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto result=service.SetOperation(request);
    Require(result.error==RoiError::None && result.rois.size()==1,"seed hash fixture grow failed");
    auto read=RoiEvaluator::GetRoi(store.GetDataGraph(),result.rois.front().revision,result.rois.front().definition.source);
    Require(read.error==RoiError::None && read.roi,"seed hash ROI read failed");
    RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(nx),std::size_t(ny),std::size_t(nz)}};
    std::vector<std::uint8_t> observed;
    observed.reserve(voxels);
    for(;;){
        const auto chunk=read.roi->GetMaskChunk(maskRequest);
        Require(chunk.error==RoiError::None,"seed hash mask read failed");
        observed.insert(observed.end(),chunk.values.begin(),chunk.values.end());
        if(chunk.isComplete)break;
        Require(chunk.nextOffset>maskRequest.voxelOffset,"seed hash chunk did not advance");
        maskRequest.voxelOffset=chunk.nextOffset;
    }
    Require(observed.size()==voxels,"seed hash mask size mismatch");
    // 逐体素 deque BFS 参考实现（改造前的算法）：同一 allowed 谓词下可达集合必须一致。
    const auto indexOf=[&](int x,int y,int z){return std::size_t(x)+std::size_t(nx)*(std::size_t(y)+std::size_t(ny)*std::size_t(z));};
    const auto allowed=[&](const std::vector<std::uint8_t>& bytes,std::size_t i){float value;std::memcpy(&value,bytes.data()+i*sizeof(float),sizeof(float));return double(value)>=low && double(value)<=high;};
    std::vector<std::uint8_t> reference(voxels,0);
    Require(sx>=0 && sy>=0 && sz>=0 && sx<nx && sy<ny && sz<nz,"seed hash seed is out of range");
    Require(allowed(values,indexOf(sx,sy,sz)),"seed hash seed is outside the gray range");
    std::deque<std::array<int,3>> queue;queue.push_back({sx,sy,sz});reference[indexOf(sx,sy,sz)]=1;
    while(!queue.empty()){
        const auto cell=queue.front();queue.pop_front();
        for(int dz=-1;dz<=1;++dz)for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
            if(std::abs(dx)+std::abs(dy)+std::abs(dz)!=1)continue;
            const int x=cell[0]+dx,y=cell[1]+dy,z=cell[2]+dz;
            if(x<0||y<0||z<0||x>=nx||y>=ny||z>=nz)continue;
            const auto offset=indexOf(x,y,z);if(reference[offset] || !allowed(values,offset))continue;
            reference[offset]=1;queue.push_back({x,y,z});}}
    std::uint64_t hash=1469598103934665603ULL,referenceHash=1469598103934665603ULL;std::size_t count=0,referenceCount=0;
    for(std::size_t i=0;i<voxels;++i){
        hash^=observed[i]?1:0;hash*=1099511628211ULL;count+=observed[i]?1:0;
        referenceHash^=reference[i]?1:0;referenceHash*=1099511628211ULL;referenceCount+=reference[i]?1:0;}
    Require(count==referenceCount && hash==referenceHash,"seed grow bitmap mask differs from deque BFS reference");
    std::cout<<"SEED_HASH path="<<path<<" dims="<<nx<<","<<ny<<","<<nz<<" range="<<low<<","<<high
             <<" seed="<<sx<<","<<sy<<","<<sz<<" count="<<count<<" hash="<<std::hex<<hash
             <<" reference="<<referenceHash<<std::dec<<std::endl;
}
// 并行 run 级连通域必须与逐体素 BFS 的最终 mask 逐位一致；覆盖多 run、掩膜、
// Faces/Full 连通与多轮不同容差。
void GrowParallelMaskMatchesBfs() {
    const int n=18;
    GridGeometry3D grid;grid.extent={0,n-1,0,n-1,0,n-1};grid.dimensions={n,n,n};grid.spacing={1,1,1};
    std::mt19937 random(20261102u);
    std::vector<std::uint8_t> values(std::size_t(n*n*n));
    for(auto& value:values)value=static_cast<std::uint8_t>(random()%201);
    std::vector<std::uint8_t> validity(values.size(),1);
    for(std::size_t i=0;i<validity.size();++i)if(random()%13==0)validity[i]=0;
    Fixture f(grid,values,std::make_shared<std::vector<std::uint8_t>>(validity));
    const auto indexOf=[&](int x,int y,int z){return std::size_t(x)+std::size_t(n)*(std::size_t(y)+std::size_t(n)*std::size_t(z));};
    std::vector<std::array<int,3>> seeds;
    for(int z=0;z<n;++z)for(int y=0;y<n;++y)for(int x=0;x<n;++x)
        if(values[indexOf(x,y,z)] && validity[indexOf(x,y,z)])seeds.push_back({x,y,z});
    Require(!seeds.empty(),"parallel grow fixture has no valid seed");
    for(int trial=0;trial<12;++trial){
        RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;
        params.grow=RoiGrowParams{};params.grow->mode=RoiGrowMode::Static;
        params.grow->tolerancePercent=double(10+(trial*7)%80);
        params.connectivity=trial%2?RoiConnectivity::Full:RoiConnectivity::Faces;
        const auto firstSeed=seeds[std::size_t(trial*37+11)%seeds.size()];
        params.seeds.push_back({double(firstSeed[0]),double(firstSeed[1]),double(firstSeed[2])});
        const bool twoSeeds=trial%3==0;
        std::array<int,3> secondSeed{};
        if(twoSeeds){secondSeed=seeds[std::size_t(trial*53+7)%seeds.size()];params.seeds.push_back({double(secondSeed[0]),double(secondSeed[1]),double(secondSeed[2])});}
        RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
        const auto result=f.service.SetOperation(request);
        Require(result.error==RoiError::None && result.rois.size()==1,"parallel grow case failed");
        auto read=f.Read(result.rois.front());RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(n),std::size_t(n),std::size_t(n)}};
        const auto observed=read->GetMaskChunk(maskRequest);
        Require(observed.error==RoiError::None && observed.values.size()==values.size(),"parallel grow mask read failed");
        int minimum=255,maximum=0,firstValue=0;bool haveFirst=false;
        for(std::size_t i=0;i<values.size();++i)if(validity[i]){
            if(!haveFirst){firstValue=values[i];haveFirst=true;}
            minimum=std::min(minimum,int(values[i]));maximum=std::max(maximum,int(values[i]));}
        const long double minimumOffset=static_cast<long double>(minimum-firstValue);
        const long double maximumOffset=static_cast<long double>(maximum-firstValue);
        const long double tolerance=maximumOffset*(params.grow->tolerancePercent/100.0L)-minimumOffset*(params.grow->tolerancePercent/100.0L);
        std::vector<std::uint8_t> expected(values.size(),0);
        const auto growSeed=[&](const std::array<int,3>& seed){
            // 每个种子按自身灰度独立 BFS，再并入期望集合；不能共用 visited，
            // 否则第二个种子无法穿过第一个种子已访问但灰度不通过的桥接体素。
            const int seedGray=int(values[indexOf(seed[0],seed[1],seed[2])]);
            std::vector<std::uint8_t> visited(values.size(),0);
            std::deque<std::array<int,3>> queue;queue.push_back(seed);visited[indexOf(seed[0],seed[1],seed[2])]=1;
            while(!queue.empty()){
                const auto cell=queue.front();queue.pop_front();
                for(int dz=-1;dz<=1;++dz)for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
                    if(!dx&&!dy&&!dz)continue;
                    if(params.connectivity==RoiConnectivity::Faces && std::abs(dx)+std::abs(dy)+std::abs(dz)!=1)continue;
                    const int x=cell[0]+dx,y=cell[1]+dy,z=cell[2]+dz;
                    if(x<0||y<0||z<0||x>=n||y>=n||z>=n)continue;
                    const auto offset=indexOf(x,y,z);if(!validity[offset] || visited[offset])continue;
                    if(std::abs(int(values[offset])-seedGray)>tolerance)continue;
                    visited[offset]=1;queue.push_back({x,y,z});}}
            for(std::size_t i=0;i<values.size();++i)if(visited[i])expected[i]=1;};
        growSeed(firstSeed);
        if(twoSeeds)growSeed(secondSeed);
        for(std::size_t i=0;i<values.size();++i)
            if((observed.values[i]!=0)!=(expected[i]!=0)){
                const auto x=int(i%std::size_t(n)),y=int((i/std::size_t(n))%std::size_t(n)),z=int(i/std::size_t(n)/std::size_t(n));
                std::cerr<<"parallel grow mismatch trial="<<trial<<" i="<<i<<" xyz="<<x<<","<<y<<","<<z
                         <<" observed="<<int(observed.values[i])<<" expected="<<int(expected[i])
                         <<" value="<<int(values[i])<<" valid="<<int(validity[i])
                         <<" tolerance="<<tolerance<<" seeds="<<params.seeds.size()
                         <<" seed0="<<firstSeed[0]<<","<<firstSeed[1]<<","<<firstSeed[2]
                         <<" gray0="<<int(values[indexOf(firstSeed[0],firstSeed[1],firstSeed[2])])<<std::endl;
                if(twoSeeds)std::cerr<<" seed1="<<secondSeed[0]<<","<<secondSeed[1]<<","<<secondSeed[2]
                         <<" gray1="<<int(values[indexOf(secondSeed[0],secondSeed[1],secondSeed[2])])<<std::endl;
                Require(false,"parallel grow mask differs from per-voxel BFS");}
    }
}

// UI 默认静态种子生长（SeedGrow + 绝对灰度区间）的位图 BFS 必须与逐邻居
// deque BFS 的可达集合逐位一致；覆盖 validity 掩膜、Faces/Full 连通与多轮区间。
void SeedGrowBitmapMatchesDequeBfs() {
    const int n=18;
    GridGeometry3D grid;grid.extent={0,n-1,0,n-1,0,n-1};grid.dimensions={n,n,n};grid.spacing={1,1,1};
    std::mt19937 random(20261103u);
    std::vector<std::uint8_t> values(std::size_t(n*n*n));
    for(auto& value:values)value=static_cast<std::uint8_t>(random()%201);
    std::vector<std::uint8_t> validity(values.size(),1);
    for(std::size_t i=0;i<validity.size();++i)if(random()%17==0)validity[i]=0;
    Fixture f(grid,values,std::make_shared<std::vector<std::uint8_t>>(validity));
    const auto indexOf=[&](int x,int y,int z){return std::size_t(x)+std::size_t(n)*(std::size_t(y)+std::size_t(n)*std::size_t(z));};
    for(int trial=0;trial<12;++trial){
        const double low=double((trial*13)%70),high=low+double(30+(trial*11)%90);
        std::array<int,3> seed{-1,-1,-1};
        for(std::size_t i=0;i<values.size();++i)if(validity[i] && values[i]>=low && values[i]<=high){seed={int(i%std::size_t(n)),int((i/std::size_t(n))%std::size_t(n)),int(i/std::size_t(n)/std::size_t(n))};break;}
        Require(seed[0]>=0,"seed grow bitmap fixture has no eligible seed");
        RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.range={low,high};
        params.connectivity=trial%3?RoiConnectivity::Faces:RoiConnectivity::Full;
        params.seeds.push_back({double(seed[0]),double(seed[1]),double(seed[2])});
        RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
        const auto result=f.service.SetOperation(request);
        Require(result.error==RoiError::None && result.rois.size()==1,"seed grow bitmap case failed");
        auto read=f.Read(result.rois.front());RoiMaskRequest maskRequest;maskRequest.region={{0,0,0},{std::size_t(n),std::size_t(n),std::size_t(n)}};
        const auto observed=read->GetMaskChunk(maskRequest);
        Require(observed.error==RoiError::None && observed.isComplete && observed.values.size()==values.size(),"seed grow bitmap mask read failed");
        std::vector<std::uint8_t> expected(values.size(),0);
        std::deque<std::array<int,3>> queue;queue.push_back(seed);expected[indexOf(seed[0],seed[1],seed[2])]=1;
        while(!queue.empty()){
            const auto cell=queue.front();queue.pop_front();
            for(int dz=-1;dz<=1;++dz)for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
                if(!dx&&!dy&&!dz)continue;
                if(params.connectivity==RoiConnectivity::Faces && std::abs(dx)+std::abs(dy)+std::abs(dz)!=1)continue;
                const int x=cell[0]+dx,y=cell[1]+dy,z=cell[2]+dz;
                if(x<0||y<0||z<0||x>=n||y>=n||z>=n)continue;
                const auto offset=indexOf(x,y,z);
                if(expected[offset] || !validity[offset])continue;
                const double value=double(values[offset]);
                if(value<low || value>high)continue;
                expected[offset]=1;queue.push_back({x,y,z});}}
        for(std::size_t i=0;i<values.size();++i)if((observed.values[i]!=0)!=(expected[i]!=0)){
            std::cerr<<"seed grow bitmap mismatch trial="<<trial<<" i="<<i<<" observed="<<int(observed.values[i])
                     <<" expected="<<int(expected[i])<<" value="<<int(values[i])<<" valid="<<int(validity[i])
                     <<" range="<<low<<","<<high<<std::endl;
            Require(false,"seed grow bitmap mask differs from per-voxel BFS");}
    }
}

void GrowPendingOrder() {
    // 5x5x5 Adaptive 夹具（容差 25%、局部半径 1、种子 (3,0,1)）：
    // 基线 pending 是 std::set<Index>，按 x→y→z 字典序重试；按位图线性偏移序
    // （z→y→x）会得到 57 个成员，基线顺序得到 58 个。这里按基线顺序逐体素比对，
    // 防止 pending 重试顺序再次漂移。
    // 口径说明：参考实现固定的是“基线 x→y→z 顺序 + 当前生产的局部均值算术（sum/count）”。
    // 它能区分 pending 顺序错误，但不单独证明与 7044482d 的逐位等价——后者依赖
    // 整卷 dump 对照（r15 记录：Dynamic/Adaptive 与基线 dump 相同）。
    GridGeometry3D grid;grid.extent={0,4,0,4,0,4};grid.dimensions={5,5,5};grid.spacing={1,1,1};
    const std::vector<std::uint8_t> values{
        0,153,51,153,102,102,0,102,153,0,0,102,0,204,0,102,204,51,0,51,153,255,0,0,255,
        102,102,255,153,204,0,0,102,153,102,0,153,153,102,51,204,102,204,102,153,51,255,255,204,0,
        153,153,102,153,51,51,255,153,153,204,204,153,102,255,102,51,0,102,0,0,204,255,153,153,102,
        102,102,0,255,255,255,153,255,204,153,153,255,255,255,255,0,204,153,51,51,255,204,153,102,255,
        204,204,153,0,51,153,255,153,204,153,51,255,51,51,102,255,102,102,0,102,255,102,255,0,204};
    Fixture f(grid,values);
    RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.seeds={{3,0,1}};params.grow=RoiGrowParams{};
    params.grow->mode=RoiGrowMode::Adaptive;params.grow->tolerancePercent=25;params.grow->localRadiusVoxels=1;
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto grown=f.service.SetOperation(request);
    Require(grown.error==RoiError::None && grown.rois.size()==1 && f.Count(grown.rois.front())==58,"adaptive pending retry order changed the member count");
    const auto read=f.Read(grown.rois.front());
    const int d=5;const auto at=[&](int x,int y,int z){return int(values[std::size_t(x)+d*(y+d*z)]);};
    const int seedValue=at(3,0,1);
    long double minimum=INFINITY,maximum=-INFINITY;
    for(int z=0;z<d;++z)for(int y=0;y<d;++y)for(int x=0;x<d;++x){const long double value=static_cast<long double>(at(x,y,z))-seedValue;minimum=std::min(minimum,value);maximum=std::max(maximum,value);}
    const long double tolerance=maximum*(params.grow->tolerancePercent/100.)-minimum*(params.grow->tolerancePercent/100.);
    std::set<std::array<int,3>> members,pending;
    std::deque<std::array<int,3>> queue;
    const auto inside=[&](int x,int y,int z){return x>=0 && x<d && y>=0 && y<d && z>=0 && z<d;};
    const auto consider=[&](std::array<int,3> candidate)->bool{
        if(!inside(candidate[0],candidate[1],candidate[2]) || members.count(candidate))return false;
        long double sum=0;std::size_t count=0;
        for(int z=std::max(0,candidate[2]-1);z<=std::min(d-1,candidate[2]+1);++z)
        for(int y=std::max(0,candidate[1]-1);y<=std::min(d-1,candidate[1]+1);++y)
        for(int x=std::max(0,candidate[0]-1);x<=std::min(d-1,candidate[0]+1);++x)
            if(members.count({x,y,z})){sum+=static_cast<long double>(at(x,y,z))-seedValue;++count;}
        if(!count)return false;
        const long double reference=sum/count;
        const long double gray=static_cast<long double>(at(candidate[0],candidate[1],candidate[2]))-seedValue;
        if(std::abs(gray-reference)>tolerance){pending.insert(candidate);return false;}
        pending.erase(candidate);members.insert(candidate);queue.push_back(candidate);return true;
    };
    members.insert({3,0,1});queue.push_back({3,0,1});
    const std::array<std::array<int,3>,6> neighbours={{{0,0,-1},{0,-1,0},{-1,0,0},{1,0,0},{0,1,0},{0,0,1}}};
    for(;;){
        while(!queue.empty()){const auto current=queue.front();queue.pop_front();
            for(const auto& neighbour:neighbours)(void)consider({current[0]+neighbour[0],current[1]+neighbour[1],current[2]+neighbour[2]});}
        bool changed=false;
        for(auto it=pending.begin();it!=pending.end();){const auto current=*it;++it;changed=consider(current) || changed;}
        if(!changed)break;
    }
    for(int z=0;z<d;++z)for(int y=0;y<d;++y)for(int x=0;x<d;++x){
        const bool expected=members.count({x,y,z})!=0;
        const bool actual=read->GetContains({static_cast<double>(x),static_cast<double>(y),static_cast<double>(z)});
        Require(expected==actual,"adaptive pending retry order changed membership");
    }
}
void MorphologyEdtPath() {
    // halo>=8 走精确整数 EDT；半径 2 仍走逐核平移。两者都对照 hypot<=radius 的解析核。
    GridGeometry3D grid;grid.extent={0,20,0,20,0,20};grid.dimensions={21,21,21};grid.spacing={1,1,1};
    Fixture f(grid,std::vector<std::uint8_t>(21*21*21,10));
    const auto point=f.Create({{{10,10,10},1}});
    const auto ball=[](double radius){std::size_t count=0;const int r=static_cast<int>(std::ceil(radius));
        for(int z=-r;z<=r;++z)for(int y=-r;y<=r;++y)for(int x=-r;x<=r;++x)if(std::hypot(double(x),double(y),double(z))<=radius)++count;return count;};
    for(const double radius:{2.0,8.0}){
        RoiOperationRequest request=f.Operation(point,RoiMorphologyParams{RoiMorphologyOperation::Dilate,radius,RoiRadiusUnit::Voxels});request.output=RoiOutputMode::CreateNew;
        const auto dilated=f.service.SetOperation(request);
        Require(dilated.error==RoiError::None && dilated.rois.size()==1,"EDT/scan dilation failed");
        Require(f.Count(dilated.rois[0])==ball(radius),"dilation kernel differs from hypot<=radius");
        Require(f.Read(dilated.rois[0])->GetContains({10,10,10}),"dilation lost its seed");
    }
    std::vector<RoiVoxel> all;
    for(int z=0;z<21;++z)for(int y=0;y<21;++y)for(int x=0;x<21;++x)all.push_back({{x,y,z},1});
    const auto whole=f.Create(std::move(all));
    RoiOperationRequest request=f.Operation(whole,RoiMorphologyParams{RoiMorphologyOperation::Erode,8,RoiRadiusUnit::Voxels});request.output=RoiOutputMode::CreateNew;
    const auto eroded=f.service.SetOperation(request);
    Require(eroded.error==RoiError::None && f.Count(eroded.rois[0])==125 && f.Read(eroded.rois[0])->GetContains({8,10,10}) && !f.Read(eroded.rois[0])->GetContains({7,10,10}),"EDT erosion boundary differs");
    // nz <= 2*halo：条带窗口覆盖整个盒子（r18 起一次处理），结果仍与解析球一致。
    GridGeometry3D thin;thin.extent={0,20,0,20,0,8};thin.dimensions={21,21,9};thin.spacing={1,1,1};
    Fixture tf(thin,std::vector<std::uint8_t>(21*21*9,10));const auto thinPoint=tf.Create({{{10,10,4},1}});
    RoiOperationRequest thinRequest=tf.Operation(thinPoint,RoiMorphologyParams{RoiMorphologyOperation::Dilate,8,RoiRadiusUnit::Voxels});thinRequest.output=RoiOutputMode::CreateNew;
    const auto thinDilated=tf.service.SetOperation(thinRequest);
    std::size_t thinExpected=0;
    for(int z=0;z<9;++z)for(int y=0;y<21;++y)for(int x=0;x<21;++x)if(std::hypot(double(x-10),double(y-10),double(z-4))<=8)++thinExpected;
    Require(thinDilated.error==RoiError::None && tf.Count(thinDilated.rois[0])==thinExpected,"thin-box (nz<=2*halo) EDT differs from the analytic ball");
}
void AdaptiveLineBlockPath() {
    // 倾斜平面使行复用不成立，强制走胶囊块剔除；结果必须与该 Brush 谓词逐体素一致。
    GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
    Fixture f(grid,std::vector<std::uint8_t>(729,10));
    const double angle=0.4,ca=std::cos(angle),sa=std::sin(angle);
    RoiPrimitive brush;brush.shape=RoiShape::Brush;brush.radius=.9;brush.height=1;brush.depth={-.6,.6};
    brush.localToSource={1,0,0,4, 0,ca,-sa,4, 0,sa,ca,4, 0,0,0,1};
    const auto pointInPlane=[&](double u,double v){return std::array<double,3>{4+u,4+ca*v,4+sa*v};};
    brush.path={pointInPlane(-2.5,0),pointInPlane(0,0),pointInPlane(2.5,0),pointInPlane(2.5,2)};
    RoiAdaptiveParams adaptive;adaptive.searchDistanceMm=0;adaptive.smoothing=0;adaptive.lineRadiusMm=.9;adaptive.initialPrimitive=brush;
    RoiThresholdParams params;params.mode=RoiThresholdMode::AdaptiveLine;params.adaptive=adaptive;
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
    const auto line=f.service.SetOperation(request);
    Require(line.error==RoiError::None && line.rois.size()==1,"tilted adaptive line block path failed");
    const auto result=f.Read(line.rois[0]);
    const auto predicate=RoiEvaluator::GetPreview(f.store.GetDataGraph(),line.rois[0].definition);
    Require(predicate.error==RoiError::None && predicate.roi,"adaptive line definition cannot be read");
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){
        const std::array<double,3> point{static_cast<double>(x),static_cast<double>(y),static_cast<double>(z)};
        Require(result->GetContains(point)==predicate.roi->GetContains(point),"block pruning changed the adaptive line predicate");
    }
}
void RefinementBvhMatchesScan() {
    // searchDistance 13 体素 -> halo 14>12 走 QBVH；诊断开关强制逐面扫描后逐体素比对。
    GridGeometry3D grid;grid.extent={0,16,0,16,0,16};grid.dimensions={17,17,17};grid.spacing={1,1,1};
    std::vector<std::uint8_t> values(17*17*17);
    for(int z=0;z<17;++z)for(int y=0;y<17;++y)for(int x=0;x<17;++x)values[std::size_t(x)+17*(y+17*std::size_t(z))]=static_cast<std::uint8_t>(100+40*((x*3+y*5+z*7)%5));
    Fixture f(grid,values);
    std::vector<RoiVoxel> box;
    for(int z=6;z<=10;++z)for(int y=6;y<=10;++y)for(int x=6;x<=10;++x)box.push_back({{x,y,z},1});
    const auto target=f.Create(std::move(box),"refine-target");
    RoiMorphologyParams refine;refine.operation=RoiMorphologyOperation::Refinement;refine.refinement=RoiRefinementParams{13,0};
    RoiOperationRequest request=f.Operation(target,refine);request.output=RoiOutputMode::CreateNew;
    RoiOperationDiagnostics::SetRefineForceScan(false);
    const auto bvh=f.service.SetOperation(request);
    RoiOperationDiagnostics::SetRefineForceScan(true);
    const auto scan=f.service.SetOperation(request);
    RoiOperationDiagnostics::SetRefineForceScan(false);
    Require(bvh.error==RoiError::None && scan.error==RoiError::None && bvh.rois.size()==1 && scan.rois.size()==1,"refinement BVH/scan failed");
    const auto a=f.Read(bvh.rois[0]),b=f.Read(scan.rois[0]);
    for(int z=0;z<17;++z)for(int y=0;y<17;++y)for(int x=0;x<17;++x){
        const std::array<double,3> point{static_cast<double>(x),static_cast<double>(y),static_cast<double>(z)};
        Require(a->GetContains(point)==b->GetContains(point),"refine BVH and per-face scan differ at a voxel");
    }
    // 小 ROI + 大网格：查询盒只覆盖部分 y/z 行，盒外的行必须沿用原结果。
    GridGeometry3D bigGrid;bigGrid.extent={0,39,0,39,0,39};bigGrid.dimensions={40,40,40};bigGrid.spacing={1,1,1};
    std::vector<std::uint8_t> bigValues(40*40*40);
    for(int z=0;z<40;++z)for(int y=0;y<40;++y)for(int x=0;x<40;++x)bigValues[std::size_t(x)+40*(y+40*std::size_t(z))]=static_cast<std::uint8_t>(100+40*((x*3+y*5+z*7)%5));
    Fixture big(bigGrid,bigValues);std::vector<RoiVoxel> smallBox;
    for(int z=18;z<=22;++z)for(int y=18;y<=22;++y)for(int x=18;x<=22;++x)smallBox.push_back({{x,y,z},1});
    const auto small=big.Create(std::move(smallBox),"refine-small-roi");
    RoiMorphologyParams bigRefine;bigRefine.operation=RoiMorphologyOperation::Refinement;bigRefine.refinement=RoiRefinementParams{13,0};
    RoiOperationRequest bigRequest=big.Operation(small,bigRefine);bigRequest.output=RoiOutputMode::CreateNew;
    RoiOperationDiagnostics::SetRefineForceScan(false);
    const auto bigBvh=big.service.SetOperation(bigRequest);
    RoiOperationDiagnostics::SetRefineForceScan(true);
    const auto bigScan=big.service.SetOperation(bigRequest);
    RoiOperationDiagnostics::SetRefineForceScan(false);
    Require(bigBvh.error==RoiError::None && bigScan.error==RoiError::None && bigBvh.rois.size()==1 && bigScan.rois.size()==1,"small-ROI refinement BVH/scan failed");
    const auto bigA=big.Read(bigBvh.rois[0]),bigB=big.Read(bigScan.rois[0]);
    for(int z=0;z<40;++z)for(int y=0;y<40;++y)for(int x=0;x<40;++x){
        const std::array<double,3> point{static_cast<double>(x),static_cast<double>(y),static_cast<double>(z)};
        Require(bigA->GetContains(point)==bigB->GetContains(point),"box-limited rebuild differs from per-face scan");
    }
}
void MeshParallelSlices() {
    // 10 层 z 切片 -> 走 mesh 的按片并行分支；解析期望 = 5x5x10 立方体内部。
    GridGeometry3D grid;grid.extent={0,8,0,8,0,9};grid.dimensions={9,9,10};grid.spacing={1,2,3};
    Fixture f(grid,std::vector<std::uint8_t>(9*9*10,10));
    std::vector<double> points;std::vector<std::uint64_t> triangles;
    const auto cube=[&](double lx,double hx,double ly,double hy,double lz,double hz){const auto base=points.size()/3;
        for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){points.push_back(x?hx:lx);points.push_back((y?hy:ly)*2);points.push_back((z?hz:lz)*3);}
        for(auto vertex:std::vector<std::uint64_t>{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5})triangles.push_back(base+vertex);};
    cube(1.5,6.5,1.5,6.5,-.5,9.5);
    const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
    DataTransaction tx;tx.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)});
    Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"mesh parallel fixture failed");
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;RoiMeshParams params;params.mesh=mesh;request.params=params;
    const auto made=f.service.SetOperation(request);
    Require(made.error==RoiError::None && made.rois.size()==1 && f.Count(made.rois[0])==250,"mesh parallel slice path changed the interior");
}
void ParallelWaitProbe(){
    // 强制 2 个工作线程：单核环境也能覆盖“主线程 + 池线程”的等待计数。
    struct Workers final {Workers(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(2);}
        ~Workers(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(0);}} workers;
    // 尾项取消：正确计数（池线程 + 主线程）会在最后一个池线程仍在工作时继续轮询取消；
    // 旧的“期望=池线程数但主线程也自增”会在等待开始时提前返回并漏报。
    const auto tail=RoiOperationDiagnostics::RunParallelWaitProbe(0);
    Require(tail==1 || tail==2,"tail-item cancellation was not polled while a pool worker was still running");
    // 线程创建失败：等待期望必须可由“实际创建的线程 + 主线程”达到，且 failure 记录后
    // 立即结束等待；旧实现期望 workers-1 永远不可达，会无限忙等。
    const auto creation=RoiOperationDiagnostics::RunParallelWaitProbe(1);
    Require(creation==1 || creation==2,"thread-creation failure did not end the wait with InvalidRequest");
}
void ParallelQuerySiteFailure(){
    // 只对精修查询段注入创建失败：阶段 1/面盒正常，查询段池线程创建失败必须快速返回。
    struct Workers final {Workers(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(2);}
        ~Workers(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(0);}} workers;
    RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(2);
    struct Reset final {~Reset(){RoiOperationDiagnostics::SetParallelThreadCreateFailure(false);RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(-1);}} reset;
    GridGeometry3D grid;grid.extent={0,16,0,16,0,16};grid.dimensions={17,17,17};grid.spacing={1,1,1};
    std::vector<std::uint8_t> values(17*17*17);
    for(int z=0;z<17;++z)for(int y=0;y<17;++y)for(int x=0;x<17;++x)values[std::size_t(x)+17*(y+17*std::size_t(z))]=static_cast<std::uint8_t>(100+40*((x*3+y*5+z*7)%5));
    Fixture f(grid,values);std::vector<RoiVoxel> box;
    for(int z=6;z<=10;++z)for(int y=6;y<=10;++y)for(int x=6;x<=10;++x)box.push_back({{x,y,z},1});
    const auto target=f.Create(std::move(box),"refine-query-thread-failure");
    RoiMorphologyParams refine;refine.operation=RoiMorphologyOperation::Refinement;refine.refinement=RoiRefinementParams{13,0};
    auto request=f.Operation(target,refine);request.output=RoiOutputMode::CreateNew;
    RoiOperationDiagnostics::SetParallelThreadCreateFailure(true);
    Require(f.service.SetOperation(request).error==RoiError::InvalidRequest,"injected refinement-query thread failure was not reported");
}
void ParallelThreadCreateFailureSites(){
    // 服务级注入：每个并行段创建失败都必须快速失败并保留错误码，不能挂起。
    // 强制 2 个工作线程，单核环境也能走到线程创建分支。
    struct Workers final {Workers(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(2);}
        ~Workers(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(0);}} workers;
    RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(-1);
    RoiOperationDiagnostics::SetParallelThreadCreateFailure(true);
    struct Reset final {~Reset(){RoiOperationDiagnostics::SetParallelThreadCreateFailure(false);RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(-1);}} reset;
    {   // 变换重采样 -> RunParallelIndexed
        GridGeometry3D grid;grid.extent={0,8,0,8,0,9};grid.dimensions={9,9,10};grid.spacing={1,1,1};
        Fixture f(grid,std::vector<std::uint8_t>(9*9*10,10));const auto point=f.Create({{{4,4,4},1}});
        RoiTransformParams transform;transform.sourceToTarget=roiIdentityMatrix;transform.sourceToTarget[3]=1;transform.rasterize=true;
        auto request=f.Operation(point,transform);request.output=RoiOutputMode::CreateNew;
        Require(f.service.SetOperation(request).error==RoiError::InvalidRequest,"injected transform thread failure was not reported");
    }
    {   // 边界精修阶段 1 与 QBVH 构建
        GridGeometry3D grid;grid.extent={0,16,0,16,0,16};grid.dimensions={17,17,17};grid.spacing={1,1,1};
        std::vector<std::uint8_t> values(17*17*17);
        for(int z=0;z<17;++z)for(int y=0;y<17;++y)for(int x=0;x<17;++x)values[std::size_t(x)+17*(y+17*std::size_t(z))]=static_cast<std::uint8_t>(100+40*((x*3+y*5+z*7)%5));
        Fixture f(grid,values);std::vector<RoiVoxel> box;
        for(int z=6;z<=10;++z)for(int y=6;y<=10;++y)for(int x=6;x<=10;++x)box.push_back({{x,y,z},1});
        const auto target=f.Create(std::move(box),"refine-thread-failure");
        RoiMorphologyParams refine;refine.operation=RoiMorphologyOperation::Refinement;refine.refinement=RoiRefinementParams{13,0};
        auto request=f.Operation(target,refine);request.output=RoiOutputMode::CreateNew;
        Require(f.service.SetOperation(request).error==RoiError::InvalidRequest,"injected refinement thread failure was not reported");
    }
    {   // mesh 按片并行
        GridGeometry3D grid;grid.extent={0,8,0,8,0,9};grid.dimensions={9,9,10};grid.spacing={1,2,3};
        Fixture f(grid,std::vector<std::uint8_t>(9*9*10,10));
        std::vector<double> points;std::vector<std::uint64_t> triangles;
        const auto cube=[&](double lx,double hx,double ly,double hy,double lz,double hz){const auto base=points.size()/3;
            for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){points.push_back(x?hx:lx);points.push_back((y?hy:ly)*2);points.push_back((z?hz:lz)*3);}
            for(auto vertex:std::vector<std::uint64_t>{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5})triangles.push_back(base+vertex);};
        cube(1.5,6.5,1.5,6.5,-.5,9.5);
        const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
        DataTransaction tx;tx.outputs.push_back({mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)});
        Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"mesh thread-failure fixture failed");
        RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;RoiMeshParams params;params.mesh=mesh;request.params=params;
        Require(f.service.SetOperation(request).error==RoiError::InvalidRequest,"injected mesh thread failure was not reported");
    }
    {   // 裂纹行并行
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        std::vector<std::uint8_t> plane(729,100);for(int z=0;z<9;++z)for(int y=0;y<9;++y)plane[std::size_t(4+9*(y+9*z))]=0;
        Fixture f(grid,plane);RoiThresholdParams params;params.mode=RoiThresholdMode::Crack;
        // 两个沿 y 分布的种子让生长包围盒 gy>=2，进入裂纹的行并行分支。
        params.seeds={{4,2,4},{4,6,4}};
        params.crack=RoiCrackParams{};params.crack->type=RoiCrackType::Planar;params.crack->qualityThreshold=.25;
        RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
        const auto crackResult=f.service.SetOperation(request);
        if(crackResult.error!=RoiError::InvalidRequest)throw std::runtime_error("injected crack thread failure: "+std::to_string(int(crackResult.error))+" "+crackResult.message);
    }
}
void AdaptiveLineRandomAffine() {
    // 随机旋转/平移（保持正交，平面 Brush 的校验要求）下，块剔除结果必须与谓词逐体素一致；
    // 另加大坐标原点（1e6、1e7）情形，覆盖两次求逆与源坐标绝对量级的舍入。
    using Mat4=std::array<double,16>;
    const auto multiply=[](const Mat4& a,const Mat4& b){Mat4 r{};for(int i=0;i<4;++i)for(int j=0;j<4;++j)for(int k=0;k<4;++k)r[i*4+j]+=a[i*4+k]*b[k*4+j];return r;};
    std::uint64_t state=0x9e3779b97f4a7c15ULL;
    const auto next=[&]{state=state*6364136223846793005ULL+1442695040888963407ULL;return double((state>>33)&0x7fffffffu)/double(0x7fffffffu);};
    std::size_t nonEmpty=0,trials=0;
    for(const double origin:{0.0,1e6,1e7}){
        for(int trial=0;trial<5;++trial,++trials){
            GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};grid.origin={origin,origin,origin};
            Fixture f(grid,std::vector<std::uint8_t>(729,10));
            const double angle=next()*6.283185307179586,ca=std::cos(angle),sa=std::sin(angle);
            const double tilt=(next()-.5)*1.2,ct=std::cos(tilt),st=std::sin(tilt);
            const double radius=.5+next()*.6;
            const double tx=origin+4+(next()-.5)*2,ty=origin+4+(next()-.5)*2,tz=origin+4+(next()-.5)*2;
            Mat4 rx=roiIdentityMatrix;rx[5]=ct;rx[6]=-st;rx[9]=st;rx[10]=ct;
            Mat4 rz=roiIdentityMatrix;rz[0]=ca;rz[1]=-sa;rz[4]=sa;rz[5]=ca;
            Mat4 translate=roiIdentityMatrix;translate[3]=tx;translate[7]=ty;translate[11]=tz;
            const Mat4 matrix=multiply(translate,multiply(rz,rx));
            const auto pointInPlane=[&](double u,double v){std::array<double,3> p{};const double local[3]={radius*u,radius*v,0};
                for(int r=0;r<3;++r)p[r]=matrix[r*4]*local[0]+matrix[r*4+1]*local[1]+matrix[r*4+2]*local[2]+matrix[r*4+3];return p;};
            RoiPrimitive brush;brush.shape=RoiShape::Brush;brush.radius=radius;brush.height=1;brush.depth={-.6,.6};brush.localToSource=matrix;
            brush.path={pointInPlane(-1.5,0),pointInPlane(0,.5),pointInPlane(1.5,0),pointInPlane(1.5,1.2)};
            RoiAdaptiveParams adaptive;adaptive.searchDistanceMm=0;adaptive.smoothing=0;adaptive.lineRadiusMm=radius;adaptive.initialPrimitive=brush;
            RoiThresholdParams params;params.mode=RoiThresholdMode::AdaptiveLine;params.adaptive=adaptive;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto line=f.service.SetOperation(request);
            Require(line.error==RoiError::None && line.rois.size()==1,"random affine adaptive line failed");
            const auto result=f.Read(line.rois[0]);
            const auto predicate=RoiEvaluator::GetPreview(f.store.GetDataGraph(),line.rois[0].definition);
            Require(predicate.error==RoiError::None && predicate.roi,"random affine definition cannot be read");
            for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){
                const std::array<double,3> point{origin+static_cast<double>(x),origin+static_cast<double>(y),origin+static_cast<double>(z)};
                const bool expected=predicate.roi->GetContains(point);
                Require(result->GetContains(point)==expected,"random affine block pruning changed the predicate");
                if(expected)++nonEmpty;
            }
        }
    }
    Require(trials==15 && nonEmpty>0,"random affine fixtures produced no members");
}
void VgShapes() {
    Fixture f;const auto point=f.Create({{{4,4,4},1}});
    RoiMorphologyParams box;box.radius=1;box.unit=RoiRadiusUnit::Voxels;box.kernel=RoiMorphologyKernel::Box;
    auto request=f.Operation(point,box);request.output=RoiOutputMode::CreateNew;
    auto result=f.service.SetOperation(request);Require(result.error==RoiError::None && f.Count(result.rois.front())==27,"index Box kernel is not a 3-cube");
    box.kernel.reset();request.params=box;result=f.service.SetOperation(request);
    Require(result.error==RoiError::None && f.Count(result.rois.front())==7,"absent kernel changed the default sphere");
    box.kernel=RoiMorphologyKernel::Box;box.radius=2;box.unit=RoiRadiusUnit::Millimetres;request.params=box;result=f.service.SetOperation(request);
    Require(result.error==RoiError::None && f.Count(result.rois.front())==15,"physical Box ignored spacing");
    auto prepared=RoiService::GetOperation(f.store.GetDataGraph(),request);const auto signature=FeatureInternal::ComputeRoiPreparedSignature(request,prepared);box.kernel=RoiMorphologyKernel::Sphere;request.params=box;
    Require(f.service.SetOperationCommit(request,prepared,signature).error==RoiError::InvalidRequest,"prepared kernel shape was not bound to its candidate");
    box.kernel=static_cast<RoiMorphologyKernel>(255);request.params=box;
    Require(RoiService::GetOperation(f.store.GetDataGraph(),request).error==RoiError::InvalidRequest,"invalid kernel accepted");

    Fixture shear({1,.2,0,0,1,.3,0,0,1});const auto center=shear.Create({{{4,4,4},1}});
    box.kernel=RoiMorphologyKernel::Box;box.radius=3;request=shear.Operation(center,box);request.output=RoiOutputMode::CreateNew;result=shear.service.SetOperation(request);
    Require(result.error==RoiError::None,"sheared physical Box failed");const auto query=shear.Read(result.rois.front())->GetQuery();
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){
        const double dx=x-4,dy=y-4,dz=z-4;
        const bool expected=std::abs(dx+.4*dy)<=3 && std::abs(2*dy+.9*dz)<=3 && std::abs(3*dz)<=3;
        Require(query.query->GetContains({x+.4*y,2*y+.9*z,3.*z})==expected,"Box kernel differs from independent source-axis inequalities");
    }

    const auto make=[&](RoiPrimitive p,const char* name){RoiRequest req;req.metadata.name=name;req.definition={f.source,{{RoiNodeKind::Primitive,std::move(p)}}};
        const auto created=f.service.SetRoi(req);Require(created.error==RoiError::None && created.roi,"new shape creation failed");return *created.roi;};
    RoiPrimitive rounded;rounded.shape=RoiShape::RoundedRectangle;rounded.localToSource={3,0,0,4,0,6,0,8,0,0,3,12,0,0,0,1};rounded.depth={-1,1};rounded.roundedRectangle=RoiRoundedRectangleParams{{1,1},.5};
    const auto rectangle=make(rounded,"round");auto read=f.Read(rectangle);
    Require(read->GetContains({7,8,12}) && read->GetContains({4,8,15}) && !read->GetContains({7,14,12}),"rounded edges/corner or depth changed");
    const auto bounds=read->GetBounds();Require(bounds==std::array<double,6>{1,7,2,14,9,15},"rounded affine bounds are not conservative");
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){
        const double a=std::abs(x-4),b=std::abs(y-4);
        const bool xy=a<=3 && b<=3 && (a<=1.5 || b<=1.5 || (a-1.5)*(a-1.5)+(b-1.5)*(b-1.5)<=2.25);
        Require(read->GetContains({double(x),2.*y,3.*z})==(xy && z>=3 && z<=5),"rounded membership differs from independent quarter-circle truth");
    }
    Require(f.Count(rectangle)==111,"rounded reference selected count is not 111");

    RoiPrimitive cone;cone.shape=RoiShape::Cone;cone.origin={4,8,12};cone.normal={0,0,2};cone.radius=3;cone.height=6;
    const auto conical=make(cone,"cone");read=f.Read(conical);
    Require(read->GetContains({7,8,9}) && read->GetContains({4,8,15}) && !read->GetContains({6,8,12}) && !read->GetContains({4,8,15.01}),"cone base/tip or radius profile is wrong");
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){
        const int dx=x-4,dy=2*y-8,t=15-3*z;const bool expected=z>=3 && z<=5 && 4*(dx*dx+dy*dy)<=t*t;
        Require(read->GetContains({double(x),2.*y,3.*z})==expected,"cone membership differs from independent squared profile");
    }
    Require(f.Count(conical)==21,"cone reference selected count is not 21");
    RoiTransformParams transform;transform.sourceToTarget={-1,0,0,8,0,1,0,0,0,0,1,0,0,0,0,1};
    for(const auto& input:{rectangle,conical}){request=f.Operation(input,transform);request.output=RoiOutputMode::CreateNew;result=f.service.SetOperation(request);
        Require(result.error==RoiError::None && f.Count(result.rois.front())==f.Count(input),"new shape reflection lost analytic membership");}
    transform.sourceToTarget[0]=2;request=f.Operation(conical,transform);request.output=RoiOutputMode::CreateNew;
    Require(RoiService::GetOperation(f.store.GetDataGraph(),request).error==RoiError::UnsupportedRoi,"nonuniform cone must require explicit resampling");
    const auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{rectangle.revision,"ct"},{conical.revision,"ct"}});
    Fixture other;Require(archive.error==RoiError::None && archive.reader,"new shape archive unavailable");
    const auto restored=other.service.LoadArchiveReader(*archive.reader,{{"ct",other.source}});
    Require(restored.error==RoiError::None && restored.rois.size()==2,"new shape archive restore failed");
    for(const auto& roi:restored.rois){const auto& p=roi.definition.nodes.front().primitive;
        Require(other.Count(roi)==(p.shape==RoiShape::Cone?21:111),"new shape archive changed membership");
        if(p.shape==RoiShape::RoundedRectangle)Require(p.roundedRectangle && p.roundedRectangle->halfSize==std::array<double,2>{1,1} && p.roundedRectangle->radius==.5,"archive lost the corner radius");}
    // 非正方形的圆角应能保留物理圆弧，不只能对单位方形作非均匀拉伸。
    RoiPrimitive physical=rounded;physical.localToSource=roiIdentityMatrix;physical.localToSource[3]=4;physical.localToSource[7]=8;physical.localToSource[11]=12;
    physical.depth={-3,3};physical.roundedRectangle=RoiRoundedRectangleParams{{3,6},1.5};
    const auto circular=make(physical,"physical round");
    Require(f.Read(circular)->GetContains({6.5,13.5,12}) && !f.Read(circular)->GetContains({7,14,12}) && f.Count(circular)==123,"non-square rounded rectangle lost its circular corner radius");
    rounded.roundedRectangle=RoiRoundedRectangleParams{{1,1},1.1};Require(RoiEvaluator::GetDefinitionError({f.source,{{RoiNodeKind::Primitive,rounded}}})==RoiError::InvalidGeometry,"invalid corner radius accepted");
}

void VgAdaptive() {
    GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
    std::vector<std::uint8_t> values(729,0);
    for(int z=3;z<=5;++z)for(int y=3;y<=5;++y)for(int x=3;x<=5;++x)values[std::size_t(x+9*(y+9*z))]=100;
    Fixture f(grid,values);RoiPrimitive box;box.localToSource={3,0,0,4,0,3,0,4,0,0,3,4,0,0,0,1};
    RoiThresholdParams params;params.mode=RoiThresholdMode::AdaptiveRectangle;params.adaptive=RoiAdaptiveParams{};params.adaptive->initialPrimitive=box;params.adaptive->isoValue=50;
    RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;
    const auto run=[&](Fixture& fixture,const RoiThresholdParams& p){request.source=fixture.source;request.params=p;const auto result=fixture.service.SetOperation(request);
        if(result.error!=RoiError::None || result.rois.size()!=1)throw std::runtime_error("adaptive operation failed: "+std::to_string(int(result.error))+" "+result.message);return result.rois.front();};
    params.adaptive->iterations=0;Require(f.Count(run(f,params))==343,"zero adaptive depth must retain the initial 7-cube");
    params.adaptive->iterations=1;Require(f.Count(run(f,params))==125,"one boundary iteration must leave a 5-cube");
    params.adaptive->iterations=16;const auto core=run(f,params);Require(f.Count(core)==27,"adaptive iso boundary did not converge to the material cube");
    const auto read=f.Read(core);for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)
        Require(read->GetContains({double(x),double(y),double(z)})==(x>=3 && x<=5 && y>=3 && y<=5 && z>=3 && z<=5),"adaptive rectangle differs from the independent cube truth");

    // 等值面仍按原生整数比较，不将2^63-1先舍入为2^63。
    const DataRevisionRef wide{f.store.CreateDataEntityId(),1};auto raw=std::make_shared<std::vector<std::uint8_t>>(729*sizeof(std::uint64_t));
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){const std::uint64_t value=(std::uint64_t(1)<<63)-(x>=3 && x<=5 && y>=3 && y<=5 && z>=3 && z<=5?0:1);std::memcpy(raw->data()+std::size_t(x+9*(y+9*z))*sizeof(value),&value,sizeof(value));}
    DataTransaction wideTx;wideTx.outputs={{wide.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::UInt64,1,raw)}};
    Require(f.store.SetDataCommit(wideTx).status==DataCommitStatus::Succeeded,"adaptive wide source failed");
    const auto savedIso=params.adaptive->isoValue;params.adaptive->isoValue=std::ldexp(1.,63);request.source=wide;request.params=params;
    const auto wideResult=f.service.SetOperation(request);Require(wideResult.error==RoiError::None && f.Count(wideResult.rois.front())==27,"adaptive iso lost a uint64 threshold boundary");params.adaptive->isoValue=savedIso;

    std::vector<std::uint8_t> shell(729,0);
    for(int z=2;z<=6;++z)for(int y=2;y<=6;++y)for(int x=2;x<=6;++x)if(x==2 || x==6 || y==2 || y==6 || z==2 || z==6)shell[std::size_t(x+9*(y+9*z))]=100;
    shell[2+9*(4+9*4)]=0;Fixture opening(grid,shell);box.localToSource={4,0,0,4,0,4,0,4,0,0,4,4,0,0,0,1};params.adaptive->initialPrimitive=box;
    Require(opening.Count(run(opening,params))==97,"zero void control did not penetrate the shell opening");
    params.adaptive->voidSizeVoxels=1;Require(opening.Count(run(opening,params))==125,"void control failed to bridge the one-voxel opening");
    // 9³源域中的5³厚1壳有125-27=98成员；2×2口去4得94。
    // Void=1不得桥接长度2，外界可达内腔，最终仅94材料；单口97则封口保留125。
    for(int z=4;z<=5;++z)for(int y=4;y<=5;++y)shell[2+9*(y+9*z)]=0;
    Fixture wideOpening(grid,shell);params.adaptive->voidSizeVoxels=0;
    Require(wideOpening.Count(run(wideOpening,params))==94,"5-cube shell 2x2 opening Void0 must retain only 94 material cells");
    params.adaptive->voidSizeVoxels=1;const auto openResult=run(wideOpening,params);
    Require(wideOpening.Count(openResult)==94 && !wideOpening.Read(openResult)->GetContains({4,4,4}),"Void1 illegally closed the 2x2 opening");
    params.adaptive->voidSizeVoxels=.99;Require(wideOpening.Count(run(wideOpening,params))==94,"subvoxel Void illegally bridged an integer gap");

    std::vector<std::uint8_t> edge(729,0);for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=4;x<9;++x)edge[std::size_t(x+9*(y+9*z))]=100;
    Fixture step(grid,edge);RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.localToSource[11]=4;contour.contours={{{2.5,2},{6,2},{6,6},{2.5,6}}};
    params={};params.mode=RoiThresholdMode::AdaptivePolygon;params.adaptive=RoiAdaptiveParams{};params.adaptive->initialPrimitive=contour;
    const auto snapped=run(step,params);const auto polygon=step.Read(snapped);
    Require(!polygon->GetContains({2.75,4,4}) && polygon->GetContains({3.25,4,4}) && step.Count(snapped)==20,"polygon did not snap its left boundary to the local gradient peak");
    // A1修订：非零有限对比度按局部跨度归一，极小/极大幅值都应吸附x=3。
    for(const double amplitude:{1e-200,1e200}){
        const DataRevisionRef source{step.store.CreateDataEntityId(),1};auto bytes=std::make_shared<std::vector<std::uint8_t>>(729*sizeof(double));
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){const double value=x>=4?amplitude:0.;std::memcpy(bytes->data()+std::size_t(x+9*(y+9*z))*sizeof(double),&value,sizeof(double));}
        DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float64,1,bytes)}};
        Require(step.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"adaptive finite-amplitude source failed");
        request.source=source;request.params=params;const auto result=step.service.SetOperation(request);
        Require(result.error==RoiError::None && result.rois.size()==1,"finite-amplitude adaptive snap failed instead of a finite fallback/result");
        const auto candidate=step.Read(result.rois.front());
        Require(!candidate->GetContains({2.75,4,4}) && candidate->GetContains({3.25,4,4}),"adaptive finite-amplitude snap differs from gray-scale-invariant geometric truth");
        for(const auto& ring:candidate->GetDefinition().nodes.front().primitive.contours)for(const auto& point:ring)Require(std::isfinite(point[0]) && std::isfinite(point[1]),"adaptive snap published nonfinite controls");
    }
    params.adaptive->smoothing=1;Require(step.Read(run(step,params))->GetContains({2.75,4,4}),"high stiffness did not preserve the initial control line");
    std::vector<std::uint8_t> adjacent(729,0);for(int y=0;y<9;++y)for(int x=4;x<9;++x)adjacent[std::size_t(x+9*(y+9*5))]=100;
    Fixture otherSlice(grid,adjacent);params.adaptive->smoothing=0;params.adaptive->searchDistanceMm=2;
    Require(otherSlice.Read(run(otherSlice,params))->GetContains({2.75,4,4}),"2D adaptive curve incorrectly snapped to an edge in a neighbouring slice");
    params.adaptive->searchDistanceMm=1;
    params.mode=RoiThresholdMode::AdaptiveLine;params.adaptive->smoothing=0;params.adaptive->lineRadiusMm=.6;contour.contours={{{2.5,2},{2.5,6}}};params.adaptive->initialPrimitive=contour;
    const auto line=run(step,params);Require(step.Count(line)==5,"adaptive line selected the wrong snapped stroke width");
    const auto lineRead=step.Read(line);for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)
        Require(lineRead->GetContains({double(x),double(y),double(z)})==(x==3 && y>=2 && y<=6 && z==4),"adaptive line differs from the independent one-column stroke");
    params.adaptive->edgeThreshold=1000;Require(step.Count(run(step,params))==10,"edge threshold failed to reject weak edge snapping");

    std::vector<std::uint8_t> plane(729,100);for(int z=0;z<9;++z)for(int y=0;y<9;++y)plane[4+9*(y+9*z)]=0;
    Fixture planar(grid,plane);params={};params.mode=RoiThresholdMode::Crack;params.seeds={{4,4,4}};params.crack=RoiCrackParams{};params.crack->qualityThreshold=.25;
    params.crack->type=RoiCrackType::Planar;Require(planar.Count(run(planar,params))==81,"planar criterion failed on a dark plane");
    params.crack->type=RoiCrackType::Linear;Require(planar.Count(run(planar,params))==1,"linear criterion incorrectly accepted a planar gradient tensor");
    params.crack->type=RoiCrackType::Free;Require(planar.Count(run(planar,params))==81,"free crack criterion lost the connected dark plane");
    std::vector<std::uint8_t> tube(729,100);for(int z=0;z<9;++z)tube[4+9*(4+9*z)]=0;Fixture linear(grid,tube);
    params.crack->type=RoiCrackType::Linear;Require(linear.Count(run(linear,params))==9,"linear criterion failed on a dark channel");
    params.crack->type=RoiCrackType::Planar;Require(linear.Count(run(linear,params))==1,"planar criterion incorrectly accepted a line tensor");
    params.crack->type=RoiCrackType::Linear;params.crack->indexBounds=std::array<int,6>{4,4,4,4,2,6};
    const auto seed=linear.Create({{{4,4,4},1}});params.crack->seedRoi=seed.revision;params.seeds.clear();const auto limited=run(linear,params);
    Require(linear.Count(limited)==5,"crack limiting box did not use inclusive source indices");
    const auto stored=linear.store.GetDataGraph().view->GetData(limited.revision);
    Require(stored && std::any_of(stored->inputs.begin(),stored->inputs.end(),[&](const auto& input){return input.source==seed.revision;}),"crack seed ROI was not retained as an input");
    request.source=linear.source;request.params=params;const auto before=linear.store.GetDataGraph().commitId;auto prepared=RoiService::GetOperation(linear.store.GetDataGraph(),request);const auto signature=FeatureInternal::ComputeRoiPreparedSignature(request,prepared);
    params.crack->qualityThreshold=.5;request.params=params;
    Require(linear.service.SetOperationCommit(request,prepared,signature).error==RoiError::InvalidRequest && linear.store.GetDataGraph().commitId==before,"crack candidate accepted altered quality controls");
    // T2: 每个批3新增adaptive/crack字段独立篡改；拒绝且commitId不变。
    const auto checkTamper=[&](Fixture& fixture,const RoiThresholdParams& base,const RoiThresholdParams& altered,const char* field){
        RoiOperationRequest original;original.source=fixture.source;original.output=RoiOutputMode::CreateNew;original.params=base;
        const auto candidate=RoiService::GetOperation(fixture.store.GetDataGraph(),original);Require(candidate.error==RoiError::None,"signature baseline preparation failed");
        const auto signature=FeatureInternal::ComputeRoiPreparedSignature(original,candidate);
        const auto commit=fixture.store.GetDataGraph().commitId;original.params=altered;
        if(fixture.service.SetOperationCommit(original,candidate,signature).error!=RoiError::InvalidRequest || fixture.store.GetDataGraph().commitId!=commit)throw std::runtime_error(std::string("unsigned batch3 parameter: ")+field);
    };
    RoiThresholdParams adaptiveBase;adaptiveBase.mode=RoiThresholdMode::AdaptivePolygon;adaptiveBase.adaptive=RoiAdaptiveParams{};adaptiveBase.adaptive->initialPrimitive=contour;
    // polygon baseline must have a closed ring (the earlier line fixture has two points).
    adaptiveBase.adaptive->initialPrimitive->contours={{{2.5,2},{6,2},{6,6},{2.5,6}}};
    for(int field=0;field<8;++field){auto changed=adaptiveBase;auto& p=*changed.adaptive;
        switch(field){case 0:p.isoValue=1;break;case 1:p.iterations=1;break;case 2:p.voidSizeVoxels=1;break;case 3:p.searchDistanceMm=2;break;case 4:p.edgeThreshold=1;break;case 5:p.smoothing=.5;break;case 6:p.lineRadiusMm=.7;break;case 7:p.initialPrimitive->contours[0][0][0]+=.1;break;}
        checkTamper(step,adaptiveBase,changed,"adaptive field");}
    auto crackBase=params;crackBase.crack->qualityThreshold=.25;const auto otherSeed=linear.Create({{{4,4,3},1}});
    for(int field=0;field<4;++field){auto changed=crackBase;auto& p=*changed.crack;
        switch(field){case 0:p.type=RoiCrackType::Free;break;case 1:p.qualityThreshold=.5;break;case 2:(*p.indexBounds)[4]=1;break;case 3:p.seedRoi=otherSeed.revision;break;}
        checkTamper(linear,crackBase,changed,"crack field");}
    unsigned checkpoints=0;request.getCancelled=[&]{return ++checkpoints>3;};
    // 仅证明取消被接受；第4次回调不能证明已经进入Crack BFS。
    Require(RoiService::GetOperation(linear.store.GetDataGraph(),request).error==RoiError::Cancelled && checkpoints>3,"crack preparation did not accept cancellation");
}

void VgAdaptiveGrayScale(){
    GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};Fixture f(grid,std::vector<std::uint8_t>(729,0));
    RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.localToSource[11]=4;contour.contours={{{2.5,2},{6,2},{6,6},{2.5,6}}};
    std::vector<bool> first;
    for(const auto& transition:std::vector<std::pair<double,double>>{{0,100},{0,1e-8},{1e12,100},{7,0}}){
        const auto base=transition.first,delta=transition.second;const DataRevisionRef source{f.store.CreateDataEntityId(),1};auto bytes=std::make_shared<std::vector<std::uint8_t>>(729*sizeof(double));
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){const double value=base+(x>=4?delta:0);std::memcpy(bytes->data()+std::size_t(x+9*(y+9*z))*sizeof(double),&value,sizeof(double));}
        DataTransaction tx;tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::Float64,1,bytes)}};Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"scale-invariant source publication failed");
        RoiThresholdParams params;params.mode=RoiThresholdMode::AdaptivePolygon;params.adaptive=RoiAdaptiveParams{};params.adaptive->initialPrimitive=contour;
        RoiOperationRequest request;request.source=source;request.output=RoiOutputMode::CreateNew;request.params=params;const auto result=f.service.SetOperation(request);
        Require(result.error==RoiError::None && result.rois.size()==1,"scale/offset adaptive preparation failed");const auto read=f.Read(result.rois.front());
        Require(read->GetContains({2.75,4,4})==(delta==0) && read->GetContains({3.25,4,4}),"gray scale/offset changed snap position or flat data moved the input");
        std::vector<bool> members;unsigned count=0;
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){const bool expected=x>=3 && x<=6 && y>=2 && y<=6 && z==4;const bool selected=read->GetContains({double(x),double(y),double(z)});Require(selected==expected,"adaptive scale/offset differs from independent 20-voxel rectangle");members.push_back(selected);count+=selected;}
        Require(count==20,"adaptive scale/offset rectangle lost members");if(first.empty())first=members;else Require(first==members,"gray scale/offset changed the member set");
        for(const auto& ring:read->GetDefinition().nodes.front().primitive.contours)for(const auto& point:ring)Require(std::isfinite(point[0]) && std::isfinite(point[1]),"flat/offset adaptive data produced nonfinite geometry");
    }
}

void VgPresentation(){
    Fixture f;const auto original=f.Create({{{2,3,4},1},{{6,7,8},1}});RoiRequest set;set.action=RoiAction::SetMetadata;set.expectedRoi=original.revision;set.metadata=original.metadata;
    set.metadata.presentation=RoiPresentationSettings{};set.metadata.presentation->volumeEnabled=true;set.metadata.presentation->colour={.1,.2,.3};set.metadata.presentation->opacityScale=.4;set.metadata.presentation->boundary=RoiBoundaryDisplay::Off;
    auto result=f.service.SetRoi(set);Require(result.error==RoiError::None && result.roi && result.roi->revision==original.revision,"presentation must not change geometry revision");
    const auto verify=[](const RoiMetadata& metadata){Require(metadata.presentation && metadata.presentation->volumeEnabled && metadata.presentation->colour==std::array<double,3>{.1,.2,.3} && metadata.presentation->opacityScale==.4 && metadata.presentation->boundary==RoiBoundaryDisplay::Off,"presentation metadata was dropped or altered");};verify(result.roi->metadata);
    set.metadata.presentation.reset();set.metadata.name="legacy-name-update";result=f.service.SetRoi(set);Require(result.error==RoiError::None,"legacy metadata update failed");verify(result.roi->metadata);
    const auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{original.revision,"ct"}});Require(archive.error==RoiError::None && archive.reader,"presentation archive failed");verify(archive.reader->GetMetadata().rois.front().metadata);
    Fixture target;const auto loaded=target.service.LoadArchiveReader(*archive.reader,{{"ct",target.source}});Require(loaded.error==RoiError::None && loaded.rois.size()==1,"presentation archive restore failed");verify(loaded.rois.front().metadata);Require(target.Count(loaded.rois.front())==2,"presentation archive changed membership");
    const auto before=f.store.GetDataGraph().commitId;set.metadata.presentation=RoiPresentationSettings{};set.metadata.presentation->opacityScale=std::numeric_limits<double>::quiet_NaN();Require(f.service.SetRoi(set).error==RoiError::InvalidRequest && f.store.GetDataGraph().commitId==before,"nonfinite presentation committed");
    RoiArchiveTestReader bad(archive.reader);bad.metadata.rois.front().metadata.presentation->colour[0]=2;const auto stable=target.store.GetDataGraph().commitId;
    Require(target.service.LoadArchiveReader(bad,{{"ct",target.source}}).error==RoiError::InvalidRequest && target.store.GetDataGraph().commitId==stable,"invalid archived display settings partially committed");
}

void RefinementAxisPermutation(int axis) {
    const auto normOrder=RoiOperationDiagnostics::CompareRefinementGradientNorm;
    Require(normOrder({3,3,0},{4,0,0})>0 && normOrder({4,0,0},{3,3,0})<0,"exact gradient norm must rank sqrt(18) above 4");
    Require(normOrder({3,4,0},{0,0,5})==0,"exact gradient norm must preserve the 3-4-5 equality");
    for(const int power:{-1000,1000}){const auto unit=std::ldexp(1.,power);
        Require(normOrder({3*unit,3*unit,0},{4*unit,0,0})>0,"exact gradient norm lost 18>16 under binary scale");
        Require(normOrder({0,3*unit,3*unit},{0,0,4*unit})>0,"exact gradient norm depends on component permutation");}
    const auto maximum=std::numeric_limits<double>::max();Require(normOrder({maximum,maximum,0},{maximum,maximum*.5,maximum*.5})>0,"exact gradient norm overflowed the finite-binary64 square bound");
    const std::uint64_t tiny3bits=3,tiny4bits=4;double tiny3=0,tiny4=0;std::memcpy(&tiny3,&tiny3bits,sizeof(double));std::memcpy(&tiny4,&tiny4bits,sizeof(double));
    Require(normOrder({tiny3,tiny3,0},{tiny4,0,0})>0,"exact gradient norm truncated subnormal squares");
    bool rejected=false;try{(void)normOrder({std::numeric_limits<double>::infinity(),0,0},{0,0,0});}catch(RoiError error){rejected=error==RoiError::InvalidGeometry;}
    Require(rejected,"nonfinite gradient order must explicitly fail");
    GridGeometry3D grid;grid.extent={0,2,0,2,0,2};grid.dimensions={3,3,3};grid.spacing={1,1,1};grid.dimensions[axis]=9;grid.extent[axis*2+1]=8;
    std::vector<std::uint8_t> values(81,0);std::vector<RoiVoxel> initial;
    for(int z=0;z<grid.dimensions[2];++z)for(int y=0;y<grid.dimensions[1];++y)for(int x=0;x<grid.dimensions[0];++x){
        const std::array<int,3> i{x,y,z};values[std::size_t(x+grid.dimensions[0]*(y+grid.dimensions[1]*z))]=i[axis]>=2 && i[axis]<=6?100:0;
        if(i[axis]>=2 && i[axis]<=4)initial.push_back({{x,y,z},1});}
    Fixture fixture(grid,values);const auto input=fixture.Create(initial);Require(fixture.Count(input)==27,"axis fixture input must contain exactly 27 voxels");
    RoiMorphologyParams params;params.operation=RoiMorphologyOperation::Refinement;params.refinement=RoiRefinementParams{2,0};
    auto request=fixture.Operation(input,params);request.output=RoiOutputMode::CreateNew;const auto result=fixture.service.SetOperation(request);
    Require(result.error==RoiError::None && result.rois.size()==1,"axis refinement operation failed");const auto count=fixture.Count(result.rois.front());
    std::cout<<"refinement-axis="<<char('X'+axis)<<" initial=27 selected="<<count<<" expected=45\n";
    Require(count==45,"axis-permuted refinement must contain the independent 5x3x3=45 cells");const auto read=fixture.Read(result.rois.front());
    for(int z=0;z<grid.dimensions[2];++z)for(int y=0;y<grid.dimensions[1];++y)for(int x=0;x<grid.dimensions[0];++x){const std::array<int,3> i{x,y,z};
        Require(read->GetContains({double(x),double(y),double(z)})==(i[axis]>=2 && i[axis]<=6),"axis refinement differs from the independent gray-slab membership");}
    params.refinement->gradientThreshold=1000;request.params=params;auto unchanged=fixture.service.SetOperation(request);
    Require(unchanged.error==RoiError::None && fixture.Count(unchanged.rois.front())==27,"axis high threshold changed the 27-voxel input");
    params.refinement->gradientThreshold=0;params.refinement->searchDistanceMm=0;request.params=params;unchanged=fixture.service.SetOperation(request);
    Require(unchanged.error==RoiError::None && fixture.Count(unchanged.rois.front())==27,"axis zero search changed the 27-voxel input");
}

void MeshRowSweepMatchesVoxel() {
    // mesh 行扫描快路 vs 逐体素原路径：闭合网格 × Interior/Layer × 有效性掩码。
    struct MeshCase final {const char* name;std::vector<double> points;std::vector<std::uint64_t> triangles;};
    const auto boxPoints=[](double x0,double x1,double y0,double y1,double z0,double z1){
        return std::vector<double>{x0,y0,z0, x1,y0,z0, x1,y1,z0, x0,y1,z0, x0,y0,z1, x1,y0,z1, x1,y1,z1, x0,y1,z1};};
    const std::vector<std::uint64_t> boxTriangles{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5};
    const auto octahedron=[](double cx,double cy,double cz,double r){
        return std::vector<double>{cx-r,cy,cz, cx+r,cy,cz, cx,cy-r,cz, cx,cy+r,cz, cx,cy,cz-r, cx,cy,cz+r};};
    const std::vector<std::uint64_t> octaTriangles{0,2,4, 2,1,4, 1,3,4, 3,0,4, 2,0,5, 1,2,5, 3,1,5, 0,3,5};
    auto tiltedPoints=boxPoints(1,7,1,7,1,7);
    {   // 绕 z 轴 30°、再绕 x 轴 15°，中心 (4,4,4)。
        const double ca=std::cos(0.5235987755982988),sa=std::sin(0.5235987755982988);
        const double cb=std::cos(0.2617993877991494),sb=std::sin(0.2617993877991494);
        for(std::size_t k=0;k<tiltedPoints.size();k+=3){
            double x=tiltedPoints[k]-4,y=tiltedPoints[k+1]-4,z=tiltedPoints[k+2]-4;
            const double xr=ca*x-sa*y,yr=sa*x+ca*y;
            tiltedPoints[k]=4+xr;tiltedPoints[k+1]=4+(cb*yr-sb*z);tiltedPoints[k+2]=4+(sb*yr+cb*z);
        }
    }
    // 射线过顶点：四面体一个顶点恰在体素 (1,2,3) 的固定射线上（t=3）。
    const double rayDir[3]={1,0.3713906763541037,0.529173652};
    std::vector<double> vertexRay{1+3*rayDir[0],2+3*rayDir[1],3+3*rayDir[2], 5.1,3.2,3.4, 3.2,4.4,3.6, 3.9,2.4,5.3};
    const std::vector<std::uint64_t> tetraTriangles{0,2,1, 0,1,3, 0,3,2, 1,2,3};
    const std::array<MeshCase,4> cases{{
        {"aligned",boxPoints(0,8,0,8,0,8),boxTriangles},
        {"tilted",tiltedPoints,boxTriangles},
        {"octahedron",octahedron(4.2,4.4,4.1,5.3),octaTriangles},
        {"vertex-ray",std::move(vertexRay),tetraTriangles}}};
    // 对齐/倾斜网格使用 9x9x9、spacing 1：体素中心落在盒面时覆盖 distance==0 规则。
    for(const auto& meshCase:cases){
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        Fixture f(grid,std::vector<std::uint8_t>(729,10));
        const auto& points=meshCase.points;const auto& triangles=meshCase.triangles;
        const auto run=[&](const RoiMeshParams& params)->std::vector<std::uint8_t>{
            const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
            DataTransaction tx;tx.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)}};
            Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"mesh row-sweep fixture failed");
            RoiMeshParams selection=params;selection.mesh=mesh;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=selection;
            const auto made=f.service.SetOperation(request);
            Require(made.error==RoiError::None && made.rois.size()==1,"mesh row-sweep operation failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;
            r.region={{0,0,0},{std::size_t(grid.dimensions[0]),std::size_t(grid.dimensions[1]),std::size_t(grid.dimensions[2])}};
            const auto mask=read->GetMaskChunk(r);Require(mask.error==RoiError::None,"mesh row-sweep mask read failed");return mask.values;};
        for(const int mode:{0,1,2}){
            RoiMeshParams params;params.mode=mode==0?RoiMeshMode::Interior:RoiMeshMode::Layer;
            params.inward=.9;params.outward=1.4;params.hasOrientation=mode==2;
            RoiOperationDiagnostics::SetMeshRowSweepDisabled(false);const auto fast=run(params);
            RoiOperationDiagnostics::SetMeshRowSweepDisabled(true);const auto slow=run(params);
            RoiOperationDiagnostics::SetMeshRowSweepDisabled(false);
            Require(fast==slow,"mesh row sweep differs from the per-voxel path");
        }
        // 有效性掩码：行扫描与逐体素对无效格的跳过必须一致。
        std::vector<std::uint8_t> mask(729,1);for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)if((x*3+y*5+z*7)%5==0)mask[std::size_t(x+9*(y+9*z))]=0;
        Fixture masked(grid,std::vector<std::uint8_t>(729,10),std::make_shared<const std::vector<std::uint8_t>>(std::move(mask)));
        RoiMeshParams params;params.mode=RoiMeshMode::Interior;
        const auto runMasked=[&](const RoiMeshParams& selection)->std::vector<std::uint8_t>{
            const DataRevisionRef mesh{masked.store.CreateDataEntityId(),1};
            DataTransaction tx;tx.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)}};
            Require(masked.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"masked mesh fixture failed");
            RoiMeshParams withMesh=selection;withMesh.mesh=mesh;
            RoiOperationRequest request;request.source=masked.source;request.output=RoiOutputMode::CreateNew;request.params=withMesh;
            const auto made=masked.service.SetOperation(request);Require(made.error==RoiError::None && made.rois.size()==1,"masked mesh operation failed");
            auto read=masked.Read(made.rois.front());RoiMaskRequest r;
            r.region={{0,0,0},{9,9,9}};const auto maskRead=read->GetMaskChunk(r);
            Require(maskRead.error==RoiError::None,"masked mesh mask read failed");return maskRead.values;};
        RoiOperationDiagnostics::SetMeshRowSweepDisabled(false);const auto fastMasked=runMasked(params);
        RoiOperationDiagnostics::SetMeshRowSweepDisabled(true);const auto slowMasked=runMasked(params);
        RoiOperationDiagnostics::SetMeshRowSweepDisabled(false);
        Require(fastMasked==slowMasked,"masked mesh row sweep differs from the per-voxel path");
    }
    {   // 行落在三角形平面内（dt==0 共面行）：开放面片只适用 Layer，行扫描/逐体素必须一致。
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        Fixture f(grid,std::vector<std::uint8_t>(729,10));
        const std::vector<double> points{2,4,2, 6,4,2, 6,4,6, 2,4,6};
        const std::vector<std::uint64_t> triangles{0,1,2, 0,2,3};
        const auto runOpen=[&](bool disabled)->std::vector<std::uint8_t>{
            RoiOperationDiagnostics::SetMeshRowSweepDisabled(disabled);
            const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
            DataTransaction tx;tx.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)}};
            Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"open plane fixture failed");
            RoiMeshParams params;params.mode=RoiMeshMode::Layer;params.inward=1.5;params.outward=1.5;params.mesh=mesh;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);Require(made.error==RoiError::None && made.rois.size()==1,"open plane layer failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto maskRead=read->GetMaskChunk(r);Require(maskRead.error==RoiError::None,"open plane mask failed");return maskRead.values;};
        const auto fastOpen=runOpen(false);const auto slowOpen=runOpen(true);
        RoiOperationDiagnostics::SetMeshRowSweepDisabled(false);
        Require(fastOpen==slowOpen,"coplanar-row mesh sweep differs from the per-voxel path");
    }
    {   // 近平行平面 + 超大层厚：距离带端点会超出 int64（复核 F2 的 clamp）；
        // 三角形含体素 (0,0,0)，行内零距离规则（复核 F3）同时被覆盖。
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={.001,.001,.001};
        Fixture f(grid,std::vector<std::uint8_t>(729,10));
        const std::vector<double> points{0,0,0, .008,8e-21,0, 0,.008,.008};
        const std::vector<std::uint64_t> triangles{0,1,2};
        const auto runNear=[&](bool disabled)->std::vector<std::uint8_t>{
            RoiOperationDiagnostics::SetMeshRowSweepDisabled(disabled);
            const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
            DataTransaction tx;tx.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)}};
            Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"near-parallel fixture failed");
            RoiMeshParams params;params.mode=RoiMeshMode::Layer;params.inward=1.0;params.outward=1.0;params.mesh=mesh;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);Require(made.error==RoiError::None && made.rois.size()==1,"near-parallel layer failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto maskRead=read->GetMaskChunk(r);Require(maskRead.error==RoiError::None,"near-parallel mask failed");return maskRead.values;};
        const auto fastNear=runNear(false);const auto slowNear=runNear(true);
        RoiOperationDiagnostics::SetMeshRowSweepDisabled(false);
        Require(fastNear==slowNear,"near-parallel huge-band layer differs from the per-voxel path");
    }
    {   // >512 三角形：距离查询的 4 叉 QBVH 与二分 BVH 逐体素一致（Layer 走逐体素阈值距离）。
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        Fixture f(grid,std::vector<std::uint8_t>(729,10));
        const int nu=20,nv=20;const double cx=4,cy=4,cz=4,radius=3;
        std::vector<double> points;std::vector<std::uint64_t> tris;
        const auto ring=[&](int i,int j){return std::uint64_t(1)+std::uint64_t(i-1)*nv+std::uint64_t((j+nv)%nv);};
        points.insert(points.end(),{cx,cy,cz-radius});
        for(int i=1;i<nu;++i){const double theta=3.14159265358979323846*double(i)/nu;
            for(int j=0;j<nv;++j){const double phi=2.0*3.14159265358979323846*double(j)/nv;
                points.insert(points.end(),{cx+radius*std::sin(theta)*std::cos(phi),cy+radius*std::sin(theta)*std::sin(phi),cz+radius*std::cos(theta)});}}
        const std::uint64_t north=1+std::uint64_t(nu-1)*nv;
        points.insert(points.end(),{cx,cy,cz+radius});
        for(int j=0;j<nv;++j)tris.insert(tris.end(),{0,ring(1,j),ring(1,j+1)});
        for(int i=1;i<nu-1;++i)for(int j=0;j<nv;++j){
            tris.insert(tris.end(),{ring(i,j),ring(i,j+1),ring(i+1,j+1)});
            tris.insert(tris.end(),{ring(i,j),ring(i+1,j+1),ring(i+1,j)});}
        for(int j=0;j<nv;++j)tris.insert(tris.end(),{ring(nu-1,j),north,ring(nu-1,j+1)});
        const auto runSphere=[&](bool quadDisabled)->std::vector<std::uint8_t>{
            RoiOperationDiagnostics::SetMeshQuadTreeDisabled(quadDisabled);
            const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
            DataTransaction tx;tx.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,tris)}};
            Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"sphere quad fixture failed");
            RoiMeshParams params;params.mode=RoiMeshMode::Layer;params.inward=1.5;params.outward=1.5;params.mesh=mesh;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);Require(made.error==RoiError::None && made.rois.size()==1,"sphere quad layer failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto maskRead=read->GetMaskChunk(r);Require(maskRead.error==RoiError::None,"sphere quad mask failed");return maskRead.values;};
        const auto quadOn=runSphere(false);const auto quadOff=runSphere(true);
        RoiOperationDiagnostics::SetMeshQuadTreeDisabled(false);
        Require(quadOn==quadOff,"distance QBVH differs from the binary BVH");
        // 有方向约束 + >512 三角形：射线奇偶 + 零距离 + 阈值距离的组合路径也要一致。
        const auto runSphereOriented=[&](bool quadDisabled)->std::vector<std::uint8_t>{
            RoiOperationDiagnostics::SetMeshQuadTreeDisabled(quadDisabled);
            const DataRevisionRef orientedMesh{f.store.CreateDataEntityId(),1};
            DataTransaction orientedTx;orientedTx.outputs={{orientedMesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,tris)}};
            Require(f.store.SetDataCommit(orientedTx).status==DataCommitStatus::Succeeded,"oriented sphere fixture failed");
            RoiMeshParams params;params.mode=RoiMeshMode::Layer;params.inward=1.0;params.outward=2.0;params.hasOrientation=true;params.mesh=orientedMesh;
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);Require(made.error==RoiError::None && made.rois.size()==1,"oriented sphere layer failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto maskRead=read->GetMaskChunk(r);Require(maskRead.error==RoiError::None,"oriented sphere mask failed");return maskRead.values;};
        const auto orientedOn=runSphereOriented(false);const auto orientedOff=runSphereOriented(true);
        RoiOperationDiagnostics::SetMeshQuadTreeDisabled(false);
        Require(orientedOn==orientedOff,"oriented layer QBVH differs from the binary BVH");
    }
}
void ReviewRound2Fixes() {
    // 裂纹分块 CCL：不同 worker 数逐位一致；分块 CCL 线程创建失败与取消注入（复核 F1/F8 相关路径）。
    {
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        Fixture f(grid,std::vector<std::uint8_t>(729,0));   // 均匀灰度：谓词恒真，CCL 覆盖全部 z
        RoiThresholdParams params;params.mode=RoiThresholdMode::Crack;params.seeds={{4,4,4}};
        params.crack=RoiCrackParams{};params.crack->type=RoiCrackType::Planar;params.crack->qualityThreshold=.25;
        const auto run=[&](std::size_t workers)->std::vector<std::uint8_t>{
            struct Guard final {~Guard(){RoiOperationDiagnostics::SetParallelWorkerCountForTesting(0);}} guard;
            RoiOperationDiagnostics::SetParallelWorkerCountForTesting(workers);
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);
            Require(made.error==RoiError::None && made.rois.size()==1,"crack worker-count fixture failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto mask=read->GetMaskChunk(r);Require(mask.error==RoiError::None,"crack worker-count mask failed");return mask.values;};
        const auto serial=run(1);const auto parallel=run(4);const auto many=run(12);
        Require(serial==parallel && serial==many,"crack chunked CCL differs across worker counts");
        {   // 分块 CCL 池线程创建失败（site 5）：谓词阶段（site 4）不注入。
            struct Site final {~Site(){RoiOperationDiagnostics::SetParallelThreadCreateFailure(false);RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(-1);}} site;
            RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(5);
            RoiOperationDiagnostics::SetParallelThreadCreateFailure(true);
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            Require(f.service.SetOperation(request).error==RoiError::InvalidRequest,"injected chunk-pool thread failure was not reported");
        }
        {   // 取消：分块 CCL 在块内按 z 片轮询共享停止标志（复核 F1）。
            RoiOperationRequest request;request.source=f.source;request.output=RoiOutputMode::CreateNew;request.params=params;
            request.getCancelled=[](){return true;};
            Require(f.service.SetOperation(request).error==RoiError::Cancelled,"crack chunked cancellation was not reported");
        }
    }
    {   // 生长位图包围盒裁剪前后逐体素一致（复核 §4 生长位图）。
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        std::vector<std::uint8_t> values(729);
        for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x)values[std::size_t(x+9*(y+9*z))]=static_cast<std::uint8_t>(60+x*5+y*2+z*3);
        Fixture f(grid,values);
        RoiPrimitive box;box.shape=RoiShape::Box;box.localToSource={2.5,0,0,4,0,2.5,0,4,0,0,2.5,4,0,0,0,1};
        RoiRequest rr;rr.definition={f.source,{{RoiNodeKind::Primitive,box}}};rr.metadata.name="grow-box-target";
        const auto saved=f.service.SetRoi(rr);Require(saved.error==RoiError::None && saved.roi,"grow box target");
        RoiThresholdParams params;params.mode=RoiThresholdMode::SeedGrow;params.seeds={{4,4,4}};
        RoiGrowParams g;g.mode=RoiGrowMode::Dynamic;g.tolerancePercent=25;params.grow=g;
        const auto run=[&](bool full)->std::vector<std::uint8_t>{
            RoiOperationDiagnostics::SetGrowBoxDisabled(full);
            RoiOperationRequest request;request.source=f.source;request.target=saved.roi->revision;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);
            Require(made.error==RoiError::None && made.rois.size()==1,"grow box fixture failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto mask=read->GetMaskChunk(r);Require(mask.error==RoiError::None,"grow box mask failed");return mask.values;};
        const auto clipped=run(false);const auto full=run(true);
        RoiOperationDiagnostics::SetGrowBoxDisabled(false);
        Require(clipped==full,"grow bitmap bbox changed the result");
    }
    {   // Mesh 目标位图包围盒裁剪前后逐体素一致（复核 §4 mesh 目标位图）。
        GridGeometry3D grid;grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={1,1,1};
        Fixture f(grid,std::vector<std::uint8_t>(729,10));
        const std::vector<double> points{0,0,0, 8,0,0, 8,8,0, 0,8,0, 0,0,8, 8,0,8, 8,8,8, 0,8,8};
        const std::vector<std::uint64_t> triangles{0,2,3,0,3,1,4,5,7,4,7,6,0,1,5,0,5,4,2,6,7,2,7,3,0,4,6,0,6,2,1,3,7,1,7,5};
        const DataRevisionRef mesh{f.store.CreateDataEntityId(),1};
        DataTransaction tx;tx.outputs={{mesh.entityId,0,DataTypes::surfaceMesh,{},std::make_shared<const SurfaceMeshPayload>(points,triangles)}};
        Require(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"mesh bbox fixture failed");
        RoiPrimitive box;box.shape=RoiShape::Box;box.localToSource={3,0,0,4,0,3,0,4,0,0,3,4,0,0,0,1};
        RoiRequest rr;rr.definition={f.source,{{RoiNodeKind::Primitive,box}}};rr.metadata.name="mesh-bbox-target";
        const auto saved=f.service.SetRoi(rr);Require(saved.error==RoiError::None && saved.roi,"mesh bbox target");
        RoiMeshParams params;params.mesh=mesh;params.mode=RoiMeshMode::Interior;
        const auto run=[&](bool full)->std::vector<std::uint8_t>{
            RoiOperationDiagnostics::SetMeshTargetBoxDisabled(full);
            RoiOperationRequest request;request.source=f.source;request.target=saved.roi->revision;request.output=RoiOutputMode::CreateNew;request.params=params;
            const auto made=f.service.SetOperation(request);
            Require(made.error==RoiError::None && made.rois.size()==1,"mesh bbox fixture failed");
            auto read=f.Read(made.rois.front());RoiMaskRequest r;r.region={{0,0,0},{9,9,9}};
            const auto mask=read->GetMaskChunk(r);Require(mask.error==RoiError::None,"mesh bbox mask failed");return mask.values;};
        const auto clipped=run(false);const auto full=run(true);
        RoiOperationDiagnostics::SetMeshTargetBoxDisabled(false);
        Require(clipped==full,"mesh target bitmap bbox changed the result");
    }
}
void VgBoundary() {    GridGeometry3D grid;grid.extent={0,8,0,2,0,2};grid.dimensions={9,3,3};grid.spacing={1,1,1};
    std::vector<std::uint8_t> values(81,0);for(int z=0;z<3;++z)for(int y=0;y<3;++y)for(int x=2;x<=6;++x)values[std::size_t(x+9*(y+3*z))]=100;
    Fixture f(grid,values);std::vector<RoiVoxel> initial;for(int z=0;z<3;++z)for(int y=0;y<3;++y)for(int x=2;x<=4;++x)initial.push_back({{x,y,z},1});
    const auto input=f.Create(initial);RoiMorphologyParams refine;refine.operation=RoiMorphologyOperation::Refinement;refine.refinement=RoiRefinementParams{2,0};
    auto request=f.Operation(input,refine);request.output=RoiOutputMode::CreateNew;auto result=f.service.SetOperation(request);
    Require(result.error==RoiError::None && result.rois.size()==1,"refinement operation failed");const auto read=f.Read(result.rois.front());
    for(int z=0;z<3;++z)for(int y=0;y<3;++y)for(int x=0;x<9;++x)
        Require(read->GetContains({double(x),double(y),double(z)})==(x>=2 && x<=6),"refinement did not move to the independently defined gray edge");
    refine.refinement->gradientThreshold=1000;request.params=refine;result=f.service.SetOperation(request);
    Require(result.error==RoiError::None && f.Count(result.rois.front())==27,"high refinement threshold changed an unproven boundary");
    refine.refinement->searchDistanceMm=0;request.params=refine;result=f.service.SetOperation(request);
    Require(result.error==RoiError::None && f.Count(result.rois.front())==27,"zero refinement search must preserve membership");

    grid.extent={0,8,0,8,0,8};grid.dimensions={9,9,9};grid.spacing={.5,1,2};grid.origin={12,-17,23};grid.direction={0,-1,0,1,0,0,0,0,1};
    Fixture cube(grid,std::vector<std::uint8_t>(729,1));std::vector<RoiVoxel> voxels;
    for(int z=3;z<=5;++z)for(int y=3;y<=5;++y)for(int x=3;x<=5;++x)voxels.push_back({{x,y,z},1});
    const auto block=cube.Create(voxels);RoiMorphologyParams smooth;smooth.operation=RoiMorphologyOperation::Smoothing;smooth.smoothing=RoiSmoothingParams{1};
    request=cube.Operation(block,smooth);request.output=RoiOutputMode::CreateNew;result=cube.service.SetOperation(request);
    Require(result.error==RoiError::None && cube.Count(result.rois.front())==7,"sigma-one smoothing of a 3-cube must keep the analytic seven-voxel core");
    const auto filtered=cube.Read(result.rois.front());
    // 归一Gaussian一维权重给中心/面中心>0.5，边/角<0.5；该3D真值独立于卷积代码。
    for(int z=0;z<9;++z)for(int y=0;y<9;++y)for(int x=0;x<9;++x){
        const bool expected=std::abs(x-4)+std::abs(y-4)+std::abs(z-4)<=1;
        Require(filtered->GetContains({12.-y,-17.+x*.5,23.+z*2.})==expected,"smoothing lost voxel units or the rotated source transform");}
    smooth.smoothing->strength=0;request.params=smooth;result=cube.service.SetOperation(request);
    Require(result.error==RoiError::None && cube.Count(result.rois.front())==27,"zero smoothing changed the original ROI");
    smooth.smoothing->strength=1;request.params=smooth;const auto prepared=RoiService::GetOperation(cube.store.GetDataGraph(),request);const auto signature=FeatureInternal::ComputeRoiPreparedSignature(request,prepared);
    smooth.smoothing->strength=.5;request.params=smooth;const auto before=cube.store.GetDataGraph().commitId;
    Require(cube.service.SetOperationCommit(request,prepared,signature).error==RoiError::InvalidRequest && cube.store.GetDataGraph().commitId==before,"smoothing candidate accepted a different strength");
    smooth.smoothing->strength=-1;request.params=smooth;
    Require(RoiService::GetOperation(cube.store.GetDataGraph(),request).error==RoiError::InvalidRequest,"negative smoothing strength accepted");
    smooth.smoothing->strength=1;request.params=smooth;unsigned checks=0;request.getCancelled=[&]{return ++checks>3;};
    Require(RoiService::GetOperation(cube.store.GetDataGraph(),request).error==RoiError::Cancelled && checks>3,"smoothing did not cancel during preparation");
}

}
int main(int argc,char** argv) {try {if(argc==2 && std::string(argv[1])=="transform")return RunRoiTransformTests();if(argc==2 && std::string(argv[1])=="r15-grow"){GrowPendingOrder();return 0;}if(argc==2 && std::string(argv[1])=="r15-morph"){MorphologyEdtPath();return 0;}if(argc==2 && std::string(argv[1])=="r15-line"){AdaptiveLineBlockPath();return 0;}if(argc==2 && std::string(argv[1])=="r15-refine"){RefinementBvhMatchesScan();return 0;}
if(argc==2 && std::string(argv[1])=="r15-mesh"){MeshParallelSlices();return 0;}
if(argc==2 && std::string(argv[1])=="r19-mesh-rows"){MeshRowSweepMatchesVoxel();return 0;}
if(argc==2 && std::string(argv[1])=="r20-review"){ReviewRound2Fixes();return 0;}if(argc==2 && std::string(argv[1])=="r21-mesh-index-concurrent"){MeshIndexConcurrentFirstGet();return 0;}if(argc==2 && std::string(argv[1])=="r22-mesh-index-release"){MeshIndexReleasedWithScope();return 0;}
if(argc==2 && std::string(argv[1])=="r16-affine"){AdaptiveLineRandomAffine();return 0;}if(argc==2 && std::string(argv[1])=="r16-parallel"){ParallelWaitProbe();ParallelThreadCreateFailureSites();ParallelQuerySiteFailure();return 0;}if(argc==2 && std::string(argv[1])=="r15"){GrowPendingOrder();MorphologyEdtPath();AdaptiveLineBlockPath();RefinementBvhMatchesScan();MeshParallelSlices();ParallelWaitProbe();ParallelThreadCreateFailureSites();AdaptiveLineRandomAffine();return 0;}if(argc==3 && std::string(argv[1])=="refine-axis"){const std::string axis=argv[2];Require(axis=="x" || axis=="y" || axis=="z","invalid refinement test axis");RefinementAxisPermutation(axis=="x"?0:axis=="y"?1:2);return 0;}if(argc==2 && std::string(argv[1])=="vg-adaptive-scale"){VgAdaptiveGrayScale();return 0;}if(argc==2 && std::string(argv[1])=="vg-presentation"){VgPresentation();return 0;}if(argc==2 && std::string(argv[1])=="vg-boundary"){VgBoundary();return 0;}if(argc==2 && std::string(argv[1])=="vg-adaptive"){VgAdaptive();return 0;}if(argc==2 && std::string(argv[1])=="vg-shapes"){VgShapes();return 0;}if(argc==2 && std::string(argv[1])=="vg-growth"){VgGrowth();return 0;}if(argc==2 && std::string(argv[1])=="grow-parallel-mask"){GrowParallelMaskMatchesBfs();return 0;}if(argc==2 && std::string(argv[1])=="seed-grow-bitmap-mask"){SeedGrowBitmapMatchesDequeBfs();return 0;}if(argc==11 && std::string(argv[1])=="seed-grow-mask-hash"){SeedGrowMaskHash(argv[2],std::stoi(argv[3]),std::stoi(argv[4]),std::stoi(argv[5]),std::stod(argv[6]),std::stod(argv[7]),std::stoi(argv[8]),std::stoi(argv[9]),std::stoi(argv[10]));return 0;}if(argc==3 && std::string(argv[1])=="grow-parallel-bench"){GrowParallelBenchmark(std::stoi(argv[2]));return 0;}if(argc==6 && std::string(argv[1])=="grow-parallel-bench-raw"){GrowParallelBenchmarkRaw(argv[2],std::stoi(argv[3]),std::stoi(argv[4]),std::stoi(argv[5]));return 0;}if(argc==8 && std::string(argv[1])=="component-mask-hash"){ComponentMaskHash(argv[2],std::stoi(argv[3]),std::stoi(argv[4]),std::stoi(argv[5]),std::stod(argv[6]),std::stod(argv[7]));return 0;}if(argc==8 && std::string(argv[1])=="threshold-mask-hash"){ThresholdMaskHash(argv[2],std::stoi(argv[3]),std::stoi(argv[4]),std::stoi(argv[5]),std::stod(argv[6]),std::stod(argv[7]));return 0;}if(argc==11 && std::string(argv[1])=="grow-parallel-bench-hash"){GrowMaskHash(argv[2],std::stoi(argv[3]),std::stoi(argv[4]),std::stoi(argv[5]),std::stod(argv[6]),std::stoi(argv[7])!=0,std::stoi(argv[8]),std::stoi(argv[9]),std::stoi(argv[10]));return 0;}if(argc==2 && std::string(argv[1])=="successors"){ComponentSuccessors();return 0;}if(argc==2 && std::string(argv[1])=="clipping"){FinalClipping();return 0;}if(argc==2 && std::string(argv[1])=="integer-range"){IntegerRanges();return 0;}if(argc==2 && std::string(argv[1])=="endpoints"){IndexEndpoints();return 0;}if(argc==2 && std::string(argv[1])=="islands"){Islands();return 0;}if(argc==2 && std::string(argv[1])=="processing"){ProcessingRegression();return 0;}if(argc==2 && std::string(argv[1])=="compressed"){Compressed();return 0;}Morphology();ComponentsAndHoles();GrowParallelMaskMatchesBfs();SeedGrowBitmapMatchesDequeBfs();GrowPendingOrder();MorphologyEdtPath();AdaptiveLineBlockPath();RefinementBvhMatchesScan();MeshParallelSlices();MeshRowSweepMatchesVoxel();ReviewRound2Fixes();ParallelWaitProbe();ParallelThreadCreateFailureSites();ParallelQuerySiteFailure();LocalConflictAndHistory();ShapesAndTriangles();Archive();ArchiveBundleAndTransform();MeshAndProjection();MeshIndexConcurrentFirstGet();MeshIndexReleasedWithScope();PrecisionAndLimits();return 0;}catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}}
