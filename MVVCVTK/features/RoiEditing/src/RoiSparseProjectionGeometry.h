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
// Source-space face hierarchy prepared once on the existing display worker.
// Its leaves reference the exact immutable surface connectivity, not a new
// sampled solid. Cap intersection/membership is a separate preparation step.
struct SurfaceFace final {std::array<double,6> bounds;vtkIdType offset=0,count=0,id=0;bool isSheet=false;};
struct SurfaceNode final {std::array<double,6> bounds;std::size_t first=0,count=0,left=SIZE_MAX,right=SIZE_MAX;bool GetIsLeaf()const noexcept{return left==SIZE_MAX;}};
struct SurfaceIndex final {
    std::vector<SurfaceFace> faces;std::vector<SurfaceNode> nodes;
    std::shared_ptr<BufferReservation> buffers;std::size_t cpuBytes=0;
};
std::shared_ptr<const SurfaceIndex> BuildSurfaceIndex(vtkPolyData*,const std::function<void()>& checkpoint={},const std::vector<std::uint8_t>* sheetFaces=nullptr);
struct PlaneCandidates final {std::vector<vtkIdType> faces;std::shared_ptr<BufferReservation> buffers;};
PlaneCandidates GetPlaneCandidates(const SurfaceIndex&,const RoiSparse::Point& origin,
    const RoiSparse::Point& normal,const std::function<void()>& checkpoint={});
// Closed union of the exact selected, source-truncated voxel cells used by
// the external-face builder. No continuous Query is called for membership.
RoiSparse::Point GetStoredVoxelPoint(const GridGeometry3D&,const RoiSparse::Point&);
struct VoxelSolid final {
    struct Run final {int first=0,last=0;};
    GridGeometry3D grid;std::array<int,6> extent{};RoiSparse::Matrix sourceToIndex{};
    std::vector<std::vector<Run>> rows;std::shared_ptr<BufferReservation> buffers;
    std::size_t runBytes=0,cpuBytes=0;
    std::uint32_t floatingMode=0;
    bool axisAligned=false;std::array<int,3> worldAxisForIndex{-1,-1,-1};
    bool GetContains(const RoiSparse::Point&,const std::function<void()>& checkpoint={})const;
};
// Published once, then never mutated. A renderer may outlive the Feature's
// current preview; explicit readers and snapshots remain held by frame uses.
struct Geometry final {
    vtkSmartPointer<vtkPolyData> surface;
    std::shared_ptr<const SurfaceIndex> surfaceIndex;
    std::shared_ptr<const VoxelSolid> voxelSolid;
    // 显示专用平滑等值面与特征折痕边线；精确 surface/voxelSolid 仍是唯一数据真值。
    vtkSmartPointer<vtkPolyData> displaySurface;
    vtkSmartPointer<vtkPolyData> displayEdges;
    RoiReadSnapshot read;
    DataSnapshot source;
    std::shared_ptr<const void> readers;
    std::uint64_t version=0;
    bool isEmpty=false,isSheet=false,hasSheets=false;
    std::size_t cpuBytes=0,displayBytes=0;
    std::shared_ptr<BufferReservation> buffers;
};
using GeometrySnapshot=std::shared_ptr<const Geometry>;
class GeometryBuilder final {
public:
    GeometryBuilder(const RoiReadSnapshot&,const DataSnapshot&,std::shared_ptr<const void>,std::function<void()>);
    ~GeometryBuilder();
    void AddFace(const std::vector<RoiSparse::Point>& points,bool sheet=false);
    void AddQuad(const std::array<RoiSparse::Point,4>& points,bool sheet=false);
    void AddSurface(vtkPolyData*);
    void BeginVoxelSolid(const GridGeometry3D&,const std::array<int,6>&);
    void AddSelectedVoxel(const std::array<int,3>&);
    // 同一行上按升序追加一段连续体素；与逐体素 AddSelectedVoxel 的 run 结果一致。
    void AddSelectedRun(int x0,int x1,int y,int z);
    GeometrySnapshot Finish(bool empty,bool sheet=false);
private:
    class Impl;std::unique_ptr<Impl> m_impl;
};
struct PlaneCut final {
    RoiSparse::Point origin{},normal{},u{},v{};
    std::vector<std::pair<std::array<double,2>,std::array<double,2>>> segments;
    std::shared_ptr<BufferReservation> buffers;std::size_t candidateFaces=0,coplanarFaces=0;
    std::uint64_t geometryVersion=0;
};
// Complete source-plane intersections before viewport clipping. Canonical
// geometric edge keys share crossing points across any number of incident faces.
PlaneCut CutSurfacePlane(const Geometry&,const RoiSparse::Point& origin,
    const RoiSparse::Point& normal,const std::function<void()>& checkpoint={});
