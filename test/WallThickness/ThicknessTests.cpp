#include "../TestDataPort.h"
#include "Host/WallThicknessHostFeature.h"
#include "Interaction/InteractionControllerAccess.h"
#include "ThicknessAlgorithm.h"
#include "ThicknessMath.h"
#include "ThicknessDisplaySampling.h"
#include "ThicknessData.h"
#include "ThicknessCudaBackendLoader.h"
#include "ThicknessCudaBackendApi.h"
#include "ThicknessCpuPath.h"
#include "ThicknessOverlay.h"
#include "FeatureSupport/WorkLimit.h"
#include "App/Services/FeatureViewService.h"
#include "Render/Contracts/OverlayService.h"
#include "Render/Support/SliceContourPlane.h"
#include <vtkCutter.h>
#include <vtkNew.h>
#include <vtkActorCollection.h>
#include <vtkActor.h>
#include <vtkProperty.h>
#include <vtkCamera.h>
#include <vtkCell.h>
#include <vtkIdTypeArray.h>
#include <vtkImageData.h>
#include <vtkUnsignedCharArray.h>
#include <vtkLegendBoxActor.h>
#include <vtkPolyDataMapper.h>
#include <vtkCellData.h>
#include <vtkDataArray.h>
#include <vtkDoubleArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkPNGWriter.h>
#include <vtkWindowToImageFilter.h>
#include <vtkSphereSource.h>
#include <vtkIdList.h>
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#include <map>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <set>
#include <thread>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace {
thread_local bool failNextCudaWrapperAllocation = false;
}

void* operator new(std::size_t size)
{
    if (std::exchange(failNextCudaWrapperAllocation, false)) throw std::bad_alloc{};
    while (true) {
        if (auto* p = std::malloc(size ? size : 1)) return p;
        const auto handler = std::get_new_handler();
        if (!handler) throw std::bad_alloc{};
        handler();
    }
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }

int GetMaterialFieldTestFailures();
int GetGrayRayTestFailures();

