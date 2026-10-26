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

namespace RoiSparseProjection {
namespace {std::atomic<std::uint64_t> versions{1};
std::uint64_t NextVersion(){auto value=versions.load();while(value && !versions.compare_exchange_weak(value,value==UINT64_MAX?0:value+1)){}if(!value)throw RoiError::TooLarge;return value;}}
std::shared_ptr<const SurfaceIndex> BuildSurfaceIndex(vtkPolyData* surface,const std::function<void()>& checkpoint){
    auto result=std::make_shared<SurfaceIndex>();result->buffers=std::make_shared<BufferReservation>();if(!surface)return result;
    const auto check=[&]{if(checkpoint)checkpoint();};std::size_t work=0;const auto tick=[&]{if((++work&4095)==0)check();};check();
    const auto number=std::size_t(surface->GetNumberOfPolys());
    const auto nodesNeeded=[&](const auto& self,std::size_t count)->std::size_t{tick();return count<=8?std::size_t(count!=0):Sum(1,Sum(self(self,count/2),self(self,count-count/2)));};
    const auto nodeCapacity=nodesNeeded(nodesNeeded,number);
    result->buffers->Resize(Sum(Product(number,sizeof(SurfaceFace)),Product(nodeCapacity,sizeof(SurfaceNode))),0);
    result->faces.reserve(number);result->nodes.reserve(nodeCapacity);
    vtkIdType count=0,offset=0,id=0;const vtkIdType* ids=nullptr;auto* cells=surface->GetPolys();vtkSmartPointer<vtkCellArrayIterator> iterator;iterator.TakeReference(cells->NewIterator());
    for(iterator->GoToFirstCell();!iterator->IsDoneWithTraversal();iterator->GoToNextCell()){iterator->GetCurrentCell(count,ids);tick();SurfaceFace face;face.offset=offset;face.count=count;face.id=id++;offset+=count;face.bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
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
        if(node.left==SIZE_MAX){for(std::size_t i=node.first;i<node.first+node.count;++i){tick();if(intersects(index.faces.at(i).bounds))result.faces.push_back(index.faces[i].id);}}
        else{stack.push_back(node.right);stack.push_back(node.left);}
    }check();return result;
}
bool VoxelSolid::GetContains(const RoiSparse::Point& point)const{
    RoiSparse::Point index{};std::array<double,3> allowance{};
    for(int r=0;r<3;++r){double magnitude=std::abs(sourceToIndex[r*4+3]);index[r]=sourceToIndex[r*4+3];for(int a=0;a<3;++a){const double term=sourceToIndex[r*4+a]*point[a];index[r]+=term;magnitude+=std::abs(term);}if(!std::isfinite(index[r]) || !std::isfinite(magnitude))throw RoiError::InvalidGeometry;allowance[r]=64*std::numeric_limits<double>::epsilon()*std::max(1.,magnitude);if(allowance[r]>=.125)throw RoiError::Unavailable;
        if(index[r]<grid.extent[r*2]-allowance[r] || index[r]>grid.extent[r*2+1]+allowance[r])return false;index[r]=std::clamp(index[r],double(grid.extent[r*2]),double(grid.extent[r*2+1]));}
    std::array<int,3> low{},high{};for(int a=0;a<3;++a){const double first=std::max(double(extent[a*2]),std::ceil(index[a]-.5-allowance[a])),last=std::min(double(extent[a*2+1]),std::floor(index[a]+.5+allowance[a]));if(first>last)return false;low[a]=int(first);high[a]=int(last);}
    const auto height=std::size_t(std::int64_t(extent[3])-extent[2]+1);
    for(std::int64_t z=low[2];z<=high[2];++z)for(std::int64_t y=low[1];y<=high[1];++y){const auto row=std::size_t(z-extent[4])*height+std::size_t(y-extent[2]);const auto& runs=rows.at(row);const auto found=std::lower_bound(runs.begin(),runs.end(),low[0],[](const Run& run,int first){return run.last<first;});if(found!=runs.end() && found->first<=high[0])return true;}return false;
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
    std::function<void()> checkpoint;std::size_t work=0;std::shared_ptr<VoxelSolid> voxelSolid;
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
void GeometryBuilder::AddFace(const std::vector<RoiSparse::Point>& points){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;if(points.size()<3)return;
    bool area=false;for(std::size_t i=2;i<points.size();++i){s.Tick();const auto n=RoiSparse::Cross(RoiSparse::Sub(points[1],points[0]),RoiSparse::Sub(points[i],points[0]));area|=n[0]!=0 || n[1]!=0 || n[2]!=0;}if(!area)return;
    if(points.size()>std::size_t(std::numeric_limits<vtkIdType>::max())-std::size_t(s.points->GetNumberOfPoints()))throw RoiError::TooLarge;
    s.Reserve(points.size());
    std::vector<vtkIdType> ids;ids.reserve(points.size());for(const auto& p:points){s.Tick();if(!std::all_of(p.begin(),p.end(),[](double x){return std::isfinite(x);}))throw RoiError::InvalidGeometry;ids.push_back(s.points->InsertNextPoint(p.data()));}s.cells->InsertNextCell(vtkIdType(ids.size()),ids.data());
}
void GeometryBuilder::AddQuad(const std::array<RoiSparse::Point,4>& points){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;s.Tick();const auto normal=RoiSparse::Cross(RoiSparse::Sub(points[1],points[0]),RoiSparse::Sub(points[3],points[0]));if(normal[0]==0 && normal[1]==0 && normal[2]==0)return;
    if(s.points->GetNumberOfPoints()>std::numeric_limits<vtkIdType>::max()-4)throw RoiError::TooLarge;s.Reserve(4);vtkIdType ids[4];for(int k=0;k<4;++k)ids[k]=s.points->InsertNextPoint(points[k].data());s.cells->InsertNextCell(4,ids);
}
void GeometryBuilder::AddSurface(vtkPolyData* surface){
    if(!surface)return;auto* faces=surface->GetPolys();vtkIdType count=0;const vtkIdType* ids=nullptr;faces->InitTraversal();
    while(faces->GetNextCell(count,ids)){m_impl->Tick();std::vector<RoiSparse::Point> polygon;polygon.reserve(std::size_t(count));for(vtkIdType i=0;i<count;++i){m_impl->Tick();RoiSparse::Point point;surface->GetPoint(ids[i],point.data());polygon.push_back(point);}AddFace(polygon);}
}
void GeometryBuilder::BeginVoxelSolid(const GridGeometry3D& grid,const std::array<int,6>& extent){
    auto& s=*m_impl;if(!s.result || s.voxelSolid)throw RoiError::InvalidRequest;if(s.checkpoint)s.checkpoint();auto solid=std::make_shared<VoxelSolid>();solid->grid=grid;solid->extent=extent;
    for(int a=0;a<3;++a)if(extent[a*2]<grid.extent[a*2] || extent[a*2+1]>grid.extent[a*2+1] || extent[a*2]>extent[a*2+1])throw RoiError::InvalidGeometry;
    auto indexToSource=roiIdentityMatrix;for(int r=0;r<3;++r){indexToSource[r*4+3]=grid.origin[r];for(int a=0;a<3;++a)indexToSource[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];}solid->sourceToIndex=RoiSparse::Inverse(indexToSource);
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
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;if(s.checkpoint)s.checkpoint();s.result->surface=vtkSmartPointer<vtkPolyData>::New();s.result->surface->SetPoints(s.points);s.result->surface->SetPolys(s.cells);s.result->isEmpty=empty;s.result->isSheet=sheet;if(s.voxelSolid){s.result->voxelSolid=s.voxelSolid;for(int a=0;a<3;++a)s.result->isSheet=s.result->isSheet || s.voxelSolid->grid.extent[a*2]==s.voxelSolid->grid.extent[a*2+1];}
    s.result->cpuBytes=Sum(Product(std::size_t(s.points->GetData()->GetSize()),sizeof(double)),Sum(Product(std::size_t(s.cells->GetConnectivityArray()->GetSize()),sizeof(vtkIdType)),Product(std::size_t(s.cells->GetOffsetsArray()->GetSize()),sizeof(vtkIdType))));
    s.result->buffers->Resize(std::max(s.result->cpuBytes,Product(std::size_t(s.result->surface->GetActualMemorySize()),1024)),0);
    s.result->surfaceIndex=BuildSurfaceIndex(s.result->surface,s.checkpoint);s.result->cpuBytes=Sum(s.result->cpuBytes,s.result->surfaceIndex->cpuBytes);if(s.voxelSolid)s.result->cpuBytes=Sum(s.result->cpuBytes,s.voxelSolid->cpuBytes);
    s.result->version=NextVersion();s.points=nullptr;s.cells=nullptr;s.voxelSolid.reset();return std::move(s.result);
}
GeometrySnapshot BuildContourGeometry(const RoiPrimitive& primitive,const RoiSparse::Domain& domain,const RoiReadSnapshot& read,const DataSnapshot& source,std::shared_ptr<const void> readers,const std::function<void()>& checkpoint,const RoiSparse::ContourBoundary* prepared){
    const auto created=prepared?RoiSparse::ContourBoundary{}:RoiSparse::BuildContourBoundary(primitive,checkpoint);const auto& boundary=prepared?*prepared:created;RoiPrimitive normalized;normalized.shape=primitive.shape;normalized.localToSource=primitive.localToSource;normalized.depth=primitive.depth;normalized.sourceToView=primitive.sourceToView;normalized.viewToClip=primitive.viewToClip;
    std::size_t copied=0;for(const auto& loop:boundary.loops){if(checkpoint)checkpoint();normalized.contours.emplace_back();for(const auto& p:loop){if(checkpoint && (++copied&4095)==0)checkpoint();normalized.contours.back().push_back(p);}}
    GeometryBuilder builder(read,source,std::move(readers),checkpoint);
    if(!boundary.loops.empty()){
        auto surface=RoiSparse::Surface(normalized,checkpoint,true);vtkNew<vtkPlaneCollection> planes;
        for(const auto& p:RoiSparse::ClippingPlanes(normalized,domain,false)){if(checkpoint)checkpoint();vtkNew<vtkPlane> plane;plane->SetOrigin(p.first.data());plane->SetNormal(p.second.data());planes->AddItem(plane);}
        vtkNew<vtkClipClosedSurface> clip;clip->SetInputData(surface);clip->SetClippingPlanes(planes);clip->GenerateFacesOn();clip->GenerateOutlineOff();clip->SetTolerance(1e-9);RoiSparse::UpdateGeometry(clip,checkpoint);builder.AddSurface(clip->GetOutput());
    }
    for(const auto& sheet:boundary.sheets){if(checkpoint)checkpoint();std::vector<RoiSparse::Point> polygon{RoiSparse::ContourPoint(primitive,sheet.first,primitive.depth[0]),RoiSparse::ContourPoint(primitive,sheet.second,primitive.depth[0]),RoiSparse::ContourPoint(primitive,sheet.second,primitive.depth[1]),RoiSparse::ContourPoint(primitive,sheet.first,primitive.depth[1])};
        for(const auto& plane:RoiSparse::ClippingPlanes(primitive,domain,false)){std::vector<RoiSparse::Point> next;for(std::size_t i=0;i<polygon.size();++i){const auto a=polygon[i],b=polygon[(i+1)%polygon.size()];const double da=RoiSparse::Dot(plane.second,RoiSparse::Sub(a,plane.first)),db=RoiSparse::Dot(plane.second,RoiSparse::Sub(b,plane.first));if(da>=0)next.push_back(a);if((da<0 && db>0)||(da>0 && db<0))next.push_back(RoiSparse::Add(a,RoiSparse::Scale(RoiSparse::Sub(b,a),da/(da-db))));}polygon=std::move(next);if(polygon.empty())break;}builder.AddFace(polygon);
    }
    return builder.Finish(false,!boundary.sheets.empty());
}
} // namespace RoiSparseProjection
