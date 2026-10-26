#include "RoiSparseProjectionGeometry.h"
#include "RoiSparseContour.h"
#include "RoiSparseMaskStroke.h"
#include <vtkCellArray.h>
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
class GeometryBuilder::Impl final {
public:
    std::shared_ptr<Geometry> result=std::make_shared<Geometry>();
    vtkSmartPointer<vtkPoints> points=vtkSmartPointer<vtkPoints>::New();
    vtkSmartPointer<vtkCellArray> cells=vtkSmartPointer<vtkCellArray>::New();
    std::function<void()> checkpoint;std::size_t work=0;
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
GeometrySnapshot GeometryBuilder::Finish(bool empty,bool sheet){
    auto& s=*m_impl;if(!s.result)throw RoiError::InvalidRequest;if(s.checkpoint)s.checkpoint();s.result->surface=vtkSmartPointer<vtkPolyData>::New();s.result->surface->SetPoints(s.points);s.result->surface->SetPolys(s.cells);s.result->isEmpty=empty;s.result->isSheet=sheet;
    s.result->cpuBytes=Sum(Product(std::size_t(s.points->GetData()->GetSize()),sizeof(double)),Sum(Product(std::size_t(s.cells->GetConnectivityArray()->GetSize()),sizeof(vtkIdType)),Product(std::size_t(s.cells->GetOffsetsArray()->GetSize()),sizeof(vtkIdType))));
    s.result->buffers->Resize(std::max(s.result->cpuBytes,Product(std::size_t(s.result->surface->GetActualMemorySize()),1024)),0);
    s.result->version=NextVersion();s.points=nullptr;s.cells=nullptr;return std::move(s.result);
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
