#pragma once

#include "RoiSparseClipping.h"
#include <functional>
#include <limits>
#include <map>

namespace RoiSparse {
using Point2=std::array<double,2>;
inline double Cross2(const Point2& a,const Point2& b){return a[0]*b[1]-a[1]*b[0];}
inline Point2 Sub2(Point2 a,const Point2& b){a[0]-=b[0];a[1]-=b[1];return a;}
struct ContourBoundary final {std::vector<std::vector<Point2>> loops;std::vector<std::pair<Point2,Point2>> sheets;};

// The arrangement is prepared once on the display worker. A ray starting just
// beside each atomic segment determines the selected side, including crossings,
// coincident boundaries and the boundary-inclusive semantics of GetContourContains.
inline ContourBoundary BuildContourBoundary(const RoiPrimitive& primitive,const std::function<void()>& checkpoint={},const std::function<void(const char*)>& onStage={}){
    const auto check=[&]{if(checkpoint)checkpoint();};check();
    struct Split{double t;Point2 point;};struct Segment2{Point2 a,b;std::vector<Split> splits;};std::vector<Segment2> segments;double scale=1;
    std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};const auto stage=[&](const char* name){if(onStage)onStage(name);check();};stage("segments");
    for(const auto& ring:primitive.contours)for(std::size_t i=0;i<ring.size();++i){tick();const auto a=ring[i],b=ring[(i+1)%ring.size()];for(double value:a)scale=std::max(scale,std::abs(value));for(double value:b)scale=std::max(scale,std::abs(value));if(a!=b)segments.push_back({a,b,{{0,a},{1,b}}});}
    // Only numerical noding within 64 double ULPs at the input coordinate scale;
    // no geometric smoothing, voxel sampling or movement of the ROI definition.
    const double tolerance=64*std::numeric_limits<double>::epsilon()*scale;
    stage("intersections");
    for(std::size_t i=0;i<segments.size();++i)for(std::size_t j=i+1;j<segments.size();++j){tick();auto& a=segments[i];auto& b=segments[j];bool overlap=true;for(int k=0;k<2;++k)overlap&=std::max(a.a[k],a.b[k])+tolerance>=std::min(b.a[k],b.b[k]) && std::max(b.a[k],b.b[k])+tolerance>=std::min(a.a[k],a.b[k]);if(!overlap)continue;
        const auto d=Sub2(a.b,a.a),e=Sub2(b.b,b.a),offset=Sub2(b.a,a.a);const double denominator=Cross2(d,e);if(!std::isfinite(denominator))throw RoiError::InvalidGeometry;
        const double dl=std::hypot(d[0],d[1]),el=std::hypot(e[0],e[1]);
        // Collinear overlap: both endpoints of each segment lie within tolerance
        // of the other's line. Endpoints project only when they actually fall in
        // the target span; a separated collinear segment must not be mapped to it.
        const bool sameLine=dl>0 && el>0 && std::isfinite(dl) && std::isfinite(el) &&
            std::abs(Cross2(d,offset))<=tolerance*dl && std::abs(Cross2(d,Sub2(b.b,a.a)))<=tolerance*dl &&
            std::abs(Cross2(e,Sub2(a.a,b.a)))<=tolerance*el && std::abs(Cross2(e,Sub2(a.b,b.a)))<=tolerance*el;
        if(sameLine){const auto project=[](Segment2& target,const Point2& point,const double tolerance){const auto delta=Sub2(target.b,target.a);const double len=std::hypot(delta[0],delta[1]);if(!(len>0))return;const double t=((point[0]-target.a[0])*delta[0]+(point[1]-target.a[1])*delta[1])/(delta[0]*delta[0]+delta[1]*delta[1]);if(t>-tolerance/len && t<1.+tolerance/len)target.splits.push_back({std::min(1.,std::max(0.,t)),point});};project(a,b.a,tolerance);project(a,b.b,tolerance);project(b,a.a,tolerance);project(b,a.b,tolerance);}
        else if(denominator!=0){const double t=Cross2(offset,e)/denominator,u=Cross2(offset,d)/denominator;if(std::isfinite(t) && std::isfinite(u) && t>=0 && t<=1 && u>=0 && u<=1){const Point2 point{a.a[0]+t*d[0],a.a[1]+t*d[1]};a.splits.push_back({t,point});b.splits.push_back({u,point});}}
    }
    std::vector<Point2> points;std::map<Point2,std::size_t> exact;std::map<std::array<long long,2>,std::vector<std::size_t>> buckets;
    const auto insert=[&](const Point2& point){const auto id=points.size();points.push_back(point);exact.emplace(point,id);buckets[{std::llround(point[0]/tolerance),std::llround(point[1]/tolerance)}].push_back(id);return id;};
    // Every raw endpoint and computed split point resolves through the same
    // 64-ULP vertex tolerance: sameLine noding cannot leave a sub-tolerance gap
    // between two endpoint ids that the stitch then rejects.
    const auto vertex=[&](const Point2& point){const std::array<long long,2> key{std::llround(point[0]/tolerance),std::llround(point[1]/tolerance)};
        const auto original=exact.find(point);if(original!=exact.end())return original->second;
        for(int x=-1;x<=1;++x)for(int y=-1;y<=1;++y){const auto found=buckets.find({key[0]+x,key[1]+y});if(found!=buckets.end())for(auto id:found->second){tick();if(std::abs(points[id][0]-point[0])<=tolerance && std::abs(points[id][1]-point[1])<=tolerance){exact.emplace(point,id);return id;}}}
        return insert(point);};
    stage("endpoints");for(const auto& segment:segments)for(const auto& point:{segment.a,segment.b}){tick();vertex(point);}
    struct EdgeInfo{unsigned count=0;std::vector<std::size_t> owners;};
    std::map<std::pair<std::size_t,std::size_t>,EdgeInfo> multiplicities;
    stage("split");for(std::size_t si=0;si<segments.size();++si){check();auto& segment=segments[si];std::sort(segment.splits.begin(),segment.splits.end(),[&](const auto& a,const auto& b){tick();return a.t<b.t;});for(std::size_t i=1;i<segment.splits.size();++i){tick();const auto a=vertex(segment.splits[i-1].point),b=vertex(segment.splits[i].point);if(a!=b){auto& info=multiplicities[std::minmax(a,b)];++info.count;info.owners.push_back(si);}}}
    struct Directed{std::size_t a,b;};std::vector<Directed> boundary;ContourBoundary result;
    stage("classify");for(const auto& entry:multiplicities){tick();const auto a=points[entry.first.first],b=points[entry.first.second];const Point2 middle{(a[0]+b[0])*.5,(a[1]+b[1])*.5},direction=Sub2(b,a),right{direction[1],-direction[0]};const double lenDir=std::hypot(direction[0],direction[1]);bool rightInside=false;
        for(std::size_t si=0;si<segments.size();++si){tick();const auto& segment=segments[si];
            // The segment that generated this atomic edge crosses the ray at its
            // own midpoint; never count it, regardless of rounding in its splits.
            if(std::find(entry.second.owners.begin(),entry.second.owners.end(),si)!=entry.second.owners.end())continue;
            // Any non-parent segment lying within tolerance of the atomic edge
            // crosses the ray essentially at the origin; skip it to avoid a
            // sign-noise toggle. lenDir==0 keeps the original degenerate test.
            const bool collinear=lenDir>0 ? (std::abs(Cross2(direction,Sub2(segment.a,middle)))<=tolerance*lenDir && std::abs(Cross2(direction,Sub2(segment.b,middle)))<=tolerance*lenDir)
                : (Cross2(direction,Sub2(segment.b,segment.a))==0 && std::abs(Cross2(direction,Sub2(segment.a,middle)))<=tolerance*lenDir);
            if(collinear)continue;
            const auto first=Sub2(segment.a,middle),last=Sub2(segment.b,middle);const double y=Cross2(right,first),z=Cross2(right,last);if((y>0)!=(z>0)){const double x=first[0]*right[0]+first[1]*right[1],w=last[0]*right[0]+last[1]*right[1];if(x+(w-x)*y/(y-z)>0)rightInside=!rightInside;}}
        if(entry.second.count%2)boundary.push_back(rightInside?Directed{entry.first.second,entry.first.first}:Directed{entry.first.first,entry.first.second});
        else if(!rightInside)result.sheets.push_back({a,b});
    }
    stage("outgoing");std::map<std::size_t,std::vector<std::size_t>> outgoing;for(std::size_t i=0;i<boundary.size();++i){tick();outgoing[boundary[i].a].push_back(i);}std::vector<unsigned char> visited;while(visited.size()<boundary.size()){check();visited.resize(std::min(visited.size()+4096,boundary.size()),0);}
    stage("stitch");for(std::size_t seed=0;seed<boundary.size();++seed){tick();if(visited[seed])continue;check();std::vector<Point2> loop;auto edge=seed;
        for(std::size_t count=0;count<=boundary.size();++count){tick();if(visited[edge]){if(edge!=seed)throw RoiError::InvalidGeometry;break;}visited[edge]=true;const auto current=boundary[edge];loop.push_back(points[current.a]);const auto incoming=Sub2(points[current.b],points[current.a]);double best=-INFINITY;std::size_t next=SIZE_MAX;
            for(auto candidate:outgoing[current.b]){tick();if(visited[candidate] && candidate!=seed)continue;const auto direction=Sub2(points[boundary[candidate].b],points[current.b]);const double angle=std::atan2(Cross2(incoming,direction),incoming[0]*direction[0]+incoming[1]*direction[1]);if(angle>best){best=angle;next=candidate;}}
            if(next==SIZE_MAX)throw RoiError::InvalidGeometry;edge=next;if(edge==seed)break;if(count==boundary.size())throw RoiError::InvalidGeometry;}
        if(loop.size()>=3)result.loops.push_back(std::move(loop));
    }
    if(!segments.empty() && result.loops.empty() && result.sheets.empty())throw RoiError::InvalidGeometry;check();return result;
}

