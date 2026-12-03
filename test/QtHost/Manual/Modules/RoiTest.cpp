// 测试用途：通过既有公共入口显示 ROI 草稿、提交结果、取消及显隐。
#include "ModuleFactories.h"
#include "Host/RoiEditingHostFeature.h"
#include "Render/Internal/RenderEffectStateInternal.h"
#include "Support/RoiSelection.h"
#include "Support/ParameterEditor.h"
#include <vtkMatrix4x4.h>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
namespace Manual {
namespace {
std::array<double,16> GetRoiBox(const QJsonObject& p,const ImageDescriptor& source,const std::optional<std::array<double,16>>& existing={})
{
    if(p.contains("boxToSource") && !p["boxToSource"].isNull())return GetAffineMatrix(p["boxToSource"]);
    std::array<double,3> center{},size{};auto direction=source.direction;
    if(existing)for(int row=0;row<3;++row)center[row]=(*existing)[row*4+3];
    else {center=source.origin;for(int row=0;row<3;++row)for(int axis=0;axis<3;++axis)center[row]+=direction[row*3+axis]*source.spacing[axis]*(source.extent[2*axis]+source.extent[2*axis+1])*0.5;}
    for(int axis=0;axis<3;++axis){if(existing){double length=0;for(int row=0;row<3;++row)length+=(*existing)[row*4+axis]*(*existing)[row*4+axis];size[axis]=2*std::sqrt(length);for(int row=0;row<3;++row)direction[row*3+axis]=(*existing)[row*4+axis]/(size[axis]*0.5);}else size[axis]=(source.extent[2*axis+1]-source.extent[2*axis]+1)*source.spacing[axis]*0.5;}
    if(p.contains("centerMM") && !p["centerMM"].isNull())center=GetArray<double,3>(p["centerMM"]);
    if(p.contains("sizeMM") && !p["sizeMM"].isNull())size=GetArray<double,3>(p["sizeMM"]);
    if(p.contains("direction3D") && !p["direction3D"].isNull())direction=GetDirectionMatrix(p["direction3D"]);
    std::array<double,16> matrix=roiIdentityMatrix;
    for(int axis=0;axis<3;++axis)if(!(size[axis]>0) || !std::isfinite(size[axis]))throw std::invalid_argument("区域尺寸必须为有限正数");
    for(int row=0;row<3;++row){matrix[row*4+3]=center[row];for(int axis=0;axis<3;++axis)matrix[row*4+axis]=direction[row*3+axis]*size[axis]*0.5;}
    return GetAffineMatrix(GetValues(matrix));
}
QJsonObject RoiGeometryParameters(const RoiPrimitive& primitive)
{
    const auto shape=[&]() -> QString {switch(primitive.shape){case RoiShape::Sphere:return "Sphere";case RoiShape::Cylinder:return "Cylinder";case RoiShape::Cone:return "Cone";case RoiShape::RoundedRectangle:return "RoundedRectangle";case RoiShape::Ellipsoid:return "Ellipsoid";case RoiShape::EllipticCylinder:return "EllipticCylinder";case RoiShape::HalfSpace:return "HalfSpace";case RoiShape::Contour:return "Contour";case RoiShape::ProjectedContour:return "ProjectedContour";case RoiShape::Brush:return "Brush";case RoiShape::MaskReference:return "MaskReference";default:return "Box";}}();
    if(primitive.shape==RoiShape::RoundedRectangle){const auto rounded=primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{});
        return {{"shape",shape},{"planeToSource",GetValues(primitive.localToSource)},{"roundedSizeMM",QJsonArray{rounded.halfSize[0]*2,rounded.halfSize[1]*2}},{"cornerRadiusMM",rounded.radius},{"depthMM",GetValues(primitive.depth)}};}
    if(primitive.shape==RoiShape::EllipticCylinder){
        const auto& matrix=primitive.localToSource;
        const auto z=(primitive.depth[0]+primitive.depth[1])*.5;
        std::array<double,3> center{},size{},normal{};
        for(int r=0;r<3;++r)center[r]=matrix[r*4+3]+matrix[r*4+2]*z;
        for(int a=0;a<3;++a)size[a]=2.*std::hypot(matrix[a],matrix[4+a],matrix[8+a]);
        for(int r=0;r<3;++r)normal[r]=matrix[r*4+2]/(size[2]*.5);
        size[2]*=(primitive.depth[1]-primitive.depth[0])*.5;
        return {{"shape",shape},{"centerMM",GetValues(center)},{"sizeMM",GetValues(size)},{"axis",GetValues(normal)},
            {"planeToSource",GetValues(matrix)},{"depthMM",GetValues(primitive.depth)},
            {"isSliceEllipse",primitive.height>0.},{"circleRadius",primitive.height>0.?primitive.radius:0.}};
    }
    if(primitive.shape==RoiShape::Sphere)
        return {{"shape",shape},{"centerMM",GetValues(primitive.origin)},{"radius",primitive.radius}};
    if(primitive.shape==RoiShape::Cylinder || primitive.shape==RoiShape::Cone)
        return {{"shape",shape},{"centerMM",GetValues(primitive.origin)},{"axis",GetValues(primitive.normal)},
            {"radius",primitive.radius},{"height",primitive.height}};
    if(primitive.shape==RoiShape::HalfSpace)
        return {{"shape",shape},{"centerMM",GetValues(primitive.origin)},{"axis",GetValues(primitive.normal)}};
    if(primitive.shape==RoiShape::Brush){
        QJsonArray path;for(const auto& point:primitive.path)path.append(GetValues(point));
        return {{"shape",shape},{"centerMM",GetValues(primitive.path.empty()?primitive.origin:primitive.path.front())},
            {"radius",primitive.radius},{"pathMM",path},{"isSliceBrush",primitive.height>0},
            {"planeToSource",GetValues(primitive.localToSource)},{"depthMM",GetValues(primitive.depth)}};
    }
    if(primitive.shape==RoiShape::Contour || primitive.shape==RoiShape::ProjectedContour){
        QJsonArray rings;
        for(const auto& ring:primitive.contours){
            QJsonArray points;for(const auto& point:ring)points.append(GetValues(point));
            rings.append(points);
        }
        QJsonObject result{{"shape",shape},{"contours",rings},{"depthMM",GetValues(primitive.depth)}};
        if(primitive.shape==RoiShape::Contour)result["planeToSource"]=GetValues(primitive.localToSource);
        else{
            result["sourceToView"]=GetValues(primitive.sourceToView);
            result["viewToClip"]=GetValues(primitive.viewToClip);
        }
        return result;
    }
    if(primitive.shape==RoiShape::MaskReference){
        QJsonArray labels;for(auto label:primitive.labels)labels.append(QString::number(label));
        return {{"shape",shape},{"mask",primitive.mask?GetRefText(*primitive.mask):QString()},{"labels",labels}};
    }
    if(primitive.shape!=RoiShape::Box && primitive.shape!=RoiShape::Ellipsoid)return {{"shape",shape}};
    const auto& matrix=primitive.localToSource;
    std::array<double,3> center{},size{};std::array<double,9> direction{};
    for(int row=0;row<3;++row)center[row]=matrix[row*4+3];
    for(int axis=0;axis<3;++axis){double length=0;for(int row=0;row<3;++row)length+=matrix[row*4+axis]*matrix[row*4+axis];size[axis]=2*std::sqrt(length);for(int row=0;row<3;++row)direction[row*3+axis]=matrix[row*4+axis]/(size[axis]*0.5);}
    return {{"shape",shape},{"centerMM",GetValues(center)},{"sizeMM",GetValues(size)},{"direction3D",GetValues(direction)},{"boxToSource",QJsonValue()}};
}
RoiPrimitive GetRoiPrimitive(const QJsonObject& p,const ImageDescriptor& source,
    std::optional<RoiPrimitive> existing={})
{
    auto primitive=existing ? std::move(*existing):RoiPrimitive{};
    const auto shape=p.contains("shape") ? GetEnum<RoiShape>(p,"shape",{{"Box",RoiShape::Box},{"RoundedRectangle",RoiShape::RoundedRectangle},{"Cone",RoiShape::Cone},{"Sphere",RoiShape::Sphere},{"Cylinder",RoiShape::Cylinder},{"Ellipsoid",RoiShape::Ellipsoid},{"EllipticCylinder",RoiShape::EllipticCylinder},{"HalfSpace",RoiShape::HalfSpace},{"Contour",RoiShape::Contour},{"ProjectedContour",RoiShape::ProjectedContour},{"Brush",RoiShape::Brush},{"MaskReference",RoiShape::MaskReference}}):primitive.shape;
    const bool reuseGeometry=existing && shape==primitive.shape;
    if (shape!=primitive.shape) {primitive={};primitive.shape=shape;}
    if(primitive.shape==RoiShape::Box || primitive.shape==RoiShape::Ellipsoid)
        primitive.localToSource=GetRoiBox(p,source,reuseGeometry
            ? std::optional<std::array<double,16>>{primitive.localToSource}:std::nullopt);
    else if (shape==RoiShape::Sphere || shape==RoiShape::Cylinder || shape==RoiShape::Cone || shape==RoiShape::HalfSpace) {
        if(p.contains("centerMM") && !p["centerMM"].isNull())primitive.origin=GetArray<double,3>(p["centerMM"]);
        if (shape!=RoiShape::HalfSpace) primitive.radius=GetNumber(p,"radius");
        else primitive.normal=GetArray<double,3>(p["axis"]);
        if(primitive.shape==RoiShape::Cylinder || primitive.shape==RoiShape::Cone){primitive.normal=GetArray<double,3>(p["axis"]);primitive.height=GetNumber(p,"height");}
    } else if(shape==RoiShape::RoundedRectangle){
        const auto size=GetArray<double,2>(p["roundedSizeMM"]);primitive.roundedRectangle=RoiRoundedRectangleParams{{size[0]*.5,size[1]*.5},GetNumber(p,"cornerRadiusMM")};
        primitive.localToSource=GetAffineMatrix(p["planeToSource"]);primitive.depth=GetArray<double,2>(p["depthMM"]);
        if(!reuseGeometry && primitive.localToSource==roiIdentityMatrix){const auto box=GetRoiBox({},source);
            for(int row=0;row<3;++row){primitive.localToSource[row*4+3]=box[row*4+3];for(int axis=0;axis<3;++axis)primitive.localToSource[row*4+axis]=source.direction[row*3+axis];}}
    } else if (shape==RoiShape::Contour || shape==RoiShape::ProjectedContour) {
        primitive.contours.clear();for (const auto& ring:p["contours"].toArray()) {std::vector<std::array<double,2>> points;for (const auto& point:ring.toArray()) points.push_back(GetArray<double,2>(point));primitive.contours.push_back(std::move(points));}
        primitive.depth=GetArray<double,2>(p["depthMM"]);
        if (shape==RoiShape::Contour) primitive.localToSource=GetAffineMatrix(p["planeToSource"]);
        else {primitive.sourceToView=GetAffineMatrix(p["sourceToView"]);primitive.viewToClip=GetArray<double,16>(p["viewToClip"]);}
    } else if(shape==RoiShape::EllipticCylinder){
        primitive.localToSource=GetAffineMatrix(p["planeToSource"]);
        primitive.depth=GetArray<double,2>(p["depthMM"]);
        if(reuseGeometry && p.contains("isSliceEllipse"))primitive.height=GetBool(p,"isSliceEllipse")?1.:0.;
        if(reuseGeometry && p.contains("circleRadius"))primitive.radius=GetNumber(p,"circleRadius");
    } else if (shape==RoiShape::Brush) {
        primitive.radius=GetNumber(p,"radius");primitive.path.clear();for (const auto& point:p["pathMM"].toArray()) primitive.path.push_back(GetArray<double,3>(point));
        primitive.height=GetBool(p,"isSliceBrush") ? 1:0;primitive.depth=GetArray<double,2>(p["depthMM"]);
        primitive.localToSource=GetAffineMatrix(p["planeToSource"]);
    } else if (shape==RoiShape::MaskReference) {
        primitive.mask=GetRef(p["mask"]);primitive.labels.clear();for (const auto& value:p["labels"].toArray()) primitive.labels.push_back(GetId(value));
    }
    return primitive;
}
bool SameRoiPrimitive(const RoiPrimitive& a,const RoiPrimitive& b)
{
    return a.shape==b.shape && a.localToSource==b.localToSource && a.origin==b.origin && a.normal==b.normal
        && a.boundaryPolicy==b.boundaryPolicy && a.radius==b.radius && a.height==b.height
        && a.contours==b.contours && a.path==b.path && a.depth==b.depth && a.labels==b.labels
        && a.mask==b.mask && a.voxels==b.voxels && a.roundedRectangle.has_value()==b.roundedRectangle.has_value() && (!a.roundedRectangle || (a.roundedRectangle->halfSize==b.roundedRectangle->halfSize && a.roundedRectangle->radius==b.roundedRectangle->radius)) && a.sourceToView==b.sourceToView && a.viewToClip==b.viewToClip;
}
QJsonObject RoiMetadataParameters(const QJsonObject& p){return {{"name",GetText(p,"name")},{"group",GetText(p,"group")},{"description",GetText(p,"description")}};}
QJsonObject RoiToolParameters(QJsonObject parameters)
{
    for(const auto* key:{"name","group","description","outputMode","isArchived"})parameters.remove(key);
    return parameters;
}
void SetRoiFields(ParameterEditor& form,bool sliceEllipse)
{
    const auto* field=form.GetField("shape");const auto shape=field?field->GetValue().toString():QString("Box");
    const bool affine=shape=="Box" || shape=="Ellipsoid";
    const bool elliptical=shape=="EllipticCylinder";
    form.SetFieldApplicability({{"boxToSource",affine},{"sizeMM",affine || elliptical},{"direction3D",affine},
        {"isSliceEllipse",false},{"circleRadius",false},
        {"radius",shape=="Sphere" || shape=="Cylinder" || shape=="Cone" || shape=="Brush"},
        {"axis",shape=="Cylinder" || shape=="Cone" || shape=="HalfSpace" || (elliptical && !sliceEllipse)},{"height",shape=="Cylinder" || shape=="Cone"},
        {"centerMM",shape!="RoundedRectangle"},{"roundedSizeMM",shape=="RoundedRectangle"},{"cornerRadiusMM",shape=="RoundedRectangle"},
        {"contours",shape=="Contour" || shape=="ProjectedContour"},{"planeToSource",shape=="Contour" || shape=="Brush" || shape=="RoundedRectangle" || shape=="EllipticCylinder"},
        {"depthMM",shape=="EllipticCylinder" || shape=="RoundedRectangle" || shape=="Contour" || shape=="ProjectedContour" || shape=="Brush"},
        {"sourceToView",shape=="ProjectedContour"},{"viewToClip",shape=="ProjectedContour"},
        {"pathMM",shape=="Brush"},{"isSliceBrush",shape=="Brush"},{"mask",shape=="MaskReference"},{"labels",shape=="MaskReference"}});
}
RoiMetadata GetRoiMetadata(const QJsonObject& p){return {GetText(p,"name").toStdString(),GetText(p,"group").toStdString(),GetText(p,"description").toStdString(),GetBool(p,"isArchived")};}

unsigned GetAdaptiveIterations(const QJsonObject& p)
{
    try{const auto value=p["adaptiveIterations"];std::uint64_t count=0;
        if(value.isString())count=GetId(value);else{const auto number=GetNumber(p,"adaptiveIterations");if(number<0 || number>UINT_MAX || std::floor(number)!=number)throw std::invalid_argument("range");count=static_cast<std::uint64_t>(number);}
        if(count>UINT_MAX)throw std::invalid_argument("range");return static_cast<unsigned>(count);
    }catch(const std::exception&){throw std::invalid_argument("迭代次数必须为0到UINT_MAX的整数或十进制整数字符串");}
}

RoiOperationRequest GetOperationRequest(const QString& action,const QJsonObject& p,const std::vector<DataRevisionRef>& visibleRois,const std::optional<DataRevisionRef>& editTarget)
{
    RoiOperationRequest request;request.output=GetEnum<RoiOutputMode>(p,"outputMode",{{"UpdateTarget",RoiOutputMode::UpdateTarget},{"CreateNew",RoiOutputMode::CreateNew}});
    const auto connectivity=[&]{return GetEnum<RoiConnectivity>(p,"connectivity",{{"Faces",RoiConnectivity::Faces},{"Full",RoiConnectivity::Full}});};
    if(QStringList{"Union","Intersection","Difference","Merge"}.contains(action)) {
        RoiBooleanParams params;params.operation=action=="Intersection"?RoiBooleanOperation::Intersection:action=="Difference"?RoiBooleanOperation::Difference:RoiBooleanOperation::Union;
        for(const auto& value:p["operands"].toArray())params.operands.push_back(GetRef(value));request.params=std::move(params);
        if(action=="Merge")request.output=RoiOutputMode::CreateNew;
    } else if(QStringList{"Dilate","Erode","Open","Close"}.contains(action)) {
        RoiMorphologyParams params;params.operation=action=="Erode"?RoiMorphologyOperation::Erode:action=="Open"?RoiMorphologyOperation::Open:action=="Close"?RoiMorphologyOperation::Close:RoiMorphologyOperation::Dilate;
        params.radius=GetNumber(p,"radius");params.unit=GetEnum<RoiRadiusUnit>(p,"radiusUnit",{{"Millimetres",RoiRadiusUnit::Millimetres},{"Voxels",RoiRadiusUnit::Voxels}});const auto kernel=GetEnum<RoiMorphologyKernel>(p,"kernelShape",{{"Sphere",RoiMorphologyKernel::Sphere},{"Box",RoiMorphologyKernel::Box}});if(kernel==RoiMorphologyKernel::Box)params.kernel=kernel;request.params=params;
    } else if(action=="Refinement" || action=="Smoothing"){
        RoiMorphologyParams params;params.operation=action=="Refinement"?RoiMorphologyOperation::Refinement:RoiMorphologyOperation::Smoothing;
        if(action=="Refinement")params.refinement=RoiRefinementParams{GetNumber(p,"searchDistanceMM"),GetNumber(p,"edgeThreshold")};
        else params.smoothing=RoiSmoothingParams{GetNumber(p,"smoothStrength")};request.params=std::move(params);
    } else if(QStringList{"RemoveSmall","KeepLargest","KeepSelected","Split","FillHoles"}.contains(action)) {
        RoiComponentParams params;params.operation=action=="KeepLargest"?RoiComponentOperation::KeepLargest:action=="KeepSelected"?RoiComponentOperation::KeepSelected:action=="Split"?RoiComponentOperation::Split:action=="FillHoles"?RoiComponentOperation::FillHoles:RoiComponentOperation::RemoveSmall;
        params.connectivity=connectivity();
        // 表单只提交本操作适用的字段，不能要求用户填写其他分量操作的隐藏参数。
        if(action=="RemoveSmall")params.minimumVolume=GetNumber(p,"minimumVolumeMM3");
        if(action=="FillHoles")params.maximumHoleVolume=GetNumber(p,"maximumHoleVolumeMM3");
        if(action=="Split")params.keepInput=GetBool(p,"keepInput");
        if(action=="KeepSelected")for(const auto& value:p["componentLabels"].toArray()){const auto label=GetId(value);if(label>UINT32_MAX)throw std::invalid_argument("分量标签超出表示范围");params.labels.push_back(static_cast<std::uint32_t>(label));}request.params=std::move(params);
    } else if(action=="Threshold" || action=="Grow") {
        RoiThresholdParams params;params.mode=action=="Grow"?RoiThresholdMode::SeedGrow:RoiThresholdMode::Threshold;if(action=="Threshold" || !GetBool(p,"useVgGrowth"))params.range=GetArray<double,2>(p["grayRange"]);if(action=="Grow"){
            params.connectivity=connectivity();for(const auto& point:p["seedsMM"].toArray())params.seeds.push_back(GetArray<double,3>(point));
            if(GetBool(p,"useVgGrowth")){
                RoiGrowParams grow;grow.mode=GetEnum<RoiGrowMode>(p,"growMode",{{"Static",RoiGrowMode::Static},{"Dynamic",RoiGrowMode::Dynamic},{"Adaptive",RoiGrowMode::Adaptive}});
                grow.tolerancePercent=GetNumber(p,"tolerancePercent");
                if(GetBool(p,"limitGrowRadius"))grow.maximumRadiusMm=GetNumber(p,"maximumRadiusMM");
                if(GetBool(p,"isGrow2D")){const auto slice=GetArray<int,2>(p["growSlice"]);if(slice[0]<0)throw std::invalid_argument("切片轴必须为0、1或2");grow.slice=RoiGrowSlice{unsigned(slice[0]),slice[1]};}
                const auto local=GetId(p["localRadiusVoxels"]);if(local>UINT_MAX)throw std::invalid_argument("局部邻域半径过大");grow.localRadiusVoxels=unsigned(local);
                if(!p["stayRoi"].toString().isEmpty())grow.domain=GetRef(p["stayRoi"]);
                for(const auto& value:p["excludedRois"].toArray())grow.excludedRois.push_back(GetRef(value));
                if(GetBool(p,"avoidVisibleRois")){
                    for(const auto& ref:visibleRois)if((!editTarget || ref.entityId!=editTarget->entityId) && std::find(grow.excludedRois.begin(),grow.excludedRois.end(),ref)==grow.excludedRois.end())grow.excludedRois.push_back(ref);}
                params.grow=std::move(grow);
            }
        }request.params=std::move(params);
    } else if(QStringList{"AdaptiveRectangle","AdaptivePolygon","AdaptiveLine"}.contains(action)){
        RoiThresholdParams params;params.mode=action=="AdaptiveRectangle"?RoiThresholdMode::AdaptiveRectangle:action=="AdaptivePolygon"?RoiThresholdMode::AdaptivePolygon:RoiThresholdMode::AdaptiveLine;
        RoiAdaptiveParams adaptive;
        if(action=="AdaptiveRectangle"){
            adaptive.isoValue=GetNumber(p,"adaptiveIso");adaptive.iterations=GetAdaptiveIterations(p);adaptive.voidSizeVoxels=GetNumber(p,"voidSizeVoxels");}
        else{adaptive.searchDistanceMm=GetNumber(p,"searchDistanceMM");adaptive.edgeThreshold=GetNumber(p,"edgeThreshold");adaptive.smoothing=GetNumber(p,"edgeSmoothing");if(action=="AdaptiveLine")adaptive.lineRadiusMm=GetNumber(p,"lineRadiusMM");}
        params.adaptive=adaptive;request.params=std::move(params);
    } else if(action=="Crack"){
        RoiThresholdParams params;params.mode=RoiThresholdMode::Crack;params.connectivity=connectivity();
        for(const auto& point:p["seedsMM"].toArray())params.seeds.push_back(GetArray<double,3>(point));
        RoiCrackParams crack;crack.type=GetEnum<RoiCrackType>(p,"crackType",{{"Planar",RoiCrackType::Planar},{"Linear",RoiCrackType::Linear},{"Free",RoiCrackType::Free}});
        crack.qualityThreshold=GetNumber(p,"crackQuality");if(GetBool(p,"limitCrackBox"))crack.indexBounds=GetArray<int,6>(p["crackBounds"]);
        if(!p["seedRoi"].toString().isEmpty())crack.seedRoi=GetRef(p["seedRoi"]);params.crack=crack;request.params=std::move(params);
    } else if(action=="Invert") {RoiInvertParams params;if(!p["domainRoi"].toString().isEmpty())params.domain=GetRef(p["domainRoi"]);request.params=params;}
    else if(action=="Clear")request.params=RoiClearParams{};
    else if(action=="SurfaceMesh") {
        RoiMeshParams params;params.mesh=GetRef(p["mesh"]);
        params.mode=GetEnum<RoiMeshMode>(p,"mode",{{"Interior",RoiMeshMode::Interior},{"Layer",RoiMeshMode::Layer}});
        if(p.contains("meshToSource"))params.meshToSource=GetAffineMatrix(p["meshToSource"]);
        if(p.contains("inwardMM"))params.inward=GetNumber(p,"inwardMM");
        if(p.contains("outwardMM"))params.outward=GetNumber(p,"outwardMM");
        params.hasOrientation=GetBool(p,"hasOrientation");
        request.params=std::move(params);
    }
    else if(action=="Transform") {RoiTransformParams params;params.sourceToTarget=GetAffineMatrix(p["sourceToTarget"]);params.rasterize=GetBool(p,"rasterize");if(!p["targetSource"].toString().isEmpty())params.targetSource=GetRef(p["targetSource"]);params.labelPolicy=GetEnum<RoiTransformLabelPolicy>(p,"labelPolicy",{{"BinaryOne",RoiTransformLabelPolicy::BinaryOne},{"PreserveSourceLabels",RoiTransformLabelPolicy::PreserveSourceLabels}});params.geometryPolicy=GetEnum<RoiTransformGeometryPolicy>(p,"geometryPolicy",{{"Legacy",RoiTransformGeometryPolicy::Legacy},{"ReencodeRepresentableV1",RoiTransformGeometryPolicy::ReencodeRepresentableV1}});params.domainPolicy=GetEnum<RoiTransformDomainPolicy>(p,"domainPolicy",{{"Legacy",RoiTransformDomainPolicy::Legacy},{"InverseMappedSourceV1",RoiTransformDomainPolicy::InverseMappedSourceV1}});request.params=params;}
    return request;
}

}
ModulePanel* CreateRoiTest(TestContext context,std::shared_ptr<RoiEditingHostFeature> feature,QWidget* parent)
{
    auto* panel=new ModulePanel(context,"Roi",parent);
    const QJsonObject parameters{{"name","区域"},{"group",""},{"description",""},{"centerMM",QJsonValue()},
        {"sizeMM",QJsonValue()},{"direction3D",QJsonValue()},{"boxToSource",QJsonValue()},
        {"cornerRadiusMM",0.25},{"roundedSizeMM",QJsonArray{2,2}},{"axis",QJsonArray{0,0,1}},{"radius",1.0},{"height",2.0},{"shape","Box"},{"selectionMode","Replace"},{"outputMode","CreateNew"},{"isArchived",false},
        {"planeToSource",GetValues(roiIdentityMatrix)},{"sourceToView",GetValues(roiIdentityMatrix)},{"viewToClip",GetValues(roiIdentityMatrix)},
        {"depthMM",QJsonArray{-0.5,0.5}},{"contours",QJsonArray{QJsonArray{QJsonArray{-1,-1},QJsonArray{1,-1},QJsonArray{1,1},QJsonArray{-1,1}}}},
        {"pathMM",QJsonArray{QJsonArray{0,0,0}}},{"isSliceBrush",false},
        {"isSliceEllipse",false},{"circleRadius",0.},{"mask",""},{"labels",QJsonArray{}}};
    auto editTarget=std::make_shared<std::optional<DataRevisionRef>>();
    auto crackSource=std::make_shared<std::optional<DataRevisionRef>>();
    auto appliedMetadata=std::make_shared<QJsonObject>();auto observedPrimitive=std::make_shared<std::optional<RoiPrimitive>>();
    auto appliedToolParameters=std::make_shared<QJsonObject>();
    auto pendingSave=std::make_shared<std::optional<std::uint64_t>>();auto pendingOperation=std::make_shared<std::optional<std::uint64_t>>();
    struct OperationDraft { QString action; QJsonObject parameters; };
    struct OperationDraftState {
        OperationDraft current;
        OperationDraft origin;
    };
    auto operationDraft = std::make_shared<OperationDraftState>();
    const auto remember=[panel,feature,appliedMetadata,observedPrimitive,appliedToolParameters](const RoiPrimitive& primitive,const QJsonObject& metadata) {
        *appliedMetadata=metadata;*observedPrimitive=primitive;
        auto patch=RoiGeometryParameters(primitive);for(auto it=metadata.begin();it!=metadata.end();++it)patch[it.key()]=it.value();
        const auto state=feature->GetState();patch["outputMode"]=state.output==RoiOutputMode::CreateNew?"CreateNew":"UpdateTarget";
        patch["selectionMode"]=state.selection==RoiSelectionMode::Add?"Add":state.selection==RoiSelectionMode::Subtract?"Subtract":state.selection==RoiSelectionMode::Intersect?"Intersect":"Replace";
        panel->SetParameterPatch("SetDraft",patch);
        if(auto* form=panel->GetParameterEditor("SetDraft"))SetRoiFields(*form,patch.value("isSliceEllipse").toBool());
        // 以控件实际呈现的值记录对应关系；矩阵分解往返不代表用户编辑了几何。
        *appliedToolParameters=RoiToolParameters(panel->GetActionParameters("SetDraft"));
    };
    const auto syncGeometry=[panel,observedPrimitive,appliedToolParameters](const RoiPrimitive& tool){
        const auto patch=RoiGeometryParameters(tool);
        if(!*observedPrimitive || !SameRoiPrimitive(**observedPrimitive,tool)){
            if(auto* form=panel->GetParameterEditor("SetDraft")){
                form->SetPatch(patch);
                SetRoiFields(*form,patch.value("isSliceEllipse").toBool());
            }
            *appliedToolParameters=RoiToolParameters(panel->GetActionParameters("SetDraft"));
            *observedPrimitive=tool;
        }
        return patch;
    };
    panel->getRoiDraftGeometry=[feature,syncGeometry]{
        const auto state=feature->GetState();
        return QJsonObject{{"hasDraft",state.hasDraft},{"isDragging",state.isDragging},
            {"brushRadius",state.drawingBrushRadius?QJsonValue(*state.drawingBrushRadius):QJsonValue()},
            {"pickedSeed",state.pickedSeed?QJsonValue(GetValues(*state.pickedSeed)):QJsonValue()},
            {"pickedSeedRevision",QString::number(state.pickedSeedRevision)},
            {"geometry",state.tool && state.tool->shape!=RoiShape::VoxelSet?syncGeometry(*state.tool):QJsonObject{}}};
    };
    const auto finishSave=[panel](std::uint64_t id,const QString& status,RoiError error,std::optional<DataRevisionRef> saved) {
        panel->SetComplete(id,status,{{"error",int(error)},{"roi",saved?GetRefText(*saved):QString()},
            {"message",saved?"区域已保存，可用于分析":""}});
        auto& workflow=panel->GetContext().workflow;
        if(status=="Succeeded" && saved && !workflow.roiConsumer.isEmpty()){
            const auto consumer=workflow.roiConsumer;workflow.roiConsumer={};
            if(workflow.onNavigate)workflow.onNavigate(consumer["module"].toString(),consumer["action"].toString(),
                {{consumer["key"].toString(),GetRefText(*saved)}});
        }
    };
    auto beginParameters=parameters;beginParameters["shape"]="Box";
    struct PageSuspension { bool paused = false, restoreVisibility = false, userHidden = false; };
    auto suspension = std::make_shared<PageSuspension>();
    panel->AttachAction("Begin",beginParameters,[panel,feature,remember,editTarget,suspension](auto id,const auto& p) {
        const auto source=panel->GetSession()->GetImageDescriptor();if(!source)throw std::invalid_argument("没有当前体数据");
        RoiRequest draft;draft.definition.source=source->dataRevision;draft.metadata=GetRoiMetadata(p);
        // 输出方式在 Begin 阶段就决定基础请求：UpdateTarget 必须携带目标修订，
        // 否则 Host 没有 m_updateTarget，后续提交会退化成新建并产生第二个区域。
        // Begin 的默认调用不携带 outputMode；缺省按新建处理，不能因空值抛参数错误。
        const auto outputMode = p.value("outputMode").toString().isEmpty()
            ? RoiOutputMode::CreateNew
            : GetEnum<RoiOutputMode>(p,"outputMode",{{"CreateNew",RoiOutputMode::CreateNew},{"UpdateTarget",RoiOutputMode::UpdateTarget}});
        std::optional<DataRevisionRef> updateTarget;
        if(outputMode==RoiOutputMode::UpdateTarget){
            updateTarget=GetSelectedRoi(*panel->GetSession(),p["roi"],source->dataRevision);
            if(!updateTarget)throw std::invalid_argument("请先在场景树选择要更新的区域");
            draft.action=RoiAction::SetGeometry;draft.expectedRoi=updateTarget;
        }
        RoiNode node;auto values=p;
        if(!values.contains("centerMM") || values["centerMM"].isNull()){
            const auto matrix=GetRoiBox({},*source);
            values["centerMM"]=QJsonArray{matrix[3],matrix[7],matrix[11]};
        }
        // 更新目标沿用目标区域名称/分组，避免无意重命名；用户显式改名仍按表单提交。
        if(updateTarget){
            if(const auto previous=panel->GetSession()->GetRoiDescriptor(*updateTarget)){
                values["name"]=QString::fromStdString(previous->metadata.name);
                values["group"]=QString::fromStdString(previous->metadata.group);
                values["description"]=QString::fromStdString(previous->metadata.description);
                values["isArchived"]=previous->metadata.isArchived;
                draft.metadata=GetRoiMetadata(values);
            }
        }
        // 新建工具没有已有几何；按源范围初始化，不能把单位矩阵当成 2 mm 盒。
        if(p.value("__emptyDrawing").toBool())node.kind=RoiNodeKind::Empty;
        else node.primitive=GetRoiPrimitive(values,*source);
        draft.definition.nodes.push_back(node);
        const auto reference=panel->GetSession()->GetRenderViewState({"primary-3d"});
        RoiEditingRequest request;request.action=RoiEditingAction::Begin;request.draft=std::move(draft);const auto result=feature->SendRequest(request);
        if(result.error==RoiError::None){
            suspension->userHidden = false;
            *editTarget=updateTarget;
            if(node.kind==RoiNodeKind::Primitive)remember(node.primitive,updateTarget?RoiMetadataParameters(values):RoiMetadataParameters(p));
            else panel->SetParameterPatch("SetDraft",{{"outputMode",outputMode==RoiOutputMode::UpdateTarget?"UpdateTarget":"CreateNew"}});
        }
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)},
            {"requestedSource",GetRefText(source->dataRevision)},{"referenceSource",reference?GetRefText(reference->dataRevision):QString()},
            {"referenceBindingRevision",reference?QString::number(reference->bindingRevision):QString()}});
    },TestPolicy::Interaction,true);
    panel->AttachAction("SetDrawingSelection",{},[panel,feature](auto id,const auto& p){
        RoiEditingRequest request;request.action=RoiEditingAction::SetDraft;
        request.selection=GetEnum<RoiSelectionMode>(p,"selectionMode",{{"Replace",RoiSelectionMode::Replace},
            {"Add",RoiSelectionMode::Add},{"Subtract",RoiSelectionMode::Subtract},{"Intersect",RoiSelectionMode::Intersect}});
        const auto result=feature->SendRequest(request);
        if(result.error==RoiError::None)panel->SetParameterPatch("SetDraft",{{"selectionMode",p["selectionMode"]}});
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)}});
    },TestPolicy::Interaction);
    panel->applyRoiDraftParameters=[panel,feature,remember](const QJsonObject& p) {
        const auto state=feature->GetState();const auto source=panel->GetSession()->GetImageDescriptor();
        if(!source || !state.draft || state.draft->source!=source->dataRevision)throw std::invalid_argument("请先建立当前输入的 ROI");
        RoiEditingRequest request;request.action=RoiEditingAction::SetDraft;request.primitive=GetRoiPrimitive(p,*source,state.tool?*state.tool:state.draft->nodes.front().primitive);
        request.editsActivePrimitive=p.value("__editActivePrimitive").toBool();
        request.selection=GetEnum<RoiSelectionMode>(p,"selectionMode",{{"Replace",RoiSelectionMode::Replace},{"Add",RoiSelectionMode::Add},{"Subtract",RoiSelectionMode::Subtract},{"Intersect",RoiSelectionMode::Intersect}});
        request.output=GetEnum<RoiOutputMode>(p,"outputMode",{{"CreateNew",RoiOutputMode::CreateNew},{"UpdateTarget",RoiOutputMode::UpdateTarget}});
        RoiRequest metadata;metadata.definition.source=state.draft->source;metadata.metadata=GetRoiMetadata(p);request.draft=std::move(metadata);
        const auto result=feature->SendRequest(request);if(result.error==RoiError::None)remember(*request.primitive,RoiMetadataParameters(p));
        return result.error;
    };
    panel->AttachAction("SetDraft",parameters,[panel](auto id,const auto& p) {
        const auto error=panel->applyRoiDraftParameters(p);
        panel->SetComplete(id,error==RoiError::None?"Succeeded":"Failed",{{"error",int(error)}});
    },TestPolicy::Interaction,true);
    for (const auto& action:std::vector<std::pair<QString,RoiEditingAction>>{
        {"Commit",RoiEditingAction::Commit},{"Cancel",RoiEditingAction::Cancel},{"Visibility",RoiEditingAction::SetVisible}}) {
        panel->AttachAction(action.first,action.second==RoiEditingAction::SetVisible?QJsonObject{{"isVisible",true},{"roi",""}}:QJsonObject{},
            [panel,feature,action,pendingSave,pendingOperation,observedPrimitive,appliedToolParameters,finishSave,operationDraft,editTarget,suspension](auto id,const auto& p) {
                RoiEditingRequest request;request.action=action.second;
                if(request.action==RoiEditingAction::SetVisible){request.isVisible=GetBool(p,"isVisible");if(!p["roi"].toString().isEmpty())request.roi=GetRef(p["roi"]);}
                auto state=feature->GetState();
                if(request.action==RoiEditingAction::Commit && state.draft){
                    // GetActionParameters 直接解析当前控件，包含尚未失去焦点的文本。
                    const auto current=panel->GetActionParameters("SetDraft");
                    RoiRequest draft;draft.definition.source=state.draft->source;draft.metadata=GetRoiMetadata(current);request.draft=std::move(draft);
                    request.output=GetEnum<RoiOutputMode>(current,"outputMode",{{"CreateNew",RoiOutputMode::CreateNew},{"UpdateTarget",RoiOutputMode::UpdateTarget}});
                    const auto selection=GetEnum<RoiSelectionMode>(current,"selectionMode",{{"Replace",RoiSelectionMode::Replace},{"Add",RoiSelectionMode::Add},{"Subtract",RoiSelectionMode::Subtract},{"Intersect",RoiSelectionMode::Intersect}});
                    const auto source=panel->GetSession()->GetImageDescriptor();if(!source)throw std::invalid_argument("源数据不可用");
                    // 工具草稿保存：几何已在草稿里，跳过按表单重建图元，避免表单数组长度与当前形状不匹配。
                    const bool draftOnly=p.value("__draftOnly").toBool();
                    if(!draftOnly && (state.tool || *observedPrimitive) && RoiToolParameters(current)!=*appliedToolParameters){
                        request.primitive=GetRoiPrimitive(current,*source,state.tool?*state.tool:**observedPrimitive);request.selection=selection;}
                    if(!request.primitive && !operationDraft->current.action.isEmpty() && state.operation.error!=RoiError::Unavailable){
                        const auto parameters=panel->GetActionParameters(operationDraft->current.action);
                        const auto operation=GetOperationRequest(operationDraft->current.action,parameters,state.visibleRois,*editTarget);
                        if(parameters!=operationDraft->current.parameters){
                            const auto changed=feature->SendOperationAsync(operation, /*begins=*/false);
                            if(changed.status!=RoiEditingAdmissionStatus::Accepted)throw std::invalid_argument("运算参数无法更新");
                            operationDraft->current.parameters=parameters;state=feature->GetState();}
                        request.output=state.output;
                    }
                }
                if(request.action==RoiEditingAction::Commit && (state.isComputing || state.isSaving)){
                    const auto admission=feature->SendRequestAsync(request,{});
                    if(admission.status==RoiEditingAdmissionStatus::Accepted){*pendingSave=id;panel->SetAdmission(id,true);return;}
                    finishSave(id,"Failed",admission.rejectionError,std::nullopt);return;
                }
                const auto result=feature->SendRequest(request);
                if(request.action==RoiEditingAction::SetVisible && !request.roi.has_value()
                    && result.error==RoiError::None) {
                    suspension->userHidden = !request.isVisible;
                    if (suspension->userHidden) suspension->restoreVisibility = false;
                }
                if(request.action==RoiEditingAction::Cancel && result.error==RoiError::None)
                    suspension->userHidden = false;
                if(request.action==RoiEditingAction::Cancel){if(*pendingSave){const auto old=**pendingSave;pendingSave->reset();panel->SetComplete(old,"Cancelled");}if(*pendingOperation){const auto old=**pendingOperation;pendingOperation->reset();panel->SetComplete(old,"Cancelled");}}
                finishSave(id,result.error==RoiError::None?"Succeeded":"Failed",result.error,
                    result.roi?std::optional<DataRevisionRef>{result.roi->revision}:std::nullopt);
                if(request.action==RoiEditingAction::Cancel)panel->GetContext().workflow.roiConsumer={};
            },action.second==RoiEditingAction::Cancel?TestPolicy::Stop:TestPolicy::View);
    }
    panel->AttachAction("Edit",{{"roi",""}},[panel,feature,remember,editTarget,suspension](auto id,const auto& p) {
        const auto input=panel->GetSession()->GetImageDescriptor();
        if(!input)throw std::invalid_argument("请先选择源数据");
        const auto ref=GetSelectedRoi(*panel->GetSession(),p["roi"],input->dataRevision);
        if(!ref)throw std::invalid_argument("请选择已有区域");
        const auto roi=panel->GetSession()->GetRoiDescriptor(*ref);
        RoiRequest draft;draft.action=RoiAction::SetGeometry;draft.definition=roi->definition;
        draft.metadata=roi->metadata;draft.expectedRoi=roi->revision;
        const auto reference=panel->GetSession()->GetRenderViewState({"primary-3d"});
        RoiEditingRequest request;request.action=RoiEditingAction::Begin;request.draft=std::move(draft);
        const auto result=feature->SendRequest(request);
        if(result.error==RoiError::None){
            suspension->userHidden = false;
            *editTarget=ref;
            if(const auto tool=feature->GetState().tool)remember(*tool,
                {{"name",QString::fromStdString(roi->metadata.name)},{"group",QString::fromStdString(roi->metadata.group)},
                    {"description",QString::fromStdString(roi->metadata.description)}});
        }
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)},
            {"requestedSource",GetRefText(input->dataRevision)},{"referenceSource",reference?GetRefText(reference->dataRevision):QString()},
            {"referenceBindingRevision",reference?QString::number(reference->bindingRevision):QString()}});
    },TestPolicy::Interaction,true);
    panel->AttachAction("SetMetadata",{{"roi",""},{"name","区域"},{"group",""},{"description",""},{"isArchived",false}},[panel](auto id,const auto& p) {
        const auto roi=panel->GetSession()->GetRoiDescriptor(GetRef(p["roi"]));
        if(!roi)throw std::invalid_argument("所选区域不可用");
        RoiRequest request;request.action=RoiAction::SetMetadata;request.expectedRoi=roi->revision;
        request.expectedCatalogRevision=roi->catalogRevision;
        request.metadata={GetText(p,"name").toStdString(),GetText(p,"group").toStdString(),GetText(p,"description").toStdString(),GetBool(p,"isArchived")};
        const auto result=panel->GetSession()->SetRoi(request);
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)}});
    });
    panel->AttachAction("SetPresentation",{{"roi",""},{"volumeEnabled",false},{"colourByObject",false},{"colourExplicit",false},{"roiColour",QJsonArray{0.192,0.373,0.616}},{"roiOpacity",1.},{"boundaryDisplay","Default"}},[panel,feature](auto id,const auto& p){
        RoiEditingRequest request;request.action=RoiEditingAction::SetPresentation;request.roi=GetRef(p["roi"]);RoiPresentationSettings settings;
        settings.volumeEnabled=GetBool(p,"volumeEnabled");settings.isColourByObject=GetBool(p,"colourByObject");settings.opacityScale=GetNumber(p,"roiOpacity");
        settings.hasExplicitColour=GetBool(p,"colourExplicit");settings.colour=GetArray<double,3>(p["roiColour"]);
        settings.boundary=GetEnum<RoiBoundaryDisplay>(p,"boundaryDisplay",{{"Default",RoiBoundaryDisplay::Default},{"AllOnTop",RoiBoundaryDisplay::AllOnTop},{"Off",RoiBoundaryDisplay::Off}});request.presentation=settings;
        const auto result=feature->SendRequest(request);panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)},{"message",QString::fromStdString(result.message)},{"renderStatus",settings.volumeEnabled?"等待体素准备与实际帧":"已禁用独立体渲染"}});
    });
    panel->AttachAction("Copy",{{"roi",""},{"name","区域副本"}},[panel](auto id,const auto& p) {
        const auto roi=panel->GetSession()->GetRoiDescriptor(GetRef(p["roi"]));
        if(!roi)throw std::invalid_argument("所选区域不可用");
        RoiRequest request;request.action=RoiAction::Copy;request.copyFrom=roi->revision;
        request.expectedCatalogRevision=roi->catalogRevision;request.metadata=roi->metadata;
        request.metadata.name=GetText(p,"name").toStdString();request.metadata.isArchived=false;
        const auto result=panel->GetSession()->SetRoi(request);
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)},
            {"roi",result.roi?GetRefText(result.roi->revision):QString()}});
    });
    const QJsonObject operationParameters{{"roi",""},{"outputMode","CreateNew"},{"operands",QJsonArray{}},
        {"radius",1.0},{"radiusUnit","Millimetres"},{"kernelShape","Sphere"},{"connectivity","Faces"},{"minimumVolumeMM3",0.0},{"maximumHoleVolumeMM3",0.0},
        {"componentLabels",QJsonArray{}},{"keepInput",true},{"grayRange",QJsonArray{0,1}},{"seedsMM",QJsonArray{}},
        {"useVgGrowth",false},{"growMode","Static"},{"tolerancePercent",25.0},{"limitGrowRadius",false},{"maximumRadiusMM",10.0},
        {"isGrow2D",false},{"growSlice",QJsonArray{2,0}},{"localRadiusVoxels",1},{"stayRoi",""},{"excludedRois",QJsonArray{}},{"avoidVisibleRois",false},
        {"adaptiveIso",0.0},{"adaptiveIterations",16},{"voidSizeVoxels",0.0},{"searchDistanceMM",1.0},{"edgeThreshold",0.0},{"edgeSmoothing",0.0},{"lineRadiusMM",.5},{"smoothStrength",1.0},
        {"crackType","Free"},{"crackQuality",.5},{"limitCrackBox",false},{"crackBounds",QJsonArray{0,1,0,1,0,1}},{"seedRoi",""},
        {"domainRoi",""},{"rasterize",false},{"sourceToTarget",GetValues(roiIdentityMatrix)},{"targetSource",""},{"mesh",""},{"meshToSource",GetValues(roiIdentityMatrix)},
        {"labelPolicy","BinaryOne"},{"geometryPolicy","Legacy"},{"domainPolicy","Legacy"},
        {"mode","Layer"},{"inwardMM",0.0},{"outwardMM",1.0},{"hasOrientation",false}};
    const QStringList operationActions{"Union","Intersection","Difference","Merge","Dilate","Erode","Open","Close","Refinement","Smoothing","RemoveSmall","KeepLargest","KeepSelected","Split","FillHoles","Threshold","Grow","AdaptiveRectangle","AdaptivePolygon","AdaptiveLine","Crack","SurfaceMesh","Invert","Clear","Transform"};
    for(const auto& action:operationActions)panel->AttachAction(action,operationParameters,[panel,feature,pendingOperation,operationDraft,appliedMetadata,appliedToolParameters,action,editTarget,suspension](auto id,const auto& p) {
        if(action=="AdaptiveRectangle")(void)GetAdaptiveIterations(p); // 参数错误先拒绝，不隐式Begin。
        if(!feature->GetState().hasDraft) {
            const auto input=panel->GetSession()->GetImageDescriptor();if(!input)throw std::invalid_argument("请先选择源数据");
            RoiRequest draft;draft.definition.source=input->dataRevision;draft.metadata.name="区域";
            const auto ref=GetSelectedRoi(*panel->GetSession(),p["roi"],input->dataRevision);
            if(ref){const auto selected=panel->GetSession()->GetRoiDescriptor(*ref);draft.action=RoiAction::SetGeometry;draft.expectedRoi=*ref;draft.definition=selected->definition;draft.metadata=selected->metadata;}
            else if(QStringList{"Threshold","Grow","Crack","SurfaceMesh","Intersection"}.contains(action))draft.definition.nodes={{RoiNodeKind::SourceDomain}};
            else if(action=="Union" || action=="Merge")draft.definition.nodes={{RoiNodeKind::Empty}};
            else throw std::invalid_argument("请先选择 ROI 或开始编辑");
            RoiEditingRequest begin;begin.action=RoiEditingAction::Begin;begin.draft=draft;const auto ready=feature->SendRequest(begin);
            if(ready.error!=RoiError::None){panel->SetComplete(id,"Failed",{{"error",int(ready.error)}});return;}
            suspension->userHidden = false;
            *editTarget=ref;
            // 运算隐式开始编辑所选区域时，同步名称等信息，避免沿用上一个区域的表单。
            const QJsonObject metadata{{"name",QString::fromStdString(draft.metadata.name)},
                {"group",QString::fromStdString(draft.metadata.group)},
                {"description",QString::fromStdString(draft.metadata.description)}};
            // 重新开始已保存的派生区域时，旧工具控件只是显示基线；不能在提交运算时把它当成用户新画的 Box。
            *appliedToolParameters=RoiToolParameters(panel->GetActionParameters("SetDraft"));
            panel->SetParameterPatch("SetDraft",metadata);*appliedMetadata=metadata;
        }
        const auto before = feature->GetState();
        const auto request = GetOperationRequest(action, p, before.visibleRois, *editTarget);
        const auto admission = feature->SendOperationAsync(request, /*begins=*/true);
        if (admission.status != RoiEditingAdmissionStatus::Accepted) {
            panel->SetComplete(id, "Failed", {{"error", int(admission.rejectionError)}});
            return;
        }
        // Host 的 BeginOperation 冻结上一份有效请求，取消时还原同一份工作台动作和参数。
        operationDraft->origin = before.operation.error == RoiError::Unavailable
            ? OperationDraft{} : operationDraft->current;
        operationDraft->current = {action, p};
        if (*pendingOperation) {
            const auto old = **pendingOperation;
            pendingOperation->reset();
            panel->SetComplete(old, "Cancelled");
        }
        *pendingOperation = id;
        panel->SetParameterPatch("SetDraft", {{"outputMode", feature->GetState().output == RoiOutputMode::CreateNew ? "CreateNew" : "UpdateTarget"}});
        panel->SetAdmission(id, true);
    },TestPolicy::Interaction);
    for(const auto& entry:std::vector<std::pair<QString,RoiEditingAction>>{{"ApplySelection",RoiEditingAction::ApplySelection},{"ApplyOperation",RoiEditingAction::ApplyOperation},{"CancelOperation",RoiEditingAction::CancelOperation},{"Undo",RoiEditingAction::Undo},{"Redo",RoiEditingAction::Redo}})
        panel->AttachAction(entry.first, {}, [panel, feature, entry, pendingOperation, pendingSave, appliedToolParameters, operationDraft](auto id, const auto&) {
            RoiEditingRequest request;
            request.action = entry.second;
            const auto result = feature->SendRequest(request);
            if (result.error == RoiError::None) {
                // SetParameterPatch 会同步观察；先为显式取消封存被取消的记录。
                if (entry.second == RoiEditingAction::CancelOperation) {
                    operationDraft->current = operationDraft->origin;
                    if (*pendingOperation) {
                        const auto cancelled = **pendingOperation;
                        pendingOperation->reset();
                        panel->SetComplete(cancelled, "Cancelled");
                    }
                    if (*pendingSave) {
                        const auto cancelled = **pendingSave;
                        pendingSave->reset();
                        panel->SetComplete(cancelled, "Cancelled");
                    }
                }
                const auto state = feature->GetState();
                if (state.hasDraft) {
                    QJsonObject patch{
                        {"outputMode", state.output == RoiOutputMode::CreateNew ? "CreateNew" : "UpdateTarget"},
                        {"selectionMode", state.selection == RoiSelectionMode::Add ? "Add"
                            : state.selection == RoiSelectionMode::Subtract ? "Subtract"
                            : state.selection == RoiSelectionMode::Intersect ? "Intersect" : "Replace"}};
                    if (state.tool) {
                        const auto geometry = RoiGeometryParameters(*state.tool);
                        for (auto it = geometry.begin(); it != geometry.end(); ++it) patch[it.key()] = it.value();
                    }
                    panel->SetParameterPatch("SetDraft", patch);
                    *appliedToolParameters = RoiToolParameters(panel->GetActionParameters("SetDraft"));
                }
            }
            panel->SetComplete(id, result.error == RoiError::None ? "Succeeded" : "Failed", {{"error", int(result.error)}});
        }, entry.second == RoiEditingAction::CancelOperation ? TestPolicy::Stop : TestPolicy::Change);
    for(const auto& entry:std::vector<std::pair<QString,RoiDrawingMode>>{{"DrawRectangle2D",RoiDrawingMode::SliceRectangle},{"DrawCircle2D",RoiDrawingMode::SliceCircle},{"DrawEllipse2D",RoiDrawingMode::SliceEllipse},{"DrawContour2D",RoiDrawingMode::SliceContour},{"DrawBrush2D",RoiDrawingMode::SliceBrush},{"DrawContour3D",RoiDrawingMode::ProjectedContour},{"DrawBrush3D",RoiDrawingMode::VisibleBrush},{"PickSeed",RoiDrawingMode::Seed},{"EditControlPoint",RoiDrawingMode::EditControlPoint}})
        panel->AttachAction(entry.first,{},[panel,feature,entry,suspension](auto id,const auto& p){
            // PickSeed 无活跃草稿时安全起稿：以当前输入（或所选正式区域）建立草稿后再进入拾取，
            // 失败给出可行动提示，不再静默丢弃种子工具。
            if(entry.second==RoiDrawingMode::Seed && !feature->GetState().hasDraft){
                const auto input=panel->GetSession()->GetImageDescriptor();
                if(!input){
                    panel->SetComplete(id,"Failed",{{"error",int(RoiError::MissingInput)},
                        {"message","请先选择源数据后再拾取种子"}});
                    return;
                }
                RoiRequest draft;draft.definition.source=input->dataRevision;draft.metadata.name="区域";
                const auto selected=GetSelectedRoi(*panel->GetSession(),p["roi"],input->dataRevision);
                if(selected){
                    if(const auto previous=panel->GetSession()->GetRoiDescriptor(*selected)){
                        draft.action=RoiAction::SetGeometry;draft.expectedRoi=selected;
                        draft.definition=previous->definition;draft.metadata=previous->metadata;
                    }
                }else draft.definition.nodes={{RoiNodeKind::SourceDomain}};
                RoiEditingRequest begin;begin.action=RoiEditingAction::Begin;begin.draft=draft;
                const auto ready=feature->SendRequest(begin);
                if(ready.error!=RoiError::None){
                    panel->SetComplete(id,"Failed",{{"error",int(ready.error)},
                        {"message",ready.message.empty()?QString("无法创建 ROI"):QString::fromStdString(ready.message)}});
                    return;
                }
                suspension->userHidden = false;
            }
            RoiEditingRequest request;request.action=RoiEditingAction::BeginDrawing;request.drawing=entry.second;
            if(p.contains("selectionMode"))
                request.selection=GetEnum<RoiSelectionMode>(p,"selectionMode",{{"Replace",RoiSelectionMode::Replace},
                    {"Add",RoiSelectionMode::Add},{"Subtract",RoiSelectionMode::Subtract},{"Intersect",RoiSelectionMode::Intersect}});
            RoiDrawingOptions options;
            if(p.contains("brushRadius"))options.brushRadius=GetNumber(p,"brushRadius");
            if(p.contains("sliceDepth"))options.sliceDepth=GetArray<double,2>(p["sliceDepth"]);
            options.eraseBrush=p["eraseBrush"].toBool();
            request.drawingOptions=options;
            const auto result=feature->SendRequest(request);
            panel->SetComplete(id,result.error==RoiError::None?"PreviewReady":"Failed",{{"error",int(result.error)}});
        });
    panel->AttachAction("EndDrawing",{},[panel,feature](auto id,const auto&){RoiEditingRequest request;request.action=RoiEditingAction::EndDrawing;const auto result=feature->SendRequest(request);panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)}});});
    panel->AttachAction("Remove",{{"roi",""}},[panel](auto id,const auto& p){RoiRequest request;request.action=RoiAction::Remove;request.expectedRoi=GetRef(p["roi"]);const auto result=panel->GetSession()->SetRoi(request);panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)}});});
    // 节点局部源域：范围 + 源到索引矩阵；摘要由求值器按同一规则计算后随请求提交。
    panel->AttachAction("SetDomain",{{"roi",""},{"extent",""},{"sourceToIndex",GetValues(roiIdentityMatrix)}},[panel](auto id,const auto& p){
        const auto roi=panel->GetSession()->GetRoiDescriptor(GetRef(p["roi"]));
        if(!roi)throw std::invalid_argument("所选区域不可用");
        RoiRequest request;request.action=RoiAction::SetGeometry;request.expectedRoi=roi->revision;
        request.expectedCatalogRevision=roi->catalogRevision;request.definition=roi->definition;
        if(request.definition.nodes.empty())throw std::invalid_argument("区域定义为空");
        RoiDomainConstraint domain;
        const auto tokens=GetText(p,"extent").split(QRegularExpression(R"([,\s]+)"),Qt::SkipEmptyParts);
        if(tokens.size()!=6)throw std::invalid_argument("范围需要 6 个整数");
        for(int index=0;index<6;++index){bool ok=false;const auto value=tokens[index].toInt(&ok);if(!ok)throw std::invalid_argument("范围必须是整数");domain.extent[index]=value;}
        domain.sourceToIndex=GetAffineMatrix(p["sourceToIndex"]);
        request.definition.nodes.back().domainConstraints={domain};
        const auto result=panel->GetSession()->SetRoi(request);
        panel->SetComplete(id,result.error==RoiError::None?"Succeeded":"Failed",{{"error",int(result.error)}});
    });
    panel->onParametersEdited=[panel,feature,remember,observedPrimitive,appliedToolParameters,operationActions,operationDraft,editTarget](const QString& action,const QJsonObject& p) {
        const auto state=feature->GetState();if(!state.hasDraft || state.isDragging)return;
        RoiEditingRequest request;const auto currentSource=panel->GetSession()->GetImageDescriptor();
        if(action=="SetDraft"){
            if(!currentSource)return;
            const auto base=state.tool?*state.tool:*observedPrimitive?**observedPrimitive:state.draft->nodes.front().primitive;
            const auto selection=GetEnum<RoiSelectionMode>(p,"selectionMode",{{"Replace",RoiSelectionMode::Replace},{"Add",RoiSelectionMode::Add},{"Subtract",RoiSelectionMode::Subtract},{"Intersect",RoiSelectionMode::Intersect}});
            const auto output=GetEnum<RoiOutputMode>(p,"outputMode",{{"CreateNew",RoiOutputMode::CreateNew},{"UpdateTarget",RoiOutputMode::UpdateTarget}});
            RoiRequest draft;draft.definition.source=state.draft->source;draft.metadata=GetRoiMetadata(p);request.draft=std::move(draft);
            if(RoiToolParameters(p)!=*appliedToolParameters){
                const auto primitive=GetRoiPrimitive(p,*currentSource,base);
                request.action=RoiEditingAction::SetDraft;request.primitive=primitive;request.selection=selection;request.output=output;
                if(feature->SendRequest(request).error==RoiError::None)remember(primitive,RoiMetadataParameters(p));
            }else{request.action=RoiEditingAction::SetMetadata;request.output=output;(void)feature->SendRequest(request);}
        }else if(operationActions.contains(action) && operationDraft->current.action==action){
            const auto parameterAdmission=feature->SendOperationAsync(GetOperationRequest(action,p,feature->GetState().visibleRois,*editTarget), /*begins=*/false);
            if(parameterAdmission.status==RoiEditingAdmissionStatus::Accepted){operationDraft->current.parameters=p;panel->SetParameterPatch("SetDraft",{{"outputMode",feature->GetState().output==RoiOutputMode::CreateNew?"CreateNew":"UpdateTarget"}});}
        }
    };
