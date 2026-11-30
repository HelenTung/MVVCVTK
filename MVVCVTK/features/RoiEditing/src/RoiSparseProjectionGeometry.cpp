#include "RoiSparseProjectionGeometry.h"
#include "RoiAnalyticDisplay.h"
#include "RoiSparseContour.h"
#include "RoiSparseMaskStroke.h"
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkDataArray.h>
#include <vtkPlane.h>
#include <vtkPlaneCollection.h>
#include <vtkClipClosedSurface.h>
#include <vtkImageData.h>
#include <vtkFlyingEdges3D.h>
#include <vtkPolyDataNormals.h>
#include <vtkFeatureEdges.h>
#include <vtkMatrix4x4.h>
#include <vtkTransform.h>
#include <vtkTransformPolyDataFilter.h>
#include <vtkUnsignedCharArray.h>
#include <vtkPointData.h>
#include <atomic>
#include <cfenv>
#include <cstring>
#include <limits>
#include <new>
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
#include <xmmintrin.h>
#endif
#ifdef _MSC_VER
#pragma float_control(precise,on,push)
#endif

namespace RoiSparseProjection {
namespace {std::atomic<std::uint64_t> versions{1};
std::uint64_t NextVersion(){auto value=versions.load();while(value && !versions.compare_exchange_weak(value,value==UINT64_MAX?0:value+1)){}if(!value)throw RoiError::TooLarge;return value;}}
std::shared_ptr<const SurfaceIndex> BuildSurfaceIndex(vtkPolyData* surface,const std::function<void()>& checkpoint,const std::vector<std::uint8_t>* sheetFaces){
    auto result=std::make_shared<SurfaceIndex>();result->buffers=std::make_shared<BufferReservation>();if(!surface)return result;
    const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};check();
    const auto number=std::size_t(surface->GetNumberOfPolys());if(sheetFaces && sheetFaces->size()!=number)throw RoiError::InvalidGeometry;
    const auto nodesNeeded=[&](const auto& self,std::size_t count)->std::size_t{tick();return count<=8?std::size_t(count!=0):Sum(1,Sum(self(self,count/2),self(self,count-count/2)));};
    const auto nodeCapacity=nodesNeeded(nodesNeeded,number);
    result->buffers->Resize(Sum(Product(number,sizeof(SurfaceFace)),Product(nodeCapacity,sizeof(SurfaceNode))),0);
    result->faces.reserve(number);result->nodes.reserve(nodeCapacity);
    vtkIdType count=0,offset=0,id=0;const vtkIdType* ids=nullptr;auto* cells=surface->GetPolys();vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(cells->NewIterator());
    for(iterator->GoToFirstCell();!iterator->IsDoneWithTraversal();iterator->GoToNextCell()){iterator->GetCurrentCell(count,ids);tick();SurfaceFace face;face.offset=offset;face.count=count;face.id=id++;face.isSheet=sheetFaces && (*sheetFaces)[std::size_t(face.id)]!=0;offset+=count;face.bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(vtkIdType i=0;i<count;++i){tick();double point[3];surface->GetPoint(ids[i],point);for(int a=0;a<3;++a){if(!std::isfinite(point[a]))throw RoiError::InvalidGeometry;face.bounds[a*2]=std::min(face.bounds[a*2],point[a]);face.bounds[a*2+1]=std::max(face.bounds[a*2+1],point[a]);}}
        if(count>=3)result->faces.push_back(face);
    }
    const auto build=[&](const auto& self,std::size_t first,std::size_t count)->std::size_t{
        check();const auto index=result->nodes.size();SurfaceNode node;node.first=first;node.count=count;node.bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(std::size_t i=first;i<first+count;++i){tick();for(int a=0;a<3;++a){node.bounds[a*2]=std::min(node.bounds[a*2],result->faces[i].bounds[a*2]);node.bounds[a*2+1]=std::max(node.bounds[a*2+1],result->faces[i].bounds[a*2+1]);}}
        result->nodes.push_back(node);if(count<=8)return index;int axis=0;for(int a=1;a<3;++a)if(node.bounds[a*2+1]-node.bounds[a*2]>node.bounds[axis*2+1]-node.bounds[axis*2])axis=a;
        const auto middle=first+count/2;std::nth_element(result->faces.begin()+first,result->faces.begin()+middle,result->faces.begin()+first+count,[&](const auto& a,const auto& b){tick();const double ac=a.bounds[axis*2]*.5+a.bounds[axis*2+1]*.5,bc=b.bounds[axis*2]*.5+b.bounds[axis*2+1]*.5;return ac==bc?a.id<b.id:ac<bc;});
        const auto left=self(self,first,middle-first),right=self(self,middle,first+count-middle);result->nodes[index].left=left;result->nodes[index].right=right;return index;
    };
    if(!result->faces.empty())build(build,0,result->faces.size());check();
    result->cpuBytes=Sum(Product(result->faces.capacity(),sizeof(SurfaceFace)),Product(result->nodes.capacity(),sizeof(SurfaceNode)));result->buffers->Resize(result->cpuBytes,0);return result;
}
PlaneCandidates GetPlaneCandidates(const SurfaceIndex& index,const RoiSparse::Point& origin,const RoiSparse::Point& normal,const std::function<void()>& checkpoint){
    for(double value:origin)if(!std::isfinite(value))throw RoiError::InvalidGeometry;for(double value:normal)if(!std::isfinite(value))throw RoiError::InvalidGeometry;if(normal==RoiSparse::Point{})throw RoiError::InvalidGeometry;
    const double maximum=std::max({std::abs(normal[0]),std::abs(normal[1]),std::abs(normal[2])});RoiSparse::Point unit{normal[0]/maximum,normal[1]/maximum,normal[2]/maximum};const double length=std::hypot(unit[0],unit[1],unit[2]);for(auto& value:unit)value/=length;
    const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};check();
    const auto intersects=[&](const std::array<double,6>& bounds){long double low=0,high=0,magnitude=0;for(int a=0;a<3;++a){const long double n=unit[a];if(n==0)continue;const long double first=(static_cast<long double>(bounds[a*2])-origin[a])*n,last=(static_cast<long double>(bounds[a*2+1])-origin[a])*n;if(!std::isfinite(first) || !std::isfinite(last))throw RoiError::InvalidGeometry;low+=std::min(first,last);high+=std::max(first,last);magnitude+=std::abs(first)+std::abs(last);if(!std::isfinite(low) || !std::isfinite(high) || !std::isfinite(magnitude))throw RoiError::InvalidGeometry;}const long double allowance=64*std::numeric_limits<long double>::epsilon()*magnitude;return low<=allowance && high>=-allowance;};
    BufferReservation temporary;temporary.Resize(Product(index.nodes.size(),sizeof(std::size_t)),0);
    PlaneCandidates result;result.buffers=std::make_shared<BufferReservation>();result.buffers->Resize(Product(index.faces.size(),sizeof(vtkIdType)),0);result.faces.reserve(index.faces.size());std::vector<std::size_t> stack;stack.reserve(index.nodes.size());if(!index.nodes.empty())stack.push_back(0);
    while(!stack.empty()){tick();const auto current=stack.back();stack.pop_back();const auto& node=index.nodes.at(current);if(!intersects(node.bounds))continue;
        if(node.GetIsLeaf()){for(std::size_t i=node.first;i<node.first+node.count;++i){tick();if(intersects(index.faces.at(i).bounds))result.faces.push_back(index.faces[i].id);}}
        else{stack.push_back(node.right);stack.push_back(node.left);}
    }check();return result;
}
namespace {
// Directed enclosures for operations on the exact stored binary64 inputs. FMA
// distinguishes exact products; unbounded underflow is rejected, never positive
// membership. These intervals certify signs, not a geometric tolerance.
struct Interval final {double lo=0,hi=0;};
bool SubnormalBits(double value){std::uint64_t bits;std::memcpy(&bits,&value,sizeof(bits));return (bits&UINT64_C(0x7ff0000000000000))==0 && (bits&UINT64_C(0x000fffffffffffff))!=0;}
std::uint32_t NumericalMode(){if(std::fegetround()!=FE_TONEAREST)throw RoiError::Unavailable;
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
    const auto mode=std::uint32_t(_mm_getcsr());if(mode&0x6000u)throw RoiError::Unavailable;return mode&0x8040u;
#else
    return 0;
#endif
}
Interval I(double value){if(!std::isfinite(value) || SubnormalBits(value))throw RoiError::Unavailable;return {value,value};}
std::pair<double,double> RoundedSum(double a,double b){if(a==0)return {b,0};if(b==0)return {a,0};if(std::abs(a)<std::scalbn(1.,-968) || std::abs(b)<std::scalbn(1.,-968))throw RoiError::Unavailable;const double sum=a+b;if(!std::isfinite(sum))throw RoiError::Unavailable;const double z=sum-a,error=(a-(sum-z))+(b-z);return {sum,error};}
Interval Add(Interval a,Interval b){const auto low=RoundedSum(a.lo,b.lo),high=RoundedSum(a.hi,b.hi);return {low.second<0?std::nextafter(low.first,-INFINITY):low.first,high.second>0?std::nextafter(high.first,INFINITY):high.first};}
Interval Neg(Interval a){return {-a.hi,-a.lo};}Interval Subtract(Interval a,Interval b){return Add(a,Neg(b));}
Interval ProductI(Interval a,Interval b){Interval result{INFINITY,-INFINITY};for(double x:{a.lo,a.hi})for(double y:{b.lo,b.hi}){double lo=0,hi=0;if(x!=0 && y!=0){const double value=x*y;if(!std::isfinite(value))throw RoiError::Unavailable;if(value==0 || std::ilogb(x)+std::ilogb(y)<-916)throw RoiError::Unavailable;const double error=std::fma(x,y,-value);lo=(error<0)?std::nextafter(value,-INFINITY):value;hi=(error>0)?std::nextafter(value,INFINITY):value;}result.lo=std::min(result.lo,lo);result.hi=std::max(result.hi,hi);}return result;}
using IV=std::array<Interval,3>;
IV Difference(const RoiSparse::Point& a,const RoiSparse::Point& b){IV result;for(int k=0;k<3;++k)result[k]=Subtract(I(a[k]),I(b[k]));return result;}
IV CrossI(const IV& a,const IV& b){return {Subtract(ProductI(a[1],b[2]),ProductI(a[2],b[1])),Subtract(ProductI(a[2],b[0]),ProductI(a[0],b[2])),Subtract(ProductI(a[0],b[1]),ProductI(a[1],b[0]))};}
Interval DotI(const IV& a,const IV& b){Interval result;for(int k=0;k<3;++k)result=Add(result,ProductI(a[k],b[k]));return result;}
int Sign(Interval a){return a.lo>0?1:a.hi<0?-1:a.lo==0 && a.hi==0?0:2;}
Interval Orientation(const RoiSparse::Point& a,const RoiSparse::Point& b,const RoiSparse::Point& c,const RoiSparse::Point& p){if(p==a || p==b || p==c)return {};return DotI(CrossI(Difference(b,a),Difference(c,a)),Difference(p,a));}
enum class Cert {Outside,Inside,Unknown};
Cert SegmentContains(const RoiSparse::Point& a,const RoiSparse::Point& b,const RoiSparse::Point& point){for(int k=0;k<3;++k)if(point[k]<std::min(a[k],b[k]) || point[k]>std::max(a[k],b[k]))return Cert::Outside;if(point==a || point==b)return Cert::Inside;const auto cross=CrossI(Difference(b,a),Difference(point,a));bool unknown=false;for(const auto& value:cross){const int sign=Sign(value);if(sign==1 || sign==-1)return Cert::Outside;unknown=unknown || sign==2;}return unknown?Cert::Unknown:Cert::Inside;}
Cert TriangleContains(const RoiSparse::Point& a,const RoiSparse::Point& b,const RoiSparse::Point& c,const RoiSparse::Point& point){if(point==a || point==b || point==c)return Cert::Inside;const auto n=CrossI(Difference(b,a),Difference(c,a));int axis=-1;bool uncertainNormal=false;for(int k=0;k<3;++k){const int sign=Sign(n[k]);if(sign==1 || sign==-1){axis=k;break;}uncertainNormal=uncertainNormal || sign==2;}if(axis<0){if(uncertainNormal)return Cert::Unknown;bool unknown=false;for(const auto& edge:std::array<std::pair<RoiSparse::Point,RoiSparse::Point>,3>{{{a,b},{b,c},{c,a}}}){const auto status=SegmentContains(edge.first,edge.second,point);if(status==Cert::Inside)return status;unknown=unknown || status==Cert::Unknown;}return unknown?Cert::Unknown:Cert::Outside;}
    const int plane=Sign(Orientation(a,b,c,point));if(plane==1 || plane==-1)return Cert::Outside;if(plane==2)return Cert::Unknown;const int sign=Sign(n[axis]);bool unknown=false;for(const auto& edge:std::array<std::pair<RoiSparse::Point,RoiSparse::Point>,3>{{{a,b},{b,c},{c,a}}}){const auto value=CrossI(Difference(edge.second,edge.first),Difference(point,edge.first))[axis];if((sign>0 && value.hi<0)||(sign<0 && value.lo>0))return Cert::Outside;if((sign>0 && value.lo<0)||(sign<0 && value.hi>0))unknown=true;}return unknown?Cert::Unknown:Cert::Inside;
}
Cert CellContains(const VoxelSolid& solid,const std::array<int,3>& cell,const RoiSparse::Point& point){std::array<RoiSparse::Point,8> vertices;RoiSparse::Point centreIndex;std::array<int,3> active{};int dimensions=0;
    for(int k=0;k<3;++k){const double low=std::max(double(solid.grid.extent[k*2]),cell[k]-.5),high=std::min(double(solid.grid.extent[k*2+1]),cell[k]+.5);centreIndex[k]=low*.5+high*.5;if(low!=high)active[dimensions++]=k;}
    for(int corner=0;corner<8;++corner){RoiSparse::Point index;for(int k=0;k<3;++k)index[k]=std::clamp(cell[k]+((corner>>k)&1?.5:-.5),double(solid.grid.extent[k*2]),double(solid.grid.extent[k*2+1]));vertices[corner]=GetStoredVoxelPoint(solid.grid,index);if(vertices[corner]==point)return Cert::Inside;}
    for(int k=0;k<3;++k){double low=INFINITY,high=-INFINITY;for(const auto& vertex:vertices){low=std::min(low,vertex[k]);high=std::max(high,vertex[k]);}if(point[k]<low || point[k]>high)return Cert::Outside;}
    if(dimensions==0)return Cert::Outside;if(dimensions==1)return SegmentContains(vertices[0],vertices[std::size_t(1)<<active[0]],point);
    if(dimensions==2){const auto& a=vertices[0];const auto& b=vertices[std::size_t(1)<<active[0]];const auto& c=vertices[(std::size_t(1)<<active[0])|(std::size_t(1)<<active[1])];const auto& d=vertices[std::size_t(1)<<active[1]];const auto united=[](Cert a,Cert b){return a==Cert::Inside || b==Cert::Inside?Cert::Inside:a==Cert::Outside && b==Cert::Outside?Cert::Outside:Cert::Unknown;};const auto first=united(TriangleContains(a,b,c,point),TriangleContains(a,c,d,point)),second=united(TriangleContains(a,b,d,point),TriangleContains(b,c,d,point));return first==Cert::Inside && second==Cert::Inside?Cert::Inside:first==Cert::Outside && second==Cert::Outside?Cert::Outside:Cert::Unknown;}
    // Fixed linear functionals give a certified outer box of the actual stored
    // vertices. No assumption that the computed inverse is mathematically exact.
    const auto relative=Difference(point,vertices[0]);for(int r=0;r<3;++r){IV linear;for(int k=0;k<3;++k)linear[k]=I(solid.sourceToIndex[r*4+k]);const auto p=DotI(linear,relative);double low=INFINITY,high=-INFINITY;for(const auto& vertex:vertices){const auto q=DotI(linear,Difference(vertex,vertices[0]));low=std::min(low,q.lo);high=std::max(high,q.hi);}if(p.hi<low || p.lo>high)return Cert::Outside;}
    const auto centre=GetStoredVoxelPoint(solid.grid,centreIndex);int common=0;bool unknown=false;const std::array<std::array<int,3>,4> triangles{{{0,1,2},{0,2,3},{0,1,3},{1,2,3}}};
    for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> face;for(int k=0;k<4;++k){int bits=(side<<axis)|((k==1 || k==2)?1<<((axis+1)%3):0)|(k>=2?1<<((axis+2)%3):0);face[k]=vertices[bits];}if(!side)std::swap(face[1],face[3]);for(const auto& triangle:triangles){const auto& a=face[triangle[0]];const auto& b=face[triangle[1]];const auto& c=face[triangle[2]];const int inward=Sign(Orientation(a,b,c,centre));if(inward==0 || inward==2)return Cert::Unknown;if(!common)common=inward;else if(common!=inward)return Cert::Unknown;const auto p=Orientation(a,b,c,point);if((inward>0 && p.lo<0)||(inward<0 && p.hi>0))unknown=true;}}
    return unknown?Cert::Unknown:Cert::Inside;
}
Cert BlockKernelContains(const VoxelSolid& solid,const std::array<int,3>& low,const std::array<int,3>& high,const RoiSparse::Point& point){
    RoiSparse::Point indexCentre;for(int k=0;k<3;++k){const double a=std::max(double(solid.grid.extent[k*2]),low[k]-.5),b=std::min(double(solid.grid.extent[k*2+1]),high[k]+.5);if(a==b)return Cert::Unknown;indexCentre[k]=a*.5+b*.5;}const auto centre=GetStoredVoxelPoint(solid.grid,indexCentre);int common=0;const std::array<std::array<int,3>,4> triangles{{{0,1,2},{0,2,3},{0,1,3},{1,2,3}}};
    // A complete local block has no internal boundary. Certify against every
    // actual outer patch, not the coarse eight-corner hull of that block.
    for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){const int u=(axis+1)%3,v=(axis+2)%3;for(std::int64_t y=low[u];y<=high[u];++y)for(std::int64_t z=low[v];z<=high[v];++z){std::array<RoiSparse::Point,4> face;for(int k=0;k<4;++k){RoiSparse::Point index;index[axis]=side?high[axis]+.5:low[axis]-.5;index[u]=double(y)+((k==1 || k==2)?.5:-.5);index[v]=double(z)+(k>=2?.5:-.5);for(int a=0;a<3;++a)index[a]=std::clamp(index[a],double(solid.grid.extent[a*2]),double(solid.grid.extent[a*2+1]));face[k]=GetStoredVoxelPoint(solid.grid,index);}if(!side)std::swap(face[1],face[3]);for(const auto& triangle:triangles){const auto& a=face[triangle[0]];const auto& b=face[triangle[1]];const auto& c=face[triangle[2]];const int sign=Sign(Orientation(a,b,c,centre));if(sign==0 || sign==2)return Cert::Unknown;if(!common)common=sign;else if(common!=sign)return Cert::Unknown;const auto q=Orientation(a,b,c,point);if((sign>0 && q.lo<0)||(sign<0 && q.hi>0))return Cert::Unknown;}}}return Cert::Inside;
}
}
RoiSparse::Point GetStoredVoxelPoint(const GridGeometry3D& grid,const RoiSparse::Point& index){auto point=grid.origin;for(int r=0;r<3;++r)for(int a=0;a<3;++a)point[r]+=grid.direction[r*3+a]*grid.spacing[a]*index[a];return point;}
bool VoxelSolid::GetContains(const RoiSparse::Point& point,const std::function<void()>& checkpoint)const{
    if(NumericalMode()!=floatingMode)throw RoiError::Unavailable;for(double value:point){if(!std::isfinite(value))throw RoiError::InvalidGeometry;if(SubnormalBits(value) && (!axisAligned || (floatingMode&0x40u)))throw RoiError::Unavailable;}std::size_t work=0;const auto tick=[&]{if(checkpoint && (++work&4095)==0)checkpoint();};if(checkpoint)checkpoint();std::array<int,3> low{},high{};
    if(axisAligned){for(int a=0;a<3;++a){const int world=worldAxisForIndex[a];const double coefficient=grid.direction[world*3+a]*grid.spacing[a],sign=coefficient>0?1.:-1.,p=sign>0?point[world]:-point[world];const auto bound=[&](std::int64_t centre,bool upper){RoiSparse::Point index{};index[a]=std::clamp(double(centre)+(upper?.5:-.5),double(grid.extent[a*2]),double(grid.extent[a*2+1]));const double stored=GetStoredVoxelPoint(grid,index)[world],value=sign>0?stored:-stored;if(!std::isfinite(value))throw RoiError::Unavailable;return value;};const auto first=[&](const auto& predicate){std::int64_t lo=extent[a*2],hi=std::int64_t(extent[a*2+1])+1;while(lo<hi){tick();const auto middle=lo+(hi-lo)/2;if(predicate(middle))hi=middle;else lo=middle+1;}return lo;};const auto begin=first([&](std::int64_t centre){return bound(centre,true)>=p;}),end=first([&](std::int64_t centre){return bound(centre,false)>p;});if(begin>=end)return false;low[a]=int(begin);high[a]=int(end-1);}}
    else{
        auto matrix=roiIdentityMatrix;for(int r=0;r<3;++r)for(int a=0;a<3;++a)matrix[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];std::array<double,3> indexBound{},worldError{};for(int a=0;a<3;++a)indexBound[a]=std::max(std::abs(std::max(double(grid.extent[a*2]),extent[a*2]-.5)),std::abs(std::min(double(grid.extent[a*2+1]),extent[a*2+1]+.5)));
        for(int r=0;r<3;++r){auto magnitude=I(std::abs(grid.origin[r]));for(int a=0;a<3;++a)magnitude=Add(magnitude,ProductI(I(std::abs(matrix[r*4+a])),I(indexBound[a])));worldError[r]=ProductI(I(64*std::numeric_limits<double>::epsilon()),magnitude).hi;}
        const auto relative=Difference(point,grid.origin);for(int r=0;r<3;++r){IV linear;for(int k=0;k<3;++k)linear[k]=I(sourceToIndex[r*4+k]);const auto index=DotI(linear,relative);Interval error;
            for(int k=0;k<3;++k)error=Add(error,ProductI(I(std::abs(sourceToIndex[r*4+k])),I(worldError[k])));
            for(int a=0;a<3;++a){IV column;for(int k=0;k<3;++k)column[k]=I(matrix[k*4+a]);const auto residual=Subtract(DotI(linear,column),I(r==a?1.:0.));error=Add(error,ProductI(I(std::max(std::abs(residual.lo),std::abs(residual.hi))),I(indexBound[a])));}
            if(error.hi>=.125 || index.hi-index.lo>=.25)throw RoiError::Unavailable;const double first=std::max(double(extent[r*2]),std::ceil(index.lo-.5-error.hi)),last=std::min(double(extent[r*2+1]),std::floor(index.hi+.5+error.hi));if(first>last)return false;low[r]=int(first);high[r]=int(last);
        }
    }
    const auto height=std::size_t(std::int64_t(extent[3])-extent[2]+1);bool unknown=false;
    for(std::int64_t z=low[2];z<=high[2];++z)for(std::int64_t y=low[1];y<=high[1];++y){tick();const auto row=std::size_t(z-extent[4])*height+std::size_t(y-extent[2]);const auto& runs=rows.at(row);auto found=std::lower_bound(runs.begin(),runs.end(),low[0],[](const Run& run,int first){return run.last<first;});for(;found!=runs.end() && found->first<=high[0];++found){if(axisAligned)return true;for(std::int64_t x=std::max(low[0],found->first);x<=std::min(high[0],found->last);++x){tick();const auto result=CellContains(*this,{int(x),int(y),int(z)},point);if(result==Cert::Inside)return true;unknown=unknown || result==Cert::Unknown;}}}
    if(unknown){bool complete=true;for(std::int64_t z=low[2];z<=high[2] && complete;++z)for(std::int64_t y=low[1];y<=high[1] && complete;++y){const auto row=std::size_t(z-extent[4])*height+std::size_t(y-extent[2]);const auto& runs=rows.at(row);for(std::int64_t x=low[0];x<=high[0];++x){tick();const auto found=std::lower_bound(runs.begin(),runs.end(),int(x),[](const Run& run,int p){return run.last<p;});if(found==runs.end() || found->first>x){complete=false;break;}}}if(complete && BlockKernelContains(*this,low,high,point)==Cert::Inside)return true;throw RoiError::Unavailable;}return false;
}
namespace {
Interval DivideI(Interval value,double divisor){
    if(!std::isfinite(divisor) || divisor==0 || SubnormalBits(divisor))throw RoiError::Unavailable;
    if(divisor<0){value=Neg(value);divisor=-divisor;}
    const auto bound=[&](double input,bool upper){if(input==0)return 0.;const double result=input/divisor;if(!std::isfinite(result) || result==0 || SubnormalBits(result))throw RoiError::Unavailable;return std::nextafter(result,upper?INFINITY:-INFINITY);};
    return {bound(value.lo,false),bound(value.hi,true)};
}
bool RayBounds(const std::array<double,6>& box,const RoiSparse::Point& point,const RoiSparse::Point& direction){
    double low=0,high=INFINITY;
    for(int axis=0;axis<3;++axis){if(direction[axis]==0){if(point[axis]<box[axis*2] || point[axis]>box[axis*2+1])return false;continue;}
        auto first=Subtract(I(box[axis*2]),I(point[axis])),last=Subtract(I(box[axis*2+1]),I(point[axis]));if(direction[axis]<0)std::swap(first,last);
        const auto a=DivideI(first,direction[axis]),b=DivideI(last,direction[axis]);low=std::max(low,a.lo);high=std::min(high,b.hi);if(high<low)return false;
    }return true;
}
// Miss and crossing are certified by interval signs. Edge, coplanar and
// uncertain intersections request another direction; never count a fuzzy hit.
enum class RayHit {Miss,Crossing,Unknown};
RayHit TriangleRay(const RoiSparse::Point& a,const RoiSparse::Point& b,const RoiSparse::Point& c,const RoiSparse::Point& point,const RoiSparse::Point& direction){
    const auto e=Difference(b,a),f=Difference(c,a),offset=Difference(point,a);IV ray;for(int k=0;k<3;++k)ray[k]=I(direction[k]);
    const auto h=CrossI(ray,f),q=CrossI(offset,e);auto determinant=DotI(e,h),u=DotI(offset,h),v=DotI(ray,q),t=DotI(f,q);
    const int sign=Sign(determinant);if(sign==0){const int plane=Sign(Orientation(a,b,c,point));return plane==1 || plane==-1?RayHit::Miss:RayHit::Unknown;}if(sign==2)return RayHit::Unknown;
    if(sign<0){determinant=Neg(determinant);u=Neg(u);v=Neg(v);t=Neg(t);}const auto remaining=Subtract(determinant,Add(u,v));
    if(u.hi<0 || v.hi<0 || remaining.hi<0 || t.hi<0)return RayHit::Miss;
    return u.lo>0 && v.lo>0 && remaining.lo>0 && t.lo>0?RayHit::Crossing:RayHit::Unknown;
}
}
bool GetSurfaceContains(const Geometry& geometry,const RoiSparse::Point& point,const std::function<void()>& checkpoint,MembershipVisits* visits){
    if(visits)*visits={};
    (void)NumericalMode();for(double value:point)(void)I(value);if(!geometry.surface || !geometry.surfaceIndex)throw RoiError::InvalidGeometry;if(geometry.voxelSolid)throw RoiError::InvalidRequest;
    const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};check();const auto& index=*geometry.surfaceIndex;
    if(geometry.isEmpty)return false;if(index.nodes.empty())throw RoiError::Unavailable;
    vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(geometry.surface->GetPolys()->NewIterator());
    // Balanced hierarchy depth is bounded by size_t bits; no per-query heap
    // stack proportional to the surface or unaccounted large candidate array.
    const auto visit=[&](const auto& accepts,const auto& face){
        std::array<std::size_t,sizeof(std::size_t)*8+1> stack{};std::size_t size=0;if(!index.nodes.empty())stack[size++]=0;
        while(size){tick();if(visits){++visits->nodes;visits->maxStack=std::max(visits->maxStack,size);}const auto& node=index.nodes.at(stack[--size]);if(!accepts(node.bounds))continue;
            if(node.GetIsLeaf()){if(visits)++visits->leaves;for(std::size_t i=0;i<node.count;++i){tick();if(visits)++visits->faceBounds;const auto& entry=index.faces.at(node.first+i);if(accepts(entry.bounds))face(entry);}}
            else{if(size+2>stack.size())throw RoiError::Unavailable;stack[size++]=node.left;stack[size++]=node.right;}
        }
    };
    const auto pointBounds=[&](const auto& box){for(int axis=0;axis<3;++axis)if(point[axis]<box[axis*2] || point[axis]>box[axis*2+1])return false;return true;};
    bool boundary=false,sheetUnknown=false;
    visit(pointBounds,[&](const SurfaceFace& face){vtkIdType count=0;const vtkIdType* ids=nullptr;iterator->GetCellAtId(face.id,count,ids);if(count!=3)throw RoiError::Unavailable;RoiSparse::Point a,b,c;geometry.surface->GetPoint(ids[0],a.data());geometry.surface->GetPoint(ids[1],b.data());geometry.surface->GetPoint(ids[2],c.data());if(visits)++visits->triangles;const auto status=TriangleContains(a,b,c,point);boundary=boundary || status==Cert::Inside;sheetUnknown=sheetUnknown || (face.isSheet && status==Cert::Unknown);});
    if(boundary){check();return true;}if(geometry.isSheet){check();if(sheetUnknown)throw RoiError::Unavailable;return false;}
    // Fixed finite retry set. A failure to find a certified ray remains unknown,
    // rather than a guessed parity, jittered point or changed solid.
    constexpr std::array<RoiSparse::Point,7> directions{{{1,.375,.125},{.125,1,.625},{.625,.125,1},{-1,.25,.875},{.875,-1,.25},{.25,.875,-1},{1,-.625,.375}}};
    for(const auto& direction:directions){check();if(visits)++visits->rays;bool unknown=false,inside=false;
        visit([&](const auto& box){return RayBounds(box,point,direction);},[&](const SurfaceFace& face){if(face.isSheet)return;vtkIdType count=0;const vtkIdType* ids=nullptr;iterator->GetCellAtId(face.id,count,ids);if(count!=3)throw RoiError::Unavailable;RoiSparse::Point a,b,c;geometry.surface->GetPoint(ids[0],a.data());geometry.surface->GetPoint(ids[1],b.data());geometry.surface->GetPoint(ids[2],c.data());if(visits)++visits->triangles;const auto hit=TriangleRay(a,b,c,point,direction);inside=inside != (hit==RayHit::Crossing);unknown=unknown || hit==RayHit::Unknown;});
        if(!unknown){check();if(!inside && sheetUnknown)throw RoiError::Unavailable;return inside;}
    }check();throw RoiError::Unavailable;
}
PlaneCut CutSurfacePlane(const Geometry& geometry,const RoiSparse::Point& origin,const RoiSparse::Point& normal,const std::function<void()>& checkpoint){
    if(!geometry.surface || !geometry.surfaceIndex)throw RoiError::InvalidGeometry;const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};check();
    auto candidates=GetPlaneCandidates(*geometry.surfaceIndex,origin,normal,checkpoint);PlaneCut result;result.geometryVersion=geometry.version;result.origin=origin;const double maximum=std::max({std::abs(normal[0]),std::abs(normal[1]),std::abs(normal[2])});result.normal={normal[0]/maximum,normal[1]/maximum,normal[2]/maximum};const double length=std::hypot(result.normal[0],result.normal[1],result.normal[2]);for(auto& value:result.normal)value/=length;RoiSparse::Basis(result.normal,result.u,result.v);result.candidateFaces=candidates.faces.size();
    vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(geometry.surface->GetPolys()->NewIterator());std::size_t edges=0;vtkIdType count=0;const vtkIdType* ids=nullptr;
    for(const auto id:candidates.faces){tick();iterator->GetCellAtId(id,count,ids);edges=Sum(edges,std::size_t(count));}
    struct Edge final {RoiSparse::Point a,b,point{};std::size_t face=0,order=0;bool aOn=false,bOn=false,crossing=false;};
    BufferReservation temporary;temporary.Resize(Product(edges,sizeof(Edge)),0);std::vector<Edge> records;records.reserve(edges);
    result.buffers=std::make_shared<BufferReservation>();result.buffers->Resize(Product(edges,sizeof(std::pair<std::array<double,2>,std::array<double,2>>)),0);result.segments.reserve(edges);
    for(std::size_t face=0;face<candidates.faces.size();++face){tick();iterator->GetCellAtId(candidates.faces[face],count,ids);for(vtkIdType i=0;i<count;++i){tick();Edge edge;geometry.surface->GetPoint(ids[i],edge.a.data());geometry.surface->GetPoint(ids[(i+1)%count],edge.b.data());if(edge.b<edge.a)std::swap(edge.a,edge.b);edge.face=face;edge.order=std::size_t(i);records.push_back(edge);}}
    const auto key=[](const Edge& edge){return std::make_pair(edge.a,edge.b);};std::sort(records.begin(),records.end(),[&](const auto& a,const auto& b){tick();return key(a)<key(b);});
    const auto distance=[&](const RoiSparse::Point& point){long double value=0;for(int a=0;a<3;++a)value+=(static_cast<long double>(point[a])-origin[a])*result.normal[a];if(!std::isfinite(value))throw RoiError::InvalidGeometry;return value;};
    for(std::size_t first=0;first<records.size();){tick();auto& edge=records[first];const auto da=distance(edge.a),db=distance(edge.b);edge.aOn=da==0;edge.bOn=db==0;edge.crossing=(da<0 && db>0)||(da>0 && db<0);if(edge.crossing){const long double t=da/(da-db);for(int a=0;a<3;++a)edge.point[a]=double(static_cast<long double>(edge.a[a])+t*(static_cast<long double>(edge.b[a])-edge.a[a]));}
        std::size_t last=first+1;while(last<records.size() && key(records[last])==key(edge)){tick();records[last].point=edge.point;records[last].aOn=edge.aOn;records[last].bOn=edge.bOn;records[last].crossing=edge.crossing;++last;}first=last;
    }
    std::sort(records.begin(),records.end(),[&](const auto& a,const auto& b){tick();return std::make_pair(a.face,a.order)<std::make_pair(b.face,b.order);});
    const auto flat=[&](const RoiSparse::Point& point){const auto offset=RoiSparse::Sub(point,origin);return std::array<double,2>{RoiSparse::Dot(offset,result.u),RoiSparse::Dot(offset,result.v)};};
    for(std::size_t first=0;first<records.size();){tick();std::size_t last=first+1;while(last<records.size() && records[last].face==records[first].face){tick();++last;}bool coplanar=true;for(std::size_t i=first;i<last;++i){tick();coplanar=coplanar && records[i].aOn && records[i].bOn;}
        if(coplanar){++result.coplanarFaces;for(std::size_t i=first;i<last;++i){tick();const auto a=flat(records[i].a),b=flat(records[i].b);if(a!=b)result.segments.push_back({a,b});}}
        else{RoiSparse::Point a{},b{};bool have=false;
            // A clipped convex face crosses a plane in one segment. Keep the
            // two extreme points; tangent vertices never create a fake diagonal.
            const auto include=[&](const RoiSparse::Point& point){if(!have){a=b=point;have=true;return;}if(a==b){b=point;return;}const auto delta=RoiSparse::Sub(b,a);int axis=0;for(int k=1;k<3;++k)if(std::abs(delta[k])>std::abs(delta[axis]))axis=k;if(a[axis]>b[axis])std::swap(a,b);if(point[axis]<a[axis])a=point;else if(point[axis]>b[axis])b=point;};
            for(std::size_t i=first;i<last;++i){tick();const auto& edge=records[i];if(edge.aOn)include(edge.a);if(edge.bOn)include(edge.b);if(edge.crossing)include(edge.point);}
            if(have && a!=b)result.segments.push_back({flat(a),flat(b)});
        }first=last;
    }check();return result;
}
namespace {
// All dynamically growing working vectors share an admission lease, including
// old/new capacity during growth. The returned graph owns a separate lease.
struct ArrangementStorage final {
    BufferReservation buffers;std::size_t bytes=0,peakBytes=0;
    template<class T> void Reserve(std::vector<T>& values,std::size_t count){if(count<=values.capacity())return;const auto old=values.capacity();const auto request=Sum(bytes,Product(Product(count-old,sizeof(T)),3));buffers.Resize(request,0);peakBytes=std::max(peakBytes,request);values.reserve(count);bytes=Sum(bytes,Product(values.capacity()-old,sizeof(T)));buffers.Resize(bytes,0);}
    template<class T> void Push(std::vector<T>& values,const T& value){if(values.size()==values.capacity())Reserve(values,values.capacity()?Product(values.capacity(),2):16);values.push_back(value);}
};
using P2=std::array<double,2>;
struct ExactExpansion final {
    std::array<double,32> values{};std::size_t size=0;
    void Add(double value){double carry=value;std::size_t output=0;for(std::size_t i=0;i<size;++i){const auto sum=RoundedSum(carry,values[i]);if(sum.second!=0)values[output++]=sum.second;carry=sum.first;}if(carry!=0){if(output==values.size())throw RoiError::Unavailable;values[output++]=carry;}size=output;}
    int Sign()const{return size?(values[size-1]>0?1:-1):0;}
};
std::pair<double,double> ExactDifference(double a,double b){(void)I(a);(void)I(b);return RoundedSum(a,-b);}
int Orientation2(const P2& a,const P2& b,const P2& c){
    const auto x=ExactDifference(b[0],a[0]),y=ExactDifference(b[1],a[1]),u=ExactDifference(c[0],a[0]),v=ExactDifference(c[1],a[1]);ExactExpansion sum;
    const auto product=[&](double a,double b,bool negative){if(a==0 || b==0)return;if(std::ilogb(a)+std::ilogb(b)<-916)throw RoiError::Unavailable;const double value=a*b;if(!std::isfinite(value))throw RoiError::Unavailable;const double error=std::fma(a,b,-value);sum.Add(negative?-error:error);sum.Add(negative?-value:value);};
    for(double a:{x.first,x.second})for(double b:{v.first,v.second})product(a,b,false);for(double a:{y.first,y.second})for(double b:{u.first,u.second})product(a,b,true);return sum.Sign();
}
// Finite binary64 coordinates on a common dyadic scale require <=2098
// bits. Line A/B <=2099, C <=4197; intersection X/Y <=6297, W <=4199.
// Comparing X1*W2 therefore needs <=10496 bits. 352 base-2^32 limbs
// leave checked headroom. No GCD, floating tolerance or third-party package.
struct NodeInteger final {std::array<std::uint32_t,352> words{};std::size_t size=0;bool negative=false;};
struct DyadicCoordinate final {std::uint64_t mantissa=0;int exponent=0;bool negative=false;};
DyadicCoordinate DecodeCoordinate(double value){std::uint64_t bits;std::memcpy(&bits,&value,sizeof(bits));DyadicCoordinate result;result.negative=(bits>>63)!=0;const auto exponent=int((bits>>52)&2047);result.mantissa=bits&UINT64_C(0xfffffffffffff);result.exponent=exponent?exponent-1023-52:-1074;if(exponent)result.mantissa|=UINT64_C(1)<<52;if(!result.mantissa){result.negative=false;return result;}while(!(result.mantissa&1)){result.mantissa>>=1;++result.exponent;}return result;}
class NodeExactMath final {
public:
    int scale;const std::function<void()>& tick;
    void Normalize(NodeInteger& a)const{while(a.size && !a.words[a.size-1]){tick();--a.size;}if(!a.size)a.negative=false;}
    int Magnitude(const NodeInteger& a,const NodeInteger& b)const{if(a.size!=b.size)return a.size<b.size?-1:1;for(std::size_t i=a.size;i;--i){tick();if(a.words[i-1]!=b.words[i-1])return a.words[i-1]<b.words[i-1]?-1:1;}return 0;}
    int Compare(const NodeInteger& a,const NodeInteger& b)const{if(a.negative!=b.negative)return a.negative?-1:1;const auto order=Magnitude(a,b);return a.negative?-order:order;}
    NodeInteger Negate(NodeInteger a)const{if(a.size)a.negative=!a.negative;return a;}
    NodeInteger Add(const NodeInteger& a,const NodeInteger& b)const{
        NodeInteger out;if(a.negative==b.negative){out.size=std::max(a.size,b.size);out.negative=a.negative;std::uint64_t carry=0;for(std::size_t i=0;i<out.size;++i){tick();const std::uint64_t sum=(i<a.size?std::uint64_t(a.words[i]):0)+(i<b.size?std::uint64_t(b.words[i]):0)+carry;out.words[i]=std::uint32_t(sum);carry=sum>>32;}if(carry){if(out.size==out.words.size())throw RoiError::Unavailable;out.words[out.size++]=std::uint32_t(carry);}}
        else{const int order=Magnitude(a,b);if(!order)return out;const auto& high=order>0?a:b;const auto& low=order>0?b:a;out.size=high.size;out.negative=high.negative;std::uint64_t borrow=0;for(std::size_t i=0;i<out.size;++i){tick();const std::uint64_t x=high.words[i],y=(i<low.size?std::uint64_t(low.words[i]):0)+borrow;out.words[i]=std::uint32_t(x-y);borrow=x<y;}if(borrow)throw RoiError::Unavailable;}Normalize(out);return out;
    }
    NodeInteger Subtract(const NodeInteger& a,const NodeInteger& b)const{return Add(a,Negate(b));}
    NodeInteger Multiply(const NodeInteger& a,const NodeInteger& b)const{
        NodeInteger out;if(!a.size || !b.size)return out;if(a.size+b.size>out.words.size())throw RoiError::Unavailable;out.size=a.size+b.size;out.negative=a.negative!=b.negative;
        for(std::size_t i=0;i<a.size;++i){std::uint64_t carry=0;for(std::size_t j=0;j<b.size;++j){tick();const auto k=i+j;const std::uint64_t value=std::uint64_t(a.words[i])*b.words[j]+out.words[k]+carry;out.words[k]=std::uint32_t(value);carry=value>>32;}auto k=i+b.size;while(carry){tick();if(k>=out.words.size())throw RoiError::Unavailable;const std::uint64_t value=std::uint64_t(out.words[k])+carry;out.words[k++]=std::uint32_t(value);carry=value>>32;}}Normalize(out);return out;
    }
    NodeInteger Coordinate(double value)const{const auto d=DecodeCoordinate(value);NodeInteger out;if(!d.mantissa)return out;const int shift=d.exponent-scale;if(shift<0)throw RoiError::Unavailable;out.negative=d.negative;for(int bit=0;bit<53;++bit){tick();if(d.mantissa&(UINT64_C(1)<<bit)){const auto position=std::size_t(shift+bit);if(position/32>=out.words.size())throw RoiError::Unavailable;out.words[position/32]|=std::uint32_t(1u<<(position%32));out.size=std::max(out.size,position/32+1);}}return out;}
    struct Line {NodeInteger a,b,c;};struct Point {NodeInteger x,y,w;};
    Line MakeLine(const P2& p,const P2& q)const{const auto x=Coordinate(p[0]),y=Coordinate(p[1]),u=Coordinate(q[0]),v=Coordinate(q[1]);return {Subtract(y,v),Subtract(u,x),Subtract(Multiply(x,v),Multiply(u,y))};}
    Point Endpoint(const P2& p)const{Point out;out.x=Coordinate(p[0]);out.y=Coordinate(p[1]);out.w.words[0]=1;out.w.size=1;return out;}
    Point Intersection(const P2& a,const P2& b,const P2& c,const P2& d)const{const auto first=MakeLine(a,b),second=MakeLine(c,d);Point out{Subtract(Multiply(first.b,second.c),Multiply(first.c,second.b)),Subtract(Multiply(first.c,second.a),Multiply(first.a,second.c)),Subtract(Multiply(first.a,second.b),Multiply(first.b,second.a))};if(!out.w.size)throw RoiError::Unavailable;if(out.w.negative){out.x=Negate(out.x);out.y=Negate(out.y);out.w=Negate(out.w);}return out;}
    int Compare(const Point& a,const Point& b)const{const auto x=Compare(Multiply(a.x,b.w),Multiply(b.x,a.w));return x?x:Compare(Multiply(a.y,b.w),Multiply(b.y,a.w));}
};
}
PlaneArrangement NodePlaneSegments(const PlaneCut& cut,const std::function<void()>& checkpoint,const std::function<void(const char*)>& onStage){
    (void)NumericalMode();const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};const std::function<void()> count=tick;check();ArrangementStorage storage;const auto stage=[&](const char* name){if(onStage)onStage(name);check();};stage("input");
    struct Segment {P2 a,b;std::array<double,4> bounds;std::size_t first=0,last=0;};struct Split {std::size_t segment,point;};struct Node {std::array<double,4> bounds;std::size_t first=0,count=0,left=SIZE_MAX,right=SIZE_MAX;};struct PointRef {P2 display;std::size_t first=SIZE_MAX,second=SIZE_MAX;};
    std::vector<Segment> segments;std::vector<Split> splits;std::vector<Node> nodes;std::vector<PointRef> points;std::vector<std::size_t> order,pointOrder,canonical,displayOrder;int scale=INT_MAX;bool hasIntersection=false;
    storage.Reserve(segments,cut.segments.size());storage.Reserve(splits,Product(cut.segments.size(),2));storage.Reserve(points,Product(cut.segments.size(),2));
    for(const auto& input:cut.segments){tick();for(double v:input.first)(void)I(v);for(double v:input.second)(void)I(v);if(input.first==input.second)continue;Segment segment{input.first,input.second,{}};for(auto* p:{&segment.a,&segment.b})for(auto& value:*p){if(value==0)value=0;const auto d=DecodeCoordinate(value);if(d.mantissa)scale=std::min(scale,d.exponent);}if(segment.b<segment.a)std::swap(segment.a,segment.b);for(int k=0;k<2;++k){segment.bounds[k*2]=std::min(segment.a[k],segment.b[k]);segment.bounds[k*2+1]=std::max(segment.a[k],segment.b[k]);}segments.push_back(segment);}
    std::sort(segments.begin(),segments.end(),[&](const Segment& a,const Segment& b){tick();return a.a<b.a || (a.a==b.a && a.b<b.b);});
    for(std::size_t i=0;i<segments.size();++i){tick();auto& segment=segments[i];segment.first=points.size();points.push_back({segment.a});segment.last=points.size();points.push_back({segment.b});splits.push_back({i,segment.first});splits.push_back({i,segment.last});}
    stage("index");storage.Reserve(order,segments.size());for(std::size_t i=0;i<segments.size();++i){tick();order.push_back(i);}storage.Reserve(nodes,Product(segments.size(),2));
    const auto build=[&](const auto& self,std::size_t first,std::size_t number)->std::size_t{tick();const auto id=nodes.size();nodes.push_back({{INFINITY,-INFINITY,INFINITY,-INFINITY},first,number});for(std::size_t i=0;i<number;++i){tick();const auto& b=segments[order[first+i]].bounds;for(int k=0;k<2;++k){nodes[id].bounds[k*2]=std::min(nodes[id].bounds[k*2],b[k*2]);nodes[id].bounds[k*2+1]=std::max(nodes[id].bounds[k*2+1],b[k*2+1]);}}if(number>8){const auto bounds=nodes[id].bounds;const int axis=bounds[3]-bounds[2]>bounds[1]-bounds[0]?1:0;const auto middle=first+number/2;std::nth_element(order.begin()+first,order.begin()+middle,order.begin()+first+number,[&](std::size_t a,std::size_t b){tick();const auto& x=segments[a].bounds;const auto& y=segments[b].bounds;const double cx=x[axis*2]*.5+x[axis*2+1]*.5,cy=y[axis*2]*.5+y[axis*2+1]*.5;return cx<cy || (cx==cy && a<b);});nodes[id].left=self(self,first,number/2);nodes[id].right=self(self,middle,number-number/2);nodes[id].count=0;}return id;};if(!segments.empty())build(build,0,segments.size());
    const auto contains=[](const Segment& segment,const P2& point){return point[0]>=segment.bounds[0] && point[0]<=segment.bounds[1] && point[1]>=segment.bounds[2] && point[1]<=segment.bounds[3];};
    const auto append=[&](std::size_t id,std::size_t point){storage.Push(splits,Split{id,point});};PlaneArrangement result;
    const auto pair=[&](std::size_t i,std::size_t j){tick();++result.candidatePairs;const auto& a=segments[i];const auto& b=segments[j];const int ab0=Orientation2(a.a,a.b,b.a),ab1=Orientation2(a.a,a.b,b.b),ba0=Orientation2(b.a,b.b,a.a),ba1=Orientation2(b.a,b.b,a.b);
        if(ab0==0 && contains(a,b.a))append(i,b.first);if(ab1==0 && contains(a,b.b))append(i,b.last);if(ba0==0 && contains(b,a.a))append(j,a.first);if(ba1==0 && contains(b,a.b))append(j,a.last);
        if(ab0*ab1<0 && ba0*ba1<0){const auto d=RoiSparse::Sub2(a.b,a.a),e=RoiSparse::Sub2(b.b,b.a),offset=RoiSparse::Sub2(b.a,a.a);const double denominator=RoiSparse::Cross2(d,e),numerator=RoiSparse::Cross2(offset,e);if(denominator==0 || !std::isfinite(denominator) || !std::isfinite(numerator))throw RoiError::Unavailable;const double t=numerator/denominator;if(!(t>0 && t<1))throw RoiError::Unavailable;const P2 point{a.a[0]+t*d[0],a.a[1]+t*d[1]};for(double v:point)(void)I(v);const auto id=points.size();storage.Push(points,PointRef{point,i,j});append(i,id);append(j,id);hasIntersection=true;}
    };
    stage("pairs");for(std::size_t i=0;i<segments.size();++i){tick();std::array<std::size_t,sizeof(std::size_t)*8+1> stack{};std::size_t size=0;if(!nodes.empty())stack[size++]=0;while(size){tick();const auto& node=nodes[stack[--size]];bool overlaps=true;for(int k=0;k<2;++k)overlaps=overlaps && segments[i].bounds[k*2]<=node.bounds[k*2+1] && node.bounds[k*2]<=segments[i].bounds[k*2+1];if(!overlaps)continue;if(node.left==SIZE_MAX){for(std::size_t k=0;k<node.count;++k){tick();const auto j=order[node.first+k];if(j<=i)continue;bool hit=true;for(int a=0;a<2;++a)hit=hit && segments[i].bounds[a*2]<=segments[j].bounds[a*2+1] && segments[j].bounds[a*2]<=segments[i].bounds[a*2+1];if(hit)pair(i,j);}}else{if(size+2>stack.size())throw RoiError::Unavailable;stack[size++]=node.left;stack[size++]=node.right;}}}
    stage("vertices");BufferReservation exactScratch;if(hasIntersection)exactScratch.Resize(256*1024,0);NodeExactMath math{scale==INT_MAX?0:scale,count};
    const auto exact=[&](const PointRef& p){if(p.first==SIZE_MAX)return math.Endpoint(p.display);const auto& a=segments[p.first];const auto& b=segments[p.second];return math.Intersection(a.a,a.b,b.a,b.b);};
    const auto compare=[&](std::size_t i,std::size_t j){const auto& a=points[i];const auto& b=points[j];if(a.first==SIZE_MAX && b.first==SIZE_MAX)return a.display<b.display?-1:b.display<a.display?1:0;if(a.first!=SIZE_MAX && a.first==b.first && a.second==b.second)return 0;return math.Compare(exact(a),exact(b));};
    storage.Reserve(pointOrder,points.size());storage.Reserve(canonical,points.size());for(std::size_t i=0;i<points.size();++i){tick();pointOrder.push_back(i);canonical.push_back(SIZE_MAX);}std::sort(pointOrder.begin(),pointOrder.end(),[&](std::size_t a,std::size_t b){tick();const int order=compare(a,b);if(order)return order<0;const bool ae=points[a].first==SIZE_MAX,be=points[b].first==SIZE_MAX;if(ae!=be)return ae;return a<b;});
    result.buffers=std::make_shared<BufferReservation>();result.buffers->Resize(Product(Sum(Product(points.size(),sizeof(P2)),Product(splits.size(),sizeof(std::array<std::size_t,2>))),3),0);result.peakArrayBytes=Sum(exactScratch.GetCpu(),std::max(storage.peakBytes,Sum(storage.bytes,result.buffers->GetCpu())));result.vertices.reserve(points.size());result.edges.reserve(splits.size());
    std::size_t previous=SIZE_MAX;for(const auto id:pointOrder){tick();if(previous==SIZE_MAX || compare(previous,id)!=0){if(!result.vertices.empty() && result.vertices.back()==points[id].display)throw RoiError::Unavailable;result.vertices.push_back(points[id].display);previous=id;}canonical[id]=result.vertices.size()-1;}
    storage.Reserve(displayOrder,result.vertices.size());for(std::size_t i=0;i<result.vertices.size();++i){tick();displayOrder.push_back(i);}std::sort(displayOrder.begin(),displayOrder.end(),[&](std::size_t a,std::size_t b){tick();return result.vertices[a]<result.vertices[b] || (result.vertices[a]==result.vertices[b] && a<b);});for(std::size_t i=1;i<displayOrder.size();++i){tick();if(result.vertices[displayOrder[i-1]]==result.vertices[displayOrder[i]])throw RoiError::Unavailable;}result.peakArrayBytes=std::max(result.peakArrayBytes,Sum(exactScratch.GetCpu(),Sum(storage.peakBytes,result.buffers->GetCpu())));
    stage("atomic");for(auto& split:splits){tick();split.point=canonical.at(split.point);}std::sort(splits.begin(),splits.end(),[&](const Split& a,const Split& b){tick();return a.segment<b.segment || (a.segment==b.segment && a.point<b.point);});
    for(std::size_t i=1;i<splits.size();++i){tick();if(splits[i-1].segment!=splits[i].segment || splits[i-1].point==splits[i].point)continue;const auto a=splits[i-1].point,b=splits[i].point;const auto& segment=segments[splits[i].segment];const auto& p=result.vertices[a];const auto& q=result.vertices[b];const auto direction=RoiSparse::Sub2(segment.b,segment.a);const int axis=std::abs(direction[0])>=std::abs(direction[1])?0:1;if(!contains(segment,p) || !contains(segment,q) || !std::isfinite(direction[axis]) || (direction[axis]>0?!(p[axis]<q[axis]):!(p[axis]>q[axis])))throw RoiError::Unavailable;result.edges.push_back({a,b});}
    std::sort(result.edges.begin(),result.edges.end(),[&](const auto& a,const auto& b){tick();return a<b;});std::size_t unique=0;for(const auto& edge:result.edges){tick();if(!unique || edge!=result.edges[unique-1])result.edges[unique++]=edge;}result.edges.resize(unique);result.buffers->Resize(Sum(Product(result.vertices.capacity(),sizeof(P2)),Product(result.edges.capacity(),sizeof(std::array<std::size_t,2>))),0);result.workUnits=work;check();return result;
}
PlaneCap PreparePlaneCap(const Geometry& geometry,const PlaneCut& cut,const std::function<void()>& checkpoint,const std::function<void(const char*)>& onStage){
    if(!geometry.version || cut.geometryVersion!=geometry.version)throw RoiError::InvalidRequest;
    const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};const auto stage=[&](const char* name){if(onStage)onStage(name);check();};stage("noding");const auto graph=NodePlaneSegments(cut,checkpoint);ArrangementStorage storage;PlaneCap result;result.origin=cut.origin;result.normal=cut.normal;result.u=cut.u;result.v=cut.v;result.geometryVersion=geometry.version;result.atomicEdges=graph.edges.size();result.inputSegments=cut.segments.size();result.inputVertices=graph.vertices.size();result.peakArrayBytes=graph.peakArrayBytes;result.triangles=vtkSmartPointer<vtkPolyData>::New();result.buffers=std::make_shared<BufferReservation>();
    const auto finishEmpty=[&]{result.workUnits=Sum(work,graph.workUnits);result.peakArrayBytes=std::max(result.peakArrayBytes,Sum(graph.buffers->GetCpu(),storage.peakBytes));check();return result;};
    if(graph.edges.empty())return finishEmpty();
    const auto cross=[](const std::array<Interval,2>& a,const std::array<Interval,2>& b){return Subtract(ProductI(a[0],b[1]),ProductI(a[1],b[0]));};
    const auto delta=[](const P2& a,const P2& b){return std::array<Interval,2>{Subtract(I(a[0]),I(b[0])),Subtract(I(a[1]),I(b[1]))};};
    const auto absolute=[](Interval value){if(value.lo>=0)return value;if(value.hi<=0)return Neg(value);return Interval{0,std::max(-value.lo,value.hi)};};
    const auto source=[&](const P2& point){return RoiSparse::Add(cut.origin,RoiSparse::Add(RoiSparse::Scale(cut.u,point[0]),RoiSparse::Scale(cut.v,point[1])));};
    const auto contains=[&](const P2& point){tick();++result.memberTests;const auto p=source(point);return geometry.voxelSolid?geometry.voxelSolid->GetContains(p,checkpoint):GetSurfaceContains(geometry,p,checkpoint);};
    std::vector<std::array<std::size_t,2>> boundary;storage.Reserve(boundary,graph.edges.size());
    stage("classify");for(std::size_t edge=0;edge<graph.edges.size();++edge){tick();const auto ids=graph.edges[edge];const auto a=graph.vertices[ids[0]],b=graph.vertices[ids[1]];const P2 middle{a[0]*.5+b[0]*.5,a[1]*.5+b[1]*.5},direction=RoiSparse::Sub2(b,a);const double length=std::max(std::abs(direction[0]),std::abs(direction[1]));if(!(length>0) || !std::isfinite(length))throw RoiError::Unavailable;double clearance=length;
        // A conservative positive distance to every other *bounded* segment.
        // Supporting-line distance is used only when its box contains middle.
        // No epsilon displacement, nearest-component deletion or Query scan.
        for(std::size_t other=0;other<graph.edges.size();++other){tick();if(other==edge)continue;const auto c=graph.vertices[graph.edges[other][0]],d=graph.vertices[graph.edges[other][1]];double boxDistance=0;
            for(int axis=0;axis<2;++axis){const double low=std::min(c[axis],d[axis]),high=std::max(c[axis],d[axis]);if(middle[axis]<low)boxDistance=std::max(boxDistance,Subtract(I(low),I(middle[axis])).lo);else if(middle[axis]>high)boxDistance=std::max(boxDistance,Subtract(I(middle[axis]),I(high)).lo);}
            if(boxDistance>0){clearance=std::min(clearance,boxDistance);continue;}const auto e=delta(d,c);const auto determinant=absolute(cross(e,delta(middle,c)));const auto norm=Add(absolute(e[0]),absolute(e[1]));if(!(determinant.lo>0) || !(norm.hi>0))throw RoiError::Unavailable;const auto distance=DivideI({determinant.lo,determinant.lo},norm.hi);if(!(distance.lo>0))throw RoiError::Unavailable;clearance=std::min(clearance,distance.lo);
        }
        const double step=clearance*.125;if(!(step>0))throw RoiError::Unavailable;const P2 offset{direction[1]/length*step,-direction[0]/length*step},right{middle[0]+offset[0],middle[1]+offset[1]},left{middle[0]-offset[0],middle[1]-offset[1]};
        if(Orientation2(a,b,right)>=0 || Orientation2(a,b,left)<=0 || source(right)==source(middle) || source(left)==source(middle))throw RoiError::Unavailable;
        const bool r=contains(right),l=contains(left);if(r!=l)boundary.push_back(r?std::array<std::size_t,2>{ids[1],ids[0]}:ids);
    }
    result.boundaryEdges=boundary.size();if(boundary.empty())return finishEmpty();
    stage("stitch");std::vector<std::size_t> heads,next,incoming;std::vector<std::uint8_t> visited;storage.Reserve(heads,graph.vertices.size());storage.Reserve(incoming,graph.vertices.size());storage.Reserve(next,boundary.size());storage.Reserve(visited,boundary.size());
    for(std::size_t i=0;i<graph.vertices.size();++i){tick();heads.push_back(SIZE_MAX);incoming.push_back(0);}for(std::size_t i=0;i<boundary.size();++i){tick();next.push_back(heads[boundary[i][0]]);heads[boundary[i][0]]=i;++incoming[boundary[i][1]];visited.push_back(0);}
    for(std::size_t vertex=0;vertex<heads.size();++vertex){tick();std::size_t outgoing=0;for(auto edge=heads[vertex];edge!=SIZE_MAX;edge=next[edge]){tick();++outgoing;}if(outgoing!=incoming[vertex])throw RoiError::Unavailable;}
    // Stitch only certified boundary edges, retaining arbitrary-degree contact
    // vertices. This is an area cap, never a new interpretation of thin sheets.
    for(std::size_t seed=0;seed<boundary.size();++seed){tick();if(visited[seed])continue;++result.loops;auto edge=seed;std::size_t steps=0;Interval loopArea;const auto loopOrigin=graph.vertices[boundary[seed][0]];
        do{tick();if(visited[edge] || ++steps>boundary.size())throw RoiError::Unavailable;visited[edge]=1;const auto current=boundary[edge];loopArea=Add(loopArea,cross(delta(graph.vertices[current[0]],loopOrigin),delta(graph.vertices[current[1]],loopOrigin)));const auto d=RoiSparse::Sub2(graph.vertices[current[1]],graph.vertices[current[0]]);std::size_t chosen=SIZE_MAX;double best=-INFINITY;
            for(auto candidate=heads[current[1]];candidate!=SIZE_MAX;candidate=next[candidate]){tick();if(visited[candidate] && candidate!=seed)continue;const auto e=RoiSparse::Sub2(graph.vertices[boundary[candidate][1]],graph.vertices[current[1]]);const double angle=std::atan2(RoiSparse::Cross2(d,e),d[0]*e[0]+d[1]*e[1]);if(angle>best || (angle==best && candidate<chosen)){best=angle;chosen=candidate;}}if(chosen==SIZE_MAX)throw RoiError::Unavailable;edge=chosen;
        }while(edge!=seed);if(steps<3)throw RoiError::Unavailable;const int orientation=Sign(loopArea);result.positiveLoops+=orientation==1;result.negativeLoops+=orientation==-1;result.unknownLoopOrientations+=orientation==0 || orientation==2;
    }
    stage("fill");std::vector<double> positions;storage.Reserve(positions,Product(boundary.size(),2));for(const auto& edge:boundary){tick();positions.push_back(graph.vertices[edge[0]][0]);positions.push_back(graph.vertices[edge[1]][0]);}std::sort(positions.begin(),positions.end(),[&](double a,double b){tick();return a<b;});std::size_t unique=0;for(double x:positions){tick();if(!unique || x!=positions[unique-1])positions[unique++]=x;}positions.resize(unique);result.slabs=unique?unique-1:0;
    struct Crossing {std::size_t edge;double y,left,right;};std::vector<Crossing> crossings;storage.Reserve(crossings,boundary.size());std::vector<double> leftEvents,rightEvents;storage.Reserve(leftEvents,Product(boundary.size(),2));storage.Reserve(rightEvents,Product(boundary.size(),2));
    const auto sortEvents=[&](std::vector<double>& events){std::sort(events.begin(),events.end(),[&](double a,double b){tick();return a<b;});std::size_t size=0;for(double y:events){tick();if(!size || y!=events[size-1])events[size++]=y;}events.resize(size);};
    vtkNew<vtkPoints> points;points->SetDataTypeToDouble();vtkNew<vtkCellArray> polygons;result.triangles->SetPoints(points);result.triangles->SetPolys(polygons);
    const auto emit=[&](P2 a,P2 b,P2 c){tick();const int sign=Orientation2(a,b,c);if(!sign)return;if(sign<0)std::swap(b,c);if(points->GetNumberOfPoints()>std::numeric_limits<vtkIdType>::max()-3)throw RoiError::TooLarge;
        const auto pointCount=Sum(std::size_t(points->GetNumberOfPoints()),3),triangleCount=Sum(std::size_t(polygons->GetNumberOfCells()),1);const auto dataBytes=Sum(Product(pointCount,3*sizeof(double)),Product(Sum(Product(triangleCount,4),1),sizeof(vtkIdType)));result.buffers->Resize(Sum(Product(dataBytes,3),4096),0);result.peakArrayBytes=std::max(result.peakArrayBytes,Sum(graph.buffers->GetCpu(),Sum(storage.peakBytes,result.buffers->GetCpu())));const vtkIdType ids[]{points->InsertNextPoint(a[0],a[1],0),points->InsertNextPoint(b[0],b[1],0),points->InsertNextPoint(c[0],c[1],0)};polygons->InsertNextCell(3,ids);
    };
    // All topology-changing X coordinates occur at noded vertices. Within an
    // open slab, certified boundary segments have fixed vertical order. Fill
    // only member-certified finite bands, preserving holes and touching islands
    // without a polygon-hole bridge or a guessed triangulator orientation.
    for(std::size_t slab=1;slab<positions.size();++slab){tick();const double left=positions[slab-1],right=positions[slab],middle=left*.5+right*.5;if(!(middle>left && middle<right))throw RoiError::Unavailable;crossings.clear();leftEvents.clear();rightEvents.clear();
        for(std::size_t edge=0;edge<boundary.size();++edge){tick();const auto a=graph.vertices[boundary[edge][0]],b=graph.vertices[boundary[edge][1]];const auto height=[&](double x){if(x==a[0])return a[1];if(x==b[0])return b[1];const double t=(x-a[0])/(b[0]-a[0]),y=a[1]+t*(b[1]-a[1]);if(!std::isfinite(t) || !std::isfinite(y) || !(t>0 && t<1))throw RoiError::Unavailable;return y;};
            const auto side=[&](double x,std::vector<double>& events){if(a[0]==b[0]){if(x==a[0]){events.push_back(a[1]);events.push_back(b[1]);}}else if(x>=std::min(a[0],b[0]) && x<=std::max(a[0],b[0]))events.push_back(height(x));};side(left,leftEvents);side(right,rightEvents);
            if(!(middle>std::min(a[0],b[0]) && middle<std::max(a[0],b[0])))continue;if(left<std::min(a[0],b[0]) || right>std::max(a[0],b[0]))throw RoiError::Unavailable;crossings.push_back({edge,height(middle),height(left),height(right)});
        }
        sortEvents(leftEvents);sortEvents(rightEvents);std::sort(crossings.begin(),crossings.end(),[&](const Crossing& a,const Crossing& b){tick();return a.y<b.y || (a.y==b.y && a.edge<b.edge);});if(crossings.size()%2)throw RoiError::Unavailable;
        for(std::size_t band=1;band<crossings.size();++band){tick();++result.bandCandidates;const auto& low=crossings[band-1];const auto& high=crossings[band];if(!(low.y<high.y) || low.left>high.left || low.right>high.right)throw RoiError::Unavailable;const double y=low.y*.5+high.y*.5;if(!(y>low.y && y<high.y))throw RoiError::Unavailable;if(!contains({middle,y}))continue;++result.selectedBands;
            // Common side events on both adjacent slabs prevent T-junctions
            // when a hole/island starts or ends at this X coordinate. A fan
            // from the certified band interior preserves every collinear side
            // subdivision; no side is removed for triangulation convenience.
            const P2 centre{middle,y},a{left,low.left},b{right,low.right},c{right,high.right},d{left,high.left};P2 previous=a;const auto connect=[&](const P2& next){emit(centre,previous,next);previous=next;};connect(b);
            for(auto event=std::upper_bound(rightEvents.begin(),rightEvents.end(),low.right);event!=rightEvents.end() && *event<high.right;++event){tick();connect({right,*event});}connect(c);connect(d);
            auto event=std::lower_bound(leftEvents.begin(),leftEvents.end(),high.left);while(event!=leftEvents.begin()){--event;tick();if(*event<=low.left)break;connect({left,*event});}connect(a);
        }
    }
    if(!polygons->GetNumberOfCells())throw RoiError::Unavailable;stage("validate");vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(polygons->NewIterator());for(iterator->GoToFirstCell();!iterator->IsDoneWithTraversal();iterator->GoToNextCell()){tick();vtkIdType count=0;const vtkIdType* ids=nullptr;iterator->GetCurrentCell(count,ids);if(count!=3)throw RoiError::Unavailable;P2 middle{};for(int i=0;i<3;++i){double p[3];points->GetPoint(ids[i],p);middle[0]+=p[0]/3;middle[1]+=p[1]/3;}if(!contains(middle))throw RoiError::Unavailable;}
    result.outputTriangles=std::size_t(polygons->GetNumberOfCells());result.workUnits=Sum(work,graph.workUnits);result.buffers->Resize(Product(std::size_t(result.triangles->GetActualMemorySize()),1024),0);check();return result;
}
namespace {
using ClipPlanes=std::array<std::array<double,4>,6>;
ClipPlanes SourceClipPlanes(const RoiSparse::Matrix& matrix){ClipPlanes planes;for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side)for(int k=0;k<4;++k){const double value=matrix[12+k]+(side?-matrix[axis*4+k]:matrix[axis*4+k]);(void)I(value);planes[axis*2+side][k]=value;}return planes;}
Interval PlaneBounds(const std::array<double,4>& plane,const std::array<double,6>& bounds){Interval value=I(plane[3]);for(int axis=0;axis<3;++axis)value=Add(value,ProductI(I(plane[axis]),{bounds[axis*2],bounds[axis*2+1]}));return value;}
}
DepthClipPlan GetDepthClipPlan(const Geometry& geometry,const RoiSparse::Matrix& matrix){
    (void)NumericalMode();DepthClipPlan result;if(geometry.isEmpty){result.entityEmpty=true;return result;}if(!geometry.surfaceIndex || geometry.surfaceIndex->nodes.empty())throw RoiError::Unavailable;const auto& bounds=geometry.surfaceIndex->nodes[0].bounds;const auto planes=SourceClipPlanes(matrix);
    for(const auto& plane:planes)if(PlaneBounds(plane,bounds).hi<0){result.outside=true;return result;}
    for(int depth=0;depth<2;++depth){const auto& plane=planes[4+depth];if(PlaneBounds(plane,bounds).lo>0)continue;const double maximum=std::max({std::abs(plane[0]),std::abs(plane[1]),std::abs(plane[2])});if(!(maximum>0))throw RoiError::InvalidGeometry;RoiSparse::Point n{plane[0]/maximum,plane[1]/maximum,plane[2]/maximum};const double length=std::hypot(n[0],n[1],n[2]);for(auto& value:n)value/=length;
        RoiSparse::Point origin;for(int axis=0;axis<3;++axis)origin[axis]=bounds[axis*2]*.5+bounds[axis*2+1]*.5;int pivot=0;for(int axis=1;axis<3;++axis)if(std::abs(plane[axis])>std::abs(plane[pivot]))pivot=axis;double constant=plane[3];for(int axis=0;axis<3;++axis)if(axis!=pivot)constant=std::fma(plane[axis],origin[axis],constant);origin[pivot]=-constant/plane[pivot];for(double value:origin)if(!std::isfinite(value))throw RoiError::Unavailable;result.origins[depth]=origin;result.normals[depth]=n;result.needed[depth]=true;
    }return result;
}
bool GetFrustumExcluded(const Geometry& geometry,const RoiSparse::Matrix& matrix,const std::array<std::shared_ptr<const PlaneCap>,2>& caps,const std::function<void()>& checkpoint){
    (void)NumericalMode();const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};check();if(geometry.isEmpty)return true;if(!geometry.surfaceIndex || geometry.surfaceIndex->nodes.empty())throw RoiError::Unavailable;const auto planes=SourceClipPlanes(matrix);
    const auto excluded=[&](const auto& bounds,int omitted){for(int plane=0;plane<6;++plane){tick();if(plane!=omitted && PlaneBounds(planes[plane],bounds).hi<0)return true;}return false;};
    const auto& index=*geometry.surfaceIndex;std::array<std::size_t,sizeof(std::size_t)*8+1> stack{};std::size_t size=0;stack[size++]=0;
    while(size){tick();const auto& node=index.nodes.at(stack[--size]);if(excluded(node.bounds,-1))continue;if(node.GetIsLeaf()){for(std::size_t i=0;i<node.count;++i){tick();if(!excluded(index.faces.at(node.first+i).bounds,-1))return false;}}else{if(size+2>stack.size())throw RoiError::Unavailable;stack[size++]=node.left;stack[size++]=node.right;}}
    for(int depth=0;depth<2;++depth){const auto& cap=caps[depth];if(!cap || !cap->triangles)continue;vtkSmartPointer<vtkCellArrayIterator> cells;cells.TakeReference(cap->triangles->GetPolys()->NewIterator());for(cells->GoToFirstCell();!cells->IsDoneWithTraversal();cells->GoToNextCell()){tick();vtkIdType count;const vtkIdType* ids;cells->GetCurrentCell(count,ids);std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};for(vtkIdType i=0;i<count;++i){tick();double p[3];cap->triangles->GetPoint(ids[i],p);const auto source=RoiSparse::Add(cap->origin,RoiSparse::Add(RoiSparse::Scale(cap->u,p[0]),RoiSparse::Scale(cap->v,p[1])));for(int axis=0;axis<3;++axis){bounds[axis*2]=std::min(bounds[axis*2],source[axis]);bounds[axis*2+1]=std::max(bounds[axis*2+1],source[axis]);}}if(!excluded(bounds,4+depth))return false;}}
    check();return true;
}
class GeometryBuilder::Impl final {
public:
    std::shared_ptr<Geometry> result=std::make_shared<Geometry>();
    vtkSmartPointer<vtkPoints> points=vtkSmartPointer<vtkPoints>::New();
    vtkSmartPointer<vtkCellArray> cells=vtkSmartPointer<vtkCellArray>::New();
    std::function<void()> checkpoint;std::size_t work=0;std::shared_ptr<VoxelSolid> voxelSolid;std::vector<std::uint8_t> sheetFaces;BufferReservation sheetBuffers;
    void PushSheet(bool sheet){if(sheetFaces.size()==sheetFaces.capacity()){const auto old=sheetFaces.capacity(),next=old?Product(old,2):16;sheetBuffers.Resize(Sum(old,Product(next-old,3)),0);sheetFaces.reserve(next);sheetBuffers.Resize(sheetFaces.capacity(),0);}sheetFaces.push_back(sheet?1:0);}
    void Tick(){if(checkpoint && (++work&4095)==0)checkpoint();}
    void Reserve(std::size_t vertices){
        const auto data=Sum(Product(Sum(std::size_t(points->GetNumberOfPoints()),vertices),3*sizeof(double)),Product(Sum(std::size_t(cells->GetNumberOfConnectivityIds()),Sum(vertices,std::size_t(cells->GetNumberOfCells())+2)),sizeof(vtkIdType)));
        // VTK arrays grow geometrically. Reserve an explicit threefold capacity
        // before insertion; retain the allocated capacity reported at publish.
        result->buffers->Resize(Sum(Product(data,3),4096),0);
    }
};
GeometryBuilder::GeometryBuilder(const RoiReadSnapshot& read,const DataSnapshot& source,std::shared_ptr<const void> readers,std::function<void()> checkpoint):m_impl(std::make_unique<Impl>()){
    m_impl->result->read=read;m_impl->result->source=source;m_impl->result->readers=std::move(readers);m_impl->result->buffers=std::make_shared<BufferReservation>();m_impl->checkpoint=std::move(checkpoint);m_impl->points->SetDataTypeToDouble();
}
GeometryBuilder::~GeometryBuilder()=default;
void GeometryBuilder::AddFace(const std::vector<RoiSparse::Point>& points,bool sheet){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;if(points.size()<3)return;
    bool area=false;for(std::size_t i=2;i<points.size();++i){s.Tick();const auto n=RoiSparse::Cross(RoiSparse::Sub(points[1],points[0]),RoiSparse::Sub(points[i],points[0]));area|=n[0]!=0 || n[1]!=0 || n[2]!=0;}if(!area)return;
    if(points.size()>std::size_t(std::numeric_limits<vtkIdType>::max())-std::size_t(s.points->GetNumberOfPoints()))throw RoiError::TooLarge;
    s.Reserve(points.size());
    std::vector<vtkIdType> ids;ids.reserve(points.size());for(const auto& p:points){s.Tick();if(!std::all_of(p.begin(),p.end(),[](double x){return std::isfinite(x);}))throw RoiError::InvalidGeometry;ids.push_back(s.points->InsertNextPoint(p.data()));}s.cells->InsertNextCell(vtkIdType(ids.size()),ids.data());s.PushSheet(sheet);
}
void GeometryBuilder::AddQuad(const std::array<RoiSparse::Point,4>& points,bool sheet){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;s.Tick();const auto normal=RoiSparse::Cross(RoiSparse::Sub(points[1],points[0]),RoiSparse::Sub(points[3],points[0]));if(normal[0]==0 && normal[1]==0 && normal[2]==0)return;
    if(s.points->GetNumberOfPoints()>std::numeric_limits<vtkIdType>::max()-4)throw RoiError::TooLarge;s.Reserve(4);vtkIdType ids[4];for(int k=0;k<4;++k)ids[k]=s.points->InsertNextPoint(points[k].data());s.cells->InsertNextCell(4,ids);s.PushSheet(sheet);
}
void GeometryBuilder::AddSurface(vtkPolyData* surface){
    if(!surface)return;auto* faces=surface->GetPolys();vtkIdType count=0;const vtkIdType* ids=nullptr;faces->InitTraversal();
    while(faces->GetNextCell(count,ids)){m_impl->Tick();std::vector<RoiSparse::Point> polygon;polygon.reserve(std::size_t(count));for(vtkIdType i=0;i<count;++i){m_impl->Tick();RoiSparse::Point point;surface->GetPoint(ids[i],point.data());polygon.push_back(point);}AddFace(polygon);}
}
void GeometryBuilder::BeginVoxelSolid(const GridGeometry3D& grid,const std::array<int,6>& extent){
    auto& s=*m_impl;if(!s.result || s.voxelSolid)throw RoiError::InvalidRequest;if(s.checkpoint)s.checkpoint();auto solid=std::make_shared<VoxelSolid>();solid->grid=grid;solid->extent=extent;solid->floatingMode=NumericalMode();
    for(int a=0;a<3;++a)if(extent[a*2]<grid.extent[a*2] || extent[a*2+1]>grid.extent[a*2+1] || extent[a*2]>extent[a*2+1])throw RoiError::InvalidGeometry;
    auto indexToSource=roiIdentityMatrix;for(int r=0;r<3;++r){indexToSource[r*4+3]=grid.origin[r];for(int a=0;a<3;++a)indexToSource[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];}solid->axisAligned=true;for(int r=0;r<3;++r){int axis=-1;for(int a=0;a<3;++a)if(indexToSource[r*4+a]!=0){if(axis>=0)solid->axisAligned=false;axis=a;}if(axis<0 || (axis>=0 && solid->worldAxisForIndex[axis]>=0))solid->axisAligned=false;if(axis>=0)solid->worldAxisForIndex[axis]=r;}if(!solid->axisAligned)solid->sourceToIndex=RoiSparse::Inverse(indexToSource);
    const auto rows=Product(std::size_t(std::int64_t(extent[3])-extent[2]+1),std::size_t(std::int64_t(extent[5])-extent[4]+1));solid->buffers=std::make_shared<BufferReservation>();solid->buffers->Resize(Product(rows,sizeof(std::vector<VoxelSolid::Run>)),0);solid->rows.reserve(rows);
    while(solid->rows.size()<rows){if(s.checkpoint)s.checkpoint();solid->rows.resize(std::min(rows,solid->rows.size()+4096));}
    solid->cpuBytes=Product(solid->rows.capacity(),sizeof(std::vector<VoxelSolid::Run>));solid->buffers->Resize(solid->cpuBytes,0);s.voxelSolid=std::move(solid);
}
void GeometryBuilder::AddSelectedVoxel(const std::array<int,3>& index){
    auto& s=*m_impl;if(!s.result || !s.voxelSolid)throw RoiError::InvalidRequest;s.Tick();auto& solid=*s.voxelSolid;for(int a=0;a<3;++a)if(index[a]<solid.extent[a*2] || index[a]>solid.extent[a*2+1])throw RoiError::InvalidGeometry;
    const auto height=std::size_t(std::int64_t(solid.extent[3])-solid.extent[2]+1),row=std::size_t(std::int64_t(index[2])-solid.extent[4])*height+std::size_t(std::int64_t(index[1])-solid.extent[2]);auto& runs=solid.rows[row];
    if(!runs.empty()){if(index[0]<runs.back().first)throw RoiError::InvalidGeometry;if(index[0]<=runs.back().last)return;if(std::int64_t(runs.back().last)+1==index[0]){runs.back().last=index[0];return;}}
    if(runs.size()==runs.capacity()){const auto old=runs.capacity(),next=old?Product(old,2):1,bytes=Product(next-old,sizeof(VoxelSolid::Run));solid.buffers->Resize(Sum(solid.cpuBytes,Product(bytes,3)),0);runs.reserve(next);solid.runBytes=Sum(solid.runBytes,Product(runs.capacity()-old,sizeof(VoxelSolid::Run)));solid.cpuBytes=Sum(Product(solid.rows.capacity(),sizeof(std::vector<VoxelSolid::Run>)),solid.runBytes);solid.buffers->Resize(solid.cpuBytes,0);}
    runs.push_back({index[0],index[0]});
}
void GeometryBuilder::AddSelectedRun(int x0,int x1,int y,int z){
    auto& s=*m_impl;if(!s.result || !s.voxelSolid)throw RoiError::InvalidRequest;s.Tick();
    if(x1<x0)return;auto& solid=*s.voxelSolid;
    const std::array<int,3> first{x0,y,z},last{x1,y,z};
    for(int a=0;a<3;++a){if(first[a]<solid.extent[a*2] || first[a]>solid.extent[a*2+1])throw RoiError::InvalidGeometry;if(last[a]<solid.extent[a*2] || last[a]>solid.extent[a*2+1])throw RoiError::InvalidGeometry;}
    const auto height=std::size_t(std::int64_t(solid.extent[3])-solid.extent[2]+1),row=std::size_t(std::int64_t(z)-solid.extent[4])*height+std::size_t(std::int64_t(y)-solid.extent[2]);auto& runs=solid.rows[row];
    if(!runs.empty()){if(x0<runs.back().first)throw RoiError::InvalidGeometry;
        if(x0<=runs.back().last){if(x1>runs.back().last)runs.back().last=x1;return;}
        if(std::int64_t(runs.back().last)+1==x0){runs.back().last=x1;return;}}
    if(runs.size()==runs.capacity()){const auto old=runs.capacity(),next=old?Product(old,2):1,bytes=Product(next-old,sizeof(VoxelSolid::Run));solid.buffers->Resize(Sum(solid.cpuBytes,Product(bytes,3)),0);runs.reserve(next);solid.runBytes=Sum(solid.runBytes,Product(runs.capacity()-old,sizeof(VoxelSolid::Run)));solid.cpuBytes=Sum(Product(solid.rows.capacity(),sizeof(std::vector<VoxelSolid::Run>)),solid.runBytes);solid.buffers->Resize(solid.cpuBytes,0);}
    runs.push_back({x0,x1});
}
GeometrySnapshot GeometryBuilder::Finish(bool empty,bool sheet){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;if(s.checkpoint)s.checkpoint();
    s.result->surface=vtkSmartPointer<vtkPolyData>::New();s.result->surface->SetPoints(s.points);s.result->surface->SetPolys(s.cells);s.result->isEmpty=empty;bool forceSheet=sheet;if(s.voxelSolid){if(NumericalMode()!=s.voxelSolid->floatingMode)throw RoiError::Unavailable;s.result->voxelSolid=s.voxelSolid;for(int a=0;a<3;++a)forceSheet=forceSheet || s.voxelSolid->grid.extent[a*2]==s.voxelSolid->grid.extent[a*2+1];}
    std::size_t solidFaces=0;for(auto& kind:s.sheetFaces){s.Tick();if(forceSheet)kind=1;s.result->hasSheets=s.result->hasSheets || kind!=0;solidFaces+=kind==0;}s.result->isSheet=forceSheet || (s.result->hasSheets && solidFaces==0);
    s.result->cpuBytes=Sum(Product(std::size_t(s.points->GetData()->GetSize()),sizeof(double)),Sum(Product(std::size_t(s.cells->GetConnectivityArray()->GetSize()),sizeof(vtkIdType)),Product(std::size_t(s.cells->GetOffsetsArray()->GetSize()),sizeof(vtkIdType))));
    s.result->buffers->Resize(std::max(s.result->cpuBytes,Product(std::size_t(s.result->surface->GetActualMemorySize()),1024)),0);
    s.result->surfaceIndex=BuildSurfaceIndex(s.result->surface,s.checkpoint,&s.sheetFaces);std::vector<std::uint8_t>().swap(s.sheetFaces);s.sheetBuffers.Resize(0,0);s.result->cpuBytes=Sum(s.result->cpuBytes,s.result->surfaceIndex->cpuBytes);if(s.voxelSolid)s.result->cpuBytes=Sum(s.result->cpuBytes,s.voxelSolid->cpuBytes);
    s.result->version=NextVersion();s.points=nullptr;s.cells=nullptr;s.voxelSolid.reset();return std::move(s.result);
}
TriangulatedSurface TriangulateStoredSurface(vtkPolyData* input,const std::function<void()>& checkpoint,TriangulationStats* stats,std::size_t retainedInputBytes){
    if(stats)*stats={};if(!input || !input->GetPoints() || !input->GetPolys())throw RoiError::InvalidGeometry;const auto check=[&]{if(checkpoint)checkpoint();};check();std::size_t work=0,triangles=0,maximumFace=0;
    vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(input->GetPolys()->NewIterator());
    for(iterator->GoToFirstCell();!iterator->IsDoneWithTraversal();iterator->GoToNextCell()){if((++work&4095)==0)check();vtkIdType count=0;const vtkIdType* ids=nullptr;iterator->GetCurrentCell(count,ids);if(count<0)throw RoiError::InvalidGeometry;maximumFace=std::max(maximumFace,std::size_t(count));if(count>=3)triangles=Sum(triangles,std::size_t(count-2));}
    if(triangles>std::size_t(std::numeric_limits<vtkIdType>::max())/3)throw RoiError::TooLarge;
    const auto pointBytes=Product(std::size_t(input->GetNumberOfPoints()),3*sizeof(double));
    const auto outputBytes=Sum(pointBytes,Product(Sum(Product(triangles,3),Sum(triangles,1)),sizeof(vtkIdType)));
    const auto inputBytes=Product(std::size_t(input->GetActualMemorySize()),1024);
    // Numeric polygon triangulation arrays (up to n-2 triangles), existing
    // input and output coexist. Threefold array growth plus face ID/point work
    // is accounted before constructing/updating the filter. Native VTK object,
    // allocator and undocumented scratch allocations are outside this ledger.
    const auto faceWork=Product(maximumFace,Sum(6*sizeof(vtkIdType),3*sizeof(double)));
    const auto requested=Sum(retainedInputBytes,Sum(inputBytes,Sum(Product(outputBytes,3),Sum(faceWork,4096))));
    if(stats)stats->requestedBytes=requested;TriangulatedSurface result;result.buffers=std::make_shared<BufferReservation>();result.buffers->Resize(requested,0);
    // Strip attributes: GeometryBuilder already consumes only positions/cells.
    // This keeps copied tuple storage from escaping the numeric array bound.
    vtkNew<vtkPolyData> geometry;geometry->SetPoints(input->GetPoints());geometry->SetPolys(input->GetPolys());vtkNew<vtkTriangleFilter> filter;filter->SetInputData(geometry);filter->PassVertsOff();filter->PassLinesOff();if(stats)stats->started=true;RoiSparse::UpdateGeometry(filter,checkpoint);
    result.surface=vtkSmartPointer<vtkPolyData>::New();result.surface->ShallowCopy(filter->GetOutput());
    if(std::size_t(result.surface->GetNumberOfPolys())>triangles)throw RoiError::Unavailable;
    // Native storage can exceed an estimate; account the observed known data
    // instead of refusing a valid result because it crossed a memory budget.
    result.buffers->Resize(std::max(requested,Sum(retainedInputBytes,Sum(inputBytes,Product(std::size_t(result.surface->GetActualMemorySize()),1024)))),0);
    check();return result;
}
GeometrySnapshot BuildContourGeometry(const RoiPrimitive& primitive,const RoiSparse::Domain& domain,const RoiReadSnapshot& read,const DataSnapshot& source,std::shared_ptr<const void> readers,const std::function<void()>& checkpoint,const RoiSparse::ContourBoundary* prepared){
    const auto created=prepared?RoiSparse::ContourBoundary{}:RoiSparse::BuildContourBoundary(primitive,checkpoint);const auto& boundary=prepared?*prepared:created;RoiPrimitive normalized;normalized.shape=primitive.shape;normalized.localToSource=primitive.localToSource;normalized.depth=primitive.depth;normalized.sourceToView=primitive.sourceToView;normalized.viewToClip=primitive.viewToClip;
    std::size_t copied=0;for(const auto& loop:boundary.loops){if(checkpoint)checkpoint();normalized.contours.emplace_back();for(const auto& p:loop){if((++copied&4095)==0 && checkpoint)checkpoint();normalized.contours.back().push_back(p);}}
    GeometryBuilder builder(read,source,std::move(readers),checkpoint);
    if(!boundary.loops.empty()){
        // Existing continuous source generation: two depth layers, <=8V
        // triangles including both caps/hole bridges and side splits, plus
        // flat contour/line arrays. Admit these known numeric arrays before
        // Surface creates them; this is not a bound on VTK's native internals.
        BufferReservation sourceWork;const auto sourceArrays=Sum(Product(copied,2*3*sizeof(double)),Sum(Product(Product(copied,8),4*sizeof(vtkIdType)),Product(copied,3*sizeof(double)+3*sizeof(vtkIdType))));sourceWork.Resize(Sum(Product(sourceArrays,3),4096),0);
        auto surface=RoiSparse::Surface(normalized,checkpoint,true);vtkNew<vtkPlaneCollection> planes;
        for(const auto& p:RoiSparse::ClippingPlanes(normalized,domain,false)){if(checkpoint)checkpoint();vtkNew<vtkPlane> plane;plane->SetOrigin(p.first.data());plane->SetNormal(p.second.data());planes->AddItem(plane);}
        vtkNew<vtkClipClosedSurface> clip;clip->SetInputData(surface);clip->SetClippingPlanes(planes);clip->GenerateFacesOn();clip->GenerateOutlineOff();clip->SetTolerance(1e-9);RoiSparse::UpdateGeometry(clip,checkpoint);const auto triangles=TriangulateStoredSurface(clip->GetOutput(),checkpoint,nullptr,Product(std::size_t(surface->GetActualMemorySize()),1024));builder.AddSurface(triangles.surface);
    }
    for(const auto& sheet:boundary.sheets){if(checkpoint)checkpoint();std::vector<RoiSparse::Point> polygon{RoiSparse::ContourPoint(primitive,sheet.first,primitive.depth[0]),RoiSparse::ContourPoint(primitive,sheet.second,primitive.depth[0]),RoiSparse::ContourPoint(primitive,sheet.second,primitive.depth[1]),RoiSparse::ContourPoint(primitive,sheet.first,primitive.depth[1])};
        for(const auto& plane:RoiSparse::ClippingPlanes(primitive,domain,false)){std::vector<RoiSparse::Point> next;for(std::size_t i=0;i<polygon.size();++i){const auto a=polygon[i],b=polygon[(i+1)%polygon.size()];const double da=RoiSparse::Dot(plane.second,RoiSparse::Sub(a,plane.first)),db=RoiSparse::Dot(plane.second,RoiSparse::Sub(b,plane.first));if(da>=0)next.push_back(a);if((da<0 && db>0)||(da>0 && db<0))next.push_back(RoiSparse::Add(a,RoiSparse::Scale(RoiSparse::Sub(b,a),da/(da-db))));}polygon=std::move(next);if(polygon.empty())break;}
        if(polygon.size()>=3){vtkNew<vtkPoints> points;points->SetDataTypeToDouble();vtkNew<vtkCellArray> cells;std::vector<vtkIdType> ids;for(const auto& point:polygon){if(checkpoint)checkpoint();ids.push_back(points->InsertNextPoint(point.data()));}cells->InsertNextCell(vtkIdType(ids.size()),ids.data());vtkNew<vtkPolyData> patch;patch->SetPoints(points);patch->SetPolys(cells);const auto triangles=TriangulateStoredSurface(patch,checkpoint);vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(triangles.surface->GetPolys()->NewIterator());for(iterator->GoToFirstCell();!iterator->IsDoneWithTraversal();iterator->GoToNextCell()){if(checkpoint)checkpoint();vtkIdType count=0;const vtkIdType* connectivity=nullptr;iterator->GetCurrentCell(count,connectivity);std::vector<RoiSparse::Point> face;for(vtkIdType i=0;i<count;++i){RoiSparse::Point point;triangles.surface->GetPoint(connectivity[i],point.data());face.push_back(point);}builder.AddFace(face,true);}}

    }
    return builder.Finish(false);
}
namespace {
// 显示样本预算：整卷级 ROI 用自适应步长把等值面构建限制在可交互规模；
// 精确体素真值仍只来自 RoiRead/VoxelSolid，绝不回写。
constexpr std::uint64_t displaySampleBudget=2000000;

vtkSmartPointer<vtkPolyData> NormalizeDisplaySurface(vtkPolyData* input,const std::function<void()>& checkpoint)
{
    if(!input || !input->GetPoints() || !input->GetPolys() || input->GetNumberOfPolys()==0)return {};
    vtkNew<vtkPolyDataNormals> normals;
    normals->SetInputData(input);
    normals->SplittingOff();
    normals->ConsistencyOn();
    normals->AutoOrientNormalsOn();
    normals->ComputePointNormalsOn();
    normals->ComputeCellNormalsOff();
    normals->SetFeatureAngle(30.);
    RoiSparse::UpdateGeometry(normals,checkpoint);
    auto output=vtkSmartPointer<vtkPolyData>::New();
    output->ShallowCopy(normals->GetOutput());
    if(!output->GetPointData()->GetNormals())return {};
    return output;
}

vtkSmartPointer<vtkPolyData> BuildDisplayFeatureEdges(vtkPolyData* surface,const std::function<void()>& checkpoint)
{
    if(!surface || surface->GetNumberOfPolys()==0)return {};
    vtkNew<vtkFeatureEdges> feature;
    feature->SetInputData(surface);
    feature->BoundaryEdgesOn();
    feature->NonManifoldEdgesOn();
    feature->ManifoldEdgesOff();
    feature->FeatureEdgesOn();
    // 60° 以上才是真正的尖锐折痕/源域截断环；排除体素等值面的 45° 台阶小面。
    feature->SetFeatureAngle(60.);
    feature->ColoringOff();
    RoiSparse::UpdateGeometry(feature,checkpoint);
    auto edges=vtkSmartPointer<vtkPolyData>::New();
    edges->ShallowCopy(feature->GetOutput());
    return edges;
}

vtkSmartPointer<vtkPolyData> BuildVoxelDisplaySurface(const VoxelSolid& solid,const std::function<void()>& checkpoint)
{
    const auto check=[&]{if(checkpoint)checkpoint();};
    check();
    std::int64_t length[3]{};
    for(int a=0;a<3;++a){length[a]=std::int64_t(solid.extent[a*2+1])-solid.extent[a*2]+1;if(length[a]<=0)return {};}
    std::array<int,3> step{1,1,1};
    const auto samples=[&](int axis){return int((length[axis]+step[axis]-1)/step[axis])+2;};
    const auto total=[&](){double count=1;for(int a=0;a<3;++a)count*=double(samples(a));return count;};
    while(total()>double(displaySampleBudget)){
        int axis=-1;
        for(int a=0;a<3;++a)if(step[a]<length[a] && (axis<0 || samples(a)>samples(axis)))axis=a;
        if(axis<0)break;
        ++step[axis];
    }
    std::array<int,3> dimensions{};
    std::uint64_t sampleCount=1;
    for(int a=0;a<3;++a){
        dimensions[a]=samples(a);
        if(dimensions[a]<3 || dimensions[a]>std::numeric_limits<int>::max())return {};
        sampleCount*=std::uint64_t(dimensions[a]);
        if(sampleCount>displaySampleBudget*4)return {};
    }
    const auto xCount=std::size_t(dimensions[0]-2),yCount=std::size_t(dimensions[1]-2),zCount=std::size_t(dimensions[2]-2);
    const auto height=std::size_t(std::int64_t(solid.extent[3])-solid.extent[2]+1);
    // 粗层 (by,bz) 占用位避免对空剖面逐块扫体素行。
    std::vector<std::uint8_t> rowHas(yCount*zCount,0);
    for(std::int64_t z=solid.extent[4];z<=solid.extent[5];++z)for(std::int64_t y=solid.extent[2];y<=solid.extent[3];++y){
        const auto row=std::size_t(z-solid.extent[4])*height+std::size_t(y-solid.extent[2]);
        if(solid.rows[row].empty())continue;
        const auto by=std::size_t((y-solid.extent[2])/step[1]),bz=std::size_t((z-solid.extent[4])/step[2]);
        rowHas[bz*yCount+by]=1;
    }
    check();
    std::vector<std::uint8_t> values(std::size_t(sampleCount),0);
    const auto plane=std::size_t(dimensions[1])*std::size_t(dimensions[0]);
    for(std::size_t bz=0;bz<zCount;++bz){
        const std::int64_t z0=solid.extent[4]+std::int64_t(bz)*step[2],z1=std::min<std::int64_t>(solid.extent[5],z0+step[2]-1);
        for(std::size_t by=0;by<yCount;++by){
            if(!rowHas[bz*yCount+by])continue;
            const std::int64_t y0=solid.extent[2]+std::int64_t(by)*step[1],y1=std::min<std::int64_t>(solid.extent[3],y0+step[1]-1);
            for(std::size_t bx=0;bx<xCount;++bx){
                const std::int64_t x0=solid.extent[0]+std::int64_t(bx)*step[0],x1=std::min<std::int64_t>(solid.extent[1],x0+step[0]-1);
                bool inside=false;
                for(std::int64_t z=z0;z<=z1 && !inside;++z)for(std::int64_t y=y0;y<=y1 && !inside;++y){
                    const auto& runs=solid.rows[std::size_t(z-solid.extent[4])*height+std::size_t(y-solid.extent[2])];
                    const auto found=std::lower_bound(runs.begin(),runs.end(),int(x0),[](const VoxelSolid::Run& run,int value){return run.last<value;});
                    inside=found!=runs.end() && found->first<=int(x1);
                }
                if(inside)values[(bz+1)*plane+(by+1)*std::size_t(dimensions[0])+(bx+1)]=1;
            }
        }
        if(checkpoint && ((bz&3)==3))checkpoint();
    }
    check();
    vtkNew<vtkImageData> image;
    image->SetDimensions(dimensions[0],dimensions[1],dimensions[2]);
    image->SetSpacing(double(step[0]),double(step[1]),double(step[2]));
    image->SetOrigin(double(solid.extent[0]-step[0]),double(solid.extent[2]-step[1]),double(solid.extent[4]-step[2]));
    vtkNew<vtkUnsignedCharArray> scalars;
    scalars->SetNumberOfComponents(1);
    scalars->SetNumberOfTuples(vtkIdType(values.size()));
    std::copy(values.begin(),values.end(),scalars->GetPointer(0));
    image->GetPointData()->SetScalars(scalars);
    vtkNew<vtkFlyingEdges3D> flying;
    flying->SetInputData(image);
    flying->SetValue(0,0.5);
    flying->ComputeNormalsOff();
    flying->ComputeGradientsOff();
    flying->ComputeScalarsOff();
    RoiSparse::UpdateGeometry(flying,checkpoint);
    auto* raw=flying->GetOutput();
    if(!raw || raw->GetNumberOfPolys()==0)return {};
    auto indexed=vtkSmartPointer<vtkPolyData>::New();
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    const auto pointCount=raw->GetNumberOfPoints();
    points->SetNumberOfPoints(pointCount);
    for(vtkIdType i=0;i<pointCount;++i){double point[3];raw->GetPoint(i,point);points->SetPoint(i,point);}
    indexed->SetPoints(points);
    indexed->SetPolys(raw->GetPolys());
    vtkNew<vtkMatrix4x4> indexToSource;
    for(int r=0;r<3;++r){
        for(int a=0;a<3;++a)indexToSource->SetElement(r,a,solid.grid.direction[r*3+a]*solid.grid.spacing[a]);
        indexToSource->SetElement(r,3,solid.grid.origin[r]);
    }
    vtkNew<vtkTransform> transform;
    transform->SetMatrix(indexToSource);
    vtkNew<vtkTransformPolyDataFilter> transformed;
    transformed->SetInputData(indexed);
    transformed->SetTransform(transform);
    RoiSparse::UpdateGeometry(transformed,checkpoint);
    auto surface=vtkSmartPointer<vtkPolyData>::New();
    surface->ShallowCopy(transformed->GetOutput());
    return NormalizeDisplaySurface(surface,checkpoint);
}
} // namespace