inline std::vector<Edge> ContourEdges(const RoiPrimitive& primitive,const ContourBoundary& boundary,const std::function<void()>& checkpoint={}){
    std::size_t work=0;std::vector<Edge> result;const auto inverse=Inverse(primitive.localToSource);Matrix sourceToClip{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)for(int k=0;k<4;++k)sourceToClip[r*4+c]+=primitive.viewToClip[r*4+k]*primitive.sourceToView[k*4+c];
    const auto high=primitive.shape==RoiShape::Contour?Normal(inverse,{0,0,1}):Unit(Point{-primitive.sourceToView[8],-primitive.sourceToView[9],-primitive.sourceToView[10]});
    const auto side=[&](const Point2& a,const Point2& b){const auto d=Sub2(b,a);if(primitive.shape==RoiShape::Contour)return Normal(inverse,{d[1],-d[0],0});const double constant=-d[1]*a[0]+d[0]*a[1];Point normal{};for(int k=0;k<3;++k)normal[k]=d[1]*sourceToClip[k]-d[0]*sourceToClip[4+k]+constant*sourceToClip[12+k];return Unit(normal);};
    const auto append=[&](const Point& a,const Point& b,const Point& n,const Point& m){if(a==b)return;Edge edge;edge.a=a;edge.b=b;edge.normals[0]=n;edge.normals[1]=m;edge.count=2;edge.crease=true;result.push_back(edge);};
    for(const auto& loop:boundary.loops)for(std::size_t i=0;i<loop.size();++i){if(checkpoint && (++work&4095)==0)checkpoint();const auto& a=loop[i];const auto& b=loop[(i+1)%loop.size()];const auto normal=side(a,b);const auto lowA=ContourPoint(primitive,a,primitive.depth[0]),lowB=ContourPoint(primitive,b,primitive.depth[0]),highA=ContourPoint(primitive,a,primitive.depth[1]),highB=ContourPoint(primitive,b,primitive.depth[1]);append(lowA,lowB,Scale(high,-1),normal);append(highA,highB,high,normal);
        if(i==0 || i*4/loop.size()!=(i-1)*4/loop.size())append(lowA,highA,normal,side(loop[(i+loop.size()-1)%loop.size()],a));}
    return result;
}