// Closed membership of the very same stored triangular surface. Sheets have
// boundary membership only. Uncertified ray/rounding cases are Unavailable.
struct MembershipVisits final {std::size_t nodes=0,leaves=0,faceBounds=0,triangles=0,rays=0,maxStack=0;};
bool GetSurfaceContains(const Geometry&,const RoiSparse::Point&,
    const std::function<void()>& checkpoint={},MembershipVisits* visits=nullptr);
struct TriangulationStats final {std::size_t requestedBytes=0;bool started=false;};
struct TriangulatedSurface final {vtkSmartPointer<vtkPolyData> surface;std::shared_ptr<BufferReservation> buffers;};
// Input and bounded numeric output arrays coexist under this temporary lease.
// Native VTK object/allocator/internal scratch overhead is not a process limit.
TriangulatedSurface TriangulateStoredSurface(vtkPolyData*,const std::function<void()>& checkpoint={},TriangulationStats* stats=nullptr,std::size_t retainedInputBytes=0);
struct PlaneArrangement final {
    std::shared_ptr<BufferReservation> buffers;
    std::vector<std::array<double,2>> vertices;
    std::vector<std::array<std::size_t,2>> edges;
    std::size_t candidatePairs=0,workUnits=0,peakArrayBytes=0;
};
// Atomic undirected segment graph only; member-side classification, stitching
// and cap filling are subsequent steps. No topology is inferred from 2 faces.
PlaneArrangement NodePlaneSegments(const PlaneCut&,const std::function<void()>& checkpoint={},const std::function<void(const char*)>& onStage={});
struct PlaneCap final {
    RoiSparse::Point origin{},normal{},u{},v{};
    std::shared_ptr<BufferReservation> buffers;
    vtkSmartPointer<vtkPolyData> triangles; // plane-local (u,v,0), not source XYZ
    std::uint64_t geometryVersion=0;
    std::size_t atomicEdges=0,boundaryEdges=0,loops=0,memberTests=0;
    std::size_t positiveLoops=0,negativeLoops=0,unknownLoopOrientations=0;
    std::size_t slabs=0,bandCandidates=0,selectedBands=0,outputTriangles=0;
    std::size_t workUnits=0,peakArrayBytes=0,inputSegments=0,inputVertices=0;
};
PlaneCap PreparePlaneCap(const Geometry&,const PlaneCut&,
    const std::function<void()>& checkpoint={},const std::function<void(const char*)>& onStage={});
struct DepthClipPlan final {
    std::array<RoiSparse::Point,2> origins{},normals{};
    std::array<bool,2> needed{};
    bool outside=false,entityEmpty=false;
};
// OpenGL source-to-clip convention (-w..w), cached bounds only on owner.
DepthClipPlan GetDepthClipPlan(const Geometry&,const RoiSparse::Matrix& sourceToClip);
// Conservative empty-frustum certificate on the CPU worker. false means
// potential geometry, never a guess that zero raster samples means Data Empty.
bool GetFrustumExcluded(const Geometry&,const RoiSparse::Matrix& sourceToClip,
    const std::array<std::shared_ptr<const PlaneCap>,2>&,
    const std::function<void()>& checkpoint={});
GeometrySnapshot BuildContourGeometry(const RoiPrimitive&,const RoiSparse::Domain&,
    const RoiReadSnapshot&,const DataSnapshot&,std::shared_ptr<const void>,const std::function<void()>&,const RoiSparse::ContourBoundary* prepared=nullptr);
// 显示专用派生：体素实体在后台按自适应安全步长构建二值场并提取 0.5 等值面，
// 含内腔独立闭合面；无体素实体时退回精确闭合面。输入 Geometry 不被修改。
GeometrySnapshot BuildDisplayGeometry(const Geometry&,const std::function<void()>& checkpoint={});
// 解析 ROI 的显示专用浅壳（带法向）与结构棱线；跳过体素扫描与块采样。
// surface/displaySurface 指向同一低面数壳，displayEdges 为结构线 + 裁剪环 + 特征环。
GeometrySnapshot BuildAnalyticDisplayGeometry(const RoiDefinition&,const RoiSparse::Domain&,
    const RoiReadSnapshot&,const DataSnapshot&,std::shared_ptr<const void>,
    const std::function<void()>& checkpoint={});
} // namespace RoiSparseProjection