GeometrySnapshot BuildAnalyticDisplayGeometry(const RoiDefinition& definition,
    const RoiSparse::Domain& domain,const RoiReadSnapshot& read,const DataSnapshot& source,
    std::shared_ptr<const void> readers,const std::function<void()>& checkpoint)
{
    auto mesh=RoiAnalyticDisplay::Build(definition,domain,checkpoint);
    auto result=std::make_shared<Geometry>();
    result->read=read;result->source=source;result->readers=std::move(readers);
    result->surface=mesh.surface;result->displaySurface=mesh.surface;result->displayEdges=mesh.edges;
    const auto surfaceBytes=mesh.surface?Product(std::size_t(mesh.surface->GetActualMemorySize()),1024):0;
    const auto edgeBytes=mesh.edges?Product(std::size_t(mesh.edges->GetActualMemorySize()),1024):0;
    // 显示只读数组的临时峰值：两个数组在构建与发布期间共存。
    result->cpuBytes=Sum(surfaceBytes,edgeBytes);
    result->displayBytes=result->cpuBytes;
    result->buffers=std::make_shared<BufferReservation>();
    result->buffers->Resize(result->cpuBytes,0);
    result->isEmpty=!mesh.surface || mesh.surface->GetNumberOfPolys()==0;
    result->version=NextVersion();
    return result;
}