// Coincident structural segments are emitted once. All incident normals lie in
// the plane perpendicular to the segment. Keep the two cone extremes, or an
// opposite pair when the cone spans that plane: this preserves any-front and
// mixed-side classification for every perspective/parallel eye direction.
inline std::vector<Edge> UniqueContourEdges(const std::vector<Edge>& input,const std::function<void()>& checkpoint={},const std::function<void(const char*)>& onStage={}){
    struct Group{bool crease=false;std::vector<Point> normals;};std::map<std::pair<Point,Point>,Group> groups;std::size_t work=0;
    const auto tick=[&]{if(checkpoint && (++work&4095)==0)checkpoint();};
    for(const auto& edge:input){tick();auto& group=groups[std::minmax(edge.a,edge.b)];group.crease|=edge.crease;for(unsigned k=0;k<edge.count;++k){tick();group.normals.push_back(edge.normals[k]);}}
    std::vector<Edge> result;result.reserve(groups.size());
    for(auto& item:groups){tick();Edge edge;edge.a=item.first.first;edge.b=item.first.second;edge.crease=item.second.crease;auto& normals=item.second.normals;
        if(edge.a==edge.b || normals.size()==1){edge.normals[0]=normals.empty()?Point{0,0,1}:normals[0];edge.count=1;}
        else{Point u{},v{};Basis(Sub(edge.b,edge.a),u,v);std::vector<std::pair<double,Point>> angles;for(const auto& normal:normals){tick();angles.push_back({std::atan2(Dot(normal,v),Dot(normal,u)),normal});}
            std::sort(angles.begin(),angles.end(),[&](const auto& a,const auto& b){tick();return a.first<b.first;});double gap=-1;std::size_t first=0;constexpr double tau=6.2831853071795864769;
            if(onStage)onStage("normal-gap");if(checkpoint)checkpoint();for(std::size_t i=0;i<angles.size();++i){tick();const double next=angles[(i+1)%angles.size()].first+(i+1==angles.size()?tau:0),distance=next-angles[i].first;if(distance>gap){gap=distance;first=i;}}
            edge.count=2;if(gap<=tau*.5){edge.normals[0]=u;edge.normals[1]=Scale(u,-1);}else{edge.normals[0]=angles[first].second;edge.normals[1]=angles[(first+1)%angles.size()].second;}}
        result.push_back(edge);
    }if(checkpoint)checkpoint();return result;
}

