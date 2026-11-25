#pragma once

#include "RoiSparseGeometry.h"

#include <utility>

namespace RoiSliceControls {
using namespace RoiSparse;

struct Plane final {
    Point origin{};
    Point normal{0.,0.,1.};
};

struct Handle final {
    enum class Kind { Primitive, Translate, SphereRadius, AxialRadius, BoxFace };
    // 2D 视觉层级：边中点最大、角点次之、中心最小且用冰蓝区分。
    enum class Tier { Edge, Corner, Center };
    Point point{};
    std::size_t index=0;
    Kind kind=Kind::Primitive;
    Tier tier=Tier::Edge;
};

// Box 面手柄索引：index = BoxFaceIndexBase + axis*2 + (side>0?1:0)。
// 与角点顶点索引 0..7、中心 8 分属不同区间，激活高亮不会串色。
inline constexpr std::size_t BoxFaceIndexBase=16;

inline bool IsBoxFace(const Handle& handle)
{
    return handle.kind==Handle::Kind::BoxFace && handle.index>=BoxFaceIndexBase
        && handle.index<BoxFaceIndexBase+6;
}

// 非切片（3D 覆盖层）控制点的视觉层级：中心沿用冰蓝，Box 角点/圆角矩形角点降一档。
inline Handle::Tier ControlTier(const RoiPrimitive& primitive,std::size_t index)
{
    using Tier=Handle::Tier;
    switch(primitive.shape){
    case RoiShape::Box:return index==8?Tier::Center:(index<8?Tier::Corner:Tier::Edge);
    case RoiShape::RoundedRectangle:return index==4?Tier::Center:(index<4?Tier::Corner:Tier::Edge);
    case RoiShape::Sphere:return index==0?Tier::Center:Tier::Edge;
    case RoiShape::Ellipsoid:return index==6?Tier::Center:Tier::Edge;
    case RoiShape::EllipticCylinder:return index==6?Tier::Center:Tier::Edge;
    case RoiShape::Cylinder:
    case RoiShape::Cone:return index==4?Tier::Center:Tier::Edge;
    case RoiShape::HalfSpace:return index==0?Tier::Center:Tier::Edge;
    default:return Tier::Edge;
    }
}

inline Plane ToSource(const Matrix& modelToWorld,const Point& origin,const Point& normal)
{
    return {Map(Inverse(modelToWorld),origin),Normal(modelToWorld,normal)};
}

inline bool IsPlanar(const RoiPrimitive& primitive)
{
    return primitive.shape==RoiShape::RoundedRectangle || primitive.shape==RoiShape::Contour
        || ((primitive.shape==RoiShape::Brush || primitive.shape==RoiShape::EllipticCylinder)
            && primitive.height>0.);
}

inline Point Column(const Matrix& matrix,int axis)
{
    return {matrix[axis],matrix[4+axis],matrix[8+axis]};
}

inline double Distance(const Plane& plane,const Point& point)
{
    return Dot(plane.normal,Sub(point,plane.origin));
}

// Box 截面：在局部单位立方体 (±1) 内求切面与 6 个面的交线。
// 四边形截面输出 4 角点 + 4 边中点（对应 3D 六面手柄的 2D 映射）+ 1 中心；
// 其余截面（三角形/五边形/六边形等）优雅回退为有序交点顶点 + 1 中心。
inline std::vector<Handle> GetBoxHandles(const RoiPrimitive& primitive,const Plane& slice,
    const std::vector<Point>& controls)
{
    constexpr double tolerance=1e-6;
    std::vector<Handle> handles;
    if(controls.size()!=9)return handles;
    const auto inverse=Inverse(primitive.localToSource);
    // 切面在局部空间的法向是 M^T n（非 M^{-T}）：非等比缩放的旋转 Box
    // 若用逆矩阵转置会把斜切截面拉成错误形状。
    Point localNormal{};
    for(int row=0;row<3;++row)for(int column=0;column<3;++column)
        localNormal[row]+=primitive.localToSource[column*4+row]*slice.normal[column];
    localNormal=Unit(localNormal);
    const Plane local{Map(inverse,slice.origin),localNormal};
    if(!std::all_of(local.origin.begin(),local.origin.end(),[](double value){return std::isfinite(value);})
        || !std::all_of(local.normal.begin(),local.normal.end(),[](double value){return std::isfinite(value);}))
        return handles;
    const auto distance=[&](const Point& point){return Dot(local.normal,Sub(point,local.origin));};
    const auto project=[&](const Point& point){return Sub(point,Scale(slice.normal,Distance(slice,point)));};
    const auto toSource=[&](const Point& point){return project(Map(primitive.localToSource,point));};
    const auto vertexOf=[](std::size_t index){
        Point point{};
        for(int axis=0;axis<3;++axis)point[axis]=(index&(std::size_t{1}<<axis))?1.:-1.;
        return point;
    };

    struct Hit final {
        Point local{};
        double t=0.;
        std::size_t vertex=0;
        std::array<std::size_t,2> faces{};
    };
    std::vector<Hit> hits;
    for(std::size_t i=0;i<8;++i)for(std::size_t bit=1;bit<=4;bit*=2){
        if(i&bit)continue;
        const auto a=vertexOf(i),b=vertexOf(i|bit);
        const double da=distance(a),db=distance(b);
        // 整条边落在切面内是退化截面，交由回退路径处理。
        if(std::abs(da)<=tolerance && std::abs(db)<=tolerance)continue;
        double t=-1.;
        if(std::abs(da)<=tolerance)t=0.;
        else if(std::abs(db)<=tolerance)t=1.;
        else if(da*db<0.)t=da/(da-db);
        else continue;
        if(t<-tolerance || t>1.+tolerance)continue;
        t=std::clamp(t,0.,1.);
        const int edgeAxis=bit==1?0:(bit==2?1:2);
        std::array<std::size_t,2> faces{};
        int slot=0;
        for(int axis=0;axis<3;++axis){
            if(axis==edgeAxis)continue;
            faces[static_cast<std::size_t>(slot++)]=static_cast<std::size_t>(axis*2)
                +((i&(std::size_t{1}<<axis))?1u:0u);
        }
        hits.push_back({Add(a,Scale(Sub(b,a),t)),t,t<.5?i:(i|bit),faces});
    }
    if(hits.empty())return handles;
    const auto samePoint=[&](const Point& a,const Point& b){
        return Dot(Sub(a,b),Sub(a,b))<=tolerance*tolerance;
    };

    // 每个被切到的面给出截面的一条边；四边形截面恰有 4 条互不重合的边。
    struct Segment final {std::size_t face=0;Point a{},b{};};
    std::vector<Segment> segments;
    bool quad=true;
    for(std::size_t face=0;face<6;++face){
        std::vector<Point> unique;
        for(const auto& hit:hits)if(hit.faces[0]==face || hit.faces[1]==face){
            if(std::none_of(unique.begin(),unique.end(),[&](const Point& point){return samePoint(point,hit.local);}))
                unique.push_back(hit.local);
        }
        if(unique.empty())continue;
        if(unique.size()!=2){quad=false;continue;}
        segments.push_back({face,unique[0],unique[1]});
    }
    if(quad && segments.size()==4){
        bool ok=true;
        for(std::size_t i=0;i<segments.size() && ok;++i)for(std::size_t j=i+1;j<segments.size();++j)
            if((samePoint(segments[i].a,segments[j].a) && samePoint(segments[i].b,segments[j].b))
                || (samePoint(segments[i].a,segments[j].b) && samePoint(segments[i].b,segments[j].a)))ok=false;
        std::vector<Point> corners;
        const auto addCorner=[&](const Point& point){
            for(std::size_t i=0;i<corners.size();++i)if(samePoint(corners[i],point))return i;
            corners.push_back(point);return corners.size()-1;
        };
        std::array<std::size_t,4> ends0{},ends1{};
        for(std::size_t i=0;i<segments.size();++i){
            ends0[i]=addCorner(segments[i].a);
            ends1[i]=addCorner(segments[i].b);
            ok=ok && ends0[i]!=ends1[i];
        }
        ok=ok && corners.size()==4;
        std::array<int,4> shared{};
        if(ok)for(std::size_t i=0;i<segments.size();++i){++shared[ends0[i]];++shared[ends1[i]];}
        ok=ok && std::all_of(shared.begin(),shared.end(),[](int count){return count==2;});
        if(ok){
            Point centre{};
            for(const auto& point:corners)centre=Add(centre,point);
            centre=Scale(centre,1./static_cast<double>(corners.size()));
            Point u{},v{};
            // 排序点位于局部空间，极角基必须用局部切面法向；用源法向在
            // local.normal ⟂ slice.normal（如 90° 旋转）时投影退化、排序失序。
            Basis(local.normal,u,v);
            const auto angle=[&](const Point& point){
                const auto delta=Sub(point,centre);
                return std::atan2(Dot(delta,v),Dot(delta,u));
            };
            std::vector<Point> ordered=corners;
            std::sort(ordered.begin(),ordered.end(),[&](const Point& a,const Point& b){return angle(a)<angle(b);});
            for(const auto& corner:ordered){
                double best=INFINITY;
                std::size_t vertex=0;
                for(const auto& hit:hits){
                    const auto delta=Sub(hit.local,corner);
                    if(Dot(delta,delta)<best){best=Dot(delta,delta);vertex=hit.vertex;}
                }
                handles.push_back({toSource(corner),vertex,Handle::Kind::Primitive,Handle::Tier::Corner});
            }
            double longest=0.;
            for(const auto& segment:segments){
                const auto a=Map(primitive.localToSource,segment.a),b=Map(primitive.localToSource,segment.b);
                longest=std::max(longest,std::sqrt(Dot(Sub(b,a),Sub(b,a))));
            }
            std::vector<std::pair<double,Segment>> orderedSegments;
            orderedSegments.reserve(segments.size());
            for(const auto& segment:segments)
                orderedSegments.emplace_back(angle(Scale(Add(segment.a,segment.b),.5)),segment);
            std::sort(orderedSegments.begin(),orderedSegments.end(),
                [](const auto& a,const auto& b){return a.first<b.first;});
            for(const auto& item:orderedSegments){
                const auto& segment=item.second;
                const auto a=Map(primitive.localToSource,segment.a),b=Map(primitive.localToSource,segment.b);
                // 极窄面不生成贴在一起的中点：短于最长边 5% 的边只保留角点。
                if(std::sqrt(Dot(Sub(b,a),Sub(b,a)))<longest*.05)continue;
                const auto middle=Scale(Add(segment.a,segment.b),.5);
                handles.push_back({toSource(middle),BoxFaceIndexBase+segment.face,
                    Handle::Kind::BoxFace,Handle::Tier::Edge});
            }
            handles.push_back({toSource(centre),8,Handle::Kind::Translate,Handle::Tier::Center});
            return handles;
        }
    }

    std::vector<Point> unique;
    for(const auto& hit:hits)
        if(std::none_of(unique.begin(),unique.end(),[&](const Point& point){return samePoint(point,hit.local);}))
            unique.push_back(hit.local);
    if(unique.empty())return handles;
    Point centre{};
    for(const auto& point:unique)centre=Add(centre,point);
    centre=Scale(centre,1./static_cast<double>(unique.size()));
    Point u{},v{};
    Basis(local.normal,u,v);
    const auto angle=[&](const Point& point){
        const auto delta=Sub(point,centre);
        return std::atan2(Dot(delta,v),Dot(delta,u));
    };
    std::sort(unique.begin(),unique.end(),[&](const Point& a,const Point& b){return angle(a)<angle(b);});
    for(const auto& point:unique){
        double best=INFINITY;
        std::size_t vertex=0;
        for(const auto& hit:hits){
            const auto delta=Sub(hit.local,point);
            if(Dot(delta,delta)<best){best=Dot(delta,delta);vertex=hit.vertex;}
        }
        handles.push_back({toSource(point),vertex,Handle::Kind::Primitive,Handle::Tier::Corner});
    }
    handles.push_back({toSource(centre),8,Handle::Kind::Translate,Handle::Tier::Center});
    return handles;
}

inline std::vector<Handle> Get(const RoiPrimitive& p,const Plane& slice,const std::vector<Point>& controls)
{
    constexpr double tolerance=1e-6;
    std::vector<Handle> handles;
    const auto project=[&](const Point& point){return Sub(point,Scale(slice.normal,Distance(slice,point)));};
    if(IsPlanar(p)){
        const auto inverse=Inverse(p.localToSource);
        const auto normal=Normal(inverse,{0.,0.,1.});
        const auto z=Map(inverse,slice.origin)[2];
        if(std::abs(Dot(normal,slice.normal))<1.-1e-9 || z<p.depth[0]-tolerance || z>p.depth[1]+tolerance)
            return handles;
        for(std::size_t i=0;i<controls.size();++i){
            if(p.shape==RoiShape::EllipticCylinder && (i==4 || i==5 || i==7))continue;
            handles.push_back({project(controls[i]),i,Handle::Kind::Primitive,ControlTier(p,i)});
        }
        return handles;
    }
    if(p.shape==RoiShape::Sphere || p.shape==RoiShape::Ellipsoid){
        const bool sphere=p.shape==RoiShape::Sphere;
        const auto matrix=PrimitiveMatrix(p);
        const Point n{Dot(slice.normal,Column(matrix,0)),Dot(slice.normal,Column(matrix,1)),
            Dot(slice.normal,Column(matrix,2))};
        const double nn=Dot(n,n),d=Distance(slice,Map(matrix,{}));
        if(nn<=0. || d*d>nn)return handles;
        const auto center=Scale(n,-d/nn);
        const auto radius=std::sqrt(std::max(0.,1.-d*d/nn));
        handles.push_back({Map(matrix,center),sphere?0u:6u,Handle::Kind::Translate,Handle::Tier::Center});
        if(radius<=tolerance)return handles;
        if(sphere){
            Point u{},v{};
            Basis(n,u,v);
            for(const auto& dir:{u,v})for(double sign:{-1.,1.})
                handles.push_back({Map(matrix,Add(center,Scale(dir,sign*radius))),0,Handle::Kind::SphereRadius});
        }else{
            const auto unit=Unit(n);
            for(int axis=0;axis<3;++axis){
                Point dir{};dir[axis]=1.;
                dir=Sub(dir,Scale(unit,unit[axis]));
                if(Dot(dir,dir)<tolerance)continue;
                for(int side=0;side<2;++side)
                    handles.push_back({Map(matrix,Add(center,Scale(Unit(dir),(side?1.:-1.)*radius))),
                        static_cast<std::size_t>(2*axis+side)});
            }
        }
        return handles;
    }
    if(p.shape==RoiShape::Box)return GetBoxHandles(p,slice,controls);
    const bool cone=p.shape==RoiShape::Cone;
    const bool ellipse=p.shape==RoiShape::EllipticCylinder;
    if(cone || ellipse || p.shape==RoiShape::Cylinder){
        const auto matrix=PrimitiveMatrix(p);
        const auto low=ellipse?p.depth[0]:-p.height*.5,high=ellipse?p.depth[1]:p.height*.5;
        const auto axial=Dot(slice.normal,Column(matrix,2));
        const Point radial{Dot(slice.normal,Column(matrix,0)),Dot(slice.normal,Column(matrix,1)),0.};
        const auto rho=std::hypot(radial[0],radial[1]);
        const auto d=Distance(slice,Map(matrix,{}));
        const auto bottom=d+axial*low,top=d+axial*high;
        const auto topRadius=cone?0.:rho;
        if(std::min(bottom-rho,top-topRadius)>tolerance || std::max(bottom+rho,top+topRadius)<-tolerance)
            return handles;

        // Clip the range of axial positions where the plane crosses a radial disk.
        double z0=low,z1=high;
        const auto clip=[&](double a,double b){
            if(a>tolerance && b>tolerance)return false;
            if(a>tolerance || b>tolerance){
                const auto z=low+(high-low)*a/(a-b);
                if(a>tolerance)z0=std::max(z0,z);else z1=std::min(z1,z);
            }
            return true;
        };
        if(!clip(bottom-rho,top-topRadius) || !clip(-bottom-rho,-top-topRadius) || z0>z1)return handles;
        const bool transverse=std::abs(Dot(slice.normal,Unit(Column(matrix,2))))>=.99;
        const auto axisZ=std::abs(axial)>tolerance?-d/axial:(low+high)*.5;
        const auto z=std::clamp(transverse?axisZ:(low+high)*.5,z0,z1);
        Point center{0.,0.,z};
        if(rho>tolerance)center=Add(center,Scale(radial,-(d+axial*z)/(rho*rho)));
        const auto sourceCenter=project(Map(matrix,center));
        handles.push_back({sourceCenter,ellipse?6u:4u,Handle::Kind::Translate,Handle::Tier::Center});

        if(transverse){
            // Intersect the slice with the four finite side generators.
            const Point dirs[]{{-1.,0.,0.},{1.,0.,0.},{0.,-1.,0.},{0.,1.,0.}};
            for(std::size_t i=0;i<4;++i){
                const auto a=Add(Point{0.,0.,low},dirs[i]);
                const auto b=Add(Point{0.,0.,high},Scale(dirs[i],cone?0.:1.));
                const auto da=bottom+Dot(radial,dirs[i]);
                const auto db=top+Dot(radial,dirs[i])*(cone?0.:1.);
                if(std::abs(da-db)<=tolerance)continue;
                const auto t=da/(da-db);
                if(t<0. || t>1.)continue;
                const auto point=project(Map(matrix,Add(a,Scale(Sub(b,a),t))));
                const auto delta=Sub(point,sourceCenter);
                if(Dot(delta,delta)>tolerance*tolerance)
                    handles.push_back({point,i,ellipse?Handle::Kind::Primitive:Handle::Kind::AxialRadius});
            }
            return handles;
        }
        // Only a cut containing both end centers exposes the length controls.
        if(std::abs(bottom)<=tolerance && std::abs(top)<=tolerance){
            if(ellipse){
                handles.push_back({project(controls[4]),4});
                handles.push_back({project(controls[5]),5});
            }else{
                handles.push_back({project(controls[0]),0});
                handles.push_back({project(controls[1]),1});
            }
        }
        if(rho<=tolerance)return handles;
        const auto side=Point{-radial[1]/rho,radial[0]/rho,0.};
        const auto r=cone?(high-z)/(high-low):1.;
        const auto squared=r*r-center[0]*center[0]-center[1]*center[1];
        if(squared>tolerance*tolerance)for(double sign:{-1.,1.}){
            const auto point=project(Map(matrix,Add(center,Scale(side,sign*std::sqrt(squared)))));
            const auto axis=std::abs(side[0])>=std::abs(side[1])?0u:2u;
            handles.push_back({point,axis,Handle::Kind::AxialRadius});
        }
        return handles;
    }
    for(std::size_t i=0;i<controls.size();++i)
        if(std::abs(Distance(slice,controls[i]))<=tolerance)
            handles.push_back({project(controls[i]),i,Handle::Kind::Primitive,ControlTier(p,i)});
    return handles;
}

inline bool Move(RoiPrimitive& p,const Handle& handle,const Point& delta)
{
    if(handle.kind==Handle::Kind::BoxFace){
        // 单轴推拉：只沿该面的局部法向移动这一面，对面固定，中心随面前后移动一半。
        if(p.shape!=RoiShape::Box || !IsBoxFace(handle))return false;
        const auto face=handle.index-BoxFaceIndexBase;
        const auto axis=static_cast<int>(face/2);
        const double sign=(face%2)?1.:-1.;
        const auto local=Map(Inverse(p.localToSource),Add(handle.point,delta));
        if(!std::isfinite(local[axis]))return false;
        const double half=std::max(1e-3,std::abs(local[axis]+sign)*.5);
        const double offset=(local[axis]-sign)*.5;
        const Point column{p.localToSource[axis],p.localToSource[4+axis],p.localToSource[8+axis]};
        for(int row=0;row<3;++row)p.localToSource[row*4+axis]*=half;
        for(int row=0;row<3;++row)p.localToSource[row*4+3]+=column[row]*offset;
        return true;
    }
    if(handle.kind==Handle::Kind::Translate){
        if(p.shape==RoiShape::Sphere || p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone)
            p.origin=Add(p.origin,delta);
        else for(int row=0;row<3;++row)p.localToSource[row*4+3]+=delta[row];
        return true;
    }
    const auto point=Add(handle.point,delta);
    if(handle.kind==Handle::Kind::SphereRadius){
        const auto radial=Sub(point,p.origin);
        p.radius=std::max(1e-6,std::sqrt(Dot(radial,radial)));
        return true;
    }
    if(handle.kind!=Handle::Kind::AxialRadius)return false;
    if(p.shape==RoiShape::EllipticCylinder){
        const auto inverse=Inverse(p.localToSource);
        const auto old=Map(inverse,handle.point),next=Map(inverse,point);
        const auto axis=handle.index/2;
        if(std::abs(old[axis])<1e-9)return false;
        const auto factor=std::max(1e-3,std::abs(next[axis]/old[axis]));
        for(int row=0;row<3;++row)p.localToSource[row*4+axis]*=factor;
        return true;
    }
    const auto axis=Unit(p.normal),offset=Sub(point,p.origin);
    const auto z=Dot(axis,offset);
    const auto radial=Sub(offset,Scale(axis,z));
    const auto ratio=p.shape==RoiShape::Cone?(p.height*.5-z)/p.height:1.;
    if(ratio<=1e-9)return false;
    p.radius=std::max(1e-6,std::sqrt(Dot(radial,radial))/ratio);
    return true;
}
}
