#include "../VtkTestDiagnostics.h"
#include "Host/Internal/HostSessionAccess.h"
#include "ThicknessInputFingerprint.h"
#include "Host/WallThicknessHostFeature.h"
#include "Host/SurfaceDeterminationHostFeature.h"
#include "Host/PartSegmentationHostFeature.h"
#include "Host/VtkAppHostSession.h"
#include "App/Services/FeatureViewService.h"
#include "Render/Contracts/OverlayService.h"
#include "Host/TrustedDataPort.h"
#include "Data/DataPayloads.h"
#include "Data/Internal/PayloadFactories.h"
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkPropCollection.h>
#include <vtkActorCollection.h>
#include <vtkActor.h>
#include <vtkCellData.h>
#include <vtkDataArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkTimeStamp.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace
{
void Require(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}
struct Acceptance final
{
    struct Query { std::uint64_t id = 0; std::string kind; ThicknessPoint point{}; double expected = 0; };
    HostReloadRequest volume;
    std::array<double, 3> exactOriginLps{}, exactSpacing{};
    double threshold = 500;
    std::array<double, 2> materialRange{0, 1000};
    ThicknessParams params;
    ThicknessEvaluation evaluation;
    ThicknessUnit unit = ThicknessUnit::Millimeter;
    std::uint64_t label = 1;
    double reference = 8, tolerance = 0.2, minCoverage = 0.5;
    bool isReal = false;
    ThicknessConfig limits;
    std::vector<Query> queries;
    std::string outputPath;
};
Acceptance ReadCase(const char *path, const char *fieldOutput = nullptr)
{
    // 外部验收输入为严格有序文本，不推测RAW几何/单位，也不缺失时换合成数据。
    std::ifstream input(path);
    std::string schema, rawPath, unit;
    Acceptance c;
    c.isReal = true;
    input >> schema >> std::quoted(rawPath);
    Require(schema == "wall-thickness-acceptance-2", "Invalid acceptance schema.");
    for (auto &v : c.volume.geometry.dimensions)
        input >> v;
    for (auto &v : c.exactSpacing)
        input >> v;
    for (auto &v : c.exactOriginLps)
        input >> v;
    for (unsigned a = 0; a < 3; ++a)
    {
        c.volume.geometry.spacing[a] = c.exactSpacing[a];
        c.volume.geometry.origin[a] = c.exactOriginLps[a];
    }
    for (auto &v : c.volume.geometry.direction)
        input >> v;
    input >> unit >> c.threshold >> c.label;
    input >> c.materialRange[0] >> c.materialRange[1];
    c.unit = unit == "mm"  ? ThicknessUnit::Millimeter
             : unit == "m" ? ThicknessUnit::Meter
                           : ThicknessUnit::Unknown;
    auto &p = c.params;
    unsigned boundary = 0;
    input >> p.maxDistance >> p.sampleSpacing >> p.maxBoundaryError >> p.coneAngleDegrees >>
        p.directionCount >> boundary;
    Require(boundary <= 1, "Invalid boundary policy.");
    p.boundaryPolicy = static_cast<ThicknessBoundaryPolicy>(boundary);
    p.materialThreshold = c.threshold;
    std::array<double, 6> bounds{};
    for (auto &v : bounds)
        input >> v;
    p.evaluationBounds = bounds;
    input >> c.evaluation.lower >> c.evaluation.upper >> c.reference >> c.tolerance >>
        c.minCoverage;
    Require(bool(input) && c.unit == ThicknessUnit::Millimeter && std::isfinite(c.reference) &&
                std::isfinite(c.tolerance) && c.tolerance >= 0 && std::isfinite(c.minCoverage) &&
                c.minCoverage > 0 && c.minCoverage <= 1,
            "Acceptance requires explicit LPS geometry in mm, recipe and reference.");
    if (fieldOutput)
    {
        std::size_t count = 0;
        std::string tag;
        input >> tag >> count;
        Require(bool(input) && tag == "field-queries-1" && count > 0 && count <= c.queries.max_size(),
                "Invalid or unrepresentable field query count.");
        c.queries.resize(count);
        for (auto &q : c.queries)
        {
            input >> q.id >> q.kind;
            for (auto &v : q.point) input >> v;
            input >> q.expected;
            Require(bool(input) && std::isfinite(q.expected) && q.expected > 0 &&
                std::all_of(q.point.begin(), q.point.end(), [](double v) { return std::isfinite(v); }),
                "Invalid field query reference.");
        }
        c.outputPath = fieldOutput;
    }
    std::string extra;
    Require(!(input >> extra), "Unexpected acceptance fields.");
    const auto maximum = std::min({c.volume.voxels.max_size(),
        static_cast<std::size_t>(std::numeric_limits<std::streamoff>::max()) / sizeof(float),
        static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()) / sizeof(float)});
    std::size_t count = 1;
    for (auto d : c.volume.geometry.dimensions)
    {
        Require(d > 0 && count <= maximum / static_cast<std::size_t>(d),
                "Acceptance volume shape is not representable.");
        count *= static_cast<std::size_t>(d);
    }
    c.volume.voxels.resize(count);
    std::ifstream raw(rawPath, std::ios::binary | std::ios::ate);
    Require(raw && raw.tellg() == static_cast<std::streamoff>(count * sizeof(float)),
            "RAW float32 little-endian shape mismatch.");
    raw.seekg(0);
    raw.read(reinterpret_cast<char *>(c.volume.voxels.data()),
             static_cast<std::streamsize>(count * sizeof(float)));
    Require(bool(raw), "RAW read failed.");
    c.volume.metadata.identity.datasetId = rawPath;
    c.volume.metadata.source.uri = rawPath;
    c.volume.metadata.source.kind = ImageSourceKind::Memory;
    c.evaluation.histogramRange = {0, p.maxDistance};
    return c;
}
Acceptance Synthetic()
{
    Acceptance c;
    c.volume.geometry.dimensions = {32, 32, 32};
    c.volume.geometry.spacing = {1, 1, 1};
    c.volume.geometry.origin = {-31, -31, 0};
    c.volume.voxels.resize(32 * 32 * 32);
    c.volume.metadata.identity.datasetId = "synthetic-rounded-slab";
    c.volume.metadata.source.kind = ImageSourceKind::Memory;
    c.volume.metadata.source.uri = "memory://synthetic-rounded-slab";
    for (int z = 0; z < 32; ++z)
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
            {
                const double distance = std::max(
                    {std::abs(x - 15.5) - 10, std::abs(y - 15.5) - 10, std::abs(z - 15.5) - 4});
                c.volume.voxels[x + 32 * (y + 32 * z)] =
                    static_cast<float>(500 * (1 - std::tanh(distance / 0.7)));
            }
    auto &p = c.params;
    p.maxDistance = 24;
    p.sampleSpacing = 1;
    // 合成灰度跨度 1000，表面阈值经公开快照传入壁厚请求。
    p.maxBoundaryError = 0.5;
    p.directionCount = 1;
    p.evaluationBounds = std::array<double, 6>{10, 21, 10, 21, 0, 31};
    c.evaluation = {7, 9, {0, 24}, 24, 0};
    return c;
}
class Probe final : public HostFeature
{
  public:
    std::string_view GetFeatureId() const noexcept override
    {
        return "thickness.acceptance.probe";
    }
    bool AttachHost(const HostFeatureContext &c) override
    {
        context = c;
        return true;
    }
    bool DetachHost() override
    {
        context = {};
        return true;
    }
    bool OnHostTick() override
    {
        return true;
    }
    HostFeatureContext context;
};