namespace
{
int failures = 0;
void Check(bool condition, const char *message)
{
    if (!condition)
    {
        ++failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}
void TestCpuEngineParity();
ThicknessAlgorithm::Work BuildSlab(double origin = 0.0, double scale = 1.0)
{
    GridGeometry3D g;
    g.extent = {0, 7, 0, 7, 0, 7};
    g.dimensions = {8, 8, 8};
    g.origin = {origin, origin, origin};
    g.spacing = {scale, scale, scale};
    auto labels = std::make_shared<std::vector<std::uint64_t>>(512, 0);
    for (int z = 2; z <= 3; ++z)
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                (*labels)[x + 8 * (y + 8 * z)] = 1;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(512);
    for (std::size_t i = 0; i < bytes->size(); ++i) (*bytes)[i] = (*labels)[i] ? 100 : 0;
    std::vector<double> vertices;
    const std::array<ThicknessPoint, 8> points{{{1.5, 1.5, 1.5},
                                                {5.5, 1.5, 1.5},
                                                {5.5, 5.5, 1.5},
                                                {1.5, 5.5, 1.5},
                                                {1.5, 1.5, 3.5},
                                                {5.5, 1.5, 3.5},
                                                {5.5, 5.5, 3.5},
                                                {1.5, 5.5, 3.5}}};
    for (const auto &p : points)
        for (double v : p)
            vertices.push_back(origin + v * scale);
    std::vector<std::uint64_t> triangles{0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                                         1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
    std::vector<double> normals;
    for (int i = 0; i < 8; ++i)
        normals.insert(normals.end(), {0, 0, i < 4 ? -1.0 : 1.0});
    std::vector<MeshAttribute> attributes{
        {"measurement.valid", 1, std::vector<double>(8, 1)},
        {"measurement.normal", 3, normals},
        {"measurement.fit-residual", 1, std::vector<double>(8, 0)},
        {"measurement.support-ratio", 1, std::vector<double>(8, 1)},
        {"measurement.localization-sigma", 1, std::vector<double>(8, 0)},
        {"measurement.boundary-complete", 1, std::vector<double>(8, 1)}};
    ThicknessAlgorithm::Work w;
    w.source = std::make_shared<const ImageGrid3DPayload>(g, ImageValueType::UInt8, 1, bytes);
    w.labels = std::make_shared<const LabelMap3DPayload>(
        g, LabelMapValues{std::shared_ptr<const std::vector<std::uint64_t>>(labels)});
    w.mesh = std::make_shared<const SurfaceMeshPayload>(std::move(vertices), std::move(triangles),
                                                        std::move(attributes));
    w.archive.input = {
        GetTestDataRef(1),        GetTestDataRef(2), GetTestDataRef(3), {}, {}, {}, {1},
        ThicknessUnit::Millimeter};
    auto &p = w.archive.params;
    p.maxDistance = 10 * scale;
    p.sampleSpacing = scale;
    p.materialThreshold = 50;
    p.directionCount = 1;
    p.maxBoundaryError = 0.5 * scale;
    w.archive.evaluation = {1.5 * scale, 2.5 * scale, {0, 4 * scale}, 8, 0};
    w.cancelled = std::make_shared<std::atomic<bool>>(false);
    w.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    return w;
}
// 只注入读取故障，源几何和取值保持不可变；发布前验证阶段关闭故障。
template<class Value> class FailedSamplingRead final : public MeshValueSource<Value> {
public:
    FailedSamplingRead(MeshReadArray<Value> values,bool allocation,std::shared_ptr<std::atomic<bool>> armed,
        std::shared_ptr<std::atomic<unsigned>> failures):m_values(std::move(values)),m_allocation(allocation),m_armed(std::move(armed)),m_failures(std::move(failures)){}
    std::size_t GetCount()const noexcept override{return m_values.size();}
    void ReadValues(std::size_t offset,std::size_t count,Value* output)const override {
        // 单个坐标/拓扑记录有3个值，采样预处理批读才触发故障。
        if(m_armed->load() && count>3){++*m_failures;if(m_allocation)throw std::bad_alloc{};throw std::runtime_error("injected sampling read failure");}
        if(offset>m_values.size() || count>m_values.size()-offset)throw std::out_of_range("injected source range");
        for(std::size_t i=0;i<count;++i)output[i]=m_values[offset+i];
    }
private:
    const MeshReadArray<Value> m_values;const bool m_allocation;
    const std::shared_ptr<std::atomic<bool>> m_armed;
    const std::shared_ptr<std::atomic<unsigned>> m_failures;
};
void SamplingReadFailures() {
    for(const bool points:{true,false})for(const bool allocation:{true,false}) {
        auto work=BuildSlab();const auto mesh=work.mesh;
        auto armed=std::make_shared<std::atomic<bool>>(false);auto failures=std::make_shared<std::atomic<unsigned>>(0);
        auto coordinates=mesh->GetPointValues();auto triangles=mesh->GetTriangleIndices();
        if(points)coordinates=MeshReadArray<double>(std::make_shared<FailedSamplingRead<double>>(coordinates,allocation,armed,failures));
        else triangles=MeshReadArray<std::uint64_t>(std::make_shared<FailedSamplingRead<std::uint64_t>>(triangles,allocation,armed,failures));
        work.mesh=std::make_shared<const SurfaceMeshPayload>(coordinates,triangles,mesh->GetPointFields(),mesh->GetCoordinateFrame());
        Check(work.mesh->GetValid() && ThicknessAlgorithm::BuildField(work).status==ThicknessStatus::Succeeded,
            "sampling read failure fixture preserves valid geometry and successful unarmed analysis");
        armed->store(true);const auto result=ThicknessAlgorithm::BuildField(work);
        const auto expected=allocation?ThicknessStatus::BudgetExceeded:ThicknessStatus::InternalError;
        std::cout<<"sampling-block-fault component="<<(points?"coordinates":"topology")<<" kind="<<(allocation?"allocation":"read")
            <<" status="<<static_cast<int>(result.status)<<" expected="<<static_cast<int>(expected)<<" injectedReads="<<failures->load()
            <<" hasSamples="<<bool(result.field.samples)<<" hasNodes="<<bool(result.field.nodes)<<" message="<<result.message<<'\n';
        Check(failures->load()==1 && result.status==expected && !result.field.samples && !result.field.nodes && result.regions.empty(),
            "sampling read failure preserves allocation/I/O status and publishes no partial field");
    }
}
void SetAnalyticRadialSource(ThicknessAlgorithm::Work& w, bool sphere)
{
    // 独立连续灰度控制：解析边界 r=2/4。0.2 mm 网格的两端插值位置界小于 0.01 mm，
    // 保持 0.05 mm 厚度验收，不将粗二值等值面冒充 CAD 球面。
    GridGeometry3D g;g.extent={0,55,0,55,0,55};g.dimensions={56,56,56};g.spacing={.2,.2,.2};
    auto values=std::make_shared<std::vector<float>>(56U*56U*56U);
    auto labels=std::make_shared<std::vector<std::uint8_t>>(values->size());
    for (int z=0;z<56;++z) for (int y=0;y<56;++y) for (int x=0;x<56;++x) {
        const double px=x*.2-5.5,py=y*.2-5.5,pz=z*.2;
        const double radius=sphere?std::hypot(px,py,pz-5.5):std::hypot(px,py);
        double distance=std::min(radius-2.,4.-radius);
        if (!sphere) distance=std::min({distance,pz-3.5,7.5-pz});
        const auto index=std::size_t(x)+56U*(std::size_t(y)+56U*std::size_t(z));
        (*values)[index]=static_cast<float>(std::clamp(.5+distance,0.,1.));
        (*labels)[index]=distance>0?1:0;
    }
    auto bytes=std::make_shared<std::vector<std::uint8_t>>(values->size()*sizeof(float));
    std::memcpy(bytes->data(),values->data(),bytes->size());
    w.source=std::make_shared<const ImageGrid3DPayload>(g,ImageValueType::Float32,1,bytes);
    w.labels=std::make_shared<const LabelMap3DPayload>(g,LabelMapValues{std::shared_ptr<const std::vector<std::uint8_t>>(labels)});
    w.archive.params.materialThreshold=.5;w.archive.params.maxBoundaryError=.1;
}
ThicknessAlgorithm::Work BuildShell(bool hasInner = true)
{
    auto w = BuildSlab();
    GridGeometry3D g;
    g.extent = {0, 11, 0, 11, 0, 11};
    g.dimensions = {12, 12, 12};
    auto labels = std::make_shared<std::vector<std::uint8_t>>(1728, 0);
    for (int z = 0; z < 12; ++z)
        for (int y = 0; y < 12; ++y)
            for (int x = 0; x < 12; ++x)
            {
                const double radius = std::hypot(x - 5.5, y - 5.5, z - 5.5);
                (*labels)[x + 12 * (y + 12 * z)] = radius >= 2 && radius <= 4 ? 1 : 0;
            }
    w.labels = std::make_shared<const LabelMap3DPayload>(
        g, LabelMapValues{std::shared_ptr<const std::vector<std::uint8_t>>(labels)});
    w.source = std::make_shared<const ImageGrid3DPayload>(
        g, ImageValueType::UInt8, 1, labels);
    std::vector<double> vertices, normals;
    std::vector<std::uint64_t> triangles;
    for (int shell = 0; shell < (hasInner ? 2 : 1); ++shell)
    {
        auto sphere = vtkSmartPointer<vtkSphereSource>::New();
        sphere->SetCenter(5.5, 5.5, 5.5);
        sphere->SetRadius(shell ? 2 : 4);
        sphere->SetThetaResolution(32);
        sphere->SetPhiResolution(32);
        sphere->SetOutputPointsPrecision(vtkAlgorithm::DOUBLE_PRECISION);
        sphere->Update();
        auto *mesh = sphere->GetOutput();
        const auto offset = vertices.size() / 3;
        for (vtkIdType i = 0; i < mesh->GetNumberOfPoints(); ++i)
        {
            double p[3]{};
            mesh->GetPoint(i, p);
            for (int k = 0; k < 3; ++k)
            {
                vertices.push_back(p[k]);
                normals.push_back((p[k] - 5.5) / (shell ? 2 : 4));
            }
        }
        auto ids = vtkSmartPointer<vtkIdList>::New();
        mesh->GetPolys()->InitTraversal();
        while (mesh->GetPolys()->GetNextCell(ids))
            for (vtkIdType k = 0; k < 3; ++k)
                triangles.push_back(offset + ids->GetId(shell ? 2 - k : k));
    }
    const auto count = vertices.size() / 3;
    w.mesh = std::make_shared<const SurfaceMeshPayload>(
        std::move(vertices), std::move(triangles),
        std::vector<MeshAttribute>{
            {"measurement.valid", 1, std::vector<double>(count, 1)},
            {"measurement.normal", 3, std::move(normals)},
            {"measurement.fit-residual", 1, std::vector<double>(count, 0)},
            {"measurement.support-ratio", 1, std::vector<double>(count, 1)},
            {"measurement.localization-sigma", 1, std::vector<double>(count, 0)},
            {"measurement.boundary-complete", 1, std::vector<double>(count, 1)}});
    w.archive.params.maxBoundaryError = 0.5;
    w.archive.params.materialThreshold = 0.5;
    SetAnalyticRadialSource(w,true);
    // 完整球壳按每原始面九点积分，沿用归档的可选计算时限。
    // 未配置时保持不限时，CTest 负责测试进程的运行上限。
    w.deadline = WorkLimit(w.archive.limits.deadlineMilliseconds).GetDeadline();
    return w;
}
void TestRayDefinitions()
{
    const auto countDisplay=[](const ThicknessDisplaySampling::Corners& p,double spacing,double& fraction) {
        std::size_t count=0;fraction=0;
        ThicknessDisplaySampling::Visit(p,spacing,[]{},[&](const auto& triangle){++count;fraction+=triangle.fraction;});
        return count;
    };
    double largeArea=0,smallArea=0;
    const auto largeCount=countDisplay({ThicknessPoint{0,0,0},ThicknessPoint{12,0,0},ThicknessPoint{0,12,0}},1,largeArea);
    const auto smallCount=countDisplay({ThicknessPoint{0,0,0},ThicknessPoint{.25,0,0},ThicknessPoint{0,.25,0}},1,smallArea);
    Check(largeCount>1 && smallCount==1 && largeArea==1 && smallArea==1,
        "local display density and exact area fractions do not propagate the largest edge to small triangles");
    const ThicknessDisplaySampling::Corners displayNeighbors[2]{
        {ThicknessPoint{0,0,0},ThicknessPoint{3.7,0,0},ThicknessPoint{0,12,0}},
        {ThicknessPoint{3.7,0,0},ThicknessPoint{0,0,0},ThicknessPoint{1.5,-.2,0}}};
    std::set<double> shared[2];double fractions[2]{};
    for(unsigned side=0;side<2;++side)
        ThicknessDisplaySampling::Visit(displayNeighbors[side],1,[]{},[&](const auto& triangle){
            fractions[side]+=triangle.fraction;
            for(const auto& bary:triangle.bary)if(bary[2]==0)shared[side].insert(bary[side==0?1:0]);
        });
    Check(shared[0]==shared[1] && shared[0].size()>2 && fractions[0]==1 && fractions[1]==1,
        "neighbor triangles with different local density share the same dyadic edge and conserve area");
    auto slab = BuildSlab();
    slab.archive.params.directionCount = 9;
    slab.archive.params.evaluationBounds = std::array<double, 6>{2.5, 4.5, 2.5, 4.5, 0, 7};
    auto rays = ThicknessAlgorithm::BuildField(slab);
    Check(rays.status == ThicknessStatus::Succeeded && rays.statistics.minimum &&
              std::abs(*rays.statistics.minimum - 2) < 1e-8,
          "cone candidates retain the normal thickness");
    slab.archive.params.sampleSpacing = 0.5;
    auto finer = ThicknessAlgorithm::BuildField(slab);
    Check(finer.status == ThicknessStatus::Succeeded && rays.field.nodes && finer.field.nodes &&
              rays.field.nodes->size() == finer.field.nodes->size(),
          "display subdivision does not select the measurement sources");
    if (rays.field.nodes && finer.field.nodes && rays.field.nodes->size() == finer.field.nodes->size())
        for (std::size_t i = 0; i < rays.field.nodes->size(); ++i)
        {
            const auto &a = (*rays.field.nodes)[i], &b = (*finer.field.nodes)[i];
            Check(a.index == b.index && a.validWeight == b.validWeight && a.thickness == b.thickness,
                  "Gauss source field is invariant to display sampling");
        }
    auto samples = std::make_shared<std::vector<ThicknessSample>>(4);
    const std::array<double, 4> values{1, 2, 9, 0}, areas{9, 1, 1, 100};
    for (std::size_t i = 0; i < 4; ++i)
    {
        (*samples)[i].thickness = values[i];
        (*samples)[i].area = areas[i];
        (*samples)[i].validity =
            i == 3 ? ThicknessValidity::LowSurfaceQuality : ThicknessValidity::Valid;
    }
    auto neighbors = std::make_shared<ThicknessAlgorithm::Neighbors>(
        4,
        std::array<std::size_t, 3>{ThicknessAlgorithm::noNeighbor, ThicknessAlgorithm::noNeighbor,
                                   ThicknessAlgorithm::noNeighbor});
    auto weighted = ThicknessAlgorithm::BuildEvaluation(
        {samples, neighbors, 1}, slab.archive.evaluation, slab.archive.params, slab.archive.limits,
        slab.cancelled, slab.deadline);
    Check(weighted.statistics.mean && std::abs(*weighted.statistics.mean - 20.0 / 11) < 1e-12 &&
              weighted.statistics.quantiles[1] && *weighted.statistics.quantiles[1] == 1 &&
              std::abs(weighted.statistics.coverage - 11.0 / 111) < 1e-12,
          "mean, median and coverage use area rather than vertex density");
    auto tube = BuildSlab();
    GridGeometry3D g;
    g.extent = {0, 11, 0, 11, 0, 11};
    g.dimensions = {12, 12, 12};
    auto labels = std::make_shared<std::vector<std::uint8_t>>(1728, 0);
    for (int z = 0; z < 12; ++z)
        for (int y = 0; y < 12; ++y)
            for (int x = 0; x < 12; ++x)
            {
                const double radius = std::hypot(x - 5.5, y - 5.5);
                (*labels)[x + 12 * (y + 12 * z)] =
                    radius >= 2 && radius <= 4 && z >= 4 && z <= 7 ? 1 : 0;
            }
    tube.labels = std::make_shared<const LabelMap3DPayload>(
        g, LabelMapValues{std::shared_ptr<const std::vector<std::uint8_t>>(labels)});
    tube.source = std::make_shared<const ImageGrid3DPayload>(
        g, ImageValueType::UInt8, 1, labels);
    constexpr std::size_t segments = 48;
    std::vector<double> vertices, normals;
    std::vector<std::uint64_t> triangles;
    for (int ring = 0; ring < 4; ++ring)
        for (std::size_t i = 0; i < segments; ++i)
        {
            const double angle = 2 * 3.14159265358979323846 * i / segments;
            const double radius = ring < 2 ? 4 : 2, z = ring % 2 ? 7.5 : 3.5;
            vertices.insert(vertices.end(),
                            {5.5 + radius * std::cos(angle), 5.5 + radius * std::sin(angle), z});
            normals.insert(normals.end(), {std::cos(angle), std::sin(angle), 0});
        }
    for (std::size_t i = 0; i < segments; ++i)
    {
        const auto j = (i + 1) % segments, ob = i, obn = j, ot = i + segments, otn = j + segments;
        const auto ib = i + 2 * segments, ibn = j + 2 * segments, it = i + 3 * segments,
                   itn = j + 3 * segments;
        const std::array<std::uint64_t, 24> faces{ob,  obn, otn, ob,  otn, ot, ib,  itn,
                                                  ibn, ib,  it,  itn, ob,  ib, ibn, ob,
                                                  ibn, obn, ot,  itn, it,  ot, otn, itn};
        triangles.insert(triangles.end(), faces.begin(), faces.end());
    }
    const auto count = vertices.size() / 3;
    tube.mesh = std::make_shared<const SurfaceMeshPayload>(
        std::move(vertices), std::move(triangles),
        std::vector<MeshAttribute>{
            {"measurement.valid", 1, std::vector<double>(count, 1)},
            {"measurement.normal", 3, std::move(normals)},
            {"measurement.fit-residual", 1, std::vector<double>(count, 0)},
            {"measurement.support-ratio", 1, std::vector<double>(count, 1)},
            {"measurement.localization-sigma", 1, std::vector<double>(count, 0)},
            {"measurement.boundary-complete", 1, std::vector<double>(count, 1)}});
    tube.archive.params.maxBoundaryError = 0.5;
    tube.archive.params.materialThreshold = 0.5;
    SetAnalyticRadialSource(tube,false);
    const auto wall = ThicknessAlgorithm::BuildField(tube);
    std::cout << "tube status=" << unsigned(wall.status) << " min=" << wall.statistics.minimum.value_or(-1)
              << " message=" << wall.message << '\n';
    const auto radial = ThicknessAlgorithm::GetValue(wall.field, {7.5, 5.5, 5.5});
    Check(wall.status == ThicknessStatus::Succeeded && radial && std::abs(*radial - 2) < 0.05,
          "tube mid-height query measures radial wall; cap normals are outside this analytic reference");
}

void Algorithm()
{
    failures += GetMaterialFieldTestFailures();
    failures += GetGrayRayTestFailures();
    using namespace ThicknessMath;
    const ThicknessPoint ns{std::sqrt(3.0) / 2, 0, 0.5}, no{-0.5, 0, -std::sqrt(3.0) / 2};
    const auto delta = Scale(Sub(ns, no), 1.5);
    const auto offset = GetNormalOffset(delta, Scale(ns, 3), Scale(no, 7));
    Check(offset && std::abs(*offset - 3) < 1e-12 && std::abs(*offset - Length(delta)) > 0.01,
          "common normal displacement recovers two half-offset surfaces, not the chord or unit bisector");
    Check(!GetNormalOffset(delta, ns, ns) && !GetNormalOffset(delta, {}, no),
          "undefined endpoint normals cannot manufacture a thickness");
    for (double angle : {.1,.4,1.2}) {
        const ThicknessPoint source{0,0,1},direction{0,0,1},opposite{std::cos(angle),0,-std::sin(angle)};
        const auto lower = GetNormalOffset(Scale(direction,7),source,opposite);
        Check(lower && *lower>=7*Dot(direction,source)/2,
            "common-normal displacement respects the missing-direction lower bound");
    }
    ThicknessAlgorithm::Field query;
    query.geometry.extent = {-2, -1, 7, 8, 3, 4};
    query.geometry.dimensions = {2, 2, 2};
    query.geometry.origin = {10, -20, 30};
    query.geometry.spacing = {0.2, 1, 2};
    query.geometry.direction = {0, -1, 0, 1, 0, 0, 0, 0, 1};
    auto nodes = std::make_shared<std::vector<ThicknessNode>>();
    const std::array<double, 8> values{2, 4, 0, 8, 10, 0, 14, 16};
    for (unsigned corner = 0; corner < 8; ++corner)
        nodes->push_back({{-2 + int(corner & 1), 7 + int((corner >> 1) & 1), 3 + int(corner >> 2)},
                           values[corner] ? 1.0 : 0.0, 1, values[corner]});
    std::sort(nodes->begin(), nodes->end(), [](const auto &a, const auto &b) { return a.index < b.index; });
    query.nodes = nodes;
    const auto interpolated = ThicknessAlgorithm::GetValue(query, {2.75, -20.35, 36.5});
    Check(interpolated && std::abs(*interpolated - 5.6875) < 1e-11,
          "rotated anisotropic field preserves XYZ missing-corner interpolation order");
    Check(!ThicknessAlgorithm::GetValue(query, {2.2, -20.36, 36.4}),
          "invalid nearest corner rejects query before interpolation");
    Check(!ThicknessAlgorithm::GetValue(query, {100, 100, 100}), "outside grid has no field value");
    TestRayDefinitions();
    auto shell = ThicknessAlgorithm::BuildField(BuildShell());
    std::cout << "shell status=" << unsigned(shell.status) << " min=" << shell.statistics.minimum.value_or(-1)
              << " message=" << shell.message << '\n';
    Check(shell.status == ThicknessStatus::Succeeded && shell.statistics.minimum &&
              std::abs(*shell.statistics.minimum - 2) < 0.05,
          "closed sphere shell measures wall, not diameter");
    const auto seededShell = ThicknessAlgorithm::BuildField(BuildShell(false));
    Check(seededShell.status == ThicknessStatus::Succeeded && seededShell.statistics.validCount > 0,
          "source gray field supplies the cavity boundary missing from the seed mesh");
    auto w = BuildSlab();
    auto result = ThicknessAlgorithm::BuildField(w);
    Check(result.status == ThicknessStatus::Succeeded, "slab analysis succeeds");
    if (result.status != ThicknessStatus::Succeeded)
    {
        std::cerr << result.message << '\n';
        return;
    }
    Check(result.statistics.minimum && std::abs(*result.statistics.minimum - 2) < 1e-8,
          "slab minimum=2");
    Check(result.statistics.maximum && std::abs(*result.statistics.maximum - 2) < 1e-8,
          "slab maximum=2");
    Check(result.statistics.validCount > 0 && result.field.nodes &&
              std::any_of(result.field.nodes->begin(), result.field.nodes->end(),
                  [](const auto &n) { return n.totalWeight > n.validWeight && n.validWeight > 0; }),
          "invalid sources reduce node support, while valid-only means remain queryable");
    Check(std::abs(result.statistics.evaluatedArea - 64) < 1e-8,
          "both-side total area includes invalid sides");
    {
        // 16 mm 平板跨过真实生产缓存的纯块与末端部分块；显式预算关闭缓存作独立对照。
        auto thick=BuildSlab();auto geometry=thick.labels->GetGeometry();
        geometry.extent={0,7,0,7,0,23};geometry.dimensions={8,8,24};
        auto values=std::make_shared<std::vector<std::uint8_t>>(8U*8U*24U);
        auto labels=std::make_shared<std::vector<std::uint64_t>>(values->size());
        for (int z=4;z<=19;++z) for (int y=0;y<8;++y) for (int x=0;x<8;++x) {
            const auto index=std::size_t(x+8*(y+8*z));(*values)[index]=100;(*labels)[index]=1;
        }
        const auto& sourceVertices=thick.mesh->GetPointValues();
        std::vector<double> vertices(sourceVertices.begin(),sourceVertices.end());
        for (std::size_t i=2;i<vertices.size();i+=3) vertices[i]=(vertices[i]-1.5)*8+3.5;
        thick.mesh=std::make_shared<const SurfaceMeshPayload>(MeshReadArray<double>(std::move(vertices)),
            thick.mesh->GetTriangleIndices(),thick.mesh->GetPointFields(),thick.mesh->GetCoordinateFrame());
        thick.labels=std::make_shared<const LabelMap3DPayload>(geometry,LabelMapValues{std::shared_ptr<const std::vector<std::uint64_t>>(labels)});
        thick.source=std::make_shared<const ImageGrid3DPayload>(geometry,ImageValueType::UInt8,1,values);
        thick.archive.params.maxDistance=30;thick.archive.evaluation.upper=30;thick.archive.evaluation.histogramRange={0,30};
        const auto cached=ThicknessAlgorithm::BuildField(thick);
        thick.archive.limits.maxWorkingBytes=1024U*1024U*1024U;
        const auto uncached=ThicknessAlgorithm::BuildField(thick);
        const auto sameNodes=[](const auto& a,const auto& b) {
            if (!a.field.nodes || !b.field.nodes || a.field.nodes->size()!=b.field.nodes->size()) return false;
            for (std::size_t i=0;i<a.field.nodes->size();++i) {
                const auto& x=(*a.field.nodes)[i];const auto& y=(*b.field.nodes)[i];
                if (x.index!=y.index || x.validWeight!=y.validWeight || x.totalWeight!=y.totalWeight || x.thickness!=y.thickness) return false;
            }
            return true;
        };
        Check(cached.status==ThicknessStatus::Succeeded && uncached.status==ThicknessStatus::Succeeded
            && sameNodes(cached,uncached) && cached.statistics.minimum && std::abs(*cached.statistics.minimum-16)<1e-8,
            "production uniform-grid cache preserves the complete Gauss9/Q1 field of a 16mm slab");
        auto mask=std::make_shared<std::vector<std::uint8_t>>(values->size(),1);
        (*mask)[3+8*(3+8*12)]=0;
        thick.source=std::make_shared<const ImageGrid3DPayload>(geometry,ImageValueType::UInt8,1,values,mask);
        thick.archive.limits.maxWorkingBytes.reset();
        const auto maskedCached=ThicknessAlgorithm::BuildField(thick);
        thick.archive.limits.maxWorkingBytes=1024U*1024U*1024U;
        const auto maskedUncached=ThicknessAlgorithm::BuildField(thick);
        const auto validMass=[](const auto& candidate) {
            double mass=0;if(candidate.field.nodes) for(const auto& node:*candidate.field.nodes) mass+=node.validWeight;return mass;
        };
        Check(maskedCached.status==ThicknessStatus::Succeeded && maskedUncached.status==ThicknessStatus::Succeeded
            && sameNodes(maskedCached,maskedUncached) && validMass(maskedCached)<validMass(cached),
            "invalid interior nodes prevent uniform-block certification and reduce measured support");
    }
    auto rotated = BuildSlab();
    auto g = rotated.labels->GetGeometry();
    g.extent = {-4, 3, 8, 15, 2, 9};
    g.spacing = {1, 2, 3};
    g.origin = {10, 20, 30};
    g.direction = {0, -1, 0, 1, 0, 0, 0, 0, 1};
    const auto& sourceVertices = rotated.mesh->GetPointValues();
    std::vector<double> vertices(sourceVertices.begin(),sourceVertices.end());
    for (std::size_t i = 0; i < vertices.size(); i += 3)
    {
        const double x = vertices[i] - 4, y = vertices[i + 1] + 8, z = vertices[i + 2] + 2;
        vertices[i] = 10 - 2 * y;
        vertices[i + 1] = 20 + x;
        vertices[i + 2] = 30 + 3 * z;
    }
    rotated.labels = std::make_shared<const LabelMap3DPayload>(g, rotated.labels->GetValues());
    // 冻结存储路径：values 已是 SPI 冻结存储，不能再走 DataBytes 构造（会触发重拷贝/类型不匹配）。
    rotated.source = ImageGrid3DPayload::CreateFromFrozen(
        g, rotated.source->GetValueType(), rotated.source->GetComponentCount(),
        rotated.source->GetValues(), rotated.source->GetValidityMask(),
        rotated.source->GetScalarRange(), rotated.source->GetMetadata());
    rotated.mesh = std::make_shared<const SurfaceMeshPayload>(
        MeshReadArray<double>(std::move(vertices)), rotated.mesh->GetTriangleIndices(),
        rotated.mesh->GetPointFields(), rotated.mesh->GetCoordinateFrame());
    rotated.archive.params.maxDistance = 30;
    rotated.archive.params.sampleSpacing = 3;
    rotated.archive.evaluation.upper = 10;
    const auto oriented = ThicknessAlgorithm::BuildField(rotated);
    Check(oriented.status == ThicknessStatus::Succeeded && oriented.statistics.minimum &&
              std::abs(*oriented.statistics.minimum - 6) < 1e-7,
          "anisotropic rotated nonzero extent uses physical lengths");
    auto allParts = BuildSlab();
    auto partLabels = std::make_shared<std::vector<std::uint64_t>>(512, 0);
    for (int z=2; z<=3; ++z) for (int y=2; y<=5; ++y) for (int x=2; x<=5; ++x)
        (*partLabels)[x+8*(y+8*z)] = (x%2) ? 1 : 2;
    allParts.labels = std::make_shared<const LabelMap3DPayload>(allParts.labels->GetGeometry(),
        LabelMapValues{std::shared_ptr<const std::vector<std::uint64_t>>(partLabels)});
    allParts.archive.input.materialLabels.clear();
    const auto allResult = ThicknessAlgorithm::BuildField(allParts);
    allParts.archive.input.materialLabels = {1,2};
    const auto selectedResult = ThicknessAlgorithm::BuildField(allParts);
    bool sameField = allResult.field.nodes && selectedResult.field.nodes &&
        allResult.field.nodes->size()==selectedResult.field.nodes->size();
    if(sameField) for(std::size_t i=0;i<allResult.field.nodes->size();++i) {
        const auto &a=(*allResult.field.nodes)[i], &b=(*selectedResult.field.nodes)[i];
        sameField=sameField && a.index==b.index && a.validWeight==b.validWeight && a.thickness==b.thickness;
    }
    Check(allResult.status==ThicknessStatus::Succeeded && selectedResult.status==ThicknessStatus::Succeeded &&
        allResult.statistics.validCount==result.statistics.validCount && sameField,
        "all nonzero component labels and an explicit material set produce the same normal-offset field");
    allParts.archive.input.materialLabels={0};
    Check(ThicknessAlgorithm::BuildField(allParts).status==ThicknessStatus::InvalidInput,
        "background label cannot be supplied as selected material");
    auto wide = BuildSlab();
    const auto hugeLabel = std::numeric_limits<std::uint64_t>::max() - 2;
    auto integers = std::make_shared<std::vector<std::uint64_t>>(512, 0);
    for (int z = 2; z <= 3; ++z)
        for (int y = 2; y <= 5; ++y)
            for (int x = 2; x <= 5; ++x)
                (*integers)[x + 8 * (y + 8 * z)] = hugeLabel;
    wide.labels = std::make_shared<const LabelMap3DPayload>(
        wide.labels->GetGeometry(),
        LabelMapValues{std::shared_ptr<const std::vector<std::uint64_t>>(integers)});
    wide.archive.input.materialLabels = {hugeLabel};
    const auto exactLabel = ThicknessAlgorithm::BuildField(wide);
    Check(exactLabel.status == ThicknessStatus::Succeeded &&
              exactLabel.statistics.validCount == result.statistics.validCount,
          "uint64 material identity never rounds through double");
    auto large = ThicknessAlgorithm::BuildField(BuildSlab(1e8, 0.001));
    Check(large.status == ThicknessStatus::Succeeded && large.statistics.minimum &&
              std::abs(*large.statistics.minimum - 0.002) < 5e-8,
          "large origin preserves small thickness");
    auto attrs = w.mesh->GetPointFields();
    attrs.back().values = MeshReadArray<double>(std::vector<double>(8, 0));
    w.mesh = std::make_shared<const SurfaceMeshPayload>(w.mesh->GetPointValues(),
        w.mesh->GetTriangleIndices(), attrs, w.mesh->GetCoordinateFrame());
    Check(ThicknessAlgorithm::BuildField(w).status == ThicknessStatus::Succeeded,
          "local gray measurement accepts component-filtered seed provenance");
    w = BuildSlab();
    const auto& sourceTriangles = w.mesh->GetTriangleIndices();
    std::vector<std::uint64_t> triangles(sourceTriangles.begin(),sourceTriangles.end());
    triangles.resize(triangles.size() - 3);
    w.mesh = std::make_shared<const SurfaceMeshPayload>(w.mesh->GetPointValues(),
        MeshReadArray<std::uint64_t>(std::move(triangles)), w.mesh->GetPointFields(), w.mesh->GetCoordinateFrame());
    Check(ThicknessAlgorithm::BuildField(w).status == ThicknessStatus::Succeeded,
          "an open seed mesh retains supported local measurements");
    w = BuildSlab();
    w.cancelled->store(true);
    Check(ThicknessAlgorithm::BuildField(w).status == ThicknessStatus::Cancelled,
          "cancel before work");
    w = BuildSlab();
    w.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    Check(ThicknessAlgorithm::BuildField(w).status == ThicknessStatus::DeadlineExceeded,
          "absolute deadline");
    w = BuildSlab();
    w.archive.limits.maxSamples = 1;
    Check(ThicknessAlgorithm::BuildField(w).status == ThicknessStatus::BudgetExceeded,
          "no hidden sample downgrade");
    w = BuildSlab();
    auto labels = std::make_shared<std::vector<std::uint64_t>>(512, 0);
    for (int z = 2; z <= 3; ++z)
        for (int y = 2; y <= 5; ++y)
            for (int x = 2; x <= 5; ++x)
                (*labels)[x + 8 * (y + 8 * z)] = 1;
    (*labels)[3 + 8 * (3 + 8 * 2)] = 2;
    w.labels = std::make_shared<const LabelMap3DPayload>(
        w.labels->GetGeometry(),
        LabelMapValues{std::shared_ptr<const std::vector<std::uint64_t>>(labels)});
    const auto foreign = ThicknessAlgorithm::BuildField(w);
    const auto validMass = [](const auto &candidate) {
        double sum = 0; if (candidate.field.nodes) for (const auto &node : *candidate.field.nodes) sum += node.validWeight;
        return sum;
    };
    Check(foreign.status == ThicknessStatus::IncompleteBoundary ||
              (foreign.status == ThicknessStatus::Succeeded && validMass(foreign) < validMass(result)),
          "foreign material nodes cannot support the selected material path");
    TestCpuEngineParity();
}
void Evaluation()
{
    auto w = BuildSlab();
    auto result = ThicknessAlgorithm::BuildField(w);
    auto evaluation = w.archive.evaluation;
    evaluation.lower = 2.1;
    evaluation.upper = 3;
    auto changed = ThicknessAlgorithm::BuildEvaluation(result.field, evaluation, w.archive.params,
                                                       w.archive.limits, w.cancelled, w.deadline);
    Check(changed.status == ThicknessStatus::Succeeded && !changed.regions.empty(),
          "thin regions found");
    Check(changed.statistics.minimum && *changed.statistics.minimum > 1.99,
          "invalid zero excluded");
    Check(changed.statistics.quantiles[1] && std::abs(*changed.statistics.quantiles[1] - 2) < 1e-8,
          "weighted median");
    Check(changed.field.samples == nullptr,
          "evaluation does not manufacture a replacement numerical field");
    auto samples = std::make_shared<std::vector<ThicknessSample>>(*result.field.samples);
    for (auto &sample : *samples)
    {
        sample.validity = ThicknessValidity::LowSurfaceQuality;
        sample.thickness = 0;
    }
    ThicknessAlgorithm::Field invalid{samples, result.field.neighbors, result.field.subdivisions};
    auto empty = ThicknessAlgorithm::BuildEvaluation(invalid, evaluation, w.archive.params,
                                                     w.archive.limits, w.cancelled, w.deadline);
    Check(empty.status == ThicknessStatus::NoValidSamples && !empty.statistics.minimum &&
              empty.statistics.coverage == 0,
          "all invalid has no fabricated minimum");
}
class Control final : public FeatureHostControl
{
  public:
    bool AttachInput(HostInputBinding input) override
    {
        if (isRejectAttach)
            return false;
        binding = std::move(input);
        if (isThrowAttach)
            throw std::runtime_error("Injected attach failure");
        return true;
    }
    bool DetachInput(std::string_view) override
    {
        ++detachCalls;
        binding = {};
        return true;
    }
    bool SetActiveViews(const std::vector<std::string> &) override
    {
        return true;
    }
    bool SetViewStatus(const std::vector<std::string> &, const std::string &) override
    {
        return true;
    }
    bool SendSceneDelta(FeatureSceneDelta value) override
    {
        delta = std::move(value);
        return true;
    }
    bool SendOwnerComplete(std::function<void()> complete) override
    {
        complete();
        return true;
    }
    bool SendWorkAvailable() override
    {
        return true;
    }
    std::uint64_t GetAttachmentId() const noexcept override
    {
        return attachmentId;
    }
    bool GetSemanticTargetValid(const HostSemanticTarget&) const override
    {
        return isSemanticTargetValid;
    }
    std::uint64_t attachmentId = 1;
    bool isSemanticTargetValid = false;
    bool isThrowAttach = false;
    bool isRejectAttach = false;
    int detachCalls = 0;
    HostInputBinding binding;
    FeatureSceneDelta delta;
};
ThicknessInput Publish(const std::shared_ptr<TestDataPort> &data,
                       const ThicknessAlgorithm::Work &work)
{
    ThicknessInput input = work.archive.input;
    input.source = {data->CreateDataEntityId(), 1};
    input.labels = {data->CreateDataEntityId(), 1};
    input.mesh = {data->CreateDataEntityId(), 1};
    DataTransaction transaction;
    transaction.outputs = {{input.source.entityId, 0, DataTypes::imageGrid3D, {}, work.source, {}},
                           {input.labels.entityId,
                            0,
                            DataTypes::labelMap3D,
                            {{"source-volume", input.source}},
                            work.labels,
                            {}},
                           {input.mesh.entityId,
                            0,
                            DataTypes::surfaceMesh,
                            {{"source-volume", input.source}},
                            work.mesh,
                            {}}};
    const auto old = data->GetDataBinding(data->GetDataGraph(), primaryVolumeBinding)
                         .value_or(DataBinding{std::string(primaryVolumeBinding), {}, 0});
    transaction.bindings.push_back(
        {std::string(primaryVolumeBinding), old.revision, true, old.target, input.source});
    Check(data->SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded,
          "publish fixture input");
    return input;
}
void Wait(const std::shared_ptr<WallThicknessHostFeature> &feature, int &completions)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (completions == 0 && std::chrono::steady_clock::now() < deadline)
    {
        feature->OnHostTick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(completions == 1, "exactly one completion");
}
class CountedData final : public TestDataPort
{
  public:
    DataObserverId AttachDataChange(DataChangeCallback callback) override
    {
        const auto id = TestDataPort::AttachDataChange(std::move(callback));
        if (id)
            ++count;
        return id;
    }
    bool DetachDataChange(DataObserverId id) override
    {
        const bool removed = TestDataPort::DetachDataChange(id);
        if (removed)
            --count;
        return removed;
    }
    int count = 0;
};
void TestExactSurfaceVolume()
{
    const auto data = std::make_shared<TestDataPort>();
    const auto work = BuildSlab();
    const auto original = Publish(data, work);
    const DataRevisionRef crop{data->CreateDataEntityId(), 1};
    const DataRevisionRef nestedCrop{data->CreateDataEntityId(), 1};
    const DataRevisionRef mesh{data->CreateDataEntityId(), 1};
    const DataRevisionRef labels{data->CreateDataEntityId(), 1};
    DataTransaction transaction;
    transaction.outputs = {
        {crop.entityId, 0, DataTypes::imageGrid3D, {{"source-data", original.source}}, work.source, {}},
        {nestedCrop.entityId, 0, DataTypes::imageGrid3D, {{"crop-parent-output", crop}}, work.source, {}},
        {mesh.entityId, 0, DataTypes::surfaceMesh, {{"source-volume", nestedCrop}}, work.mesh, {}},
        {labels.entityId, 0, DataTypes::labelMap3D, {{"source-volume", nestedCrop}}, work.labels, {}}
    };
    Check(data->SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded,
        "publish A -> B -> C volumes and C's formal surface");
    auto archive = work.archive;
    archive.input = original;
    archive.input.mesh = mesh;
    std::vector<DataExpectation> expectations;
    bool rejected = false;
    try { (void)ThicknessData::BuildWork(*data, data->GetDataGraph(), archive, expectations); }
    catch (const std::invalid_argument&) { rejected = true; }
    Check(rejected, "B4-03: ancestor A with A labels and C surface is rejected");
    archive.input.source = nestedCrop;
    archive.input.labels = labels;
    bool accepted = false;
    try { accepted = ThicknessData::BuildWork(*data, data->GetDataGraph(), archive, expectations).mesh != nullptr; }
    catch (const std::exception&) {}
    Check(accepted, "B4-03: exact C volume, labels and C surface remain legal");
    if (!failures) std::cout << "PASS B4-03 exact surface source and lineage\n";
}

struct RoiLineageFixture
{
    std::shared_ptr<TestDataPort> data;
    ThicknessAlgorithm::Work work;
    ThicknessInput input;
    DataRevisionRef source, labels, mesh, roi;
    RoiDefinition initial, updated;
};

RoiLineageFixture BuildRoiLineageFixture()
{
    RoiLineageFixture fixture;
    fixture.data = std::make_shared<TestDataPort>();
    fixture.work = BuildSlab();
    fixture.input = Publish(fixture.data, fixture.work);
    fixture.source = fixture.input.source;
    fixture.roi = {fixture.data->CreateDataEntityId(), 1};
    const auto makeBox = [](double scale) {
        RoiNode node;
        node.kind = RoiNodeKind::Primitive;
        node.primitive.shape = RoiShape::Box;
        node.primitive.localToSource = {scale, 0, 0, 3.5,
                                        0, scale, 0, 3.5,
                                        0, 0, scale, 3.5,
                                        0, 0, 0, 1};
        return node;
    };
    fixture.initial.source = fixture.source;
    fixture.initial.nodes = {makeBox(2.5)};
    fixture.updated.source = fixture.source;
    fixture.updated.nodes = {makeBox(2.0)};
    DataTransaction roiTransaction;
    roiTransaction.outputs.push_back(
        {fixture.roi.entityId, 0, DataTypes::roiGeometry,
         RoiEvaluator::GetInputs(fixture.initial),
         std::make_shared<const RoiGeometryPayload>(fixture.initial), {}});
    Check(fixture.data->SetDataCommit(std::move(roiTransaction)).status ==
              DataCommitStatus::Succeeded,
          "#489 publish ROI v1");
    fixture.labels = {fixture.data->CreateDataEntityId(), 1};
    fixture.mesh = {fixture.data->CreateDataEntityId(), 1};
    DataTransaction derived;
    derived.outputs = {
        {fixture.labels.entityId, 0, DataTypes::labelMap3D,
         {{"source-volume", fixture.source}, {"analysis-roi", fixture.roi}},
         fixture.work.labels, {}},
        {fixture.mesh.entityId, 0, DataTypes::surfaceMesh,
         {{"source-volume", fixture.source}, {"analysis-roi", fixture.roi}},
         fixture.work.mesh, {}}};
    Check(fixture.data->SetDataCommit(std::move(derived)).status ==
              DataCommitStatus::Succeeded,
          "#489 publish labels/mesh derived from ROI v1");
    fixture.work.archive.input.source = fixture.source;
    fixture.work.archive.input.labels = fixture.labels;
    fixture.work.archive.input.mesh = fixture.mesh;
    return fixture;
}

bool PublishRoiGeneration(const RoiLineageFixture &fixture, const RoiDefinition &definition,
                          DataGeneration expectedGeneration)
{
    DataTransaction transaction;
    transaction.outputs.push_back(
        {fixture.roi.entityId, expectedGeneration, DataTypes::roiGeometry,
         RoiEvaluator::GetInputs(definition),
         std::make_shared<const RoiGeometryPayload>(definition), {}});
    return fixture.data->SetDataCommit(std::move(transaction)).status ==
           DataCommitStatus::Succeeded;
}

bool PublishHead(const RoiLineageFixture &fixture, const DataRevisionRef &head, DataTypeId type,
                 std::vector<DataInputRef> inputs, std::shared_ptr<const IDataPayload> payload)
{
    DataTransaction transaction;
    transaction.outputs.push_back(
        {head.entityId, head.generation, type, std::move(inputs), std::move(payload), {}});
    return fixture.data->SetDataCommit(std::move(transaction)).status ==
           DataCommitStatus::Succeeded;
}

void TestHistoricalRoiLineage()
{
    // #489：标签/表面按 ROI v1 冻结派生，随后 ROI 经 UpdateTarget 升到 v2。
    // 历史 ROI 祖先不能作为实体头断言使结果陈旧；精确源/标签/表面仍严格。
    auto fixture = BuildRoiLineageFixture();
    std::vector<DataExpectation> expectations;
    bool accepted = false;
    try
    {
        accepted = ThicknessData::BuildWork(*fixture.data, fixture.data->GetDataGraph(),
                                            fixture.work.archive, expectations)
                       .mesh != nullptr;
    }
    catch (const std::exception &) {}
    Check(accepted, "#489 exact source with historical ROI ancestry is accepted");
    Check(ThicknessData::GetCurrent(fixture.data->GetDataGraph(), expectations),
          "#489 historical ROI ancestry keeps the input lineage current");

    Check(PublishRoiGeneration(fixture, fixture.updated, 1), "#489 update ROI v1 to v2");
    expectations.clear();
    accepted = false;
    try
    {
        accepted = ThicknessData::BuildWork(*fixture.data, fixture.data->GetDataGraph(),
                                            fixture.work.archive, expectations)
                       .mesh != nullptr;
    }
    catch (const std::exception &) {}
    Check(accepted, "#489 ROI UpdateTarget keeps frozen labels/mesh current");
    Check(ThicknessData::GetCurrent(fixture.data->GetDataGraph(), expectations),
          "#489 historical ROI ancestor is not asserted as an entity head");

    auto explicitRoi = fixture.work.archive;
    explicitRoi.params.evaluationRoi = DataRevisionRef{fixture.roi.entityId, 2};
    expectations.clear();
    accepted = false;
    try
    {
        accepted = ThicknessData::BuildWork(*fixture.data, fixture.data->GetDataGraph(),
                                            explicitRoi, expectations)
                       .mesh != nullptr;
    }
    catch (const std::exception &) {}
    Check(accepted, "#489 explicit current evaluation ROI accepts historical ancestry");
    Check(ThicknessData::GetCurrent(fixture.data->GetDataGraph(), expectations),
          "#489 explicit current evaluation ROI keeps the lineage current");

    Check(PublishRoiGeneration(fixture, fixture.initial, 2), "#489 update ROI v2 to v3");
    Check(!ThicknessData::GetCurrent(fixture.data->GetDataGraph(), expectations),
          "#489 superseded explicit evaluation ROI still invalidates");
    bool stale = false;
    try
    {
        (void)ThicknessData::BuildWork(*fixture.data, fixture.data->GetDataGraph(), explicitRoi,
                                       expectations);
    }
    catch (const std::invalid_argument &error)
    {
        stale = std::string(error.what()) == "Input lineage is stale.";
    }
    Check(stale, "#489 explicit evaluation ROI generation change is rejected");

    const auto checkNewHead = [](RoiLineageFixture &fresh, const std::string &name,
                                 const std::function<bool()> &publish)
    {
        std::vector<DataExpectation> captured;
        bool baseline = false;
        try
        {
            baseline = ThicknessData::BuildWork(*fresh.data, fresh.data->GetDataGraph(),
                                                fresh.work.archive, captured)
                           .mesh != nullptr;
        }
        catch (const std::exception &) {}
        Check(baseline, ("#489 baseline before " + name + " generation change").c_str());
        Check(publish(), ("#489 publish " + name + " generation 2").c_str());
        Check(!ThicknessData::GetCurrent(fresh.data->GetDataGraph(), captured),
              ("#489 " + name + " generation change is stale").c_str());
        bool rejected = false;
        try
        {
            (void)ThicknessData::BuildWork(*fresh.data, fresh.data->GetDataGraph(),
                                           fresh.work.archive, captured);
        }
        catch (const std::invalid_argument &error)
        {
            rejected = std::string(error.what()) == "Input lineage is stale.";
        }
        Check(rejected, ("#489 BuildWork rejects after " + name + " generation change").c_str());
    };
    {
        auto fresh = BuildRoiLineageFixture();
        checkNewHead(fresh, "source", [&fresh] {
            return PublishHead(fresh, fresh.source, DataTypes::imageGrid3D, {}, fresh.work.source);
        });
    }
    {
        auto fresh = BuildRoiLineageFixture();
        checkNewHead(fresh, "labels", [&fresh] {
            return PublishHead(fresh, fresh.labels, DataTypes::labelMap3D,
                {{"source-volume", fresh.source}, {"analysis-roi", fresh.roi}},
                fresh.work.labels);
        });
    }
    {
        auto fresh = BuildRoiLineageFixture();
        checkNewHead(fresh, "mesh", [&fresh] {
            return PublishHead(fresh, fresh.mesh, DataTypes::surfaceMesh,
                {{"source-volume", fresh.source}, {"analysis-roi", fresh.roi}},
                fresh.work.mesh);
        });
    }
    if (!failures) std::cout << "PASS #489 historical ROI ancestry and stale heads\n";
}

bool SameThicknessValues(const std::vector<ThicknessCudaPath::Value> &left,
                         const std::vector<ThicknessCudaPath::Value> &right)
{
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (left[i].valid != right[i].valid ||
            std::memcmp(&left[i].thickness, &right[i].thickness, sizeof(double)) != 0)
            return false;
    return true;
}

void TestCpuEngineParity()
{
    constexpr double pi = 3.14159265358979323846;
    auto slab = BuildSlab();
    ThicknessCudaPath::Input input;
    input.extent = slab.labels->GetGeometry().extent;
    input.blocks = {1, 1, 1};
    input.threshold = *slab.archive.params.materialThreshold;
    input.scalarType = ThicknessCudaPath::ScalarType::UInt8;
    input.values = slab.source->GetValues()->data();
    input.valueBytes = slab.source->GetValues()->size();
    ThicknessCudaPath::Params params;
    params.spacing = slab.labels->GetGeometry().spacing;
    params.direction = slab.labels->GetGeometry().direction;
    params.epsilon = 1e-8;
    params.maxDistance = slab.archive.params.maxDistance;
    params.maxBoundaryError = slab.archive.params.maxBoundaryError;
    params.tolerance = 1e-9;
    params.directionCount = 9;
    params.coneCos = std::cos(30 * pi / 180);
    params.coneSin = std::sin(30 * pi / 180);
    for (unsigned di = 1; di < params.directionCount; ++di)
    {
        const double phi = 2 * pi * (di - 1) / (params.directionCount - 1);
        params.phiCos[di] = std::cos(phi);
        params.phiSin[di] = std::sin(phi);
    }
    params.sourceLocal = true;
    std::vector<ThicknessCudaPath::Measurement> requests;
    const std::array<double, 4> heights{1.2, 1.4, 1.6, 1.8};
    for (double z : heights)
        for (double y = 1.5; y <= 6.5; y += 1)
            for (double x = 1.5; x <= 6.5; x += 1)
                requests.push_back({{x, y, z}});
    auto serial = ThicknessCpuPath::Create(input, 1);
    auto parallel = ThicknessCpuPath::Create(input, 8);
    const auto serialValues = serial->Measure(requests, params, [] {});
    const auto parallelValues = parallel->Measure(requests, params, [] {});
    std::size_t valid = 0;
    for (const auto &value : serialValues)
        if (value.valid) ++valid;
    Check(valid > 0, "CPU engine fixture yields valid thickness values");
    Check(SameThicknessValues(serialValues, parallelValues),
          "CPU single-thread and multi-thread measurements are bit-identical");
    std::string reason;
    std::unique_ptr<ThicknessCudaPath::Client> gpu;
    try
    {
        gpu = ThicknessCudaBackendLoader::Create(input, reason, [] {});
    }
    catch (const std::exception &error)
    {
        reason = error.what();
    }
    if (!gpu)
    {
        std::cout << "CPU/CUDA parity skipped: "
                  << (reason.empty() ? "CUDA wall backend unavailable" : reason) << '\n';
        return;
    }
    std::vector<ThicknessCudaPath::Value> gpuValues;
    try
    {
        gpuValues = gpu->Measure(requests, params, [] {});
    }
    catch (const std::exception &error)
    {
        std::cout << "CPU/CUDA parity skipped: " << error.what() << '\n';
        return;
    }
    bool same = gpuValues.size() == serialValues.size();
    double maxDelta = 0;
    std::size_t compared = 0;
    for (std::size_t i = 0; same && i < serialValues.size(); ++i)
    {
        if (gpuValues[i].valid != serialValues[i].valid)
            same = false;
        else if (serialValues[i].valid)
        {
            maxDelta = std::max(maxDelta,
                std::abs(gpuValues[i].thickness - serialValues[i].thickness));
            ++compared;
        }
    }
    Check(same && maxDelta <= 1e-9, "CPU and CUDA backends agree on the test volume");
    if (!failures)
        std::cout << "PASS CPU/CUDA parity compared=" << compared << " maxDelta=" << maxDelta
                  << '\n';
}

void TestCudaUploadCheckpoints()
{
    constexpr std::size_t mib = 1024 * 1024;
    std::vector<std::pair<std::size_t, std::size_t>> writes;
    struct Cancelled {};
    bool cancelled = false;
    try {
        ThicknessCudaPath::UploadChunks(40 * mib, [&] { if (writes.size() == 2) throw Cancelled{}; },
            [&](auto offset, auto length) { writes.emplace_back(offset, length); });
    } catch (const Cancelled&) { cancelled = true; }
    Check(cancelled && writes == decltype(writes){{0, 16 * mib}, {16 * mib, 16 * mib}},
        "B4-05: cancellation after the second copy prevents the remaining upload");
    writes.clear();
    ThicknessCudaPath::UploadChunks(12, {}, [&](auto offset, auto length) { writes.emplace_back(offset, length); });
    Check(writes == decltype(writes){{0, 12}}, "B4-05: small uploads still perform one copy");
    if (!failures) std::cout << "PASS B4-05 pure upload checkpoints\n";
}

void TestCudaWrapperAllocationFailure(const ThicknessCudaPath::Input& input, int armAt)
{
    std::string reason;
    int calls = 0;
    bool threw = false;
    try {
        (void)ThicknessCudaBackendLoader::Create(input, reason, [&] {
            if (++calls == armAt) failNextCudaWrapperAllocation = true;
        });
    } catch (const std::bad_alloc&) { threw = true; }
    const bool armed = std::exchange(failNextCudaWrapperAllocation, false);
    Check(threw && !armed && calls == armAt, "B4-04: host allocation fails after CUDA client creation");
    Check(!GetModuleHandleW(L"WallThicknessCudaBackend.dll"), "B4-04: failed wrapper releases its DLL reference");
}

void TestMockCudaAllocationFailure()
{
    const HANDLE destroyed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Check(destroyed != nullptr, "create mock client destruction event");
    if (!destroyed) return;
    ThicknessCudaPath::Input input;
    input.values = &destroyed;
    input.valueBytes = sizeof(destroyed);
    TestCudaWrapperAllocationFailure(input, 1);
    Check(WaitForSingleObject(destroyed, 0) == WAIT_OBJECT_0,
        "B4-04: mock CUDA client destroyed before the module unloads");
    CloseHandle(destroyed);
    if (!failures) std::cout << "PASS B4-04 mock DLL allocation failure and client/module reclamation\n";
}

void TestRealCudaUploadAndAllocationFailure()
{
    std::vector<std::uint8_t> values(40 * 1024 * 1024, 1);
    ThicknessCudaPath::Input input;
    input.values = values.data();
    input.valueBytes = values.size();
    input.extent = {0, 1023, 0, 1023, 0, 39};
    input.scalarType = ThicknessCudaPath::ScalarType::UInt8;
    input.threshold = 0.5;
    const auto loadRuntime = LoadLibraryExW(L"cudart64_13.dll", nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const auto synchronize = loadRuntime ? reinterpret_cast<int (*)()>(GetProcAddress(loadRuntime, "cudaDeviceSynchronize")) : nullptr;
    const auto memInfo = loadRuntime ? reinterpret_cast<int (*)(std::size_t*, std::size_t*)>(GetProcAddress(loadRuntime, "cudaMemGetInfo")) : nullptr;
    const auto freeBytes = [&] {
        std::size_t free = 0, total = 0;
        if (synchronize && memInfo && synchronize() == 0 && memInfo(&free, &total) == 0) return free;
        return std::size_t{0};
    };
    std::string reason;
    int checks = 0;
    auto warm = ThicknessCudaBackendLoader::Create(input, reason, [&] { ++checks; });
    Check(warm != nullptr && checks >= 7, "B4-05: real CUDA client uploads a multi-chunk volume");
    if (warm) {
        // A second client has an independent set of device resources.
        const auto before = freeBytes();
        const auto module = GetModuleHandleW(L"WallThicknessCudaBackend.dll");
        const auto create = reinterpret_cast<WallCudaCreateFn>(GetProcAddress(module, "WallCudaCreate"));
        const auto destroy = reinterpret_cast<WallCudaDestroyFn>(GetProcAddress(module, "WallCudaDestroy"));
        WallCudaInput api;
        std::copy(input.extent.begin(), input.extent.end(), api.extent);
        api.scalarType = static_cast<int>(input.scalarType);
        api.threshold = input.threshold;
        api.values = input.values;
        api.valueBytes = input.valueBytes;
        void* partial = nullptr;
        char error[256]{};
        int callbacks = 0;
        const auto stop = [](void* count) -> int { return ++*static_cast<int*>(count) == 3; };
        const auto status = create(&api, &partial, error, sizeof(error), stop, &callbacks);
        Check(status == WallCudaCancelled && callbacks == 3 && partial == nullptr,
            "B4-05: actual backend returns WallCudaCancelled after one H2D chunk");
        if (partial) destroy(partial);
        Check(before != 0 && freeBytes() == before, "B4-05: cancelled upload releases its device memory");
    }
    warm.reset();
    if (checks >= 7) {
        const auto before = freeBytes();
        TestCudaWrapperAllocationFailure(input, checks);
        Check(before != 0 && freeBytes() == before, "B4-04: actual CUDA wrapper failure releases device memory");
    }
    if (loadRuntime) FreeLibrary(loadRuntime);
    if (!failures) std::cout << "PASS B4-04 and B4-05 real CUDA allocation failure and chunk cancellation\n";
}

void Lifecycle()
{
    auto data = std::make_shared<TestDataPort>();
    auto control = std::make_shared<Control>();
    auto feature = std::make_shared<WallThicknessHostFeature>();
    ConfigurableInputBindings settings;
    settings.SetOverride(std::string(ThicknessBindingKeys::SelectSample),
        InputBindingOverride::Replace,
        { InputTriggerKind::PointerPress, InputMouseButton::Secondary,
          static_cast<std::uint8_t>(InputModifierFlags::Alt), 0, 0 });
    auto work = BuildSlab();
    ThicknessRequest request;
    request = ThicknessStartRequest{};
    std::get<ThicknessStartRequest>(request).input = Publish(data, work);
    std::get<ThicknessStartRequest>(request).params = work.archive.params;
    std::get<ThicknessStartRequest>(request).evaluation = work.archive.evaluation;
    Check(feature->SendRequest(request).status == ThicknessAdmissionStatus::Unavailable,
          "unattached rejected");
    Check(feature->AttachHost({{}, {}, data, control}), "attach headless feature");
    auto otherControl = std::make_shared<Control>();
    otherControl->attachmentId = 2;
    HostFeatureContext otherContext;
    otherContext.data = data;
    otherContext.host = otherControl;
    Check(!feature->AttachHost(otherContext)
              && !control->binding.featureId.empty()
              && otherControl->binding.featureId.empty(),
          "different attachment id rejected without disturbing the active mount");
    auto interaction=std::make_shared<InteractionController>();
    InteractionControllerAccess::Start(*interaction,{{"sample",InteractionViewClass::ThreeD}},{},{});
    for(auto info:control->binding.actions)InteractionControllerAccess::Register(*interaction,std::move(info),{},{});
    Check(interaction->ImportBindings(settings).GetIsSucceeded(),"统一样本选择改键");
    Check(!feature->AttachHost({{}, {}, data, control}), "duplicate attach rejected");
    auto zeroIdControl = std::make_shared<Control>();
    zeroIdControl->attachmentId = 0;
    auto zeroIdFeature = std::make_shared<WallThicknessHostFeature>();
    Check(!zeroIdFeature->AttachHost({{}, {}, data, zeroIdControl})
              && zeroIdControl->binding.onAction == nullptr,
          "zero attachment id rejected before input attach");
    int completions = 0;
    ThicknessResult outcome;
    Check(feature->SendRequest(request,
                               [&](const auto &r)
                               {
                                   ++completions;
                                   outcome = r;
                               })
                  .status == ThicknessAdmissionStatus::Accepted,
          "start accepted");
    Check(feature->SendRequest(request).status == ThicknessAdmissionStatus::Busy,
          "bounded single task");
    Wait(feature, completions);
    Check(outcome.status == ThicknessStatus::Succeeded && outcome.isActivated,
          "numerical result retained without view");
    const auto snapshot = feature->GetResult(outcome.result);
    Check(snapshot && snapshot->isCurrent && snapshot->statistics.minimum,
          "read immutable public result");
    const auto archive = feature->GetArchive(outcome.result);
    Check(archive && archive->params.maxDistance == std::get<ThicknessStartRequest>(request).params.maxDistance &&
        archive->schemaVersion==3 && archive->input.materialLabels==std::get<ThicknessStartRequest>(request).input.materialLabels,
          "complete recipe recoverable");
    const bool hasSampleTarget = snapshot
        && snapshot->statistics.minimumSample.has_value()
        && bool(control->binding.onTargetInput);
    Check(hasSampleTarget, "sample target callback and valid sample available");
    if (hasSampleTarget)
    {
        control->isSemanticTargetValid = true;
        HostSemanticTarget clickTarget;
        clickTarget.display.data = outcome.result;
        clickTarget.objectId = std::to_string(*snapshot->statistics.minimumSample);
        clickTarget.resultRevision = outcome.result.generation;
        InteractionEvent click;
        click.eventKind = InteractionEventKind::SecondaryPress;
        click.actionId="wallThickness.selectSample";
        click.isAltDown = true;
        const auto pressed = control->binding.onTargetInput(click, clickTarget);
        Check(pressed.isHandled && pressed.isSucceeded
                && feature->GetState().selectedSample
                    == snapshot->statistics.minimumSample,
              "Alt+secondary sample click selects the expected sample");
        Check(interaction->ImportBindings(settings).GetIsSucceeded(),
              "active sample click rejects rebinding");
        click.eventKind = InteractionEventKind::PrimaryRelease;
        Check(control->binding.onTargetInput(click, clickTarget).isSucceeded
                && interaction->ImportBindings(settings).GetIsSucceeded(),
              "unrelated primary release leaves secondary click active");
        click.eventKind = InteractionEventKind::SecondaryRelease;
        Check(control->binding.onTargetInput(click, clickTarget).isSucceeded
                && interaction->ImportBindings(settings).GetIsSucceeded()
                && feature->GetState().selectedSample
                    == snapshot->statistics.minimumSample,
              "secondary release clears click state and retains selection");
    }
    ThicknessRequest eval;
    eval = ThicknessEvaluationRequest{};
    std::get<ThicknessEvaluationRequest>(eval).evaluation = work.archive.evaluation;
    std::get<ThicknessEvaluationRequest>(eval).evaluation.lower = 2.1;
    std::get<ThicknessEvaluationRequest>(eval).evaluation.upper = 3;
    completions = 0;
    feature->SendRequest(eval,
                         [&](const auto &r)
                         {
                             ++completions;
                             outcome = r;
                         });
    Wait(feature, completions);
    const auto second = feature->GetResult(outcome.result);
    Check(second && snapshot && second->samples == snapshot->samples,
          "reevaluation shares immutable numerical buffer");
    Publish(data, work);
    feature->OnHostTick();
    Check(!feature->GetState().isCurrent, "new source identity invalidates historical result");
    ThicknessRequest stalePick;
    stalePick = ThicknessSampleRequest{};
    std::get<ThicknessSampleRequest>(stalePick).resultRevision = outcome.result;
    std::get<ThicknessSampleRequest>(stalePick).sampleIndex = 0;
    Check(feature->SendRequest(stalePick).status != ThicknessAdmissionStatus::Accepted,
          "stale sample selection rejected");
    Check(feature->GetResult(outcome.result) && !feature->GetResult(outcome.result)->isCurrent,
          "history still readable");
    std::get<ThicknessStartRequest>(request).input = Publish(data, work);
    completions = 0;
    feature->SendRequest(request,
                         [&](const auto &r)
                         {
                             ++completions;
                             outcome = r;
                         });
    ThicknessRequest cancel;
    cancel = ThicknessCancelRequest{};
    Check(feature->SendRequest(cancel).status == ThicknessAdmissionStatus::Accepted,
          "cancel admitted");
    Wait(feature, completions);
    Check(outcome.status == ThicknessStatus::Cancelled, "cancel completes once");
    ThicknessDisplay visible;
    visible.targetViews.viewIds = {"sample"};
    std::get<ThicknessStartRequest>(request).display = visible;
    completions = 0;
    Check(feature->SendRequest(request, [&](const auto& result) {
        ++completions;
        outcome = result;
    }).status == ThicknessAdmissionStatus::Accepted, "displayable request starts before detach");
    const auto detachStart = std::chrono::steady_clock::now();
    bool detached = feature->DetachHost();
    const auto firstDetach = std::chrono::steady_clock::now() - detachStart;
    Check(firstDetach < std::chrono::milliseconds(100), "detach admission does not wait for live work");
    while (!detached && std::chrono::steady_clock::now() - detachStart < std::chrono::seconds(5)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        detached = feature->DetachHost();
    }
    Check(detached && feature->DetachHost(), "detach retries until exit and stays idempotent");
    Check(std::chrono::steady_clock::now() - detachStart < std::chrono::seconds(5) &&
          completions == 1 && outcome.status == ThicknessStatus::Cancelled,
          "detach cancels and joins a displayable measurement within five seconds");
    std::get<ThicknessStartRequest>(request).display.reset();
    auto counted = std::make_shared<CountedData>();
    auto failing = std::make_shared<Control>();
    failing->isThrowAttach = true;
    auto rejected = std::make_shared<WallThicknessHostFeature>();
    Check(!rejected->AttachHost({{}, {}, counted, failing}) && counted->count == 0 &&
              failing->binding.featureId.empty(),
          "throwing input attach reverses observer and partial input registration");
    auto rejecting = std::make_shared<Control>();
    rejecting->isRejectAttach = true;
    rejecting->binding.featureId = "existing.owner";
    auto rejectedByInput = std::make_shared<WallThicknessHostFeature>();
    Check(!rejectedByInput->AttachHost({{}, {}, counted, rejecting})
              && rejecting->detachCalls == 0
              && rejecting->binding.featureId == "existing.owner",
          "input rejection without a write keeps the existing owner binding");
    Check(feature->AttachHost({{}, {}, data, control}), "reattach for observer reentry");
    std::get<ThicknessStartRequest>(request).input = Publish(data, work);
    completions = 0;
    bool observerDetached = false;
    const auto observer = data->AttachDataChange(
        [&](const DataChangeSet &change)
        {
            for (const auto &ref : change.published)
            {
                const auto record = data->GetData(data->GetDataGraph(), ref);
                if (record && record->type == ThicknessData::resultType && !observerDetached)
                {
                    observerDetached = feature->DetachHost();
                    Check(completions == 1, "Detach completes finishing request before returning");
                }
            }
        });
    Check(feature->SendRequest(request,
                               [&](const auto &r)
                               {
                                   ++completions;
                                   outcome = r;
                               })
                  .status == ThicknessAdmissionStatus::Accepted,
          "observer reentry request accepted");
    Wait(feature, completions);
    Check(observerDetached && outcome.status == ThicknessStatus::Cancelled &&
              GetDataRevisionRefValid(outcome.result),
          "observer detach retains committed identity and cancels exactly once");
    Check(data->DetachDataChange(observer), "test observer cleanup");
    Check(feature->AttachHost({{}, {}, data, control}), "reattach for callback reentry");
    std::get<ThicknessStartRequest>(request).input = Publish(data, work);
    completions = 0;
    bool queriedIdle = false;
    feature->SendRequest(request,
                         [&](const auto &)
                         {
                             ++completions;
                             queriedIdle = !feature->GetState().isBusy;
                             ThicknessRequest clear;
                             clear = ThicknessClearRequest{};
                             Check(feature->SendRequest(clear).status ==
                                       ThicknessAdmissionStatus::Accepted,
                                   "callback can clear published result");
                         });
    Wait(feature, completions);
    Check(queriedIdle && !GetDataRevisionRefValid(feature->GetState().result),
          "callback sees completed state");
    Check(feature->DetachHost(), "callback reentry cleanup");
    Check(feature->AttachHost({{}, {}, data, control}), "attach for post-commit conflict");
    std::get<ThicknessStartRequest>(request).input = Publish(data, work);
    completions = 0;
    feature->SendRequest(request,
                         [&](const auto &r)
                         {
                             ++completions;
                             outcome = r;
                         });
    Wait(feature, completions);
    const auto savedResult = outcome.result;
    bool restored = false;
    const auto restoreObserver = data->AttachDataChange(
        [&](const DataChangeSet &change)
        {
            for (const auto &b : change.bindings)
                if (b.binding == ThicknessData::bindingName && !b.current.target && !restored)
                {
                    restored = true;
                    DataTransaction t;
                    t.bindings.push_back({std::string(ThicknessData::bindingName),
                                          b.current.revision,
                                          true,
                                          {},
                                          savedResult});
                    Check(data->SetDataCommit(std::move(t)).status == DataCommitStatus::Succeeded,
                          "observer restores binding");
                }
        });
    ThicknessRequest clear;
    clear = ThicknessClearRequest{};
    ThicknessResult controlled;
    Check(feature->SendRequest(clear, [&](const auto &r) { controlled = r; }).status ==
              ThicknessAdmissionStatus::Accepted,
          "clear accepted before observer conflict");
    Check(restored && controlled.status == ThicknessStatus::StaleInput && !controlled.isActivated,
          "clear reports its superseded post-commit binding");
    data->DetachDataChange(restoreObserver);
    Check(feature->SendRequest(clear).status == ThicknessAdmissionStatus::Accepted,
          "clear before activation conflict");
    bool erased = false;
    const auto eraseObserver = data->AttachDataChange(
        [&](const DataChangeSet &change)
        {
            for (const auto &b : change.bindings)
                if (b.binding == ThicknessData::bindingName && b.current.target && !erased)
                {
                    erased = true;
                    DataTransaction t;
                    t.bindings.push_back({std::string(ThicknessData::bindingName),
                                          b.current.revision,
                                          true,
                                          b.current.target,
                                          {}});
                    Check(data->SetDataCommit(std::move(t)).status == DataCommitStatus::Succeeded,
                          "observer supersedes activation");
                }
        });
    ThicknessRequest activate;
    activate = ThicknessActivationRequest{};
    std::get<ThicknessActivationRequest>(activate).resultRevision = savedResult;
    Check(feature->SendRequest(activate, [&](const auto &r) { controlled = r; }).status ==
              ThicknessAdmissionStatus::Accepted,
          "activation accepted before observer conflict");
    Check(erased && controlled.status == ThicknessStatus::StaleInput &&
              controlled.result == savedResult && !controlled.isActivated,
          "activation reports requested identity and superseded binding");
    data->DetachDataChange(eraseObserver);
    Check(feature->DetachHost(), "post-commit conflict cleanup");
}
void CheckDisplayCancellation(const ThicknessData::Record& record, const SurfaceMeshPayload& mesh,
                              const ThicknessDisplay& display)
{
    auto many = record;
    auto samples = std::make_shared<std::vector<ThicknessSample>>(8193, record.field.samples->front());
    many.field.samples = samples;
    // Checks occur at entry, every 4096 samples in each pass, and between the two passes.
    for (const int stopAt : {3, 7}) {
        int checks = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto cancelled = ThicknessOverlay::BuildData(many, mesh, display, nullptr,
            [&] { return ++checks == stopAt; });
        Check(!cancelled.mesh && checks == stopAt &&
              std::chrono::steady_clock::now() - start < std::chrono::seconds(5),
              stopAt == 3 ? "cancelling the count discards the display"
                          : "cancelling geometry assembly discards the partial display");
    }
}

void Display()
{
    auto w = BuildSlab();
    auto candidate = ThicknessAlgorithm::BuildField(w);
    // 显示负例显式注入缺测值，不依赖某个算法恰好产生无效侧面。
    auto mixed = std::make_shared<std::vector<ThicknessSample>>(*candidate.field.samples);
    const auto invalidId = candidate.statistics.minimumSample.value_or(0) == 0 ? 1U : 0U;
    (*mixed)[invalidId].validity = ThicknessValidity::NoValidSource;
    (*mixed)[invalidId].thickness = 0;
    std::size_t colorCases=0;
    for(auto& sample:*mixed) if(sample.validity==ThicknessValidity::Valid && colorCases<2) {
        sample.thickness=colorCases++==0 ? 0.5 : 3.5;
    }
    Check(colorCases==2,"display fixture covers distinct lower and upper tolerance colors");
    candidate.field.samples = mixed;
    ThicknessData::Record record{
        w.archive, candidate.field, candidate.statistics, candidate.regions, {}};
    ThicknessDisplay display;
    display.range = {0, 4};
    auto prepared = ThicknessOverlay::BuildData(record, *w.mesh, display);
    CheckDisplayCancellation(record, *w.mesh, display);
    auto sparse = record;
    auto sparseSamples = std::make_shared<std::vector<ThicknessSample>>(2, mixed->front());
    (*sparseSamples)[0].validity = ThicknessValidity::OutsideEvaluation;
    (*sparseSamples)[1].validity = ThicknessValidity::NoValidSource;
    sparse.field.samples = sparseSamples;
    sparse.statistics.validCount = 0;
    const auto sparseData = ThicknessOverlay::BuildData(sparse, *w.mesh, display);
    auto* sparseIds = vtkIdTypeArray::SafeDownCast(sparseData.mesh->GetCellData()->GetArray("thickness.sample"));
    Check(!sparseData.hasValues && sparseData.mesh->GetNumberOfCells() == 1 &&
          sparseData.mesh->GetNumberOfPoints() == 3 && sparseData.mesh->GetPoints()->GetDataType() == VTK_DOUBLE &&
          sparseIds && sparseIds->GetValue(0) == 1,
          "outside samples consume no geometry and remaining IDs preserve their source indices");
    Check(ThicknessOverlay::MatchesDisplay(prepared, record, display), "matching display can reuse worker data");
    auto missingValues = prepared;
    missingValues.hasValues = !prepared.hasValues;
    Check(!ThicknessOverlay::MatchesDisplay(missingValues, record, display), "value availability guards worker data");
    auto recolor=display;recolor.colorBand.mode=ThicknessColorMode::Gradient;
    recolor.range = {1, 3};
    Check(!ThicknessOverlay::MatchesDisplay(prepared, record, recolor), "changed range and ramp invalidate worker colors");
    const auto recolored=ThicknessOverlay::BuildData(record,*w.mesh,recolor,&prepared);
    Check(recolored.range == recolor.range &&
          recolored.mesh->GetCellData()->GetScalars() != prepared.mesh->GetCellData()->GetScalars(),
          "changed colors and range replace the cell scalars");
    Check(recolored.mesh->GetPoints()==prepared.mesh->GetPoints() && recolored.mesh->GetPolys()==prepared.mesh->GetPolys()
        && recolored.mesh->GetCellData()->GetArray("thickness.sample")==prepared.mesh->GetCellData()->GetArray("thickness.sample"),
        "recolor preserves points, cells and sample IDs without reconstructing footprints");
    const auto appearance=ThicknessOverlay::BuildData(record,*w.mesh,display,&prepared);
    Check(appearance.mesh==prepared.mesh && appearance.mesh->GetCellData()->GetScalars()==prepared.mesh->GetCellData()->GetScalars(),
        "appearance-only update preserves the original color array");
    auto inclined=display;inclined.style=ThicknessDisplayStyle::Inclined;
    const auto faded=ThicknessOverlay::BuildData(record,*w.mesh,inclined);
    auto* fadeColors=faded.mesh->GetCellData()->GetScalars();
    Check(fadeColors && fadeColors->GetNumberOfComponents()==4
        && faded.mesh->GetNumberOfCells()==prepared.mesh->GetNumberOfCells(),
        "inclined wall display uses RGBA without changing sample footprints or topology");
    auto tolerance = display; tolerance.mode = ThicknessDisplayMode::Tolerance;
    const auto toleranceData = ThicknessOverlay::BuildData(record, *w.mesh, tolerance);
    tolerance.colorBand.mode = ThicknessColorMode::HueLoop;
    tolerance.colorBand.constantColor = {0,0,0};
    const auto alternate = ThicknessOverlay::BuildData(record, *w.mesh, tolerance);
    auto* toleranceColors = toleranceData.mesh->GetCellData()->GetScalars();
    auto* alternateColors = alternate.mesh->GetCellData()->GetScalars();
    bool hasSameTolerance = toleranceColors->GetNumberOfTuples() == alternateColors->GetNumberOfTuples();
    for (vtkIdType index = 0; hasSameTolerance && index < toleranceColors->GetNumberOfTuples(); ++index) {
        double first[3], second[3]; toleranceColors->GetTuple(index,first); alternateColors->GetTuple(index,second);
        hasSameTolerance = std::equal(first,first+3,second);
    }
    Check(hasSameTolerance, "continuous palette options do not alter tolerance or invalid colors");
    auto* toleranceIds=vtkIdTypeArray::SafeDownCast(toleranceData.mesh->GetCellData()->GetArray("thickness.sample"));
    bool hasMappedTolerance=toleranceIds && toleranceIds->GetNumberOfValues()==toleranceColors->GetNumberOfTuples();
    for(vtkIdType cell=0;hasMappedTolerance && cell<toleranceIds->GetNumberOfValues();++cell) {
        const auto id=toleranceIds->GetValue(cell);
        if(id<0 || static_cast<std::size_t>(id)>=mixed->size()) {hasMappedTolerance=false;break;}
        const auto& sample=(*mixed)[static_cast<std::size_t>(id)];
        const std::array<double,3> expected=sample.validity!=ThicknessValidity::Valid ? std::array<double,3>{128,128,128}
            : sample.thickness<record.archive.evaluation.lower ? std::array<double,3>{208,88,89}
            : sample.thickness>record.archive.evaluation.upper ? std::array<double,3>{83,114,188}
            : std::array<double,3>{97,179,113};
        double actual[3];toleranceColors->GetTuple(cell,actual);
        hasMappedTolerance &= std::equal(actual,actual+3,expected.begin());
    }
    Check(hasMappedTolerance,"each sample ID maps to its exact finite tolerance, unbounded tail or invalid RGB");
    auto distinctTails=tolerance;
    distinctTails.range={1.75,2.25};distinctTails.colorBand.belowColor={0,1,1};distinctTails.colorBand.aboveColor={1,1,0};
    const auto tailData=ThicknessOverlay::BuildData(record,*w.mesh,distinctTails);
    bool sawLowerTail=false,sawUpperTail=false;
    for(vtkIdType cell=0;cell<toleranceIds->GetNumberOfValues();++cell) {
        const auto& sample=(*mixed)[static_cast<std::size_t>(toleranceIds->GetValue(cell))];
        if(sample.validity!=ThicknessValidity::Valid)continue;
        double actual[3];tailData.mesh->GetCellData()->GetScalars()->GetTuple(cell,actual);
        if(sample.thickness==.5)sawLowerTail=actual[0]==208 && actual[1]==88 && actual[2]==89;
        if(sample.thickness==3.5)sawUpperTail=actual[0]==83 && actual[1]==114 && actual[2]==188;
    }
    Check(sawLowerTail && sawUpperTail,"tolerance mapping also controls both unbounded sides independently of the numerical axis");
    auto* surfaceIds=vtkIdTypeArray::SafeDownCast(prepared.mesh->GetCellData()->GetArray("thickness.sample"));
    bool hasMatchingFootprints=surfaceIds && surfaceIds->GetNumberOfValues()==prepared.mesh->GetNumberOfCells();
    // 用原始三角形和归档重心坐标独立重建面片，检查显示未替换测量几何。
    for(vtkIdType index=0;hasMatchingFootprints && index<prepared.mesh->GetNumberOfCells();++index) {
        const auto sampleIndex=surfaceIds->GetValue(index);
        if(sampleIndex<0 || static_cast<std::size_t>(sampleIndex)>=candidate.field.samples->size()) {
            hasMatchingFootprints=false;break;
        }
        const auto& sample=(*candidate.field.samples)[static_cast<std::size_t>(sampleIndex)];
        auto* cell=prepared.mesh->GetCell(index);
        hasMatchingFootprints &= cell->GetNumberOfPoints()==3 && sample.validity!=ThicknessValidity::OutsideEvaluation;
        for(std::size_t corner=0;hasMatchingFootprints && corner<3;++corner) {
            double actual[3];prepared.mesh->GetPoint(cell->GetPointId(static_cast<int>(corner)),actual);
            for(std::size_t axis=0;axis<3;++axis) {
                double expected=0;
                for(std::size_t vertex=0;vertex<3;++vertex) {
                    const auto id=w.mesh->GetTriangleIndices()[sample.sourceTriangle*3+vertex];
                    expected+=sample.barycentricCorners[corner][vertex]*w.mesh->GetPointValues()[id*3+axis];
                }
                hasMatchingFootprints &= std::abs(actual[axis]-expected)<1e-12;
            }
        }
    }
    Check(hasMatchingFootprints && prepared.mesh->GetNumberOfCells()>0,
        "field display preserves original source footprints and exact query sample IDs");
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    auto overlay = std::make_shared<ThicknessOverlay>(prepared, display, w.archive.input.unit,
                                                      HostRenderViewRole::Primary3D);
    overlay->AttachRenderer(renderer);
    Check(renderer->GetViewProps()->GetNumberOfItems() == 3,
          "feature owns surface, query marker and contiguous scale");
    auto *colors = prepared.mesh->GetCellData()->GetScalars();
    Check(colors && colors->GetNumberOfComponents() == 3,
          "cell RGB prevents invalid interpolation");
    bool grey = false, colored = false;
    for (vtkIdType i = 0; i < colors->GetNumberOfTuples(); ++i)
    {
        double rgb[3]{};
        colors->GetTuple(i, rgb);
        grey = grey || (rgb[0] == 128 && rgb[1] == 128 && rgb[2] == 128);
        colored = colored || (rgb[0] != 128 || rgb[1] != 128 || rgb[2] != 128);
    }
    Check(grey && colored, "valid and invalid have distinct colors");
    bool hasInvalidLegend=false;
    renderer->GetViewProps()->InitTraversal();
    while(auto* prop=renderer->GetViewProps()->GetNextProp())if(auto* legend=AnalysisLegend::SafeDownCast(prop))
        hasInvalidLegend=!legend->GetDrawNanAnnotation();
    Check(hasInvalidLegend,"measurement legend does not add an invalid-data swatch");
    auto window = vtkSmartPointer<vtkRenderWindow>::New();
    window->SetOffScreenRendering(1);
    window->SetSize(400, 400);
    window->AddRenderer(renderer);
    const auto capture = [&](const char *path)
    {
        auto image = vtkSmartPointer<vtkWindowToImageFilter>::New();
        image->SetInput(window);
        image->ReadFrontBufferOff();
        image->Update();
        auto writer = vtkSmartPointer<vtkPNGWriter>::New();
        writer->SetFileName(path);
        writer->SetInputConnection(image->GetOutputPort());
        writer->Write();
    };
    renderer->ResetCamera();
    renderer->GetActiveCamera()->SetPosition(3.5, 3.5, 30);
    renderer->GetActiveCamera()->SetFocalPoint(3.5, 3.5, 2.5);
    renderer->GetActiveCamera()->SetViewUp(0, 1, 0);
    renderer->ResetCameraClippingRange();
    window->Render();
    capture("WallThickness-3D.png");
    for (std::size_t i = 0; i < candidate.field.samples->size(); ++i)
    {
        const auto &sample = (*candidate.field.samples)[i];
        if (sample.validity != ThicknessValidity::Valid || sample.source[2] < 3)
            continue;
        renderer->SetWorldPoint(sample.source[0], sample.source[1], sample.source[2], 1);
        renderer->WorldToDisplay();
        const auto *pixel = renderer->GetDisplayPoint();
        const auto picked =
            overlay->GetPickedSample(static_cast<int>(std::lround(pixel[0])),
                                     static_cast<int>(std::lround(pixel[1])), renderer);
        Check(picked && *picked == i, "3D pick maps to the exact source sample");
        break;
    }
    if (candidate.statistics.minimumSample)
    {
        overlay->SetSelection(&(*candidate.field.samples)[*candidate.statistics.minimumSample]);
        bool hasExactQuery=false;
        renderer->GetViewProps()->InitTraversal();
        while(auto* prop=renderer->GetViewProps()->GetNextProp()) {
            auto* actor=vtkActor::SafeDownCast(prop);
            auto* mapper=actor ? vtkPolyDataMapper::SafeDownCast(actor->GetMapper()) : nullptr;
            auto* data=mapper ? mapper->GetInput() : nullptr;
            if(!data || data->GetNumberOfLines()!=0 || data->GetNumberOfVerts()!=1 || data->GetNumberOfPoints()!=1)continue;
            double first[3];data->GetPoint(0,first);
            const auto& sample=(*candidate.field.samples)[*candidate.statistics.minimumSample];
            hasExactQuery=std::equal(first,first+3,sample.source.begin())
                && actor->GetProperty()->GetPointSize()==8
                && actor->GetProperty()->GetRenderPointsAsSpheres();
        }
        Check(hasExactQuery,"field selection marks the exact query position with the VG point style");
        window->Render();capture("WallThickness-Selection.png");
    }
    overlay->SetOverlayState({{0, 0, 2.5}, {}});
    overlay->DetachRenderer(renderer);
    Check(renderer->GetViewProps()->GetNumberOfItems() == 0, "detach removes owned props");
    auto slice = std::make_shared<ThicknessOverlay>(prepared, display, w.archive.input.unit,
                                                    HostRenderViewRole::TopDownSlice);
    slice->AttachRenderer(renderer);
    Check(renderer->GetViewProps()->GetNumberOfItems()==4,
        "slice owns colored field contour, contrast outline, query marker and the complete legend");
    FeatureOverlayState state;
    state.cursor = {3, 3, 2.5};
    slice->SetOverlayState(state);
    renderer->ResetCamera();
    renderer->ResetCameraClippingRange();
    window->Render();
    capture("WallThickness-Slice.png");
    bool hasFieldContours=false;
    bool hasMatchingIntersectionColors=true;
    auto* projectedActors=renderer->GetActors();projectedActors->InitTraversal();
    while(auto* actor=projectedActors->GetNextActor()) {
        auto* mapper=vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
        if(!mapper)continue;mapper->Update();
        auto* cut=mapper->GetInput();
        if(cut && cut->GetNumberOfLines()>0 && cut->GetCellData()->GetArray("thickness.sample")) {
            hasFieldContours=true;
            auto* cutIds=vtkIdTypeArray::SafeDownCast(cut->GetCellData()->GetArray("thickness.sample"));
            auto* cutColors=cut->GetCellData()->GetScalars();
            for(vtkIdType cell=0;cell<cut->GetNumberOfCells();++cell) {
                bool hasSameColor=false;
                for(vtkIdType source=0;source<surfaceIds->GetNumberOfValues();++source) if(surfaceIds->GetValue(source)==cutIds->GetValue(cell)) {
                    double first[3],second[3];prepared.mesh->GetCellData()->GetScalars()->GetTuple(source,first);cutColors->GetTuple(cell,second);
                    hasSameColor=std::equal(first,first+3,second);break;
                }
                hasMatchingIntersectionColors &= hasSameColor;
                double point[3];cut->GetPoint(cut->GetCell(cell)->GetPointId(0),point);
                hasMatchingIntersectionColors &= std::abs(point[2]-state.cursor[2])<1e-10;
            }
        }
    }
    Check(hasFieldContours,"computed field footprints remain visible in the current 2D slice");
    Check(hasMatchingIntersectionColors,"2D intersections retain exact sample IDs, RGB and the requested plane");
    bool sliceMapped = false;
    auto *sliceActors = renderer->GetActors();
    sliceActors->InitTraversal();
    while (auto *actor = sliceActors->GetNextActor())
    {
        auto *mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
        auto *cut = mapper ? mapper->GetInput() : nullptr;
        auto *ids =
            cut ? vtkIdTypeArray::SafeDownCast(cut->GetCellData()->GetArray("thickness.sample"))
                : nullptr;
        if (!ids || cut->GetNumberOfCells() == 0)
        {
            std::cerr << "slice cells=" << (cut ? cut->GetNumberOfCells() : -1)
                      << " arrays=" << (cut ? cut->GetCellData()->GetNumberOfArrays() : -1) << '\n';
            if (cut)
                for (int a = 0; a < cut->GetCellData()->GetNumberOfArrays(); ++a)
                    std::cerr << cut->GetCellData()->GetArrayName(a) << '\n';
            continue;
        }
        auto *cell = cut->GetCell(0);
        double center[3]{};
        for (vtkIdType p = 0; p < cell->GetNumberOfPoints(); ++p)
        {
            double point[3]{};
            cut->GetPoint(cell->GetPointId(p), point);
            for (int k = 0; k < 3; ++k)
                center[k] += point[k] / cell->GetNumberOfPoints();
        }
        renderer->SetWorldPoint(center[0], center[1], center[2], 1);
        renderer->WorldToDisplay();
        const auto *pixel = renderer->GetDisplayPoint();
        const auto picked =
            slice->GetPickedSample(static_cast<int>(std::lround(pixel[0])),
                                   static_cast<int>(std::lround(pixel[1])), renderer);
        sliceMapped = picked && *picked == static_cast<std::size_t>(ids->GetValue(0));
        if (!sliceMapped)
            std::cerr << "slice expected=" << ids->GetValue(0)
                      << " picked=" << (picked ? std::to_string(*picked) : "none")
                      << " center=" << center[0] << ',' << center[1] << ',' << center[2]
                      << " points=" << cell->GetNumberOfPoints() << '\n';
        break;
    }
    Check(sliceMapped, "actual cutter pick preserves exact sample mapping");
    slice->DetachRenderer(renderer);
    Check(renderer->GetViewProps()->GetNumberOfItems() == 0, "slice cleanup");
    slice->AttachRenderer(renderer);
    auto replacement=vtkSmartPointer<vtkPolyData>::New();replacement->ShallowCopy(prepared.mesh);
    slice->SetInputData(replacement);
    bool hasVisibleStaleQueries=false;
    auto* replacementActors=renderer->GetActors();replacementActors->InitTraversal();
    while(auto* actor=replacementActors->GetNextActor()) {
        auto* mapper=vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
        if(!mapper)continue;mapper->Update();auto* input=mapper->GetInput();
        hasVisibleStaleQueries |= actor->GetVisibility() && input && input->GetNumberOfVerts()>0;
    }
    Check(!hasVisibleStaleQueries,"replacement display mesh retires prior query markers");
    slice->DetachRenderer(renderer);
}
void CheckCellTextureCache()
{
    const SurfaceMeshPayload mesh({-1., -1., 0., 1., -1., 0., 1., 1., 0., -1., 1., 0.},
        {0, 1, 2, 0, 2, 3}, {});
    auto samples = std::make_shared<std::vector<ThicknessSample>>(2);
    for (std::size_t i = 0; i < samples->size(); ++i) {
        auto& sample = (*samples)[i];
        sample.sourceTriangle = i;
        sample.barycentricCorners = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        sample.thickness = .5;
        sample.validity = ThicknessValidity::Valid;
    }
    ThicknessData::Record record{};
    record.field.samples = samples;
    record.statistics.validCount = samples->size();
    ThicknessDisplay red;
    red.hasLegend = false;
    red.colorBand.mode = ThicknessColorMode::Constant;
    red.colorBand.constantColor = {1., 0., 0.};
    auto blue = red;
    blue.colorBand.constantColor = {0., 0., 1.};
    auto fallback = ThicknessOverlay::BuildData(record, mesh, red);
    const auto prepared = ThicknessOverlay::BuildData(record, mesh, blue);
    Check(prepared.hasDirectTriangleBuffers, "blue fixture qualifies for the direct buffer path");
    fallback.hasDirectTriangleBuffers = false;

    vtkNew<vtkRenderer> renderer;
    vtkNew<vtkRenderWindow> window;
    window->SetOffScreenRendering(1);
    window->SetSize(128, 128);
    window->SetMultiSamples(0);
    window->SwapBuffersOff();
    window->AddRenderer(renderer);
    ThicknessOverlay overlay(fallback, red, ThicknessUnit::Millimeter, HostRenderViewRole::Primary3D);
    overlay.AttachRenderer(renderer);
    renderer->ResetCamera();
    const auto render = [&] {
        window->Render();
        vtkNew<vtkWindowToImageFilter> capture;
        capture->SetInput(window);
        capture->ReadFrontBufferOff();
        capture->ShouldRerenderOff();
        capture->Update();
        auto* rgba = vtkUnsignedCharArray::SafeDownCast(capture->GetOutput()->GetPointData()->GetScalars());
        return std::vector<unsigned char>(rgba->GetPointer(0), rgba->GetPointer(0) + rgba->GetNumberOfValues());
    };
    const auto firstRed = render();
    overlay.SetDisplayData(prepared, blue);
    const auto firstBlue = render();
    overlay.SetDisplayData(fallback, red);
    const auto restoredRed = render();
    const auto getDominantPixels = [](const std::vector<unsigned char>& image) {
        std::array<std::size_t, 2> counts{};
        for (std::size_t i = 0; i + 2 < image.size(); i += 3) {
            counts[0] += image[i] > 200 && image[i + 1] < 20 && image[i + 2] < 20;
            counts[1] += image[i] < 20 && image[i + 1] < 20 && image[i + 2] > 200;
        }
        return counts;
    };
    const auto before = getDominantPixels(firstRed);
    const auto during = getDominantPixels(firstBlue);
    const auto after = getDominantPixels(restoredRed);
    Check(before[0] > 0 && before[1] == 0 && during[0] == 0 && during[1] > 0,
        "fallback A renders red and direct B renders blue");
    Check(restoredRed == firstRed, "fallback A restores its exact pixels after the direct B upload");
    std::cout << "WALL_COLOR_CACHE pixels_A=" << before[0] << "," << before[1]
        << " pixels_B=" << during[0] << "," << during[1] << " pixels_A_again=" << after[0] << "," << after[1] << '\n';
    overlay.DetachRenderer(renderer);
}

void LargeDisplay()
{
    constexpr int side = 480;
    std::vector<double> vertices;
    std::vector<std::uint64_t> triangles;
    auto samples = std::make_shared<std::vector<ThicknessSample>>();
    for (int y = 0; y <= side; ++y)
        for (int x = 0; x <= side; ++x)
            vertices.insert(vertices.end(), {double(x), double(y), double((x + 2 * y) % 8) / 8});
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const auto first = static_cast<std::uint64_t>(y * (side + 1) + x);
            const auto nextRow = first + side + 1;
            triangles.insert(triangles.end(), {first, first + 1, nextRow, nextRow, first + 1, nextRow + 1});
            for (int half = 0; half < 2; ++half) {
                ThicknessSample sample;
                sample.sourceTriangle = samples->size();
                sample.barycentricCorners = {{{1,0,0}, {0,1,0}, {0,0,1}}};
                sample.thickness = (x % 16) + 1;
                sample.validity = x % 5 ? ThicknessValidity::Valid : ThicknessValidity::LowSurfaceQuality;
                samples->push_back(sample);
            }
        }
    const SurfaceMeshPayload mesh(std::move(vertices), std::move(triangles), {});
    ThicknessData::Record record;
    record.field.samples = samples;
    record.statistics.validCount = samples->size();
    ThicknessDisplay display;
    display.range = {0, 16};
    display.hasLegend = false;

    using Clock = std::chrono::steady_clock;
    const auto elapsed = [](auto start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    const auto buildStart = Clock::now();
    const auto displayData = ThicknessOverlay::BuildData(record, mesh, display);
    const auto buildMs = elapsed(buildStart);
    Check(displayData.mesh->GetNumberOfPoints() == (side + 1) * (side + 1), "triangle corners use a shared point index");
    Check(displayData.mesh->GetNumberOfPolys() == samples->size(), "sharing does not change input cell order or count");

    // Reference replicates the original one-point-per-corner topology independently of the new index.
    vtkNew<vtkPolyData> unshared;
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    points->Allocate(3 * samples->size());
    vtkNew<vtkCellArray> cells;
    cells->AllocateExact(samples->size(), 3 * samples->size());
    const auto unsharedStart = Clock::now();
    for (const auto& sample : *samples) {
        vtkIdType ids[3];
        for (std::size_t k = 0; k < 3; ++k)
            ids[k] = points->InsertNextPoint(ThicknessAlgorithm::GetSampleCorner(mesh, sample, k).data());
        cells->InsertNextCell(3, ids);
    }
    unshared->SetPoints(points);
    unshared->SetPolys(cells);
    unshared->GetCellData()->ShallowCopy(displayData.mesh->GetCellData());
    const auto unsharedGeometryMs = elapsed(unsharedStart);

    struct Segment {
        std::array<ThicknessPoint, 2> endpoints;
        std::array<double, 3> rgb;
    };
    const auto collect = [](vtkPolyData& cut) {
        std::map<vtkIdType, Segment> segments;
        auto* ids = vtkIdTypeArray::SafeDownCast(cut.GetCellData()->GetArray("thickness.sample"));
        auto* colors = cut.GetCellData()->GetScalars();
        Check(ids && colors && cut.GetNumberOfCells() == cut.GetNumberOfLines(), "colored cut preserves sample and RGB arrays");
        if (!ids || !colors) return segments;
        auto lines = vtk::TakeSmartPointer(cut.GetLines()->NewIterator());
        for (lines->GoToFirstCell(); !lines->IsDoneWithTraversal(); lines->GoToNextCell()) {
            vtkIdType count;
            const vtkIdType* points;
            lines->GetCurrentCell(count, points);
            if (count != 2) { Check(false, "cut cell is a two-point segment"); continue; }
            Segment segment{};
            cut.GetPoint(points[0], segment.endpoints[0].data());
            cut.GetPoint(points[1], segment.endpoints[1].data());
            if (segment.endpoints[1] < segment.endpoints[0])
                std::swap(segment.endpoints[0], segment.endpoints[1]);
            const auto cell = lines->GetCurrentCellId();
            colors->GetTuple(cell, segment.rgb.data());
            Check(segments.emplace(ids->GetValue(cell), segment).second, "sample appears at most once in the slice");
        }
        return segments;
    };
    vtkNew<vtkRenderer> renderer;
    const auto overlayStart = Clock::now();
    ThicknessOverlay slice(displayData, display, ThicknessUnit::Millimeter, HostRenderViewRole::LeftRightSlice);
    slice.AttachRenderer(renderer);
    const auto attachMs = elapsed(overlayStart);
    auto* actors = renderer->GetActors();
    actors->InitTraversal();
    auto* contour = vtkPolyDataMapper::SafeDownCast(actors->GetNextActor()->GetMapper());
    auto* mapper = vtkPolyDataMapper::SafeDownCast(actors->GetNextActor()->GetMapper());
    double totalReference = 0;
    double totalIndexed = 0;
    double firstReference = 0, firstIndexed = 0;
    for (int i = 0; i < 5; ++i) {
        FeatureOverlayState state;
        // Affine transform with translation, anisotropic scale and a sheared axis.
        state.modelToWorld = {1.25, .05, 0, 20, 0, .75, 0, -5, 0, 0, 2, 9, 0,0,0,1};
        state.cursor = {250.375 + i * 17, 66, 9.5};
        vtkNew<vtkPlane> plane;
        Check(SliceContourPlane::SetPlane(*plane, state.cursor, {1, 0, 0}, state.modelToWorld), "affine slice plane is valid");
        vtkNew<vtkCutter> cutter;
        cutter->SetCutFunction(plane);
        cutter->SetInputData(unshared);
        cutter->GenerateTrianglesOff();
        const auto referenceStart = Clock::now();
        cutter->Update();
        totalReference += elapsed(referenceStart);
        const auto indexedStart = Clock::now();
        slice.SetOverlayState(state);
        mapper->Update();
        contour->Update();
        totalIndexed += elapsed(indexedStart);
        if (i == 0) {
            firstReference = totalReference;
            firstIndexed = totalIndexed;
        }
        auto* cut = mapper->GetInput();
        auto* reference = cutter->GetOutput();
        Check(cut == contour->GetInput() && !contour->GetScalarVisibility(), "white outline uses the same slice");
        Check(cut->GetNumberOfLines() == reference->GetNumberOfLines() && cut->GetNumberOfLines() > 0,
            "indexed and full cutters return equal nonempty line counts");
        const auto expected = collect(*reference);
        const auto actual = collect(*cut);
        bool same = expected.size() == actual.size();
        constexpr double tolerance = 1e-10;
        for (const auto& [id, segment] : expected) {
            const auto it = actual.find(id);
            if (it == actual.end() || it->second.rgb != segment.rgb) { same = false; break; }
            for (std::size_t endpoint = 0; endpoint < 2; ++endpoint)
                for (std::size_t axis = 0; axis < 3; ++axis)
                    same &= std::abs(it->second.endpoints[endpoint][axis] - segment.endpoints[endpoint][axis]) <= tolerance;
        }
        Check(same, "indexed contours preserve endpoint coordinates, sample IDs and cell RGB");
        double actualBounds[6], expectedBounds[6];
        cut->GetBounds(actualBounds);
        reference->GetBounds(expectedBounds);
        Check(std::equal(actualBounds, actualBounds + 6, expectedBounds,
            [&](double a, double b) { return std::abs(a - b) <= tolerance; }), "cut bounds match for transformed planes");
        if (i == 0 && !actual.empty()) {
            const auto& [id, segment] = *actual.begin();
            double model[4]{0, 0, 0, 1};
            for (int axis = 0; axis < 3; ++axis)
                model[axis] = (segment.endpoints[0][axis] + segment.endpoints[1][axis]) * 0.5;
            vtkNew<vtkMatrix4x4> matrix;
            matrix->DeepCopy(state.modelToWorld.data());
            double center[4]{};
            matrix->MultiplyPoint(model, center);
            vtkNew<vtkRenderWindow> window;
            window->SetOffScreenRendering(1);
            window->SetSize(400, 400);
            window->AddRenderer(renderer);
            auto* camera = renderer->GetActiveCamera();
            camera->ParallelProjectionOn();
            camera->SetParallelScale(0.2);
            camera->SetViewUp(0, 0, 1);
            camera->SetFocalPoint(center[0], center[1], center[2]);
            camera->SetPosition(center[0] + 10, center[1], center[2]);
            renderer->ResetCameraClippingRange();
            window->Render();
            renderer->SetWorldPoint(center);
            renderer->WorldToDisplay();
            const auto* pixel = renderer->GetDisplayPoint();
            Check(slice.GetPickedSample(static_cast<int>(std::lround(pixel[0])),
                      static_cast<int>(std::lround(pixel[1])), renderer) == static_cast<std::size_t>(id),
                "the transformed indexed slice picks the original sample");
            window->RemoveRenderer(renderer);
            renderer->SetActiveCamera(nullptr);
        }
    }
    slice.DetachRenderer(renderer);

    const auto firstRender = [&](const ThicknessDisplayData& data) {
        vtkNew<vtkRenderWindow> window;
        window->SetOffScreenRendering(1);
        window->SetSize(320, 320);
        window->SetMultiSamples(0);
        window->AddRenderer(renderer);
        // Prime the context separately from the overlay's first draw.
        window->Render();
        ThicknessOverlay overlay(data, display, ThicknessUnit::Millimeter, HostRenderViewRole::Primary3D);
        overlay.AttachRenderer(renderer);
        renderer->ResetCamera();
        const auto started = Clock::now();
        window->Render();
        window->WaitForCompletion();
        const auto ms = elapsed(started);
        vtkNew<vtkWindowToImageFilter> capture;
        capture->SetInput(window);
        capture->ReadFrontBufferOff();
        capture->ShouldRerenderOff();
        capture->Update();
        auto* pixels = vtkUnsignedCharArray::SafeDownCast(capture->GetOutput()->GetPointData()->GetScalars());
        std::vector<unsigned char> rgb(pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
        overlay.DetachRenderer(renderer);
        window->RemoveRenderer(renderer);
        return std::make_pair(ms, std::move(rgb));
    };
    auto reference = displayData;
    reference.mesh = unshared;
    reference.hasDirectTriangleBuffers = false;
    const auto [legacyRender, legacyPixels] = firstRender(reference);
    const auto [sharedRender, sharedPixels] = firstRender(displayData);
    const auto shades = std::minmax_element(legacyPixels.begin(), legacyPixels.end());
    Check(!legacyPixels.empty() && *shades.first != *shades.second, "reference draw contains colored geometry");
    Check(legacyPixels == sharedPixels, "prepared triangle and RGBA buffers render the original pixels");
    std::cout << "WALL_DISPLAY_TIMING triangles=" << samples->size() << " points_before=" << points->GetNumberOfPoints()
        << " points_after=" << displayData.mesh->GetNumberOfPoints() << " legacy_geometry_ms=" << unsharedGeometryMs
        << " build_and_index_ms=" << buildMs << " attach_ms=" << attachMs << " reference_5_cuts_ms=" << totalReference
        << " indexed_5_cuts_ms=" << totalIndexed << " reference_first_cut_ms=" << firstReference
        << " indexed_first_cut_ms=" << firstIndexed << " first_render_legacy_ms=" << legacyRender
        << " first_render_shared_ms=" << sharedRender << '\n';
    CheckCellTextureCache();
}
} // namespace
int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    const std::string suite = argv[1];
    if (suite == "algorithm")
    {
        TestCudaUploadCheckpoints();
        Algorithm();SamplingReadFailures();
    }
    else if (suite == "evaluation")
        Evaluation();
    else if (suite == "lifecycle")
    {
        TestHistoricalRoiLineage();
        TestExactSurfaceVolume();
        Lifecycle();
    }
    else if (suite == "cuda-disabled") {
        std::string reason;
        int checks = 0;
        auto client = ThicknessCudaBackendLoader::Create({}, reason, [&] { ++checks; });
        Check(!client && checks == 0 && reason == "CUDA wall backend is disabled in this build",
            "OFF loader returns the compile-time reason without entering the backend");
        Check(!GetModuleHandleW(L"WallThicknessCudaBackend.dll"), "OFF loader retains no backend module");
        std::cout << "WallThickness cuda-disabled: " << reason << '\n';
    }
    else if (suite == "cuda-upload-checkpoints")
        TestCudaUploadCheckpoints();
    else if (suite == "cuda-mock-alloc")
        TestMockCudaAllocationFailure();
    else if (suite == "cuda-real-alloc")
        TestRealCudaUploadAndAllocationFailure();
    else if (suite == "display")
        Display();
    else if (suite == "large-display")
        LargeDisplay();
    else
        return 2;
    std::cout << "WallThickness " << suite << ": " << failures
              << " failures (synthetic fixtures).\n";
    return failures ? 1 : 0;
}