#if defined(MANUAL_CROP)
    panel->AttachAction("OpenCrop",{{"roi",""}},[panel,feature](auto id,const auto& p) {
        const auto input=panel->GetSession()->GetImageDescriptor();
        if(!input)throw std::invalid_argument("请先选择源数据");
        auto value=p["roi"];
        if(value.toString().isEmpty() && feature->GetState().committedRoi)value=GetRefText(*feature->GetState().committedRoi);
        const auto roi=GetSelectedRoi(*panel->GetSession(),value,input->dataRevision);
        if(!roi)throw std::invalid_argument("请选择已有区域");
        if(panel->GetContext().workflow.onNavigate)panel->GetContext().workflow.onNavigate("Crop","PrepareRoi",{{"inputRoi",GetRefText(*roi)}});
        panel->SetComplete(id,"ParametersCopied",{{"roi",GetRefText(*roi)}});
    },TestPolicy::Read);
#endif
    panel->getRunningRoiAction = [feature, operationDraft]() -> QString {
        // PickSeed 只武装输入；点击后的工作线程重跑当前有效的预览。
        if (!operationDraft->current.action.isEmpty() && feature->GetState().isComputing) return operationDraft->current.action;
        return {};
    };
    panel->onObserve=[panel,feature,appliedMetadata,observedPrimitive,appliedToolParameters,pendingSave,pendingOperation,finishSave,operationActions,crackSource,operationDraft] {
        const auto state=feature->GetState();
        if (!state.hasDraft || (!state.isComputing && state.operation.error == RoiError::Unavailable))
            *operationDraft = {};
        if(*pendingOperation && !state.isComputing){const auto id=**pendingOperation;pendingOperation->reset();panel->SetComplete(id,state.error==RoiError::None?"PreviewReady":"Failed",{{"error",int(state.error)},{"message",QString::fromStdString(state.operation.message)},{"outputCount",int(state.operation.rois.size())}});}
        if(*pendingSave && !state.isComputing && !state.isSaving){const auto id=**pendingSave;pendingSave->reset();const bool saved=!state.hasDraft && state.error==RoiError::None;
            finishSave(id,saved?"Succeeded":state.hasDraft && state.error==RoiError::None?"Cancelled":"Failed",state.error,saved?state.committedRoi:std::nullopt);}
        // 控件形状草稿决定字段可用性；候选运算暂时没有原工具时也保留原表单。
        if(auto* form=panel->GetParameterEditor("SetDraft"))
            SetRoiFields(*form,state.tool && state.tool->shape==RoiShape::EllipticCylinder && state.tool->height>0.);
        const auto input=panel->GetSession()->GetImageDescriptor();
        if(input && (!*crackSource || **crackSource!=input->dataRevision)){panel->SetParameterPatch("Crack",{{"crackBounds",GetValues(input->extent)}});*crackSource=input->dataRevision;}
        // 数据选择先提交绑定，参考视图随后消费；与编辑器相同，只等待输入修订一致。
        const auto reference=panel->GetSession()->GetRenderViewState({"primary-3d"});
        const bool inputReady=input && reference && reference->dataRevision==input->dataRevision;
        QJsonObject disabled;
        if(!inputReady) {
            const QString reason="参考三维视图正在切换输入，请稍候。";
            disabled["Begin"]=reason;disabled["Edit"]=reason;
            // 无草稿的运算会隐式 Begin，同样不能抢在参考视图切换之前进入编辑。
            if(!state.hasDraft)for(const auto& action:operationActions)disabled[action]=reason;
        }
        // 当前草稿优先；无草稿时按每个动作自己的正式目标判定，保留隐式Begin。
        const auto initialFor=[&](const QString& action)->std::optional<RoiPrimitive>{
            if(state.hasDraft){if(state.draft && state.draft->nodes.size()==1 && state.draft->nodes.front().kind==RoiNodeKind::Primitive)return state.draft->nodes.front().primitive;return {};}
            if(!input)return {};
            try{const auto selected=GetSelectedRoi(*panel->GetSession(),panel->GetActionParameters(action)["roi"],input->dataRevision);
                const auto descriptor=selected?panel->GetSession()->GetRoiDescriptor(*selected):std::optional<RoiDescriptor>{};
                if(descriptor && descriptor->definition.nodes.size()==1 && descriptor->definition.nodes.front().kind==RoiNodeKind::Primitive)return descriptor->definition.nodes.front().primitive;
            }catch(const std::exception&){}return {};
        };
        const auto rectangle=initialFor("AdaptiveRectangle");
        if(!rectangle || rectangle->shape!=RoiShape::Box)disabled["AdaptiveRectangle"]="自适应矩形需要单一、与源网格平行的 Box ROI";
        else if(input){
            std::array<double,16> source=roiIdentityMatrix,inverse{};
            for(int r=0;r<3;++r){for(int a=0;a<3;++a)source[r*4+a]=input->direction[r*3+a]*input->spacing[a];source[r*4+3]=input->origin[r];}
            vtkMatrix4x4::Invert(source.data(),inverse.data());bool aligned=true;std::array<bool,3> used{};
            for(int c=0;c<3;++c){std::array<double,3> column{};for(int r=0;r<3;++r)for(int k=0;k<3;++k)column[r]+=inverse[r*4+k]*rectangle->localToSource[k*4+c];
                const auto axis=std::size_t(std::max_element(column.begin(),column.end(),[](double a,double b){return std::abs(a)<std::abs(b);})-column.begin());const auto scale=std::abs(column[axis]);
                if(!(scale>0) || used[axis])aligned=false;used[axis]=true;for(int r=0;r<3;++r)if(std::size_t(r)!=axis && std::abs(column[r])>scale*1e-10)aligned=false;}
            if(!aligned)disabled["AdaptiveRectangle"]="旋转Box不适用：各轴必须平行于源体素网格";
        }
        const auto polygon=initialFor("AdaptivePolygon"),line=initialFor("AdaptiveLine");
        if(!polygon || polygon->shape!=RoiShape::Contour)disabled["AdaptivePolygon"]="自适应多边形需要单一平面 Contour ROI";
        if(!line || (line->shape!=RoiShape::Contour && line->shape!=RoiShape::Brush))disabled["AdaptiveLine"]="自适应线需要单一平面 Contour 或切片 Brush ROI";
        const auto roi=state.committedRoi?panel->GetSession()->GetRoiDescriptor(*state.committedRoi):std::optional<RoiDescriptor>{};
        bool dirty=false;
        if(state.draft && input && state.draft->source==input->dataRevision) {
            try {auto p=panel->GetActionParameters("SetDraft");
                if(state.tool && (!*observedPrimitive || !SameRoiPrimitive(**observedPrimitive,*state.tool))
                    && RoiToolParameters(p)==*appliedToolParameters) {
                    if(auto* form=panel->GetParameterEditor("SetDraft"))
                        form->SetPatch(RoiGeometryParameters(*state.tool));
                    // 重入观察被保护时，先同步新形状的字段适用性，再记录控件基线。
                    if(auto* form=panel->GetParameterEditor("SetDraft"))
                        SetRoiFields(*form,state.tool->shape==RoiShape::EllipticCylinder && state.tool->height>0.);
                    p=panel->GetActionParameters("SetDraft");
                    *appliedToolParameters=RoiToolParameters(p);*observedPrimitive=*state.tool;
                }
                dirty=RoiMetadataParameters(p)!=*appliedMetadata || RoiToolParameters(p)!=*appliedToolParameters;
            }catch(const std::exception&){dirty=true;}
        }
        QJsonArray regions;
        for(const auto& item:panel->GetSession()->GetRoiDescriptors(true)) {
            const auto sourceInfo=panel->GetSession()->GetRoiSource(item.revision);
            regions.append(QJsonObject{
                {"roi",GetRefText(item.revision)},{"name",QString::fromStdString(item.metadata.name)},
                {"group",QString::fromStdString(item.metadata.group)},{"isArchived",item.metadata.isArchived},
                {"description",QString::fromStdString(item.metadata.description)},{"source",GetRefText(item.definition.source)},
                {"sourceKind",static_cast<int>(GetRoiSourceKind(sourceInfo))},
                {"sourceRevision",GetRefText(sourceInfo.sourceRevision)},
                {"sourceProducer",QString::fromStdString(sourceInfo.producerId)},
                {"sourceOperation",QString::fromStdString(sourceInfo.operationId)}});
        }
        QJsonArray displayFailures;for(const auto& failure:state.displayFailures)displayFailures.append(QJsonObject{{"roi",GetRefText(failure.first)},{"error",int(failure.second)}});
        const auto volume=feature->GetVolumeEffectStateForTests();
        const auto volumeStatus=volume.isFailed?int(RenderInternal::EffectStatus::Failed)
            :volume.isReady?int(RenderInternal::EffectStatus::Ready):int(RenderInternal::EffectStatus::Idle);
        panel->SetState({{"volumeStatus",volumeStatus},{"volumeFailure",volume.isFailed?QStringLiteral("ROI volume effect failed"):QString()},{"volumeRenderedRevision",QString::number(volume.renderedRevision)},{"volumePending",volume.hasState&&!volume.isReady&&!volume.isFailed},{"isInputReady",inputReady},{"disabled",disabled},{"referenceSource",reference?GetRefText(reference->dataRevision):QString()},
            {"referenceBindingRevision",reference?QString::number(reference->bindingRevision):QString()},
            {"displayFailures",displayFailures},{"regions",regions},{"hasDraft",state.hasDraft},{"isVisible",state.isVisible},{"isDragging",state.isDragging},
            {"isComputing",state.isComputing},{"isSaving",state.isSaving},{"undoCount",int(state.undoCount)},{"redoCount",int(state.redoCount)},{"displayError",int(state.displayError)},{"displayStatus",int(state.displayStatus)},{"previewAccuracy","复杂区域为源体素边界近似预览"},
            // 测试观测：拖动中/松手后的草稿几何与预览修订，供 3D 控制点验收断言。
            {"previewRevision",QString::number(state.previewRevision)},
            {"draftGeometry",state.tool?RoiGeometryParameters(*state.tool):QJsonObject{}},
            {"source",state.draft?GetRefText(state.draft->source):roi?GetRefText(roi->definition.source):QString()},
            {"isRoiCurrent",input && roi && roi->definition.source==input->dataRevision},
            {"committedRoi",state.committedRoi?GetRefText(*state.committedRoi):QString()},{"draftParametersChanged",dirty}});
    };
