#pragma once

#include "RoiSparseGeometry.h"

namespace RoiSliceControls {
using namespace RoiSparse;

struct Plane final {
    Point origin{};
    Point normal{0.,0.,1.};
};

struct Handle final {
    enum class Kind { Primitive, Translate, SphereRadius, AxialRadius };
    Point point{};
    std::size_t index=0;
    Kind kind=Kind::Primitive;
};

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
            handles.push_back({project(controls[i]),i});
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
        handles.push_back({Map(matrix,center),sphere?0u:6u,Handle::Kind::Translate});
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
    if(p.shape==RoiShape::Box){
        if(controls.size()!=9)return handles;
        Point center{};
        for(std::size_t i=0;i<8;++i){
            const double a=Distance(slice,controls[i]);
            for(std::size_t bit=1;bit<=4;bit*=2){
                if(i&bit)continue;
                const auto j=i|bit;
                const double b=Distance(slice,controls[j]);
                if((a>tolerance && b>tolerance)||(a<-tolerance && b<-tolerance))continue;
                if(std::abs(a-b)<=tolerance){
                    if(std::abs(a)<=tolerance)for(const auto k:{i,j})handles.push_back({project(controls[k]),k});
                }else{
                    const auto t=std::clamp(a/(a-b),0.,1.);
                    handles.push_back({project(Add(controls[i],Scale(Sub(controls[j],controls[i]),t))),t<.5?i:j});
                }
            }
        }
        std::sort(handles.begin(),handles.end(),[](const auto& a,const auto& b){return a.point<b.point;});
        handles.erase(std::unique(handles.begin(),handles.end(),[](const auto& a,const auto& b){
            const auto diff=Sub(a.point,b.point);return Dot(diff,diff)<1e-12;
        }),handles.end());
        if(handles.empty())return handles;
        for(const auto& handle:handles)center=Add(center,handle.point);
        handles.insert(handles.begin(),{Scale(center,1./handles.size()),8,Handle::Kind::Translate});
        return handles;
    }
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
        handles.push_back({sourceCenter,ellipse?6u:4u,Handle::Kind::Translate});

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
        if(std::abs(Distance(slice,controls[i]))<=tolerance)handles.push_back({project(controls[i]),i});
    return handles;
}

inline bool Move(RoiPrimitive& p,const Handle& handle,const Point& delta)
{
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
