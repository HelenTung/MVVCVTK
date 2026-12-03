#include "Host/RoiEditingHostFeature.h"
#include "Interaction/Internal/InteractionPalette.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "../../common/FeatureInputReads.h"
#include "Host/Internal/FeatureViewLeaseAccess.h"
#include "FeatureSupport/WidgetBindings.h"
#include "FeatureSupport/RoutedWidgets.h"
#include "Data/DataPayloads.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "App/Services/FeatureViewService.h"
#include "Render/Contracts/OverlayService.h"
#include "Render/Internal/RenderEffectStateInternal.h"
#include "Render/Support/FeatureOverlayBase.h"
#include "Render/Support/RenderFrameLifetime.h"
#include "Render/Support/SliceContourPlane.h"
#include "RoiAnalyticDisplay.h"
#include "RoiSparseGeometry.h"
#include "RoiSparseClipping.h"
#include "RoiSparseContour.h"
#include "RoiSparseProjectionView.h"
#include "RoiVolumeEffect.h"
#include "Interaction/RoiControlPointWidget.h"
#include "Interaction/RoiHandleStyle.h"
#include "RoiSliceControls.h"
#include "Interaction/RoiEditingTheme.h"

#include <vtkActor.h>
#include <vtkActor2D.h>
#include <vtkPolyDataMapper2D.h>
#include <vtkProperty2D.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkWeakPointer.h>
#include <vtkShaderProperty.h>
#include <vtkObjectFactory.h>
#include <vtkOutlineSource.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkOpenGLActor.h>
#include <vtkOpenGLState.h>
#ifndef GLAD_API_CALL_EXPORT
#define GLAD_API_CALL_EXPORT
#endif
#include <vtk_glad.h>
#include <vtkCamera.h>
#include <vtkRenderer.h>
#include <vtkCellPicker.h>
#include <vtkBoxRepresentation.h>
#include <vtkBoxWidget2.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkCubeSource.h>
#include <vtkSphereSource.h>
#include <vtkCylinderSource.h>
#include <vtkMath.h>
#include <vtkCutter.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPlane.h>
#include <vtkPolyDataMapper.h>
#include <vtkCompositePolyDataMapper.h>
#include <vtkMultiBlockDataSet.h>
#include <vtkProperty.h>
#include <vtkTransform.h>
#include <vtkTransformPolyDataFilter.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkPointData.h>
#include <vtkFieldData.h>
#include <vtkDoubleArray.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <thread>
#include <utility>
#include <future>
#include <atomic>
#include <chrono>
#include <map>
#include <unordered_map>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <limits>
#include <tuple>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace {
struct RegionProduct final {
    std::shared_ptr<std::vector<vtkSmartPointer<vtkPolyData>>> blocks=std::make_shared<std::vector<vtkSmartPointer<vtkPolyData>>>();
    std::map<std::string,std::pair<RoiPlane,vtkSmartPointer<vtkPolyData>>> slices;
    bool isEmpty=false;
    bool has3D=false;
    bool isComplete=false;
    RoiSparseProjection::GeometrySnapshot projection;
};
using RegionMesh=std::shared_ptr<const RegionProduct>;
bool GetMatrixValid(const std::array<double,16>& m)
{
    if (!std::all_of(m.begin(),m.end(),[](double x){return std::isfinite(x);})
        || m[12]!=0 || m[13]!=0 || m[14]!=0 || m[15]!=1) return false;
    vtkNew<vtkMatrix4x4> matrix; matrix->DeepCopy(m.data());
    const double determinant=matrix->Determinant();
    return std::isfinite(determinant) && determinant!=0;
}

bool GetPrimitiveFinite(const RoiPrimitive& primitive)
{
    const auto finite=[](double value){return std::isfinite(value);};
    if(!std::all_of(primitive.localToSource.begin(),primitive.localToSource.end(),finite))return false;
    if(!std::all_of(primitive.origin.begin(),primitive.origin.end(),finite))return false;
    if(!std::all_of(primitive.normal.begin(),primitive.normal.end(),finite))return false;
    if(!finite(primitive.radius) || !finite(primitive.height))return false;
    if(!std::all_of(primitive.depth.begin(),primitive.depth.end(),finite))return false;
    if(!std::all_of(primitive.sourceToView.begin(),primitive.sourceToView.end(),finite))return false;
    if(!std::all_of(primitive.viewToClip.begin(),primitive.viewToClip.end(),finite))return false;
    for(const auto& ring:primitive.contours)for(const auto& point:ring)
        if(!finite(point[0]) || !finite(point[1]))return false;
    for(const auto& point:primitive.path)
        if(!finite(point[0]) || !finite(point[1]) || !finite(point[2]))return false;
    return true;
}

bool SamePrimitive(const RoiPrimitive& p,const RoiPrimitive& q)
{
    return p.shape==q.shape && p.localToSource==q.localToSource && p.origin==q.origin
        && p.normal==q.normal && p.mask==q.mask && p.boundaryPolicy==q.boundaryPolicy
        && p.radius==q.radius && p.height==q.height && p.contours==q.contours && p.depth==q.depth
        && p.sourceToView==q.sourceToView && p.viewToClip==q.viewToClip && p.path==q.path
        && p.voxels==q.voxels && p.labels==q.labels && p.roundedRectangle.has_value()==q.roundedRectangle.has_value()
        && (!p.roundedRectangle || (p.roundedRectangle->halfSize==q.roundedRectangle->halfSize
            && p.roundedRectangle->radius==q.roundedRectangle->radius));
}
bool SameDefinition(const RoiDefinition& a,const RoiDefinition& b)
{
    if(a.source!=b.source || a.nodes.size()!=b.nodes.size())return false;
    for(std::size_t i=0;i<a.nodes.size();++i){
        const auto& x=a.nodes[i];
        const auto& y=b.nodes[i];
        if(x.kind!=y.kind || x.left!=y.left || x.right!=y.right
            || !SamePrimitive(x.primitive,y.primitive)
            || x.domainConstraints.size()!=y.domainConstraints.size())return false;
        for(std::size_t j=0;j<x.domainConstraints.size();++j){
            const auto& left=x.domainConstraints[j];
            const auto& right=y.domainConstraints[j];
            if(left.extent!=right.extent || left.sourceToIndex!=right.sourceToIndex
                || left.validity!=right.validity || left.contentDigest!=right.contentDigest)return false;
        }
    }
    return true;
}
std::array<double,3> MapRoiPoint(vtkMatrix4x4* matrix,const std::array<double,3>& p)
{
    double input[4]{p[0],p[1],p[2],1},out[4]{};matrix->MultiplyPoint(input,out);return {out[0]/out[3],out[1]/out[3],out[2]/out[3]};
}
bool IsSliceView(HostRenderViewRole role)
{
    return role==HostRenderViewRole::TopDownSlice || role==HostRenderViewRole::FrontBackSlice
        || role==HostRenderViewRole::LeftRightSlice;
}

bool HasSpatialControlPoints(const RoiPrimitive& primitive)
{
    // Slice circles and ellipses are edited through their slice-plane handles.
    // Their 3D representation is for display and has no spatial edit handles.
    return !RoiSliceControls::IsPlanar(primitive) && primitive.shape!=RoiShape::ProjectedContour;
}

std::vector<std::array<double,3>> GetControlPoints(const RoiPrimitive& primitive)
{
    if(primitive.shape==RoiShape::Brush)return primitive.path;
    std::vector<std::array<double,3>> points;const double depth=(primitive.depth[0]+primitive.depth[1])*.5*(primitive.shape==RoiShape::ProjectedContour?std::hypot(primitive.sourceToView[8],primitive.sourceToView[9],primitive.sourceToView[10]):1);
    vtkNew<vtkMatrix4x4> plane;plane->DeepCopy(primitive.localToSource.data());
    vtkNew<vtkMatrix4x4> inverseView;inverseView->DeepCopy(primitive.sourceToView.data());inverseView->Invert();
    vtkNew<vtkMatrix4x4> inverseClip;inverseClip->DeepCopy(primitive.viewToClip.data());inverseClip->Invert();
    // 基本图元的控制点：视图里直接拖这些点改尺寸/半径/高度/轴向。
    switch(primitive.shape) {
    case RoiShape::Ellipsoid:
        for(int axis=0;axis<3;++axis)for(double sign:{-1.,1.}){
            std::array<double,3> local{};local[axis]=sign;
            points.push_back(MapRoiPoint(plane,local));
        }
        points.push_back(MapRoiPoint(plane,{0.,0.,0.}));
        return points;
    case RoiShape::Box:
        for(int corner=0;corner<8;++corner){
            const std::array<double,3> local{(corner&1)?1.:-1.,(corner&2)?1.:-1.,(corner&4)?1.:-1.};
            points.push_back(MapRoiPoint(plane,local));
        }
        points.push_back(MapRoiPoint(plane,{0.,0.,0.}));
        return points;
    case RoiShape::Sphere:
        points.push_back(primitive.origin);
        for(int axis=0;axis<3;++axis)for(int sign:{ -1,1 }){auto p=primitive.origin;p[axis]+=sign*primitive.radius;points.push_back(p);}
        return points;
    case RoiShape::Cylinder: {
        auto axis=primitive.normal;if(!std::all_of(axis.begin(),axis.end(),[](double v){return std::isfinite(v);}))return points;
        const auto length=std::hypot(axis[0],axis[1],axis[2]);if(!(length>0))return points;for(auto& v:axis)v/=length;
        double u[3]{},v[3]{};vtkMath::Perpendiculars(axis.data(),u,v,0);
        const double half=primitive.height*.5;
        std::array<double,3> top{},bottom{};
        for(int k=0;k<3;++k){top[k]=primitive.origin[k]+axis[k]*half;bottom[k]=primitive.origin[k]-axis[k]*half;}
        points.push_back(top);points.push_back(bottom);
        // 径向控制点必须一次构造完整坐标；逐分量花括号会退化成 (值,0,0)。
        std::array<double,3> topEdge{},bottomEdge{};
        for(int k=0;k<3;++k){topEdge[k]=top[k]+u[k]*primitive.radius;bottomEdge[k]=bottom[k]+u[k]*primitive.radius;}
        points.push_back(topEdge);points.push_back(bottomEdge);
        points.push_back(primitive.origin);
        return points;
    }
    case RoiShape::Cone: {
        auto axis=primitive.normal;if(!std::all_of(axis.begin(),axis.end(),[](double v){return std::isfinite(v);}))return points;
        const auto length=std::hypot(axis[0],axis[1],axis[2]);if(!(length>0))return points;for(auto& v:axis)v/=length;
        double u[3]{},v[3]{};vtkMath::Perpendiculars(axis.data(),u,v,0);
        const double half=primitive.height*.5;
        std::array<double,3> apex{},base{};
        for(int k=0;k<3;++k){apex[k]=primitive.origin[k]+axis[k]*half;base[k]=primitive.origin[k]-axis[k]*half;}
        points.push_back(apex);points.push_back(base);
        std::array<double,3> uEdge{},vEdge{};
        for(int k=0;k<3;++k){uEdge[k]=base[k]+u[k]*primitive.radius;vEdge[k]=base[k]+v[k]*primitive.radius;}
        points.push_back(uEdge);points.push_back(vEdge);
        points.push_back(primitive.origin);
        return points;
    }
    case RoiShape::HalfSpace: {
        auto normal=primitive.normal;const auto length=std::hypot(normal[0],normal[1],normal[2]);
        if(!(length>0)||!std::isfinite(length))return points;for(auto& v:normal)v/=length;
        points.push_back(primitive.origin);
        std::array<double,3> tip=primitive.origin;for(int k=0;k<3;++k)tip[k]+=normal[k]*std::max(1.,primitive.radius);
        points.push_back(tip);
        return points;
    }
    case RoiShape::RoundedRectangle: {
        const auto rounded=primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{});
        for(int corner=0;corner<4;++corner){
            const std::array<double,3> local{(corner&1)?rounded.halfSize[0]:-rounded.halfSize[0],(corner&2)?rounded.halfSize[1]:-rounded.halfSize[1],depth};
            points.push_back(MapRoiPoint(plane,local));
        }
        points.push_back(MapRoiPoint(plane,{0.,0.,depth}));
        // The corner bisector gives the radius its own handle even at radius zero.
        const double inset=std::max(rounded.radius*.5,std::min(rounded.halfSize[0],rounded.halfSize[1])*.08);
        points.push_back(MapRoiPoint(plane,{rounded.halfSize[0]-inset,rounded.halfSize[1]-inset,depth}));
        return points;
    }
    case RoiShape::EllipticCylinder: {
        // 局部单位圆：+X/+Y 两颗径向点改两半轴长度，±Z 两端改 depth 区间。
        points.push_back(MapRoiPoint(plane,{-1.,0.,depth}));
        points.push_back(MapRoiPoint(plane,{ 1.,0.,depth}));
        points.push_back(MapRoiPoint(plane,{0.,-1.,depth}));
        points.push_back(MapRoiPoint(plane,{0., 1.,depth}));
        points.push_back(MapRoiPoint(plane,{0.,0.,primitive.depth[0]}));
        points.push_back(MapRoiPoint(plane,{0.,0.,primitive.depth[1]}));
        points.push_back(MapRoiPoint(plane,{0.,0.,depth}));
        points.push_back(MapRoiPoint(plane,{0.,0.,primitive.depth[1]+primitive.depth[1]-primitive.depth[0]}));
        points.push_back(MapRoiPoint(plane,{1.25,1.25,depth}));
        return points;
    }
    default: break;
    }
    for(const auto& ring:primitive.contours)for(const auto& point:ring){
        if(primitive.shape==RoiShape::Contour)points.push_back(MapRoiPoint(plane,{point[0],point[1],depth}));
        else if(primitive.shape==RoiShape::ProjectedContour){const auto a=MapRoiPoint(inverseClip,{point[0],point[1],-1}),b=MapRoiPoint(inverseClip,{point[0],point[1],1});const double t=(-depth-a[2])/(b[2]-a[2]);std::array<double,3> view{};for(int k=0;k<3;++k)view[k]=a[k]+t*(b[k]-a[k]);const auto source=MapRoiPoint(inverseView,view);if(std::all_of(source.begin(),source.end(),[](double v){return std::isfinite(v);}))points.push_back(source);}
    }return points;
}

std::size_t InsertContourVertex(RoiPrimitive& primitive,const RoiSparse::Point& source)
{
    const auto local=primitive.shape==RoiShape::Contour
        ? RoiSparse::Map(RoiSparse::Inverse(primitive.localToSource),source)
        : RoiSparse::Map(primitive.viewToClip,RoiSparse::Map(primitive.sourceToView,source));
    if(!std::isfinite(local[0]) || !std::isfinite(local[1]))return SIZE_MAX;
    double best=INFINITY;
    std::size_t ringIndex=SIZE_MAX,edgeEnd=0,base=0,offset=0;
    std::array<double,2> closest{};
    for(std::size_t r=0;r<primitive.contours.size();++r){
        const auto& ring=primitive.contours[r];
        for(std::size_t i=0;i<ring.size();++i){
            const auto& a=ring[i];
            const auto& b=ring[(i+1)%ring.size()];
            const auto dx=b[0]-a[0],dy=b[1]-a[1],length=dx*dx+dy*dy;
            if(length<=0.)continue;
            const auto t=std::clamp(((local[0]-a[0])*dx+(local[1]-a[1])*dy)/length,0.,1.);
            const auto x=a[0]+t*dx,y=a[1]+t*dy;
            const double d=(x-local[0])*(x-local[0])+(y-local[1])*(y-local[1]);
            if(d<best){
                best=d;ringIndex=r;edgeEnd=i+1;base=offset;closest={x,y};
            }
        }
        offset+=ring.size();
    }
    if(ringIndex==SIZE_MAX)return SIZE_MAX;
    auto& ring=primitive.contours[ringIndex];
    if(closest==ring[edgeEnd-1] || closest==ring[edgeEnd%ring.size()])return SIZE_MAX;
    ring.insert(ring.begin()+static_cast<std::ptrdiff_t>(edgeEnd),closest);
    return base+edgeEnd;
}

// 把被拖动的控制点写回基本图元几何；只改私有交互语义，不改请求/状态契约。
bool MovePrimitiveControlPoint(RoiPrimitive& primitive,const std::size_t index,
    const std::array<double,3>& point)
{
    const auto length=[](const std::array<double,3>& v){return std::hypot(v[0],v[1],v[2]);};
    const auto normalized=[&](std::array<double,3> v,std::array<double,3>& out){
        const auto size=length(v);if(!(size>1e-12)||!std::isfinite(size))return false;for(auto& value:v)value/=size;out=v;return true;};
    if(primitive.shape==RoiShape::Brush){
        if(index>=primitive.path.size())return false;
        primitive.path[index]=point;return true;
    }
    if(primitive.shape==RoiShape::Contour||primitive.shape==RoiShape::ProjectedContour){
        auto remaining=index;
        for(auto& ring:primitive.contours){
            if(remaining>=ring.size()){remaining-=ring.size();continue;}
            std::array<double,2> value{};
            if(primitive.shape==RoiShape::Contour){
                vtkNew<vtkMatrix4x4> inverse;inverse->DeepCopy(primitive.localToSource.data());inverse->Invert();
                const auto local=MapRoiPoint(inverse,point);value={local[0],local[1]};
            }else{
                vtkNew<vtkMatrix4x4> view;view->DeepCopy(primitive.sourceToView.data());const auto projected=MapRoiPoint(view,point);
                vtkNew<vtkMatrix4x4> clip;clip->DeepCopy(primitive.viewToClip.data());const auto ndc=MapRoiPoint(clip,projected);value={ndc[0],ndc[1]};
            }
            if(!std::isfinite(value[0])||!std::isfinite(value[1]))return false;
            ring[remaining]=value;return true;
        }
        return false;
    }
    if(primitive.shape==RoiShape::Ellipsoid){
        if(index==6){for(int r=0;r<3;++r)primitive.localToSource[r*4+3]=point[r];return true;}
        if(index>=6)return false;
        const auto axis=index/2;
        vtkNew<vtkMatrix4x4> inverse;
        inverse->DeepCopy(primitive.localToSource.data());inverse->Invert();
        const auto local=MapRoiPoint(inverse,point);
        for(int r=0;r<3;++r)primitive.localToSource[r*4+axis]*=std::max(1e-3,std::abs(local[axis]));
        return true;
    }
    if(primitive.shape==RoiShape::Box){
        if(index==8){for(int r=0;r<3;++r)primitive.localToSource[r*4+3]=point[r];return true;}
        if(index>=8)return false;
        vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(primitive.localToSource.data());
        vtkNew<vtkMatrix4x4> inverse;inverse->DeepCopy(matrix);inverse->Invert();
        const auto local=MapRoiPoint(inverse,point);
        std::array<double,3> offset{};
        for(int axis=0;axis<3;++axis){
            const double sign=(index & (std::size_t{1}<<axis))?1.:-1.;
            const double half=std::max(1e-3,(local[axis]+sign)*sign*.5);
            offset[axis]=sign*(half-1.);
            for(int row=0;row<3;++row)primitive.localToSource[row*4+axis]*=half;
        }
        const auto center=MapRoiPoint(matrix,offset);
        for(int row=0;row<3;++row)primitive.localToSource[row*4+3]=center[row];
        return true;
    }
    if(primitive.shape==RoiShape::Sphere){
        if(index==0){primitive.origin=point;return true;}
        if(index>6)return false;
        const auto radius=std::max(1e-6,std::hypot(point[0]-primitive.origin[0],point[1]-primitive.origin[1],point[2]-primitive.origin[2]));
        primitive.radius=radius;return true;
    }
    if(primitive.shape==RoiShape::Cylinder||primitive.shape==RoiShape::Cone){
        if(index==4){primitive.origin=point;return true;}
        std::array<double,3> axis{};
        if(!normalized(primitive.normal,axis))return false;
        const auto half=primitive.height*.5;
        std::array<double,3> top{},bottom{};
        for(int k=0;k<3;++k){top[k]=primitive.origin[k]+axis[k]*half;bottom[k]=primitive.origin[k]-axis[k]*half;}
        if(primitive.shape==RoiShape::Cylinder){
            if(index==0||index==1){
                std::array<double,3> anchor=index==0?bottom:top;
                std::array<double,3> direction{};
                for(int k=0;k<3;++k)direction[k]=(index==0?1.:-1.)*(point[k]-anchor[k]);
                std::array<double,3> next{};if(!normalized(direction,next))return false;
                primitive.height=std::max(1e-6,length(direction));primitive.normal=next;
                for(int k=0;k<3;++k)primitive.origin[k]=(point[k]+anchor[k])*.5;
                return true;
            }
            if(index>=2&&index<4){
                std::array<double,3> offset{};for(int k=0;k<3;++k)offset[k]=point[k]-primitive.origin[k];
                const auto axial=offset[0]*axis[0]+offset[1]*axis[1]+offset[2]*axis[2];
                std::array<double,3> radial{};for(int k=0;k<3;++k)radial[k]=offset[k]-axial*axis[k];
                primitive.radius=std::max(1e-6,length(radial));return true;
            }
            return false;
        }
        // Cone：0 顶点、1 底面中心、2/3 底面径向点。
        if(index==0){
            std::array<double,3> direction{};for(int k=0;k<3;++k)direction[k]=point[k]-bottom[k];
            std::array<double,3> next{};if(!normalized(direction,next))return false;
            primitive.height=std::max(1e-6,length(direction));primitive.normal=next;
            for(int k=0;k<3;++k)primitive.origin[k]=bottom[k]+next[k]*primitive.height*.5;
            return true;
        }
        if(index==1){
            std::array<double,3> direction{};for(int k=0;k<3;++k)direction[k]=top[k]-point[k];
            std::array<double,3> next{};if(!normalized(direction,next))return false;
            primitive.height=std::max(1e-6,length(direction));primitive.normal=next;
            for(int k=0;k<3;++k)primitive.origin[k]=point[k]+next[k]*primitive.height*.5;
            return true;
        }
        if(index>=2&&index<4){
            std::array<double,3> offset{};for(int k=0;k<3;++k)offset[k]=point[k]-bottom[k];
            const auto axial=offset[0]*axis[0]+offset[1]*axis[1]+offset[2]*axis[2];
            std::array<double,3> radial{};for(int k=0;k<3;++k)radial[k]=offset[k]-axial*axis[k];
            primitive.radius=std::max(1e-6,length(radial));return true;
        }
        return false;
    }
    if(primitive.shape==RoiShape::HalfSpace){
        if(index==0){primitive.origin=point;return true;}
        if(index==1){
            std::array<double,3> direction{};for(int k=0;k<3;++k)direction[k]=point[k]-primitive.origin[k];
            std::array<double,3> next{};if(!normalized(direction,next))return false;
            primitive.normal=next;return true;
        }
        return false;
    }
    if(primitive.shape==RoiShape::RoundedRectangle){
        if(index>=6)return false;
        vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(primitive.localToSource.data());
        vtkNew<vtkMatrix4x4> inverse;inverse->DeepCopy(matrix);inverse->Invert();
        const auto local=MapRoiPoint(inverse,point);
        auto rounded=primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{});
        if(index==4){
            const auto center=MapRoiPoint(matrix,{local[0],local[1],0.});
            for(int r=0;r<3;++r)primitive.localToSource[r*4+3]=center[r];
            return true;
        }
        if(index<4)rounded.halfSize={std::max(1e-6,std::abs(local[0])),std::max(1e-6,std::abs(local[1]))};
        const auto limit=std::min(rounded.halfSize[0],rounded.halfSize[1]);
        const auto radius=index==5?2.*std::min(rounded.halfSize[0]-local[0],rounded.halfSize[1]-local[1]):rounded.radius;
        rounded.radius=std::clamp(radius,0.,limit);
        primitive.roundedRectangle=rounded;return true;
    }
    if(primitive.shape==RoiShape::EllipticCylinder){
        if(index>=9)return false;
        vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(primitive.localToSource.data());
        vtkNew<vtkMatrix4x4> inverse;inverse->DeepCopy(matrix);inverse->Invert();
        const auto local=MapRoiPoint(inverse,point);
        const double middle=(primitive.depth[0]+primitive.depth[1])*.5;
        const auto center=MapRoiPoint(matrix,{0.,0.,middle});
        if(index<4){
            const auto axis=index/2;
            const auto factor=std::max(1e-3,std::abs(local[axis]));
            for(int row=0;row<3;++row)primitive.localToSource[row*4+axis]*=factor;
            if(primitive.height>0. && primitive.radius>0.){
                const auto column=RoiSliceControls::Column(primitive.localToSource,static_cast<int>(axis));
                const auto other=RoiSliceControls::Column(primitive.localToSource,1-static_cast<int>(axis));
                primitive.radius=std::hypot(column[0],column[1],column[2]);
                const auto otherFactor=primitive.radius/std::hypot(other[0],other[1],other[2]);
                for(int row=0;row<3;++row)primitive.localToSource[row*4+(1-axis)]*=otherFactor;
            }
        }else if(index==4)primitive.depth[0]=std::min(local[2],primitive.depth[1]-1e-6);
        else if(index==5)primitive.depth[1]=std::max(local[2],primitive.depth[0]+1e-6);
        else if(index==6){
            for(int row=0;row<3;++row)primitive.localToSource[row*4+3]+=point[row]-center[row];
        }else{
            const auto tip=MapRoiPoint(matrix,index==7?std::array<double,3>{0.,0.,primitive.depth[1]*2-primitive.depth[0]}
                :std::array<double,3>{1.25,1.25,middle});
            auto from=RoiSparse::Sub(tip,center),to=RoiSparse::Sub(point,center);
            std::array<double,3> axis{};
            if(index==8){
                if(!normalized({primitive.localToSource[2],primitive.localToSource[6],primitive.localToSource[10]},axis))return false;
                from=RoiSparse::Sub(from,RoiSparse::Scale(axis,RoiSparse::Dot(from,axis)));
                to=RoiSparse::Sub(to,RoiSparse::Scale(axis,RoiSparse::Dot(to,axis)));
            }
            if(!normalized(from,from) || !normalized(to,to))return false;
            std::array<double,3> cross{};vtkMath::Cross(from.data(),to.data(),cross.data());
            const auto cosine=std::clamp(RoiSparse::Dot(from,to),-1.,1.);
            if(index==7 && !normalized(cross,axis)){
                if(cosine>0)return true;
                std::array<double,3> unused{};vtkMath::Perpendiculars(from.data(),axis.data(),unused.data(),0.);
            }
            const auto angle=std::atan2(index==7?length(cross):RoiSparse::Dot(cross,axis),cosine);
            vtkNew<vtkTransform> rotation;
            rotation->Translate(center.data());rotation->RotateWXYZ(vtkMath::DegreesFromRadians(angle),axis.data());
            rotation->Translate(-center[0],-center[1],-center[2]);
            vtkMatrix4x4::Multiply4x4(rotation->GetMatrix()->GetData(),matrix->GetData(),primitive.localToSource.data());
        }
        return true;
    }
    return false;
}

RoiSparse::Domain GetSparseDomain(const DataSnapshot& source){
    RoiSparse::Domain domain;
        const auto* image=source?dynamic_cast<const ImageGrid3DPayload*>(source->payload.get()):nullptr;
        if(image){const auto& geometry=image->GetGeometry();std::copy_n(geometry.extent.begin(),6,domain.extent.begin());
            for(int r=0;r<3;++r){for(int a=0;a<3;++a)domain.indexToSource[r*4+a]=geometry.direction[r*3+a]*geometry.spacing[a];domain.indexToSource[r*4+3]=geometry.origin[r];}}
        else if(const auto* mesh=source?dynamic_cast<const SurfaceMeshPayload*>(source->payload.get()):nullptr){domain.indexToSource=roiIdentityMatrix;domain.extent={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};const auto& points=mesh->GetPointValues();for(std::size_t i=0;i<points.size();++i){const auto axis=i%3;domain.extent[axis*2]=std::min(domain.extent[axis*2],points[i]);domain.extent[axis*2+1]=std::max(domain.extent[axis*2+1],points[i]);}}
        else throw RoiError::UnsupportedRoi;
        domain.sourceToIndex=RoiSparse::Inverse(domain.indexToSource);domain.valid=true;return domain;
    }

struct RoiSectionPlane final {std::string viewId;RoiPlane plane;std::weak_ptr<const RoiPlane> current;};
// Weak ownership prevents a renderer traversal cache from retaining a hidden
// preview/read lease. A submitted frame alone receives the strong snapshot.
class RoiSectionActor final:public vtkOpenGLActor {
public:
    static RoiSectionActor* New();vtkTypeMacro(RoiSectionActor,vtkOpenGLActor);
    std::weak_ptr<const void> snapshot;
    std::weak_ptr<const RoiPlane> currentPlane;RoiPlane expectedPlane;
    std::function<bool(std::shared_ptr<const void>)> pin;
    // vtkOpenGLActor supplies stock matrices/property integration. Its default
    // opaque Render forces depth writes on, so this annotation delegates only
    // the stock mapper draw under our scoped depth-test/write policy.
    void Render(vtkRenderer* renderer,vtkMapper* mapper)override{mapper->Render(renderer,this);}
    int RenderOpaqueGeometry(vtkViewport*)override{return 0;}
    int RenderOverlay(vtkViewport* viewport)override{
        if(!GetVisibility())return 0;
        try{const auto plane=currentPlane.lock();if(!plane || plane->origin!=expectedPlane.origin || plane->normal!=expectedPlane.normal)return 0;
            const auto current=snapshot.lock();if(!current || !pin)return 0;
            struct Use{std::shared_ptr<const void> snapshot;vtkSmartPointer<vtkActor> actor;vtkSmartPointer<vtkMapper> mapper;};
            if(!pin(std::make_shared<Use>(Use{current,this,this->GetMapper()})))return 0;
            auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());if(!window)throw RoiError::Unavailable;
            auto* gl=window->GetState();vtkOpenGLState::ScopedglDepthMask depth(gl);vtkOpenGLState::ScopedglEnableDisable test(gl,GL_DEPTH_TEST);
            // Selected true sections are annotation lines after CT composite,
            // not opaque surfaces whose colour the volume can paint over.
            gl->vtkglDepthMask(GL_FALSE);gl->vtkglDisable(GL_DEPTH_TEST);
            return this->Superclass::RenderOpaqueGeometry(viewport);
        }catch(...){try{if(pin)(void)pin({});}catch(...){}return 0;}
    }
};
vtkStandardNewMacro(RoiSectionActor);
// Updating feedback is a normal opaque wire actor, not a selected annotation.
// Its actual draw needs the same explicit reader/array pin as a 2D bitmap;
// the cap worker may have finished before Hide occurs in this frame's EndEvent.
class RoiFeedbackActor final:public vtkOpenGLActor {
public:
    static RoiFeedbackActor* New();vtkTypeMacro(RoiFeedbackActor,vtkOpenGLActor);
    std::weak_ptr<const void> snapshot;
    std::function<bool(std::shared_ptr<const void>)> pin;
    // 与 RoiBoundaryActor 相同的置顶策略：边界模式为 AllOnTop 时在覆盖阶段绘制，
    // 避免稀疏预览/控制点被等值面或体渲染挡住。
    bool allOnTop=false;
    int RenderOpaqueGeometry(vtkViewport* viewport)override{
        if(!GetVisibility() || allOnTop)return 0;
        return RenderPinned(viewport);
    }
    int RenderOverlay(vtkViewport* viewport)override{
        if(!GetVisibility() || !allOnTop)return 0;
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());if(!window)return 0;
        auto* gl=window->GetState();vtkOpenGLState::ScopedglDepthMask depth(gl);vtkOpenGLState::ScopedglEnableDisable test(gl,GL_DEPTH_TEST);
        gl->vtkglDepthMask(GL_FALSE);gl->vtkglDisable(GL_DEPTH_TEST);
        return RenderPinned(viewport);
    }
    int RenderPinned(vtkViewport* viewport){
        try{const auto current=snapshot.lock();if(!current || !pin)return 0;
            struct Use{std::shared_ptr<const void> snapshot;vtkSmartPointer<vtkActor> actor;vtkSmartPointer<vtkMapper> mapper;};
            if(!pin(std::make_shared<Use>(Use{current,this,this->GetMapper()})))return 0;
            return this->Superclass::RenderOpaqueGeometry(viewport);
        }catch(...){try{if(pin)(void)pin({});}catch(...){}return 0;}
    }
};
vtkStandardNewMacro(RoiFeedbackActor);
// A feature-owned timer coalesces deadline and fence wakeups. The worker
// only sends the existing work signal. VTK, GL and ROI state stay on owner.
class ProjectionWake final {
public:
    using TimePoint=std::chrono::steady_clock::time_point;
    ~ProjectionWake(){
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_stop=true;
        }
        m_changed.notify_one();
        if(m_worker.joinable())m_worker.join();
    }
    void SetHost(std::weak_ptr<FeatureHostControl> host){
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_host=std::move(host);
        m_due.reset();
        m_changed.notify_one();
    }
    void Schedule(TimePoint time){
        const std::lock_guard<std::mutex> lock(m_mutex);
        if(m_stop || m_host.expired() || (m_due && *m_due<=time))return;
        if(!m_worker.joinable())m_worker=std::thread([this]{Run();});
        m_due=time;
        m_changed.notify_one();
    }
private:
    void Run(){
        std::unique_lock<std::mutex> lock(m_mutex);
        while(!m_stop){
            m_changed.wait(lock,[this]{return m_stop || m_due.has_value();});
            if(m_stop)break;
            const auto due=*m_due;
            if(m_changed.wait_until(lock,due,[this,due]{return m_stop || m_due!=due;}))continue;
            const auto host=m_host;
            m_due.reset();
            lock.unlock();
            try{if(const auto port=host.lock())(void)port->SendWorkAvailable();}catch(...){}
            lock.lock();
        }
    }
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::optional<TimePoint> m_due;
    std::weak_ptr<FeatureHostControl> m_host;
    bool m_stop=false;
    std::thread m_worker;
};

struct CapMailbox final {
    std::deque<RoiSparseProjection::CapWork> pending;
    std::weak_ptr<FeatureHostControl> host;
    std::thread::id owner=std::this_thread::get_id();bool active=true;
    void Prune(){pending.erase(std::remove_if(pending.begin(),pending.end(),[](const auto& work){return !work.lifetime || work.lifetime->load();}),pending.end());}
    void Push(RoiSparseProjection::CapWork work){
        if(owner!=std::this_thread::get_id())throw RoiError::WrongThread;
        if(!active || !work.lifetime || work.lifetime->load())return;Prune();
        const auto existing=std::find_if(pending.begin(),pending.end(),[&](const auto& old){return old.lifetime==work.lifetime;});
        if(existing==pending.end())pending.push_back(std::move(work));else if(work.serial>=existing->serial)*existing=std::move(work);
        try{if(const auto target=host.lock())(void)target->SendWorkAvailable();}catch(...){}
    }
};
// Same overlay actors; AllOnTop changes the draw phase/depth policy only.
class RoiBoundaryActor final:public vtkOpenGLActor {
public:
    static RoiBoundaryActor* New();vtkTypeMacro(RoiBoundaryActor,vtkOpenGLActor);
    bool allOnTop=false;
    // 派生 ROI 的真实边线沿用同一 actor：绘制前为显示快照登记真实帧保活。
    std::weak_ptr<const void> snapshot;
    std::function<bool(std::shared_ptr<const void>)> pin;
    int RenderOpaqueGeometry(vtkViewport* viewport)override{
        if(!GetVisibility() || allOnTop)return 0;
        if(!PinUse())return 0;
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        if(!window)return this->Superclass::RenderOpaqueGeometry(viewport);
        auto* gl=window->GetState();
        vtkOpenGLState::ScopedglDepthFunc depthFunc(gl);
        gl->vtkglDepthFunc(GL_LEQUAL);
        return this->Superclass::RenderOpaqueGeometry(viewport);
    }
    int RenderOverlay(vtkViewport* viewport)override{
        if(!GetVisibility() || !allOnTop)return 0;
        if(!PinUse())return 0;
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());if(!window)return 0;
        auto* gl=window->GetState();vtkOpenGLState::ScopedglDepthMask depth(gl);vtkOpenGLState::ScopedglEnableDisable test(gl,GL_DEPTH_TEST);
        gl->vtkglDepthMask(GL_FALSE);gl->vtkglDisable(GL_DEPTH_TEST);return this->Superclass::RenderOpaqueGeometry(viewport);
    }
private:
    bool PinUse()noexcept{
        if(!pin)return true;
        try{
            const auto current=snapshot.lock();
            if(!current)return false;
            struct Use final {
                std::shared_ptr<const void> snapshot;
                vtkSmartPointer<vtkActor> actor;
                vtkSmartPointer<vtkMapper> mapper;
            };
            return pin(std::make_shared<Use>(Use{current,this,this->GetMapper()}));
        }catch(...){return false;}
    }
};
vtkStandardNewMacro(RoiBoundaryActor);
// 透视遍：与实线 actor 共用 mapper，在覆盖阶段只画被场景深度判定为“更远”的片元
// （GL_GREATER），并用屏幕空间片元丢弃形成虚线；可见段仍由实线 actor 负责，前后关系不变。
class RoiXrayActor final:public vtkOpenGLActor {
public:
    static RoiXrayActor* New();vtkTypeMacro(RoiXrayActor,vtkOpenGLActor);
    bool enabled=true;
    vtkActor* source=nullptr;
    int RenderOpaqueGeometry(vtkViewport*)override{return 0;}
    int RenderTranslucentPolygonalGeometry(vtkViewport*)override{return 0;}
    int RenderOverlay(vtkViewport* viewport)override{
        if(!enabled || !source || !source->GetVisibility())return 0;
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());if(!window)return 0;
        auto* gl=window->GetState();
        vtkOpenGLState::ScopedglDepthFunc depthFunc(gl);
        vtkOpenGLState::ScopedglDepthMask depthMask(gl);
        vtkOpenGLState::ScopedglEnableDisable test(gl,GL_DEPTH_TEST);
        gl->vtkglEnable(GL_DEPTH_TEST);gl->vtkglDepthFunc(GL_GREATER);gl->vtkglDepthMask(GL_FALSE);
        return this->Superclass::RenderOpaqueGeometry(viewport);
    }
};
vtkStandardNewMacro(RoiXrayActor);

// 派生/体素 ROI 的半透明真三维壳体：Default 只在半透明遍绘制（读深度、不写深度），
// 两个内部子遍先画背面再画正面；Fresnel 轮廓增益由 actor 的片元替换完成。
// AllOnTop 不能留在半透明遍：生产 3D 视图开启深度剥离（vtkDepthPeelingPass /
// vtkDualDepthPeelingPass），剥离 pass 会在片元着色器里按 opaqueZ 直接 discard 被
// 遮挡片元，glDisable(GL_DEPTH_TEST) 无法绕过；因此 AllOnTop 从半透明遍完全退出，
// 改由 RenderOverlay 在剥离 pass PostRender 移除 RenderPasses 之后无深度绘制。
class RoiShellActor final : public vtkOpenGLActor {
public:
    static RoiShellActor* New();
    vtkTypeMacro(RoiShellActor, vtkOpenGLActor);
    std::weak_ptr<const void> snapshot;
    std::function<bool(std::shared_ptr<const void>)> pin;
    bool allOnTop = false;

    int RenderOpaqueGeometry(vtkViewport*) override { return 0; }

    int RenderTranslucentPolygonalGeometry(vtkViewport* viewport) override
    {
        if (allOnTop) return 0; // AllOnTop 彻底脱离半透明/深度剥离遍
        if (!GetVisibility() || !GetMapper() || !PinUse()) return 0;
        auto* window = vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        auto* gl = window ? window->GetState() : nullptr;
        if (!gl) return RenderShell(viewport);
        vtkOpenGLState::ScopedglDepthFunc depthFunc(gl);
        vtkOpenGLState::ScopedglDepthMask depthMask(gl);
        vtkOpenGLState::ScopedglEnableDisable depthTest(gl, GL_DEPTH_TEST);
        gl->vtkglEnable(GL_DEPTH_TEST);
        gl->vtkglDepthFunc(GL_LEQUAL);
        gl->vtkglDepthMask(GL_FALSE);
        return RenderShell(viewport);
    }

    // 剥离 pass PostRender 已移除 RenderPasses；此阶段绘制标准半透明着色器，
    // 关闭深度测试/写入并在模型上方混合，与 RoiBoundaryActor::RenderOverlay 同模式。
    int RenderOverlay(vtkViewport* viewport) override
    {
        if (!allOnTop || !GetVisibility() || !GetMapper() || !PinUse()) return 0;
        auto* renderer = vtkRenderer::SafeDownCast(viewport);
        auto* window = vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        if (!renderer || !window) return 0;
        auto* gl = window->GetState();
        vtkOpenGLState::ScopedglDepthFunc depthFunc(gl);
        vtkOpenGLState::ScopedglDepthMask depthMask(gl);
        vtkOpenGLState::ScopedglEnableDisable depthTest(gl, GL_DEPTH_TEST);
        vtkOpenGLState::ScopedglEnableDisable blend(gl, GL_BLEND);
        vtkOpenGLState::ScopedglBlendFuncSeparate blendFunc(gl);
        gl->vtkglDisable(GL_DEPTH_TEST);
        gl->vtkglDepthMask(GL_FALSE);
        gl->vtkglEnable(GL_BLEND);
        gl->vtkglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        return RenderShell(viewport);
    }

private:
    bool PinUse() noexcept
    {
        if (!pin) return true;
        try {
            const auto current = snapshot.lock();
            if (!current) return false;
            struct Use final {
                std::shared_ptr<const void> snapshot;
                vtkSmartPointer<vtkActor> actor;
                vtkSmartPointer<vtkMapper> mapper;
            };
            return pin(std::make_shared<Use>(Use{current, this, this->GetMapper()}));
        } catch (...) { return false; }
    }
    int RenderShell(vtkViewport* viewport)
    {
        auto* property = this->GetProperty();
        const auto backface = property->GetBackfaceCulling();
        const auto frontface = property->GetFrontfaceCulling();
        property->FrontfaceCullingOn();
        property->BackfaceCullingOff();
        int rendered = DrawShell(viewport);
        property->BackfaceCullingOn();
        property->FrontfaceCullingOff();
        rendered += DrawShell(viewport);
        property->SetBackfaceCulling(backface);
        property->SetFrontfaceCulling(frontface);
        return rendered;
    }
    int DrawShell(vtkViewport* viewport)
    {
        // Default：保留 vtkActor 半透明遍语义（含深度剥离 GLDepthMaskOverride 的标准行为）。
        if (!allOnTop) return this->Superclass::RenderTranslucentPolygonalGeometry(viewport);
        // AllOnTop：绕过 vtkOpenGLActor::Render 的不透明路径 depthMask 强开，
        // 按 vtkActor 的 property 生命周期直接委托 mapper。
        auto* renderer = vtkRenderer::SafeDownCast(viewport);
        if (!renderer || !this->GetMapper()) return 0;
        auto* property = this->GetProperty();
        property->Render(this, renderer);
        this->GetMapper()->Render(renderer, this);
        property->PostRender(this, renderer);
        return 1;
    }
};
vtkStandardNewMacro(RoiShellActor);

// 真三维壳体的掠射角轮廓透视通道：只读复用同一显示等值面，不生成/拷贝任何几何。
// 覆盖阶段（RenderOverlay）绘制，片元着色器仅保留 |N·V| 窄带并按 fwidth 屏幕空间
// 抗锯齿，4mm 笔刷小球到大型 Grow/Contour 壳体都形成中空闭合环带而不糊面。
// Default：GL_GREATER 只画被前置网格/体数据遮挡的轮廓（与 RoiXrayActor 同策略），
// 使用柔和 xray 色；AllOnTop：关闭深度测试在模型上方绘制饱和色轮廓。
class RoiShellContourActor final : public vtkOpenGLActor {
public:
    static RoiShellContourActor* New();
    vtkTypeMacro(RoiShellContourActor, vtkOpenGLActor);
    std::weak_ptr<const void> snapshot;
    std::function<bool(std::shared_ptr<const void>)> pin;
    bool allOnTop = false;

    // vtkOpenGLActor 默认 Render 会在“不透明”路径强制打开深度写入；轮廓通道禁止
    // 写深度（否则 GL_GREATER 会把场景深度改成更远的 ROI 深度），因此只委托
    // mapper 的既有绘制，深度测试/掩码/混合由 RenderOverlay 的 Scoped* 管理。
    void Render(vtkRenderer* renderer, vtkMapper* mapper) override { mapper->Render(renderer, this); }

    int RenderOpaqueGeometry(vtkViewport*) override { return 0; }
    int RenderTranslucentPolygonalGeometry(vtkViewport*) override { return 0; }

    int RenderOverlay(vtkViewport* viewport) override
    {
        if (!GetVisibility() || !GetMapper()) return 0;
        bool pinned = false;
        try {
            const auto current = snapshot.lock();
            if (!current || !pin) return 0;
            struct Use final {
                std::shared_ptr<const void> snapshot;
                vtkSmartPointer<vtkActor> actor;
                vtkSmartPointer<vtkMapper> mapper;
            };
            pinned = pin(std::make_shared<Use>(Use{current, this, this->GetMapper()}));
        } catch (...) { pinned = false; }
        if (!pinned) return 0;
        auto* window = vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        if (!window) return 0;
        auto* gl = window->GetState();
        vtkOpenGLState::ScopedglDepthFunc depthFunc(gl);
        vtkOpenGLState::ScopedglDepthMask depthMask(gl);
        vtkOpenGLState::ScopedglEnableDisable depthTest(gl, GL_DEPTH_TEST);
        vtkOpenGLState::ScopedglEnableDisable blend(gl, GL_BLEND);
        vtkOpenGLState::ScopedglBlendFuncSeparate blendFunc(gl);
        gl->vtkglEnable(GL_BLEND);
        gl->vtkglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl->vtkglDepthMask(GL_FALSE);
        if (allOnTop) {
            gl->vtkglDisable(GL_DEPTH_TEST);
        } else {
            // 只保留被场景（不透明模型/体数据）判定为更远的片元；可见段仍由壳体承担。
            gl->vtkglEnable(GL_DEPTH_TEST);
            gl->vtkglDepthFunc(GL_GREATER);
        }
        return this->Superclass::RenderOpaqueGeometry(viewport);
    }
};
vtkStandardNewMacro(RoiShellContourActor);

void SetXrayDashStyle(vtkActor* actor)
{
    actor->GetShaderProperty()->AddFragmentShaderReplacement("//VTK::Color::Impl", true,
        "//VTK::Color::Impl\n  if (fract((gl_FragCoord.x+gl_FragCoord.y)/12.0)>0.5) discard;\n", false);
}

// 2D 切片控制点：单逻辑 actor（对外只暴露去重后的逻辑点集），内部按视觉层级
// 分组做“暗边 + 核心”两遍绘制。渲染器遍历只看到这一个 prop，外部按
// actor->GetMapper()->GetInput() 统计得到真实手柄数，不因双遍绘制重复计数。
class RoiSliceHandleActor final : public vtkOpenGLActor {
public:
    static RoiSliceHandleActor* New();
    vtkTypeMacro(RoiSliceHandleActor, vtkOpenGLActor);
    bool allOnTop=false;
    bool xrayEnabled=false;

    void SetHandles(const std::vector<RoiSliceControls::Handle>& handles,std::size_t active)
    {
        using Tier=RoiSliceControls::Handle::Tier;
        m_logicalPoints->Initialize();
        m_logicalVerts->Initialize();
        for(auto& tier:m_tiers){
            tier.points->Initialize();
            tier.verts->Initialize();
        }
        m_activePoints->Initialize();
        m_activeVerts->Initialize();
        std::array<bool,3> activeTier{};
        for(const auto& handle:handles){
            const auto id=m_logicalPoints->InsertNextPoint(handle.point.data());
            m_logicalVerts->InsertNextCell(1,&id);
            const bool isActive=active!=SIZE_MAX && handle.index==active;
            auto* points=isActive?m_activePoints.GetPointer()
                :m_tiers[static_cast<std::size_t>(handle.tier)].points.GetPointer();
            auto* verts=isActive?m_activeVerts.GetPointer()
                :m_tiers[static_cast<std::size_t>(handle.tier)].verts.GetPointer();
            const auto pointId=points->InsertNextPoint(handle.point.data());
            verts->InsertNextCell(1,&pointId);
            if(isActive)activeTier[static_cast<std::size_t>(handle.tier)]=true;
        }
        m_logical->Modified();
        for(std::size_t tier=0;tier<m_tiers.size();++tier){
            m_tiers[tier].data->Modified();
            const bool visible=m_tiers[tier].points->GetNumberOfPoints()>0;
            m_tiers[tier].core->SetVisibility(visible?1:0);
            m_tiers[tier].halo->SetVisibility(visible?1:0);
        }
        m_activeData->Modified();
        const bool hasActive=m_activePoints->GetNumberOfPoints()>0;
        m_activeCore->SetVisibility(hasActive?1:0);
        m_activeHalo->SetVisibility(hasActive?1:0);
        if(hasActive){
            std::size_t tier=0;
            for(std::size_t i=0;i<activeTier.size();++i)if(activeTier[i]){tier=i;break;}
            m_activeCore->GetProperty()->SetPointSize(ActiveCoreSize(static_cast<Tier>(tier)));
            m_activeHalo->GetProperty()->SetPointSize(ActiveHaloSize(static_cast<Tier>(tier)));
        }
        this->SetVisibility(handles.empty()?0:1);
    }

    int RenderOpaqueGeometry(vtkViewport* viewport) override
    {
        if(!GetVisibility() || allOnTop)return 0;
        SyncTransforms();
        return RenderTwoPass(viewport);
    }

    int RenderOverlay(vtkViewport* viewport) override
    {
        if(!GetVisibility())return 0;
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        if(!window)return 0;
        auto* state=window->GetState();
        if(allOnTop)
            return RoiHandleStyle::RenderOnTop(viewport,[&]{
                SyncTransforms();
                return RenderTwoPass(viewport);
            });
        if(!xrayEnabled)return 0;
        // 透视遍只描绘被场景挡住的片元；可见部分由不透明遍负责，前后关系不变。
        vtkOpenGLState::ScopedglDepthFunc depthFunc(state);
        vtkOpenGLState::ScopedglDepthMask depthMask(state);
        vtkOpenGLState::ScopedglEnableDisable depthTest(state,GL_DEPTH_TEST);
        state->vtkglEnable(GL_DEPTH_TEST);
        state->vtkglDepthFunc(GL_GREATER);
        state->vtkglDepthMask(GL_FALSE);
        SyncTransforms();
        int rendered=0;
        for(auto& tier:m_tiers)if(tier.core->GetVisibility())rendered+=tier.core->RenderOpaqueGeometry(viewport);
        if(m_activeCore->GetVisibility())rendered+=m_activeCore->RenderOpaqueGeometry(viewport);
        return rendered;
    }

    void ReleaseGraphicsResources(vtkWindow* window) override
    {
        for(auto& tier:m_tiers){
            tier.core->ReleaseGraphicsResources(window);
            tier.halo->ReleaseGraphicsResources(window);
        }
        m_activeCore->ReleaseGraphicsResources(window);
        m_activeHalo->ReleaseGraphicsResources(window);
        Superclass::ReleaseGraphicsResources(window);
    }

protected:
    RoiSliceHandleActor()
    {
        this->SetMapper(m_logicalMapper);
        m_logicalMapper->SetInputData(m_logical);
        m_logical->SetPoints(m_logicalPoints);
        m_logical->SetVerts(m_logicalVerts);
        this->GetProperty()->SetPointSize(RoiHandleStyle::edge2DCoreSize);
        this->GetProperty()->SetRenderPointsAsSpheres(true);
        this->GetProperty()->LightingOff();
        this->PickableOff();
        for(std::size_t index=0;index<m_tiers.size();++index){
            auto& tier=m_tiers[index];
            tier.data->SetPoints(tier.points);
            tier.data->SetVerts(tier.verts);
            tier.coreMapper->SetInputData(tier.data);
            tier.core->SetMapper(tier.coreMapper);
            tier.core->PickableOff();
            RoiHandleStyle::ApplyPointMaterial(tier.core->GetProperty(),
                CoreSize(static_cast<Tier>(index)),CoreColour(static_cast<Tier>(index)));
            tier.haloMapper->SetInputData(tier.data);
            tier.halo->SetMapper(tier.haloMapper);
            tier.halo->PickableOff();
            RoiHandleStyle::ApplyPointMaterial(tier.halo->GetProperty(),
                HaloSize(static_cast<Tier>(index)),RoiHandleStyle::halo);
            tier.core->SetVisibility(0);
            tier.halo->SetVisibility(0);
        }
        m_activeData->SetPoints(m_activePoints);
        m_activeData->SetVerts(m_activeVerts);
        m_activeCoreMapper->SetInputData(m_activeData);
        m_activeCore->SetMapper(m_activeCoreMapper);
        m_activeCore->PickableOff();
        RoiHandleStyle::ApplyPointMaterial(m_activeCore->GetProperty(),
            RoiHandleStyle::active2DCoreSize,RoiHandleStyle::active);
        m_activeHaloMapper->SetInputData(m_activeData);
        m_activeHalo->SetMapper(m_activeHaloMapper);
        m_activeHalo->PickableOff();
        RoiHandleStyle::ApplyPointMaterial(m_activeHalo->GetProperty(),
            RoiHandleStyle::active2DHaloSize,RoiHandleStyle::halo);
        m_activeCore->SetVisibility(0);
        m_activeHalo->SetVisibility(0);
    }

private:
    using Tier=RoiSliceControls::Handle::Tier;
    struct TierGeometry final {
        vtkNew<vtkPoints> points;
        vtkNew<vtkCellArray> verts;
        vtkNew<vtkPolyData> data;
        vtkNew<vtkPolyDataMapper> coreMapper;
        vtkNew<vtkActor> core;
        vtkNew<vtkPolyDataMapper> haloMapper;
        vtkNew<vtkActor> halo;
    };
    static float CoreSize(Tier tier)
    {
        return tier==Tier::Center?RoiHandleStyle::center2DCoreSize
            :tier==Tier::Corner?RoiHandleStyle::corner2DCoreSize:RoiHandleStyle::edge2DCoreSize;
    }
    static float HaloSize(Tier tier)
    {
        return tier==Tier::Center?RoiHandleStyle::center2DHaloSize
            :tier==Tier::Corner?RoiHandleStyle::corner2DHaloSize:RoiHandleStyle::edge2DHaloSize;
    }
    static const std::array<double,3>& CoreColour(Tier tier)
    {
        return tier==Tier::Center?RoiHandleStyle::centerNormal
            :tier==Tier::Corner?RoiHandleStyle::cornerNormal:RoiHandleStyle::normal;
    }
    static float ActiveCoreSize(Tier tier)
    {
        return tier==Tier::Center?RoiHandleStyle::active2DCenterCoreSize
            :tier==Tier::Corner?RoiHandleStyle::active2DCornerCoreSize:RoiHandleStyle::active2DCoreSize;
    }
    static float ActiveHaloSize(Tier tier)
    {
        return tier==Tier::Center?RoiHandleStyle::active2DCenterHaloSize
            :tier==Tier::Corner?RoiHandleStyle::active2DCornerHaloSize:RoiHandleStyle::active2DHaloSize;
    }
    void SyncTransforms()
    {
        // 子 actor 不直接挂在 renderer 上，沿用父 actor 的模型矩阵（原地更新，避免每帧复制）。
        auto* user=this->GetUserMatrix();
        for(auto& tier:m_tiers){
            if(tier.core->GetUserMatrix()!=user)tier.core->SetUserMatrix(user);
            if(tier.halo->GetUserMatrix()!=user)tier.halo->SetUserMatrix(user);
        }
        if(m_activeCore->GetUserMatrix()!=user)m_activeCore->SetUserMatrix(user);
        if(m_activeHalo->GetUserMatrix()!=user)m_activeHalo->SetUserMatrix(user);
    }
    int RenderTwoPass(vtkViewport* viewport)
    {
        // RenderPointsAsSpheres 的球冠片元深度随点径前移且更靠近相机：暗边（大球）
        // 若写深度，随后较小的彩色核心会整片深度测试失败。VTK 的不透明 actor 渲染
        // 路径会强制打开深度写入，因此这里用其公开的“半透明遍”标志让暗边只做深度
        // 测试、不写深度（保持与场景/切片的遮挡关系），画完立即恢复标志。
        int rendered=0;
        auto* window=vtkOpenGLRenderWindow::SafeDownCast(viewport->GetVTKWindow());
        auto* state=window?window->GetState():nullptr;
        if(state){
            vtkOpenGLState::ScopedglDepthMask depthMask(state);
            state->vtkglDepthMask(GL_FALSE);
            rendered+=RenderHalos(viewport);
        }else{
            rendered+=RenderHalos(viewport);
        }
        rendered+=RenderCores(viewport);
        return rendered;
    }
    int RenderHalos(vtkViewport* viewport)
    {
        int rendered=0;
        for(auto& tier:m_tiers)if(tier.halo->GetVisibility()){
            tier.halo->SetIsRenderingTranslucentPolygonalGeometry(true);
            rendered+=tier.halo->RenderOpaqueGeometry(viewport);
            tier.halo->SetIsRenderingTranslucentPolygonalGeometry(false);
        }
        if(m_activeHalo->GetVisibility()){
            m_activeHalo->SetIsRenderingTranslucentPolygonalGeometry(true);
            rendered+=m_activeHalo->RenderOpaqueGeometry(viewport);
            m_activeHalo->SetIsRenderingTranslucentPolygonalGeometry(false);
        }
        return rendered;
    }
    int RenderCores(vtkViewport* viewport)
    {
        int rendered=0;
        for(auto& tier:m_tiers)if(tier.core->GetVisibility())rendered+=tier.core->RenderOpaqueGeometry(viewport);
        if(m_activeCore->GetVisibility())rendered+=m_activeCore->RenderOpaqueGeometry(viewport);
        return rendered;
    }

    std::array<TierGeometry,3> m_tiers;
    vtkNew<vtkPoints> m_logicalPoints;
    vtkNew<vtkCellArray> m_logicalVerts;
    vtkNew<vtkPolyData> m_logical;
    vtkNew<vtkPolyDataMapper> m_logicalMapper;
    vtkNew<vtkPoints> m_activePoints;
    vtkNew<vtkCellArray> m_activeVerts;
    vtkNew<vtkPolyData> m_activeData;
    vtkNew<vtkPolyDataMapper> m_activeCoreMapper;
    vtkNew<vtkActor> m_activeCore;
    vtkNew<vtkPolyDataMapper> m_activeHaloMapper;
    vtkNew<vtkActor> m_activeHalo;
};
vtkStandardNewMacro(RoiSliceHandleActor);

class RoiBoxRepresentation final : public vtkBoxRepresentation {
public:
    static RoiBoxRepresentation* New();
    vtkTypeMacro(RoiBoxRepresentation, vtkBoxRepresentation);

    // 基础实现会在深度阶段用拾取半径的大球画全部句柄；视觉改由 RenderOverlay
    // 的“暗边 + 加粗点”两遍绘制，这里只屏蔽底层球的不透明遍。
    int RenderOpaqueGeometry(vtkViewport* viewport) override
    {
        if (!GetVisibility()) return 0;
        if (m_ellipsoidShape) {
            GetOutlineProperty()->SetOpacity(0.0);
            GetSelectedOutlineProperty()->SetOpacity(0.0);
            if (HexOutline) HexOutline->SetVisibility(0);
        }
        const auto visibility = HidePickHandles();
        const int rendered = Superclass::RenderOpaqueGeometry(viewport);
        RestorePickHandles(visibility);
        return rendered;
    }

    // 面属性透明时基础实现会在半透明遍再次画全部可见句柄，同样需要屏蔽。
    int RenderTranslucentPolygonalGeometry(vtkViewport* viewport) override
    {
        if (!GetVisibility()) return 0;
        const auto visibility = HidePickHandles();
        const int rendered = Superclass::RenderTranslucentPolygonalGeometry(viewport);
        RestorePickHandles(visibility);
        return rendered;
    }

    int RenderOverlay(vtkViewport* viewport) override
    {
        if (!GetVisibility()) return 0;
        BuildRepresentation();
        UpdateVisualHandles();
        const int outline = m_xrayOutline->RenderOverlay(viewport);
        return outline + RoiHandleStyle::RenderOnTop(viewport, [&] {
            // 先 7 个可见点暗边、后 7 个可见点核心，核心覆盖出细轮廓。
            int rendered = 0;
            for (int i = 0; i < 7; ++i)
                if (m_haloActors[i]->GetVisibility()) rendered += m_haloActors[i]->RenderOpaqueGeometry(viewport);
            for (int i = 0; i < 7; ++i)
                if (m_pointActors[i]->GetVisibility()) rendered += m_pointActors[i]->RenderOpaqueGeometry(viewport);
            return rendered;
        });
    }

    void ReleaseGraphicsResources(vtkWindow* window) override
    {
        m_xrayOutline->ReleaseGraphicsResources(window);
        for (int i = 0; i < 7; ++i) {
            m_haloActors[i]->ReleaseGraphicsResources(window);
            m_pointActors[i]->ReleaseGraphicsResources(window);
        }
        Superclass::ReleaseGraphicsResources(window);
    }

    // 椭球编辑不再套用外包正方盒框线；框线状态只属于 Box 编辑。
    void SetEllipsoidShape(const bool ellipsoid)
    {
        if (m_ellipsoidShape == ellipsoid) return;
        m_ellipsoidShape = ellipsoid;
        const auto opacity = ellipsoid ? 0.0 : 1.0;
        GetOutlineProperty()->SetOpacity(opacity);
        GetSelectedOutlineProperty()->SetOpacity(opacity);
        if (HexOutline) HexOutline->SetVisibility(ellipsoid ? 0 : 1);
        m_xrayOutline->enabled = !ellipsoid;
        m_xrayOutline->SetVisibility(ellipsoid ? 0 : 1);
    }
    bool GetEllipsoidShape() const noexcept { return m_ellipsoidShape; }

protected:
    RoiBoxRepresentation()
    {
        // 底层球只承担拾取：1.5 × HandleSize × √2/2 ≈ 7.4 px 半径，完整覆盖视觉点。
        SetHandleSize(7);
        GetHandleProperty()->SetColor(RoiHandleStyle::normal[0], RoiHandleStyle::normal[1], RoiHandleStyle::normal[2]);
        GetSelectedHandleProperty()->SetColor(RoiHandleStyle::active[0], RoiHandleStyle::active[1], RoiHandleStyle::active[2]);
        GetOutlineProperty()->SetColor(InteractionTheme::interactive[0], InteractionTheme::interactive[1], InteractionTheme::interactive[2]);
        GetSelectedOutlineProperty()->SetColor(InteractionTheme::selected[0], InteractionTheme::selected[1], InteractionTheme::selected[2]);
        m_xrayOutline->source = HexOutline;
        m_xrayOutline->SetMapper(OutlineMapper);
        m_xrayOutline->PickableOff();
        m_xrayOutline->GetProperty()->LightingOff();
        m_xrayOutline->GetProperty()->SetColor(InteractionTheme::interactive[0], InteractionTheme::interactive[1], InteractionTheme::interactive[2]);
        SetXrayDashStyle(m_xrayOutline);
        // 屏幕空间加粗点：单个原点顶点共享给 7 组核心/暗边 actor，零球体网格。
        vtkNew<vtkPoints> points;
        points->InsertNextPoint(0., 0., 0.);
        vtkNew<vtkCellArray> verts;
        verts->InsertNextCell(1);
        verts->InsertCellPoint(0);
        m_marker->SetPoints(points);
        m_marker->SetVerts(verts);
        for (int i = 0; i < 7; ++i) {
            m_pointMappers[i]->SetInputData(m_marker);
            m_pointActors[i]->SetMapper(m_pointMappers[i]);
            m_pointActors[i]->PickableOff();
            RoiHandleStyle::ApplyPointMaterial(m_pointActors[i]->GetProperty(),
                i == 6 ? RoiHandleStyle::centerPointSize3D : RoiHandleStyle::pointSize3D,
                i == 6 ? RoiHandleStyle::centerNormal : RoiHandleStyle::normal);
            m_haloMappers[i]->SetInputData(m_marker);
            m_haloActors[i]->SetMapper(m_haloMappers[i]);
            m_haloActors[i]->PickableOff();
            RoiHandleStyle::ApplyPointMaterial(m_haloActors[i]->GetProperty(),
                i == 6 ? RoiHandleStyle::centerPointHaloSize3D : RoiHandleStyle::pointHaloSize3D,
                RoiHandleStyle::halo);
        }
    }

private:
    using HandleVisibility = std::array<bool, 7>;

    HandleVisibility HidePickHandles()
    {
        HandleVisibility visibility{};
        for (int i = 0; i < 7; ++i) {
            visibility[i] = Handle[i]->GetVisibility() != 0;
            Handle[i]->SetVisibility(0);
        }
        return visibility;
    }

    void RestorePickHandles(const HandleVisibility& visibility)
    {
        for (int i = 0; i < 7; ++i) Handle[i]->SetVisibility(visibility[i] ? 1 : 0);
    }

    void UpdateVisualHandles()
    {
        for (int i = 0; i < 7; ++i) {
            const bool visible = Handle[i]->GetVisibility() != 0;
            m_pointActors[i]->SetVisibility(visible ? 1 : 0);
            m_haloActors[i]->SetVisibility(visible ? 1 : 0);
            if (!visible) continue;
            const bool selected = Handle[i]->GetProperty() == GetSelectedHandleProperty();
            const auto& colour = selected ? RoiHandleStyle::active
                : (i == 6 ? RoiHandleStyle::centerNormal : RoiHandleStyle::normal);
            const float pointSize = selected ? RoiHandleStyle::activePointSize3D
                : (i == 6 ? RoiHandleStyle::centerPointSize3D : RoiHandleStyle::pointSize3D);
            const float haloSize = selected ? RoiHandleStyle::activePointHaloSize3D
                : (i == 6 ? RoiHandleStyle::centerPointHaloSize3D : RoiHandleStyle::pointHaloSize3D);
            m_pointActors[i]->GetProperty()->SetColor(colour[0], colour[1], colour[2]);
            m_pointActors[i]->GetProperty()->SetPointSize(pointSize);
            m_haloActors[i]->GetProperty()->SetPointSize(haloSize);
            double center[3]{};
            HandleGeometry[i]->GetCenter(center);
            m_pointActors[i]->SetPosition(center);
            m_haloActors[i]->SetPosition(center);
        }
    }

    vtkNew<RoiXrayActor> m_xrayOutline;
    vtkNew<vtkPolyData> m_marker;
    std::array<vtkNew<vtkPolyDataMapper>, 7> m_pointMappers;
    std::array<vtkNew<vtkActor>, 7> m_pointActors;
    std::array<vtkNew<vtkPolyDataMapper>, 7> m_haloMappers;
    std::array<vtkNew<vtkActor>, 7> m_haloActors;
    bool m_ellipsoidShape = false;
};
vtkStandardNewMacro(RoiBoxRepresentation);

class RoiOverlay final : public FeatureOverlayBase,
                         public std::enable_shared_from_this<RoiOverlay> {
public:
    explicit RoiOverlay(HostRenderViewRole role)
    {
        m_role=role;
        m_cube->SetBounds(-1,1,-1,1,-1,1);
        m_transformFilter->SetInputConnection(m_cube->GetOutputPort());
        m_transformFilter->SetTransform(m_transform);
        const int axis=role==HostRenderViewRole::TopDownSlice ? 2
            : role==HostRenderViewRole::FrontBackSlice ? 1 : role==HostRenderViewRole::LeftRightSlice ? 0:-1;
        if (axis>=0) {
            m_normal={}; m_normal[axis]=1; m_plane->SetNormal(m_normal.data());
            m_cutter->SetCutFunction(m_plane); m_cutter->SetInputConnection(m_transformFilter->GetOutputPort());
            m_mapper->SetInputConnection(m_cutter->GetOutputPort());
        } else m_mapper->SetInputConnection(m_transformFilter->GetOutputPort());
        m_mapper->ScalarVisibilityOff(); m_actor->SetMapper(m_mapper);
        m_actor->GetProperty()->SetRepresentationToWireframe(); m_actor->GetProperty()->SetColor(InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]);
        m_actor->GetProperty()->SetLighting(false); m_actor->GetProperty()->SetLineWidth(2);
        m_actor->PickableOff(); AttachProp(m_actor);
        m_polygonMapper->SetInputData(m_polygonData);
        m_polygonActor->SetMapper(m_polygonMapper);
        m_polygonActor->GetProperty()->SetColor(
            InteractionTheme::draft[0],InteractionTheme::draft[1],InteractionTheme::draft[2]);
        m_polygonActor->GetProperty()->SetLineWidth(2.f);
        m_polygonActor->PickableOff();
        m_polygonActor->VisibilityOff();
        AttachProp(m_polygonActor);
        m_regionMapper->SetInputDataObject(m_regionData);m_regionMapper->ScalarVisibilityOff();m_regionActor->SetMapper(m_regionMapper);
        m_regionActor->PickableOff();m_regionActor->SetVisibility(false);m_regionActor->GetProperty()->SetRepresentationToWireframe();
        m_regionActor->GetProperty()->SetLighting(false);m_regionActor->GetProperty()->SetLineWidth(2);
        m_regionActor->GetProperty()->SetColor(InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]);
        m_handleActor->GetProperty()->SetPointSize(RoiHandleStyle::edge2DCoreSize);m_handleActor->GetProperty()->SetRenderPointsAsSpheres(true);m_handleActor->GetProperty()->SetLighting(false);m_handleActor->PickableOff();m_handleActor->VisibilityOff();AttachProp(m_handleActor);
        if(axis<0){
            m_regionActor->pin=[this](std::shared_ptr<const void> plan){return PinFrame(std::move(plan));};
            AttachProp(m_regionActor);
            for(std::size_t i=0;i<m_sectionActors.size();++i){
                auto actor=vtkSmartPointer<RoiSectionActor>::New();
                actor->pin=[this](std::shared_ptr<const void> plan){return PinFrame(std::move(plan));};
                m_sectionMappers[i]=vtkSmartPointer<vtkPolyDataMapper>::New();m_sectionMappers[i]->ScalarVisibilityOff();
                actor->SetMapper(m_sectionMappers[i]);actor->PickableOff();actor->SetVisibility(false);
                actor->GetProperty()->LightingOff();actor->GetProperty()->SetLineWidth(1.4f);
                actor->GetProperty()->SetColor(InteractionTheme::section[0],InteractionTheme::section[1],InteractionTheme::section[2]);AttachProp(actor);m_sectionActors[i]=actor;
            }
            m_frontMapper->SetInputData(m_frontLines);m_backMapper->SetInputData(m_backLines);
            m_frontActor->SetMapper(m_frontMapper);m_backActor->SetMapper(m_backMapper);
            for(auto* actor:{m_frontActor.GetPointer(),m_backActor.GetPointer()}){actor->PickableOff();actor->GetProperty()->LightingOff();actor->GetProperty()->SetLineWidth(2);actor->GetProperty()->SetPointSize(5);actor->SetVisibility(false);AttachProp(actor);}
            // 默认两遍绘制：实线遍保留深度感；透视遍与实线共用 mapper，只在
            // GL_GREATER 命中（被场景遮挡）的片元处画屏幕空间虚线，颜色稍淡。
            const auto addXray=[this](RoiXrayActor* actor,vtkActor* source,vtkMapper* mapper){
                actor->source=source;actor->SetMapper(mapper);actor->PickableOff();
                actor->GetProperty()->LightingOff();actor->GetProperty()->SetLineWidth(1.4f);
                // 覆盖阶段的 Superclass 绘制要求 actor 视为不透明；虚线由片元丢弃形成。
                actor->GetProperty()->SetOpacity(1.0);
                SetXrayDashStyle(actor);
                AttachProp(actor);
            };
            m_xrayMapper->SetInputData(m_xrayLines);
            addXray(m_xrayActor.GetPointer(),m_frontActor.GetPointer(),m_xrayMapper);
            // 派生/体素 ROI 的真三维透光壳体与特征折痕边线。
            m_shellMapper->ScalarVisibilityOff();
            m_shell->SetMapper(m_shellMapper);
            m_shell->PickableOff();
            m_shell->GetProperty()->SetLighting(true);
            m_shell->GetProperty()->SetAmbient(0.25);
            m_shell->GetProperty()->SetDiffuse(0.75);
            m_shell->GetProperty()->SetSpecular(0.0);
            m_shell->GetProperty()->SetBackfaceCulling(false);
            m_shell->GetProperty()->SetFrontfaceCulling(false);
            m_shell->GetProperty()->SetOpacity(RoiEditingInternal::shellOpacity);
            m_shell->GetProperty()->SetColor(InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]);
            m_shell->GetProperty()->SetAmbientColor(InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]);
            m_shell->GetProperty()->SetDiffuseColor(InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]);
            m_shell->GetShaderProperty()->AddFragmentShaderReplacement("//VTK::Color::Impl", true,
                "//VTK::Color::Impl\n"
                "  float mvvcvtk_nl = length(normalVCVSOutput);\n"
                "  float mvvcvtk_ndv = (mvvcvtk_nl > 1e-8) ? abs(normalVCVSOutput.z) / mvvcvtk_nl : 1.0;\n"
                "  float mvvcvtk_rim = 1.0 - clamp(mvvcvtk_ndv, 0.0, 1.0);\n"
                "  opacity *= mix(0.65, 1.0, mvvcvtk_rim * mvvcvtk_rim);\n", false);
            m_shell->pin=[this](std::shared_ptr<const void> plan){return PinFrame(std::move(plan));};
            m_shell->SetVisibility(false);
            AttachProp(m_shell);
            // 掠射角轮廓透视通道：与壳体共享同一显示等值面对象（零网格生成/拷贝）。
            // 独立 mapper 而非复用 m_shellMapper：VTK 9.4 以 cellBO.ShaderSourceTime
            // 对比当前 actor 的 ShaderProperty/Property MTime 判定重建，共享 mapper 时
            // 第二个 actor 会复用第一个 actor 已编译的程序，两套片元替换无法并存。
            m_shellContourMapper->ScalarVisibilityOff();
            m_shellContour->SetMapper(m_shellContourMapper);
            m_shellContour->PickableOff();
            m_shellContour->GetProperty()->SetLighting(true);
            // 纯 ambient 输出：轮廓颜色只来自 SetAmbientColor，不随光照方向变化。
            m_shellContour->GetProperty()->SetAmbient(1.0);
            m_shellContour->GetProperty()->SetDiffuse(0.0);
            m_shellContour->GetProperty()->SetSpecular(0.0);
            // 覆盖阶段的 Superclass 绘制要求 actor 视为不透明；实际 alpha 由片元着色器控制。
            m_shellContour->GetProperty()->SetOpacity(1.0);
            m_shellContour->GetProperty()->BackfaceCullingOn();
            m_shellContour->GetProperty()->FrontfaceCullingOff();
            m_shellContour->GetShaderProperty()->AddFragmentShaderReplacement("//VTK::UniformFlow::Impl", true,
                "//VTK::UniformFlow::Impl\n"
                "  vec3 mvvcvtk_cn = normalVCVSOutput;\n"
                "  float mvvcvtk_cnl = length(mvvcvtk_cn);\n"
                "  vec3 mvvcvtk_cv = (cameraParallel != 0) ? vec3(0.0, 0.0, 1.0) : normalize(vertexVC.xyz);\n"
                "  float mvvcvtk_cndv = (mvvcvtk_cnl > 1e-8) ? abs(dot(mvvcvtk_cn / mvvcvtk_cnl, mvvcvtk_cv)) : 1.0;\n"
                "  float mvvcvtk_cgrad = fwidth(mvvcvtk_cndv);\n"
                "  //VTK::UniformFlow::Impl\n", false);
            m_shellContour->GetShaderProperty()->AddFragmentShaderReplacement("//VTK::Color::Impl", true,
                "//VTK::Color::Impl\n"
                // 体素等值面的插值法向在轮廓外缘仍偏离视线 ~55-60°（面元台阶），
                // 因此以 fwidth 自适应并在下限保留 0.55 的最小角度带；带内近乎满强度、
                // 仅在带宽外缘做 AA，带外丢弃，保持中空环带而不糊面。
                "  float mvvcvtk_cband = clamp(2.4 * mvvcvtk_cgrad, 0.55, 0.9);\n"
                "  if (mvvcvtk_cndv > mvvcvtk_cband) discard;\n"
                "  opacity *= 0.92 * (1.0 - smoothstep(mvvcvtk_cband * 0.88, mvvcvtk_cband, mvvcvtk_cndv));\n", false);
            ApplyShellContourColour(InteractionTheme::unselected);
            m_shellContour->pin=[this](std::shared_ptr<const void> plan){return PinFrame(std::move(plan));};
            m_shellContour->SetVisibility(false);
            AttachProp(m_shellContour);
            m_edgeMapper->ScalarVisibilityOff();
            m_edgeActor->SetMapper(m_edgeMapper);m_edgeActor->PickableOff();
            m_edgeActor->GetProperty()->LightingOff();m_edgeActor->GetProperty()->SetLineWidth(1.6f);
            m_edgeActor->GetProperty()->SetColor(InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]);
            m_edgeActor->pin=[this](std::shared_ptr<const void> plan){return PinFrame(std::move(plan));};
            m_edgeActor->SetVisibility(false);
            AttachProp(m_edgeActor);
            m_edgeXray->source=m_edgeActor.GetPointer();m_edgeXray->SetMapper(m_edgeMapper);m_edgeXray->PickableOff();
            m_edgeXray->GetProperty()->LightingOff();m_edgeXray->GetProperty()->SetLineWidth(1.4f);
            m_edgeXray->GetProperty()->SetOpacity(1.0);
            const auto edgeXray=RoiEditingInternal::GetXrayColour(std::array<double,3>{
                InteractionTheme::unselected[0],InteractionTheme::unselected[1],InteractionTheme::unselected[2]});
            m_edgeXray->GetProperty()->SetColor(edgeXray[0],edgeXray[1],edgeXray[2]);
            SetXrayDashStyle(m_edgeXray);
            m_edgeXray->enabled=false;
            m_edgeXray->SetVisibility(false);
            AttachProp(m_edgeXray);
            // 控制点透视遍由 RoiSliceHandleActor 内部按层级完成，不再单挂 xray 手柄 actor。
            m_handleActor->xrayEnabled=true;
        }
        // 2D 切片轮廓与控制点是图像注释：构造后即固定在覆盖遍无深度绘制，
        // 且不进入 GL_GREATER 透视遍；3D 角色仍由 SetBoundaryMode 决定绘制阶段。
        m_actor->allOnTop = GetIsSlice();
        m_handleActor->allOnTop = GetIsSlice();
        m_xrayActor->enabled = !GetIsSlice();
    }
    ~RoiOverlay() override {RemoveCameraObserver();if(m_renderer)FeatureOverlayBase::DetachRenderer(m_renderer.GetPointer());}
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override {
        RemoveCameraObserver();FeatureOverlayBase::AttachRenderer(renderer);m_renderer=renderer;
        if(renderer && !GetIsSlice()){
            m_frames=RenderFrameLifetime::Create(renderer.GetPointer());
            m_cameraCallback->SetClientData(this);m_cameraCallback->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{
                // owner-thread render callback: no Render, worker waits or ROI queries.
                auto* self=static_cast<RoiOverlay*>(client);try{self->UpdateSparse();}catch(RoiError error){self->FailSparse(error);}catch(...){self->FailSparse(RoiError::Unavailable);}});
            m_cameraObserver=renderer->AddObserver(vtkCommand::StartEvent,m_cameraCallback);m_sparseDirty=true;UpdateSparse();
        }
    }
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override {
        if(m_renderer.GetPointer()==renderer.GetPointer()){m_frames.reset();RemoveCameraObserver();m_renderer=nullptr;}
        FeatureOverlayBase::DetachRenderer(renderer);
    }
    void SetSource(const DataSnapshot& source){
        m_domain=GetSparseDomain(source);const auto* image=source?dynamic_cast<const ImageGrid3DPayload*>(source->payload.get()):nullptr;
        m_hasValidity=image && bool(image->GetValidityMask());m_sparseDirty=true;
        // Source identity/affine domain changes invalidate the immutable slice
        // surface, even when the primitive itself has not changed.
        m_sliceClipPrimitive.reset();m_sliceClipSurface=nullptr;
        m_clipSimpleSlice=image && !m_hasValidity;
        for(int axis=0;axis<3;++axis)m_clipSimpleSlice=m_clipSimpleSlice && m_domain.extent[axis*2]<m_domain.extent[axis*2+1];
        m_regionDisplay=false;m_regions.reset();m_regionData->Initialize();m_regionBlocks.reset();m_blockCount=0;ClearDisplayActors();
    }
    void SetErrorNotifier(std::function<void()> notify){m_errorNotifier=std::move(notify);}
    void SetBoundaryMode(RoiBoundaryDisplay mode)
    {
        m_boundaryMode = mode;
        const bool top = mode == RoiBoundaryDisplay::AllOnTop;
        // 2D 切片轮廓与控制点是图像注释：固定在覆盖遍无深度绘制，且不进入
        // GL_GREATER 透视遍；其余 3D 角色仍只由 top 决定绘制阶段。
        m_actor->allOnTop = top || GetIsSlice();
        m_handleActor->allOnTop = top || GetIsSlice();
        m_frontActor->allOnTop = top;
        m_backActor->allOnTop = top;
        m_regionActor->allOnTop = top;
        m_edgeActor->allOnTop = top;
        m_shell->allOnTop = top;
        m_shellContour->allOnTop = top;
        const bool xray = m_boundaryMode == RoiBoundaryDisplay::Default;
        m_xrayActor->enabled = xray && !GetIsSlice();
        m_handleActor->xrayEnabled = xray && !GetIsSlice();
        ApplyShellContourColour(m_contourColour);
        SetRegionVisible(m_requestedVisible);
        if (mode == RoiBoundaryDisplay::Off) {
            for (auto& actor : m_sectionActors) {
                if (!actor) {
                    continue;
                }
                actor->SetVisibility(false);
            }
        }
        if (m_renderer) {
            m_renderer->Modified();
        }
    }
    void SetInputData(vtkSmartPointer<vtkDataObject>) override {}
    void SetOverlayState(const FeatureOverlayState& state) override
    {
        (void)SliceContourPlane::SetPlane(*m_plane,state.cursor,m_normal,state.modelToWorld);
        const auto nextPlane=GetSlicePlane();
        const bool handlesChanged=GetIsSlice() && m_handlePrimitive
            && (nextPlane.origin!=m_currentSlicePlane->origin || nextPlane.normal!=m_currentSlicePlane->normal
                || m_modelToWorld!=state.modelToWorld);
        *m_currentSlicePlane=nextPlane;
        Set3DPropsTransform(state.modelToWorld);
        if(m_modelToWorld!=state.modelToWorld){m_modelToWorld=state.modelToWorld;m_sparseDirty=true;m_appendFrom.reset();}
        if(handlesChanged)UpdateHandles();
        if(m_regionRead){const auto plane=GetSlicePlane();if(plane.origin!=m_slicePlane.origin || plane.normal!=m_slicePlane.normal){m_sliceDirty=true;m_actor->SetVisibility(false);}}
    }
    RoiPlane GetSlicePlane() const {RoiPlane p;std::copy_n(m_plane->GetOrigin(),3,p.origin.begin());std::copy_n(m_plane->GetNormal(),3,p.normal.begin());return p;}
    // 同一视图上的切片叠加层共享同一个游标平面。新建层在收到 SetOverlayState
    // 之前先沿用同级叠加层的平面，避免按默认原点生成一轮无用切片。
    void AdoptSlicePlane(const RoiOverlay& source){
        if(!GetIsSlice() || !source.GetIsSlice())return;
        const auto plane=source.GetSlicePlane();
        m_plane->SetOrigin(plane.origin.data());m_plane->SetNormal(plane.normal.data());
        m_slicePlane=plane;
    }
    void SetPrimitive(const RoiPrimitive& primitive,bool isVisible,bool isDraft=true,const RoiReadSnapshot& read={})
    {
        m_requestedVisible=isVisible;isVisible=isVisible && m_boundaryMode!=RoiBoundaryDisplay::Off;
        m_regionDisplay=false;ClearDisplayActors();
        if(!GetIsSlice() && !m_hasValidity){
            if(!m_sparsePrimitive || !SameDefinition(RoiDefinition{{},{{RoiNodeKind::Primitive,*m_sparsePrimitive}}},RoiDefinition{{},{{RoiNodeKind::Primitive,primitive}}})){
                const auto contains=[&](const RoiSparse::Point& point){if(!read)throw RoiError::Unavailable;const auto query=read->GetQuery();if(query.error!=RoiError::None)throw query.error;if(!query.query)throw RoiError::Unavailable;return query.query->GetContains(point);};
                auto clipped=RoiSparse::ClipEdges(primitive,m_domain,&m_primitiveClipped,{},contains);m_clippedEdges=std::move(clipped);m_sparsePrimitive=primitive;std::vector<RoiSparse::Edge>().swap(m_sparseEdges);m_sparseDirty=true;}
            m_regionData->Initialize();m_regionBlocks.reset();m_regions.reset();m_blockCount=0;
            m_sparseVisible=isVisible;m_actor->SetVisibility(false);m_regionActor->SetVisibility(false);
            if(!m_colour)SetColour(isDraft?InteractionTheme::draft:InteractionTheme::unselected);UpdateSparse();return;
        }
        m_regionRead.reset();m_sliceDirty=false;m_regionActor->SetVisibility(false);
        m_regionData->Initialize();m_regionBlocks.reset();m_regions.reset();m_blockCount=0;
        vtkNew<vtkMatrix4x4> matrix;
        if (primitive.shape==RoiShape::Box || primitive.shape==RoiShape::Ellipsoid) {
            matrix->DeepCopy(primitive.localToSource.data());
            if (primitive.shape==RoiShape::Box) m_transformFilter->SetInputConnection(m_cube->GetOutputPort());
            else {m_sphere->SetCenter(0,0,0);m_sphere->SetRadius(1);m_sphere->SetThetaResolution(48);m_sphere->SetPhiResolution(32);m_transformFilter->SetInputConnection(m_sphere->GetOutputPort());}
        } else if (primitive.shape==RoiShape::Sphere) {
            m_sphere->SetCenter(primitive.origin.data());m_sphere->SetRadius(primitive.radius);
            m_sphere->SetThetaResolution(48);m_sphere->SetPhiResolution(32);
            m_transformFilter->SetInputConnection(m_sphere->GetOutputPort());
        } else if(primitive.shape==RoiShape::Cylinder || primitive.shape==RoiShape::Cone || primitive.shape==RoiShape::RoundedRectangle || primitive.shape==RoiShape::EllipticCylinder){
            // 圆锥/圆柱/圆角矩形统一用同一套封闭精确surface，2D轮廓与公共查询一致；
            // 不再用 VTK 64 面圆柱近似或其他形状假代。
            m_transformFilter->SetInputData(RoiSparse::Surface(primitive));matrix->Identity();
        } else {
            auto axis=primitive.normal;vtkMath::Normalize(axis.data());
            std::array<double,3> u{},v{};vtkMath::Perpendiculars(axis.data(),u.data(),v.data(),0);
            for(int row=0;row<3;++row) {
                matrix->SetElement(row,0,u[row]);matrix->SetElement(row,1,axis[row]);
                matrix->SetElement(row,2,v[row]);matrix->SetElement(row,3,primitive.origin[row]);
            }
            m_cylinder->SetRadius(primitive.radius);m_cylinder->SetHeight(primitive.height);
            m_cylinder->SetResolution(64);m_cylinder->CappingOn();
            m_transformFilter->SetInputConnection(m_cylinder->GetOutputPort());
        }
        m_transform->SetMatrix(matrix);
        if(GetIsSlice()){
            // SetRegion/Empty may have disconnected this mapper from its
            // cutter. Restore the pipeline before returning to a simple ROI.
            m_mapper->SetInputConnection(m_cutter->GetOutputPort());
            if(m_clipSimpleSlice){
                if(!m_sliceClipPrimitive || !SameDefinition(RoiDefinition{{},{{RoiNodeKind::Primitive,*m_sliceClipPrimitive}}},RoiDefinition{{},{{RoiNodeKind::Primitive,primitive}}})){
                    bool clipped=false;vtkSmartPointer<vtkPolyData> surface;
                    // Reuse the same six affine source planes and closed cap
                    // construction as 3D. A cutter of this closed intersection
                    // retains the new domain edge as well as the original rim.
                    // 与 3D 精确 surface 使用同一 128 边分辨率。
                    (void)RoiSparse::ClipEdges(primitive,m_domain,&clipped,{}, {},false,&surface,128);
                    m_sliceClipSurface=clipped?surface:nullptr;m_sliceClipPrimitive=primitive;
                }
                if(m_sliceClipSurface)m_cutter->SetInputData(m_sliceClipSurface);
                else m_cutter->SetInputConnection(m_transformFilter->GetOutputPort());
            }else m_cutter->SetInputConnection(m_transformFilter->GetOutputPort());
        }
        m_actor->SetVisibility(isVisible);
        // 2D 切片同样尊重调用方显式颜色；只有未显式设色时才用草稿/未选中主题色。
        const auto colour=m_colour.value_or(isDraft?InteractionTheme::draft:InteractionTheme::unselected);
        m_actor->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
    }
    void SetPolygonPreview(const std::vector<std::array<int,2>>& vertices,std::optional<std::array<int,2>> cursor=std::nullopt)
    {
        vtkNew<vtkPoints> points;
        vtkNew<vtkCellArray> lines;
        for(const auto& vertex:vertices)points->InsertNextPoint(vertex[0],vertex[1],0.);
        if(cursor)points->InsertNextPoint((*cursor)[0],(*cursor)[1],0.);
        if(points->GetNumberOfPoints()>1){
            lines->InsertNextCell(static_cast<int>(points->GetNumberOfPoints()));
            for(vtkIdType i=0;i<points->GetNumberOfPoints();++i)lines->InsertCellPoint(i);
        }
        m_polygonData->SetPoints(points);
        m_polygonData->SetLines(lines);
        m_polygonActor->SetVisibility(points->GetNumberOfPoints()>1);
    }
    void SetHandles(const RoiPrimitive& primitive,bool visible,std::size_t active=SIZE_MAX)
    {
        if(!visible && !m_handlePrimitive)return;
        if(visible && m_handlePrimitive && m_activeHandle==active && SamePrimitive(*m_handlePrimitive,primitive))return;
        m_activeHandle=active;
        if(visible){
            m_handlePrimitive=primitive;
            m_handleControlPoints=GetControlPoints(primitive);
        }else{
            m_handlePrimitive.reset();
            m_handleControlPoints.clear();
        }
        UpdateHandles();
    }
    void UpdateHandles()
    {
        std::vector<RoiSliceControls::Handle> handles;
        if(m_handlePrimitive){
            if(GetIsSlice() && GetMatrixValid(m_modelToWorld)){
                const auto plane=GetSlicePlane();
                handles=RoiSliceControls::Get(*m_handlePrimitive,
                    RoiSliceControls::ToSource(m_modelToWorld,plane.origin,plane.normal),m_handleControlPoints);
            }else if(!GetIsSlice()){
                for(std::size_t i=0;i<m_handleControlPoints.size();++i)
                    handles.push_back({m_handleControlPoints[i],i,RoiSliceControls::Handle::Kind::Primitive,
                        RoiSliceControls::ControlTier(*m_handlePrimitive,i)});
            }
        }
        // 稠密轮廓抽样：保持既有每四分之一段只留一个点的显示策略。
        std::vector<RoiSliceControls::Handle> visible;
        visible.reserve(handles.size());
        for(std::size_t i=0;i<handles.size();++i){
            const auto& handle=handles[i];
            if(handles.size()>32 && handle.index!=m_activeHandle && i!=0 && i+1!=handles.size()
                && i*4/handles.size()==(i-1)*4/handles.size())continue;
            visible.push_back(handle);
        }
        m_handleActor->SetHandles(visible,m_activeHandle);
    }
    void SetColour(const std::array<double,3>& colour){
        m_colour=colour;
        m_actor->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
        m_regionActor->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
        m_frontActor->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
        const auto back=RoiEditingInternal::GetBackBoundaryColour(colour);
        m_backActor->GetProperty()->SetColor(back[0],back[1],back[2]);
        const auto xray=RoiEditingInternal::GetXrayColour(colour);
        m_xrayActor->GetProperty()->SetColor(xray[0],xray[1],xray[2]);
        m_shell->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
        m_shell->GetProperty()->SetAmbientColor(colour[0],colour[1],colour[2]);
        m_shell->GetProperty()->SetDiffuseColor(colour[0],colour[1],colour[2]);
        m_edgeActor->GetProperty()->SetColor(colour[0],colour[1],colour[2]);
        m_edgeXray->GetProperty()->SetColor(xray[0],xray[1],xray[2]);
        ApplyShellContourColour(colour);
    }
    void SetHighlightState(const RoiEditingInternal::HighlightState state){
        SetColour(RoiEditingInternal::GetHighlightColour(state));
    }
    void SetRegion(const RegionMesh& regions,const RoiReadSnapshot& read,bool isVisible,bool isDraft,const std::string& viewId){
        m_requestedVisible=isVisible;isVisible=isVisible && m_boundaryMode!=RoiBoundaryDisplay::Off;
        m_actor->SetVisibility(false);
        const bool slice=GetIsSlice();
        if(!slice && read){const auto bounds=read->GetBounds();if(bounds[0]>bounds[1] || bounds[2]>bounds[3] || bounds[4]>bounds[5]){m_regionData->Initialize();m_regionBlocks.reset();m_regions.reset();m_blockCount=0;std::vector<RoiSparse::Edge>().swap(m_sparseEdges);std::vector<RoiSparse::Edge>().swap(m_clippedEdges);m_sparsePrimitive.reset();m_sparseDirty=true;m_regionDisplay=false;ClearDisplayActors();SetRegionVisible(false);return;}}
        if(!slice && read && !m_hasValidity){const auto& nodes=read->GetDefinition().nodes;
            if(nodes.size()==1 && nodes[0].kind==RoiNodeKind::Primitive){const auto shape=nodes[0].primitive.shape;
                if(shape!=RoiShape::Brush && shape!=RoiShape::MaskReference && shape!=RoiShape::VoxelSet && shape!=RoiShape::Contour && shape!=RoiShape::ProjectedContour){SetPrimitive(nodes[0].primitive,isVisible,isDraft,read);return;}}}
        if(slice){
            m_regionDisplay=false;ClearDisplayActors();
            if(regions && regions->isComplete && regions->isEmpty){m_regionRead=read;m_sliceDirty=false;m_slicePlane=GetSlicePlane();m_mapper->SetInputData(vtkSmartPointer<vtkPolyData>::New());m_actor->SetVisibility(false);return;}
            if(m_regionRead!=read){m_regionRead=read;m_sliceDirty=true;}
            const auto found=regions?regions->slices.find(viewId):std::map<std::string,std::pair<RoiPlane,vtkSmartPointer<vtkPolyData>>>::const_iterator{};
            const auto plane=GetSlicePlane();
            if(regions && found!=regions->slices.end() && found->second.first.origin==plane.origin && found->second.first.normal==plane.normal){m_mapper->SetInputData(found->second.second);m_slicePlane=plane;m_sliceDirty=false;}
            m_actor->SetVisibility(isVisible && !m_sliceDirty);const auto colour=m_colour.value_or((isDraft?InteractionTheme::draft:InteractionTheme::unselected));m_actor->GetProperty()->SetColor(colour[0],colour[1],colour[2]);return;
        }
        // 亿级体素的 1 体素边线仍作为业务/测试缓存发布，但不再进入任何可见 actor。
        const auto blocks=regions?regions->blocks:nullptr;
        const bool prefix=m_regionBlocks && blocks && m_blockCount<=blocks->size() && m_blockCount<=m_regionBlocks->size()
            && std::equal(m_regionBlocks->begin(),m_regionBlocks->begin()+m_blockCount,blocks->begin());
        if(!prefix){m_regionData->Initialize();m_blockCount=0;}
        m_regionBlocks=blocks;
        if(blocks)for(;m_blockCount<blocks->size();++m_blockCount){
            if(m_blockCount>=std::numeric_limits<unsigned>::max())throw RoiError::TooLarge;
            const auto mesh=(*blocks)[m_blockCount];
            if(!mesh->GetCellData()->GetArray("RoiSparseNormals"))throw RoiError::Unavailable;
            m_regionData->SetBlock(static_cast<unsigned>(m_blockCount),mesh);
        }
        const auto geometry=regions?regions->projection:nullptr;
        const bool hasProjection=geometry && (geometry->displaySurface
            || (geometry->surface && geometry->surface->GetNumberOfPolys()));
        m_regions=regions;m_regionActor->snapshot=regions;m_regionActor->SetVisibility(false);
        m_sparsePrimitive.reset();std::vector<RoiSparse::Edge>().swap(m_sparseEdges);std::vector<RoiSparse::Edge>().swap(m_clippedEdges);
        m_sparseDirty=true;m_appendFrom.reset();m_regionDisplay=true;m_sparseVisible=false;
        SetColour(m_colour.value_or(isDraft?InteractionTheme::draft:InteractionTheme::unselected));
        if(hasProjection)UpdateDisplayActors();else ClearDisplayActors();
    }
    void SetRegionVisible(bool visible){m_requestedVisible=visible;visible=visible && m_boundaryMode!=RoiBoundaryDisplay::Off;
        if(GetIsSlice()){m_actor->SetVisibility(visible && (!m_regionRead || !m_sliceDirty));m_regionActor->SetVisibility(false);return;}
        m_sparseVisible=visible && !m_regionDisplay;
        if(m_regionDisplay){m_frontActor->SetVisibility(false);m_backActor->SetVisibility(false);UpdateDisplayActors();return;}
        m_frontActor->SetVisibility(visible);m_backActor->SetVisibility(visible);}
    // Source-coordinate true slice meshes are shared with the 2D views. The
    // existing overlay transform applies the destination 3D matrix once.
    bool SetSelectedSections(const RegionMesh& regions,const RoiReadSnapshot& read,
        const std::array<std::optional<RoiSectionPlane>,3>& planes,bool visible){
        if(GetIsSlice())return false;bool changed=false;
        const bool current=visible && m_boundaryMode!=RoiBoundaryDisplay::Off && regions && regions==m_regions && regions->projection && regions->projection->read==read && GetSparseError()==RoiError::None;
        for(std::size_t i=0;i<m_sectionActors.size();++i){
            vtkPolyData* mesh=nullptr;
            if(current && planes[i]){const auto found=regions->slices.find(planes[i]->viewId);
                if(found!=regions->slices.end() && found->second.first.origin==planes[i]->plane.origin && found->second.first.normal==planes[i]->plane.normal && found->second.second->GetNumberOfLines())mesh=found->second.second;}
            auto& actor=m_sectionActors[i];const bool show=mesh!=nullptr;
            if(m_sectionMappers[i]->GetInput()!=mesh){m_sectionMappers[i]->SetInputData(mesh);changed=true;}
            if(bool(actor->GetVisibility())!=show){actor->SetVisibility(show);changed=true;}
            actor->snapshot=show?std::weak_ptr<const void>(regions):std::weak_ptr<const void>{};
            actor->currentPlane=show?planes[i]->current:std::weak_ptr<const RoiPlane>{};if(show)actor->expectedPlane=planes[i]->plane;
        }return changed;
    }
    std::weak_ptr<const RoiPlane> GetSlicePlaneVersion()const{return m_currentSlicePlane;}
    int GetSliceSlot()const noexcept{return m_role==HostRenderViewRole::TopDownSlice?2:m_role==HostRenderViewRole::FrontBackSlice?1:m_role==HostRenderViewRole::LeftRightSlice?0:-1;}
    bool GetSliceDirty()const noexcept{return m_sliceDirty;}
    bool GetIsSlice()const noexcept{return m_role==HostRenderViewRole::TopDownSlice || m_role==HostRenderViewRole::FrontBackSlice || m_role==HostRenderViewRole::LeftRightSlice;}
    bool GetNeedsRegion3D(const RoiReadSnapshot& read)const noexcept{
        if(GetIsSlice())return false;if(!read || m_hasValidity)return true;const auto& nodes=read->GetDefinition().nodes;
        if(nodes.size()!=1 || nodes[0].kind!=RoiNodeKind::Primitive)return true;const auto shape=nodes[0].primitive.shape;
        return shape==RoiShape::Brush || shape==RoiShape::MaskReference || shape==RoiShape::VoxelSet || shape==RoiShape::Contour || shape==RoiShape::ProjectedContour;
    }
    bool GetHasValidity()const noexcept{return m_hasValidity;}
    bool GetReadEmpty(const RoiReadSnapshot& read)const{if(!read)return false;if(m_domain.extent[0]==m_domain.extent[1] && m_domain.extent[2]==m_domain.extent[3] && m_domain.extent[4]==m_domain.extent[5]){const auto query=read->GetQuery();if(query.error!=RoiError::None)throw query.error;if(!query.query)throw RoiError::Unavailable;return !query.query->GetContains(RoiSparse::Map(m_domain.indexToSource,{m_domain.extent[0],m_domain.extent[2],m_domain.extent[4]}));}const auto& nodes=read->GetDefinition().nodes;return nodes.size()==1 && nodes[0].kind==RoiNodeKind::Primitive && nodes[0].primitive.shape==RoiShape::HalfSpace && RoiSparse::HalfSpaceEmpty(nodes[0].primitive,m_domain);}
    RoiError GetSparseError()const noexcept{return m_sparseError;}
    // 真三维壳体随 Region 快照一次性安装；不再有逐相机投影位图等待。
    bool GetProjectionPending()const noexcept{return false;}
    bool GetProjectionNeedsRender()const noexcept{return false;}
    static vtkSmartPointer<vtkPolyData> BuildSlice(const RoiReadSnapshot& read,const DataSnapshot& source,const RoiPlane& slicePlane,const std::shared_ptr<std::atomic<bool>>& cancel){
        const auto image=source?std::dynamic_pointer_cast<const ImageGrid3DPayload>(source->payload):nullptr;if(!image)throw RoiError::UnsupportedRoi;
        const auto prepared=read->GetQuery();if(prepared.error!=RoiError::None || !prepared.query)throw prepared.error;const auto& query=prepared.query;const auto& grid=image->GetGeometry();
        const auto point=[&](const std::array<double,3>& i){auto p=grid.origin;for(int r=0;r<3;++r)for(int a=0;a<3;++a)p[r]+=grid.direction[r*3+a]*grid.spacing[a]*i[a];return p;};
        std::array<double,3> coefficient{};double constant=0;
        for(int r=0;r<3;++r){constant+=slicePlane.normal[r]*(grid.origin[r]-slicePlane.origin[r]);for(int a=0;a<3;++a)coefficient[a]+=slicePlane.normal[r]*grid.direction[r*3+a]*grid.spacing[a];}
        int axis=0;for(int a=1;a<3;++a)if(std::abs(coefficient[a])>std::abs(coefficient[axis]))axis=a;
        if(!std::isfinite(constant) || !std::all_of(coefficient.begin(),coefficient.end(),[](double value){return std::isfinite(value);}))throw RoiError::InvalidGeometry;
        if(coefficient[axis]==0)throw std::runtime_error("Invalid ROI slice plane.");const int u=(axis+1)%3,v=(axis+2)%3;
        const double halo=.5*(std::abs(coefficient[0])+std::abs(coefficient[1])+std::abs(coefficient[2]))/std::abs(coefficient[axis]);
        vtkNew<vtkPoints> points;points->SetDataTypeToDouble();vtkNew<vtkCellArray> lines;
        // 严格按 ROI read 包围盒映射到索引包围盒，避免整卷空扫。
        std::array<int,6> indexBounds=grid.extent;
        {
            const auto bounds=read->GetBounds();
            if(bounds[0]>bounds[1] || bounds[2]>bounds[3] || bounds[4]>bounds[5]){auto empty=vtkSmartPointer<vtkPolyData>::New();empty->SetPoints(points);empty->SetLines(lines);return empty;}
            vtkNew<vtkMatrix4x4> inverse;
            for(int r=0;r<3;++r){for(int a=0;a<3;++a)inverse->SetElement(r,a,grid.direction[r*3+a]*grid.spacing[a]);inverse->SetElement(r,3,grid.origin[r]);}
            inverse->Invert();
            std::array<double,6> indexed{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
            for(int corner=0;corner<8;++corner){const double input[4]{bounds[(corner&1)?1:0],bounds[(corner&2)?3:2],bounds[(corner&4)?5:4],1};double out[4]{};inverse->MultiplyPoint(input,out);
                for(int a=0;a<3;++a){const double value=out[a]/out[3];if(!std::isfinite(value))throw RoiError::InvalidGeometry;indexed[a*2]=std::min(indexed[a*2],value);indexed[a*2+1]=std::max(indexed[a*2+1],value);}}
            // 向外留 1 体素安全裕量，浮点逆变换误差不得切丢最外圈有效体素。
            for(int a=0;a<3;++a){const double low=std::max(double(grid.extent[a*2]),std::floor(indexed[a*2])-1.0),high=std::min(double(grid.extent[a*2+1]),std::ceil(indexed[a*2+1])+1.0);
                if(low>high){auto empty=vtkSmartPointer<vtkPolyData>::New();empty->SetPoints(points);empty->SetLines(lines);return empty;}
                indexBounds[a*2]=static_cast<int>(low);indexBounds[a*2+1]=static_cast<int>(high);}
        }
        // 直接读取平面相交的体素层；不先生成整个三维边界。
        for(std::int64_t y=indexBounds[u*2];y<=indexBounds[u*2+1];++y)for(std::int64_t z=indexBounds[v*2];z<=indexBounds[v*2+1];++z){
            if(cancel->load())throw RoiError::Cancelled;
            const double center=-(constant+coefficient[u]*y+coefficient[v]*z)/coefficient[axis];
            const double low=std::max({double(grid.extent[axis*2]),double(indexBounds[axis*2]),std::ceil(center-halo)});
            const double high=std::min({double(grid.extent[axis*2+1]),double(indexBounds[axis*2+1]),std::floor(center+halo)});
            if(low>high)continue;
            for(std::int64_t x=static_cast<std::int64_t>(low);x<=high;++x){std::array<double,3> index{};index[axis]=double(x);index[u]=double(y);index[v]=double(z);if(!query->GetContains(point(index)))continue;
                for(int faceAxis=0;faceAxis<3;++faceAxis)for(int side=0;side<2;++side){auto neighbour=index;neighbour[faceAxis]+=side?1:-1;if(query->GetContains(point(neighbour)))continue;
                    std::array<std::array<double,3>,4> corners;const int a=(faceAxis+1)%3,b=(faceAxis+2)%3;
                    for(int k=0;k<4;++k){auto i=index;i[faceAxis]+=side?.5:-.5;i[a]+=(k==1 || k==2)?.5:-.5;i[b]+=k>=2?.5:-.5;for(int n=0;n<3;++n)i[n]=std::clamp(i[n],double(grid.extent[n*2]),double(grid.extent[n*2+1]));corners[k]=i;}
                    std::vector<std::array<double,3>> intersections;
                    const auto distance=[&](const auto& i){return constant+coefficient[0]*i[0]+coefficient[1]*i[1]+coefficient[2]*i[2];};
                    for(int k=0;k<4;++k){const auto& first=corners[k];const auto& second=corners[(k+1)%4];const double d=distance(first),e=distance(second);if(d==0)intersections.push_back(first);if((d<0 && e>0)||(d>0 && e<0)){auto i=first;for(int n=0;n<3;++n)i[n]+=d/(d-e)*(second[n]-first[n]);intersections.push_back(i);}}
                    if(intersections.size()>=2){vtkIdType ids[2];for(int k=0;k<2;++k){const auto p=point(intersections[k]);ids[k]=points->InsertNextPoint(p.data());}lines->InsertNextCell(2,ids);}
                }
            }
        }
        auto mesh=vtkSmartPointer<vtkPolyData>::New();mesh->SetPoints(points);mesh->SetLines(lines);return mesh;
    }
private:
    // 渲染回调内只切可见性，不在遍历中改 mapper 输入。
    void HideDisplayActors()noexcept{m_shell->SetVisibility(0);m_shellContour->SetVisibility(0);m_edgeActor->SetVisibility(0);m_edgeXray->SetVisibility(0);}
    void FailSparse(RoiError error)noexcept{const bool notify=m_sparseError!=error;m_sparseError=error;m_sparseDirty=true;m_appendFrom.reset();
        try{HideDisplayActors();m_frontActor->SetVisibility(false);m_backActor->SetVisibility(false);if(notify && m_errorNotifier)m_errorNotifier();}catch(...) {}}
    void RemoveCameraObserver()noexcept{if(m_renderer && m_cameraObserver)m_renderer->RemoveObserver(m_cameraObserver);m_cameraObserver=0;}
    // 帧内保活：壳体/边线/剖面绘制期间把 Region 快照（含显示读取租约）钉到真实 GPU 帧完成。
    bool PinFrame(std::shared_ptr<const void> use) noexcept
    {
        if(!use){FailSparse(RoiError::Unavailable);return false;}
        if(!m_frames){FailSparse(RoiError::Unavailable);return false;}
        try{
            const std::weak_ptr<RoiOverlay> weak=weak_from_this();
            if(!m_frames->QueueCompletion([weak,use=std::move(use)](RenderInternal::FrameOutcome outcome){
                    if(!outcome.isSucceeded || !outcome.frameId){
                        if(const auto self=weak.lock())self->FailSparse(RoiError::Unavailable);
                    }
                }))return false;
            return true;
        }catch(RoiError error){FailSparse(error);}catch(...){FailSparse(RoiError::Unavailable);}
        return false;
    }
    void ClearDisplayActors(){
        m_shell->SetVisibility(0);m_shellContour->SetVisibility(0);m_edgeActor->SetVisibility(0);m_edgeXray->SetVisibility(0);
        m_shell->snapshot.reset();m_shellContour->snapshot.reset();m_edgeActor->snapshot.reset();m_regionActor->snapshot.reset();
        if(m_shellMapper->GetInput())m_shellMapper->SetInputData(nullptr);
        if(m_shellContourMapper->GetInput())m_shellContourMapper->SetInputData(nullptr);
        if(m_edgeMapper->GetInput())m_edgeMapper->SetInputData(nullptr);
    }
    // 轮廓通道颜色：Default 用柔和 xray 色（遮挡透视），AllOnTop 用饱和原色。
    void ApplyShellContourColour(const std::array<double,3>& colour){
        m_contourColour=colour;
        const auto shown=m_boundaryMode==RoiBoundaryDisplay::AllOnTop?colour:RoiEditingInternal::GetXrayColour(colour);
        m_shellContour->GetProperty()->SetColor(shown[0],shown[1],shown[2]);
        m_shellContour->GetProperty()->SetAmbientColor(shown[0],shown[1],shown[2]);
        m_shellContour->GetProperty()->SetDiffuseColor(0.0,0.0,0.0);
    }
    // 真三维显示目标：优先使用后台平滑等值面；没有体素实体时退回已有精确闭合面。
    void UpdateDisplayActors(){
        if(GetIsSlice()){ClearDisplayActors();return;}
        const auto geometry=m_regions?m_regions->projection:nullptr;
        vtkPolyData* surface=nullptr;vtkPolyData* edges=nullptr;
        if(geometry && !geometry->isEmpty){
            if(geometry->displaySurface && geometry->displaySurface->GetNumberOfPolys())surface=geometry->displaySurface;
            else if(geometry->surface && geometry->surface->GetNumberOfPolys()
                && geometry->surface->GetPointData()->GetNormals())surface=geometry->surface;
            if(geometry->displayEdges && geometry->displayEdges->GetNumberOfLines())edges=geometry->displayEdges;
        }
        if(m_shellMapper->GetInput()!=surface)m_shellMapper->SetInputData(surface);
        // 与壳体指向同一个 vtkPolyData 实例：不重复网格生成，也不拷贝 CPU 几何。
        if(m_shellContourMapper->GetInput()!=surface)m_shellContourMapper->SetInputData(surface);
        if(m_edgeMapper->GetInput()!=edges)m_edgeMapper->SetInputData(edges);
        m_shell->snapshot=m_regions?std::weak_ptr<const void>(m_regions):std::weak_ptr<const void>{};
        m_shellContour->snapshot=m_shell->snapshot;
        m_edgeActor->snapshot=m_regions?std::weak_ptr<const void>(m_regions):std::weak_ptr<const void>{};
        m_shell->allOnTop=m_boundaryMode==RoiBoundaryDisplay::AllOnTop;
        m_shellContour->allOnTop=m_shell->allOnTop;
        m_edgeActor->allOnTop=m_boundaryMode==RoiBoundaryDisplay::AllOnTop;
        m_edgeXray->enabled=m_boundaryMode==RoiBoundaryDisplay::Default;
        const bool requested=m_requestedVisible && m_boundaryMode!=RoiBoundaryDisplay::Off;
        m_shell->SetVisibility(requested && surface?1:0);
        m_shellContour->SetVisibility(requested && surface?1:0);
        m_edgeActor->SetVisibility(requested && edges?1:0);
        m_edgeXray->SetVisibility(requested && edges?1:0);
        const bool recovered=m_sparseError!=RoiError::None;m_sparseError=RoiError::None;
        if(recovered && m_errorNotifier)m_errorNotifier();
    }
    void UpdateSparse(){
        if(GetIsSlice() || !m_renderer)return;
        if(m_regionDisplay){
            if(!GetMatrixValid(m_modelToWorld))throw RoiError::InvalidGeometry;
            m_frontActor->SetVisibility(false);m_backActor->SetVisibility(false);m_actor->SetVisibility(false);
            m_regionActor->SetVisibility(false);
            UpdateDisplayActors();
            const bool recovered=m_sparseError!=RoiError::None;m_sparseError=RoiError::None;
            if(recovered && m_errorNotifier)m_errorNotifier();
            return;
        }
        if(m_regions && m_regions->projection && m_regions->projection->surface && m_regions->projection->surface->GetNumberOfPolys()){
            if(!GetMatrixValid(m_modelToWorld))throw RoiError::InvalidGeometry;
            m_frontActor->SetVisibility(false);m_backActor->SetVisibility(false);
            m_regionActor->SetVisibility(false);
            const bool recovered=m_sparseError!=RoiError::None;m_sparseError=RoiError::None;if(recovered && m_errorNotifier)m_errorNotifier();return;
        }
        auto* camera=m_renderer->GetActiveCamera();if(!camera)return;
        if(!m_sparseDirty && m_camera.GetPointer()==camera && m_cameraTime==camera->GetMTime()){m_frontActor->SetVisibility(m_sparseVisible);m_backActor->SetVisibility(m_sparseVisible);return;}
        if(!GetMatrixValid(m_modelToWorld) || !std::all_of(camera->GetPosition(),camera->GetPosition()+3,[](double value){return std::isfinite(value);})
            || !std::all_of(camera->GetDirectionOfProjection(),camera->GetDirectionOfProjection()+3,[](double value){return std::isfinite(value);}))throw RoiError::InvalidGeometry;
        const auto started=std::chrono::steady_clock::now();
        const auto inverse=RoiSparse::Inverse(m_modelToWorld);RoiSparse::Camera view;
        view.eye=RoiSparse::Map(inverse,{camera->GetPosition()[0],camera->GetPosition()[1],camera->GetPosition()[2]});
        view.direction=RoiSparse::Map(inverse,{camera->GetDirectionOfProjection()[0],camera->GetDirectionOfProjection()[1],camera->GetDirectionOfProjection()[2]},0);view.parallel=camera->GetParallelProjection()!=0;
        const bool append=m_appendFrom && !m_sparsePrimitive && m_camera.GetPointer()==camera && m_cameraTime==camera->GetMTime() && m_frontLines->GetPoints() && m_backLines->GetPoints();
        const bool primitiveAnalytic=m_sparsePrimitive && !m_primitiveClipped && m_sparsePrimitive->shape!=RoiShape::Cone && m_sparsePrimitive->shape!=RoiShape::RoundedRectangle;
        auto lines=primitiveAnalytic?RoiSparse::Primitive(*m_sparsePrimitive,m_domain,view):RoiSparse::SelectEdges(m_sparsePrimitive?m_clippedEdges:m_sparseEdges,view,append?*m_appendFrom:0);
        vtkSmartPointer<vtkPoints> front=append?vtkSmartPointer<vtkPoints>(m_frontLines->GetPoints()):vtkSmartPointer<vtkPoints>::New(),back=append?vtkSmartPointer<vtkPoints>(m_backLines->GetPoints()):vtkSmartPointer<vtkPoints>::New();front->SetDataTypeToDouble();back->SetDataTypeToDouble();
        vtkSmartPointer<vtkCellArray> fc=append?vtkSmartPointer<vtkCellArray>(m_frontLines->GetLines()):vtkSmartPointer<vtkCellArray>::New(),bc=append?vtkSmartPointer<vtkCellArray>(m_backLines->GetLines()):vtkSmartPointer<vtkCellArray>::New();
        vtkNew<vtkCellArray> vertices;
        for(const auto& line:lines){if(line.point){const auto id=front->InsertNextPoint(line.a.data());vertices->InsertNextCell(1,&id);continue;}auto* points=line.rear?back.GetPointer():front.GetPointer();auto* cells=line.rear?bc.GetPointer():fc.GetPointer();vtkIdType ids[]{points->InsertNextPoint(line.a.data()),points->InsertNextPoint(line.b.data())};cells->InsertNextCell(2,ids);}
        front->Modified();back->Modified();fc->Modified();bc->Modified();
        m_frontLines->SetPoints(front);m_frontLines->SetLines(fc);m_backLines->SetPoints(back);m_backLines->SetLines(bc);
        m_frontLines->SetVerts(vertices);
        // 透视遍几何是所有边线/点的并集；GL_GREATER 只保留被场景遮挡的片元，
        // 可见段由实线 actor 负责，因此不会重复描线。
        {
            vtkNew<vtkPoints> xrayPoints;xrayPoints->SetDataTypeToDouble();
            vtkNew<vtkCellArray> xrayLines,xrayVerts;
            const auto append=[&](vtkPolyData* data,bool isVerts){
                vtkCellArray* source=isVerts?data->GetVerts():data->GetLines();
                vtkCellArray* target=isVerts?xrayVerts.GetPointer():xrayLines.GetPointer();
                source->InitTraversal();vtkIdType count=0;const vtkIdType* ids=nullptr;
                while(source->GetNextCell(count,ids)){
                    std::vector<vtkIdType> next(static_cast<std::size_t>(count));
                    for(vtkIdType i=0;i<count;++i){double point[3];data->GetPoint(ids[i],point);next[static_cast<std::size_t>(i)]=xrayPoints->InsertNextPoint(point);}
                    target->InsertNextCell(count,next.data());
                }
            };
            append(m_frontLines.GetPointer(),false);append(m_backLines.GetPointer(),false);append(m_frontLines.GetPointer(),true);
            m_xrayLines->SetPoints(xrayPoints);m_xrayLines->SetLines(xrayLines);m_xrayLines->SetVerts(xrayVerts);m_xrayLines->Modified();
        }
        vtkNew<vtkDoubleArray> stats;stats->SetName("RoiSparseStats");stats->SetNumberOfComponents(4);
        const double tuple[]{double(m_sparsePrimitive?(primitiveAnalytic?lines.size():m_clippedEdges.size()):m_sparseEdges.size()),double(fc->GetNumberOfCells()+bc->GetNumberOfCells()+vertices->GetNumberOfCells()),std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count(),double(++m_sparseBuilds)};stats->InsertNextTuple(tuple);m_frontLines->GetFieldData()->AddArray(stats);
        m_frontActor->SetVisibility(m_sparseVisible);m_backActor->SetVisibility(m_sparseVisible);
        const bool recovered=m_sparseError!=RoiError::None;m_camera=camera;m_cameraTime=camera->GetMTime();m_sparseDirty=false;m_appendFrom.reset();m_sparseError=RoiError::None;if(recovered && m_errorNotifier)m_errorNotifier();
    }
    RoiSparse::Domain m_domain;
    std::shared_ptr<RenderFrameLifetime> m_frames;
    bool m_regionDisplay=false;
    vtkSmartPointer<RoiShellActor> m_shell=vtkSmartPointer<RoiShellActor>::New();
    vtkSmartPointer<vtkPolyDataMapper> m_shellMapper=vtkSmartPointer<vtkPolyDataMapper>::New();
    vtkSmartPointer<RoiShellContourActor> m_shellContour=vtkSmartPointer<RoiShellContourActor>::New();
    vtkSmartPointer<vtkPolyDataMapper> m_shellContourMapper=vtkSmartPointer<vtkPolyDataMapper>::New();
    std::array<double,3> m_contourColour=InteractionTheme::unselected;
    vtkSmartPointer<vtkPolyDataMapper> m_edgeMapper=vtkSmartPointer<vtkPolyDataMapper>::New();
    vtkSmartPointer<RoiBoundaryActor> m_edgeActor=vtkSmartPointer<RoiBoundaryActor>::New();
    vtkSmartPointer<RoiXrayActor> m_edgeXray=vtkSmartPointer<RoiXrayActor>::New();
    std::array<vtkSmartPointer<RoiSectionActor>,3> m_sectionActors;
    std::array<vtkSmartPointer<vtkPolyDataMapper>,3> m_sectionMappers;
    std::optional<RoiPrimitive> m_sparsePrimitive;
    std::vector<RoiSparse::Edge> m_sparseEdges;
    std::vector<RoiSparse::Edge> m_clippedEdges;
    std::array<double,16> m_modelToWorld=roiIdentityMatrix;
    vtkWeakPointer<vtkRenderer> m_renderer;vtkWeakPointer<vtkCamera> m_camera;
    vtkMTimeType m_cameraTime=0;unsigned long m_cameraObserver=0;std::uint64_t m_sparseBuilds=0;
    RoiBoundaryDisplay m_boundaryMode=RoiBoundaryDisplay::Default;bool m_requestedVisible=false;
    bool m_sparseDirty=true,m_sparseVisible=false,m_hasValidity=false,m_primitiveClipped=false;RoiError m_sparseError=RoiError::None;
    std::function<void()> m_errorNotifier;
    std::optional<std::size_t> m_appendFrom;
    vtkSmartPointer<vtkCallbackCommand> m_cameraCallback=vtkSmartPointer<vtkCallbackCommand>::New();
    vtkSmartPointer<vtkPolyData> m_frontLines=vtkSmartPointer<vtkPolyData>::New(),m_backLines=vtkSmartPointer<vtkPolyData>::New();
    vtkSmartPointer<vtkPolyDataMapper> m_frontMapper=vtkSmartPointer<vtkPolyDataMapper>::New(),m_backMapper=vtkSmartPointer<vtkPolyDataMapper>::New();
    vtkSmartPointer<RoiBoundaryActor> m_frontActor=vtkSmartPointer<RoiBoundaryActor>::New(),m_backActor=vtkSmartPointer<RoiBoundaryActor>::New();
    HostRenderViewRole m_role=HostRenderViewRole::Primary3D;
    std::optional<std::array<double,3>> m_colour;
    RegionMesh m_regions;
    std::shared_ptr<std::vector<vtkSmartPointer<vtkPolyData>>> m_regionBlocks;
    std::size_t m_blockCount=0;
    vtkSmartPointer<vtkMultiBlockDataSet> m_regionData=vtkSmartPointer<vtkMultiBlockDataSet>::New();
    vtkSmartPointer<vtkCompositePolyDataMapper> m_regionMapper=vtkSmartPointer<vtkCompositePolyDataMapper>::New();
    vtkSmartPointer<RoiFeedbackActor> m_regionActor=vtkSmartPointer<RoiFeedbackActor>::New();
    RoiReadSnapshot m_regionRead;RoiPlane m_slicePlane;bool m_sliceDirty=false;
    std::shared_ptr<RoiPlane> m_currentSlicePlane=std::make_shared<RoiPlane>();
    vtkSmartPointer<vtkPolyData> m_polygonData=vtkSmartPointer<vtkPolyData>::New();
    vtkSmartPointer<vtkPolyDataMapper2D> m_polygonMapper=vtkSmartPointer<vtkPolyDataMapper2D>::New();
    vtkSmartPointer<vtkActor2D> m_polygonActor=vtkSmartPointer<vtkActor2D>::New();
    std::optional<RoiPrimitive> m_handlePrimitive;
    std::vector<RoiSparse::Point> m_handleControlPoints;
    std::size_t m_activeHandle=SIZE_MAX;
    vtkSmartPointer<RoiSliceHandleActor> m_handleActor=vtkSmartPointer<RoiSliceHandleActor>::New();
    vtkSmartPointer<vtkCubeSource> m_cube=vtkSmartPointer<vtkCubeSource>::New();
    vtkSmartPointer<vtkSphereSource> m_sphere=vtkSmartPointer<vtkSphereSource>::New();
    vtkSmartPointer<vtkCylinderSource> m_cylinder=vtkSmartPointer<vtkCylinderSource>::New();
    vtkSmartPointer<vtkTransform> m_transform=vtkSmartPointer<vtkTransform>::New();
    vtkSmartPointer<vtkTransformPolyDataFilter> m_transformFilter=vtkSmartPointer<vtkTransformPolyDataFilter>::New();
    vtkSmartPointer<vtkPlane> m_plane=vtkSmartPointer<vtkPlane>::New();
    std::array<double,3> m_normal{0,0,1};
    vtkSmartPointer<vtkCutter> m_cutter=vtkSmartPointer<vtkCutter>::New();
    bool m_clipSimpleSlice=false;
    std::optional<RoiPrimitive> m_sliceClipPrimitive;
    vtkSmartPointer<vtkPolyData> m_sliceClipSurface;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper=vtkSmartPointer<vtkPolyDataMapper>::New();
    vtkSmartPointer<RoiBoundaryActor> m_actor=vtkSmartPointer<RoiBoundaryActor>::New();
    vtkSmartPointer<vtkPolyData> m_xrayLines=vtkSmartPointer<vtkPolyData>::New();
    vtkSmartPointer<vtkPolyDataMapper> m_xrayMapper=vtkSmartPointer<vtkPolyDataMapper>::New();
    vtkSmartPointer<RoiXrayActor> m_xrayActor=vtkSmartPointer<RoiXrayActor>::New();
};
}

class RoiEditingHostFeature::Impl final {
public:
    explicit Impl(RoiEditingConfig config):m_config(std::move(config)) {}
    ~Impl()
    {
        // 析构的最后防线不依赖 owner 线程；先唤醒生产者，再等待其退出。
        // widget/overlay 的正常解绑仍必须由 owner 线程 DetachHost 完成。
        ++m_serial;m_capMailbox->active=false;m_capMailbox->pending.clear();m_projectionWake->SetHost({});
        if (m_cancel) m_cancel->store(true);
        CancelDisplay();
        if (m_future.valid()) m_future.wait();
        if (m_displayFuture.valid()) m_displayFuture.wait();
        if (m_worker.joinable()) m_worker.join();
        if (ClearDraft()) {
            (void)StopWork();
            ClearCommitted();
        }
    }
    static void NotifyOwner(const std::weak_ptr<FeatureHostControl>& host) noexcept
    {
        try {
            if (const auto owner=host.lock()) (void)owner->SendWorkAvailable();
        } catch (...) {}
    }
    struct Binding final {
        std::shared_ptr<OverlayService> service;
        std::shared_ptr<FeatureViewService> view;
        std::shared_ptr<RoiOverlay> overlay;
        std::string viewId;
    };
    struct ControlBinding final {
        std::string viewId;
        std::shared_ptr<FeatureViewService> view;
        std::unique_ptr<RoiControlPointWidget> widget;
    };
    struct Shown final {DataRevisionRef source;RoiReadSnapshot read;std::vector<Binding> bindings;RegionMesh mesh;RoiPresentationSettings presentation;bool hasCustomPresentation=false;bool isVisible=true;RoiError displayError=RoiError::None;};
    static std::array<double,3> GetObjectColour(const DataRevisionRef& ref)
    {
        std::uint64_t hash=1469598103934665603ULL;
        for(const auto byte:ref.entityId.bytes){hash^=byte;hash*=1099511628211ULL;}
        const double angle=double(hash%1048576)/1048576*6.283185307179586;
        return {.55+.4*std::cos(angle),.55+.4*std::cos(angle+2.094395102393195),.55+.4*std::cos(angle+4.188790204786391)};
    }
    // SetPresentation/SetCommittedCurrent 的既有 binding 刷新必须与新建 binding 使用同一规则。
    void ApplyPresentation(RoiOverlay& overlay,const DataRevisionRef& ref,const Shown& shown)const
    {
        if(shown.hasCustomPresentation && shown.presentation.hasExplicitColour)overlay.SetColour(shown.presentation.colour);
        else if(shown.presentation.isColourByObject)overlay.SetColour(GetObjectColour(ref));
        else overlay.SetHighlightState(m_highlightedRoi && *m_highlightedRoi==ref
            ?RoiEditingInternal::HighlightState::Selected:RoiEditingInternal::HighlightState::Unselected);
    }
    RoiError ShowRoi(const DataRevisionRef& ref,bool visible)
    {
        const auto graph=m_data->GetDataGraph();const auto data=m_data->GetData(graph,ref);
        const auto* geometry=data ? dynamic_cast<const RoiGeometryPayload*>(data->payload.get()):nullptr;
        if (!geometry) return RoiError::MissingInput;
        const auto resolved=m_data->GetRoi(graph,ref,geometry->GetDefinition().source);if (!resolved.roi) return resolved.error;
        for (auto it=m_shown.begin();it!=m_shown.end();) {
            if (it->first.entityId==ref.entityId && it->first!=ref) {for (auto& b:it->second.bindings) b.service->RemoveOverlay(b.overlay);it=m_shown.erase(it);}else ++it;
        }
        auto& shown=m_shown[ref];shown.read=resolved.roi;shown.source=resolved.roi->GetSource();shown.isVisible=visible;shown.hasCustomPresentation=false;
        if(const auto descriptor=GetDraftDescriptor(graph,ref)){shown.presentation=descriptor->metadata.presentation.value_or(RoiPresentationSettings{});shown.hasCustomPresentation=descriptor->metadata.presentation.has_value();}
        m_volumeDirty=true;
        if (visible && GetSourceVisible(shown.source)) {
            const auto& definition=shown.read->GetDefinition();const auto& p=definition.nodes.front().primitive;
            const auto source=m_data->GetData(graph,shown.source);const auto* image=source?dynamic_cast<const ImageGrid3DPayload*>(source->payload.get()):nullptr;
            const auto bounds=shown.read->GetBounds();
            // 空正式 ROI 没有三维可构建：标记 has3D，避免 GetState 把它误判为缺失壳体而卡 Updating。
            if(bounds[0]>bounds[1] || bounds[2]>bounds[3] || bounds[4]>bounds[5]){auto empty=std::make_shared<RegionProduct>();empty->isEmpty=true;empty->isComplete=true;empty->has3D=true;shown.mesh=std::move(empty);}
            const bool simple=definition.nodes.size()==1 && definition.nodes.front().kind==RoiNodeKind::Primitive
                && (p.shape==RoiShape::Box || p.shape==RoiShape::Sphere || p.shape==RoiShape::Cylinder || p.shape==RoiShape::Ellipsoid || p.shape==RoiShape::Cone || p.shape==RoiShape::RoundedRectangle || p.shape==RoiShape::EllipticCylinder)
                && (!image || !image->GetValidityMask());
            if(!simple && !shown.mesh)shown.mesh=std::make_shared<const RegionProduct>();
            for (const auto& view:m_views->GetViews(m_config.targetViews)) {
                auto port=m_views->GetFeaturePort(view.id);auto overlays=m_views->GetOverlayPort(view.id);
                const auto stamp=port ? port->GetRenderInputStamp():std::nullopt;if (!overlays || !stamp || stamp->dataRevision!=shown.read->GetSource()) continue;
                const auto existing=std::find_if(shown.bindings.begin(),shown.bindings.end(),[&](const auto& b){return b.view==port;});
                if(existing!=shown.bindings.end()){existing->overlay->SetBoundaryMode(shown.presentation.boundary);ApplyPresentation(*existing->overlay,ref,shown);(void)port->SetRenderNeeded();if(!simple && shown.mesh){existing->overlay->SetRegion(shown.mesh,shown.read,true,false,view.id);(void)port->SetRenderNeeded();}continue;}
                auto overlay=std::make_shared<RoiOverlay>(view.role);
                // 同一视图上的叠加层共享游标平面：新层先沿用已挂载 ROI 或当前草稿
                // 的切片平面，首个显示任务不会用默认平面白扫一轮再补一次。
                if(overlay->GetIsSlice()){
                    const auto adopt=[&](const RoiOverlay& source){overlay->AdoptSlicePlane(source);};
                    bool adopted=false;
                    for(const auto& item:m_shown)if(item.first!=ref){
                        for(const auto& binding:item.second.bindings)if(binding.viewId==view.id && binding.overlay->GetIsSlice()){adopt(*binding.overlay);adopted=true;break;}
                        if(adopted)break;
                    }
                    if(!adopted)for(const auto& binding:m_bindings)
                        if(binding.viewId==view.id && binding.overlay->GetIsSlice()){adopt(*binding.overlay);break;}
                }
                overlay->SetSource(m_data->GetData(graph,shown.source));
                if(overlay->GetReadEmpty(shown.read)){auto empty=std::make_shared<RegionProduct>();empty->isEmpty=true;empty->isComplete=true;empty->has3D=true;shown.mesh=std::move(empty);}
                overlay->SetErrorNotifier([host=std::weak_ptr<FeatureHostControl>(m_host)]{NotifyOwner(host);});
                if (simple) overlay->SetPrimitive(p,true,false,shown.read);
                else if (shown.mesh) overlay->SetRegion(shown.mesh,shown.read,true,false,view.id);
                else {shown.displayError=RoiError::TooLarge;if(!m_state.hasDraft)m_state.displayError=shown.displayError;continue;}
                overlay->SetBoundaryMode(shown.presentation.boundary);
                ApplyPresentation(*overlay,ref,shown);
                shown.bindings.push_back({overlays,port,overlay,view.id});if (!overlays->AttachOverlay(overlay)) {overlays->RemoveOverlay(overlay);shown.bindings.pop_back();shown.displayError=RoiError::Unavailable;if(!m_state.hasDraft)m_state.displayError=shown.displayError;continue;}
                (void)port->SetRenderNeeded();
            }
            // 绑定建立后再判定：已完成的“只含切片”产品（has3D=false）一旦出现需要
            // 三维的视图绑定（例如 SetCommittedCurrent 恢复或新增 3D 视图），必须
            // 重新排队构建壳体，否则会停在“无 3D 但可完成”的产品上。
            const bool needs3DNow=std::any_of(shown.bindings.begin(),shown.bindings.end(),[&](const auto& binding){return binding.overlay->GetNeedsRegion3D(shown.read);});
            const bool needsDisplay=!simple && !shown.bindings.empty()
                && (!shown.mesh || !shown.mesh->isComplete
                    || (!shown.mesh->isEmpty && needs3DNow && !shown.mesh->has3D));
            if(needsDisplay){
                // 先排队一次切片刷新，再排队完整的区域构建：调度会优先跑切片刷新，
                // 多选时其余 ROI 的 2D 结果不会被前面的大区域三维扫描饿死。
                const bool hasSlice=std::any_of(shown.bindings.begin(),shown.bindings.end(),[](const auto& binding){return binding.overlay->GetIsSlice();});
                if(hasSlice)QueueDisplay(shown.read,ref,{},/*slicePass=*/true);
                QueueDisplay(shown.read,ref);
            }
        }
        if (!visible) {for (auto& b:shown.bindings) {b.service->RemoveOverlay(b.overlay);(void)b.view->SetRenderNeeded();}shown.bindings.clear();
            // Hidden results have no live display use. Retire the CPU display
            // cache/read lease; submitted frames retain their own FrameUse.
            shown.mesh.reset();shown.read.reset();
            m_displayQueue.erase(std::remove_if(m_displayQueue.begin(),m_displayQueue.end(),[&](const auto& work){return work.ref==ref;}),m_displayQueue.end());
            if(m_displayRunning && m_displayRunning->ref==ref)CancelDisplay();
        }
        return RoiError::None;
    }
    void RefreshShownHighlight()
    {
        for (auto& item : m_shown) {
            if (item.second.hasCustomPresentation && item.second.presentation.hasExplicitColour) continue;
            for (auto& binding : item.second.bindings) ApplyPresentation(*binding.overlay,item.first,item.second);
        }
    }
    void SetMetadata(const RoiMetadata& metadata)
    {
        m_request.metadata=metadata;
        if(m_operation){m_operation->metadata=metadata;const auto* components=std::get_if<RoiComponentParams>(&m_operation->params);
            for(auto& roi:m_state.operation.rois){std::string suffix;
                if(components && components->operation==RoiComponentOperation::Split && !roi.definition.nodes.empty() && !roi.definition.nodes.front().primitive.labels.empty())suffix=" / "+std::to_string(roi.definition.nodes.front().primitive.labels.front());
                roi.metadata=metadata;if(roi.metadata.name.size()+suffix.size()>256){auto end=256-suffix.size();while(end && (static_cast<unsigned char>(roi.metadata.name[end])&0xc0)==0x80)--end;roi.metadata.name.resize(end);}roi.metadata.name+=suffix;
            }
        }
    }
    // D-14: the attach-scoped lease port is authoritative. A Host with a port
    // must return a live owner-thread lease; a plain FeatureViewDirectory
    // (tests, independent hosts) has no lease contract.
    bool GetLeaseReady(const std::string& viewId) const
    {
        if (!m_leasePort) return true;
        const auto lease = (!viewId.empty()
            ? m_leasePort->GetLease(viewId)
            : std::weak_ptr<const HostInternal::FeatureViewLease>{}).lock();
        return lease && lease->GetIsActive() && lease->GetIsOwnerThread();
    }
    bool GetReferenceLeaseReady() const
    {
        return GetLeaseReady(m_referenceViewId);
    }
    bool GetDraftCurrent()const{
        if(!m_state.hasDraft)return true;const auto stamp=m_reference?m_reference->GetRenderInputStamp():std::nullopt;
        if(!GetReferenceLeaseReady() || !stamp || stamp->dataRevision!=m_request.definition.source)return false;
        if(m_request.expectedSourceBinding){const auto binding=m_data->GetDataBinding(m_data->GetDataGraph(),m_request.expectedSourceBinding->name);if(!binding || binding->revision!=m_request.expectedSourceBinding->revision || binding->target!=m_request.expectedSourceBinding->target)return false;}return true;
    }
    RoiError GetAccessError() const noexcept
    {
        if (m_owner!=std::thread::id{} && m_owner!=std::this_thread::get_id()) return RoiError::WrongThread;
        return m_state.isAttached && !m_isPublishing ? RoiError::None:RoiError::Unavailable;
    }
    static bool BuildRegion(const RoiReadSnapshot& read,const DataSnapshot& source,const std::shared_ptr<std::atomic<bool>>& cancel,
        const std::function<void(vtkSmartPointer<vtkPolyData>)>& publish,const std::function<void()>& onBlockComplete,
        const std::function<void(RoiSparseProjection::GeometrySnapshot)>& publishProjection={},std::shared_ptr<const void> readers={})
    {
        if (!read)throw RoiError::Unavailable;
        const auto* image=source ? dynamic_cast<const ImageGrid3DPayload*>(source->payload.get()):nullptr;
        const auto& definition=read->GetDefinition();
        if((!image || !image->GetValidityMask()) && definition.nodes.size()==1 && definition.nodes[0].kind==RoiNodeKind::Primitive
            && (definition.nodes[0].primitive.shape==RoiShape::Contour || definition.nodes[0].primitive.shape==RoiShape::ProjectedContour)){
            const auto checkpoint=[&]{if(cancel->load())throw RoiError::Cancelled;onBlockComplete();};
            const auto contains=[&](const RoiSparse::Point& point){const auto query=read->GetQuery();if(query.error!=RoiError::None)throw query.error;if(!query.query)throw RoiError::Unavailable;return query.query->GetContains(point);};
            const auto boundary=RoiSparse::BuildContourBoundary(definition.nodes[0].primitive,checkpoint);
            const auto edges=RoiSparse::PrepareContour(definition.nodes[0].primitive,GetSparseDomain(source),checkpoint,contains,&boundary);
            for(std::size_t first=0;first<edges.size();first+=4096){checkpoint();vtkNew<vtkPoints> points;points->SetDataTypeToDouble();vtkNew<vtkCellArray> lines;vtkNew<vtkDoubleArray> normals;normals->SetName("RoiSparseNormals");normals->SetNumberOfComponents(14);
                for(std::size_t i=first;i<std::min(first+4096,edges.size());++i){const auto& edge=edges[i];vtkIdType ids[]{points->InsertNextPoint(edge.a.data()),points->InsertNextPoint(edge.b.data())};lines->InsertNextCell(2,ids);double tuple[14]{};tuple[0]=edge.count;tuple[13]=edge.crease?1:0;for(unsigned n=0;n<edge.count;++n)std::copy_n(edge.normals[n].data(),3,tuple+1+n*3);normals->InsertNextTuple(tuple);}
                auto mesh=vtkSmartPointer<vtkPolyData>::New();mesh->SetPoints(points);mesh->SetLines(lines);mesh->GetCellData()->AddArray(normals);publish(mesh);}
            if(publishProjection){
                const auto geometry=RoiSparseProjection::BuildContourGeometry(definition.nodes[0].primitive,GetSparseDomain(source),read,source,std::move(readers),checkpoint,&boundary);
                publishProjection(RoiSparseProjection::BuildDisplayGeometry(*geometry,checkpoint));
            }
            return edges.empty();
        }
        // 解析定义（裁切保存的区域：SourceDomain+旋转盒/球/圆柱/平面及其布尔组合）
        // 使用同源解析边界直接生成显示浅壳与结构棱线；不再按显示块采样成密块体素面片。
        // 仅图像源且无有效性掩膜：有掩膜的来源必须保持逐体素精确显示语义。
        if (image && !image->GetValidityMask() && RoiAnalyticDisplay::GetIsAnalytic(definition)) {
            const auto checkpoint=[&]{if(cancel->load())throw RoiError::Cancelled;onBlockComplete();};
            auto geometry=RoiSparseProjection::BuildAnalyticDisplayGeometry(
                definition,GetSparseDomain(source),read,source,std::move(readers),checkpoint);
            const bool empty=geometry->isEmpty;
            if(publishProjection)publishProjection(std::move(geometry));
            return empty;
        }
        if (!image)throw RoiError::UnsupportedRoi;
        const auto& grid=image->GetGeometry();
        const auto checkpoint=[&]{if(cancel->load())throw RoiError::Cancelled;onBlockComplete();};
        std::unique_ptr<RoiSparseProjection::GeometryBuilder> faceBuilder;if(publishProjection)faceBuilder=std::make_unique<RoiSparseProjection::GeometryBuilder>(read,source,std::move(readers),checkpoint);
        const auto point=[&](const std::array<double,3>& index) {return RoiSparseProjection::GetStoredVoxelPoint(grid,index);};
        bool isEmpty=true;
        const auto prepared=read->GetQuery();if(prepared.error!=RoiError::None)throw prepared.error;if(!prepared.query)throw RoiError::InvalidRequest;
        const auto bounds=read->GetBounds();auto extent=grid.extent;
        vtkNew<vtkMatrix4x4> inverse;for(int r=0;r<3;++r){for(int a=0;a<3;++a)inverse->SetElement(r,a,grid.direction[r*3+a]*grid.spacing[a]);inverse->SetElement(r,3,grid.origin[r]);}inverse->Invert();
        const bool reflectedGrid=inverse->Determinant()<0;
        std::array<double,6> indexed{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(int a=0;a<3;++a)if(bounds[a*2]>bounds[a*2+1])return true;
        for(unsigned k=0;k<8;++k){const auto p=MapPoint(inverse,{bounds[(k&1)?1:0],bounds[(k&2)?3:2],bounds[(k&4)?5:4]});for(int a=0;a<3;++a){indexed[a*2]=std::min(indexed[a*2],p[a]);indexed[a*2+1]=std::max(indexed[a*2+1],p[a]);}}
        const auto& nodes=read->GetDefinition().nodes;
        const bool discrete=std::none_of(nodes.begin(),nodes.end(),[](const auto& node){return node.kind==RoiNodeKind::Primitive && node.primitive.shape!=RoiShape::MaskReference && node.primitive.shape!=RoiShape::VoxelSet;});
        for(int a=0;a<3;++a){const auto low=std::max(double(extent[a*2]),std::ceil(indexed[a*2])),high=std::min(double(extent[a*2+1]),std::floor(indexed[a*2+1]));if(low>high){if(!discrete)throw RoiError::UnsupportedRoi;return true;}extent[a*2]=int(low);extent[a*2+1]=int(high);}
        // 单一 VoxelSet 定义（生长/阈值结果）：成员判定就是 run 覆盖，可直接按行段
        // 生成边界，不必对整个包围盒逐体素调用 GetContains。仅在没有有效性掩膜、
        // 没有标签筛选和局部域时走快路；其余定义保持逐体素语义。
        const RoiVoxelSet* fastVoxels=nullptr;
        if(image && !image->GetValidityMask() && nodes.size()==1 && nodes[0].kind==RoiNodeKind::Primitive
            && nodes[0].primitive.shape==RoiShape::VoxelSet && nodes[0].primitive.voxels
            && nodes[0].primitive.labels.empty() && nodes[0].domainConstraints.empty())
            fastVoxels=nodes[0].primitive.voxels.get();
        // 显示降采样：整卷级 ROI（如裁切“保存为区域”的 SourceDomain+球/盒表达式）
        // 的显示外壳按块中心采样，块面直接输出。这里只影响显示网格；精确成员判定
        // 始终来自 RoiRead 查询，分析、掩膜与统计仍按全分辨率语义读取。
        // 采样预算与 RoiSparseProjection 的显示样本预算保持一致；已有高效精确
        // run 快路时不降级显示。
        // 该路径与 BuildContourGeometry 一样只走 GeometryBuilder 的 quad 表面：
        // 构造时已初始化 result/points/cells/sheetFaces，AddQuad/Finish 不依赖
        // BeginVoxelSolid；相反，这里不能调用 BeginVoxelSolid——它会让 Finish
        // 改走 VoxelSolid 显示路径并丢弃这些块面。
        if(faceBuilder && !fastVoxels){
            constexpr double displaySampleBudget=2000000.;
            std::array<int,3> step{1,1,1};
            const auto length=[&](int axis){return std::int64_t(extent[axis*2+1])-extent[axis*2]+1;};
            const auto samples=[&](int axis){return int((length(axis)+step[axis]-1)/step[axis])+2;};
            const auto total=[&]{double count=1;for(int axis=0;axis<3;++axis)count*=double(samples(axis));return count;};
            while(total()>displaySampleBudget){
                int axis=-1;for(int a=0;a<3;++a)if(step[a]<length(a) && (axis<0 || samples(a)>samples(axis)))axis=a;
                if(axis<0)break;++step[axis];
            }
            if(step[0]>1 || step[1]>1 || step[2]>1){
                std::array<int,3> counts{};
                std::uint64_t blocks=1;
                bool overflow=false;
                for(int axis=0;axis<3;++axis){
                    counts[axis]=int((length(axis)+step[axis]-1)/step[axis]);
                    if(counts[axis]<=0){overflow=true;break;}
                    if(blocks>std::numeric_limits<std::uint64_t>::max()/std::uint64_t(counts[axis])){overflow=true;break;}
                    blocks*=std::uint64_t(counts[axis]);
                }
                // 块中心可能漏掉比一个显示块还薄的特征；没有任何内部块时退回精确扫描，
                // 不用粗采样冒充“空区域”。
                if(!overflow && blocks<=std::uint64_t(displaySampleBudget)){
                    const auto blockLow=[&](int axis,int index){return std::int64_t(extent[axis*2])+std::int64_t(index)*step[axis];};
                    const auto blockHigh=[&](int axis,int index){return std::min<std::int64_t>(extent[axis*2+1],blockLow(axis,index)+step[axis]-1);};
                    const auto blockInside=[&](int bx,int by,int bz){
                        const std::array<int,3> block{bx,by,bz};
                        RoiSparse::Point index{};
                        for(int axis=0;axis<3;++axis)index[axis]=double(std::min<std::int64_t>(blockHigh(axis,block[axis]),blockLow(axis,block[axis])+step[axis]/2));
                        // 成员查询只用源坐标；索引必须经 point() 映射（spacing/origin 非单位时不可直传）。
                        const auto sourcePoint=point(index);
                        return prepared.query->GetContains(sourcePoint);
                    };
                    std::vector<std::uint8_t> inside(std::size_t(blocks),0);
                    const auto at=[&](int bx,int by,int bz)->std::uint8_t&{return inside[(std::size_t(bz)*std::size_t(counts[1])+std::size_t(by))*std::size_t(counts[0])+std::size_t(bx)];};
                    bool anyInside=false;
                    for(int bz=0;bz<counts[2];++bz){
                        for(int by=0;by<counts[1];++by)for(int bx=0;bx<counts[0];++bx){
                            if(cancel->load())throw RoiError::Cancelled;
                            const bool value=blockInside(bx,by,bz);
                            at(bx,by,bz)=value?1:0;anyInside=anyInside || value;
                        }
                        if((bz&3)==3)onBlockComplete();
                    }
                    if(anyInside){
                        const auto neighbourInside=[&](int bx,int by,int bz){return bx>=0 && by>=0 && bz>=0 && bx<counts[0] && by<counts[1] && bz<counts[2] && at(bx,by,bz)!=0;};
                        auto emitted=false;
                        for(int bz=0;bz<counts[2];++bz){
                            for(int by=0;by<counts[1];++by)for(int bx=0;bx<counts[0];++bx){
                                if(cancel->load())throw RoiError::Cancelled;
                                if(!at(bx,by,bz))continue;
                                const int block[3]{bx,by,bz};
                                for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){
                                    int neighbour[3]{bx,by,bz};neighbour[axis]+=side?1:-1;
                                    if(neighbourInside(neighbour[0],neighbour[1],neighbour[2]))continue;
                                    RoiSparse::Point low{},high{};
                                    // 与逐体素路径一致地把顶点夹到源网格范围，外壳不越出数据域。
                                    for(int a=0;a<3;++a){
                                        low[a]=std::clamp(double(blockLow(a,block[a]))-.5,double(grid.extent[a*2]),double(grid.extent[a*2+1]));
                                        high[a]=std::clamp(double(blockHigh(a,block[a]))+.5,double(grid.extent[a*2]),double(grid.extent[a*2+1]));
                                    }
                                    const int u=(axis+1)%3,v=(axis+2)%3;
                                    std::array<RoiSparse::Point,4> quad{};
                                    for(int corner=0;corner<4;++corner){
                                        auto index=low;index[axis]=side?high[axis]:low[axis];
                                        index[u]=(corner==1 || corner==2)?high[u]:low[u];
                                        index[v]=corner>=2?high[v]:low[v];
                                        quad[corner]=point(index);
                                    }
                                    if((side==0)!=reflectedGrid)std::swap(quad[1],quad[3]);
                                    faceBuilder->AddQuad(quad);emitted=true;
                                }
                            }
                            if(((bz+1)&7)==0)onBlockComplete();
                        }
                        onBlockComplete();
                        const auto geometry=faceBuilder->Finish(!emitted);
                        publishProjection(RoiSparseProjection::BuildDisplayGeometry(*geometry,checkpoint));
                        return !emitted;
                    }
                }
            }
        }
        if(faceBuilder)faceBuilder->BeginVoxelSolid(grid,extent);
        // 全局整数边键消除共面内部边及跨块缝。四个有向法向位保留
        // 共边非流形的全部邻接；不假设每条边恰好关联两个面。
        using Vertex=std::array<std::int64_t,3>;using Key=std::pair<Vertex,Vertex>;
        std::map<Key,unsigned> edges;
        if(fastVoxels){
            const auto& allRuns=fastVoxels->GetRuns();
            std::unordered_map<std::uint64_t,std::pair<std::size_t,std::size_t>> rowIndex;
            rowIndex.reserve(allRuns.size()/4+16);
            const auto rowKey=[](std::int64_t y,std::int64_t z){return (std::uint64_t(std::uint32_t(z))<<32)|std::uint64_t(std::uint32_t(y));};
            for(std::size_t i=0;i<allRuns.size();++i){
                const auto key=rowKey(allRuns[i].first[1],allRuns[i].first[2]);
                const auto found=rowIndex.find(key);if(found==rowIndex.end())rowIndex.emplace(key,std::make_pair(i,i+1));else found->second.second=i+1;}
            const auto isMember=[&](std::int64_t x,std::int64_t y,std::int64_t z){
                const auto& g=grid.extent;
                if(x<g[0] || x>g[1] || y<g[2] || y>g[3] || z<g[4] || z>g[5])return false;
                const auto found=rowIndex.find(rowKey(y,z));if(found==rowIndex.end())return false;
                const auto first=allRuns.begin()+std::ptrdiff_t(found->second.first);
                const auto last=allRuns.begin()+std::ptrdiff_t(found->second.second);
                const auto it=std::upper_bound(first,last,x,[](std::int64_t value,const RoiVoxelRun& run){return value<run.first[0];});
                return it!=first && x<=(it-1)->last;};
            const auto emitFace=[&](std::int64_t x,std::int64_t y,std::int64_t z,int axis,int side){
                const std::array<double,3> index{static_cast<double>(x),static_cast<double>(y),static_cast<double>(z)};
                std::array<Vertex,4> vertices{};const int a=(axis+1)%3,b=(axis+2)%3;
                for(int corner=0;corner<4;++corner){auto vertex=index;vertex[axis]+=side?.5:-.5;vertex[a]+=(corner==1 || corner==2)?.5:-.5;vertex[b]+=corner>=2?.5:-.5;
                    for(int n=0;n<3;++n)vertex[n]=std::clamp(vertex[n],double(grid.extent[n*2]),double(grid.extent[n*2+1]));
                    for(int n=0;n<3;++n)vertices[corner][n]=static_cast<std::int64_t>(vertex[n]*2);}
                if(faceBuilder){std::array<RoiSparse::Point,4> quad;for(int k=0;k<4;++k){RoiSparse::Point qi{};for(int d=0;d<3;++d)qi[d]=vertices[k][d]*.5;quad[k]=point(qi);}if((side==0)!=reflectedGrid)std::swap(quad[1],quad[3]);faceBuilder->AddQuad(quad);}
                for(int k=0;k<4;++k){auto first=vertices[k],last=vertices[(k+1)%4];if(first==last)continue;if(last<first)std::swap(first,last);const Key key{first,last};auto& mask=edges[key];mask^=1u<<(axis*2+side);if(!mask)edges.erase(key);}
                isEmpty=false;};
            for(std::int64_t z=extent[4];z<=extent[5];++z){
                for(std::int64_t y=extent[2];y<=extent[3];++y){
                    const auto found=rowIndex.find(rowKey(y,z));if(found==rowIndex.end())continue;
                    for(std::size_t i=found->second.first;i<found->second.second;++i){
                        const auto& run=allRuns[i];
                        const std::int64_t x0=std::max<std::int64_t>(run.first[0],extent[0]);
                        const std::int64_t x1=std::min<std::int64_t>(run.last,extent[1]);
                        if(x0>x1)continue;
                        if(faceBuilder)faceBuilder->AddSelectedRun(int(x0),int(x1),int(y),int(z));
                        if(!isMember(x0-1,y,z))emitFace(x0,y,z,0,0);
                        if(!isMember(x1+1,y,z))emitFace(x1,y,z,0,1);
                        for(int axis=1;axis<=2;++axis)for(int side=0;side<2;++side){
                            const std::int64_t ny=axis==1?y+(side?1:-1):y,nz=axis==2?z+(side?1:-1):z;
                            std::int64_t cursor=x0;
                            const auto neighbour=rowIndex.find(rowKey(ny,nz));
                            if(neighbour!=rowIndex.end())for(std::size_t j=neighbour->second.first;j<neighbour->second.second && cursor<=x1;++j){
                                const auto& other=allRuns[j];if(other.last<cursor)continue;if(other.first[0]>x1)break;
                                const std::int64_t left=std::max<std::int64_t>(cursor,other.first[0]);
                                for(std::int64_t x=cursor;x<left;++x)emitFace(x,y,z,axis,side);
                                cursor=std::max<std::int64_t>(cursor,std::int64_t(other.last)+1);}
                            for(std::int64_t x=cursor;x<=x1;++x)emitFace(x,y,z,axis,side);}
                    }
                }
                if(((z-extent[4])&15)==15)onBlockComplete();
            }
            onBlockComplete();
        } else
        for(std::int64_t bz=extent[4];bz<=extent[5];bz+=16)for(std::int64_t by=extent[2];by<=extent[3];by+=16)for(std::int64_t bx=extent[0];bx<=extent[1];bx+=16){
        for(std::int64_t z=bz;z<=std::min<std::int64_t>(bz+15,extent[5]);++z)for(std::int64_t y=by;y<=std::min<std::int64_t>(by+15,extent[3]);++y)for(std::int64_t x=bx;x<=std::min<std::int64_t>(bx+15,extent[1]);++x) {
            if(cancel->load())throw RoiError::Cancelled;
            const std::array<double,3> index{static_cast<double>(x),static_cast<double>(y),static_cast<double>(z)};
            const auto p=point(index);bool candidate=true;for (int a=0;a<3;++a) if (p[a]<bounds[a*2] || p[a]>bounds[a*2+1]) candidate=false;
            if (!candidate || !prepared.query->GetContains(p)) continue;
            if(faceBuilder)faceBuilder->AddSelectedVoxel({int(x),int(y),int(z)});
            for (int axis=0;axis<3;++axis) for (int side=0;side<2;++side) {
                auto neighbour=index;neighbour[axis]+=side ? 1:-1;if (prepared.query->GetContains(point(neighbour))) continue;
                std::array<Vertex,4> vertices{};const int a=(axis+1)%3,b=(axis+2)%3;
                for (int corner=0;corner<4;++corner) {auto vertex=index;vertex[axis]+=side ? .5:-.5;vertex[a]+=(corner==1 || corner==2) ? .5:-.5;vertex[b]+=corner>=2 ? .5:-.5;
                    for(int a=0;a<3;++a)vertex[a]=std::clamp(vertex[a],double(grid.extent[a*2]),double(grid.extent[a*2+1]));
                    for(int n=0;n<3;++n)vertices[corner][n]=static_cast<std::int64_t>(vertex[n]*2);}
                if(faceBuilder){std::array<RoiSparse::Point,4> quad;for(int k=0;k<4;++k){RoiSparse::Point index{};for(int d=0;d<3;++d)index[d]=vertices[k][d]*.5;quad[k]=point(index);}if((side==0)!=reflectedGrid)std::swap(quad[1],quad[3]);faceBuilder->AddQuad(quad);}
                for(int k=0;k<4;++k){auto first=vertices[k],last=vertices[(k+1)%4];if(first==last)continue;if(last<first)std::swap(first,last);const Key key{first,last};auto& mask=edges[key];mask^=1u<<(axis*2+side);if(!mask)edges.erase(key);}
                isEmpty=false;
            }
        }
            onBlockComplete();
        }
        if(isEmpty && !discrete)throw RoiError::UnsupportedRoi;
        struct Run{Vertex first,last;unsigned mask;int axis;};std::vector<Run> runs;runs.reserve(edges.size());
        while(!edges.empty()){if((runs.size()&4095)==0){if(cancel->load())throw RoiError::Cancelled;onBlockComplete();}auto item=edges.extract(edges.begin());const auto& key=item.key();int axis=0;while(axis<2 && key.first[axis]==key.second[axis])++axis;runs.push_back({key.first,key.second,item.mapped(),axis});}
        const auto group=[](const Run& r){auto fixed=r.first;fixed[r.axis]=0;return std::make_tuple(r.axis,r.mask,fixed);};
        std::size_t comparisons=0;std::sort(runs.begin(),runs.end(),[&](const auto& a,const auto& b){if((++comparisons&4095)==0){if(cancel->load())throw RoiError::Cancelled;onBlockComplete();}return std::make_pair(group(a),a.first[a.axis])<std::make_pair(group(b),b.first[b.axis]);});
        RoiSparse::Matrix normalMatrix{};std::copy_n(inverse->GetData(),16,normalMatrix.begin());std::array<RoiSparse::Point,6> faceNormals{};for(int bit=0;bit<6;++bit){RoiSparse::Point normal{};normal[bit/2]=(bit%2)?1:-1;faceNormals[bit]=RoiSparse::Normal(normalMatrix,normal);}
        auto points=vtkSmartPointer<vtkPoints>::New();points->SetDataTypeToDouble();auto lines=vtkSmartPointer<vtkCellArray>::New();auto normals=vtkSmartPointer<vtkDoubleArray>::New();normals->SetName("RoiSparseNormals");normals->SetNumberOfComponents(14);
        const auto flush=[&]{if(!lines->GetNumberOfCells())return;auto mesh=vtkSmartPointer<vtkPolyData>::New();mesh->SetPoints(points);mesh->SetLines(lines);mesh->GetCellData()->AddArray(normals);publish(mesh);
            points=vtkSmartPointer<vtkPoints>::New();points->SetDataTypeToDouble();lines=vtkSmartPointer<vtkCellArray>::New();normals=vtkSmartPointer<vtkDoubleArray>::New();normals->SetName("RoiSparseNormals");normals->SetNumberOfComponents(14);};
        for(std::size_t i=0;i<runs.size();){if(cancel->load())throw RoiError::Cancelled;auto run=runs[i++];while(i<runs.size() && group(run)==group(runs[i]) && run.last==runs[i].first)run.last=runs[i++].last;
            std::array<double,3> a{},b{};for(int k=0;k<3;++k){a[k]=run.first[k]*.5;b[k]=run.last[k]*.5;}a=point(a);b=point(b);vtkIdType ids[]{points->InsertNextPoint(a.data()),points->InsertNextPoint(b.data())};lines->InsertNextCell(2,ids);
            double tuple[14]{};for(int bit=0;bit<6;++bit)if(run.mask&(1u<<bit)){const auto count=static_cast<unsigned>(tuple[0]++);if(count>=4)throw RoiError::InvalidGeometry;std::copy_n(faceNormals[bit].data(),3,tuple+1+count*3);}normals->InsertNextTuple(tuple);if(lines->GetNumberOfCells()==4096){flush();onBlockComplete();}}
        flush();
        if(faceBuilder){
            const auto geometry=faceBuilder->Finish(isEmpty);
            publishProjection(RoiSparseProjection::BuildDisplayGeometry(*geometry,checkpoint));
        }
        return isEmpty;
    }
    RoiError SetDefinition(RoiDefinition definition)
    {
        const auto preview=m_data->GetRoiPreview(m_data->GetDataGraph(),definition);
        if(preview.error!=RoiError::None || !preview.roi)
            return preview.error==RoiError::None?RoiError::Unavailable:preview.error;
        auto draft = definition;
        CommitDefinition(std::move(definition), std::move(draft), preview);
        return RoiError::None;
    }

    void CommitDefinition(RoiDefinition definition, RoiDefinition draft, const RoiReadResult& preview)
    {
        m_request.definition = std::move(definition);
        m_state.draft = std::move(draft);
        m_state.preview = preview.roi;
        ++m_state.previewRevision;m_geometryDirty=true;
        if(m_displayRunning && !m_displayRunning->ref && !m_displayRunning->volume && !m_displayRunning->cap)CancelDisplay();
        m_displayQueue.erase(std::remove_if(m_displayQueue.begin(),m_displayQueue.end(),[](const auto& work){return !work.ref && !work.volume;}),m_displayQueue.end());
        try{if(!SetProjection()){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}}catch(...){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}
    }
    RoiError SetSelection(const RoiPrimitive& primitive,std::optional<RoiSelectionMode> drawingSelection=std::nullopt)
    {
        if(m_operation && m_state.operation.rois.size()>1)return RoiError::InvalidRequest;
        RoiDefinition selection{m_request.definition.source,{{RoiNodeKind::Primitive,primitive}}};
        auto definition=selection;
        auto mode=drawingSelection.value_or(m_selection);
        if(drawingSelection && GetHasEmptyDrawingBase()){
            if(mode==RoiSelectionMode::Subtract)return RoiError::None;
            mode=RoiSelectionMode::Replace;
        }
        if(mode==RoiSelectionMode::Add || mode==RoiSelectionMode::Subtract || mode==RoiSelectionMode::Intersect){
            definition=m_applied;if(definition.nodes.size()>roiNodeLimit-2)return RoiError::TooLarge;const auto left=static_cast<std::uint32_t>(definition.nodes.size()-1),right=static_cast<std::uint32_t>(definition.nodes.size());
            definition.nodes.push_back(selection.nodes.front());definition.nodes.push_back({mode==RoiSelectionMode::Add ? RoiNodeKind::Union:mode==RoiSelectionMode::Subtract ? RoiNodeKind::Difference:RoiNodeKind::Intersection,{},left,right});
        }else if(mode!=RoiSelectionMode::Replace)return RoiError::InvalidRequest;
        const auto previous=m_tool;
        const auto previousIndex=m_toolNodeIndex;
        m_tool=primitive;m_toolNodeIndex=definition.nodes.size()==1?0:definition.nodes.size()-2;const auto error=SetDefinition(std::move(definition));
        if(error==RoiError::None){++m_serial;if(m_cancel)m_cancel->store(true);m_pending.reset();m_operation.reset();m_operationApplied=false;m_operationCandidate.reset();m_operationReaders.reset();m_state.operation={};m_state.isComputing=false;m_state.isSaving=false;CancelAsyncCompletions();}
        if(error!=RoiError::None){m_tool=previous;m_toolNodeIndex=previousIndex;}
        return error;
    }
    bool GetHasEmptyDrawingBase() const
    {
        return m_applied.nodes.size()==1 && m_applied.nodes.front().kind==RoiNodeKind::Empty;
    }
    // One prepared worker result: the opaque candidate is the only commit
    // capability; readers keep its inputs pinned until it is consumed or
    // discarded. The public result is a Phase 1 projection for the draft UI.
    struct PreparedOperation final {
        FeatureInternal::RoiPrepareResult prepared;
        std::shared_ptr<const FeatureInternal::InputReads> readers;
    };
    struct EditState final {
        RoiRequest request;RoiPrimitive tool;std::size_t toolNodeIndex=0;
        RoiSelectionMode selection=RoiSelectionMode::Replace;
        std::optional<DataRevisionRef> updateTarget;
        std::optional<RoiOperationRequest> operation;
        RoiOperationResult candidate;bool operationApplied=false;
        std::shared_ptr<const RoiPreparedCandidate> preparedCandidate;
        bool sliceBrushApplied=false;
    };
    EditState GetEditState()const{return {m_request,m_tool,m_toolNodeIndex,m_selection,m_updateTarget,m_operation,m_state.operation,m_operationApplied,m_operationCandidate,m_sliceBrushApplied};}
    RoiError SetEditState(EditState edit, std::optional<bool> historyDirection = {})
    {
        const auto preview = m_data->GetRoiPreview(m_data->GetDataGraph(), edit.request.definition);
        if (preview.error != RoiError::None || !preview.roi)
            return preview.error == RoiError::None ? RoiError::Unavailable : preview.error;

        std::optional<EditState> undoEntry;
        if (historyDirection) {
            if (*historyDirection) {
                undoEntry = m_history.back();
                m_redo.reserve(m_redo.size() + 1);
            } else {
                m_history.reserve(m_history.size() + 1);
            }
        }
        auto definition = edit.request.definition;
        auto draft = definition;
        if (historyDirection && m_controlDragActive) CancelControlGesture(false);
        ++m_serial;
        if (m_cancel) m_cancel->store(true);
        m_pending.reset();
        m_state.isSaving = false;
        m_state.isComputing = false;
        m_request = std::move(edit.request);
        m_tool = std::move(edit.tool);
        m_toolNodeIndex = edit.toolNodeIndex;
        m_selection = edit.selection;
        m_updateTarget = edit.updateTarget;
        m_operation = std::move(edit.operation);
        m_state.operation = std::move(edit.candidate);
        m_operationApplied = edit.operationApplied;
        m_operationCandidate = std::move(edit.preparedCandidate);
        m_operationReaders.reset();
        m_applied = std::move(definition);
        m_sliceBrushApplied = edit.sliceBrushApplied;

        if (historyDirection) {
            if (*historyDirection) {
                m_redo.push_back(std::move(*undoEntry));
                m_history.pop_back();
            } else {
                m_history.push_back(std::move(m_redo.back()));
                m_redo.pop_back();
            }
            m_state.undoCount = m_history.size() - 1;
            m_state.redoCount = m_redo.size();
        }
        CommitDefinition(std::move(m_request.definition), std::move(draft), preview);
        CancelAsyncCompletions();
        return RoiError::None;
    }
    // Per-accepted async record. Only one record per kind is live; replacement
    // settles the old record exactly once before installing the new one. Every
    // settlement moves the callback out (seals the record) before invoking it,
    // so a reentrant callback cannot be settled twice.
    struct CompletionRecord final {
        std::uint64_t serial = 0;
        RoiEditingCompletion callback;
    };
    struct OperationCompletionRecord final {
        std::uint64_t serial = 0;
        RoiOperationCompletion callback;
    };
    std::optional<CompletionRecord> m_commitCompletion;
    std::optional<OperationCompletionRecord> m_operationCompletion;
    static RoiResult GetAsyncCancelledResult() noexcept
    {
        RoiResult result;
        result.error = RoiError::Cancelled;
        return result;
    }
    static void InvokeCompletion(
        RoiEditingCompletion& callback, RoiResult result) noexcept
    {
        if (!callback) return;
        auto invoke = std::move(callback);
        callback = {};
        try { invoke(std::move(result)); } catch (...) {}
    }
    static void InvokeCompletion(
        RoiOperationCompletion& callback, RoiOperationResult result) noexcept
    {
        if (!callback) return;
        auto invoke = std::move(callback);
        callback = {};
        try { invoke(std::move(result)); } catch (...) {}
    }
    void SettleCommitCompletion(RoiResult result) noexcept
    {
        if (!m_commitCompletion) return;
        auto record = std::move(*m_commitCompletion);
        m_commitCompletion.reset();
        InvokeCompletion(record.callback, std::move(result));
    }
    void SettleOperationCompletion(RoiOperationResult result) noexcept
    {
        if (!m_operationCompletion) return;
        auto record = std::move(*m_operationCompletion);
        m_operationCompletion.reset();
        InvokeCompletion(record.callback, std::move(result));
    }
    void CancelCommitCompletion() noexcept
    {
        SettleCommitCompletion(GetAsyncCancelledResult());
    }
    // Remove the commit record without delivering it. Callers finish their
    // internal state decision first and deliver only afterwards, so a reentrant
    // callback owns the resulting draft/serial/records.
    std::optional<CompletionRecord> SealCommitCompletion() noexcept
    {
        auto record = std::move(m_commitCompletion);
        m_commitCompletion.reset();
        return record;
    }
    static void SettleSealedCommitCompletion(
        std::optional<CompletionRecord>& record) noexcept
    {
        if (record) InvokeCompletion(record->callback, GetAsyncCancelledResult());
    }
    void CancelOperationCompletion() noexcept
    {
        RoiOperationResult result;
        result.error = RoiError::Cancelled;
        SettleOperationCompletion(std::move(result));
    }
    struct SealedCompletions final {
        std::optional<CompletionRecord> commit;
        std::optional<OperationCompletionRecord> operation;
    };
    // Remove both live records in one step. Cancellation callbacks may install
    // new records; delivery must use only the sealed locals and must never
    // read the members again after a callback returns.
    SealedCompletions SealAsyncCompletions() noexcept
    {
        SealedCompletions sealed;
        sealed.commit = std::move(m_commitCompletion);
        m_commitCompletion.reset();
        sealed.operation = std::move(m_operationCompletion);
        m_operationCompletion.reset();
        return sealed;
    }
    static void SettleSealedCompletions(SealedCompletions& sealed) noexcept
    {
        if (sealed.commit) {
            InvokeCompletion(sealed.commit->callback, GetAsyncCancelledResult());
        }
        if (sealed.operation) {
            RoiOperationResult cancelled;
            cancelled.error = RoiError::Cancelled;
            InvokeCompletion(sealed.operation->callback, std::move(cancelled));
        }
    }
    // 封存区间必须恰好结算一次：ClearDraft/宿主端口若抛出，析构时的 guard
    // 仍以 Cancelled 结算；正常路径先 Release 再显式结算。
    struct SealedSettlementGuard final {
        explicit SealedSettlementGuard(SealedCompletions& value) noexcept
            : sealed(value) {}
        ~SealedSettlementGuard() noexcept
        {
            if (armed) SettleSealedCompletions(sealed);
        }
        void Release() noexcept { armed = false; }
        SealedSettlementGuard(const SealedSettlementGuard&) = delete;
        SealedSettlementGuard& operator=(const SealedSettlementGuard&) = delete;
        SealedCompletions& sealed;
        bool armed = true;
    };
    void CancelAsyncCompletions() noexcept
    {
        auto sealed = SealAsyncCompletions();
        SettleSealedCompletions(sealed);
    }
    bool ReplaceCommitCompletion(RoiEditingCompletion callback, std::uint64_t serial)
    {
        // Seal the superseded record, install the replacement, then invoke the
        // old Cancelled callback. A reentrant callback may install a newer
        // record; this function must not overwrite it afterwards.
        auto previous = std::move(m_commitCompletion);
        m_commitCompletion.reset();
        m_commitCompletion = CompletionRecord{serial, std::move(callback)};
        if (previous) InvokeCompletion(previous->callback, GetAsyncCancelledResult());
        return true;
    }
    bool ReplaceOperationCompletion(RoiOperationCompletion callback, std::uint64_t serial)
    {
        auto previous = std::move(m_operationCompletion);
        m_operationCompletion.reset();
        m_operationCompletion = OperationCompletionRecord{serial, std::move(callback)};
        if (previous) {
            RoiOperationResult cancelled;
            cancelled.error = RoiError::Cancelled;
            InvokeCompletion(previous->callback, std::move(cancelled));
        }
        return true;
    }
    bool AdmitCommitCompletion(RoiEditingCompletion callback, std::uint64_t serial)
    {
        // A reentrant cancellation callback may already have installed a newer
        // record; that newer request wins and this admission settles Cancelled.
        if (m_commitCompletion && m_commitCompletion->serial > serial) {
            InvokeCompletion(callback, GetAsyncCancelledResult());
            return false;
        }
        ReplaceCommitCompletion(std::move(callback), serial);
        return true;
    }
    bool AdmitOperationCompletion(RoiOperationCompletion callback, std::uint64_t serial)
    {
        if (m_operationCompletion && m_operationCompletion->serial > serial) {
            RoiOperationResult cancelled;
            cancelled.error = RoiError::Cancelled;
            InvokeCompletion(callback, std::move(cancelled));
            return false;
        }
        ReplaceOperationCompletion(std::move(callback), serial);
        return true;
    }
    void SettleAsyncCompletions()
    {
        if ((!m_operationCompletion && !m_commitCompletion)
            || m_state.isComputing || m_state.isSaving) {
            return;
        }
        // Seal both records and the completion serial before CommitDraft or any
        // external callback. Reentrant callbacks may install new records, but
        // they can no longer steer this settlement or its commit decision.
        auto operationRecord = std::move(m_operationCompletion);
        m_operationCompletion.reset();
        auto commitRecord = std::move(m_commitCompletion);
        m_commitCompletion.reset();
        const auto completionSerial = m_runningSerial;
        RoiOperationResult operationResult = m_state.operation;
        std::optional<RoiResult> commitResult;
        if (commitRecord) {
            // Internal decision first: the commit consumes the candidate sealed
            // for the accepted serial, never a callback's replacement. The
            // operation-before-commit delivery order is preserved below.
            if (commitRecord->serial != completionSerial) {
                commitResult = GetAsyncCancelledResult();
            } else {
                try { commitResult = CommitDraft(); }
                catch (...) {
                    RoiResult failed;
                    failed.error = RoiError::CommitFailed;
                    failed.message = "ROI async commit failed.";
                    commitResult = std::move(failed);
                }
                m_state.error = commitResult->error;
            }
        }
        if (operationRecord) {
            if (operationRecord->serial == completionSerial) {
                InvokeCompletion(operationRecord->callback, std::move(operationResult));
            } else {
                RoiOperationResult cancelled;
                cancelled.error = RoiError::Cancelled;
                InvokeCompletion(operationRecord->callback, std::move(cancelled));
            }
        }
        if (commitResult) {
            InvokeCompletion(commitRecord->callback, std::move(*commitResult));
        }
    }
    RoiError GetOutputError(RoiOutputMode output)const noexcept{
        if(output!=RoiOutputMode::CreateNew && output!=RoiOutputMode::UpdateTarget)return RoiError::InvalidRequest;
        return output==RoiOutputMode::UpdateTarget && !m_updateTarget?RoiError::MissingInput:RoiError::None;
    }
    RoiError SetOutput(RoiOutputMode output){
        const auto error=GetOutputError(output);if(error!=RoiError::None)return error;
        const auto previous=m_operation?m_operation->output:m_request.action==RoiAction::Create?RoiOutputMode::CreateNew:RoiOutputMode::UpdateTarget;
        if(previous!=output){m_state.isSaving=false;}
        m_request.action=output==RoiOutputMode::CreateNew?RoiAction::Create:RoiAction::SetGeometry;
        m_request.expectedRoi=output==RoiOutputMode::CreateNew?std::nullopt:m_updateTarget;
        if(m_operation)m_operation->output=output;if(m_pending)m_pending->output=output;
        auto& text=m_state.operation.provenance.canonicalParameters;const auto at=text.find(";output=");if(at!=std::string::npos){const auto end=text.find(';',at+1);text.replace(at+8,end-(at+8),std::to_string(int(output)));}
        return RoiError::None;
    }
    void AcceptOperation(){
        if(!m_operation)return;
        (void)SetOutput(m_operation->output);
        const auto add=[&](const DataRevisionRef& ref,const char* role){
            if(std::any_of(m_request.inputs.begin(),m_request.inputs.end(),[&](const auto& input){return input.source==ref;}))return;
            std::string name=role;name+=std::to_string(m_request.inputs.size());
            m_request.inputs.push_back({std::move(name),ref});};
        if(m_operation->target)add(*m_operation->target,"operation-input-");
        if(const auto* p=std::get_if<RoiBooleanParams>(&m_operation->params))for(const auto& ref:p->operands)add(ref,"operation-input-");
        if(const auto* p=std::get_if<RoiInvertParams>(&m_operation->params);p && p->domain)add(*p->domain,"operation-input-");
        if(const auto* p=std::get_if<RoiMeshParams>(&m_operation->params))add(p->mesh,"operation-mesh-");
        if(const auto* p=std::get_if<RoiThresholdParams>(&m_operation->params);p && p->grow){
            if(p->grow->domain)add(*p->grow->domain,"operation-input-grow-");for(const auto& ref:p->grow->excludedRois)add(ref,"operation-input-grow-");}
        if(const auto* p=std::get_if<RoiThresholdParams>(&m_operation->params);p && p->crack && p->crack->seedRoi)add(*p->crack->seedRoi,"operation-input-crack-");
        m_request.provenance=m_state.operation.provenance;
    }
    void SetHistory(bool sliceBrushApplied=false){
        m_sliceBrushApplied=sliceBrushApplied;
        m_applied=m_request.definition;m_history.push_back(GetEditState());m_redo.clear();
        m_state.undoCount=m_history.size()-1;m_state.redoCount=0;
    }
    void ApplyCandidate(){
        AcceptOperation();
        const auto* components=m_operation?std::get_if<RoiComponentParams>(&m_operation->params):nullptr;
        m_operationApplied=components && components->operation==RoiComponentOperation::Split;
        if(!m_operationApplied){m_operation.reset();m_state.operation={};m_operationCandidate.reset();m_operationReaders.reset();}
        SetHistory();
    }
    struct OperationStartResult final {
        RoiError error = RoiError::None;
        bool isDeferred = false;
    };
    OperationStartResult StartOperation(const RoiOperationRequest& request,bool begins,
        std::uint64_t* admittedSerial=nullptr)
    {
        if(m_controlDragActive)CancelControlGesture(true);
        if (!m_state.hasDraft || m_state.isDragging || (!begins && m_operationApplied))
            return { RoiError::InvalidRequest, false };
        if(begins || !m_operation){
            m_operationStart=m_request.definition;
            m_operationOrigin=GetEditState();
            const auto* threshold=std::get_if<RoiThresholdParams>(&request.params);
            if(m_drawing==RoiDrawingMode::Seed && !m_updateTarget && threshold
                && (threshold->mode==RoiThresholdMode::SeedGrow || threshold->mode==RoiThresholdMode::Crack))
                m_operationStart={m_request.definition.source,{{RoiNodeKind::SourceDomain}}};
        }
        auto operation=request;operation.source=m_request.definition.source;
        operation.input=m_operationStart;
        operation.target=m_updateTarget;operation.metadata=m_request.metadata;operation.expectedSourceBinding=m_request.expectedSourceBinding;
        if (!operation.target) operation.output=RoiOutputMode::CreateNew;
        ++m_serial;if (m_cancel) m_cancel->store(true);m_pending=operation;m_operation=std::move(operation);m_operationApplied=false;
        // Report the exact serial this request owns before any cancellation
        // callback can reenter and advance the global serial again.
        if(admittedSerial)*admittedSerial=m_serial;
        m_operationCandidate.reset();m_operationReaders.reset();
        m_state.isComputing=true;m_state.isSaving=false;m_state.operation={};
        m_state.operation.error=RoiError::None;
        UpdateControlWidgets();
        if(m_displayFuture.valid())CancelDisplay();
        // Internal state is swapped before the superseded records settle. Seal
        // both records first; a cancellation callback may reenter with a newer
        // request, and this function must not cancel or overwrite it.
        auto sealed = SealAsyncCompletions();
        SettleSealedCompletions(sealed);
        StartPendingOperation();
        return { m_state.isComputing ? RoiError::None : m_state.error,
                 m_state.isComputing };
    }
    std::function<void(ProjectionWake::TimePoint)> GetProjectionWake(){
        return [weak=std::weak_ptr<ProjectionWake>(m_projectionWake)](ProjectionWake::TimePoint time){
            if(const auto wake=weak.lock())wake->Schedule(time);
        };
    }
    std::function<void(RoiSparseProjection::CapWork)> GetCapScheduler(){
        m_capMailbox->host=m_host;
        return [weak=std::weak_ptr<CapMailbox>(m_capMailbox)](RoiSparseProjection::CapWork work){if(const auto mailbox=weak.lock())mailbox->Push(std::move(work));};
    }
    void StartPendingOperation()
    {
        if (m_isDetaching || m_future.valid() || m_displayFuture.valid() || !m_pending) return;
        // Fail closed without the source-only prepare/commit capability: a
        // missing port never falls back to the public result path.
        if (!m_data || !FeatureInternal::GetRoiOperationPort(*m_data)) {
            m_pending.reset();
            m_operationCandidate.reset();
            m_operationReaders.reset();
            m_state.isComputing=false;
            m_state.isSaving=false;
            m_state.operation={};
            m_state.operation.error=m_state.error=RoiError::Unavailable;
            return;
        }
        const auto graph=m_data->GetDataGraph();const auto data=m_data;auto request=std::move(*m_pending);m_pending.reset();
        std::vector<DataRevisionRef> refs{request.source};const auto addRead=[&](const RoiReadSnapshot& read){if(read){const auto deps=read->GetDependencies();refs.insert(refs.end(),deps.begin(),deps.end());}};
        if(request.input)addRead(m_data->GetRoiPreview(graph,*request.input).roi);
        if(request.target){refs.push_back(*request.target);addRead(m_data->GetRoi(graph,*request.target,request.source).roi);}
        if(const auto* p=std::get_if<RoiBooleanParams>(&request.params))for(const auto& ref:p->operands){refs.push_back(ref);addRead(m_data->GetRoi(graph,ref,request.source).roi);}
        if(const auto* p=std::get_if<RoiInvertParams>(&request.params);p && p->domain){refs.push_back(*p->domain);addRead(m_data->GetRoi(graph,*p->domain,request.source).roi);}
        if(const auto* p=std::get_if<RoiMeshParams>(&request.params))refs.push_back(p->mesh);
        if(const auto* p=std::get_if<RoiThresholdParams>(&request.params);p && p->grow){
            const auto add=[&](const DataRevisionRef& ref){refs.push_back(ref);addRead(m_data->GetRoi(graph,ref,request.source).roi);};
            if(p->grow->domain)add(*p->grow->domain);for(const auto& ref:p->grow->excludedRois)add(ref);}
        if(const auto* p=std::get_if<RoiThresholdParams>(&request.params);p && p->crack && p->crack->seedRoi){refs.push_back(*p->crack->seedRoi);addRead(m_data->GetRoi(graph,*p->crack->seedRoi,request.source).roi);}
        if(const auto* p=std::get_if<RoiTransformParams>(&request.params);p && p->targetSource)refs.push_back(*p->targetSource);
        auto started=FeatureInternal::StartInputReads(graph,refs,"roi-operation-reader");if(!started){m_state.isComputing=false;m_state.operation.error=m_state.error=RoiError::Unavailable;return;}
        const auto readers=std::make_shared<const FeatureInternal::InputReads>(std::move(*started));
        m_cancel=std::make_shared<std::atomic<bool>>(false);const auto cancel=m_cancel;const auto original=request.getCancelled;
        request.getCancelled=[cancel,original]{return cancel->load() || (original && original());};m_runningSerial=m_serial;
        std::packaged_task<PreparedOperation()> task([data,graph,readers,request=std::move(request)]{
            PreparedOperation out;out.readers=readers;
            auto* port=data?FeatureInternal::GetRoiOperationPort(*data):nullptr;
            out.prepared=port?port->PrepareRoiOperation(graph,request):FeatureInternal::RoiPrepareResult{};
            return out;
        });
        m_future=task.get_future();const std::weak_ptr<FeatureHostControl> host=m_host;
        m_workerFinishing=std::make_shared<std::atomic<bool>>(false);const auto finishing=m_workerFinishing;
        try {
            m_worker=std::thread([task=std::move(task),host,finishing]() mutable {
                task();
                finishing->store(true);
                NotifyOwner(host);
            });
        }
        catch(...){m_future={};m_operationCandidate.reset();m_operationReaders.reset();m_state.isComputing=false;m_state.error=RoiError::TooLarge;m_state.operation.error=m_state.error;}
    }
    void PollOperation()
    {
        if (m_future.valid() && PollWorker()) {
            PreparedOperation prepared;
            try {prepared=m_future.get();}
            catch (...) {prepared.prepared.error=RoiError::CommitFailed;prepared.prepared.message="ROI preparation failed.";}
            if(m_worker.joinable())m_worker.join();m_workerFinishing.reset();
            if (m_runningSerial==m_serial) {
                m_state.isComputing=false;
                // The public projection drives the draft UI; the opaque candidate
                // is the only capability retained for a later commit. A stale
                // result (serial mismatch) drops both without touching current state.
                m_state.operation=std::move(prepared.prepared.prepared);
                m_state.operation.error=prepared.prepared.error;
                if(!prepared.prepared.message.empty())m_state.operation.message=prepared.prepared.message;
                m_operationCandidate=std::move(prepared.prepared.candidate);
                m_operationReaders=prepared.prepared.error==RoiError::None
                    ? std::move(prepared.readers)
                    : std::shared_ptr<const FeatureInternal::InputReads>{};
                SetMetadata(m_request.metadata);m_state.error=m_state.operation.error;
                if (m_state.operation.error==RoiError::None) {
                    RoiDefinition combined{m_request.definition.source,{{RoiNodeKind::Empty}}};
                    if (!m_state.operation.rois.empty()) combined=m_state.operation.rois.front().definition;
                    for (std::size_t i=1;i<m_state.operation.rois.size();++i) {
                        const auto left=static_cast<std::uint32_t>(combined.nodes.size()-1),base=static_cast<std::uint32_t>(combined.nodes.size());
                        for (auto node:m_state.operation.rois[i].definition.nodes) {if (node.kind==RoiNodeKind::Union || node.kind==RoiNodeKind::Intersection || node.kind==RoiNodeKind::Difference) {node.left+=base;node.right+=base;}combined.nodes.push_back(std::move(node));}
                        combined.nodes.push_back({RoiNodeKind::Union,{},left,static_cast<std::uint32_t>(combined.nodes.size()-1)});
                    }
                    if (combined.source==m_request.definition.source) {const auto error=SetDefinition(std::move(combined));if (error!=RoiError::None) m_state.error=error;}
                }
            }
            StartPendingOperation();StartDisplay();
        }
    }
    struct VolumeWork {std::vector<RoiVolume::Input> inputs;std::uint64_t version=0;};
    // isSlicePass 标记只刷新 2D 切片的工作；调度优先于三维构网，避免 N 个 ROI
    // 同时勾选时后面的 ROI 的切片排在前面的大区域三维扫描之后。
    struct DisplayWork {RoiReadSnapshot read;DataSnapshot source;std::shared_ptr<const FeatureInternal::InputReads> readers;std::optional<DataRevisionRef> ref;std::uint64_t previewRevision=0;RegionMesh reuse;std::map<std::string,RoiPlane> planes;bool needs3D=false,isKnownEmpty=false,isSlicePass=false;std::optional<RoiSparseProjection::CapWork> cap;std::optional<VolumeWork> volume;};
    struct DisplayResult {RoiError error=RoiError::None;bool isEmpty=false;bool has3D=false;std::shared_ptr<const RoiSparseProjection::PreparedCaps> caps;std::shared_ptr<const RoiVolume::Product> volume;};
    struct DisplayBatch {std::string viewId;RoiPlane plane;vtkSmartPointer<vtkPolyData> mesh;RoiSparseProjection::GeometrySnapshot projection;};
    struct DisplayChannel {
        std::mutex mutex;std::condition_variable changed;std::deque<DisplayBatch> batches;
        std::map<std::string,RoiPlane> pendingPlanes;
    };
    struct VolumeBinding {std::shared_ptr<FeatureViewService> view;std::shared_ptr<RoiVolume::Effect> effect;DataRevisionRef source;};
    bool EnsureVolumeBindings(const DataRevisionRef& source){
        const auto views=m_views->GetViews(m_config.targetViews);
        std::vector<std::map<std::string,VolumeBinding>::iterator> attached;attached.reserve(views.size());bool found=false;
        const auto rollback=[&]()noexcept{for(auto it:attached){try{it->second.view->DetachRenderEffect(it->second.effect.get());}catch(...){}m_volumeBindings.erase(it);}attached.clear();};
        try{for(const auto& view:views){
            if(view.role!=HostRenderViewRole::Primary3D && view.role!=HostRenderViewRole::Composite3D)continue;
            auto port=m_views->GetFeaturePort(view.id);const auto stamp=port?port->GetRenderInputStamp():std::nullopt;if(!stamp || stamp->dataRevision!=source)continue;found=true;
            const auto existing=m_volumeBindings.find(view.id);if(existing!=m_volumeBindings.end() && existing->second.view==port && existing->second.source==source)continue;
            if(existing!=m_volumeBindings.end()){existing->second.view->DetachRenderEffect(existing->second.effect.get());m_volumeBindings.erase(existing);}
            auto effect=std::make_shared<RoiVolume::Effect>();
            auto inserted=m_volumeBindings.emplace(view.id,VolumeBinding{port,effect,source}).first;attached.push_back(inserted);
            if(!port->AttachRenderEffect(effect)){rollback();return false;}
        }}catch(...){rollback();throw;}
        return found;
    }
    void RefreshVolumes(){
        if(!m_volumeDirty)return;m_volumeDirty=false;++m_volumeVersion;
        if(m_displayRunning && m_displayRunning->volume)CancelDisplay();
        m_displayQueue.erase(std::remove_if(m_displayQueue.begin(),m_displayQueue.end(),[](const auto& work){return bool(work.volume);}),m_displayQueue.end());
        const auto graph=m_data->GetDataGraph();std::map<DataRevisionRef,std::vector<RoiVolume::Input>> groups;
        for(const auto& item:m_shown)if(item.second.isVisible && item.second.read && item.second.presentation.volumeEnabled && GetSourceVisible(item.second.source)){auto settings=item.second.presentation;if(!(item.second.hasCustomPresentation && item.second.presentation.hasExplicitColour)){if(item.second.presentation.isColourByObject)settings.colour=GetObjectColour(item.first);else if(m_highlightedRoi && *m_highlightedRoi==item.first)settings.colour=InteractionTheme::selected;}groups[item.second.source].push_back({item.second.read,settings});}
        for(auto it=m_volumeBindings.begin();it!=m_volumeBindings.end();){const auto stamp=it->second.view->GetRenderInputStamp();
            if(!stamp || stamp->dataRevision!=it->second.source || !groups.count(it->second.source)){it->second.view->DetachRenderEffect(it->second.effect.get());it->second.view->SetRenderNeeded();it=m_volumeBindings.erase(it);}else{it->second.effect->SetProduct({});it->second.view->SetRenderNeeded();++it;}}
        m_volumeEffectState.reset();
        for(const auto& group:groups){
            if(!EnsureVolumeBindings(group.first)){RenderInternal::EffectState failure;failure.status=RenderInternal::EffectStatus::Failed;failure.failureReason=RenderEffectFailure::Unsupported;failure.message="ROI volume effect slot is occupied or unavailable.";m_volumeEffectState=failure;continue;}
            DisplayWork work;work.source=m_data->GetData(graph,group.first);work.volume=VolumeWork{group.second,m_volumeVersion};std::vector<DataRevisionRef> refs{group.first};
            for(const auto& input:group.second){const auto deps=input.read->GetDependencies();refs.insert(refs.end(),deps.begin(),deps.end());}
            // The exact ROI revisions are retained as well as their underlying source dependencies.
            for(const auto& item:m_shown)if(item.second.source==group.first && item.second.isVisible && item.second.presentation.volumeEnabled)refs.push_back(item.first);
            auto started=FeatureInternal::StartInputReads(graph,refs,"roi-volume-display-reader");
            if(!started){RenderInternal::EffectState failure;failure.status=RenderInternal::EffectStatus::Failed;failure.failureReason=RenderEffectFailure::InputMismatch;failure.message="ROI volume input reader is unavailable.";m_volumeEffectState=failure;continue;}
            work.readers=std::make_shared<const FeatureInternal::InputReads>(std::move(*started));m_displayQueue.push_back(std::move(work));
            RenderInternal::EffectState pending;pending.status=RenderInternal::EffectStatus::Staged;pending.stagedRevision=m_volumeVersion;pending.isRenderPending=true;m_volumeEffectState=pending;
        }
    }
    RoiResult SetPresentation(const DataRevisionRef& ref,const RoiPresentationSettings& settings){
        RoiResult result;const auto graph=m_data->GetDataGraph();const auto descriptor=GetDraftDescriptor(graph,ref);
        if(!descriptor || descriptor->currentRevision!=ref){result.error=RoiError::RevisionConflict;return result;}
        if(!(settings.opacityScale>=0 && settings.opacityScale<=1) || std::any_of(settings.colour.begin(),settings.colour.end(),[](double v){return !(v>=0 && v<=1);})
            || (settings.boundary!=RoiBoundaryDisplay::Default && settings.boundary!=RoiBoundaryDisplay::AllOnTop && settings.boundary!=RoiBoundaryDisplay::Off)){result.error=RoiError::InvalidRequest;result.message="Invalid ROI presentation settings.";return result;}
        const auto data=m_data->GetData(graph,ref);const auto* geometry=data?dynamic_cast<const RoiGeometryPayload*>(data->payload.get()):nullptr;
        if(!geometry){result.error=RoiError::MissingInput;return result;}
        const auto source=geometry->GetDefinition().source;
        const auto sourceData=m_data->GetData(graph,source);const auto* image=sourceData?dynamic_cast<const ImageGrid3DPayload*>(sourceData->payload.get()):nullptr;
        if(settings.volumeEnabled && (!image || !image->GetValid() || image->GetComponentCount()!=1)){result.error=RoiError::UnsupportedRoi;result.message="ROI volume settings require a scalar image volume.";return result;}
        if(settings.volumeEnabled && !EnsureVolumeBindings(source)){
            // 区分“没有匹配当前源的 3D 视图”和“效果槽被占用”，便于定位整卷下的显示失败。
            bool matched=false;
            for(const auto& view:m_views->GetViews(m_config.targetViews)){
                if(view.role!=HostRenderViewRole::Primary3D && view.role!=HostRenderViewRole::Composite3D)continue;
                const auto port=m_views->GetFeaturePort(view.id);const auto stamp=port?port->GetRenderInputStamp():std::nullopt;
                if(stamp && stamp->dataRevision==source){matched=true;break;}
            }
            result.error=RoiError::Unavailable;
            result.message=matched?"ROI volume effect slot is occupied or unavailable; disable the current effect first."
                :"ROI volume effect requires a 3D view with the current source.";
            return result;}
        RoiRequest request;request.action=RoiAction::SetMetadata;request.expectedRoi=ref;request.expectedCatalogRevision=descriptor->catalogRevision;request.metadata=descriptor->metadata;request.metadata.presentation=settings;
        m_isPublishing=true;
        try{result=m_data->SetRoi(request);}catch(...){m_isPublishing=false;throw;}
        m_isPublishing=false;
        if(result.error!=RoiError::None){m_volumeDirty=true;RefreshVolumes();return result;}
        m_highlightedRoi=ref;RefreshShownHighlight();result.error=ShowRoi(ref,true);RefreshVolumes();StartDisplay();return result;
    }
    void CancelDisplay(){
        if(m_displayCancel)m_displayCancel->store(true);
        if(m_displayChannel)m_displayChannel->changed.notify_all();
    }
    void QueueDisplay(const RoiReadSnapshot& read,std::optional<DataRevisionRef> ref={},RegionMesh reuse={},bool slicePass=false)
    {
        if(!read)return;
        // 本次请求是否真的要求三维：运行中/队列中的无 3D 全量任务不能吞掉它。
        const auto& bindings=ref?m_shown.at(*ref).bindings:m_bindings;
        const bool needs3DRequested=!slicePass && std::any_of(bindings.begin(),bindings.end(),[&](const auto& binding){return binding.overlay->GetNeedsRegion3D(read);});
        const auto matches=[&](const DisplayWork& work){
            if(work.ref!=ref || work.read!=read || (!ref && work.previewRevision!=m_state.previewRevision))return false;
            const auto& bindings=ref?m_shown.at(*ref).bindings:m_bindings;std::size_t count=0;
            for(const auto& binding:bindings)if(binding.overlay->GetIsSlice()){++count;const auto plane=binding.overlay->GetSlicePlane();const auto found=work.planes.find(binding.viewId);if(found==work.planes.end() || found->second.origin!=plane.origin || found->second.normal!=plane.normal)return false;}
            const bool needs3D=std::any_of(bindings.begin(),bindings.end(),[&](const auto& binding){return binding.overlay->GetNeedsRegion3D(read);});
            return count==work.planes.size() && needs3D==work.needs3D;
        };
        // 运行中的全量工作可以就地接收切片平面变化；只刷新切片的工作不得吞掉
        // 同一 ROI 需要的三维工作，因此该快路径只对非“三维请求”开放。
        if(m_displayRunning && !m_displayCancel->load() && m_displayRunning->ref==ref && m_displayRunning->read==read
            && (ref || m_displayRunning->previewRevision==m_state.previewRevision)
            && (slicePass || !m_displayRunning->isSlicePass)
            && (!needs3DRequested || m_displayRunning->needs3D)){
            // 平面更新由同一个 worker 在块边界优先处理，不取消正在构建的三维结果。
            std::lock_guard<std::mutex> lock(m_displayChannel->mutex);
            for(const auto& binding:bindings)if(binding.overlay->GetIsSlice()){
                const auto plane=binding.overlay->GetSlicePlane();const auto found=m_displayRunning->planes.find(binding.viewId);
                if(found==m_displayRunning->planes.end() || found->second.origin!=plane.origin || found->second.normal!=plane.normal){
                    m_displayRunning->planes[binding.viewId]=plane;m_displayChannel->pendingPlanes[binding.viewId]=plane;}
            }return;
        }
        if(!ref && std::any_of(m_displayQueue.begin(),m_displayQueue.end(),matches))return;
        if(!ref){m_displayQueue.erase(std::remove_if(m_displayQueue.begin(),m_displayQueue.end(),[](const auto& w){return !w.ref && !w.volume;}),m_displayQueue.end());if(m_displayRunning && !m_displayRunning->ref && !m_displayRunning->volume && !m_displayRunning->cap)CancelDisplay();}
        else {
            // 每类工作各自去重：已有三维工作不再追加三维；切片刷新也只在没有
            // 待处理切片刷新时入队，但允许它排在三维工作之前先行上屏。
            // 需 3D 的请求只与“同样需要 3D”的现有全量工作去重；无 3D 的
            // 运行中/排队全量任务（例如只含切片的首轮）不得吞掉 3D 升级请求。
            const auto same=[&](const DisplayWork& w,bool want){return w.ref==ref && w.isSlicePass==want;};
            const auto sameFull=[&](const DisplayWork& w){return same(w,false) && (w.needs3D || !needs3DRequested);};
            if(slicePass ? std::any_of(m_displayQueue.begin(),m_displayQueue.end(),[&](const auto& w){return same(w,true);})
                : ((m_displayRunning && m_displayRunning->ref==ref && !m_displayRunning->isSlicePass
                        && !m_displayCancel->load() && (m_displayRunning->needs3D || !needs3DRequested))
                    || std::any_of(m_displayQueue.begin(),m_displayQueue.end(),sameFull)))return;
        }
        const auto graph=m_data->GetDataGraph();auto refs=read->GetDependencies();refs.push_back(read->GetSource());
        auto readers=FeatureInternal::StartInputReads(graph,refs,"roi-display-reader");if(!readers){if(ref)m_shown.at(*ref).displayError=RoiError::Unavailable;else{m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}return;}
        DisplayWork work{read,m_data->GetData(graph,read->GetSource()),std::make_shared<const FeatureInternal::InputReads>(std::move(*readers)),ref,m_state.previewRevision,std::move(reuse),{}};
        work.isSlicePass=slicePass;
        work.isKnownEmpty=std::any_of(bindings.begin(),bindings.end(),[&](const auto& binding){return binding.overlay->GetReadEmpty(read);});
        for(const auto& binding:bindings)if(binding.overlay->GetIsSlice())work.planes.emplace(binding.viewId,binding.overlay->GetSlicePlane());
        // 只刷新切片的工作不再重复三维构建；完整三维由紧随其后的全量工作负责。
        work.needs3D=needs3DRequested;
        m_displayQueue.push_back(std::move(work));if(!ref)m_state.displayStatus=RoiDisplayStatus::Updating;StartDisplay();
    }
    void StartDisplay()
    {
        if(m_isDetaching || m_future.valid() || m_pending || m_displayFuture.valid())return;
        m_capMailbox->Prune();if(m_displayQueue.empty() && m_capMailbox->pending.empty())return;
        if(!m_displayQueue.empty()){
            // 先跑所有待处理的 2D 切片刷新：大区域三维扫描再慢，也不会让其余
            // 已勾选 ROI 的切片排在它后面。
            auto pick=m_displayQueue.begin();
            for(auto it=m_displayQueue.begin();it!=m_displayQueue.end();++it)
                if(it->isSlicePass && !it->volume && !it->cap){pick=it;break;}
            m_displayRunning=std::move(*pick);m_displayQueue.erase(pick);
            // 排队期间游标可能已移动：启动时按叠加层当前平面重建切片平面集，
            // 避免用在入队时捕获的旧平面空扫一轮。
            if(m_displayRunning->ref){
                const auto found=m_shown.find(*m_displayRunning->ref);
                if(found!=m_shown.end()){
                    m_displayRunning->planes.clear();
                    for(const auto& binding:found->second.bindings)if(binding.overlay->GetIsSlice())m_displayRunning->planes.emplace(binding.viewId,binding.overlay->GetSlicePlane());
                }
            }
        }
        else{m_displayRunning=DisplayWork{};m_displayRunning->cap=std::move(m_capMailbox->pending.front());m_capMailbox->pending.pop_front();}
        m_displayCancel=std::make_shared<std::atomic<bool>>(false);const auto cancel=m_displayCancel;const std::weak_ptr<FeatureHostControl> host=m_host;
        const auto work=*m_displayRunning;
        m_displayChannel=std::make_shared<DisplayChannel>();const auto channel=m_displayChannel;
        m_displayProduct=std::make_shared<RegionProduct>();
        if(work.reuse && work.reuse->has3D){if(work.reuse->blocks)m_displayProduct->blocks=work.reuse->blocks;m_displayProduct->projection=work.reuse->projection;m_displayProduct->has3D=true;m_displayProduct->isEmpty=work.reuse->isEmpty;}
        std::packaged_task<DisplayResult()> task([work,cancel,channel,host]{
            const auto publish=[&](DisplayBatch batch){
                {std::unique_lock<std::mutex> lock(channel->mutex);
                    channel->changed.wait(lock,[&]{return cancel->load() || channel->batches.size()<8;});
                    if(cancel->load())throw RoiError::Cancelled;
                    channel->batches.push_back(std::move(batch));}
                NotifyOwner(host);
            };
            const auto updateSlices=[&]{std::map<std::string,RoiPlane> planes;
                {std::lock_guard<std::mutex> lock(channel->mutex);planes.swap(channel->pendingPlanes);}
                for(const auto& plane:planes)publish({plane.first,plane.second,RoiOverlay::BuildSlice(work.read,work.source,plane.second,cancel)});
            };
            try{
                if(work.volume){DisplayResult result;result.volume=RoiVolume::Prepare(work.source,work.volume->inputs,work.readers,work.volume->version,[&]{if(cancel->load())throw RoiError::Cancelled;});return result;}
                if(work.cap){const auto check=[&]{if(cancel->load() || !work.cap->lifetime || work.cap->lifetime->load())throw RoiError::Cancelled;};check();const auto result=work.cap->prepare(check);check();return DisplayResult{RoiError::None,false,false,result};}
                const auto bounds=work.read->GetBounds();if(work.isKnownEmpty || bounds[0]>bounds[1] || bounds[2]>bounds[3] || bounds[4]>bounds[5])return DisplayResult{RoiError::None,true,work.needs3D};
                // 切片分别交付；没有三维视图时不扫描/构建三维边界。
                for(const auto& plane:work.planes)publish({plane.first,plane.second,RoiOverlay::BuildSlice(work.read,work.source,plane.second,cancel)});
                if(work.needs3D){
                    if(work.reuse && work.reuse->has3D)return DisplayResult{RoiError::None,work.reuse->isEmpty,true};
                    const bool empty=BuildRegion(work.read,work.source,cancel,[&](auto mesh){publish({{},{},std::move(mesh)});},updateSlices,[&](auto geometry){DisplayBatch batch;batch.projection=std::move(geometry);publish(std::move(batch));},work.readers);
                    updateSlices();
                    return DisplayResult{RoiError::None,empty,true};
                }
                // 切片未相交不代表正式区域为空。
                return DisplayResult{RoiError::None,work.reuse?work.reuse->isEmpty:false,work.reuse?work.reuse->has3D:false};
            }catch(RoiError error){return DisplayResult{error,{}};}catch(const std::bad_alloc&){return DisplayResult{RoiError::TooLarge,{}};}catch(...){return DisplayResult{RoiError::Unavailable,{}};}
        });
        m_displayFuture=task.get_future();
        m_workerFinishing=std::make_shared<std::atomic<bool>>(false);const auto finishing=m_workerFinishing;
        try {
            m_worker=std::thread([task=std::move(task),host,finishing]() mutable {
                task();
                finishing->store(true);
                NotifyOwner(host);
            });
        }
        catch(...){const auto ref=m_displayRunning->ref;m_displayFuture={};m_displayRunning.reset();
            if(work.cap){try{work.cap->publish({},RoiError::Unavailable);}catch(...){}return;}
            if(ref)m_shown.at(*ref).displayError=RoiError::Unavailable;
            if(!ref || !m_state.hasDraft){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}}
    }
    void PollDisplay()
    {
      try {
        if(!m_displayFuture.valid() || !m_displayRunning)return;
        if(m_displayRunning->volume){
            if(!PollWorker())return;const auto work=*m_displayRunning;DisplayResult result;try{result=m_displayFuture.get();}catch(...){result.error=RoiError::Unavailable;}
            if(m_worker.joinable())m_worker.join();m_workerFinishing.reset();m_displayRunning.reset();m_displayChannel.reset();m_displayProduct.reset();
            if(work.volume->version==m_volumeVersion){
                if(result.error==RoiError::None && result.volume){for(auto& item:m_volumeBindings)if(item.second.source==result.volume->source){item.second.effect->SetProduct(result.volume);item.second.view->SetRenderNeeded();}}
                else if(result.error!=RoiError::Cancelled){RenderInternal::EffectState failure;failure.status=RenderInternal::EffectStatus::Failed;failure.failureReason=result.error==RoiError::TooLarge?RenderEffectFailure::ResourceLimit:RenderEffectFailure::InputMismatch;failure.message=result.error==RoiError::UnsupportedRoi?"ROI source coordinates cannot meet the float texture precision requirement.":"ROI volume mask preparation failed ("+std::to_string(int(result.error))+").";if(result.error==RoiError::UnsupportedRoi)failure.failureReason=RenderEffectFailure::PrecisionNotMet;m_volumeEffectState=failure;}
            }
            StartPendingOperation();StartDisplay();return;
        }
        if(m_displayRunning->cap){
            if(!PollWorker())return;auto cap=std::move(*m_displayRunning->cap);DisplayResult result;try{result=m_displayFuture.get();}catch(const std::bad_alloc&){result.error=RoiError::TooLarge;}catch(...){result.error=RoiError::Unavailable;}
            if(m_worker.joinable())m_worker.join();m_workerFinishing.reset();m_displayRunning.reset();m_displayChannel.reset();m_displayProduct.reset();
            if(cap.lifetime && !cap.lifetime->load()){
                if(result.error==RoiError::Cancelled){const auto newer=std::find_if(m_capMailbox->pending.begin(),m_capMailbox->pending.end(),[&](const auto& queued){return queued.lifetime==cap.lifetime;});if(newer==m_capMailbox->pending.end())try{m_capMailbox->Push(cap);}catch(const std::bad_alloc&){cap.publish({},RoiError::TooLarge);}catch(...){cap.publish({},RoiError::Unavailable);}}
                else try{cap.publish(std::move(result.caps),result.error);}catch(...){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}
            }
            StartPendingOperation();StartDisplay();return;
        }
        const auto work=*m_displayRunning;
        const auto current=[&]{
            if(m_displayCancel->load())return false;
            if(!work.ref)return m_state.hasDraft && work.previewRevision==m_state.previewRevision && work.read==m_state.preview && GetDraftCurrent();
            const auto found=m_shown.find(*work.ref);return found!=m_shown.end() && found->second.isVisible && found->second.read==work.read && GetSourceVisible(work.read->GetSource());
        };
        if(!current())CancelDisplay();
        // 仅在有实际新批次或完成状态时复制指针表；旧快照及块内容不变。
        bool copied=false;const auto mutableCandidate=[&]{if(copied)return;m_displayProduct=std::make_shared<RegionProduct>(*m_displayProduct);m_displayProduct->blocks=std::make_shared<std::vector<vtkSmartPointer<vtkPolyData>>>(*m_displayProduct->blocks);copied=true;};
        bool changed=false,more=false;
        // 每 tick 至多四批；生产者最多保留八批，取消可唤醒等待中的生产者。
        for(unsigned count=0;count<4;++count){
            DisplayBatch batch;{std::lock_guard<std::mutex> lock(m_displayChannel->mutex);
                if(m_displayChannel->batches.empty())break;
                batch=std::move(m_displayChannel->batches.front());m_displayChannel->batches.pop_front();}
            m_displayChannel->changed.notify_one();
            if(!current())continue;
            mutableCandidate();
            if(batch.projection)m_displayProduct->projection=std::move(batch.projection);
            else if(batch.viewId.empty())m_displayProduct->blocks->push_back(std::move(batch.mesh));
            else m_displayProduct->slices[batch.viewId]={batch.plane,std::move(batch.mesh)};
            changed=true;
        }
        const bool workerReady=PollWorker();bool finished=false;
        {std::lock_guard<std::mutex> lock(m_displayChannel->mutex);more=!m_displayChannel->batches.empty();
            // 与生产者入队互斥地检查 EOF，避免检查空队列后又入队最后一批。
            finished=!more && workerReady;}
        DisplayResult result;
        if(finished){try{result=m_displayFuture.get();}catch(...){result.error=RoiError::Unavailable;}
            if(m_worker.joinable())m_worker.join();m_workerFinishing.reset();
            if(current()){
                mutableCandidate();
                m_displayProduct->isComplete=result.error==RoiError::None;m_displayProduct->has3D=result.has3D;m_displayProduct->isEmpty=result.isEmpty;
                if(result.error!=RoiError::None && !m_displayProduct->has3D)m_displayProduct->blocks->clear();
                changed=true;
            }
        }
        if(changed && current()){
            if(work.ref){auto& shown=m_shown.at(*work.ref);shown.mesh=m_displayProduct;
                if(finished)shown.displayError=result.error;
                for(auto& binding:shown.bindings){const auto stamp=binding.view->GetRenderInputStamp();
                    if(stamp && stamp->dataRevision==shown.source){binding.overlay->SetRegion(shown.mesh,shown.read,shown.isVisible,false,binding.viewId);(void)binding.view->SetRenderNeeded();}}
                if(finished && result.error!=RoiError::None && !m_state.hasDraft){m_state.displayError=result.error;m_state.displayStatus=RoiDisplayStatus::Failed;}
            }else{m_draftMesh=m_displayProduct;m_draftMeshRead=work.read;
                if(finished){m_state.displayError=result.error;m_state.displayStatus=result.error!=RoiError::None?RoiDisplayStatus::Failed:result.isEmpty?RoiDisplayStatus::Empty:RoiDisplayStatus::Displayed;}
                try{(void)SetProjection();}catch(...){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;CancelDisplay();}
            }
        }
        if(more && m_host)(void)m_host->SendWorkAvailable();
        if(finished){
            m_displayRunning.reset();m_displayChannel.reset();m_displayProduct.reset();
            // 计算启动/清草稿/换档会 CancelDisplay 临时打断显示；被取消的正式
            // ROI 显示任务不得就此丢失。ROI 仍勾选、源仍可见而网格仍未完成时，
            // 按当前读取重新入队（显式隐藏/源不可见会由下面的状态检查排除）。
            StartPendingOperation();
            if(work.ref && !m_isDetaching && m_state.isAttached
                && (result.error==RoiError::None || result.error==RoiError::Cancelled)){
                const auto found=m_shown.find(*work.ref);
                // 用当前绑定实时判定 3D 需求：运行中的工作可能早于新增 3D 视图。
                const bool needs3DNow=found!=m_shown.end() && std::any_of(found->second.bindings.begin(),found->second.bindings.end(),
                    [&](const auto& binding){return binding.overlay->GetNeedsRegion3D(found->second.read);});
                if(found!=m_shown.end() && found->second.isVisible && found->second.read
                    && found->second.displayError==RoiError::None
                    && (!found->second.mesh || !found->second.mesh->isComplete
                        || (needs3DNow && !found->second.mesh->isEmpty && !found->second.mesh->has3D))
                    && GetSourceVisible(found->second.read->GetSource()))
                    QueueDisplay(found->second.read,*work.ref);
            }
            StartDisplay();
        }
      }catch(RoiError error){FailDisplay(error);}
       catch(const std::bad_alloc&){FailDisplay(RoiError::TooLarge);}
       catch(...){FailDisplay(RoiError::Unavailable);}
    }
    void FailDisplay(RoiError error){
        CancelDisplay();if(!m_displayRunning)return;const auto& work=*m_displayRunning;
        if(work.cap){try{work.cap->publish({},error);}catch(...){}return;}
        if(work.ref){const auto found=m_shown.find(*work.ref);if(found!=m_shown.end()){
            found->second.displayError=error;for(const auto& binding:found->second.bindings)if(!binding.overlay->GetIsSlice()){binding.overlay->SetRegionVisible(false);(void)binding.view->SetRenderNeeded();}}}
        else if(m_state.hasDraft && work.previewRevision==m_state.previewRevision){m_state.displayError=error;m_state.displayStatus=RoiDisplayStatus::Failed;
            for(const auto& binding:m_bindings)if(!binding.overlay->GetIsSlice()){binding.overlay->SetRegionVisible(false);(void)binding.view->SetRenderNeeded();}}
        if(!m_displayFuture.valid()){m_displayRunning.reset();m_displayChannel.reset();m_displayProduct.reset();}
    }
    std::optional<RoiDescriptor> GetDraftDescriptor(const DataGraphSnapshot& graph,const DataRevisionRef& ref) const
    {
        const auto binding=m_data->GetDataBinding(graph,roiCatalogBinding);const auto data=binding && binding->target?m_data->GetData(graph,*binding->target):DataSnapshot{};
        const auto* catalog=data?dynamic_cast<const RoiCatalogPayload*>(data->payload.get()):nullptr;if(!catalog)return {};
        const auto found=std::find_if(catalog->GetEntries().begin(),catalog->GetEntries().end(),[&](const auto& e){return e.geometry.entityId==ref.entityId;});if(found==catalog->GetEntries().end())return {};
        return RoiDescriptor{ref,found->geometry,m_request.definition,found->metadata,binding->revision};
    }
    // Commit-time request updates shared by the sync and async entry points.
    // Applying them before a deferred admission keeps metadata/output/selection
    // in the same order as the synchronous commit case.
    RoiError ApplyCommitRequest(const RoiEditingRequest& request)
    {
        if(request.output){const auto error=GetOutputError(*request.output);if(error!=RoiError::None)return error;}
        if(request.draft){const auto& metadata=request.draft->metadata;
            if(metadata.name.empty() || metadata.name.size()>256 || metadata.group.size()>256 || metadata.description.size()>4096)return RoiError::InvalidRequest;}
        if (request.primitive) {
            const auto previousSelection=m_selection;
            if (request.selection) m_selection=*request.selection;
            const auto error=SetSelection(*request.primitive);
            if (error!=RoiError::None) { m_selection=previousSelection; return error; }
        }
        if(request.output)(void)SetOutput(*request.output);
        if(request.draft)SetMetadata(request.draft->metadata);
        return RoiError::None;
    }
    RoiResult CommitDraft()
    {
        RoiResult result;result.error=RoiError::InvalidRequest;
        if (!m_state.hasDraft || m_state.isDragging || GetHasPendingPolygon()) return result;
        // No deferred save serial: without a prepared candidate the commit is
        // rejected instead of waiting for a public result replay.
        if (m_state.isComputing) {result.error=RoiError::Unavailable;return result;}
        if(m_request.expectedSourceBinding){const auto current=m_data->GetDataBinding(m_data->GetDataGraph(),m_request.expectedSourceBinding->name);if(!current || current->revision!=m_request.expectedSourceBinding->revision || current->target!=m_request.expectedSourceBinding->target){result.error=RoiError::RevisionConflict;return result;}}
        m_isPublishing=true;
        std::vector<RoiDescriptor> outputs;
        try {
            if (m_operation) {
                if (m_state.operation.error!=RoiError::None) {m_isPublishing=false;result.error=m_state.operation.error;return result;}
                if (!m_operationCandidate || !m_data) {m_isPublishing=false;result.error=RoiError::Unavailable;return result;}
                auto* operationPort=FeatureInternal::GetRoiOperationPort(*m_data);
                if (!operationPort) {m_isPublishing=false;result.error=RoiError::Unavailable;return result;}
                // Commit only the opaque candidate prepared for this request; the
                // public RoiOperationResult in m_state.operation is never reused
                // to rebuild commit state.
                auto committed=operationPort->CommitRoiOperation(*m_operation,m_operationCandidate);
                result.error=committed.error;result.commitId=committed.commitId;
                if (!committed.rois.empty()) result.roi=committed.rois.front();
                outputs=std::move(committed.rois);
            } else if(m_request.action==RoiAction::SetGeometry && m_request.expectedRoi){
                const auto graph=m_data->GetDataGraph();
                const auto descriptor=GetDraftDescriptor(graph,*m_request.expectedRoi);
                if(!descriptor || descriptor->currentRevision!=*m_request.expectedRoi)result.error=RoiError::RevisionConflict;
                else{
                    const auto stored=m_data->GetRoi(graph,*m_request.expectedRoi,m_request.definition.source);
                    if(stored.error!=RoiError::None || !stored.roi)
                        result.error=stored.error==RoiError::None?RoiError::Unavailable:stored.error;
                    else if(SameDefinition(m_request.definition,stored.roi->GetDefinition())){
                        auto request=m_request;request.action=RoiAction::SetMetadata;request.definition={};
                        request.expectedSourceBinding.reset();request.inputs.clear();request.provenance.reset();
                        if(request.metadata.name.empty())request.metadata=descriptor->metadata;
                        result=m_data->SetRoi(request);
                    }else result=m_data->SetRoi(m_request);
                }
            }else result=m_data->SetRoi(m_request);
        } catch (...) {m_isPublishing=false;throw;}
        m_isPublishing=false;
        if (result.error==RoiError::None) {
            m_operationCandidate.reset();
            m_operationReaders.reset();
            if (result.roi) {m_state.committedRoi=result.roi->revision;m_highlightedRoi=result.roi->revision;RefreshShownHighlight();}
            if (!m_operation && result.roi) outputs.push_back(*result.roi);
            (void)ClearDraft();
            // A successful commit satisfies any pending deferred commit request;
            // it terminates as superseded exactly once, after the draft is gone.
            CancelCommitCompletion();
            for(const auto& roi:outputs)try{(void)ShowRoi(roi.revision,true);}catch(...){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}
        }return result;
    }
    void QueueSliceUpdates(){
        if(m_state.hasDraft && m_draftMesh && std::any_of(m_bindings.begin(),m_bindings.end(),[](const auto& binding){return binding.overlay->GetSliceDirty();}))QueueDisplay(m_state.preview,{},m_draftMesh);
        for(const auto& item:m_shown)if(item.second.read && item.second.mesh && item.second.displayError==RoiError::None && std::any_of(item.second.bindings.begin(),item.second.bindings.end(),[](const auto& binding){return binding.overlay->GetSliceDirty();}))QueueDisplay(item.second.read,item.first,item.second.mesh,/*slicePass=*/true);
    }
    bool PollWorker()
    {
        // future 就绪不包含完成通知/捕获资源的收尾；其零时等待本身也可能等待内部锁。
        // Windows 线程句柄的零等待只观察实际退出，确认后 get/join 不再等待任何业务工作。
        const bool ready=!m_worker.joinable() || WaitForSingleObject(m_worker.native_handle(),0)==WAIT_OBJECT_0;
        // 最后一次通知可能先于线程退出被消费；只在退出收尾阶段补排 tick，计算期间不轮询。
        if(!ready && m_workerFinishing && m_workerFinishing->load())NotifyOwner(m_host);
        return ready;
    }
    bool StopWork()
    {
        if(m_cancel)m_cancel->store(true);
        CancelDisplay();m_capMailbox->pending.clear();
        if(!PollWorker())return false;
        if(m_future.valid())try{(void)m_future.get();}catch(...){}
        if(m_displayFuture.valid())try{(void)m_displayFuture.get();}catch(...){}
        m_operationCandidate.reset();m_operationReaders.reset();
        if(m_worker.joinable())m_worker.join();m_workerFinishing.reset();
        m_displayRunning.reset();m_displayChannel.reset();m_displayProduct.reset();
        return true;
    }
    bool ClearDraft()
    {
        if (m_owner!=std::thread::id{} && m_owner!=std::this_thread::get_id()) return false;
        CancelControlGesture(false);
        CancelDrawing(false);m_drawing.reset();
        m_state.pickedSeed.reset();
        m_sliceProjectionPending=false;
        ++m_serial;if (m_cancel) m_cancel->store(true);
        if(m_displayRunning && m_displayRunning->volume)m_volumeDirty=true;
        CancelDisplay();
        // 先失效逻辑草稿；在途结果及读取租约留到 tick 或 Detach 重试确认线程退出后回收。
        m_displayQueue.erase(std::remove_if(m_displayQueue.begin(),m_displayQueue.end(),[](const auto& w){return !w.ref && !w.volume;}),m_displayQueue.end());
        m_pending.reset();m_operation.reset();m_operationApplied=false;m_operationCandidate.reset();m_operationReaders.reset();m_state.operation={};m_state.isComputing=false;m_state.isSaving=false;
        if (m_widget) {
            m_widget->RemoveAllObservers(); m_widget->Off(); m_widget->SetInteractor(nullptr);
            m_widget=nullptr; m_representation=nullptr;
        }
        for(auto& binding:m_controlWidgets)if(binding.widget){binding.widget->SetEnabled(false);binding.widget.reset();}
        m_controlWidgets.clear();
        try { if (m_reference) (void)m_reference->SetInteracting({"roi-editing","box"},false); } catch (...) {}
        m_state.isDragging=false; m_nativeInputActive=false; m_isDragCancelled=false;
        for (auto& binding:m_bindings) {
            binding.service->RemoveOverlay(binding.overlay);
            try { (void)binding.view->SetRenderNeeded(); } catch (...) {}
        }
        m_bindings.clear(); m_state.hasDraft=false; m_state.draft.reset(); m_request={}; m_reference.reset();m_referenceViewId.clear();
        m_state.preview.reset();m_draftReaders.reset();m_draftMesh.reset();m_draftMeshRead.reset();m_history.clear();m_redo.clear();m_state.undoCount=m_state.redoCount=0;
        if(m_host)(void)m_host->SetInputOwner("roi-editing",false);
        return true;
    }
    void ClearCommitted()
    {
        for (auto& item:m_shown) for (auto& binding:item.second.bindings) {binding.service->RemoveOverlay(binding.overlay);try {(void)binding.view->SetRenderNeeded();}catch (...) {}}
        m_shown.clear();
        for(auto& item:m_volumeBindings){item.second.view->DetachRenderEffect(item.second.effect.get());item.second.view->SetRenderNeeded();}m_volumeBindings.clear();m_volumeEffectState.reset();
        m_displayQueue.clear();
    }
    bool GetSourceVisible(const DataRevisionRef& ref) const
    {
        const auto data=m_data->GetData(m_data->GetDataGraph(),ref);if(!data)return false;
        if(GetDataEntityIdValid(data->lifetimeScope)){const auto lifetime=DataInternal::RevisionLifetime::Get(data);if(!lifetime || !lifetime->GetIsPublished())return false;}
        for(const auto& view:m_views->GetViews(m_config.targetViews)){const auto port=m_views->GetFeaturePort(view.id);const auto stamp=port?port->GetRenderInputStamp():std::nullopt;if(stamp && stamp->dataRevision==ref)return true;}return false;
    }
    void SetCommittedCurrent()
    {
        const auto graph=m_data->GetDataGraph();const auto binding=m_data->GetDataBinding(graph,roiCatalogBinding);
        const auto catalogData=binding && binding->target?m_data->GetData(graph,*binding->target):DataSnapshot{};
        const auto* catalog=catalogData?dynamic_cast<const RoiCatalogPayload*>(catalogData->payload.get()):nullptr;
        std::vector<DataRevisionRef> restore;
        for(auto it=m_shown.begin();it!=m_shown.end();){
            auto& item=it->second;const bool exists=catalog && std::any_of(catalog->GetEntries().begin(),catalog->GetEntries().end(),[&](const auto& e){return e.geometry.entityId==it->first.entityId;});
            const bool sourceVisible=GetSourceVisible(item.source);bool current=exists && sourceVisible;for(const auto& b:item.bindings){const auto stamp=b.view->GetRenderInputStamp();if(!stamp || stamp->dataRevision!=item.source)current=false;}
            if(!current){for(auto& b:item.bindings){b.service->RemoveOverlay(b.overlay);(void)b.view->SetRenderNeeded();}item.bindings.clear();item.mesh.reset();}
            if(!exists){m_volumeDirty=true;it=m_shown.erase(it);continue;}
            const auto entry=std::find_if(catalog->GetEntries().begin(),catalog->GetEntries().end(),[&](const auto& e){return e.geometry.entityId==it->first.entityId;});
            const auto settings=entry->metadata.presentation.value_or(RoiPresentationSettings{});
            const bool custom=entry->metadata.presentation.has_value();
            if(settings.volumeEnabled!=item.presentation.volumeEnabled || settings.colour!=item.presentation.colour
                || settings.opacityScale!=item.presentation.opacityScale || settings.boundary!=item.presentation.boundary
                || settings.isColourByObject!=item.presentation.isColourByObject
                || settings.hasExplicitColour!=item.presentation.hasExplicitColour || custom!=item.hasCustomPresentation){
                item.presentation=settings;item.hasCustomPresentation=custom;m_volumeDirty=true;
                for(auto& b:item.bindings){b.overlay->SetBoundaryMode(settings.boundary);ApplyPresentation(*b.overlay,it->first,item);}
            }
            if(!current && item.presentation.volumeEnabled)m_volumeDirty=true;
            if(item.isVisible && sourceVisible && item.displayError==RoiError::None)for(const auto& view:m_views->GetViews(m_config.targetViews)){const auto port=m_views->GetFeaturePort(view.id);const auto stamp=port?port->GetRenderInputStamp():std::nullopt;if(stamp && stamp->dataRevision==item.source && std::none_of(item.bindings.begin(),item.bindings.end(),[&](const auto& b){return b.view==port;})){restore.push_back(it->first);break;}}
            if(!sourceVisible)item.read.reset();
            ++it;
        }
        m_displayQueue.erase(std::remove_if(m_displayQueue.begin(),m_displayQueue.end(),[&](const auto& work){return work.ref && !GetSourceVisible(work.read->GetSource());}),m_displayQueue.end());
        if(m_displayRunning && m_displayRunning->ref && !GetSourceVisible(m_displayRunning->read->GetSource()))CancelDisplay();
        for(const auto& ref:restore)(void)ShowRoi(ref,true);
    }
    void RefreshSelectedSections(){
        std::array<std::optional<RoiSectionPlane>,3> planes;
        for(const auto& binding:m_bindings){const int slot=binding.overlay->GetSliceSlot();if(slot>=0 && !planes[slot])planes[slot]=RoiSectionPlane{binding.viewId,binding.overlay->GetSlicePlane(),binding.overlay->GetSlicePlaneVersion()};}
        const auto& read = m_draftMesh && m_state.isDragging ? m_draftMeshRead : m_state.preview;
        for(const auto& binding:m_bindings)if(binding.overlay->SetSelectedSections(m_draftMesh,read,planes,m_state.hasDraft && m_state.isVisible))
            (void)binding.view->SetRenderNeeded();
    }
    bool CanUseBoxWidget() const
    {
        return m_widget && m_state.hasDraft && m_state.isVisible && !m_state.isComputing
            && (!m_drawing || *m_drawing==RoiDrawingMode::EditControlPoint)
            && (m_tool.shape==RoiShape::Box || m_tool.shape==RoiShape::Ellipsoid)
            && m_toolNodeIndex<m_request.definition.nodes.size()
            && m_request.definition.nodes[m_toolNodeIndex].kind==RoiNodeKind::Primitive
            && m_request.definition.nodes[m_toolNodeIndex].primitive.shape==m_tool.shape;
    }
    bool HasAnalyticDraftProjection() const
    {
        const auto& nodes = m_request.definition.nodes;
        if (nodes.size() != 1 || nodes.front().kind != RoiNodeKind::Primitive) return false;
        switch (nodes.front().primitive.shape) {
        case RoiShape::Box:
        case RoiShape::Sphere:
        case RoiShape::Cylinder:
        case RoiShape::Ellipsoid:
        case RoiShape::Cone:
        case RoiShape::RoundedRectangle:
        case RoiShape::EllipticCylinder:
            return std::none_of(m_bindings.begin(), m_bindings.end(),
                [](const auto& binding) { return binding.overlay->GetHasValidity(); });
        default:
            return false;
        }
    }
    void SetOverlayProjection(const Binding& binding)
    {
        const bool isSlice=binding.overlay->GetIsSlice();
        // 控制点默认显示（条件 B）：选中且有可编辑图元时显示 handles，不要求先进入 EditControlPoint；
        // 活动点仍只在拖动且工具为控制点时生效。被动草稿仍只画投影边界。
        // 3D 编辑会话由专门手柄绘制，覆盖层点集在对应 3D 视图不重复显示。
        const bool showHandles=m_state.isVisible && m_toolNodeIndex<m_request.definition.nodes.size()
            && m_request.definition.nodes[m_toolNodeIndex].kind==RoiNodeKind::Primitive
            && m_request.definition.nodes[m_toolNodeIndex].primitive.shape==m_tool.shape;
        const bool spatial=HasSpatialControlPoints(m_tool);
        const bool native=CanUseBoxWidget() && binding.viewId==m_referenceViewId;
        const bool useWidgetHandles=showHandles && m_drawing==RoiDrawingMode::EditControlPoint
            && !isSlice && HasControlWidget(binding.viewId) && spatial;
        const bool inView=spatial || (m_tool.shape==RoiShape::ProjectedContour
            ? !isSlice : isSlice);
        binding.overlay->SetHandles(m_tool,showHandles && inView && !native && !useWidgetHandles,m_state.isDragging && m_drawing==RoiDrawingMode::EditControlPoint?m_controlIndex:SIZE_MAX);
        if(m_state.isDragging && showHandles && m_tool.shape==RoiShape::HalfSpace
            && m_request.definition.nodes.size()==1 && !isSlice && !binding.overlay->GetHasValidity())
            binding.overlay->SetPrimitive(m_tool,m_state.isVisible,true,m_state.preview);
        else if (m_state.isDragging && HasAnalyticDraftProjection())
            binding.overlay->SetPrimitive(m_request.definition.nodes.front().primitive, m_state.isVisible, true, m_state.preview);
        else if (m_draftMesh) {
            const auto& read = m_state.isDragging ? m_draftMeshRead : m_state.preview;
            binding.overlay->SetRegion(m_draftMesh, read, m_state.isVisible, true, binding.viewId);
        } else if(m_state.displayStatus==RoiDisplayStatus::Displayed)binding.overlay->SetPrimitive(m_request.definition.nodes.front().primitive,m_state.isVisible,true,m_state.preview);
        else binding.overlay->SetRegionVisible(false);
        binding.overlay->SetHighlightState(RoiEditingInternal::HighlightState::Interactive);
        (void)binding.view->SetRenderNeeded();
    }
    void SetPendingSliceProjection()
    {
        m_sliceProjectionPending=false;
        m_nextSliceProjection=std::chrono::steady_clock::now()+std::chrono::milliseconds(50);
        // The gesture already updated the 3D overlays and widgets. A slice
        // deadline only publishes the slice state and any changed 3D sections.
        for(const auto& binding:m_bindings)
            if(binding.overlay->GetIsSlice())SetOverlayProjection(binding);
        RefreshSelectedSections();
    }
    bool SetProjection()
    {
        if (!m_state.hasDraft || !m_reference) {
            for(auto& binding:m_controlWidgets)if(binding.widget)binding.widget->SetEnabled(false);
            return false;
        }
        if (!GetReferenceLeaseReady()) return false;
        const auto matrix=m_reference->GetModelToWorld();
        if (!matrix || !GetMatrixValid(*matrix)) {
            CancelControlGesture(true);
            m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;
            if(m_widget)m_widget->SetEnabled(0);
            for(auto& binding:m_controlWidgets)if(binding.widget)binding.widget->SetEnabled(false);
            for(auto& binding:m_bindings){binding.overlay->SetHandles(m_tool,false);binding.overlay->SetRegionVisible(false);(void)binding.view->SetRenderNeeded();}
            return false;
        }
        if (m_state.isDragging && *matrix!=m_displayMatrix) {
            if(m_controlDragActive) CancelControlGesture(true);
            else if(!m_drawView.empty())CancelDrawing(true);
            else {
                m_state.isDragging=false; m_isDragCancelled=true;
                m_tool.localToSource=m_dragStart;(void)SetDefinition(m_dragDefinition);
                (void)m_reference->SetInteracting({"roi-editing","box"},false);
            }
        }
        if(m_state.displayError==RoiError::Unavailable)m_geometryDirty=true;
        m_displayMatrix=*matrix;
        vtkNew<vtkMatrix4x4> display; display->DeepCopy(matrix->data());
        vtkNew<vtkMatrix4x4> box; box->DeepCopy(m_tool.localToSource.data());
        vtkNew<vtkMatrix4x4> world; vtkMatrix4x4::Multiply4x4(display,box,world);
        vtkNew<vtkTransform> transform; transform->SetMatrix(world);
        if (m_widget) {
            SetWidgetBindings();
            if (!m_state.isDragging) m_representation->SetTransform(transform);
            const bool boxEditable = CanUseBoxWidget();
            m_representation->SetEllipsoidShape(boxEditable && m_tool.shape==RoiShape::Ellipsoid);
            m_widget->SetEnabled(boxEditable?1:0);
        }
        if (m_geometryDirty) {
            m_state.displayError=RoiError::None;
            if (m_state.isDragging) {
                // 交互降质量：拖动中不重建区域（整卷上单次可达上百毫秒），保留上一帧网格/轮廓；
                // 释放时再补一次完整区域，拖动帧只更新手柄与已投影轮廓。
                if (!m_draftMesh) m_state.displayStatus=RoiDisplayStatus::Updating;
            } else {
            m_draftMesh.reset();
            m_draftMeshRead.reset();
            const auto bounds=m_state.preview->GetBounds();const bool emptyBounds=bounds[0]>bounds[1] || bounds[2]>bounds[3] || bounds[4]>bounds[5] || std::any_of(m_bindings.begin(),m_bindings.end(),[&](const auto& binding){return binding.overlay->GetReadEmpty(m_state.preview);});
            if(emptyBounds){m_draftMesh=std::make_shared<const RegionProduct>(RegionProduct{{},{},true});m_draftMeshRead=m_state.preview;m_state.displayStatus=RoiDisplayStatus::Empty;}
            else if (!HasAnalyticDraftProjection()) {
                m_state.displayStatus=RoiDisplayStatus::Updating;QueueDisplay(m_state.preview);
            }else m_state.displayStatus=RoiDisplayStatus::Displayed;
            m_geometryDirty=false;
            }
        }
        const auto now=std::chrono::steady_clock::now();
        const bool refreshSlices=!m_state.isDragging || now>=m_nextSliceProjection;
        m_sliceProjectionPending=!refreshSlices;
        if(refreshSlices)m_nextSliceProjection=now+std::chrono::milliseconds(50);
        else m_projectionWake->Schedule(m_nextSliceProjection);
        for (auto& binding:m_bindings) {
            if(binding.overlay->GetIsSlice() && !refreshSlices)continue;
            SetOverlayProjection(binding);
        }
        UpdateControlWidgets();
        if(refreshSlices)RefreshSelectedSections();
        return true;
    }
    void SetWidgetBindings() {
        if(!m_widget||m_state.isDragging||m_nativeInputActive||!m_views)return;
        const auto input=m_views->GetInputView(m_config.referenceView);
        const auto host=m_host;if(!input||!host)return;
        FeatureSupport::SetWidgetBindings(m_widget,host->GetInputBindings(input->view.id),{
            {"roi.box.select.drag",vtkWidgetEvent::Select},{"roi.box.translate.drag",vtkWidgetEvent::Translate},
            {"roi.box.translate.shift",vtkWidgetEvent::Translate},{"roi.box.scale.drag",vtkWidgetEvent::Scale},
            {"roi.box.translate.ctrl",vtkWidgetEvent::Translate}});
    }
    bool FinishBoxGesture() {
        if(!m_reference||!m_reference->SetInteracting({"roi-editing","box"},false))return false;
        const bool applied=!m_isDragCancelled;
        m_nativeInputActive=false;m_state.isDragging=false;m_isDragCancelled=false;
        if(applied && !SameDefinition(m_request.definition,m_dragDefinition))SetHistory();
        SetWidgetBindings();return true;
    }
    InteractionResult OnBoxInput(const InteractionEvent& event) {
        const bool isPress=event.eventKind==InteractionEventKind::PrimaryPress||event.eventKind==InteractionEventKind::SecondaryPress||event.eventKind==InteractionEventKind::MiddlePress;
        if(isPress) {
            const auto matrix=m_reference?m_reference->GetModelToWorld():std::nullopt;
            if(!matrix||!GetMatrixValid(*matrix)||!m_reference->SetInteracting({"roi-editing","box"},true))return {true,true,false};
            m_nativeInputActive=true;m_state.isDragging=true;m_isDragCancelled=false;m_displayMatrix=*matrix;
            m_dragStart=m_tool.localToSource;m_dragDefinition=m_request.definition;return {true,false,true};
        }
        if(event.eventKind!=InteractionEventKind::Cancel)return {true,false,true};
        const bool active=m_nativeInputActive||m_state.isDragging;
        if(m_state.isDragging) {
            const auto previous=m_tool.localToSource;
            m_tool.localToSource=m_dragStart;
            if(SetDefinition(m_dragDefinition)!=RoiError::None){
                m_tool.localToSource=previous;
                return {true,true,false};
            }
            m_isDragCancelled=true;
        }
        if(active&&m_widget)static_cast<FeatureSupport::RoutedBoxWidget*>(m_widget.GetPointer())->StopGesture();
        if(m_state.isDragging||m_nativeInputActive){
            if(!FinishBoxGesture())return {true,true,false};
            (void)SetProjection();
        }
        SetWidgetBindings();return {true,true,true};
    }
    RoiControlPointWidget* GetControlWidget(const std::string& viewId) const
    {
        for(const auto& binding:m_controlWidgets)if(binding.viewId==viewId && binding.widget)return binding.widget.get();
        return nullptr;
    }
    bool HasControlWidget(const std::string& viewId) const {return GetControlWidget(viewId)!=nullptr;}
    void SetControlWidgetBindings()
    {
        if(!m_host)return;
        for(auto& binding:m_controlWidgets)if(binding.widget)binding.widget->SetInputBindings(m_host->GetInputBindings(binding.viewId));
    }
    void SetupControlWidgets()
    {
        m_controlWidgets.clear();
        if(!m_views)return;
        // Primary3D/Composite3D 都挂 3D 控制点；同一 viewId 只建一份，避免重复 observer。
        // Composite3D 控制点拖动未测：现有单元/手动夹具只有 Primary3D 视图，代码路径与 Primary3D 相同。
        std::set<std::string> seen;
        for(const auto& view:m_views->GetViews(m_config.targetViews)){
            if(!seen.insert(view.id).second)continue;
            const auto input=m_views->GetInputView({view.id});
            if(!input || !input->interactor || !input->renderer)continue;
            if(input->view.role!=HostRenderViewRole::Primary3D && input->view.role!=HostRenderViewRole::Composite3D)continue;
            const auto port=m_views->GetFeaturePort(view.id);
            if(!port)continue;
            auto widget=std::make_unique<RoiControlPointWidget>();
            widget->SetContext(input->interactor,input->renderer);
            widget->SetContextGate([this]{
                return GetAccessError()==RoiError::None && m_state.hasDraft && m_drawing.has_value()
                    && *m_drawing==RoiDrawingMode::EditControlPoint && !m_state.isComputing && m_state.isVisible;
            });
            widget->SetCallback([this,viewId=view.id](RoiControlPointWidget::Phase phase,std::size_t index,const std::array<double,3>& point){
                return OnControlPhase(viewId,phase,index,point);
            });
            widget->SetRenderCallback([this,viewId=view.id]{
                try{if(m_views){if(const auto port=m_views->GetFeaturePort(viewId))(void)port->SetRenderNeeded();}}catch(...){}
            });
            if(m_host)widget->SetInputBindings(m_host->GetInputBindings(view.id));
            m_controlWidgets.push_back({view.id,port,std::move(widget)});
        }
    }
    void UpdateControlWidgets()
    {
        if(m_controlUpdating)return;
        m_controlUpdating=true;
        struct Guard{bool& flag;~Guard(){flag=false;}} guard{m_controlUpdating};
        const bool edits=m_drawing.has_value() && *m_drawing==RoiDrawingMode::EditControlPoint;
        const bool toolMatches=m_toolNodeIndex<m_request.definition.nodes.size()
            && m_request.definition.nodes[m_toolNodeIndex].kind==RoiNodeKind::Primitive
            && m_request.definition.nodes[m_toolNodeIndex].primitive.shape==m_tool.shape;
        auto points=(m_state.hasDraft && edits && toolMatches)?GetControlPoints(m_tool):std::vector<std::array<double,3>>{};
        if(m_controlDragActive && points.size()!=m_controlDragPointCount) {
            CancelControlGesture(true);
            points=(m_state.hasDraft && edits && toolMatches)?GetControlPoints(m_tool):std::vector<std::array<double,3>>{};
        }
        for(auto& binding:m_controlWidgets){
            if(!binding.widget)continue;
            const auto port=m_views?m_views->GetFeaturePort(binding.viewId):nullptr;
            const auto matrix=port?port->GetModelToWorld():std::nullopt;
            const bool valid=m_state.hasDraft && edits && toolMatches && m_state.isVisible && !m_state.isComputing
                && HasSpatialControlPoints(m_tool) && !(CanUseBoxWidget() && binding.viewId==m_referenceViewId)
                && !points.empty() && matrix && GetMatrixValid(*matrix);
            if(valid && binding.widget->SetGeometry(points,*matrix)) {
                const bool wasEnabled=binding.widget->GetEnabled();
                binding.widget->SetEnabled(true);
                if(!wasEnabled && m_host)binding.widget->SetInputBindings(m_host->GetInputBindings(binding.viewId));
                binding.widget->SetActiveIndex(m_controlDragActive && binding.viewId==m_controlDragView
                    ? m_controlIndex : RoiControlPointWidget::kNoIndex);
            }else binding.widget->SetEnabled(false);
        }
    }
    bool GetControlSourceCurrent(const std::string& viewId) const
    {
        if(!m_views || !m_state.hasDraft)return false;
        const auto input=m_views->GetInputView({viewId});
        if(!input)return false;
        if(!GetLeaseReady(viewId))return false;
        const auto port=m_views->GetFeaturePort(viewId);
        const auto stamp=port?port->GetRenderInputStamp():std::nullopt;
        return stamp && stamp->dataRevision==m_request.definition.source
            && (!m_controlDragActive || port->GetModelToWorld()==m_controlDragModel);
    }
    bool BeginControlGesture(const std::string& viewId,std::size_t index)
    {
        if(m_controlDragActive)return true;
        if(GetAccessError()!=RoiError::None || !m_state.hasDraft || !m_drawing || *m_drawing!=RoiDrawingMode::EditControlPoint
            || m_state.isComputing || !m_state.isVisible || !GetControlSourceCurrent(viewId))return false;
        if(m_toolNodeIndex>=m_request.definition.nodes.size()
            || m_request.definition.nodes[m_toolNodeIndex].kind!=RoiNodeKind::Primitive)return false;
        const auto port=m_views?m_views->GetFeaturePort(viewId):nullptr;
        const auto matrix=port?port->GetModelToWorld():std::nullopt;
        if(!matrix || !GetMatrixValid(*matrix))return false;
        if(!port->SetInteracting({"roi-editing","control"},true))return false;
        m_controlDragView=viewId;
        m_controlDragStartPrimitive=m_tool;
        m_controlDragDefinition=m_request.definition;
        m_controlDragModel=*matrix;
        m_controlDragPointCount=GetControlPoints(m_tool).size();
        m_controlDragActive=true;
        m_controlDragChanged=false;
        m_controlIndex=index;
        m_state.isDragging=true;
        if(auto* widget=GetControlWidget(viewId))widget->StartGesture();
        return true;
    }
    bool ApplyControlPoint(std::size_t index,const std::array<double,3>& point)
    {
        if(!m_controlDragActive || m_toolNodeIndex>=m_controlDragDefinition.nodes.size())return false;
        // 控制点使用 double 源坐标直接写回；不经过界面显示值或日志格式化值。
        auto next=m_controlDragStartPrimitive;
        if(!MovePrimitiveControlPoint(next,index,point) || !GetPrimitiveFinite(next))return false;
        if((next.shape==RoiShape::Box || next.shape==RoiShape::Ellipsoid) && !GetMatrixValid(next.localToSource))return false;
        auto definition=m_controlDragDefinition;
        definition.nodes[m_toolNodeIndex].primitive=next;
        const auto previous=m_tool;
        m_tool=next;
        m_controlIndex=index;
        const auto error=SetDefinition(std::move(definition));
        if(error!=RoiError::None){m_tool=previous;m_state.error=error;return false;}
        m_state.error=RoiError::None;
        m_controlDragChanged=true;
        return true;
    }
    bool FinishControlGesture(bool applied)
    {
        if(!m_controlDragActive)return false;
        const auto viewId=m_controlDragView;
        const auto port=m_views?m_views->GetFeaturePort(viewId):nullptr;
        if(!port || !port->SetInteracting({"roi-editing","control"},false)){
            // 结束交互被拒：统一取消收尾并恢复手势快照，避免留下 active/isDragging 半截状态。
            CancelControlGesture(true);
            return false;
        }
        const bool changed=m_controlDragChanged;
        m_controlDragActive=false;
        m_state.isDragging=false;
        m_controlIndex=SIZE_MAX;
        m_controlDragView.clear();
        if(applied && changed){SetHistory();m_geometryDirty=true;}
        try{(void)SetProjection();}catch(...){}
        return true;
    }
    void CancelControlGesture(bool restore)
    {
        const bool wasActive=m_controlDragActive;
        const auto viewId=m_controlDragView;
        m_controlDragActive=false;
        m_controlDragChanged=false;
        m_controlIndex=SIZE_MAX;
        m_controlDragView.clear();
        for(auto& binding:m_controlWidgets)if(binding.widget)binding.widget->CancelGesture();
        if(!viewId.empty() && m_views){
            const auto port=m_views->GetFeaturePort(viewId);
            if(port)(void)port->SetInteracting({"roi-editing","control"},false);
        }
        if(wasActive){
            m_state.isDragging=false;
            if(restore && m_state.hasDraft && m_toolNodeIndex<m_controlDragDefinition.nodes.size()){
                m_tool=m_controlDragStartPrimitive;
                const auto error=SetDefinition(m_controlDragDefinition);
                if(error!=RoiError::None)m_state.error=error;
            }
            m_geometryDirty=true;
        }
    }
    bool OnControlPhase(const std::string& viewId,RoiControlPointWidget::Phase phase,
        std::size_t index,const std::array<double,3>& point)
    {
        if(phase==RoiControlPointWidget::Phase::Started){
            if(m_controlDragActive)return true;
            return BeginControlGesture(viewId,index);
        }
        if(phase==RoiControlPointWidget::Phase::Moved){
            if(!m_controlDragActive || viewId!=m_controlDragView)return false;
            if(!GetControlSourceCurrent(viewId)){CancelControlGesture(true);return false;}
            return ApplyControlPoint(index,point);
        }
        if(phase==RoiControlPointWidget::Phase::Released){
            if(!m_controlDragActive || viewId!=m_controlDragView)return false;
            if(!GetControlSourceCurrent(viewId)){CancelControlGesture(true);return true;}
            return FinishControlGesture(true);
        }
        if(m_controlDragActive && viewId==m_controlDragView)CancelControlGesture(true);
        return true;
    }
    InteractionResult OnControlInput(const InteractionEvent& event)
    {
        if(event.eventKind==InteractionEventKind::Cancel){
            if(m_controlDragActive){CancelControlGesture(true);(void)SetProjection();}
            else for(auto& binding:m_controlWidgets)if(binding.widget)binding.widget->CancelGesture();
            return {true,true,true};
        }
        if(event.eventKind==InteractionEventKind::PrimaryRelease || event.eventKind==InteractionEventKind::SecondaryRelease
            || event.eventKind==InteractionEventKind::MiddleRelease){
            if(m_controlDragActive && event.viewId==m_controlDragView)(void)FinishControlGesture(true);
            return {true,true,true};
        }
        const bool press=event.eventKind==InteractionEventKind::PrimaryPress
            || event.eventKind==InteractionEventKind::SecondaryPress
            || event.eventKind==InteractionEventKind::MiddlePress;
        if(!press)return {true,false,true};
        if(GetAccessError()!=RoiError::None || !m_state.hasDraft || !m_drawing
            || *m_drawing!=RoiDrawingMode::EditControlPoint)return {true,true,false};
        auto* widget=GetControlWidget(event.viewId);
        if(!widget || !widget->GetInputAccepted(event.x,event.y))return {};
        if(m_controlDragActive)return {true,false,true};
        if(event.eventKind==InteractionEventKind::PrimaryPress && event.isCtrlDown && m_tool.shape==RoiShape::Brush){
            if(!m_state.isVisible || m_state.isComputing || !GetControlSourceCurrent(event.viewId))return {true,true,false};
            const auto index=widget->GetPickedIndex(event.x,event.y);
            if(index>=m_tool.path.size() || m_tool.path.size()<=1)return {true,true,true};
            const auto previous=m_tool;
            m_tool.path.erase(m_tool.path.begin()+static_cast<std::ptrdiff_t>(index));
            auto definition=m_request.definition;
            definition.nodes[m_toolNodeIndex].primitive=m_tool;
            m_state.error=SetDefinition(std::move(definition));
            if(m_state.error==RoiError::None)SetHistory();
            else m_tool=previous;
            return {true,true,m_state.error==RoiError::None};
        }
        if(!BeginControlGesture(event.viewId,RoiControlPointWidget::kNoIndex))return {true,true,false};
        return {true,false,true};
    }
    void OnWidget(unsigned long event)
    {
        if (GetAccessError()!=RoiError::None || !m_state.hasDraft || !m_reference) return;
        const auto matrix=m_reference->GetModelToWorld();
        if (!matrix || !GetMatrixValid(*matrix)) return;
        if (m_state.isDragging && *matrix!=m_displayMatrix) { (void)SetProjection(); }
        if (event==vtkCommand::StartInteractionEvent) {
            static_cast<FeatureSupport::RoutedBoxWidget*>(m_widget.GetPointer())->ReleaseInputFocus();
            m_nativeInputActive=true;
            if(!m_state.isDragging) {
                m_isDragCancelled=false;
                if (!m_reference->SetInteracting({"roi-editing","box"},true)) return;
                m_state.isDragging=true; m_displayMatrix=*matrix;m_dragStart=m_tool.localToSource;m_dragDefinition=m_request.definition;
            }
        }
        if (m_state.isDragging && !m_isDragCancelled && event!=vtkCommand::StartInteractionEvent) {
            vtkNew<vtkTransform> world; m_representation->GetTransform(world);
            vtkNew<vtkMatrix4x4> inverse; inverse->DeepCopy(m_displayMatrix.data()); inverse->Invert();
            vtkNew<vtkMatrix4x4> source; vtkMatrix4x4::Multiply4x4(inverse,world->GetMatrix(),source);
            std::array<double,16> next{}; std::copy_n(source->GetData(),16,next.begin());
            const bool moved=!std::equal(next.begin(),next.end(),m_tool.localToSource.begin(),[](double a,double b){
                return std::abs(a-b)<=1e-12*std::max({1.,std::abs(a),std::abs(b)});
            });
            if (moved && GetMatrixValid(next) && m_toolNodeIndex<m_dragDefinition.nodes.size()) {
                auto definition=m_dragDefinition;
                const auto previous=m_tool.localToSource;
                m_tool.localToSource=next;
                definition.nodes[m_toolNodeIndex].primitive=m_tool;
                if(SetDefinition(std::move(definition))!=RoiError::None)m_tool.localToSource=previous;
            }
        }
        if (event==vtkCommand::EndInteractionEvent && FinishBoxGesture())(void)SetProjection();
    }
    static std::array<double,3> MapPoint(vtkMatrix4x4* matrix,const std::array<double,3>& p)
    {
        double input[4]{p[0],p[1],p[2],1},out[4]{};matrix->MultiplyPoint(input,out);
        return {out[0]/out[3],out[1]/out[3],out[2]/out[3]};
    }
    std::optional<std::array<double,3>> GetRayPlanePoint(const InteractionEvent& event,const HostInputView& input,
        vtkMatrix4x4* inverse,const std::array<double,3>& origin,const std::array<double,3>& normal)
    {
        std::array<std::array<double,3>,2> ray{};
        for(int k=0;k<2;++k){input.renderer->SetDisplayPoint(event.x,event.y,k);input.renderer->DisplayToWorld();
            const auto* p=input.renderer->GetWorldPoint();if(!p || p[3]==0)return {};ray[k]=MapPoint(inverse,{p[0]/p[3],p[1]/p[3],p[2]/p[3]});}
        double dot=0,offset=0;for(int a=0;a<3;++a){dot+=normal[a]*(ray[1][a]-ray[0][a]);offset+=normal[a]*(origin[a]-ray[0][a]);}
        if(std::abs(dot)<1e-12)return {};
        std::array<double,3> p{};for(int a=0;a<3;++a)p[a]=ray[0][a]+offset/dot*(ray[1][a]-ray[0][a]);return p;
    }
    void CaptureVisibleBrushDepth(vtkRenderer& renderer)
    {
        auto* window = vtkOpenGLRenderWindow::SafeDownCast(renderer.GetRenderWindow());
        if (!window || window->GetNeverRendered()) return;
        auto* generic = vtkGenericOpenGLRenderWindow::SafeDownCast(window);
        if (generic && !generic->GetReadyForRendering()) return;

        int width = 0, height = 0, x = 0, y = 0;
        renderer.GetTiledSizeAndOrigin(&width, &height, &x, &y);
        if (width <= 0 || height <= 0 || width > (std::numeric_limits<int>::max)() / height) return;
        window->MakeCurrent();
        if (generic) generic->SetIsCurrent(false);
        if (!window->IsCurrent()) return;
        // Freeze the already presented surfaces for this stroke. Draft redraws
        // must not feed back into picking or require a GPU read per pointer move.
        m_brushDepth.resize(static_cast<std::size_t>(width) * height);
        if (window->GetZbufferData(x, y, x + width - 1, y + height - 1, m_brushDepth.data()) != VTK_OK) {
            m_brushDepth.clear();
            return;
        }
        m_brushDepthViewport = {width, height, x, y};
    }

    std::optional<std::array<double,3>> GetDrawingPoint(const InteractionEvent& event,const HostInputView& input)
    {
        vtkNew<vtkMatrix4x4> inverse;inverse->DeepCopy(m_drawDisplay.data());inverse->Invert();
        if (*m_drawing == RoiDrawingMode::VisibleBrush && !m_brushDepth.empty()) {
            const auto [width, height, originX, originY] = m_brushDepthViewport;
            const int x = event.x - originX, y = event.y - originY;
            if (x >= 0 && x < width && y >= 0 && y < height) {
                const auto depth = m_brushDepth[static_cast<std::size_t>(y) * width + x];
                if (std::isfinite(depth) && depth >= 0.0f && depth < 1.0f) {
                    input.renderer->SetDisplayPoint(event.x, event.y, depth);
                    input.renderer->DisplayToWorld();
                    const auto* world = input.renderer->GetWorldPoint();
                    if (world && world[3] != 0.0)
                        return MapPoint(inverse, {world[0] / world[3], world[1] / world[3], world[2] / world[3]});
                }
            }
        }
        if(*m_drawing==RoiDrawingMode::VisibleBrush || (*m_drawing==RoiDrawingMode::EditControlPoint && m_drawPrimitive.shape==RoiShape::Brush && m_drawPrimitive.height==0)){
            vtkNew<vtkCellPicker> picker;picker->SetTolerance(.001);
            if(!picker->Pick(event.x,event.y,0,input.renderer)){
                // 整卷等场景下体拾取可能失败；三维笔刷改用过源域中心、朝相机的平面继续取点。
                if(*m_drawing==RoiDrawingMode::VisibleBrush && m_hasPickFallback)
                    return GetRayPlanePoint(event,input,inverse.GetPointer(),m_pickFallbackOrigin,m_pickFallbackNormal);
                return {};
            }
            const auto* position=picker->GetPickPosition();return MapPoint(inverse,{position[0],position[1],position[2]});
        }
        return GetRayPlanePoint(event,input,inverse.GetPointer(),m_drawPlane.origin,m_drawPlane.normal);
    }
    bool GetHasPendingPolygon() const {return !m_polygonVertices.empty() && !m_drawView.empty();}
    void ShowPolygon(std::optional<std::array<int,2>> cursor=std::nullopt,bool visible=true)
    {
        for(const auto& binding:m_bindings)if(binding.viewId==m_drawView){
            if(visible)binding.overlay->SetPolygonPreview(m_polygonVertices,cursor);
            else binding.overlay->SetPolygonPreview({});
            (void)binding.view->SetRenderNeeded();
            break;
        }
    }
    void ObservePolygonPointer(vtkRenderWindowInteractor* interactor)
    {
        if(m_polygonObserverTag || !interactor)return;
        vtkNew<vtkCallbackCommand> observer;
        using FeatureRef=std::weak_ptr<RoiEditingHostFeature>;
        observer->SetClientData(new FeatureRef(m_feature));
        observer->SetClientDataDeleteCallback([](void* data){delete static_cast<FeatureRef*>(data);});
        observer->SetCallback([](vtkObject* caller,unsigned long,void* data,void*){
            const auto feature=static_cast<FeatureRef*>(data)->lock();
            if(!feature)return;
            auto& self=*feature->m_impl;
            if(!self.GetHasPendingPolygon() || self.m_state.isDragging)return;
            try{
                if(!self.GetPolygonFrameCurrent()){self.ShowPolygon(std::nullopt,false);return;}
                const auto* point=static_cast<vtkRenderWindowInteractor*>(caller)->GetEventPosition();
                self.ShowPolygon(std::array<int,2>{point[0],point[1]});
            }catch(...){}
        });
        m_polygonInteractor=interactor;
        m_polygonObserverTag=interactor->AddObserver(vtkCommand::MouseMoveEvent,observer);
    }
    bool GetPolygonFrameCurrent() const
    {
        const auto port=m_views->GetFeaturePort(m_drawView);
        const auto input=m_views->GetInputView({m_drawView});
        const auto stamp=port?port->GetRenderInputStamp():std::nullopt;
        if(!stamp || stamp->dataRevision!=m_request.definition.source || !input || !input->renderer
            || port->GetModelToWorld()!=m_drawDisplay || !GetLeaseReady(m_drawView))return false;
        const auto binding=std::find_if(m_bindings.begin(),m_bindings.end(),[&](const auto& b){return b.view==port;});
        if(binding==m_bindings.end())return false;
        if(binding->overlay->GetIsSlice()){
            const auto plane=binding->overlay->GetSlicePlane();
            const auto local=RoiSliceControls::ToSource(m_drawDisplay,plane.origin,plane.normal);
            if(local.origin!=m_drawPlane.origin || local.normal!=m_drawPlane.normal)return false;
        }
        auto* renderer=input->renderer;
        auto* camera=renderer->GetActiveCamera();
        std::array<int,4> viewport{};
        renderer->GetTiledSizeAndOrigin(&viewport[0],&viewport[1],&viewport[2],&viewport[3]);
        return viewport==m_drawViewport
            && std::equal(m_polygonCamera.begin(),m_polygonCamera.end(),
                camera->GetCompositeProjectionTransformMatrix(renderer->GetTiledAspectRatio(),-1.,1.)->GetData());
    }
    bool FinishPolygon()
    {
        if(!GetHasPendingPolygon() || m_drawPrimitive.contours.empty()
            || m_drawPrimitive.contours.front().size()<3)return false;
        if(!GetPolygonFrameCurrent()){
            CancelDrawing(true);return false;
        }
        const bool emptyErase=m_selection==RoiSelectionMode::Subtract && GetHasEmptyDrawingBase();
        m_state.error=emptyErase?RoiError::None:SetSelection(m_drawPrimitive,m_selection);
        const bool applied=m_state.error==RoiError::None;
        CancelDrawing(false);
        if(applied && !emptyErase)SetHistory();
        m_geometryDirty=true;(void)SetProjection();
        return applied;
    }
    void CancelDrawing(bool restore)
    {
        if(m_polygonObserverTag && m_polygonInteractor)m_polygonInteractor->RemoveObserver(m_polygonObserverTag);
        m_polygonObserverTag=0;
        m_polygonInteractor=nullptr;
        if(!m_polygonVertices.empty()){
            m_polygonVertices.clear();ShowPolygon();
        }
        m_polygonLasso=false;
        if(!m_drawView.empty()){const auto port=m_views->GetFeaturePort(m_drawView);if(port)(void)port->SetInteracting({"roi-editing","drawing"},false);}
        m_brushDepth.clear();
        const bool active=m_state.isDragging;m_state.isDragging=false;m_drawView.clear();m_drawPoints.clear();
        if(restore && active && m_state.hasDraft && !SameDefinition(m_request.definition,m_drawStart)){
            m_tool=m_drawToolStart;m_toolNodeIndex=m_drawToolIndexStart;(void)SetDefinition(m_drawStart);
        }
    }
    std::optional<double> GetDrawingBrushRadius() const
    {
        if(!m_state.hasDraft || !m_drawing
            || (*m_drawing!=RoiDrawingMode::SliceBrush && *m_drawing!=RoiDrawingMode::VisibleBrush))return {};
        return m_drawingOptions.brushRadius.value_or(m_tool.shape==RoiShape::Brush && m_tool.radius>0.?m_tool.radius:1.);
    }
    bool CanAdjustBrushRadius(const InteractionEvent& event) const
    {
        if(!event.isShiftDown || event.isCtrlDown || event.isAltDown
            || (event.eventKind!=InteractionEventKind::WheelForward && event.eventKind!=InteractionEventKind::WheelBackward)
            || !GetDrawingBrushRadius() || !m_state.isVisible || m_state.isComputing || m_state.isSaving
            || !GetLeaseReady(event.viewId))return false;
        const auto view=std::find_if(m_bindings.begin(),m_bindings.end(),
            [&](const auto& binding){return binding.viewId==event.viewId;});
        if(view==m_bindings.end() || view->overlay->GetIsSlice()!=(*m_drawing==RoiDrawingMode::SliceBrush))return false;
        const auto stamp=view->view->GetRenderInputStamp();
        return stamp && stamp->dataRevision==m_request.definition.source;
    }
    InteractionResult AdjustBrushRadius(const InteractionEvent& event)
    {
        if(GetAccessError()!=RoiError::None || !CanAdjustBrushRadius(event))return {};
        constexpr double step=1.1;
        const auto current=*GetDrawingBrushRadius();
        const auto next=event.eventKind==InteractionEventKind::WheelForward?current*step:current/step;
        if(next>0. && std::isfinite(next) && next!=current){
            // The active stroke keeps the radius captured at press time.
            m_drawingOptions.brushRadius=next;
            NotifyOwner(m_host);
        }
        return {true,true,true};
    }
    InteractionResult OnInput(const InteractionEvent& event)
    {
        if(GetAccessError()!=RoiError::None || !m_state.hasDraft || !m_drawing)return {};
        if(event.eventKind==InteractionEventKind::Cancel
            || (event.eventKind==InteractionEventKind::SecondaryPress && GetHasPendingPolygon())){
            CancelDrawing(true);(void)SetProjection();return {true,true,true};
        }
        if(event.phase!=InputPhase::Begin && event.phase!=InputPhase::Update && event.phase!=InputPhase::End)return {};
        const auto input = m_views->GetInputView({event.viewId});
        auto* renderer = input ? input->renderer : nullptr;
        const auto* size = renderer && renderer->GetRenderWindow() ? renderer->GetSize() : nullptr;
        if (!size || size[0] <= 0 || size[1] <= 0) {
            if (event.phase == InputPhase::End && m_drawView == event.viewId) {
                CancelDrawing(true);
                return {true, true, true};
            }
            return {};
        }
        if(!GetLeaseReady(event.viewId))return {};
        const auto port=m_views->GetFeaturePort(event.viewId);const auto stamp=port?port->GetRenderInputStamp():std::nullopt;
        if(!stamp || stamp->dataRevision!=m_request.definition.source)return {};
        if (event.phase == InputPhase::Begin) {
            const auto matrix = port->GetModelToWorld();
            if (!matrix || !GetMatrixValid(*matrix)) return {};
        }
        const bool slice=IsSliceView(input->view.role);
        const bool planarShape=*m_drawing==RoiDrawingMode::SliceRectangle || *m_drawing==RoiDrawingMode::SliceEllipse || *m_drawing==RoiDrawingMode::SliceCircle;
        const bool edits=*m_drawing==RoiDrawingMode::EditControlPoint;
        if(edits && (slice?m_tool.shape==RoiShape::ProjectedContour || (m_tool.shape==RoiShape::Brush && m_tool.height==0.)
                         :m_tool.shape!=RoiShape::ProjectedContour))return {};
        const bool wantsSlice=edits?slice:planarShape || *m_drawing==RoiDrawingMode::SliceContour || *m_drawing==RoiDrawingMode::SliceBrush;
        if(*m_drawing==RoiDrawingMode::Seed){
            if(event.phase!=InputPhase::Begin)return {};
            const auto matrix=port->GetModelToWorld();
            if(!matrix || !GetMatrixValid(*matrix))return {};
            vtkNew<vtkMatrix4x4> inverse;
            inverse->DeepCopy(matrix->data());inverse->Invert();
            std::optional<RoiSparse::Point> point;
            if(slice){
                const auto binding=std::find_if(m_bindings.begin(),m_bindings.end(),[&](const auto& b){return b.view==port;});
                if(binding==m_bindings.end())return {};
                const auto plane=binding->overlay->GetSlicePlane();
                const auto local=RoiSliceControls::ToSource(*matrix,plane.origin,plane.normal);
                point=GetRayPlanePoint(event,*input,inverse,local.origin,local.normal);
            }else{
                vtkNew<vtkCellPicker> picker;
                picker->SetTolerance(.001);
                if(picker->Pick(event.x,event.y,0,input->renderer)){
                    const auto* position=picker->GetPickPosition();
                    point=MapPoint(inverse,{position[0],position[1],position[2]});
                }
            }
            if(!point){
                // 拾取未命中时写入显式诊断，不再与“没有点击”混淆。
                m_state.error=RoiError::InvalidGeometry;
                return {true,true,false};
            }
            const auto source=m_data->GetData(m_data->GetDataGraph(),m_request.definition.source);
            if(!source || !dynamic_cast<const ImageGrid3DPayload*>(source->payload.get())){
                m_state.error=RoiError::MissingInput;
                return {true,true,false};
            }
            const auto domain=GetSparseDomain(source);
            auto index=RoiSparse::Map(domain.sourceToIndex,*point);
            for(int a=0;a<3;++a){
                index[a]=std::round(index[a]);
                if(!std::isfinite(index[a]) || index[a]<domain.extent[2*a] || index[a]>domain.extent[2*a+1]){
                    m_state.error=RoiError::InvalidGeometry;
                    return {true,true,false};
                }
            }
            m_state.pickedSeed=RoiSparse::Map(domain.indexToSource,index);
            ++m_state.pickedSeedRevision;
            return {true,true,true};
        }
        if((!edits && slice!=wantsSlice) || m_state.isComputing)return {};
        const bool contour=*m_drawing==RoiDrawingMode::SliceContour || *m_drawing==RoiDrawingMode::ProjectedContour;
        const bool continuing=contour && (event.phase==InputPhase::Begin
            ? GetHasPendingPolygon():m_polygonContinuing);
        if(event.phase==InputPhase::Begin)m_polygonContinuing=continuing;
        if(continuing && event.viewId!=m_drawView)return {};
        if(event.phase==InputPhase::Begin && continuing){
            if(!port->SetInteracting({"roi-editing","drawing"},true))return {};
            m_state.isDragging=true;
        }else if(event.phase==InputPhase::Begin){
            CancelDrawing(false);m_state.error=RoiError::None;m_drawStart=m_request.definition;m_drawToolStart=m_tool;m_drawToolIndexStart=m_toolNodeIndex;m_drawPoints.clear();m_drawView=event.viewId;
            const auto matrix=port->GetModelToWorld();if(!matrix || !GetMatrixValid(*matrix))return {};m_drawDisplay=*matrix;
            m_sliceHandle.reset();m_insertedPoint=false;
            // 三维笔刷的拾取回退平面：过源域中心，法向取相机方向（源坐标）。
            m_hasPickFallback=false;
            if(*m_drawing==RoiDrawingMode::VisibleBrush){
                CaptureVisibleBrushDepth(*input->renderer);
                const auto domain=m_data->GetRoiPreview(m_data->GetDataGraph(),{m_request.definition.source,{{RoiNodeKind::SourceDomain}}});
                if(domain.roi){
                    const auto bounds=domain.roi->GetBounds();
                    m_pickFallbackOrigin={(bounds[0]+bounds[1])*.5,(bounds[2]+bounds[3])*.5,(bounds[4]+bounds[5])*.5};
                    vtkNew<vtkMatrix4x4> worldToModel;worldToModel->DeepCopy(m_drawDisplay.data());worldToModel->Invert();
                    double direction[3]{0,0,-1};input->renderer->GetActiveCamera()->GetDirectionOfProjection(direction);
                    const std::array<double,4> dir{direction[0],direction[1],direction[2],0.};double mapped[4]{};
                    worldToModel->MultiplyPoint(dir.data(),mapped);
                    const auto length=std::hypot(mapped[0],mapped[1],mapped[2]);
                    m_pickFallbackNormal=length>1e-12?std::array<double,3>{mapped[0]/length,mapped[1]/length,mapped[2]/length}:std::array<double,3>{0,0,1};
                    m_hasPickFallback=true;
                }
            }
            if(slice){
                const auto binding=std::find_if(m_bindings.begin(),m_bindings.end(),[&](const auto& b){return b.view==port;});if(binding==m_bindings.end())return {};
                // 覆盖层的切片平面是世界坐标；草稿几何与 GetDrawingPoint 都在源坐标里工作，先换到源坐标。
                const auto plane=binding->overlay->GetSlicePlane();
                const auto local=RoiSliceControls::ToSource(*matrix,plane.origin,plane.normal);
                m_drawPlane.origin=local.origin;
                m_drawPlane.normal=local.normal;
            }
            if(!port->SetInteracting({"roi-editing","drawing"},true))return {};m_state.isDragging=true;
            if(edits){
                m_drawPrimitive=m_tool;const auto controls=GetControlPoints(m_tool);
                if(!m_state.isVisible){CancelDrawing(false);return {};}
                std::vector<RoiSliceControls::Handle> handles;
                if(slice){
                    handles=RoiSliceControls::Get(m_tool,{m_drawPlane.origin,m_drawPlane.normal},controls);
                    if(handles.empty()){CancelDrawing(false);return {};}
                }else{
                    for(std::size_t i=0;i<controls.size();++i)handles.push_back({controls[i],i});
                }
                // 拾取半径保持 12 px（144 px²），大于精致控制点核心，保留既有易拖拽手感。
                double best=144.;
                m_controlIndex=SIZE_MAX;
                vtkNew<vtkMatrix4x4> display;display->DeepCopy(matrix->data());
                for(const auto& handle:handles){
                    const auto p=MapPoint(display,handle.point);
                    input->renderer->SetWorldPoint(p[0],p[1],p[2],1);input->renderer->WorldToDisplay();
                    const auto* q=input->renderer->GetDisplayPoint();
                    const double distance=(q[0]-event.x)*(q[0]-event.x)+(q[1]-event.y)*(q[1]-event.y);
                    if(distance<best){
                        best=distance;m_controlIndex=handle.index;
                        if(slice)m_sliceHandle=handle;
                    }
                }
                if(m_sliceHandle){
                    const auto point=GetDrawingPoint(event,*input);
                    if(!point){CancelDrawing(false);return {};}
                    m_sliceDragStart=*point;
                    // 面手柄的索引位于独立区间（BoxFaceIndexBase+），不对应控制点数组。
                    m_sliceLegacyPoint=m_controlIndex<controls.size()
                        ?controls[m_controlIndex]:m_sliceHandle->point;
                }
                // Ctrl+点击控制点：删除该点（轮廓环保持至少 3 点，笔刷保持至少 1 点）。
                if(m_controlIndex!=SIZE_MAX && event.isCtrlDown
                    && (m_tool.shape==RoiShape::Brush||m_tool.shape==RoiShape::Contour||m_tool.shape==RoiShape::ProjectedContour)){
                    if(m_tool.shape==RoiShape::Brush){if(m_drawPrimitive.path.size()>1)m_drawPrimitive.path.erase(m_drawPrimitive.path.begin()+static_cast<std::ptrdiff_t>(m_controlIndex));}
                    else{std::size_t index=m_controlIndex;for(auto it=m_drawPrimitive.contours.begin();it!=m_drawPrimitive.contours.end();++it){if(index<it->size()){if(it->size()>3)it->erase(it->begin()+static_cast<std::ptrdiff_t>(index));else if(m_drawPrimitive.contours.size()>1)m_drawPrimitive.contours.erase(it);break;}index-=it->size();}}
                    auto definition=m_drawStart;definition.nodes[m_toolNodeIndex].primitive=m_drawPrimitive;
                    const auto previous=m_tool;
                    m_tool=m_drawPrimitive;
                    m_state.error=SetDefinition(std::move(definition));
                    if(m_state.error==RoiError::None){
                        if(!SameDefinition(m_request.definition,m_drawStart))SetHistory();
                    }else m_tool=previous;
                    CancelDrawing(false);
                    m_geometryDirty=true;(void)SetProjection();
                    return {true,true,m_state.error==RoiError::None};
                }
                if(m_tool.shape==RoiShape::ProjectedContour){
                    const auto inverse=RoiSparse::Inverse(m_tool.sourceToView);
                    const RoiSparse::Point normal{m_tool.sourceToView[8],m_tool.sourceToView[9],m_tool.sourceToView[10]};
                    const auto depth=-(m_tool.depth[0]+m_tool.depth[1])*.5*std::sqrt(RoiSparse::Dot(normal,normal));
                    m_drawPlane.origin=RoiSparse::Map(inverse,{0.,0.,depth});
                    m_drawPlane.normal=normal;
                }
                if(m_controlIndex==SIZE_MAX){
                    // 空白处按下：轮廓/笔刷加点；基本图元只拖已有控制点。
                    const auto newPoint=GetDrawingPoint(event,*input);
                    if(!newPoint){CancelDrawing(false);return {};}
                    if(m_tool.shape==RoiShape::Brush){
                        m_drawPrimitive.path.push_back(*newPoint);
                        m_controlIndex=m_drawPrimitive.path.size()-1;
                    }else if(m_tool.shape==RoiShape::Contour || m_tool.shape==RoiShape::ProjectedContour){
                        const auto inserted=InsertContourVertex(m_drawPrimitive,*newPoint);
                        if(inserted==SIZE_MAX){CancelDrawing(false);return {};}
                        m_controlIndex=inserted;
                        m_insertedPoint=true;
                    }else{CancelDrawing(false);return {};}
                    auto definition=m_drawStart;
                    const auto previous=m_tool;
                    m_tool=m_drawPrimitive;
                    definition.nodes[m_toolNodeIndex].primitive=m_tool;
                    m_state.error=SetDefinition(std::move(definition));
                    if(m_state.error!=RoiError::None)m_tool=previous;
                }
                // 切片视图里按当前切片平面拖动：球/圆柱/圆锥/半空间的局部矩阵没有可用的 Z 平面，
                // 用图元自身的 Z 平面会把拖动点算到错误的深度。
                if(!slice && m_tool.shape!=RoiShape::ProjectedContour){m_drawPlane.origin={m_tool.localToSource[3],m_tool.localToSource[7],m_tool.localToSource[11]};m_drawPlane.normal={m_tool.localToSource[2],m_tool.localToSource[6],m_tool.localToSource[10]};}
                m_drawPlaneMatrix=m_drawPrimitive.localToSource;
            }else if(*m_drawing==RoiDrawingMode::ProjectedContour){
                vtkNew<vtkMatrix4x4> display;display->DeepCopy(matrix->data());vtkNew<vtkMatrix4x4> frozen;
                vtkMatrix4x4::Multiply4x4(input->renderer->GetActiveCamera()->GetModelViewTransformMatrix(),display,frozen);
                m_drawPrimitive={};m_drawPrimitive.shape=RoiShape::ProjectedContour;std::copy_n(frozen->GetData(),16,m_drawPrimitive.sourceToView.begin());
                std::copy_n(input->renderer->GetActiveCamera()->GetProjectionTransformMatrix(input->renderer->GetTiledAspectRatio(),-1,1)->GetData(),16,m_drawPrimitive.viewToClip.begin());
                const auto domain=m_data->GetRoiPreview(m_data->GetDataGraph(),{m_request.definition.source,{{RoiNodeKind::SourceDomain}}});if(!domain.roi){CancelDrawing(true);return {true,true,false};}const auto bounds=domain.roi->GetBounds();m_drawPrimitive.depth={INFINITY,-INFINITY};
                for(int k=0;k<8;++k){const auto p=MapPoint(frozen,{bounds[(k&1)?1:0],bounds[(k&2)?3:2],bounds[(k&4)?5:4]});m_drawPrimitive.depth[0]=std::min(m_drawPrimitive.depth[0],-p[2]);m_drawPrimitive.depth[1]=std::max(m_drawPrimitive.depth[1],-p[2]);}
                const double depthScale=std::hypot(m_drawPrimitive.sourceToView[8],m_drawPrimitive.sourceToView[9],m_drawPrimitive.sourceToView[10]);m_drawPrimitive.depth[0]=std::max(0.,m_drawPrimitive.depth[0]/depthScale);m_drawPrimitive.depth[1]/=depthScale;
                if(m_drawPrimitive.depth[0]==m_drawPrimitive.depth[1] && m_drawPrimitive.depth[0]>0.
                    && std::isfinite(m_drawPrimitive.depth[1])){
                    // Include the front-facing slice even if evaluation rounds its
                    // transformed depth to the adjacent representable value.
                    m_drawPrimitive.depth[0]=std::nextafter(m_drawPrimitive.depth[0],0.);
                    const auto upper=std::nextafter(m_drawPrimitive.depth[1],INFINITY);
                    if(std::isfinite(upper))m_drawPrimitive.depth[1]=upper;
                }
                input->renderer->GetTiledSizeAndOrigin(&m_drawViewport[0],&m_drawViewport[1],&m_drawViewport[2],&m_drawViewport[3]);
            }else if(*m_drawing!=RoiDrawingMode::Seed){
                m_drawPrimitive={};m_drawPrimitive.shape=planarShape?(*m_drawing==RoiDrawingMode::SliceRectangle?RoiShape::RoundedRectangle:RoiShape::EllipticCylinder):wantsSlice && *m_drawing==RoiDrawingMode::SliceContour?RoiShape::Contour:RoiShape::Brush;
                if(m_drawPrimitive.shape==RoiShape::Brush)
                    m_drawPrimitive.radius=*GetDrawingBrushRadius();
                if(slice){auto normal=m_drawPlane.normal;vtkMath::Normalize(normal.data());std::array<double,3> u{},v{};vtkMath::Perpendiculars(normal.data(),u.data(),v.data(),0);
                    for(int r=0;r<3;++r){m_drawPrimitive.localToSource[r*4]=u[r];m_drawPrimitive.localToSource[r*4+1]=v[r];m_drawPrimitive.localToSource[r*4+2]=normal[r];m_drawPrimitive.localToSource[r*4+3]=m_drawPlane.origin[r];}
                    m_drawPrimitive.depth=m_drawingOptions.sliceDepth.value_or(m_tool.depth);
                    if(m_drawPrimitive.shape==RoiShape::Brush || m_drawPrimitive.shape==RoiShape::EllipticCylinder)
                        m_drawPrimitive.height=1.;
                }
                m_drawPlaneMatrix=m_drawPrimitive.localToSource;
            }
        }else if(!m_state.isDragging || event.viewId!=m_drawView)return {};
        const auto matrix=port->GetModelToWorld();if(!matrix || *matrix!=m_drawDisplay){CancelDrawing(true);return {true,true,false};}
        if(slice && edits && event.phase!=InputPhase::Begin){
            const auto binding=std::find_if(m_bindings.begin(),m_bindings.end(),[&](const auto& b){return b.view==port;});
            if(binding==m_bindings.end()){CancelDrawing(true);return {true,true,false};}
            const auto plane=binding->overlay->GetSlicePlane();
            const auto local=RoiSliceControls::ToSource(*matrix,plane.origin,plane.normal);
            if(local.origin!=m_drawPlane.origin || local.normal!=m_drawPlane.normal){
                CancelDrawing(true);return {true,true,false};
            }
        }
        if(contour){
            const std::array<int,2> pixel{event.x,event.y};
            const auto distance=[](const auto& a,const auto& b){return std::hypot(double(a[0])-b[0],double(a[1])-b[1]);};
            if(event.phase==InputPhase::Begin){
                m_polygonPress=pixel;
                m_polygonDoubleClick=event.isAutoRepeat;
                if(!continuing){
                    auto* renderer=input->renderer;
                    renderer->GetTiledSizeAndOrigin(&m_drawViewport[0],&m_drawViewport[1],&m_drawViewport[2],&m_drawViewport[3]);
                    std::copy_n(renderer->GetActiveCamera()->GetCompositeProjectionTransformMatrix(
                        renderer->GetTiledAspectRatio(),-1.,1.)->GetData(),16,m_polygonCamera.begin());
                }
            }
            if(!GetPolygonFrameCurrent()){CancelDrawing(true);return {true,true,false};}
            std::array<double,2> vertex{};
            if(*m_drawing==RoiDrawingMode::ProjectedContour){
                if(m_drawViewport[0]<=0 || m_drawViewport[1]<=0){CancelDrawing(true);return {true,true,false};}
                vertex={2.*(event.x-m_drawViewport[2])/m_drawViewport[0]-1,
                    2.*(event.y-m_drawViewport[3])/m_drawViewport[1]-1};
            }else{
                const auto point=GetDrawingPoint(event,*input);
                if(!point){CancelDrawing(true);return {true,true,false};}
                const auto local=RoiSparse::Map(RoiSparse::Inverse(m_drawPlaneMatrix),*point);
                vertex={local[0],local[1]};
            }
            if(m_drawPrimitive.contours.empty())m_drawPrimitive.contours.emplace_back();
            auto& ring=m_drawPrimitive.contours.front();
            if(!continuing && (m_polygonLasso || distance(pixel,m_polygonPress)>4.))m_polygonLasso=true;
            if((!continuing && event.phase==InputPhase::Begin) || m_polygonLasso){
                if(ring.empty() || ring.back()!=vertex){ring.push_back(vertex);m_polygonVertices.push_back(pixel);}
                ShowPolygon();
            }
            if(event.phase!=InputPhase::End)return {true,true,true};
            if(m_polygonLasso){
                if(FinishPolygon())return {true,true,true};
                CancelDrawing(true);return {true,true,false};
            }
            const auto now=std::chrono::steady_clock::now();
            const bool first=continuing && distance(pixel,m_polygonVertices.front())<=6.;
            const bool repeated=continuing && distance(pixel,m_polygonVertices.back())<=4.
                && (m_polygonDoubleClick || now-m_polygonLastClick<std::chrono::milliseconds(400));
            if(!first && !repeated){
                if(!continuing){ring.front()=vertex;m_polygonVertices.front()=pixel;}
                else if(ring.back()!=vertex){ring.push_back(vertex);m_polygonVertices.push_back(pixel);}
            }
            if((first || repeated || m_polygonDoubleClick) && ring.size()>=3)
                return {true,true,FinishPolygon()};
            m_polygonLastClick=now;
            (void)port->SetInteracting({"roi-editing","drawing"},false);
            m_state.isDragging=false;
            ObservePolygonPointer(input->interactor);
            ShowPolygon(pixel);
            return {true,true,true};
        }else{
            const auto point=GetDrawingPoint(event,*input);
            if(point){
                if(edits){
                    if(event.phase!=InputPhase::Begin && !m_insertedPoint){
                        auto next=m_drawPrimitive;
                        const auto delta=RoiSparse::Sub(*point,m_sliceDragStart);
                        const bool moved=m_sliceHandle
                            ? (RoiSparse::Dot(delta,delta)<=1e-20 || (m_sliceHandle->kind==RoiSliceControls::Handle::Kind::Primitive
                                ? MovePrimitiveControlPoint(next,m_controlIndex,RoiSparse::Add(m_sliceLegacyPoint,delta))
                                : RoiSliceControls::Move(next,*m_sliceHandle,delta)))
                            : MovePrimitiveControlPoint(next,m_controlIndex,*point);
                        if(moved && !SamePrimitive(next,m_tool)){
                            auto definition=m_drawStart;
                            const auto previous=m_tool;
                            m_tool=next;
                            definition.nodes[m_toolNodeIndex].primitive=std::move(next);
                            m_state.error=SetDefinition(std::move(definition));
                            if(m_state.error!=RoiError::None)m_tool=previous;
                        }
                    }
                }else if(planarShape){
                    vtkNew<vtkMatrix4x4> inverse;inverse->DeepCopy(m_drawPlaneMatrix.data());inverse->Invert();const auto local=MapPoint(inverse,*point);m_drawPoints.push_back(local);
                    const auto& first=m_drawPoints.front();double x=(first[0]+local[0])*.5,y=(first[1]+local[1])*.5,rx=std::abs(first[0]-local[0])*.5,ry=std::abs(first[1]-local[1])*.5;
                    if(*m_drawing==RoiDrawingMode::SliceCircle){
                        x=first[0];y=first[1];rx=ry=std::hypot(local[0]-first[0],local[1]-first[1]);
                        m_drawPrimitive.radius=rx;
                    }
                    m_drawPrimitive.localToSource=m_drawPlaneMatrix;
                    for(int r=0;r<3;++r)
                        m_drawPrimitive.localToSource[r*4+3]+=m_drawPlaneMatrix[r*4]*x+m_drawPlaneMatrix[r*4+1]*y;
                    if(m_drawPrimitive.shape==RoiShape::RoundedRectangle)
                        m_drawPrimitive.roundedRectangle=RoiRoundedRectangleParams{{rx,ry},0.};
                    else for(int r=0;r<3;++r){
                        m_drawPrimitive.localToSource[r*4]*=rx;m_drawPrimitive.localToSource[r*4+1]*=ry;
                    }
                }else {if(m_drawPrimitive.path.empty() || m_drawPrimitive.path.back()!=*point)m_drawPrimitive.path.push_back(*point);}
            }
        }
        const bool valid=edits?m_controlIndex!=SIZE_MAX:planarShape?m_drawPoints.size()>1 && GetMatrixValid(m_drawPrimitive.localToSource)
            && (!m_drawPrimitive.roundedRectangle || (m_drawPrimitive.roundedRectangle->halfSize[0]>0 && m_drawPrimitive.roundedRectangle->halfSize[1]>0)):m_drawPrimitive.shape==RoiShape::Brush?!m_drawPrimitive.path.empty():!m_drawPrimitive.contours.empty() && m_drawPrimitive.contours.front().size()>=3;
        const bool brush=!edits && m_drawPrimitive.shape==RoiShape::Brush;
        const bool sliceBrush=brush && *m_drawing==RoiDrawingMode::SliceBrush;
        // Each gesture uses the last completed draft as its base. Replace
        // establishes the first stroke, then subsequent slice strokes add to it.
        const auto mode=brush && (event.isShiftDown || m_drawingOptions.eraseBrush)
            ? RoiSelectionMode::Subtract
            : sliceBrush && m_sliceBrushApplied && m_selection==RoiSelectionMode::Replace
                ? RoiSelectionMode::Add:m_selection;
        const bool emptyErase=!edits && mode==RoiSelectionMode::Subtract && GetHasEmptyDrawingBase();
        if(valid && !edits && !emptyErase)m_state.error=SetSelection(m_drawPrimitive,mode);
        if(emptyErase && !SameDefinition(m_request.definition,m_drawStart)){
            m_tool=m_drawToolStart;m_toolNodeIndex=m_drawToolIndexStart;
            m_state.error=SetDefinition(m_drawStart);
        }
        if(event.phase==InputPhase::End){
            const bool applied=valid && !emptyErase && m_state.error==RoiError::None;
            const bool changed=!SameDefinition(m_request.definition,m_drawStart);
            CancelDrawing(!applied);
            if(applied && changed)SetHistory(sliceBrush);
            m_geometryDirty=true;(void)SetProjection();
        }
        return {true,true,m_state.error==RoiError::None};
    }
    RoiError Begin(const RoiRequest& request)
    {
        if (m_state.hasDraft || !m_bindings.empty()) return RoiError::InvalidRequest;
        if (request.action!=RoiAction::Create && request.action!=RoiAction::SetGeometry) return RoiError::InvalidRequest;
        const auto graph=m_data->GetDataGraph();
        const auto source=m_data->GetData(graph,request.definition.source);
        if (!source) return RoiError::MissingInput;
        const auto preview=m_data->GetRoiPreview(graph,request.definition);
        if(preview.error!=RoiError::None || !preview.roi)
            return preview.error==RoiError::None?RoiError::Unavailable:preview.error;
        const auto input=m_views->GetInputView(m_config.referenceView);
        if (!input || !input->renderer || !input->interactor) return RoiError::Unavailable;
        const bool reference3D=input->view.role==HostRenderViewRole::Primary3D || input->view.role==HostRenderViewRole::Composite3D;
        const bool referenceSlice=input->view.role==HostRenderViewRole::TopDownSlice || input->view.role==HostRenderViewRole::FrontBackSlice || input->view.role==HostRenderViewRole::LeftRightSlice;
        if(!reference3D && !referenceSlice)return RoiError::Unavailable;
        if (!GetLeaseReady(input->view.id)) return RoiError::Unavailable;
        auto reference=m_views->GetFeaturePort(input->view.id);
        const auto stamp=reference ? reference->GetRenderInputStamp():std::nullopt;
        if (!stamp || stamp->dataRevision!=request.definition.source) return RoiError::SourceMismatch;
        if (request.expectedRoi) {
            const auto previous=m_data->GetRoi(graph,*request.expectedRoi,request.definition.source);
            if (previous.error!=RoiError::None) return previous.error;
        }
        auto refs=preview.roi->GetDependencies();if(request.expectedRoi)refs.push_back(*request.expectedRoi);auto draftReaders=FeatureInternal::StartInputReads(graph,refs,"roi-draft-reader");if(!draftReaders)return RoiError::Unavailable;
        const auto targets=m_views->GetViews(m_config.targetViews);
        if (targets.empty() || targets.size()>64) return RoiError::InvalidRequest;
        std::vector<Binding> prepared;
        std::set<std::string> ids;
        for (const auto& view:targets) {
            if (!ids.insert(view.id).second) continue;
            auto port=m_views->GetFeaturePort(view.id); auto overlays=m_views->GetOverlayPort(view.id);
            if (!port || !overlays) return RoiError::Unavailable;
            prepared.push_back({overlays,port,std::make_shared<RoiOverlay>(view.role),view.id});
            prepared.back().overlay->SetSource(m_data->GetData(graph,request.definition.source));
            prepared.back().overlay->SetErrorNotifier([host=std::weak_ptr<FeatureHostControl>(m_host)]{NotifyOwner(host);});
        }
        if (!ids.count(input->view.id)) return RoiError::InvalidRequest;
        m_bindings.reserve(prepared.size());
        m_draftReaders=std::make_shared<const FeatureInternal::InputReads>(std::move(*draftReaders));m_request=request;
        m_request.expectedCatalogRevision.reset();m_updateTarget=request.expectedRoi;m_highlightedRoi=request.expectedRoi;RefreshShownHighlight();m_selection=RoiSelectionMode::Replace;m_applied=request.definition;m_operationStart=request.definition;
        const auto firstPrimitive=std::find_if(request.definition.nodes.begin(),request.definition.nodes.end(),
            [](const auto& node){return node.kind==RoiNodeKind::Primitive;});
        m_toolNodeIndex=static_cast<std::size_t>(std::distance(request.definition.nodes.begin(),firstPrimitive));
        m_tool=firstPrimitive!=request.definition.nodes.end()?firstPrimitive->primitive:RoiPrimitive{};
        m_state.preview=preview.roi;m_geometryDirty=true;
        m_history.clear();m_redo.clear();m_sliceBrushApplied=false;++m_state.previewRevision;
        if (!m_request.expectedSourceBinding) {
            const auto primary=m_data->GetDataBinding(graph,primaryVolumeBinding);
            if (primary && primary->target==request.definition.source) m_request.expectedSourceBinding=primary;
        }
        m_reference=std::move(reference);
        m_referenceViewId=input->view.id;
        // 所有候选先准备好；部分挂载失败保留清理失败的资源，供 Detach 重试。
        for (auto& binding:prepared) {
            m_bindings.push_back(std::move(binding));
            const auto& attached=m_bindings.back();
            if (!attached.service->AttachOverlay(attached.overlay)) { (void)ClearDraft(); return RoiError::Unavailable; }
        }
        if (reference3D) {
        m_representation=vtkSmartPointer<RoiBoxRepresentation>::New();
        m_representation->GetFaceProperty()->SetOpacity(0);m_representation->GetSelectedFaceProperty()->SetOpacity(0);
        m_representation->SetPlaceFactor(1);
        double bounds[6]{-1,1,-1,1,-1,1}; m_representation->PlaceWidget(bounds);
        m_widget=vtkSmartPointer<FeatureSupport::RoutedBoxWidget>::New(); m_widget->SetRepresentation(m_representation);
        SetWidgetBindings();
        m_widget->SetInteractor(input->interactor); m_widget->SetCurrentRenderer(input->renderer); m_widget->SetDefaultRenderer(input->renderer);
        vtkNew<vtkCallbackCommand> callback; callback->SetClientData(this);
        callback->SetCallback([](vtkObject*,unsigned long event,void* client,void*) {
            try { static_cast<Impl*>(client)->OnWidget(event); } catch (...) {}
        });
        for (auto event:{vtkCommand::StartInteractionEvent,vtkCommand::InteractionEvent,vtkCommand::EndInteractionEvent})
            m_widget->AddObserver(event,callback);
        }
        m_state.hasDraft=true; m_state.draft=request.definition;
        m_history={GetEditState()};
        SetupControlWidgets();
        if(!SetProjection()){m_state.displayError=RoiError::Unavailable;m_state.displayStatus=RoiDisplayStatus::Failed;}
        return RoiError::None;
    }
    RoiDrawingOptions m_drawingOptions;
    std::optional<RoiDrawingMode> m_drawing;
    std::string m_drawView;
    std::vector<std::array<int,2>> m_polygonVertices;
    std::array<int,2> m_polygonPress{};
    std::array<double,16> m_polygonCamera{};
    bool m_polygonLasso=false,m_polygonDoubleClick=false,m_polygonContinuing=false,m_insertedPoint=false;
    std::chrono::steady_clock::time_point m_polygonLastClick{};
    std::weak_ptr<RoiEditingHostFeature> m_feature;
    vtkWeakPointer<vtkRenderWindowInteractor> m_polygonInteractor;
    unsigned long m_polygonObserverTag=0;
    std::optional<RoiSliceControls::Handle> m_sliceHandle;
    RoiSparse::Point m_sliceDragStart{},m_sliceLegacyPoint{};
    RoiDefinition m_drawStart;RoiPrimitive m_drawPrimitive,m_drawToolStart;std::size_t m_drawToolIndexStart=0;RoiPlane m_drawPlane;
    std::vector<std::array<double,3>> m_drawPoints;std::array<double,16> m_drawDisplay=roiIdentityMatrix,m_drawPlaneMatrix=roiIdentityMatrix;std::array<int,4> m_drawViewport{};
    // 三维笔刷拾取失败时的退化平面：过源域中心、朝相机，保证拖动仍能生成点。
    std::vector<float> m_brushDepth;
    std::array<int,4> m_brushDepthViewport{};
    std::array<double,3> m_pickFallbackOrigin{},m_pickFallbackNormal{0,0,1};bool m_hasPickFallback=false;
    RoiEditingConfig m_config;
    std::thread::id m_owner;
    std::shared_ptr<TrustedDataPort> m_data;
    std::shared_ptr<FeatureViewDirectory> m_views;
    std::shared_ptr<FeatureViewService> m_reference;
    // D-14 attach-scoped lease capability; no public lease projection remains.
    FeatureInternal::ViewLeasePort* m_leasePort = nullptr;
    std::string m_referenceViewId;
    std::shared_ptr<const FeatureInternal::InputReads> m_draftReaders;
    std::vector<Binding> m_bindings;
    std::vector<ControlBinding> m_controlWidgets;
    std::string m_controlDragView;
    RoiPrimitive m_controlDragStartPrimitive;
    std::chrono::steady_clock::time_point m_nextSliceProjection{};
    bool m_sliceProjectionPending=false;
    RoiDefinition m_controlDragDefinition;
    std::array<double,16> m_controlDragModel=roiIdentityMatrix;
    std::size_t m_controlDragPointCount=0;
    bool m_controlDragActive=false,m_controlDragChanged=false,m_controlUpdating=false;
    std::map<DataRevisionRef,Shown> m_shown;
    std::optional<DataRevisionRef> m_highlightedRoi;
    RoiPrimitive m_tool;
    std::size_t m_toolNodeIndex=0,m_controlIndex=SIZE_MAX;
    RoiDefinition m_applied,m_operationStart,m_dragDefinition;
    std::vector<EditState> m_history,m_redo;
    EditState m_operationOrigin;
    std::optional<DataRevisionRef> m_updateTarget;
    bool m_operationApplied=false;
    // Worker/future hand-off: readers pin the prepared inputs, the opaque
    // candidate carries the only commit capability. Both are dropped on cancel,
    // stale serial, detach or a successful commit.
    std::shared_ptr<const RoiPreparedCandidate> m_operationCandidate;
    std::shared_ptr<const FeatureInternal::InputReads> m_operationReaders;
    RoiSelectionMode m_selection=RoiSelectionMode::Replace;
    RegionMesh m_draftMesh;
    RoiReadSnapshot m_draftMeshRead;
    bool m_geometryDirty=false,m_sliceBrushApplied=false;
    std::shared_ptr<CapMailbox> m_capMailbox=std::make_shared<CapMailbox>();
    std::shared_ptr<ProjectionWake> m_projectionWake=std::make_shared<ProjectionWake>();
    std::map<std::string,VolumeBinding> m_volumeBindings;std::uint64_t m_volumeVersion=0;bool m_volumeDirty=false;
    std::optional<RenderInternal::EffectState> m_volumeEffectState;
    std::future<DisplayResult> m_displayFuture;
    std::optional<DisplayWork> m_displayRunning;std::vector<DisplayWork> m_displayQueue;
    std::shared_ptr<std::atomic<bool>> m_displayCancel;
    std::shared_ptr<DisplayChannel> m_displayChannel;
    std::shared_ptr<RegionProduct> m_displayProduct;
    std::future<PreparedOperation> m_future;
    std::thread m_worker;
    std::shared_ptr<std::atomic<bool>> m_workerFinishing;
    // 挂载上下文是临时参数；端口必须保留到异步任务停止，保证完成通知可达。
    std::shared_ptr<FeatureHostControl> m_host;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    std::optional<RoiOperationRequest> m_pending,m_operation;
    std::uint64_t m_serial=0,m_runningSerial=0;
    vtkSmartPointer<vtkBoxWidget2> m_widget;
    vtkSmartPointer<RoiBoxRepresentation> m_representation;
    RoiRequest m_request;
    RoiEditingState m_state;
    std::array<double,16> m_displayMatrix=roiIdentityMatrix, m_dragStart=roiIdentityMatrix;
    bool m_isDragCancelled=false;
    bool m_nativeInputActive=false;
    bool m_isPublishing=false;
    bool m_isDetaching=false;
};
RoiEditingHostFeature::RoiEditingHostFeature(RoiEditingConfig config):m_impl(std::make_unique<Impl>(std::move(config))) {}
RoiEditingHostFeature::~RoiEditingHostFeature() noexcept = default;
std::string_view RoiEditingHostFeature::GetFeatureId() const noexcept {return "roi-editing";}
FeatureDataContract RoiEditingHostFeature::GetDataContract() const
{
    return {{{"source-data",DataFacets::scalarGrid3D,false},{"roi",DataFacets::roiGeometry,false}},
        {{"roi",DataTypes::roiGeometry,{DataFacets::roiGeometry}}}};
}
bool RoiEditingHostFeature::AttachHost(const HostFeatureContext& context)
{
    if (m_impl->m_state.isAttached || !context.data || !context.views) return false;
    m_impl->m_owner=std::this_thread::get_id(); m_impl->m_data=context.data; m_impl->m_views=context.views;m_impl->m_host=context.host;
    // D-14: attach-scoped lease capability. Independent test hosts expose no
    // port and therefore have no lease contract.
    m_impl->m_leasePort=FeatureInternal::GetViewLeasePort(context);
    const auto weak=weak_from_this();
    m_impl->m_feature=weak;
    if(context.host && !weak.expired()) {
        HostInputBinding binding;binding.featureId=std::string(GetFeatureId());binding.targetViews=m_impl->m_config.targetViews;
        InteractionActionInfo draw;draw.actionId="roi.draw";draw.ownerId=binding.featureId;
        draw.bindings.push_back({"roi.draw.drag",{InputTriggerKind::Drag,InputMouseButton::Primary},true,{},binding.featureId,{InputTriggerKind::Drag}});
        binding.actions.push_back(std::move(draw));
        InteractionActionInfo brushRadius;
        brushRadius.actionId="roi.brush.radius";
        brushRadius.ownerId=binding.featureId;
        brushRadius.bindings.push_back({"roi.brush.radius.increase",{InputTriggerKind::WheelForward,InputMouseButton::None,1,6},
            true,{},binding.featureId,{InputTriggerKind::WheelForward}});
        brushRadius.bindings.push_back({"roi.brush.radius.decrease",{InputTriggerKind::WheelBackward,InputMouseButton::None,1,6},
            true,{},binding.featureId,{InputTriggerKind::WheelBackward}});
        binding.actions.push_back(std::move(brushRadius));
        InteractionActionInfo cancelPolygon;
        cancelPolygon.actionId="roi.polygon.cancel";cancelPolygon.ownerId=binding.featureId;
        cancelPolygon.bindings.push_back({"roi.polygon.cancel.press",{InputTriggerKind::PointerPress,InputMouseButton::Secondary},
            true,{},binding.featureId,{InputTriggerKind::PointerPress}});
        binding.actions.push_back(std::move(cancelPolygon));
        InteractionActionInfo box;box.actionId="roi.box.edit";box.ownerId=binding.featureId;
        const auto addBox=[&](const char* key,InputMouseButton button,std::uint8_t required,std::uint8_t forbidden){
            BindingScope scope;scope.viewClass=InteractionViewClass::ThreeD;
            box.bindings.push_back({key,{InputTriggerKind::Drag,button,required,forbidden},true,scope,"widget:roi",{InputTriggerKind::Drag}});
        };
        addBox("roi.box.select.drag",InputMouseButton::Primary,0,3);
        addBox("roi.box.translate.drag",InputMouseButton::Middle,0,0);
        addBox("roi.box.translate.shift",InputMouseButton::Primary,1,2);
        addBox("roi.box.scale.drag",InputMouseButton::Secondary,0,0);
        addBox("roi.box.translate.ctrl",InputMouseButton::Primary,2,1);
        binding.actions.push_back(std::move(box));
        InteractionActionInfo control;control.actionId="roi.control.edit";control.ownerId=binding.featureId;
        {
            BindingScope scope;scope.viewClass=InteractionViewClass::ThreeD;
            control.bindings.push_back({"roi.control.select.drag",
                {InputTriggerKind::Drag,InputMouseButton::Primary},true,scope,"widget:roi-control",{InputTriggerKind::Drag}});
        }
        binding.actions.push_back(std::move(control));
        binding.getIsActionAvailable=[weak](std::string_view id,const InteractionEvent& e){
            const auto f=weak.lock();if(!f)return false;
            if(id=="roi.brush.radius")return f->m_impl->CanAdjustBrushRadius(e);
            if(id=="roi.control.edit"){
                const auto& p=*f->m_impl;
                if(!p.m_drawing || *p.m_drawing!=RoiDrawingMode::EditControlPoint)return false;
                const auto* widget=p.GetControlWidget(e.viewId);
                return widget && widget->GetInputAccepted(e.x,e.y);
            }
            if(id=="roi.polygon.cancel"){
                const auto& p=*f->m_impl;
                return p.GetHasPendingPolygon() && e.viewId==p.m_drawView;
            }
            if(id=="roi.draw"){
                const auto& p=*f->m_impl;
                if(!p.m_drawing.has_value())return false;
                if(*p.m_drawing==RoiDrawingMode::SliceCircle || *p.m_drawing==RoiDrawingMode::SliceEllipse){
                    const auto input=p.m_views->GetInputView({e.viewId});
                    // Keep the 3D primary drag available to navigation.
                    return input && IsSliceView(input->view.role);
                }
                if(*p.m_drawing==RoiDrawingMode::EditControlPoint){
                    const auto input=p.m_views->GetInputView({e.viewId});
                    if(!input)return false;
                    const auto role=input->view.role;
                    const bool threeD=role==HostRenderViewRole::Primary3D || role==HostRenderViewRole::Composite3D;
                    // Native and point widgets own spatial gestures in 3D.
                    return threeD?p.m_tool.shape==RoiShape::ProjectedContour
                        :p.m_tool.shape!=RoiShape::ProjectedContour && !(p.m_tool.shape==RoiShape::Brush && p.m_tool.height==0);
                }
                return true;
            }
            if(id!="roi.box.edit")return true;
            const auto& p=*f->m_impl;const auto input=p.m_views->GetInputView({e.viewId});
            return p.CanUseBoxWidget()&&p.m_widget->GetEnabled()&&input&&input->interactor==p.m_widget->GetInteractor()
                &&p.m_representation->ComputeInteractionState(e.x,e.y)!=vtkBoxRepresentation::Outside;
        };
        binding.getIsCaptureActive=[weak](std::string_view){const auto f=weak.lock();return f&&(f->m_impl->m_state.isDragging||f->m_impl->m_nativeInputActive||f->m_impl->m_controlDragActive);};
        binding.onBindingsChanged=[weak](const std::vector<EffectiveBinding>&){if(const auto f=weak.lock()){f->m_impl->SetWidgetBindings();f->m_impl->SetControlWidgetBindings();}};
        for(const auto* id:{"interaction.confirm","interaction.cancel","interaction.undo","interaction.redo","roi.commit"}) {
            InteractionActionInfo info;info.actionId=id;info.ownerId=binding.featureId;info.isTriggerable=true;info.isCurrentToolCommand=info.actionId.substr(0,12)=="interaction.";binding.actions.push_back(std::move(info));
        }
        binding.onAction=[weak](std::string_view action,const InteractionEvent& event,const std::optional<HostSemanticTarget>&){
            const auto f=weak.lock();if(!f)return InteractionResult{};
            if(action=="roi.brush.radius")return f->m_impl->AdjustBrushRadius(event);
            if(action=="roi.box.edit")return f->m_impl->OnBoxInput(event);
            if(action=="roi.control.edit")return f->m_impl->OnControlInput(event);
            if(event.eventKind==InteractionEventKind::Cancel && f->m_impl->m_controlDragActive){
                f->m_impl->CancelControlGesture(true);
                return InteractionResult{true,true,true};
            }
            if(action=="roi.draw"||action=="roi.polygon.cancel"||event.eventKind==InteractionEventKind::Cancel) {
                auto routed=event;
                routed.phase=event.eventKind==InteractionEventKind::PointerMove?InputPhase::Update
                    :event.eventKind==InteractionEventKind::PrimaryRelease||event.eventKind==InteractionEventKind::SecondaryRelease||event.eventKind==InteractionEventKind::MiddleRelease?InputPhase::End:InputPhase::Begin;
                return f->m_impl->OnInput(routed);
            }
            RoiEditingRequest request;
            if(action=="interaction.confirm" && f->m_impl->GetHasPendingPolygon())
                return InteractionResult{true,true,f->m_impl->FinishPolygon()};
            if(action=="interaction.confirm"||action=="roi.commit")request.action=RoiEditingAction::Commit;
            else if(action=="interaction.undo")request.action=RoiEditingAction::Undo;
            else if(action=="interaction.redo")request.action=RoiEditingAction::Redo;
            else if(action=="interaction.cancel") {
                if(f->m_impl->m_controlDragActive){f->m_impl->CancelControlGesture(true);return InteractionResult{true,true};}
                if(f->m_impl->GetHasPendingPolygon()){
                    f->m_impl->CancelDrawing(true);return InteractionResult{true,true};
                }
                if(f->m_impl->m_drawing){f->m_impl->CancelDrawing(true);f->m_impl->m_drawing.reset();return InteractionResult{true,true};}
                request.action=RoiEditingAction::Cancel;
            } else return InteractionResult{};
            if(request.action==RoiEditingAction::Commit){
                // Input-triggered commit uses the async contract so a running
                // candidate defers the save instead of rejecting the gesture.
                const auto admission=f->SendRequestAsync(request,{});
                const bool ok=admission.status==RoiEditingAdmissionStatus::Accepted;
                return InteractionResult{true,true,ok};
            }
            const auto result=f->SendRequest(request);const bool ok=result.error==RoiError::None;
            return InteractionResult{true,true,ok};
        };
        binding.onTrigger=[weak](std::string_view id,const ActionContext& context){
            const auto f=weak.lock();if(!f)return ActionTriggerResult{};
            if(id=="interaction.confirm" && f->m_impl->GetHasPendingPolygon()){
                const bool applied=f->m_impl->FinishPolygon();
                return MakeActionTriggerResult(applied?ActionAdmissionStatus::Accepted:ActionAdmissionStatus::Rejected,
                    applied?std::optional<ActionFinalStatus>(ActionFinalStatus::Completed):std::nullopt,0);
            }
            if(id=="interaction.confirm"||id=="roi.commit") {
                RoiEditingRequest request;request.action=RoiEditingAction::Commit;
                if(f->m_impl->m_state.isComputing
                    || f->m_impl->m_state.isSaving) {
                    // Deferred save: accepted through the async contract and
                    // settled on the owner tick after the candidate exists.
                    const auto admission=f->SendRequestAsync(request,{});
                    return MakeActionTriggerResult(
                        admission.status==RoiEditingAdmissionStatus::Accepted
                            ? ActionAdmissionStatus::Accepted : ActionAdmissionStatus::Rejected,
                        std::nullopt, 0);
                }
                const auto result=f->SendRequest(request);
                return MakeActionTriggerResult(
                    result.error==RoiError::None
                        ? ActionAdmissionStatus::Accepted : ActionAdmissionStatus::Rejected,
                    result.error==RoiError::None
                        ? std::optional<ActionFinalStatus>(ActionFinalStatus::Completed)
                        : std::nullopt,
                    result.commitId);
            }
            InteractionEvent event;event.viewId=context.viewId;event.area=context.area;
            RoiEditingRequest request;
            if(id=="interaction.undo")request.action=RoiEditingAction::Undo;
            else if(id=="interaction.redo")request.action=RoiEditingAction::Redo;
            else if(id=="interaction.cancel") {
                if(f->m_impl->m_controlDragActive){f->m_impl->CancelControlGesture(true);return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);}
                if(f->m_impl->GetHasPendingPolygon()){
                    f->m_impl->CancelDrawing(true);
                    return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);
                }
                if(f->m_impl->m_drawing){f->m_impl->CancelDrawing(true);f->m_impl->m_drawing.reset();return MakeActionTriggerResult(ActionAdmissionStatus::Accepted,ActionFinalStatus::Completed,0);}
                request.action=RoiEditingAction::Cancel;
            } else return ActionTriggerResult{};
            const auto result=f->SendRequest(request);return MakeActionTriggerResult(result.error==RoiError::None?ActionAdmissionStatus::Accepted:ActionAdmissionStatus::Rejected,result.error==RoiError::None?std::optional<ActionFinalStatus>(ActionFinalStatus::Completed):std::nullopt,result.commitId);
        };
        if(!context.host->AttachInput(std::move(binding))){m_impl->m_leasePort=nullptr;m_impl->m_host.reset();m_impl->m_data.reset();m_impl->m_views.reset();return false;}
    }
    m_impl->m_capMailbox->active=true;m_impl->m_capMailbox->owner=std::this_thread::get_id();m_impl->m_capMailbox->host=m_impl->m_host;
    m_impl->m_projectionWake->SetHost(m_impl->m_host);
    m_impl->m_state.isAttached=true; return true;
}
bool RoiEditingHostFeature::DetachHost()
{
    auto& state=*m_impl;
    if (!state.m_state.isAttached) return true;
    if (state.GetAccessError()!=RoiError::None) return false;
    // Detach admission is the settlement point: whether the teardown below
    // succeeds or fails, accepted async records terminate exactly once here.
    // Set the detaching gate first so a reentrant callback cannot start work.
    state.m_isDetaching=true;
    // Logical teardown first: records are sealed, the draft is cleared while
    // the detaching gate rejects reentry, and only then Cancelled is delivered.
    // Resource teardown/retries follow; a failed StopWork still terminated the
    // accepted records exactly once.
    auto sealed=state.SealAsyncCompletions();
    Impl::SealedSettlementGuard guard(sealed);
    state.m_capMailbox->active=false;state.m_capMailbox->pending.clear();state.m_projectionWake->SetHost({});
    const bool cleared=state.ClearDraft();
    guard.Release();
    state.SettleSealedCompletions(sealed);
    if(!cleared)return false;
    state.m_displayQueue.clear();
    // false 表示仍挂载且停止接纳请求；保留端口供后续 tick/Detach/Stop 重试。
    if(!state.StopWork())return false;
    if(state.m_host && !state.m_host->DetachInput(GetFeatureId()))return false;
    state.m_host.reset();
    state.ClearCommitted();
    // D-14: the attachment-scoped lease capability dies with the attachment.
    state.m_leasePort=nullptr; state.m_referenceViewId.clear();
    state.m_data.reset(); state.m_views.reset(); state.m_state.isAttached=false;state.m_isDetaching=false;
    // 解绑后不再有该功能侧的渲染轮询：冲刷已完成的帧 fence，释放 PinFrame
    // 持有的显示快照与输入读取租约；仍在途的帧由 fence 完成回调负责。
    (void)RenderFrameLifetime::PollAll();
    return true;
}
bool RoiEditingHostFeature::OnHostTick()
{
    auto& state=*m_impl;
    if (state.GetAccessError()!=RoiError::None) return false;
    RoiSparseProjection::Layer::PollFrames();
    for(const auto& item:state.m_volumeBindings){
        const auto display=item.second.effect->GetState();
        if(display.status!=RenderInternal::EffectStatus::Idle && display.stagedRevision==state.m_volumeVersion){
            state.m_volumeEffectState=display;
        }
    }
    if(state.m_isDetaching)return state.StopWork();
    if(!state.GetDraftCurrent()){
        // Source mismatch seals the accepted records, clears the draft, and
        // only then delivers Cancelled; a reentrant Begin keeps its new draft.
        auto sealed=state.SealAsyncCompletions();
        Impl::SealedSettlementGuard guard(sealed);
        state.m_state.error=RoiError::SourceMismatch;
        const bool cleared=state.ClearDraft();
        guard.Release();
        state.SettleSealedCompletions(sealed);
        if(!cleared)return false;
    }
    state.PollOperation();
    state.SetCommittedCurrent();
    // Deliver accepted async completions after the engine has reached a
    // terminal state; the commit record runs its internal CommitDraft before
    // the callback observes the result.
    state.SettleAsyncCompletions();
    state.RefreshVolumes();state.PollDisplay();state.QueueSliceUpdates();state.StartDisplay();
    if(!state.m_state.isDragging)state.RefreshSelectedSections();
    for(const auto& binding:state.m_bindings)if(binding.overlay->GetProjectionNeedsRender())(void)binding.view->SetRenderNeeded();
    for(const auto& shown:state.m_shown)for(const auto& binding:shown.second.bindings)if(binding.overlay->GetProjectionNeedsRender())(void)binding.view->SetRenderNeeded();
    if (!state.m_state.hasDraft) return true;
    const auto stamp=state.m_reference->GetRenderInputStamp();
    bool isSourceCurrent=true;
    if (state.m_request.expectedSourceBinding) {
        const auto binding=state.m_data->GetDataBinding(state.m_data->GetDataGraph(),state.m_request.expectedSourceBinding->name);
        isSourceCurrent=binding && binding->revision==state.m_request.expectedSourceBinding->revision
            && binding->target==state.m_request.expectedSourceBinding->target;
    }
    if (!state.GetReferenceLeaseReady() || !stamp || !isSourceCurrent || stamp->dataRevision!=state.m_request.definition.source) {
        state.m_state.error=RoiError::SourceMismatch; return state.ClearDraft();
    }
    const auto matrix=state.m_reference->GetModelToWorld();
    // 固定形状不每帧置脏；展示矩阵变化才重新投影。
    const bool sliceDue=state.m_sliceProjectionPending && std::chrono::steady_clock::now()>=state.m_nextSliceProjection;
    if(state.m_sliceProjectionPending && !sliceDue)state.m_projectionWake->Schedule(state.m_nextSliceProjection);
    const bool refreshAll=!matrix || *matrix!=state.m_displayMatrix || state.m_state.displayError==RoiError::Unavailable;
    if (refreshAll || sliceDue) {
        try{
            if(refreshAll || !state.m_state.isDragging)(void)state.SetProjection();
            else state.SetPendingSliceProjection();
        }catch(...){state.m_state.displayError=RoiError::Unavailable;state.m_state.displayStatus=RoiDisplayStatus::Failed;}
    }
    return true;
}
RoiResult RoiEditingHostFeature::SendRequest(const RoiEditingRequest& request)
{
    auto& state=*m_impl; RoiResult result; result.error=state.GetAccessError();
    if (result.error!=RoiError::None) return result;
    if(state.m_isDetaching){result.error=RoiError::Unavailable;return result;}
    if (request.action==RoiEditingAction::BeginOperation
        || request.action==RoiEditingAction::SetOperation) {
        result.error=RoiError::InvalidRequest;
        result.message="deferred ROI operation requires SendOperationAsync.";
        return result;
    }
    if ((request.action==RoiEditingAction::Begin && !request.draft)
        || (request.draft && request.action!=RoiEditingAction::Begin && request.action!=RoiEditingAction::SetDraft && request.action!=RoiEditingAction::Commit && request.action!=RoiEditingAction::SetMetadata)
        || (request.action==RoiEditingAction::SetDraft && !request.primitive && !request.selection)
        || (request.drawingOptions && request.action!=RoiEditingAction::BeginDrawing)
        || (request.editsActivePrimitive && (request.action!=RoiEditingAction::SetDraft || !request.primitive))
        || (request.primitive && request.action!=RoiEditingAction::SetDraft && request.action!=RoiEditingAction::Commit)
        || ((request.action==RoiEditingAction::BeginOperation || request.action==RoiEditingAction::SetOperation)!=request.operation.has_value())
        || (request.selection && request.action!=RoiEditingAction::SetDraft && request.action!=RoiEditingAction::Commit
            && request.action!=RoiEditingAction::BeginDrawing)
        || (request.action==RoiEditingAction::Commit && request.selection && !request.primitive)
        || (request.output && request.action!=RoiEditingAction::SetDraft && request.action!=RoiEditingAction::Commit && request.action!=RoiEditingAction::SetMetadata)
        || ((request.action==RoiEditingAction::SetPresentation)!=request.presentation.has_value())
        || (request.action==RoiEditingAction::SetPresentation && !request.roi)
        || (request.action==RoiEditingAction::SetVisible && !request.isVisible)) {result.error=RoiError::InvalidRequest; return result;}
    try {
        switch (request.action) {
        case RoiEditingAction::Begin: result.error=state.Begin(*request.draft); break;
        case RoiEditingAction::BeginDrawing:
        {
            if(!state.m_state.hasDraft || !request.drawing
                || (*request.drawing==RoiDrawingMode::EditControlPoint
                    && (state.m_toolNodeIndex>=state.m_request.definition.nodes.size()
                        || state.m_request.definition.nodes[state.m_toolNodeIndex].kind!=RoiNodeKind::Primitive
                        || state.m_request.definition.nodes[state.m_toolNodeIndex].primitive.shape!=state.m_tool.shape
                        || GetControlPoints(state.m_tool).empty()))){
                result.error=RoiError::InvalidRequest;break;
            }
            const auto options=request.drawingOptions.value_or(RoiDrawingOptions{});
            if((options.brushRadius && (!std::isfinite(*options.brushRadius) || *options.brushRadius<=0.))
                || (options.sliceDepth && (!std::isfinite((*options.sliceDepth)[0])
                    || !std::isfinite((*options.sliceDepth)[1]) || (*options.sliceDepth)[0]>=(*options.sliceDepth)[1]))){
                result.error=RoiError::InvalidRequest;break;
            }
            state.CancelControlGesture(true);
            state.CancelDrawing(true);
            state.m_drawing=request.drawing;
            state.m_drawingOptions=options;
            state.m_state.pickedSeed.reset();
            if(request.selection)state.m_selection=*request.selection;
            (void)state.SetProjection();result.error=RoiError::None;break;
        }
        case RoiEditingAction::EndDrawing:
            state.CancelControlGesture(true);state.CancelDrawing(true);state.m_drawing.reset();
            try{(void)state.SetProjection();}catch(...){}
            state.UpdateControlWidgets();result.error=RoiError::None;break;
        case RoiEditingAction::SetDraft:
            if (!state.m_state.hasDraft || state.m_state.isDragging) {result.error=RoiError::InvalidRequest; break;}
            {
                // 有效几何和元信息成为草稿；显示状态独立报告。
                if(request.draft && (request.draft->definition.source!=state.m_request.definition.source
                    || request.draft->metadata.name.empty() || request.draft->metadata.name.size()>256
                    || request.draft->metadata.group.size()>256 || request.draft->metadata.description.size()>4096)) {result.error=RoiError::InvalidRequest;break;}
                if(!request.primitive){
                    if(request.draft || request.output){result.error=RoiError::InvalidRequest;break;}
                    state.m_selection=*request.selection;
                    result.error=RoiError::None;break;
                }
                if(request.output){
                    result.error=state.GetOutputError(*request.output);
                    if(result.error!=RoiError::None)break;
                }
                if(request.editsActivePrimitive){
                    if(state.m_toolNodeIndex>=state.m_request.definition.nodes.size()
                        || state.m_request.definition.nodes[state.m_toolNodeIndex].kind!=RoiNodeKind::Primitive
                        || request.primitive->shape!=state.m_tool.shape || state.m_operation){
                        result.error=RoiError::InvalidRequest;break;
                    }
                    const auto previous=state.m_tool;
                    const bool changed=!SamePrimitive(previous,*request.primitive);
                    if(changed){
                        auto definition=state.m_request.definition;
                        state.m_tool=*request.primitive;
                        definition.nodes[state.m_toolNodeIndex].primitive=state.m_tool;
                        result.error=state.SetDefinition(std::move(definition));
                        if(result.error!=RoiError::None){state.m_tool=previous;break;}
                    }
                    if(request.output)(void)state.SetOutput(*request.output);
                    if(request.draft)state.m_request.metadata=request.draft->metadata;
                    if(changed)state.SetHistory();
                }else{
                    if(!request.selection && (state.m_request.definition.nodes.size()!=1
                        || request.primitive->shape!=state.m_tool.shape)){result.error=RoiError::InvalidRequest;break;}
                    const auto previousSelection=state.m_selection;
                    if(request.selection)state.m_selection=*request.selection;
                    result.error=state.SetSelection(*request.primitive);
                    if(result.error!=RoiError::None)state.m_selection=previousSelection;
                    else if(request.output)(void)state.SetOutput(*request.output);
                    if(result.error==RoiError::None && request.draft)state.m_request.metadata=request.draft->metadata;
                }
            }
            break;
        case RoiEditingAction::CancelSave:
        {
            // A user-cancelled save must not publish a previously accepted
            // deferred commit; the operation preview stays intact. The save
            // state changes before the record callback runs.
            auto sealedCommit=state.SealCommitCompletion();
            state.m_state.isSaving=false;
            state.SettleSealedCommitCompletion(sealedCommit);
            result.error=RoiError::None;break;
        }
        case RoiEditingAction::Commit:
            // Reject before ApplyCommitRequest mutates selection/output/metadata.
            // Early return also avoids the shared tail writing state.error.
            if(state.m_state.isComputing || state.m_state.isSaving){
                result.error=RoiError::InvalidRequest;
                result.message="deferred ROI commit requires SendRequestAsync.";
                return result;
            }
            result.error=state.ApplyCommitRequest(request);
            if(result.error==RoiError::None) result=state.CommitDraft();
            break;
        case RoiEditingAction::SetMetadata:
            if (!state.m_state.hasDraft || !request.draft || request.draft->metadata.name.empty() || request.draft->metadata.name.size()>256 || request.draft->metadata.group.size()>256 || request.draft->metadata.description.size()>4096) {result.error=RoiError::InvalidRequest;break;}
            if(request.output){result.error=state.SetOutput(*request.output);if(result.error!=RoiError::None)break;}
            state.SetMetadata(request.draft->metadata);result.error=RoiError::None;break;
        case RoiEditingAction::SetPresentation:result=state.SetPresentation(*request.roi,*request.presentation);break;
        case RoiEditingAction::ShowRoi:
            result.error=request.roi ? state.ShowRoi(*request.roi,request.isVisible.value_or(true)):RoiError::InvalidRequest;break;
        case RoiEditingAction::ApplySelection:
            if (!state.m_state.hasDraft || state.m_state.isComputing) {result.error=RoiError::InvalidRequest;break;}
            state.ApplyCandidate();result.error=RoiError::None;break;
        case RoiEditingAction::BeginOperation:
        case RoiEditingAction::SetOperation:
            result.error=state.StartOperation(*request.operation,
                request.action==RoiEditingAction::BeginOperation).error;break;
        case RoiEditingAction::ApplyOperation:
            if (!state.m_state.hasDraft || state.m_state.isComputing || state.m_state.operation.error!=RoiError::None) {result.error=RoiError::InvalidRequest;break;}
            state.ApplyCandidate();result.error=RoiError::None;break;
        case RoiEditingAction::CancelOperation:
        {
            if (!state.m_state.hasDraft || !state.m_operation || state.m_operationApplied) {result.error=RoiError::InvalidRequest;break;}
            // Seal first, finish the cancellation/restored edit state, then
            // deliver Cancelled. A reentrant new operation owns its pending
            // work and record after this returns.
            auto sealed=state.SealAsyncCompletions();
            ++state.m_serial;if (state.m_cancel) state.m_cancel->store(true);state.m_pending.reset();state.m_operation.reset();
            state.m_operationCandidate.reset();state.m_operationReaders.reset();
            state.m_state.isComputing=false;state.m_state.isSaving=false;state.m_state.operation={};
            try {result.error=state.SetEditState(state.m_operationOrigin);}
            catch (...) {result.error=RoiError::Unavailable;}
            state.SettleSealedCompletions(sealed);
            break;
        }
        case RoiEditingAction::Undo:
            if (!state.m_state.hasDraft || state.m_state.isComputing || state.m_history.size()<2) {result.error=RoiError::InvalidRequest;break;}
            result.error = state.SetEditState(state.m_history[state.m_history.size() - 2], true);
            break;
        case RoiEditingAction::Redo:
            if (!state.m_state.hasDraft || state.m_state.isComputing || state.m_redo.empty()) {result.error=RoiError::InvalidRequest;break;}
            result.error = state.SetEditState(state.m_redo.back(), false);
            break;
        case RoiEditingAction::Cancel:
        {
            // Clear the draft before delivery: a reentrant Begin from the
            // Cancelled callback creates the draft that must survive the return.
            auto sealed=state.SealAsyncCompletions();
            Impl::SealedSettlementGuard guard(sealed);
            result.error=state.ClearDraft() ? RoiError::None:RoiError::Unavailable;
            guard.Release();
            state.SettleSealedCompletions(sealed);
            break;
        }
        case RoiEditingAction::SetVisible:
            {
                if(state.m_controlDragActive)state.CancelControlGesture(true);
                if (request.roi || (!state.m_state.hasDraft && state.m_state.committedRoi)) {
                    result.error=state.ShowRoi(request.roi ? *request.roi:*state.m_state.committedRoi,*request.isVisible);break;
                }
                if (!*request.isVisible && state.m_state.hasDraft) {
                    if (state.m_nativeInputActive) {
                        InteractionEvent event;
                        event.eventKind = InteractionEventKind::Cancel;
                        (void)state.OnBoxInput(event);
                    }
                    if (!state.m_drawView.empty() || state.GetHasPendingPolygon()) state.CancelDrawing(true);
                    state.m_state.isVisible = false;
                    if (state.m_widget) state.m_widget->SetEnabled(false);
                    for (auto& control : state.m_controlWidgets)
                        if (control.widget) control.widget->SetEnabled(false);
                    for (const auto& binding : state.m_bindings) {
                        binding.overlay->SetHandles(state.m_tool, false);
                        binding.overlay->SetRegionVisible(false);
                        (void)binding.view->SetRenderNeeded();
                    }
                    state.RefreshSelectedSections();
                    result.error = RoiError::None;
                    break;
                }
                const auto previous=state.m_state.isVisible;
                state.m_state.isVisible=*request.isVisible;
                if (state.m_state.hasDraft && !state.SetProjection()) {
                    state.m_state.isVisible=previous; result.error=RoiError::Unavailable;
                } else { result.error=RoiError::None; }
            }
            break;
        default: result.error=RoiError::InvalidRequest; break;
        }
    } catch (...) { if (request.action==RoiEditingAction::Begin) (void)state.ClearDraft(); result.error=RoiError::Unavailable;}
    state.m_state.error=result.error;
    if(result.error==RoiError::None)if(const auto host=state.m_host) {
        if (!state.m_state.hasDraft) (void)host->SetInputOwner(GetFeatureId(), false);
        else if (request.action == RoiEditingAction::Begin || request.action == RoiEditingAction::BeginDrawing
            || (request.action == RoiEditingAction::SetVisible && !request.roi))
            (void)host->SetInputOwner(GetFeatureId(), state.m_state.isVisible);
    }
    return result;
}
RoiEditingAdmission RoiEditingHostFeature::SendRequestAsync(
    const RoiEditingRequest& request, RoiEditingCompletion onComplete)
{
    auto& state=*m_impl;
    // Owner/attachment preconditions run before any accepted record can move: a
    // rejected request must leave the previous completion untouched.
    const auto access=state.GetAccessError();
    if(access!=RoiError::None)return {RoiEditingAdmissionStatus::Rejected,access};
    if(state.m_isDetaching)return {RoiEditingAdmissionStatus::Rejected,RoiError::Unavailable};
    if(request.action==RoiEditingAction::BeginOperation||request.action==RoiEditingAction::SetOperation){
        // Candidate operations must use SendOperationAsync so the caller's
        // callback receives a RoiOperationResult; a commit completion cannot
        // settle an operation record.
        return {RoiEditingAdmissionStatus::Rejected,RoiError::InvalidRequest};
    }
    if(request.action!=RoiEditingAction::Commit){
        const auto result=SendRequest(request);
        if(result.error!=RoiError::None)return {RoiEditingAdmissionStatus::Rejected,result.error};
        Impl::InvokeCompletion(onComplete,result);
        return {RoiEditingAdmissionStatus::Accepted,RoiError::None};
    }
    // Commit admission is split so a deferred request never calls the
    // synchronous entry, which rejects while a candidate is still computing.
    // The record binds to the draft serial seen at admission, before request
    // updates can reenter and advance it.
    const auto commitSerial=state.m_serial;
    const auto applied=state.ApplyCommitRequest(request);
    if(applied!=RoiError::None)return {RoiEditingAdmissionStatus::Rejected,applied};
    if(state.m_state.isComputing || state.m_state.isSaving){
        (void)state.AdmitCommitCompletion(std::move(onComplete),commitSerial);
        return {RoiEditingAdmissionStatus::Accepted,RoiError::None};
    }
    RoiResult result;
    try {result=state.CommitDraft();}
    catch(...){result={};result.error=RoiError::CommitFailed;result.message="ROI async commit failed.";}
    state.m_state.error=result.error;
    if(result.error!=RoiError::None)return {RoiEditingAdmissionStatus::Rejected,result.error};
    // The immediate commit supersedes any older accepted commit record only
    // after this request was admitted successfully.
    state.CancelCommitCompletion();
    Impl::InvokeCompletion(onComplete,result);
    return {RoiEditingAdmissionStatus::Accepted,RoiError::None};
}
RoiEditingAdmission RoiEditingHostFeature::SendOperationAsync(
    const RoiOperationRequest& request, bool begins,
    RoiOperationCompletion onComplete)
{
    auto& state=*m_impl;
    const auto access=state.GetAccessError();
    if(access!=RoiError::None)return {RoiEditingAdmissionStatus::Rejected,access};
    if(state.m_isDetaching)return {RoiEditingAdmissionStatus::Rejected,RoiError::Unavailable};
    // Use the operation entry directly so the admission record carries the
    // serial assigned to this request, not a serial advanced by a reentrant
    // cancellation callback.
    std::uint64_t admittedSerial=0;
    Impl::OperationStartResult started{RoiError::Unavailable,false};
    try { started=state.StartOperation(request,begins,&admittedSerial); }
    catch(...) { return {RoiEditingAdmissionStatus::Rejected,RoiError::Unavailable}; }
    state.m_state.error=started.error;
    if(started.isDeferred){
        (void)state.AdmitOperationCompletion(std::move(onComplete),admittedSerial);
        return {RoiEditingAdmissionStatus::Accepted,RoiError::None};
    }
    if(started.error!=RoiError::None)return {RoiEditingAdmissionStatus::Rejected,started.error};
    auto operation=state.m_state.operation;
    Impl::InvokeCompletion(onComplete,std::move(operation));
    return {RoiEditingAdmissionStatus::Accepted,RoiError::None};
}
RoiVolumeEffectTestState RoiEditingHostFeature::GetVolumeEffectStateForTests() const
{
    const auto& state=*m_impl;
    if(!state.m_volumeEffectState) return {};
    const auto& effect=*state.m_volumeEffectState;
    return { true,
        effect.status==RenderInternal::EffectStatus::Ready,
        effect.status==RenderInternal::EffectStatus::Failed,
        effect.renderedRevision };
}
RoiEditingState RoiEditingHostFeature::GetState() const
{
    if (m_impl->m_owner!=std::thread::id{} && m_impl->m_owner!=std::this_thread::get_id()) {
        RoiEditingState state; state.error=RoiError::WrongThread; return state;
    }
    auto state=m_impl->m_state;
    state.selection=m_impl->m_selection;
    state.drawingBrushRadius=m_impl->GetDrawingBrushRadius();
    state.output=m_impl->m_operation?m_impl->m_operation->output:m_impl->m_request.action==RoiAction::Create?RoiOutputMode::CreateNew:RoiOutputMode::UpdateTarget;
    if(state.hasDraft && m_impl->m_toolNodeIndex<m_impl->m_request.definition.nodes.size()
        && m_impl->m_request.definition.nodes[m_impl->m_toolNodeIndex].kind==RoiNodeKind::Primitive
        && m_impl->m_request.definition.nodes[m_impl->m_toolNodeIndex].primitive.shape==m_impl->m_tool.shape)state.tool=m_impl->m_tool;
    state.displayFailures.clear();state.visibleRois.clear();
    if(state.hasDraft && state.displayStatus!=RoiDisplayStatus::Empty && state.displayStatus!=RoiDisplayStatus::Failed && std::any_of(m_impl->m_bindings.begin(),m_impl->m_bindings.end(),[](const auto& binding){return binding.overlay->GetSliceDirty() || binding.overlay->GetProjectionPending();}))state.displayStatus=RoiDisplayStatus::Updating;
    if(state.hasDraft)for(const auto& binding:m_impl->m_bindings)if(binding.overlay->GetSparseError()!=RoiError::None){state.displayError=binding.overlay->GetSparseError();state.displayStatus=RoiDisplayStatus::Failed;}
    bool updating=false,nonEmpty=false;RoiError displayError=RoiError::None;
    for(const auto& item:m_impl->m_shown){
        const auto& shown=item.second;
        auto error=shown.displayError;for(const auto& binding:shown.bindings)if(binding.overlay->GetSparseError()!=RoiError::None)error=binding.overlay->GetSparseError();
        if(error!=RoiError::None)state.displayFailures.emplace_back(item.first,error);
        if(!shown.isVisible || shown.bindings.empty() || !m_impl->GetSourceVisible(shown.source))continue;
        state.visibleRois.push_back(item.first);
        if(error!=RoiError::None)displayError=error;
        // 切片刷新会先发布一个只含切片的产品；它仍缺三维壳体时不能报 Displayed。
        const bool needs3D=std::any_of(shown.bindings.begin(),shown.bindings.end(),[&](const auto& binding){return binding.overlay->GetNeedsRegion3D(shown.read);});
        // 空产品（isEmpty）没有三维可等；只有“非空但缺壳体”的完成产品才是 Updating。
        updating=updating || (shown.mesh && (!shown.mesh->isComplete
            || (!shown.mesh->isEmpty && needs3D && !shown.mesh->has3D))) || std::any_of(shown.bindings.begin(),shown.bindings.end(),[](const auto& binding){return binding.overlay->GetSliceDirty() || binding.overlay->GetProjectionPending();});
        nonEmpty=nonEmpty || !shown.mesh || !shown.mesh->isEmpty;
    }
    // 正式区域的异步显示有自己的生命周期，不能沿用已清除草稿的 Updating 状态。
    if(!state.hasDraft){
        state.displayError=displayError;
        state.displayStatus=displayError!=RoiError::None?RoiDisplayStatus::Failed
            :updating?RoiDisplayStatus::Updating:nonEmpty?RoiDisplayStatus::Displayed:RoiDisplayStatus::Empty;
    }
    return state;
}