#if defined(MANUAL_GAP)
    panel->AttachAction("OpenGap",{{"roi",""}},[panel,feature](auto id,const auto& p) {
        const auto input=panel->GetSession()->GetImageDescriptor();if(!input)throw std::invalid_argument("请先选择源数据");
        QJsonValue selected=p["roi"];if(selected.toString().isEmpty() && feature->GetState().committedRoi)selected=GetRefText(*feature->GetState().committedRoi);
        const auto roi=GetSelectedRoi(*panel->GetSession(),selected,input->dataRevision);if(!roi)throw std::invalid_argument("请选择已保存的 ROI");
        if(panel->GetContext().workflow.onNavigate)panel->GetContext().workflow.onNavigate("Gap","Start",{{"evaluationRoi",GetRefText(*roi)}});panel->SetComplete(id,"ParametersCopied");
    },TestPolicy::Read);
#endif
    panel->onStop=[panel,feature,pendingSave,pendingOperation,suspension] {
        RoiEditingRequest request;request.action=RoiEditingAction::Cancel;
        if(feature->SendRequest(request).error==RoiError::None){suspension->userHidden=false;panel->GetContext().workflow.roiConsumer={};if(*pendingSave){const auto id=**pendingSave;pendingSave->reset();panel->SetComplete(id,"Cancelled");}if(*pendingOperation){const auto id=**pendingOperation;pendingOperation->reset();panel->SetComplete(id,"Cancelled");}}
    };
    panel->getGrayScope=[feature] {
        GrayStatisticsScope scope;const auto state=feature->GetState();if(!state.draft)return scope;
        if(!state.preview)throw std::invalid_argument("当前区域预览不可读取");
        scope.source=state.draft->source;scope.key=QString::number(state.previewRevision);
        scope.title="当前区域预览的有效灰度分布";scope.description="公共 ROI 成员关系 ∩ 源有效域；保存使用同一预览";
        scope.filter=[read=state.preview](const auto& points) {
            const auto result=read->GetPoints(points);if(result.error!=RoiError::None)throw std::runtime_error("区域成员读取失败");
            std::vector<bool> kept;kept.reserve(result.values.size());for(auto value:result.values)kept.push_back(value!=0);return kept;
        };return scope;
    };
    panel->setRoiPageActive = [feature, suspension](bool active) {
        suspension->paused = !active;
        const auto state = feature->GetState();
        if (!state.hasDraft) {
            suspension->restoreVisibility = false;
            suspension->userHidden = false;
            return;
        }
        // active 且草稿已可见/用户主动隐藏时无需重复下发；新增/编辑草稿可能以隐藏态
        // 开始，仍须 SetVisible(true)，但绝不覆盖用户在同会话中主动隐藏的草稿。
        if ((active && !suspension->restoreVisibility
                && (state.isVisible || suspension->userHidden))
            || (!active && !state.isVisible)) return;
        RoiEditingRequest request;
        request.action = RoiEditingAction::SetVisible;
        request.isVisible = active;
        if (feature->SendRequest(request).error == RoiError::None)
            suspension->restoreVisibility = !active;
    };
    context.workflow.AttachExit("Roi",[feature,suspension,&workflow=context.workflow] {
        if (suspension->paused && feature->GetState().hasDraft) return true;
        RoiEditingRequest request;request.action=RoiEditingAction::Cancel;
        const bool cancelled=feature->SendRequest(request).error==RoiError::None;
        if(cancelled){suspension->userHidden=false;workflow.roiConsumer={};}
        return cancelled;
    });
    auto forms=operationActions;forms.push_back("SetDraft");
    for(const auto& action:forms)if(auto* form=panel->GetParameterEditor(action)){
        const auto onEdited=form->onEdited;
        // 未完成或非法输入也立即撤销旧保存意图，再让原通知链解析当前控件。
        form->onEdited=[panel,feature,pendingSave,onEdited,finishSave,form,action]{
            const auto state=feature->GetState();if(state.isSaving)(void)feature->SendRequest({RoiEditingAction::CancelSave});
            if(*pendingSave){const auto id=**pendingSave;pendingSave->reset();const bool saved=!state.hasDraft && state.error==RoiError::None;
                finishSave(id,saved?"Succeeded":"Cancelled",state.error,saved?state.committedRoi:std::nullopt);}
            if(action=="SetDraft")
                SetRoiFields(*form,state.tool && state.tool->shape==RoiShape::EllipticCylinder && state.tool->height>0.);
            if(onEdited)onEdited();
        };
    }
    return panel;
}
}