struct DisplayFault final {
    bool isEnabled=false;
    std::vector<std::shared_ptr<FeatureOverlay>> candidates;
    std::vector<std::shared_ptr<FeatureOverlay>> attached;
};
class FaultOverlayPort final : public OverlayService {
public:
    FaultOverlayPort(std::shared_ptr<OverlayService> port,std::shared_ptr<DisplayFault> fault,bool isLast)
        : m_port(std::move(port)),m_fault(std::move(fault)),m_isLast(isLast) {}
    bool AttachOverlay(std::shared_ptr<FeatureOverlay> overlay) override {
        if(m_fault->isEnabled)m_fault->candidates.push_back(overlay);
        const bool attached=m_port->AttachOverlay(overlay);
        if (attached) m_fault->attached.push_back(overlay);
        return attached && !(m_fault->isEnabled && m_isLast);
    }
    void RemoveOverlay(std::shared_ptr<FeatureOverlay> overlay) noexcept override {
        m_port->RemoveOverlay(overlay);
        auto& attached=m_fault->attached;
        attached.erase(std::remove(attached.begin(),attached.end(),overlay),attached.end());
        auto& items=m_fault->candidates;
        items.erase(std::remove(items.begin(),items.end(),overlay),items.end());
    }
    void ClearOverlays() noexcept override { m_port->ClearOverlays(); }
private:
    std::shared_ptr<OverlayService> m_port;
    std::shared_ptr<DisplayFault> m_fault;
    bool m_isLast;
};
class FaultViews final : public FeatureViewDirectory {
public:
    FaultViews(std::shared_ptr<FeatureViewDirectory> views,std::shared_ptr<DisplayFault> fault)
        : m_views(std::move(views)),m_fault(std::move(fault)) {}
    std::vector<HostFeatureView> GetViews(const HostViewTargets& t) const override {return m_views->GetViews(t);}
    std::shared_ptr<FeatureViewService> GetFeaturePort(const std::string& id) const override {return m_views->GetFeaturePort(id);}
    std::optional<HostInputView> GetInputView(const HostViewTarget& t) const override {return m_views->GetInputView(t);}
    std::shared_ptr<OverlayService> GetOverlayPort(const std::string& id) const override {
        return std::make_shared<FaultOverlayPort>(m_views->GetOverlayPort(id),m_fault,id=="thickness-3");
    }
private:
    std::shared_ptr<FeatureViewDirectory> m_views;
    std::shared_ptr<DisplayFault> m_fault;
};
class DisplayWorkerControl final : public FeatureHostControl {
public:
    explicit DisplayWorkerControl(std::shared_ptr<FeatureHostControl> host) : m_host(std::move(host)) {}
    bool AttachInput(HostInputBinding input) override { return m_host->AttachInput(std::move(input)); }
    bool DetachInput(std::string_view id) override { return m_host->DetachInput(id); }
    bool SetActiveViews(const std::vector<std::string>& ids) override { return m_host->SetActiveViews(ids); }
    bool SetViewStatus(const std::vector<std::string>& ids, const std::string& status) override {
        return m_host->SetViewStatus(ids, status);
    }
    bool SendSceneDelta(FeatureSceneDelta delta) override { return m_host->SendSceneDelta(std::move(delta)); }
    bool SendOwnerComplete(std::function<void()> complete) override {
        return m_host->SendOwnerComplete(std::move(complete));
    }
    std::uint64_t GetAttachmentId() const noexcept override { return m_host->GetAttachmentId(); }
    std::optional<HostSemanticTarget> GetDisplayTarget(const std::string& view, const std::string& item) const override {
        return m_host->GetDisplayTarget(view, item);
    }
    bool GetSemanticTargetValid(const HostSemanticTarget& target) const override {
        return m_host->GetSemanticTargetValid(target);
    }
    bool SendWorkAvailable() override {
        if (std::this_thread::get_id() != m_owner && displayWake.valid()) displayWake.wait();
        return m_host->SendWorkAvailable();
    }
    std::shared_future<void> displayWake;
private:
    std::shared_ptr<FeatureHostControl> m_host;
    const std::thread::id m_owner = std::this_thread::get_id();
};
class WallMount final : public HostFeature {
public:
    WallMount(std::shared_ptr<WallThicknessHostFeature> wall,std::shared_ptr<DisplayFault> fault)
        : m_wall(std::move(wall)),m_fault(std::move(fault)) {}
    std::string_view GetFeatureId() const noexcept override {return m_wall->GetFeatureId();}
    FeatureDataContract GetDataContract() const override {return m_wall->GetDataContract();}
    bool AttachHost(const HostFeatureContext& context) override {
        auto candidate=context;candidate.views=std::make_shared<FaultViews>(context.views,m_fault);
        control=std::make_shared<DisplayWorkerControl>(context.host);
        candidate.host=control;
        return m_wall->AttachHost(candidate);
    }
    bool DetachHost() override {return m_wall->DetachHost();}
    bool OnHostTick() override {
        const bool busy = m_wall->GetState().isBusy;
        vtkTimeStamp before;
        before.Modified();
        const auto start = std::chrono::steady_clock::now();
        const bool ok = m_wall->OnHostTick();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (busy && !m_wall->GetState().isBusy) {
            publicationStart = before.GetMTime();
            publicationTime = elapsed;
        }
        return ok;
    }
    std::shared_ptr<DisplayWorkerControl> control;
    vtkMTimeType publicationStart = 0;
    std::chrono::steady_clock::duration publicationTime{};
private:
    std::shared_ptr<WallThicknessHostFeature> m_wall;
    std::shared_ptr<DisplayFault> m_fault;
};
void TestSession(Acceptance c, bool useRoi = false)
{
    HostSessionConfig config;
    config.driveMode = HostDriveMode::HostDriven;
    const std::array<HostRenderViewRole, 4> roles{
        HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice,
        HostRenderViewRole::FrontBackSlice, HostRenderViewRole::LeftRightSlice};
    const std::array<HostRenderMode, 4> modes{
        HostRenderMode::IsoSurface, HostRenderMode::SliceTopDown, HostRenderMode::SliceFrontBack,
        HostRenderMode::SliceLeftRight};
    for (std::size_t i = 0; i < 4; ++i)
    {
        HostRenderViewConfig view;
        view.id = "thickness-" + std::to_string(i);
        view.role = roles[i];
        view.inputMode = HostInputMode::HostInjected;
        view.isEventLoopEnabled = i == 0;
        view.window.width = 256;
        view.window.height = 256;
        view.window.viewInit.viewMode = modes[i];
        view.window.viewInit.hasIso = true;
        view.window.viewInit.isoThreshold = c.threshold;
        view.renderWindow = vtkSmartPointer<vtkRenderWindow>::New();
        view.renderWindow->SetOffScreenRendering(1);
        config.renderViews.push_back(view);
    }
    VtkAppHostSession session(std::move(config));
    struct StopGuard final
    {
        VtkAppHostSession &session;
        ~StopGuard()
        {
            session.Stop();
        }
    } stopGuard{session};
    Require(session.BuildSession(), "BuildSession failed.");
    auto probe = std::make_shared<Probe>();
    auto part = std::make_shared<PartSegmentationHostFeature>();
    auto surface = std::make_shared<SurfaceDeterminationHostFeature>();
    auto wall = std::make_shared<WallThicknessHostFeature>(c.limits);
    auto displayFault=std::make_shared<DisplayFault>();
    auto wallMount=std::make_shared<WallMount>(wall,displayFault);
    Require(session.AttachFeature(probe) && session.AttachFeature(part) &&
                session.AttachFeature(surface) && session.AttachFeature(wallMount),
            "Attach public features failed.");
    Require(!session.Start(), "HostDriven must reject the native event-loop entry.");
    const auto wait = [&](const auto &ready)
    {
        const auto start = std::chrono::steady_clock::now();
        auto deadline = std::chrono::steady_clock::time_point::max();
        if (c.limits.deadlineMilliseconds) {
            const auto available = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - start).count();
            const auto requested = *c.limits.deadlineMilliseconds;
            if (available > 30000 && requested < static_cast<std::size_t>(available - 30000))
                deadline = start + std::chrono::milliseconds(requested + 30000);
        }
        while (!ready() && std::chrono::steady_clock::now() < deadline)
        {
            HostInternal::UpdateFrame(session);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Require(ready(), "Public entry completion deadline exceeded.");
    };
    bool loaded = false;
    Require((session.SendRequest(std::move(c.volume), [&](HostResult hostResultOk) { const bool ok = hostResultOk.isSucceeded; loaded = ok; }).status == HostAdmissionStatus::Accepted),
            "Volume reload rejected.");
    wait([&] { return loaded; });
    auto sourceRevision = session.GetImageDescriptor()->dataRevision;
    DataRevisionRef labelRevision;
    if (c.queries.empty())
    {
        PartSegmentationRequest pr;
        pr.action = PartSegmentationAction::Start;
        pr.start = PartSegmentationStartParams{};
        pr.start->threshold = c.threshold;
        pr.start->targetViews.viewIds = {"thickness-0"};
        std::optional<PartSegmentationResult> parts;
        Require(part->SendRequest(pr, [&](auto r) { parts = std::move(r); }).status ==
                    PartAdmissionStatus::Accepted, "Part request rejected.");
        wait([&] { return bool(parts); });
        Require(parts->status == PartResultStatus::Succeeded, "Part segmentation failed.");
        labelRevision = parts->labelMap;
    }
    else
    {
        // HostReload 是 float 几何的便利入口。用既有数据图值接口发布文件给定的
        // double 几何，再通过公开选择入口激活；不改 Host API，也不改 RAW 值。
        const auto original = probe->context.data->GetDataGraph().view->GetData(sourceRevision);
        const auto loadedRaw = std::dynamic_pointer_cast<const ImageGrid3DPayload>(original->payload);
        Require(bool(loadedRaw), "Loaded field image missing.");
        auto geometry = loadedRaw->GetGeometry();
        const std::array<double, 3> rasSign{-1, -1, 1};
        auto originLps = c.exactOriginLps;
        for (unsigned a = 0; a < 3; ++a)
        {
            double alignment = 0;
            for (unsigned k = 0; k < 3; ++k)
                alignment += geometry.direction[3 * k + a] * rasSign[k] * c.volume.geometry.direction[3 * k + a];
            Require(std::abs(std::abs(alignment) - 1) < 1e-10, "Unexpected load axis permutation.");
            if (alignment < 0)
                for (unsigned k = 0; k < 3; ++k)
                    originLps[k] += c.volume.geometry.direction[3 * k + a] * c.exactSpacing[a] * (geometry.dimensions[a] - 1);
        }
        for (unsigned a = 0; a < 3; ++a)
        {
            geometry.origin[a] = rasSign[a] * originLps[a];
            geometry.spacing[a] = c.exactSpacing[a];
        }
        const DataRevisionRef precise{probe->context.data->CreateDataEntityId(), 1};
        DataTransaction geometryTransaction;
        geometryTransaction.outputs = {{precise.entityId, 0, DataTypes::imageGrid3D,
            {{"source-volume", sourceRevision}},
            DataInternal::ImageGridPayloadFactory::CreateGeometrySnapshot(*loadedRaw, geometry),
            DataProvenance{"acceptance-input", "provided-geometry", "1", "exact supplied LPS geometry; unchanged scalar bytes"}}};
        Require(probe->context.data->SetDataCommit(std::move(geometryTransaction)).status == DataCommitStatus::Succeeded,
                "Exact field geometry publication failed.");
        HostDataSelectRequest select;
        select.dataRevision = precise;
        select.expectedBindingRevision = session.GetImageDescriptor()->bindingRevision;
        bool selected = false, selectionOk = false;
        Require((session.SendRequest(std::move(select), [&](HostResult hostResultOk) { const bool ok = hostResultOk.isSucceeded; selectionOk = ok; selected = true; }).status == HostAdmissionStatus::Accepted),
                "Exact field image selection rejected.");
        wait([&] { return selected; });
        Require(selectionOk && session.GetImageDescriptor()->dataRevision == precise &&
                    session.GetImageDescriptor()->origin == geometry.origin,
                "Public selection must retain exact field geometry.");
        sourceRevision = precise;
        // 真数据重放的材料标签由原始灰度定义；不将连通零件编号当作不同材料。
        const auto graph = probe->context.data->GetDataGraph();
        const auto data = graph.view->GetData(sourceRevision);
        const auto raw = std::dynamic_pointer_cast<const ImageGrid3DPayload>(data->payload);
        Require(raw && raw->GetValueType() == ImageValueType::Float32, "Field case scalar type differs.");
        auto labels = std::make_shared<std::vector<std::uint8_t>>(raw->GetValues()->size() / sizeof(float));
        for (std::size_t i = 0; i < labels->size(); ++i)
        {
            float value = 0;
            std::memcpy(&value, raw->GetValues()->data() + i * sizeof(float), sizeof(float));
            Require(std::isfinite(value), "Field case contains non-finite RAW.");
            (*labels)[i] = value >= c.threshold ? 1 : 0;
        }
        labelRevision = {probe->context.data->CreateDataEntityId(), 1};
        DataTransaction transaction;
        transaction.outputs = {{labelRevision.entityId, 0, DataTypes::labelMap3D,
            {{"source-volume", sourceRevision}}, std::make_shared<const LabelMap3DPayload>(raw->GetGeometry(),
                LabelMapValues{std::shared_ptr<const std::vector<std::uint8_t>>(labels)})}};
        const auto committed = probe->context.data->SetDataCommit(std::move(transaction));
        Require(committed.status == DataCommitStatus::Succeeded, "Field material publication failed.");
    }
    SurfaceDeterminationRequest sr;
    sr = SurfaceStartRequest{};
    std::get<SurfaceStartRequest>(sr).start = SurfaceDeterminationStartParams{};
    std::get<SurfaceStartRequest>(sr).start->targetViews.viewIds = {"thickness-0"};
    std::get<SurfaceStartRequest>(sr).start->componentSelection = SurfaceComponentSelection::All;
    std::get<SurfaceStartRequest>(sr).start->initialIsoValue = c.threshold;
    std::get<SurfaceStartRequest>(sr).start->materialRange = c.materialRange;
    std::get<SurfaceStartRequest>(sr).start->minimumObjectVoxels = c.queries.empty() ? 1 : 0;
    std::optional<SurfaceDeterminationResult> determined;
    Require(surface->SendRequest(sr, [&](auto r) { determined = std::move(r); }).status ==
                SurfaceAdmissionStatus::Accepted,
            "Surface request rejected.");
    wait([&] { return bool(determined); });
    std::cout << "surface outcome=" << unsigned(determined->status) << " message=" << determined->message << '\n';
    Require(determined->status == SurfaceResultStatus::Succeeded, "Surface determination failed.");
    const auto mesh = surface->GetSurfaceSnapshot();
    Require(bool(mesh), "Surface snapshot missing.");
    Require(determined->isPublished && mesh->purpose == SurfaceTaskPurpose::Determine &&
                mesh->sourceRevision == sourceRevision &&
                surface->GetResultValidity(mesh->dataRevision).status == SurfaceRestoreStatus::Current,
            "Wall input requires a current formal Surface generation from the Part source.");
    std::size_t accepted = 0;
    double maxResidual = 0, maxSigma = 0;
    for (const auto &point : *mesh->points)
    {
        if (point.flags == SurfacePointFlags::None)
            ++accepted;
        maxResidual = std::max(maxResidual, double(point.fitResidual));
        maxSigma = std::max(maxSigma, double(point.estimatedLocalizationSigma));
    }
    std::cout << "surface points=" << mesh->points->size() << " accepted=" << accepted
              << " fitResidualMax=" << maxResidual << " localizationSigmaMax=" << maxSigma << '\n';
    ThicknessRequest request;
    request = ThicknessStartRequest{};
    std::get<ThicknessStartRequest>(request).input = ThicknessInput{mesh->sourceRevision,
                                   labelRevision,
                                   mesh->meshRevision,
                                   std::string(primaryVolumeBinding),
                                   {},
                                   {},
                                   {c.label},
                                   c.unit};
    std::get<ThicknessStartRequest>(request).params = c.params;
    std::get<ThicknessStartRequest>(request).params.materialThreshold = mesh->resolvedParams.initialIsoValue;
    if(useRoi) {
        RoiRequest region;region.definition.source=sourceRevision;region.metadata.name="上侧评价点";
        RoiNode box;box.primitive.localToSource={5.5,0,0,15.5,0,5.5,0,15.5,0,0,2,20,0,0,0,1};
        region.definition.nodes={box};const auto created=session.SetRoi(region);
        Require(created.error==RoiError::None && created.roi,"Evaluation ROI creation failed.");
        auto& params=std::get<ThicknessStartRequest>(request).params;
        params.evaluationBounds.reset();params.evaluationRoi=created.roi->revision;
    }
    std::get<ThicknessStartRequest>(request).evaluation = c.evaluation;
    ThicknessDisplay display;
    display.range = {0, c.params.maxDistance};
    for (int i = 0; i < 4; ++i)
        display.targetViews.viewIds.push_back("thickness-" + std::to_string(i));
    std::get<ThicknessStartRequest>(request).display = display;
    std::optional<ThicknessResult> completed;
    // 仅测试观测：真实 Wall 输入指纹（默认关闭，MVVCVTK_WALL_INPUT_FINGERPRINT=<prefix>）。
    WallInputFingerprint::Options observationOptions;
    if (WallInputFingerprint::Enabled())
    {
        observationOptions = WallInputFingerprint::LoadOptions();
        // 新一轮尝试前先失效旧完成标记，避免本轮失败后旧产物冒充新成功。
        // ENOENT 视为无旧产物；删除失败或仍残留（只读/占用）必须立即中止。
        for (const char *suffix : { ".input.json", ".result.json", ".meta.json",
                 ".nodes.bin", ".samples.bin", ".candidate-indices.bin" })
        {
            for (const std::string &path : { observationOptions.outputPrefix + suffix,
                     observationOptions.outputPrefix + suffix + ".tmp" })
            {
                std::string cleanupError;
                Require(WallInputFingerprint::RemoveStaleArtifact(path, cleanupError),
                        ("WALL observer stale cleanup failed: " + cleanupError).c_str());
            }
        }
        std::string fingerprint, json, error;
        const auto &start = std::get<ThicknessStartRequest>(request);
        const bool ok = WallInputFingerprint::BuildInputFingerprint(
            probe->context.data->GetDataGraph(), start.input, start.params, start.evaluation,
            fingerprint, json, error);
        // 失败即整体失败（不发布半成品），由测试框架以非零退出。
        Require(ok, ("WALL observer input fingerprint failed: " + error).c_str());
        {
            const std::string inputPath = observationOptions.outputPrefix + ".input.json";
            const std::string tempPath = inputPath + ".tmp";
            std::ofstream file(tempPath, std::ios::trunc);
            Require(bool(file), "WALL observer cannot open input fingerprint output.");
            file << json;
            file.flush();
            Require(bool(file), "WALL observer input fingerprint write failed.");
            file.close();
            Require(bool(file), "WALL observer input fingerprint close failed.");
            std::remove(inputPath.c_str()); // 发布步骤：允许覆盖既有产物，非原子替换
            Require(std::rename(tempPath.c_str(), inputPath.c_str()) == 0,
                    "WALL observer input fingerprint rename failed.");
        }
        std::cout << "WALL_FINGERPRINT input=" << fingerprint << '\n';
    }
    Require(wall->SendRequest(request, [&](auto r) { completed = std::move(r); }).status ==
                ThicknessAdmissionStatus::Accepted,
            "Wall request rejected.");
    wait([&] { return bool(completed); });
    std::cout << "outcome=" << unsigned(completed->status) << " message=" << completed->message
              << '\n';
    const auto result = wall->GetResult(completed->result);
    if (result)
    {
        std::cout << "evaluatedArea=" << result->statistics.evaluatedArea
                  << " validArea=" << result->statistics.validArea << " reasons=";
        for (auto count : result->statistics.reasonCounts)
            std::cout << count << ',';
        std::cout << '\n';
    }
    Require(result && completed->status == ThicknessStatus::Succeeded && completed->isActivated,
            "Wall public analysis failed.");
    // 仅测试观测：在旧 query 断言之前导出完整 nodes/samples 与 r3 固定 16 点。
    if (WallInputFingerprint::Enabled() && result)
    {
        const auto &start = std::get<ThicknessStartRequest>(request);
        const auto sourceData = probe->context.data->GetDataGraph().view->GetData(start.input.source);
        const auto sourcePayload = sourceData
            ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(sourceData->payload) : nullptr;
        Require(bool(sourcePayload), "WALL observer source geometry missing.");
        WallInputFingerprint::Observation observation;
        std::string error;
        // 期望值只取公开查询结果；节点厚度仅作诊断参考。
        const WallInputFingerprint::QueryFn query =
            [wall, resultRevision = result->result](const ThicknessPoint &point) {
                return wall->GetThicknessValue(resultRevision, point);
            };
        const bool ok = WallInputFingerprint::ExportResultObservation(
            query, *result, sourcePayload->GetGeometry(), observationOptions,
            observation, error);
        Require(ok, ("WALL observer result export failed: " + error).c_str());
        {
            const std::string resultPath = observationOptions.outputPrefix + ".result.json";
            const std::string tempPath = resultPath + ".tmp";
            std::ofstream file(tempPath, std::ios::trunc);
            Require(bool(file), "WALL observer cannot open result output.");
            file << observation.json;
            file.flush();
            Require(bool(file), "WALL observer result write failed.");
            file.close();
            Require(bool(file), "WALL observer result close failed.");
            std::remove(resultPath.c_str()); // 发布步骤：允许覆盖既有产物，非原子替换
            Require(std::rename(tempPath.c_str(), resultPath.c_str()) == 0,
                    "WALL observer result rename failed.");
        }
        // caseSeed 只作标注，不进入任何内容 hash。
        if (!observationOptions.caseSeed.empty())
        {
            const std::string metaPath = observationOptions.outputPrefix + ".meta.json";
            const std::string tempPath = metaPath + ".tmp";
            std::ofstream file(tempPath, std::ios::trunc);
            Require(bool(file), "WALL observer cannot open meta output.");
            file << "{\"caseSeed\":\"" << WallInputFingerprint::JsonEscape(observationOptions.caseSeed)
                 << "\",\"status\":\"" << observation.status << "\"}\n";
            file.flush();
            Require(bool(file), "WALL observer meta write failed.");
            file.close();
            Require(bool(file), "WALL observer meta close failed.");
            std::remove(metaPath.c_str()); // 发布步骤：允许覆盖既有产物，非原子替换
            Require(std::rename(tempPath.c_str(), metaPath.c_str()) == 0,
                    "WALL observer meta rename failed.");
        }
        std::cout << "WALL_FINGERPRINT result=" << observation.status
                  << " nodes=" << observation.nodeCount
                  << " samples=" << observation.sampleCount
                  << " candidates=" << observation.candidateCount
                  << " calibration=" << observation.samples.size()
                  << " coreError=\"" << observation.coreError << "\"\n";
    }
    if(useRoi) {
        const auto ref=std::get<ThicknessStartRequest>(request).params.evaluationRoi;
        Require(result->archive.params.evaluationRoi==ref,"Result lost its exact ROI revision.");
        const auto roi=probe->context.data->GetRoi(probe->context.data->GetDataGraph(),*ref,sourceRevision);
        Require(roi.error==RoiError::None,"Published evaluation ROI is unreadable.");
        std::size_t inside=0,outside=0;
        for(const auto& sample:*result->samples) {
            if(roi.roi->GetContains(sample.source)) {
                ++inside;Require(sample.validity!=ThicknessValidity::OutsideEvaluation,"ROI interior was excluded.");
            } else {++outside;Require(sample.validity==ThicknessValidity::OutsideEvaluation,"ROI exterior was evaluated.");}
        }
        const auto data=probe->context.data->GetData(probe->context.data->GetDataGraph(),completed->result);
        Require(inside && outside==0 && std::abs(result->statistics.evaluatedArea-121)<1e-8 && std::any_of(data->inputs.begin(),data->inputs.end(),[&](const auto& input){
            return input.role=="evaluation-roi" && input.source==*ref;
        }),"Published ROI fragments lost selection area, parent support or dependency.");
        Require(!wall->GetThicknessValue(completed->result,{15.5,15.5,11.5}),"Outside ROI query returned a thickness.");
        // 上侧约 20，下侧约 12；ROI 只包含上侧，已有 8 mm 解析参照仍须通过。
    }
    std::cout << std::setprecision(17) << "minimum=" << result->statistics.minimum.value_or(-1)
              << " coverage=" << result->statistics.coverage
              << " samples=" << result->statistics.sampleCount << '\n';
    if (c.queries.empty())
        Require(result->statistics.minimum &&
                    std::abs(*result->statistics.minimum - c.reference) <= c.tolerance,
                "Reference minimum tolerance failed.");
    else
    {
        std::ofstream rows(c.outputPath);
        Require(bool(rows), "Cannot open field query output.");
        rows << std::setprecision(17) << "id\tkind\tx\ty\tz\texpected\tvalue\tabsError\n";
        std::size_t missing = 0, different = 0;
        double maximum = 0;
        for (const auto &q : c.queries)
        {
            const auto value = wall->GetThicknessValue(completed->result, q.point);
            rows << q.id << '\t' << q.kind;
            for (const auto v : q.point) rows << '\t' << v;
            rows << '\t' << q.expected << '\t';
            if (!value) { ++missing; rows << "missing\tmissing\n"; continue; }
            const auto error = std::abs(*value - q.expected);
            maximum = std::max(maximum, error);
            if (error > c.tolerance) ++different;
            rows << *value << '\t' << error << '\n';
        }
        rows.close();
        std::cout << "field queries=" << c.queries.size() << " missing=" << missing
                  << " outsideTolerance=" << different << " maximumError=" << maximum << '\n';
        Require(!missing && !different, "Frozen node/query field replay differs.");
    }
    Require(result->statistics.coverage >= c.minCoverage, "Reference minimum coverage failed.");
    Require(completed->isDisplayReady, "Wall four-view display failed.");
    const auto mainView = probe->context.views->GetInputView({display.targetViews.viewIds.front()});
    Require(mainView && mainView->renderer, "Primary wall renderer is available.");
    const auto displayMesh = [&]() -> vtkPolyData* {
        auto* actors = mainView->renderer->GetActors();
        actors->InitTraversal();
        while (auto* actor = actors->GetNextActor()) {
            auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
            auto* mesh = mapper ? mapper->GetInput() : nullptr;
            auto* scalars = mesh ? mesh->GetCellData()->GetScalars() : nullptr;
            if (scalars && scalars->GetName() && std::strcmp(scalars->GetName(), "thickness.display") == 0)
                return mesh;
        }
        return nullptr;
    };
    auto* initialMesh = displayMesh();
    Require(initialMesh && initialMesh->GetPoints() &&
                initialMesh->GetPoints()->GetMTime() < wallMount->publicationStart,
            "The first displayed points were finalized before the publishing host tick.");
    Require(c.isReal || wallMount->publicationTime < std::chrono::seconds(1),
            "Publishing the prepared synthetic display exceeded one second.");
    std::cout << "Wall publication tick ms="
              << std::chrono::duration<double, std::milli>(wallMount->publicationTime).count() << '\n';
    const auto* initialPoints = initialMesh->GetPoints();
    HostInternal::UpdateFrame(session);
    ThicknessRequest selected;
    selected = ThicknessSampleRequest{};
    std::get<ThicknessSampleRequest>(selected).resultRevision = completed->result;
    Require(result->statistics.minimumSample.has_value(), "Minimum sample is unavailable.");
    std::get<ThicknessSampleRequest>(selected).sampleIndex = *result->statistics.minimumSample;
    Require(wall->SendRequest(selected).status == ThicknessAdmissionStatus::Accepted,
            "Sample selection failed.");
    const auto &sample = (*result->samples)[std::get<ThicknessSampleRequest>(selected).sampleIndex];
    const auto view = probe->context.views->GetFeaturePort("thickness-0");
    const auto world = view->GetWorldPosition(sample.source);
    Require(bool(world), "Sample world position missing.");
    // 上位机用现有Session请求定位切片，Feature不获得Host私有写端。
    HostSessionSetRequest cursor;
    cursor.cursor = HostCursorParams{*world, -1};
    bool positioned = false;
    Require((session.SendRequest(std::move(cursor), [&](HostResult hostResultOk) { const bool ok = hostResultOk.isSucceeded; positioned = ok; }).status == HostAdmissionStatus::Accepted),
            "Cursor request rejected.");
    wait([&] { return positioned; });
    HostInternal::UpdateFrame(session);
    Require(HostInternal::RenderFrame(session, {display.targetViews.viewIds, 0.001}).status ==
                HostInternal::RenderStatus::Rendered,
            "Actual OpenGL render failed.");
    const auto before = wall->GetResult(completed->result)->samples;
    const auto nodesBefore = wall->GetResult(completed->result)->nodes;
    const auto valueBefore = wall->GetThicknessValue(completed->result, sample.source);
    Require(valueBefore && std::abs(*valueBefore - sample.thickness) < 1e-12,
            "Public query and displayed sample must use the same node field.");
    ThicknessRequest color;
    color = ThicknessDisplayRequest{};
    std::get<ThicknessDisplayRequest>(color).display = display;
    std::get<ThicknessDisplayRequest>(color).result=completed->result;
    std::get<ThicknessDisplayRequest>(color).display.mode = ThicknessDisplayMode::Tolerance;
    std::get<ThicknessDisplayRequest>(color).display.rangeMode = ThicknessRangeMode::Result;
    std::array<int,4> oldProps{};
    for(std::size_t i=0;i<oldProps.size();++i)
        oldProps[i]=probe->context.views->GetInputView({display.targetViews.viewIds[i]})->renderer->GetViewProps()->GetNumberOfItems();
    const auto graphCommit=probe->context.data->GetDataGraph().commitId;
    const auto submitDisplay = [&](const ThicknessRequest& request) {
        std::optional<ThicknessResult> settled;
        const auto admission = wall->SendRequest(request, [&](const ThicknessResult& result) { settled = result; });
        Require(admission.status == ThicknessAdmissionStatus::Accepted, "Display request was not admitted.");
        wait([&] { return settled.has_value(); });
        return settled->status;
    };
    std::get<ThicknessDisplayRequest>(color).display.targetViews.viewIds.erase(std::get<ThicknessDisplayRequest>(color).display.targetViews.viewIds.begin());
    displayFault->isEnabled=true;
    Require(submitDisplay(color) == ThicknessStatus::DisplayFailed
        && displayFault->candidates.empty(),"Partially attached wall candidate was not fully removed.");
    for(std::size_t i=0;i<oldProps.size();++i)
        Require(probe->context.views->GetInputView({display.targetViews.viewIds[i]})->renderer->GetViewProps()->GetNumberOfItems()==oldProps[i],
            "Failed wall display replaced or leaked renderer props.");
    Require(probe->context.data->GetDataGraph().commitId==graphCommit
        && wall->GetResult(completed->result)->samples==before,"Failed display changed published numerical data.");
    displayFault->isEnabled=false;
    std::get<ThicknessDisplayRequest>(color).display.targetViews=display.targetViews;
    Require(submitDisplay(color) == ThicknessStatus::Succeeded,
            "Tolerance display rejected.");
    Require(displayMesh() && displayMesh()->GetPoints() == initialPoints,
            "Changing the palette and range keeps the published point buffer.");
    Require(wall->GetState().displayRange==std::optional<std::array<double,2>>({*result->statistics.minimum,*result->statistics.maximum}),
            "Tolerance classification must retain the measured result range.");
    Require(wall->GetResult(completed->result)->samples == before &&
                wall->GetResult(completed->result)->nodes == nodesBefore,
            "Display changes numerical buffer.");
    auto& numericAxis=std::get<ThicknessDisplayRequest>(color).display;numericAxis.rangeMode=ThicknessRangeMode::Manual;
    numericAxis.range={*result->statistics.minimum-.01,*result->statistics.maximum+.01};
    Require(submitDisplay(color)==ThicknessStatus::Succeeded
        &&wall->GetState().displayRange==std::optional<std::array<double,2>>(numericAxis.range),
        "A manual numerical axis must not truncate the tolerance mapping domain.");
    for (const auto mode : {ThicknessColorMode::Constant, ThicknessColorMode::Gradient,
             ThicknessColorMode::Rainbow, ThicknessColorMode::InverseRainbow, ThicknessColorMode::HueLoop}) {
        std::get<ThicknessDisplayRequest>(color).display.mode = ThicknessDisplayMode::Continuous;
        std::get<ThicknessDisplayRequest>(color).display.rangeMode = ThicknessRangeMode::Result;
        std::get<ThicknessDisplayRequest>(color).display.colorBand.mode = mode;
        Require(submitDisplay(color) == ThicknessStatus::Succeeded,
            "Color mode switch rejected.");
        const auto range = wall->GetState().displayRange;
        Require(range && (*range)[0] == *result->statistics.minimum
            && (*range)[1] == *result->statistics.maximum,
            "Automatic legend range does not follow the valid measured thickness.");
        Require(wall->GetResult(completed->result)->samples == before
            && probe->context.data->GetDataGraph().commitId == graphCommit,
            "Color mode changed formal data or measurement identity.");
    }
    std::get<ThicknessDisplayRequest>(color).display.rangeMode = ThicknessRangeMode::Histogram;
    Require(submitDisplay(color) == ThicknessStatus::Succeeded
        && wall->GetState().displayRange == std::optional<std::array<double,2>>(c.evaluation.histogramRange),
        "Histogram legend range does not follow the current evaluation.");
    const auto previousRange = wall->GetState().displayRange;
    std::get<ThicknessDisplayRequest>(color).display.colorBand.lowColor[0] = std::numeric_limits<double>::quiet_NaN();
    Require(wall->SendRequest(color).status == ThicknessAdmissionStatus::InvalidRequest
        && wall->GetState().displayRange == previousRange
        && wall->GetResult(completed->result)->samples == before,
        "Invalid palette must retain the existing result and display range.");
    // A 的完整色环（包含两尾）保存；新评价 B 按父结果意图继承，显式编辑后再切回 A。
    const auto a=completed->result;const auto aDisplay=wall->GetResult(a)->appliedDisplay;
    Require(aDisplay.has_value(),"Result A has no applied color configuration.");
    DataTransaction retain;retain.bindings.push_back({"color-regression.keep-a",0,true,{},a});
    Require(probe->context.data->SetDataCommit(std::move(retain)).status==DataCommitStatus::Succeeded,"Keep historical A for result switching.");
    std::optional<ThicknessResult> evaluated;
    Require(wall->SendRequest(ThicknessEvaluationRequest{c.evaluation},[&](auto r){evaluated=r;}).status==ThicknessAdmissionStatus::Accepted,"Evaluation B rejected.");
    wait([&]{return evaluated.has_value();});
    Require(evaluated->isActivated && evaluated->isDisplayReady,"New evaluation result was not displayed.");
    const auto b=evaluated->result;auto bDisplay=*wall->GetResult(b)->appliedDisplay;
    bDisplay.rangeMode=ThicknessRangeMode::Manual;bDisplay.range={0,c.params.maxDistance};
    bDisplay.colorBand.belowColor={1,0,0};bDisplay.colorBand.aboveColor={0,1,1};
    Require(submitDisplay(ThicknessDisplayRequest{bDisplay,b}) == ThicknessStatus::Succeeded,
        "Result B color edit rejected.");
    Require(wall->SendRequest(ThicknessDisplayRequest{*aDisplay,a}).status==ThicknessAdmissionStatus::InvalidRequest
        && wall->GetState().result==b && wall->GetState().appliedDisplay->colorBand.aboveColor==bDisplay.colorBand.aboveColor,"Draft A must not overwrite newly active B.");
    std::optional<ThicknessResult> activation;
    const auto activateA=wall->SendRequest(ThicknessActivationRequest{a,{}},[&](auto r){activation=r;});
    Require(activateA.status == ThicknessAdmissionStatus::Accepted, "Activation A was not admitted.");
    wait([&] { return activation.has_value(); });
    if(activateA.status!=ThicknessAdmissionStatus::Accepted || !wall->GetState().appliedDisplay
        || wall->GetState().appliedDisplay->colorBand.belowColor!=aDisplay->colorBand.belowColor)
        std::cerr<<"activation A admission="<<int(activateA.status)<<" resultExists="<<bool(wall->GetResult(a))<<" status="<<int(activation->status)<<" ready="<<activation->isDisplayReady<<'\n';
    Require(activateA.status==ThicknessAdmissionStatus::Accepted
        && wall->GetState().appliedDisplay->colorBand.belowColor==aDisplay->colorBand.belowColor
        && wall->GetState().appliedDisplay->colorBand.aboveColor==aDisplay->colorBand.aboveColor
        && wall->GetState().appliedDisplay->rangeMode==aDisplay->rangeMode,"A to B to A must restore the complete color ramp and range intent.");
    Require(submitDisplay(ThicknessActivationRequest{b,{}}) == ThicknessStatus::Succeeded
        && wall->GetState().appliedDisplay->colorBand.aboveColor==bDisplay.colorBand.aboveColor,"B retains its own unbounded tail color.");
    DataTransaction retainB;
    retainB.bindings.push_back({"color-regression.keep-b",0,true,{},b});
    Require(probe->context.data->SetDataCommit(std::move(retainB)).status==DataCommitStatus::Succeeded,
        "Keep historical B for cancelled activation.");
    Require(submitDisplay(ThicknessActivationRequest{a,{}}) == ThicknessStatus::Succeeded
        && !displayFault->attached.empty(), "Displayed A is required for cancellation.");
    auto freshDisplay = display;
    freshDisplay.mode = ThicknessDisplayMode::Continuous;
    freshDisplay.rangeMode = ThicknessRangeMode::Manual;
    freshDisplay.range = {0, 2 * c.params.maxDistance};
    freshDisplay.colorBand.mode = ThicknessColorMode::Constant;
    std::optional<ThicknessResult> cancelledDisplay;
    const auto activateB = wall->SendRequest(ThicknessActivationRequest{b,freshDisplay},
        [&](auto result) { cancelledDisplay = std::move(result); });
    Require(activateB.status == ThicknessAdmissionStatus::Accepted && !cancelledDisplay,
        "Activation B must start an asynchronous display build.");
    Require(displayFault->attached.empty() && !displayMesh(), "Activation B must immediately remove A's overlays.");
    std::promise<void> releaseDisplayWorker;
    wallMount->control->displayWake = releaseDisplayWorker.get_future().share();
    const bool ticked = wall->OnHostTick(); // Start the worker while preventing owner publication.
    const auto cancelB = wall->SendRequest(ThicknessCancelRequest{activateB.requestId});
    releaseDisplayWorker.set_value();
    Require(ticked && cancelB.status == ThicknessAdmissionStatus::Accepted,
        "Cancel must target B's in-flight display.");
    wait([&] { return cancelledDisplay.has_value(); });
    wallMount->control->displayWake = {};
    const auto activeBinding = probe->context.data->GetDataBinding(
        probe->context.data->GetDataGraph(), "wall-thickness.active");
    const auto active = wall->GetState();
    Require(cancelledDisplay->status == ThicknessStatus::Cancelled && activeBinding &&
        activeBinding->target == b && active.result == b && !active.isDisplayReady &&
        displayFault->attached.empty() && !displayMesh(),
        "Cancelling B must preserve its result binding with no A overlays.");
    const auto retained=probe->context.data->GetDataBinding(probe->context.data->GetDataGraph(),"color-regression.keep-a");
    const auto retainedB=probe->context.data->GetDataBinding(probe->context.data->GetDataGraph(),"color-regression.keep-b");
    DataTransaction release;release.bindings.push_back({"color-regression.keep-a",retained->revision,true,retained->target,{}});
    release.bindings.push_back({"color-regression.keep-b",retainedB->revision,true,retainedB->target,{}});
    Require(probe->context.data->SetDataCommit(std::move(release)).status==DataCommitStatus::Succeeded,"Release test-owned historical result bindings.");
    Require(session.DetachFeature(*wallMount) && session.DetachFeature(*surface) &&
                session.DetachFeature(*part) && session.DetachFeature(*probe),
            "Public feature detach failed.");
    Require(session.Stop(), "Session Stop failed.");
    std::cout << (c.isReal ? "REAL" : "SYNTHETIC")
              << " public Host/Part/Surface/Wall/4-view/cursor pipeline passed.\n";
}
} // namespace
static int Run(int argc, char **argv)
{
    try
    {
        if (argc == 2 && std::string(argv[1]) == "--synthetic")
            TestSession(Synthetic());
        else if (argc == 2 && std::string(argv[1]) == "--shared-roi")
            TestSession(Synthetic(),true);
        else if (argc == 3 && std::string(argv[1]) == "--real")
            TestSession(ReadCase(argv[2]));
        else if (argc == 4 && std::string(argv[1]) == "--field")
            TestSession(ReadCase(argv[2], argv[3]));
        else
        {
            std::cerr << "Usage: WallThicknessSessionTests --synthetic | --real <acceptance.txt> | --field <acceptance.txt> <output.tsv>\n";
            return 2;
        }
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}

int main(int argc, char **argv)
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
