#pragma once

// RoiEditing 私有显示几何。计算、归档和切片查询不消费这些线段。
#include "Data/RoiTypes.h"
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace RoiSparse {
using Point = std::array<double,3>;
using Matrix = std::array<double,16>;
inline Point Add(Point a,const Point& b){for(int k=0;k<3;++k)a[k]+=b[k];return a;}
inline Point Sub(Point a,const Point& b){for(int k=0;k<3;++k)a[k]-=b[k];return a;}
inline Point Scale(Point a,double s){for(auto& x:a)x*=s;return a;}
inline double Dot(const Point& a,const Point& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
inline Point Cross(const Point& a,const Point& b){return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
inline Point Unit(Point p){const double length=std::sqrt(Dot(p,p));return length>0?Scale(p,1/length):Point{0,0,1};}
inline Point Map(const Matrix& m,const Point& p,double w=1){Point out{};const double d=m[12]*p[0]+m[13]*p[1]+m[14]*p[2]+m[15]*w;for(int k=0;k<3;++k)out[k]=(m[k*4]*p[0]+m[k*4+1]*p[1]+m[k*4+2]*p[2]+m[k*4+3]*w)/(w?d:1);return out;}
inline Matrix Inverse(const Matrix& m){vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(m.data());matrix->Invert();Matrix result{};std::copy_n(matrix->GetData(),16,result.begin());return result;}
inline Point Normal(const Matrix& inverse,const Point& n){Point out{};for(int r=0;r<3;++r)for(int k=0;k<3;++k)out[r]+=inverse[k*4+r]*n[k];return Unit(out);}
struct Domain final {
    Matrix indexToSource=roiIdentityMatrix,sourceToIndex=roiIdentityMatrix;
    std::array<double,6> extent{};
    bool valid=false;
    bool Clip(Point& a,Point& b)const{
        if(!valid)return true;
        const auto p=Map(sourceToIndex,a),q=Map(sourceToIndex,b);double lo=0,hi=1;
        for(int k=0;k<3;++k){const double delta=q[k]-p[k];if(delta==0){if(p[k]<extent[2*k] || p[k]>extent[2*k+1])return false;}
            else{double x=(extent[2*k]-p[k])/delta,y=(extent[2*k+1]-p[k])/delta;if(x>y)std::swap(x,y);lo=std::max(lo,x);hi=std::min(hi,y);if(lo>hi)return false;}}
        const auto delta=Sub(b,a);b=Add(a,Scale(delta,hi));a=Add(a,Scale(delta,lo));return Dot(Sub(b,a),Sub(b,a))>1e-24;
    }
};
struct Segment final {Point a{},b{};bool rear=false;};
struct Edge final {Point a{},b{};std::array<Point,4> normals{};unsigned count=0;bool crease=false;};
struct Camera final {Point eye{},direction{0,0,-1};bool parallel=false;};
inline bool HalfSpaceEmpty(const RoiPrimitive& primitive,const Domain& domain){if(!domain.valid)return false;double maximum=-INFINITY;for(unsigned mask=0;mask<8;++mask){Point p{};for(int k=0;k<3;++k)p[k]=domain.extent[k*2+((mask>>k)&1)];maximum=std::max(maximum,Dot(primitive.normal,Sub(Map(domain.indexToSource,p),primitive.origin)));}return maximum<0;}
inline Point ToEye(const Camera& camera,const Point& p){return camera.parallel?Scale(camera.direction,-1):Sub(camera.eye,p);}
inline void Append(std::vector<Segment>& out,const Domain& domain,Point a,Point b,bool rear=false){if(domain.Clip(a,b))out.push_back({a,b,rear});}
inline void Basis(Point normal,Point& u,Point& v){normal=Unit(normal);u=Unit(Cross(normal,std::abs(normal[2])<.9?Point{0,0,1}:Point{0,1,0}));v=Cross(normal,u);}
inline Matrix PrimitiveMatrix(const RoiPrimitive& p){
    if(p.shape==RoiShape::Box || p.shape==RoiShape::Ellipsoid || p.shape==RoiShape::EllipticCylinder || p.shape==RoiShape::Contour)return p.localToSource;
    if(p.shape==RoiShape::HalfSpace || p.shape==RoiShape::ProjectedContour)return roiIdentityMatrix;
    Matrix matrix=roiIdentityMatrix;Point u{1,0,0},v{0,1,0},axis{0,0,1};
    if(p.shape==RoiShape::Cylinder){axis=Unit(p.normal);Basis(axis,u,v);}
    for(int r=0;r<3;++r){matrix[r*4]=u[r]*p.radius;matrix[r*4+1]=v[r]*p.radius;matrix[r*4+2]=axis[r]*(p.shape==RoiShape::Sphere?p.radius:1);matrix[r*4+3]=p.origin[r];}return matrix;
}
inline std::vector<Segment> SelectEdges(const std::vector<Edge>& edges,const Camera& camera,std::size_t first=0){
    std::vector<Segment> result;result.reserve((edges.size()-first)/4);
    for(std::size_t index=first;index<edges.size();++index){const auto& edge=edges[index];bool front=false,back=false;const auto direction=ToEye(camera,Scale(Add(edge.a,edge.b),.5));
        for(unsigned k=0;k<edge.count;++k){const double d=Dot(edge.normals[k],direction);front|=d>=0;back|=d<=0;}
        if(edge.count==1 || (front && back) || edge.crease)result.push_back({edge.a,edge.b,edge.crease && !front});}
    return result;
}
inline std::vector<Segment> Primitive(const RoiPrimitive& p,const Domain& domain,const Camera& camera){
    constexpr int segments=128;constexpr double tau=6.2831853071795864769;
    std::vector<Segment> result;
    const auto matrix=PrimitiveMatrix(p),inverse=Inverse(matrix);
    Camera local{Map(inverse,camera.eye),Map(inverse,camera.direction,0),camera.parallel};
    const auto append=[&](Point a,Point b,bool rear=false){Append(result,domain,Map(matrix,a),Map(matrix,b),rear);};
    const auto ring=[&](const Point& center,const Point& u,const Point& v,bool sphere){
        for(int i=0;i<segments;++i){const auto at=[&](double angle){return Add(center,Add(Scale(u,std::cos(angle)),Scale(v,std::sin(angle))));};
            const auto a=at(tau*i/segments),b=at(tau*(i+1)/segments),mid=Scale(Add(a,b),.5);
            const Point normal=sphere?mid:Point{mid[0],mid[1],0};bool rear=Dot(normal,ToEye(local,mid))<0;
            if(!sphere){const double low=p.shape==RoiShape::Cylinder?-p.height*.5:p.depth[0];const Point cap{0,0,center[2]==low?-1.:1.};rear=rear && Dot(cap,ToEye(local,mid))<0;}append(a,b,rear);}
    };
    if(p.shape==RoiShape::HalfSpace){
        if(!domain.valid)return result;
        std::vector<Point> polygon;const auto normal=Unit(p.normal);
        double minimum=INFINITY,maximum=-INFINITY;for(unsigned mask=0;mask<8;++mask){Point vertex{};for(int k=0;k<3;++k)vertex[k]=domain.extent[k*2+((mask>>k)&1)];const double d=Dot(normal,Sub(Map(domain.indexToSource,vertex),p.origin));minimum=std::min(minimum,d);maximum=std::max(maximum,d);}if(maximum<0)return result;
        for(int axis=0;axis<3;++axis)for(int s=0;s<4;++s){Point a{},b{};const int u=(axis+1)%3,v=(axis+2)%3;
            a[axis]=domain.extent[axis*2];b[axis]=domain.extent[axis*2+1];a[u]=b[u]=domain.extent[u*2+((s&1)?1:0)];a[v]=b[v]=domain.extent[v*2+((s&2)?1:0)];a=Map(domain.indexToSource,a);b=Map(domain.indexToSource,b);
            const double da=Dot(normal,Sub(a,p.origin)),db=Dot(normal,Sub(b,p.origin));
            if(da==0)polygon.push_back(a);if((da<0 && db>0)||(da>0 && db<0))polygon.push_back(Add(a,Scale(Sub(b,a),da/(da-db))));
            if(da>=0 || db>=0){auto first=a,last=b;if(da<0)first=Add(a,Scale(Sub(b,a),da/(da-db)));if(db<0)last=Add(a,Scale(Sub(b,a),da/(da-db)));
                Point nu{},nv{};nu[u]=(s&1)?1:-1;nv[v]=(s&2)?1:-1;nu=Normal(domain.sourceToIndex,nu);nv=Normal(domain.sourceToIndex,nv);const auto eye=ToEye(camera,Scale(Add(first,last),.5));Append(result,domain,first,last,minimum<0 || (Dot(nu,eye)<0 && Dot(nv,eye)<0));}
        }
        if(polygon.size()>=3){Point center{};for(const auto& x:polygon)center=Add(center,x);center=Scale(center,1./polygon.size());Point u{},v{};Basis(normal,u,v);
            std::sort(polygon.begin(),polygon.end(),[&](const auto& a,const auto& b){const auto x=Sub(a,center),y=Sub(b,center);return std::atan2(Dot(x,v),Dot(x,u))<std::atan2(Dot(y,v),Dot(y,u));});
            for(std::size_t i=0;i<polygon.size();++i)Append(result,domain,polygon[i],polygon[(i+1)%polygon.size()]);
            const double length=std::sqrt(Dot(Sub(polygon.front(),center),Sub(polygon.front(),center)))*.35;const auto end=Add(center,Scale(normal,length));
            Append(result,domain,center,end);Append(result,domain,end,Add(Add(center,Scale(normal,length*.75)),Scale(u,length*.12)));Append(result,domain,end,Add(Add(center,Scale(normal,length*.75)),Scale(u,-length*.12)));
        }
    }else if(p.shape==RoiShape::Box){
        for(int axis=0;axis<3;++axis)for(int s=0;s<4;++s){Point a{},b{};const int u=(axis+1)%3,v=(axis+2)%3;a[axis]=-1;b[axis]=1;a[u]=b[u]=(s&1)?1:-1;a[v]=b[v]=(s&2)?1:-1;
            Point n{},m{};n[u]=a[u];m[v]=a[v];const auto eye=ToEye(local,Scale(Add(a,b),.5));append(a,b,Dot(n,eye)<0 && Dot(m,eye)<0);}
    }else if(p.shape==RoiShape::Sphere || p.shape==RoiShape::Ellipsoid){
        // 单位球切锥与球面交圆；完整逆仿射自然支持镜像及非均匀尺度。
        const auto direction=local.parallel?Unit(Scale(local.direction,-1)):Unit(local.eye);Point center{};double radius=1;
        if(!local.parallel){const double distance=std::sqrt(Dot(local.eye,local.eye));if(distance>1){center=Scale(direction,1/distance);radius=std::sqrt(1-1/(distance*distance));}else radius=0;}
        Point u{},v{};Basis(direction,u,v);
        if(radius>0)for(int i=0;i<segments;++i){const auto at=[&](double angle){return Add(center,Scale(Add(Scale(u,std::cos(angle)),Scale(v,std::sin(angle))),radius));};append(at(tau*i/segments),at(tau*(i+1)/segments));}
        if(!local.parallel || std::abs(direction[2])<1-1e-12)ring({0,0,0},{1,0,0},{0,1,0},true);
        if(!local.parallel || std::abs(direction[1])<1-1e-12)ring({0,0,0},{1,0,0},{0,0,1},true);
    }else if(p.shape==RoiShape::Cylinder || p.shape==RoiShape::EllipticCylinder){
        const double low=p.shape==RoiShape::Cylinder?-p.height*.5:p.depth[0],high=p.shape==RoiShape::Cylinder?p.height*.5:p.depth[1];
        ring({0,0,low},{1,0,0},{0,1,0},false);ring({0,0,high},{1,0,0},{0,1,0},false);
        const auto eye=ToEye(local,{0,0,(low+high)*.5});const double distance=std::hypot(eye[0],eye[1]);
        if(distance>1e-12 && (local.parallel || distance>1)){const double angle=std::atan2(eye[1],eye[0]),offset=local.parallel?tau*.25:std::acos(1/distance);for(double sign:{-1.,1.}){const double a=angle+sign*offset;append({std::cos(a),std::sin(a),low},{std::cos(a),std::sin(a),high});}}
    }else if(p.shape==RoiShape::Contour || p.shape==RoiShape::ProjectedContour){
        const auto iv=Inverse(p.sourceToView),ic=Inverse(p.viewToClip);
        const double depthScale=p.shape==RoiShape::ProjectedContour?std::hypot(p.sourceToView[8],p.sourceToView[9],p.sourceToView[10]):1;
        const auto point=[&](const std::array<double,2>& xy,double depth){if(p.shape==RoiShape::Contour)return Map(matrix,{xy[0],xy[1],depth});
            const auto a=Map(ic,{xy[0],xy[1],-1}),b=Map(ic,{xy[0],xy[1],1});const double t=(-depth*depthScale-a[2])/(b[2]-a[2]);return Map(iv,Add(a,Scale(Sub(b,a),t)));};
        const auto line=[&](Point a,Point b,bool rear){if(p.shape==RoiShape::ProjectedContour){
                const auto clip=[&](const Point& source){const auto view=Map(p.sourceToView,source);std::array<double,4> out{};for(int r=0;r<4;++r)out[r]=p.viewToClip[r*4]*view[0]+p.viewToClip[r*4+1]*view[1]+p.viewToClip[r*4+2]*view[2]+p.viewToClip[r*4+3];return out;};
                const auto x=clip(a),y=clip(b);double lo=0,hi=1;for(int axis=0;axis<3;++axis)for(double sign:{-1.,1.}){const double first=x[3]+sign*x[axis],last=y[3]+sign*y[axis];if(first<0 && last<0)return;if(first<0)lo=std::max(lo,first/(first-last));if(last<0)hi=std::min(hi,first/(first-last));}if(lo>hi)return;const auto delta=Sub(b,a);b=Add(a,Scale(delta,hi));a=Add(a,Scale(delta,lo));}
            Append(result,domain,a,b,rear);};
        const auto contains=[](const auto& ring,const auto& xy){bool value=false;for(std::size_t i=0,j=ring.size()-1;i<ring.size();j=i++)if((ring[i][1]>xy[1])!=(ring[j][1]>xy[1]) && xy[0]<(ring[j][0]-ring[i][0])*(xy[1]-ring[i][1])/(ring[j][1]-ring[i][1])+ring[i][0])value=!value;return value;};
        Matrix sourceToClip{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)for(int k=0;k<4;++k)sourceToClip[r*4+c]+=p.viewToClip[r*4+k]*p.sourceToView[k*4+c];
        for(std::size_t ringIndex=0;ringIndex<p.contours.size();++ringIndex){const auto& contour=p.contours[ringIndex];if(contour.size()<3)continue;double area=0;for(std::size_t i=0;i<contour.size();++i){const auto& a=contour[i];const auto& b=contour[(i+1)%contour.size()];area+=a[0]*b[1]-b[0]*a[1];}unsigned depth=0;for(std::size_t i=0;i<p.contours.size();++i)if(i!=ringIndex && p.contours[i].size()>=3 && contains(p.contours[i],contour[0]))++depth;const double sign=((area>0)==(depth%2==0))?1:-1;
            for(std::size_t i=0;i<contour.size();++i){const auto a=point(contour[i],p.depth[0]),b=point(contour[(i+1)%contour.size()],p.depth[0]),c=point(contour[i],p.depth[1]),d=point(contour[(i+1)%contour.size()],p.depth[1]);
            const auto& first=contour[i];const auto& last=contour[(i+1)%contour.size()];const double dx=last[0]-first[0],dy=last[1]-first[1];Point n{},depthNormal{};
            if(p.shape==RoiShape::Contour){n=Normal(inverse,{sign*dy,-sign*dx,0});depthNormal=Normal(inverse,{0,0,1});}
            else{const double constant=-dy*first[0]+dx*first[1];for(int k=0;k<3;++k)n[k]=sign*(dy*sourceToClip[k]-dx*sourceToClip[4+k]+constant*sourceToClip[12+k]);n=Unit(n);depthNormal=Unit(Point{-p.sourceToView[8],-p.sourceToView[9],-p.sourceToView[10]});}
            const bool rear=Dot(n,ToEye(camera,Scale(Add(a,c),.5)))<0;
            line(a,b,rear && Dot(Scale(depthNormal,-1),ToEye(camera,a))<0);line(c,d,rear && Dot(depthNormal,ToEye(camera,c))<0);
            if(i==0 || i*4/contour.size()!=(i-1)*4/contour.size())line(a,c,rear);}}
    }
    return result;
}
} // namespace RoiSparse
