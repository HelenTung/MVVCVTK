#include "../VtkTestDiagnostics.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/VtkAppHostSession.h"
#include "Host/CropHostFeature.h"
#include "Host/ArtifactReductionHostFeature.h"
#include "Host/PartSegmentationHostFeature.h"
#include "Host/SurfaceDeterminationHostFeature.h"
#include <vtkImageData.h>
#include <vtkRenderWindow.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
void Check(bool value,const std::string& name)
{
    if (!value) throw std::runtime_error(name);
    std::cout << "[PASS] " << name << std::endl;
}
class Probe final : public HostFeature {
public:
    std::shared_ptr<TrustedDataPort> data;
    std::string_view GetFeatureId() const noexcept override { return "RoiIntegration.Probe"; }
    bool AttachHost(const HostFeatureContext& c) override { data=c.data; return bool(data); }
    bool DetachHost() override { data.reset(); return true; }
    bool OnHostTick() override { return false; }
};
void Pump(VtkAppHostSession& session,const std::function<bool()>& done)
{
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(60);
    while (!done() && std::chrono::steady_clock::now()<until) {
        HostInternal::UpdateFrame(session); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(done(),"owner 完成回调/工作状态在期限内兑现");
}
bool Selected(std::size_t i,int n)
{
    const int x=int(i%n),y=int(i/n%n),z=int(i/(n*n));
    return x>=n/4 && x<3*n/4 && y>=n/4 && y<3*n/4 && z>=n/4 && z<3*n/4;
}
std::array<double,3> Point(const ImageDescriptor& d,double x,double y,double z)
{
    std::array<double,3> p=d.origin;
    const double index[3]={x+d.extent[0],y+d.extent[2],z+d.extent[4]};
    for (int r=0;r<3;++r) for (int c=0;c<3;++c) p[r]+=d.direction[r*3+c]*d.spacing[c]*index[c];
    return p;
}
bool HasInput(const DataSnapshot& data,const std::string& role,const DataRevisionRef& ref)
{
    if (!data) return false;
    return std::any_of(data->inputs.begin(),data->inputs.end(),[&](const auto& input) { return input.role==role && input.source==ref; });
}
void Run(const char* sample, double spacing, const std::array<double, 3>& origin)
{
    const int n=sample ? 64:24; const std::size_t count=std::size_t(n)*n*n;
    HostRenderViewConfig view; view.id="primary"; view.role=HostRenderViewRole::Primary3D;
    view.window.viewInit.viewMode=HostRenderMode::Volume; view.inputMode=HostInputMode::HostInjected;
    view.renderWindow=vtkSmartPointer<vtkRenderWindow>::New(); view.renderWindow->SetOffScreenRendering(1);
    HostSessionConfig config; config.renderViews={view}; config.driveMode=HostDriveMode::HostDriven;
    config.onWorkAvailable=[] {};
    VtkAppHostSession session(config);
    struct StopGuard { VtkAppHostSession& session; ~StopGuard() { session.Stop(); } } stopGuard{session};
    auto probe=std::make_shared<Probe>(); auto crop=std::make_shared<CropHostFeature>();
    auto artifact=std::make_shared<ArtifactReductionHostFeature>();
    auto part=std::make_shared<PartSegmentationHostFeature>(); SurfaceDeterminationConfig surfaceConfig; surfaceConfig.maxWorkingBytes=1024ULL*1024*1024;
    auto surface=std::make_shared<SurfaceDeterminationHostFeature>(surfaceConfig);
    Check(session.BuildSession() && session.AttachFeature(probe) && session.AttachFeature(crop)
        && session.AttachFeature(artifact) && session.AttachFeature(part) && session.AttachFeature(surface),"真实 Session 挂载四个消费者");
    bool loaded=false; HostResult loadResult;
    const auto complete=[&](HostResult r) { loadResult=std::move(r); loaded=true; };
    if (sample) {
        HostLoadRequest load; load.filePath=sample; load.geometry.dimensions={n,n,n};
        load.geometry.spacing={spacing,spacing,spacing}; load.geometry.origin=origin;
        load.metadata.source.kind=ImageSourceKind::RawFile; load.metadata.identity.datasetId="roi-real-region:"+std::string(sample); load.metadata.source.uri=sample;
        Check((session.SendRequest(std::move(load),complete).status == HostAdmissionStatus::Accepted),"真实 CT RAW 加载接纳");
    } else {
        HostReloadRequest load; load.geometry.dimensions={n,n,n}; load.geometry.spacing={.7F,1.1F,1.3F};
        load.geometry.origin={12.F,-17.F,23.F}; load.geometry.direction={0,-1,0,1,0,0,0,0,1};
        load.metadata.source.kind=ImageSourceKind::Memory; load.metadata.identity.datasetId="roi-synthetic"; load.metadata.source.uri="memory://roi-synthetic";
        load.voxels.resize(count);
        for (std::size_t i=0;i<count;++i) {
            const double x=double(i%n)-n*.5,y=double(i/n%n)-n*.5,z=double(i/(n*n))-n*.5;
            load.voxels[i]=float(std::sqrt(x*x+y*y+z*z)+.12*std::sin(double(i)*.73));
        }
        Check((session.SendRequest(std::move(load),complete).status == HostAdmissionStatus::Accepted),"旋转各向异性体数据加载接纳");
    }
    Pump(session,[&] { return loaded; }); Check(loadResult.isSucceeded,"来源加载完成");
    const auto descriptor=session.GetImageDescriptor(); Check(bool(descriptor),"读取规范 RAS 来源描述");
    const auto d=*descriptor; const auto source=d.dataRevision;
    auto graph=probe->data->GetDataGraph(); const auto original=probe->data->GetImageGrid(graph,source);
    Check(original && original->image,"读取来源不可变快照");
    const auto* originalValues=static_cast<const float*>(original->image->GetScalarPointer());
    RoiRequest create; create.definition.source=source; create.metadata.name="shared-roi";
    RoiNode box; box.kind=RoiNodeKind::Primitive;
    const double mid=(n-1)*.5,half=(n/2-1)*.5;
    const auto center=Point(d,mid,mid,mid);
    for (int r=0;r<3;++r) {
        for (int c=0;c<3;++c) box.primitive.localToSource[r*4+c]=d.direction[r*3+c]*d.spacing[c]*half;
        box.primitive.localToSource[r*4+3]=center[r];
    }
    create.definition.nodes={box};
    RoiResult wrong; std::thread worker([&] { wrong=session.SetRoi(create); }); worker.join();
    Check(wrong.error==RoiError::WrongThread,"Session 非 owner 写入明确拒绝");
    const auto created=session.SetRoi(create); Check(created.error==RoiError::None && created.roi,"公共入口创建正式 ROI");
    const auto ref=created.roi->revision;
    graph=probe->data->GetDataGraph(); const auto frozen=probe->data->GetRoi(graph,ref,source);
    Check(frozen.error==RoiError::None && frozen.roi,"冻结公共 ROI");
    RoiMaskRequest maskRequest; maskRequest.region.size={std::size_t(n),std::size_t(n),std::size_t(n)};
    const auto mask=frozen.roi->GetMaskChunk(maskRequest);
    bool exact=mask.error==RoiError::None && mask.isComplete && mask.values.size()==count;
    for (std::size_t i=0;exact && i<count;++i) exact=(mask.values[i]!=0)==Selected(i,n);
    Check(exact,"独立整数索引基准与源物理 ROI 完全一致");
    const HostViewTargets targets{{"primary"},{}};
    CropHostTarget target; target.inputBinding=std::string(primaryVolumeBinding); target.referenceView.viewId="primary"; target.targetViews=targets;
    CropDocumentRequest openCrop;openCrop.action=CropDocumentAction::CreateDocument;
    openCrop.requestId=CropHostFeature::CreateRequestId();openCrop.target=target;openCrop.sourceRevision=source;
    bool opened=false;CropDocumentOutcome openResult;
    Check(bool(crop->SendRequest(openCrop,[&](CropDocumentOutcome value){openResult=std::move(value);opened=true;})),"Crop 显式创建来源文档");
    Pump(session,[&]{return opened;});Check(openResult.status==CropEditStatus::Succeeded,"Crop 文档准备全部视图");
    const auto cropHistory=crop->GetHistory();
    CropBuildRequest cropRequest;cropRequest.documentId=cropHistory.documentId;cropRequest.nodeId=cropHistory.rootNodeId;
    cropRequest.requestId=CropHostFeature::CreateRequestId();cropRequest.expectedRevision=cropHistory.stateRevision;cropRequest.inputRoi=ref;
    bool cropped=false; CropBuildResult cropResult;
    Check(bool(crop->SendRequest(cropRequest,[&](CropBuildResult r) { cropResult=std::move(r); cropped=true; })),"Crop 接纳同一 ROI");
    Pump(session,[&] { return cropped; }); Check(cropResult.isSucceeded,"Crop 生成派生结果："+cropResult.message);
    graph=probe->data->GetDataGraph(); auto croppedImage=probe->data->GetImageGrid(graph,cropResult.outputRevision);
    exact=croppedImage && croppedImage->validityMask && std::memcmp(originalValues,croppedImage->image->GetScalarPointer(),count*sizeof(float))==0;
    const auto* validity=exact ? static_cast<const unsigned char*>(croppedImage->validityMask->GetScalarPointer()):nullptr;
    for (std::size_t i=0;exact && i<count;++i) exact=(validity[i]!=0)==Selected(i,n);
    Check(exact && HasInput(croppedImage->data,"crop-roi",ref),"Crop 保留原标量并精确裁切有效域，追溯同一修订");
    const auto savedCrop=crop->GetArchive(cropHistory.documentId);
    Check(savedCrop&&savedCrop->result&&savedCrop->result->inputRoi==ref,"ROI 构建归档保留精确输入身份");
    CropDocumentRequest restoreCrop;restoreCrop.action=CropDocumentAction::RestoreDocument;
    restoreCrop.requestId=CropHostFeature::CreateRequestId();restoreCrop.target=target;
    restoreCrop.sourceRevision=source;restoreCrop.archive=*savedCrop;
    bool restoredCrop=false;CropDocumentOutcome restoreCropResult;
    Check(bool(crop->SendRequest(restoreCrop,[&](CropDocumentOutcome value){restoreCropResult=std::move(value);restoredCrop=true;})),"ROI 裁切结果归档恢复接纳");
    Pump(session,[&]{return restoredCrop;});
    Check(restoreCropResult.status==CropEditStatus::Succeeded&&restoreCropResult.restoreStatus==CropRestoreStatus::ResultRestored,"ROI 归档恢复独立结果");
    {
        const auto restoredState=crop->GetState(restoreCropResult.documentId);
        const auto restoredImage=probe->data->GetImageGrid(probe->data->GetDataGraph(),restoredState.outputRevision);
        Check(restoredImage&&restoredImage->validityMask&&restoredImage->validityMask->GetScalarPointer()!=croppedImage->validityMask->GetScalarPointer()
            &&std::memcmp(restoredImage->validityMask->GetScalarPointer(),validity,count)==0,"恢复结果复制掩码，逐体素一致且生命周期独立");
    }
    CropDocumentRequest closeRestored;closeRestored.action=CropDocumentAction::CloseDocument;closeRestored.documentId=restoreCropResult.documentId;
    closeRestored.requestId=CropHostFeature::CreateRequestId();closeRestored.expectedRevision=crop->GetHistory(closeRestored.documentId).stateRevision;
    bool closedRestored=false;CropDocumentOutcome closeResult;
    Check(bool(crop->SendRequest(closeRestored,[&](CropDocumentOutcome value){closeResult=std::move(value);closedRestored=true;})),"关闭恢复文档接纳");
    Pump(session,[&]{return closedRestored;});Check(closeResult.status==CropEditStatus::Succeeded,"关闭恢复结果不影响原结果");
    CropDocumentRequest activateOriginal;activateOriginal.action=CropDocumentAction::ActivateDocument;activateOriginal.documentId=cropHistory.documentId;
    activateOriginal.requestId=CropHostFeature::CreateRequestId();activateOriginal.expectedRevision=crop->GetHistory(cropHistory.documentId).stateRevision;activateOriginal.target=target;
    bool activatedOriginal=false;CropDocumentOutcome activateResult;
    Check(bool(crop->SendRequest(activateOriginal,[&](CropDocumentOutcome value){activateResult=std::move(value);activatedOriginal=true;})),"重新激活原裁切文档");
    Pump(session,[&]{return activatedOriginal;});Check(activateResult.status==CropEditStatus::Succeeded,"原裁切文档仍可独立使用");
    ArtifactRequest reduce; reduce.source=source; reduce.processingRoi=ref; reduce.qualityRoi=ref;
    ArtifactDiffusionParams diffusion; diffusion.iterations=1; diffusion.threshold=100; reduce.diffusion=diffusion;
    ArtifactHostRequest prepare; prepare.prepare=reduce;
    auto admission=artifact->SendRequest(prepare); Check(admission.error==ArtifactError::None,"Artifact 接纳同一 ROI");
    Pump(session,[&] { return artifact->GetState().status!=ArtifactStatus::Running; });
    Check(artifact->GetState().status==ArtifactStatus::Ready,"Artifact 候选完成");
    // 元数据修订不改变几何引用，因此不能使已冻结任务过期。
    RoiRequest rename; rename.action=RoiAction::SetMetadata; rename.expectedRoi=ref;
    rename.expectedCatalogRevision=created.roi->catalogRevision; rename.metadata.name="renamed";
    const auto renamed=session.SetRoi(rename); Check(renamed.error==RoiError::None,"运行后重命名不产生几何修订");
    ArtifactHostRequest commit; commit.action=ArtifactAction::Commit; commit.requestId=admission.requestId;
    Check(artifact->SendRequest(commit).error==ArtifactError::None,"重命名后候选仍可正式提交");
    const auto corrected=artifact->GetState().correctedVolume; Check(bool(corrected),"Artifact 正式输出存在");
    graph=probe->data->GetDataGraph(); const auto filtered=probe->data->GetImageGrid(graph,*corrected);
    const auto* filteredValues=static_cast<const float*>(filtered->image->GetScalarPointer());
    std::size_t changed=0; exact=true;
    for (std::size_t i=0;i<count;++i) if (std::memcmp(originalValues+i,filteredValues+i,sizeof(float))!=0) {
        ++changed; if (!Selected(i,n)) exact=false;
    }
    Check(exact && changed>0 && HasInput(filtered->data,"processing-roi",ref),"Artifact 仅改 ROI 内体素且记录同一修订");
    PartSegmentationStartParams partParams; partParams.targetViews=targets;
    partParams.threshold=*std::min_element(originalValues,originalValues+count)-1;
    PartSegmentationRequest segment; segment.action=PartSegmentationAction::Start; segment.start=partParams;
    bool segmented=false; PartSegmentationResult segmentedResult;
    Check(part->SendRequest(segment,[&](PartSegmentationResult r) { segmentedResult=std::move(r); segmented=true; }).status==PartAdmissionStatus::Accepted,"Part 正常分割接纳");
    Pump(session,[&] { return segmented; });
    const auto parts=part->GetPartSetSnapshot(); Check(segmentedResult.status==PartResultStatus::Succeeded && parts && parts->parts.size()==1,"普通分割保持完整来源域");
    PartEditRequest edit; edit.expectedLabelMap=segmentedResult.labelMap; edit.expectedCatalogRevision=parts->catalogRevision; edit.scope.editRoi=ref;
    PartBrushEdit brush; brush.target=parts->parts.front().binding; brush.isErase=true; brush.radiusMM=100000; brush.sourcePoints={center}; edit.operation=brush;
    bool edited=false; PartSegmentationResult editResult;
    Check(part->SendEditRequest(edit,[&](PartSegmentationResult r) { editResult=std::move(r); edited=true; }).status==PartAdmissionStatus::Accepted,"Part 编辑接纳同一 ROI");
    Pump(session,[&] { return edited; }); const auto preview=part->GetEditPreview();
    Check(editResult.status==PartResultStatus::PreviewReady && preview,"Part 编辑只生成预览");
    exact=preview->labels && preview->labels->size()==count;
    for (std::size_t i=0;exact && i<count;++i) exact=((*preview->labels)[i]==0)==Selected(i,n);
    Check(exact,"Part 擦除与公共 ROI 整数索引基准逐体素一致");
    bool partCommitted=false; PartSegmentationResult partResult;
    Check(part->SetEditCommit(preview->previewId,[&](PartSegmentationResult r) { partResult=std::move(r); partCommitted=true; }).status==PartAdmissionStatus::Accepted,"Part 预览确认接纳");
    Pump(session,[&] { return partCommitted; });
    graph=probe->data->GetDataGraph();
    Check(partResult.status==PartResultStatus::Succeeded && HasInput(probe->data->GetData(graph,partResult.labelMap),"edit-roi",ref),"Part 正式标签追溯同一 ROI");
    SurfaceDeterminationStartParams surfaceParams; surfaceParams.targetViews=targets; surfaceParams.analysisRoi=ref;
    surfaceParams.method=SurfaceDeterminationMethod::GlobalAutomatic; surfaceParams.componentSelection=SurfaceComponentSelection::All;
    double minimum=INFINITY,maximum=-INFINITY;
    for (std::size_t i=0;i<count;++i) if (Selected(i,n)) { minimum=std::min(minimum,double(originalValues[i])); maximum=std::max(maximum,double(originalValues[i])); }
    surfaceParams.initialIsoValue=(minimum+maximum)*.5;
    SurfaceDeterminationRequest extract; extract = SurfaceStartRequest{}; std::get<SurfaceStartRequest>(extract).start=surfaceParams;
    bool surfaced=false; SurfaceDeterminationResult surfaceResult;
    Check(surface->SendRequest(extract,[&](SurfaceDeterminationResult r) { surfaceResult=std::move(r); surfaced=true; }).status==SurfaceAdmissionStatus::Accepted,"Surface 接纳同一凸 ROI");
    Pump(session,[&] { return surfaced; });
    const auto mesh=surface->GetSurfaceSnapshot();
    Check(surfaceResult.status==SurfaceResultStatus::Succeeded && surfaceResult.isPublished
        && mesh && mesh->purpose==SurfaceTaskPurpose::Determine && mesh->points && !mesh->points->empty(),"Surface 生成局部表面："+surfaceResult.message);
    Check(mesh->selection && !mesh->selection->empty() && mesh->selectedAreaMM2>0,"Surface 选择完整父表面的实际 ROI 面片");
    exact=true;for(const auto& piece:*mesh->selection)for(const auto& p:piece.points)if(!frozen.roi->GetContains(p))exact=false;
    graph=probe->data->GetDataGraph();
    Check(exact && HasInput(probe->data->GetData(graph,mesh->selectionMeshRevision),"analysis-roi",ref),"Surface 选片位于同一精确 ROI 并记录修订");
    surfaceParams.parentGeneration=mesh->dataRevision;std::get<SurfaceStartRequest>(extract).start=surfaceParams;surfaced=false;
    Check(surface->SendRequest(extract,[&](SurfaceDeterminationResult r){surfaceResult=std::move(r);surfaced=true;}).status==SurfaceAdmissionStatus::Accepted,"Surface 接纳显式完整父表面复用");
    Pump(session,[&]{return surfaced;});const auto reused=surface->GetSurfaceSnapshot();
    Check(surfaceResult.isPublished && reused && reused->meshRevision==mesh->meshRevision && reused->points==mesh->points && reused->triangleIndices==mesh->triangleIndices
        && reused->execution.scannedCellCount==0 && reused->selection && reused->selection->size()==mesh->selection->size(),"ROI 重新选片复用原测量点、网格与完整支撑，不重新扫描体素");
    surfaceParams.parentGeneration.reset();
    // —— 旋转盒裁切 → 解析 ROI：零体素定义、<10ms 提交、OBB 精确命中、表面选片。
    // 裁切文档侧的 SaveRoi 直通在 test/QtHost 的 crop-roi-direct-probe 中实测；
    // 此处用与 CropRouter::CreateRecipePayload 完全同构的三节点定义验证消费链。
    {
        const double angle=30.0*3.14159265358979323846/180.0;
        const double cosine=std::cos(angle),sine=std::sin(angle);
        // 旋转盒覆盖体积中心的主要部分：既与真实等值面相交（选片非空），
        // 又在 OBB 外的 AABB 角落可独立判别“未退化成 AABB”。
        const double hx=5.0,hy=7.9,hz=9.4;
        const std::array<double,16> rotatedMatrix={cosine*hx,-sine*hy,0,center[0],
            sine*hx,cosine*hy,0,center[1], 0,0,hz,center[2], 0,0,0,1};
        RoiPrimitive rotatedBox;rotatedBox.shape=RoiShape::Box;rotatedBox.boundaryPolicy=RoiBoundaryPolicy::CropV1;
        rotatedBox.localToSource=rotatedMatrix;
        RoiRequest rotatedRequest;rotatedRequest.metadata.name="rotated-crop-roi";
        rotatedRequest.definition={source,{{RoiNodeKind::SourceDomain},
            {RoiNodeKind::Primitive,rotatedBox},{RoiNodeKind::Intersection,{},0,1}}};
        const auto catalogBefore=session.GetRoiDescriptors(true).size();
        const auto saveStart=std::chrono::steady_clock::now();
        const auto rotatedCreated=session.SetRoi(rotatedRequest);
        const auto saveMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-saveStart).count();
        Check(rotatedCreated.error==RoiError::None&&rotatedCreated.roi,"旋转盒解析 ROI 正式创建");
        Check(saveMs<10.0,"解析 ROI 提交耗时 < 10ms（实测 "+std::to_string(saveMs)+" ms）");
        Check(session.GetRoiDescriptors(true).size()==catalogBefore+1,"提交只新增一个正式 ROI");
        const auto rotatedDescriptor=session.GetRoiDescriptor(rotatedCreated.roi->revision);
        bool analytic=rotatedDescriptor&&rotatedDescriptor->definition.nodes.size()==3
            &&rotatedDescriptor->definition.nodes[0].kind==RoiNodeKind::SourceDomain
            &&rotatedDescriptor->definition.nodes[1].kind==RoiNodeKind::Primitive
            &&rotatedDescriptor->definition.nodes[1].primitive.shape==RoiShape::Box
            &&rotatedDescriptor->definition.nodes[1].primitive.boundaryPolicy==RoiBoundaryPolicy::CropV1
            &&rotatedDescriptor->definition.nodes[2].kind==RoiNodeKind::Intersection
            &&!rotatedDescriptor->definition.nodes[1].primitive.voxels
            &&!rotatedDescriptor->definition.nodes[1].primitive.mask
            &&rotatedDescriptor->definition.nodes[1].primitive.localToSource==rotatedMatrix;
        Check(analytic,"裁切配方为解析 OBB 定义（SourceDomain+Box+Intersection，零体素，矩阵精确保留）");
        graph=probe->data->GetDataGraph();
        const auto rotatedRead=probe->data->GetRoi(graph,rotatedCreated.roi->revision,source);
        Check(rotatedRead.error==RoiError::None&&rotatedRead.roi,"冻结旋转 OBB ROI");
        const auto rotatedQuery=rotatedRead.roi->GetQuery();
        Check(rotatedQuery.error==RoiError::None&&rotatedQuery.query,"旋转 OBB 查询准备");
        std::size_t mismatches=0,aabbOnly=0,inside=0;
        const double aabbX=std::abs(cosine)*hx+std::abs(sine)*hy;
        const double aabbY=std::abs(sine)*hx+std::abs(cosine)*hy;
        // 局部坐标网格经 OBB 矩阵映射成源物理点：解析式与查询必须逐点一致。
        for(int iz=-10;iz<=10;++iz)for(int iy=-10;iy<=10;++iy)for(int ix=-10;ix<=10;++ix){
            const double lx=ix*0.13,ly=iy*0.13,lz=iz*0.13;
            const double worldX=cosine*hx*lx-sine*hy*ly;
            const double worldY=sine*hx*lx+cosine*hy*ly;
            const std::array<double,3> point{center[0]+worldX,center[1]+worldY,center[2]+hz*lz};
            const double magnitude=std::max({std::abs(lx),std::abs(ly),std::abs(lz)});
            if(std::abs(magnitude-1.0)<1e-6)continue;
            // 源域约束是 ROI 语义的一部分：域外点即使落在 OBB 内也不属于 ROI。
            bool inDomain=true;
            for(int axis=0;axis<3;++axis){
                double projection=0;
                for(int row=0;row<3;++row)projection+=d.direction[row*3+axis]*(point[row]-d.origin[row]);
                const double index=projection/d.spacing[axis];
                if(index<double(d.extent[axis*2])-1e-9||index>double(d.extent[axis*2+1])+1e-9)inDomain=false;
            }
            const bool expected=magnitude<=1.0&&inDomain;
            const bool actual=rotatedQuery.query->GetContains(point);
            if(actual!=expected)++mismatches;
            if(actual)++inside;
            const double dx=point[0]-center[0],dy=point[1]-center[1],dz=point[2]-center[2];
            if(inDomain&&std::abs(dx)<=aabbX+1e-9&&std::abs(dy)<=aabbY+1e-9&&std::abs(dz)<=hz+1e-9&&magnitude>1.0)++aabbOnly;
        }
        Check(mismatches==0&&inside>20&&aabbOnly>20,
            "旋转 OBB 查询精确且非 AABB 退化（mismatch="+std::to_string(mismatches)
                +" inside="+std::to_string(inside)+" aabb_only="+std::to_string(aabbOnly)+"）");
        surfaceParams.analysisRoi=rotatedCreated.roi->revision;surfaceParams.sourceVolume=source;
        std::get<SurfaceStartRequest>(extract).start=surfaceParams;surfaced=false;surfaceResult={};
        Check(surface->SendRequest(extract,[&](SurfaceDeterminationResult value){surfaceResult=std::move(value);surfaced=true;}).status==SurfaceAdmissionStatus::Accepted,
            "Surface 接纳旋转 OBB 裁切 ROI");
        Pump(session,[&]{return surfaced;});
        std::cout<<"EVIDENCE rotated_surface status="<<int(surfaceResult.status)<<" published="<<int(surfaceResult.isPublished)
            <<" failure="<<int(surfaceResult.failureReason)<<" message="<<surfaceResult.message<<std::endl;
        const auto rotatedSurface=surface->GetSurfaceSnapshot();
        bool rotatedExact=surfaceResult.status==SurfaceResultStatus::Succeeded&&surfaceResult.isPublished
            &&rotatedSurface&&rotatedSurface->selection&&!rotatedSurface->selection->empty();
        // 旋转 OBB 的曲面选片走解析布尔细分，算法报告边界容差；所有片元必须落在
        // OBB 或其报告容差内（不得出现 AABB 式整块外溢），且容差是亚毫米级。
        std::size_t selectionPoints=0,outsidePoints=0;
        double maxOutsideMm=0;
        for(std::size_t piece=0;rotatedExact&&piece<rotatedSurface->selection->size();++piece)
            for(const auto& point:(*rotatedSurface->selection)[piece].points){
                ++selectionPoints;
                const double dx=point[0]-center[0],dy=point[1]-center[1],dz=point[2]-center[2];
                const double lx=(cosine*dx+sine*dy)/hx,ly=(-sine*dx+cosine*dy)/hy,lz=dz/hz;
                const double magnitude=std::max({std::abs(lx),std::abs(ly),std::abs(lz)});
                // CropV1 边界容差为局部 1+1e-6；更小的浮点舍入不属于外溢。
                if(magnitude>1.0+2e-6){++outsidePoints;
                    maxOutsideMm=std::max(maxOutsideMm,(magnitude-1.0)*std::min({hx,hy,hz}));}
            }
        Check(rotatedExact&&selectionPoints>0,"旋转 OBB ROI 的表面选片非空");
        // 旋转盒仍是 6 个精确半空间交：选片按平面裁剪，算法报告容差为 0，
        // 所有片元必须逐点位于 OBB 内（非正交 AABB 近似）。
        Check(rotatedSurface->selectionToleranceMM>=0&&rotatedSurface->selectionToleranceMM<1.0,
            "旋转 OBB 表面选片为精确凸裁剪（tol="+std::to_string(rotatedSurface->selectionToleranceMM)+" mm）");
        Check(outsidePoints==0&&maxOutsideMm<=1e-6,
            "旋转 OBB 表面选片全部位于 OBB 内（outside="+std::to_string(outsidePoints)
                +" max_outside_mm="+std::to_string(maxOutsideMm)+"）");
        std::cout<<"EVIDENCE rotated_crop_roi save_ms="<<saveMs<<" inside="<<inside
            <<" aabb_only="<<aabbOnly<<" surface_selection="<<(rotatedSurface&&rotatedSurface->selection?rotatedSurface->selection->size():0)
            <<" selection_points="<<selectionPoints<<" outside_points="<<outsidePoints
            <<" max_outside_mm="<<maxOutsideMm<<" tolerance_mm="<<(rotatedSurface?rotatedSurface->selectionToleranceMM:0.0)<<std::endl;
        // 后续步骤从当前图/目录重新取修订，此处新增 ROI 不改变原流程的期望。
    }
    // 将真实分割标签通过公共 ROI 归档入口往返，检查恢复类型和逐体素成员。
    const auto labelData=probe->data->GetData(graph,partResult.labelMap);
    const auto* labelPayload=labelData?dynamic_cast<const LabelMap3DPayload*>(labelData->payload.get()):nullptr;
    Check(labelPayload && labelPayload->GetValueCount()==count,"读取真实分割标签存储类型");
    RoiRequest labelRoi;labelRoi.metadata.name="segmented-label-roi";
    RoiNode labelNode;labelNode.primitive.shape=RoiShape::MaskReference;
    labelNode.primitive.mask=partResult.labelMap;labelNode.primitive.labels={(*preview->labels)[0]};
    labelRoi.definition={source,{labelNode}};
    const auto labelCreated=session.SetRoi(labelRoi);
    Check(labelCreated.error==RoiError::None && labelCreated.roi,"公共入口创建分割标签 ROI");
    const auto archive=session.GetRoiArchiveReader({{ref,d.metadata.identity.datasetId},
        {labelCreated.roi->revision,d.metadata.identity.datasetId}});
    Check(archive.error==RoiError::None && archive.reader,"带来源 URI 的纯值归档成功");
    Check(archive.reader->GetMetadata().masks.size()==1
        && archive.reader->GetMetadata().masks[0].grid.valueType==labelPayload->GetValueType(),"掩码归档保留原始整数类型");
    RoiArchiveRestoreOptions restoreOptions;restoreOptions.expectedCatalogRevision=labelCreated.roi->catalogRevision;
    restoreOptions.chunkElements=4093;
    const auto restored=session.LoadRoiArchiveReader(*archive.reader,{{d.metadata.identity.datasetId,source}},restoreOptions);
    Check(restored.error==RoiError::None && restored.rois.size()==2 && restored.rois[0].revision.entityId!=ref.entityId,"归档显式映射来源并恢复新身份");
    graph=probe->data->GetDataGraph();
    const auto maskData=probe->data->GetData(graph,*restored.rois[1].definition.nodes[0].primitive.mask);
    const auto* restoredLabels=maskData?dynamic_cast<const LabelMap3DPayload*>(maskData->payload.get()):nullptr;
    Check(restoredLabels && restoredLabels->GetValueType()==labelPayload->GetValueType()
        && restoredLabels->GetValueCount()==count
        && std::memcmp(restoredLabels->GetValueData(),labelPayload->GetValueData(),
            count*GetImageValueBytes(labelPayload->GetValueType()))==0,"真实分割标签归档恢复后类型与全部数值一致");
    const auto restoredMask=probe->data->GetRoi(graph,restored.rois[1].revision,source);
    Check(restoredMask.error==RoiError::None && restoredMask.roi,"读取归档恢复后的标签 ROI");
    const auto selectedLabels=restoredMask.roi->GetMaskChunk(maskRequest);
    exact=selectedLabels.error==RoiError::None && selectedLabels.isComplete && selectedLabels.values.size()==count;
    for(std::size_t i=0;exact && i<count;++i)exact=(selectedLabels.values[i]!=0)==((*preview->labels)[i]==(*preview->labels)[0]);
    Check(exact,"真实标签选择逐体素往返一致，分块不改变成员");
    // 精确几何头改变后，CurrentPrimary 模式不能提交旧 ROI 的候选。
    Check(artifact->SendRequest(prepare).error==ArtifactError::None,"再次冻结旧 ROI 候选");
    Pump(session,[&] { return artifact->GetState().status!=ArtifactStatus::Running; });
    Check(artifact->GetState().status==ArtifactStatus::Ready,"几何冲突前候选已就绪");
    RoiRequest change=create; change.metadata={}; change.action=RoiAction::SetGeometry; change.expectedRoi=ref;
    change.expectedCatalogRevision=restored.rois[0].catalogRevision;
    // 旋转数据的第一列可能有零项，改动非零列方向。
    for (int r=0;r<3;++r) change.definition.nodes[0].primitive.localToSource[r*4]*=.8;
    Check(session.SetRoi(change).error==RoiError::None,"公共几何修改创建新修订");
    commit.requestId=artifact->GetState().requestId;
    Check(artifact->SendRequest(commit).error==ArtifactError::SourceChanged,"旧 ROI 候选在提交时拒绝过期头");
    Check(surface->GetResultValidity(mesh->dataRevision).status==SurfaceRestoreStatus::Historical,
        "ROI 几何更新使冻结表面成为历史结果");
    Check(frozen.roi->GetMaskChunk(maskRequest).values==mask.values,"旧 ROI 读取快照保持不变");
    // 正向组合：裁切输出上的正式 Surface 必须由消费者释放，不能永久阻塞原文档。
    bool selectedCrop=false;HostResult selectCropResult;
    HostDataSelectRequest selectCrop;selectCrop.dataRevision=cropResult.outputRevision;
    selectCrop.expectedBindingRevision=session.GetImageDescriptor()->bindingRevision;
    Check((session.SendRequest(std::move(selectCrop),[&](HostResult value){selectCropResult=std::move(value);selectedCrop=true;}).status == HostAdmissionStatus::Accepted),"选择裁切结果作为 Surface 来源");
    Pump(session,[&]{return selectedCrop;});Check(selectCropResult.isSucceeded,"裁切结果选择完成");
    RoiRequest derivedRoi = create;
    derivedRoi.definition.source = cropResult.outputRevision;
    derivedRoi.metadata.name = "crop-derived-roi";
    const auto catalogBinding = probe->data->GetDataBinding(probe->data->GetDataGraph(), roiCatalogBinding);
    derivedRoi.expectedCatalogRevision = catalogBinding->revision;
    const auto derived = session.SetRoi(derivedRoi);
    Check(derived.error == RoiError::None && derived.roi, "裁切输出上创建正式 ROI");
    auto scopedRoi = probe->data->GetData(probe->data->GetDataGraph(), derived.roi->revision);
    Check(scopedRoi && scopedRoi->lifetimePolicy == DataLifetimePolicy::ExplicitRetirement,
        "派生 ROI 继承临时来源的显式退役契约");
    surfaceParams.analysisRoi = derived.roi->revision;surfaceParams.sourceVolume=cropResult.outputRevision;
    std::get<SurfaceStartRequest>(extract).start=surfaceParams;surfaced=false;surfaceResult={};
    Check(surface->SendRequest(extract,[&](SurfaceDeterminationResult value){surfaceResult=std::move(value);surfaced=true;}).status==SurfaceAdmissionStatus::Accepted,"Surface 接纳临时裁切来源");
    Pump(session,[&]{return surfaced;});auto scopedSurface=surface->GetSurfaceSnapshot();
    Check(surfaceResult.isPublished&&scopedSurface&&scopedSurface->points&&!scopedSurface->points->empty(),"临时裁切来源生成非空正式表面："+surfaceResult.message);
    auto scopedData=probe->data->GetData(probe->data->GetDataGraph(),scopedSurface->dataRevision);
    Check(scopedData&&GetDataEntityIdValid(scopedData->lifetimeScope),"正式 Surface 继承临时来源生命周期");
    auto heldPoints=scopedSurface->points;scopedSurface.reset();scopedData.reset();
    Check(!session.DetachFeature(*surface),"公开表面点数组仍持有时不提前报告释放");
    heldPoints.reset();
    bool surfaceDetached=false;Pump(session,[&]{if(!surfaceDetached)surfaceDetached=session.DetachFeature(*surface);return surfaceDetached;});
    croppedImage.reset();
    scopedRoi.reset();
    Pump(session,[&]{return session.Stop();});
    Check(session.Stop(),"Session 停止完整释放消费者");
    std::cout << "EVIDENCE voxels=" << count << " selected=" << count/8 << " artifactChanged=" << changed
        << " surfacePoints=" << mesh->points->size() << " real=" << bool(sample) << std::endl;
}
}
static int Run(int argc,char** argv)
{
    try {
        Check(argc == 1 || argc == 2 || argc == 6,
            "Usage: RoiIntegrationTests [raw64 [spacingMm originX originY originZ]]");
        const double spacing = argc == 6 ? std::stod(argv[2]) : .1537;
        const std::array<double, 3> origin = argc == 6
            ? std::array<double, 3>{std::stod(argv[3]), std::stod(argv[4]), std::stod(argv[5])}
            : std::array<double, 3>{113.1232,87.3016,113.1232};
        Check(std::isfinite(spacing) && spacing > 0 && std::all_of(origin.begin(), origin.end(),
            [](double value) { return std::isfinite(value); }), "真实样本物理几何合法");
        Run(argc>1 ? argv[1]:nullptr, spacing, origin); return 0;
    }
    catch (const std::exception& e) { std::cerr << "[FAIL] " << e.what() << std::endl; return 1; }
}

int main(int argc,char** argv)
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