GeometrySnapshot BuildDisplayGeometry(const Geometry& geometry,const std::function<void()>& checkpoint)
{
    if(!geometry.surface && !geometry.voxelSolid)throw RoiError::Unavailable;
    auto result=std::make_shared<Geometry>(geometry);
    result->displaySurface=nullptr;
    result->displayEdges=nullptr;
    result->displayBytes=0;
    if(geometry.isEmpty)return result;
    try{
        vtkSmartPointer<vtkPolyData> surface;
        if(geometry.voxelSolid)surface=BuildVoxelDisplaySurface(*geometry.voxelSolid,checkpoint);
        else surface=NormalizeDisplaySurface(geometry.surface,checkpoint);
        if(!surface)return result;
        auto edges=BuildDisplayFeatureEdges(surface,checkpoint);
        const auto surfaceBytes=Product(std::size_t(surface->GetActualMemorySize()),1024);
        const auto edgeBytes=edges?Product(std::size_t(edges->GetActualMemorySize()),1024):0;
        const auto displayBytes=Sum(surfaceBytes,edgeBytes);
        auto buffers=std::make_shared<BufferReservation>();
        const auto retained=geometry.buffers?geometry.buffers->GetCpu():geometry.cpuBytes;
        buffers->Resize(Sum(retained,displayBytes),0);
        result->displaySurface=std::move(surface);
        result->displayEdges=std::move(edges);
        result->displayBytes=displayBytes;
        result->buffers=std::move(buffers);
        result->version=NextVersion();
    }catch(RoiError error){
        if(error==RoiError::Cancelled)throw;
        result->displaySurface=nullptr;result->displayEdges=nullptr;
    }catch(const std::bad_alloc&){
        result->displaySurface=nullptr;result->displayEdges=nullptr;
    }catch(...){
        result->displaySurface=nullptr;result->displayEdges=nullptr;
    }
    return result;
}
} // namespace RoiSparseProjection

#ifdef _MSC_VER
#pragma float_control(pop)
#endif
