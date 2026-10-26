#pragma once
#include "Data/DataPayloads.h"
#include "Host/RoiReadTypes.h"
#include "RoiSparseGeometry.h"
#include "RoiSparseMaskStroke.h"
#include <vtkSmartPointer.h>
#include <memory>
#include <functional>
#include <vector>

class vtkPolyData;
namespace RoiSparse {struct ContourBoundary;}
namespace RoiSparseProjection {
// Published once, then never mutated. A renderer may outlive the Feature's
// current preview; explicit readers and snapshots remain held by frame uses.
struct Geometry final {
    vtkSmartPointer<vtkPolyData> surface;
    RoiReadSnapshot read;
    DataSnapshot source;
    std::shared_ptr<const void> readers;
    std::uint64_t version=0;
    bool isEmpty=false,isSheet=false;
    std::size_t cpuBytes=0;
    std::shared_ptr<BufferReservation> buffers;
};
using GeometrySnapshot=std::shared_ptr<const Geometry>;
class GeometryBuilder final {
public:
    GeometryBuilder(const RoiReadSnapshot&,const DataSnapshot&,std::shared_ptr<const void>,std::function<void()>);
    ~GeometryBuilder();
    void AddFace(const std::vector<RoiSparse::Point>& points);
    void AddQuad(const std::array<RoiSparse::Point,4>& points);
    void AddSurface(vtkPolyData*);
    GeometrySnapshot Finish(bool empty,bool sheet=false);
private:
    class Impl;std::unique_ptr<Impl> m_impl;
};
GeometrySnapshot BuildContourGeometry(const RoiPrimitive&,const RoiSparse::Domain&,
    const RoiReadSnapshot&,const DataSnapshot&,std::shared_ptr<const void>,const std::function<void()>&,const RoiSparse::ContourBoundary* prepared=nullptr);
} // namespace RoiSparseProjection