inline std::vector<Edge> PrepareContour(const RoiPrimitive& primitive,const Domain& domain,const std::function<void()>& checkpoint={},const std::function<bool(const Point&)>& containsPoint={},const ContourBoundary* preparedBoundary=nullptr){
    const auto created=preparedBoundary?ContourBoundary{}:BuildContourBoundary(primitive,checkpoint);const auto& boundary=preparedBoundary?*preparedBoundary:created;RoiPrimitive normalized;normalized.shape=primitive.shape;normalized.localToSource=primitive.localToSource;normalized.depth=primitive.depth;normalized.sourceToView=primitive.sourceToView;normalized.viewToClip=primitive.viewToClip;
    std::size_t copied=0;for(const auto& ring:boundary.loops){if(checkpoint)checkpoint();normalized.contours.emplace_back();for(const auto& point:ring){if(checkpoint && (++copied&4095)==0)checkpoint();normalized.contours.back().push_back(point);}}bool clipped=false;
    auto result=ClipEdges(normalized,domain,&clipped,checkpoint,containsPoint,true);if(!clipped)result=ContourEdges(normalized,boundary,checkpoint);
    // Even, coincident contours with empty regions on both sides are still
    // selected boundary sheets under the existing boundary-inclusive Query.
    for(const auto& sheet:boundary.sheets){if(checkpoint)checkpoint();std::vector<Point> polygon{ContourPoint(primitive,sheet.first,primitive.depth[0]),ContourPoint(primitive,sheet.second,primitive.depth[0]),ContourPoint(primitive,sheet.second,primitive.depth[1]),ContourPoint(primitive,sheet.first,primitive.depth[1])};
        const auto normal=Unit(Cross(Sub(polygon[1],polygon[0]),Sub(polygon[3],polygon[0])));
        for(const auto& plane:ClippingPlanes(primitive,domain,false)){std::vector<Point> next;for(std::size_t i=0;i<polygon.size();++i){const auto a=polygon[i],b=polygon[(i+1)%polygon.size()];const double da=Dot(plane.second,Sub(a,plane.first)),db=Dot(plane.second,Sub(b,plane.first));if(da>=0)next.push_back(a);if((da<0 && db>0)||(da>0 && db<0))next.push_back(Add(a,Scale(Sub(b,a),da/(da-db))));}polygon=std::move(next);if(polygon.empty())break;}
        if(polygon.empty())continue;for(std::size_t i=0;i<polygon.size();++i){Edge edge;edge.a=polygon[i];edge.b=polygon[(i+1)%polygon.size()];edge.normals[0]=normal;edge.normals[1]=Scale(normal,-1);edge.count=2;edge.crease=true;result.push_back(edge);if(polygon.size()==1)break;}
    }
    if(checkpoint)checkpoint();return UniqueContourEdges(result,checkpoint);
}
} // namespace RoiSparse
