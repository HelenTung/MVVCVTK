#include "RoiSparseProjectionGeometry.h"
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
#include <atomic>
#include <cfenv>
#include <cstring>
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
    auto candidates=GetPlaneCandidates(*geometry.surfaceIndex,origin,normal,checkpoint);PlaneCut result;result.origin=origin;const double maximum=std::max({std::abs(normal[0]),std::abs(normal[1]),std::abs(normal[2])});result.normal={normal[0]/maximum,normal[1]/maximum,normal[2]/maximum};const double length=std::hypot(result.normal[0],result.normal[1],result.normal[2]);for(auto& value:result.normal)value/=length;RoiSparse::Basis(result.normal,result.u,result.v);result.candidateFaces=candidates.faces.size();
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
GeometrySnapshot GeometryBuilder::Finish(bool empty,bool sheet){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;if(s.checkpoint)s.checkpoint();s.result->surface=vtkSmartPointer<vtkPolyData>::New();s.result->surface->SetPoints(s.points);s.result->surface->SetPolys(s.cells);s.result->isEmpty=empty;bool forceSheet=sheet;if(s.voxelSolid){if(NumericalMode()!=s.voxelSolid->floatingMode)throw RoiError::Unavailable;s.result->voxelSolid=s.voxelSolid;for(int a=0;a<3;++a)forceSheet=forceSheet || s.voxelSolid->grid.extent[a*2]==s.voxelSolid->grid.extent[a*2+1];}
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
    // is admitted before constructing/updating the filter. Native VTK object,
    // allocator and undocumented scratch allocations are outside this ledger.
    const auto faceWork=Product(maximumFace,Sum(6*sizeof(vtkIdType),3*sizeof(double)));
    const auto requested=Sum(retainedInputBytes,Sum(inputBytes,Sum(Product(outputBytes,3),Sum(faceWork,4096))));
    if(stats)stats->requestedBytes=requested;TriangulatedSurface result;result.buffers=std::make_shared<BufferReservation>();result.buffers->Resize(requested,0);
    // Strip attributes: GeometryBuilder already consumes only positions/cells.
    // This keeps copied tuple storage from escaping the numeric array bound.
    vtkNew<vtkPolyData> geometry;geometry->SetPoints(input->GetPoints());geometry->SetPolys(input->GetPolys());vtkNew<vtkTriangleFilter> filter;filter->SetInputData(geometry);filter->PassVertsOff();filter->PassLinesOff();if(stats)stats->started=true;RoiSparse::UpdateGeometry(filter,checkpoint);
    result.surface=vtkSmartPointer<vtkPolyData>::New();result.surface->ShallowCopy(filter->GetOutput());
    if(std::size_t(result.surface->GetNumberOfPolys())>triangles || Product(std::size_t(result.surface->GetActualMemorySize()),1024)>requested)throw RoiError::Unavailable;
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
} // namespace RoiSparseProjection

#ifdef _MSC_VER
#pragma float_control(pop)
#endif
