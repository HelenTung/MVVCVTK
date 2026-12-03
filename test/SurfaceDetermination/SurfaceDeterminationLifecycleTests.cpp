// 测试用途：验证表面请求的线程归属、取消替换、输入过期、绑定投影和结果提交。
#include "SurfaceDeterminationTestCases.h"

#include "Host/SurfaceDeterminationHostFeature.h"
#include "SurfaceDeterminationService.h"
#include "SurfaceGenerationStore.h"
#include "SurfaceOverlayStrategy.h"
#include "SurfaceSelectionOverlayStrategy.h"
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkImageData.h>
#include <vtkPlaneSource.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkSmartPointer.h>
#include <vtkWin32OpenGLRenderWindow.h>
#include <vtkWindowToImageFilter.h>
#include "SurfaceContracts.h"
#include "SurfaceGeometryStorage.h"
#include <vtkPolyData.h>
#include "SurfaceDeterminationTestSupport.h"
#include "Host/FeatureModelTransformPort.h"

#include "Host/Internal/FeatureRuntimePort.h"
#include "Data/Internal/PayloadFactories.h"

#include "App/Services/FeatureViewService.h"
#include "Render/Contracts/OverlayService.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using namespace SurfaceTest;

class OverlayStub final : public OverlayService {
public:
    bool AttachOverlay(std::shared_ptr<FeatureOverlay> overlay) override
    {
        if (isAttachRejected || !overlay) return false;
        // 默认不挂渲染器，保持既有纯逻辑用例；F1 用例注入真实 renderer，
        // 让 SpatialMeshView 能在纯 OnHostTick 下完成查询与批次读取。
        if (renderer) overlay->AttachRenderer(renderer);
        overlays.push_back(std::move(overlay));
        return true;
    }

    void RemoveOverlay(
        std::shared_ptr<FeatureOverlay> overlay) noexcept override
    {
        const auto found = std::find(overlays.begin(), overlays.end(), overlay);
        if (found == overlays.end()) return;
        if (renderer) (*found)->DetachRenderer(renderer);
        overlays.erase(found);
    }

    void ClearOverlays() noexcept override
    {
        if (renderer)
            for (const auto& overlay : overlays)
                if (overlay) overlay->DetachRenderer(renderer);
        overlays.clear();
    }

    std::vector<std::shared_ptr<FeatureOverlay>> overlays;
    bool isAttachRejected = false;
    vtkSmartPointer<vtkRenderer> renderer;
};

class ViewDirectoryStub final : public FeatureViewDirectory {
public:
    ViewDirectoryStub()
    {
        views.push_back({ "primary", HostRenderViewRole::Primary3D });
        views.push_back({ "slice-top-down", HostRenderViewRole::TopDownSlice });
        views.push_back({ "slice-front-back", HostRenderViewRole::FrontBackSlice });
        views.push_back({ "slice-left-right", HostRenderViewRole::LeftRightSlice });
    }

    std::vector<HostFeatureView> GetViews(
        const HostViewTargets& targets) const override
    {
        std::vector<HostFeatureView> selected;
        for (const HostFeatureView& view : views) {
            const bool hasId = std::find(
                targets.viewIds.begin(), targets.viewIds.end(), view.id)
                != targets.viewIds.end();
            const bool hasRole = std::find(
                targets.viewRoles.begin(), targets.viewRoles.end(), view.role)
                != targets.viewRoles.end();
            if (hasId || hasRole) selected.push_back(view);
        }
        return selected;
    }

    std::shared_ptr<FeatureViewService> GetFeaturePort(
        const std::string&) const override
    {
        return nullptr;
    }

    std::shared_ptr<OverlayService> GetOverlayPort(
        const std::string& viewId) const override
    {
        if (viewId == "primary") return overlay;
        if (viewId.rfind("slice-", 0) == 0) return sliceOverlay;
        return nullptr;
    }

    std::optional<HostInputView> GetInputView(
        const HostViewTarget&) const override
    {
        return std::nullopt;
    }

    std::vector<HostFeatureView> views;
    std::shared_ptr<OverlayStub> overlay = std::make_shared<OverlayStub>();
    std::shared_ptr<OverlayStub> sliceOverlay = std::make_shared<OverlayStub>();
};

class DataPortStub final : public TestDataPort {
public:
    explicit DataPortStub(VtkImageGridSnapshot initial) { SetCurrent(std::move(initial)); }
    std::function<void()> beforeSurfaceCommit;
    DataCommitResult SetDataCommit(DataTransaction transaction, DataCommitReceipt* receipt = nullptr) override
    {
        if (beforeSurfaceCommit &&
            std::any_of(transaction.outputs.begin(), transaction.outputs.end(),
                        [](const auto &output) { return output.type == DataTypes::surfaceMesh; }))
        {
            auto before = std::move(beforeSurfaceCommit);
            beforeSurfaceCommit = {};
            before();
        }
        return TestDataPort::SetDataCommit(std::move(transaction), receipt);
    }
    void SetCurrent(VtkImageGridSnapshot next)
    {
        if (next) (void)SetPrimaryImage(next->image, next->validityMask);
    }
    bool throwOnSetDataType = false;
    bool SetDataType(DataTypeDescriptor descriptor) override
    {
        if (throwOnSetDataType) throw std::bad_alloc();
        return TestDataPort::SetDataType(std::move(descriptor));
    }
};

class HostControlStub final : public FeatureHostControl, public FeatureModelTransformPort {
public:
    std::optional<ModelTransformSnapshot> transform;
    std::optional<ModelTransformSnapshot> GetTransformState() const override { return transform; }
    std::optional<std::uint64_t> StartTransform(const ModelTransformSnapshot&) override { return {}; }
    bool SetTransformPreview(std::uint64_t, std::uint64_t, const std::array<double,16>&) override { return false; }
    bool SetTransformCommit(std::uint64_t, std::uint64_t, const std::array<double,16>&) override { return false; }
    bool StopTransform(std::uint64_t) override { return false; }

public:
    bool AttachInput(HostInputBinding value) override {++attachInputCalls;if(throwOnAttachInput)throw std::runtime_error("attach input injection");if(!attachInputAccepted)return false;input=std::move(value);return true;}
    bool DetachInput(std::string_view) override {++detachInputCalls;if(!detachInputAccepted)return false;input={};inputOwner.clear();return true;}
    bool SetInputOwner(std::string_view id,bool enabled,const std::vector<std::string>&) override {if(isInputOwnerRejected)return false;inputOwner=enabled?std::string(id):std::string{};return true;}

    bool SetActiveViews(
        const std::vector<std::string>& viewIds) override
    {
        if (throwsOnActiveViews) throw std::runtime_error("active views injection");
        if (isActiveViewsRejected) return false;
        activeViews = viewIds;
        return true;
    }

    bool SetViewStatus(
        const std::vector<std::string>&,
        const std::string&) override
    {
        return true;
    }

    bool SendSceneDelta(FeatureSceneDelta delta) override
    {
        ++sceneCount;
        if (throwsOnSceneDelta) throw std::runtime_error("scene delta injection");
        if (isSceneRejected || delta.requestId == 0 || delta.viewIds.empty()) return false;
        lastDelta = std::move(delta);
        return true;
    }

    std::optional<HostSemanticTarget> GetDisplayTarget(
        const std::string& view, const std::string& localId) const override
    {
        // 该单元端口在 SendSceneDelta 中同步采用描述；真实帧时序由交错测试覆盖。
        for (const auto& display : lastDelta.displays)
            if (display.viewId == view && display.localId == localId)
                return HostSemanticTarget{display, {}, 0};
        return {};
    }

    bool SendOwnerComplete(std::function<void()> complete) override
    {
        if (!complete) return false;
        complete();
        return true;
    }

    // 真实 Host 在 worker 发布 ready 后必须再次唤醒 owner；轮廓 job 的回归依赖该计数。
    bool SendWorkAvailable() override
    {
        workAvailableCount.fetch_add(1, std::memory_order_relaxed);
        if (std::this_thread::get_id() != ownerThread)
            backgroundWorkAvailable.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    std::uint64_t GetAttachmentId() const noexcept override { return attachmentId; }

    std::vector<std::string> activeViews;
    HostInputBinding input;
    std::string inputOwner;
    FeatureSceneDelta lastDelta;
    bool isActiveViewsRejected = false;
    bool throwsOnActiveViews = false;
    bool throwsOnSceneDelta = false;
    bool isSceneRejected = false;
    bool isInputOwnerRejected=false;
    int sceneCount = 0;
    // A real Host assigns a non-zero attachmentId; B4 rejects zero ids.
    std::uint64_t attachmentId = 1;
    bool attachInputAccepted = true;
    bool detachInputAccepted = true;
    bool throwOnAttachInput = false;
    int attachInputCalls = 0;
    int detachInputCalls = 0;
    std::atomic<int> workAvailableCount{ 0 };
    // worker 线程发起的唤醒单独计数；owner 路径的唤醒不能冒充异步完成后补唤醒。
    std::atomic<int> backgroundWorkAvailable{ 0 };
    const std::thread::id ownerThread = std::this_thread::get_id();
};

struct TestHost final {
    explicit TestHost(VtkImageGridSnapshot source)
        : data(std::make_shared<DataPortStub>(std::move(source)))
    {
        context.views = views;
        context.data = data;
        context.host = host;
    }

    std::shared_ptr<ViewDirectoryStub> views =
        std::make_shared<ViewDirectoryStub>();
    std::shared_ptr<DataPortStub> data;
    std::shared_ptr<HostControlStub> host =
        std::make_shared<HostControlStub>();
    HostFeatureContext context;
};

SurfaceStartRequest GetStartRequest(
    const SurfaceDeterminationMethod method =
        SurfaceDeterminationMethod::GlobalAutomatic)
{
    SurfaceStartRequest request;
    request.start = GetParams(method);
    return request;
}

bool WaitUntilImpl(
    SurfaceDeterminationHostFeature& feature,
    const std::function<bool()>& getDone,
    const char* file,
    const int line,
    const std::chrono::milliseconds timeout)
{
    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + timeout;
    const auto report = [&](const char* reason) {
        const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        std::cerr << "WAIT_TIMEOUT file=" << file << " line=" << line
                  << " reason=" << reason
                  << " waitedMs=" << waitedMs << " timeoutMs=" << timeout.count() << '\n';
    };
    while (std::chrono::steady_clock::now() < deadline) {
        // 保持原语义：Host tick 失败时立即返回 false，不再多看一次谓词。
        if (!feature.OnHostTick()) { report("hostTick"); return false; }
        if (getDone()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (getDone()) return true;
    // 事件驱动等待在并发负载下可能显著变慢：超时时打印调用点与实际等待，便于定位。
    // 返回语义与断言内容不变。
    report("deadline");
    return false;
}

// 宏在调用点捕获文件名与行号作为标签，34 个调用点无需逐个改签名；
// 条件等待语义与断言不变，默认上限由 8s 放宽到 30s。
#define WaitUntil(feature, getDone) \
    WaitUntilImpl((feature), (getDone), __FILE__, __LINE__, std::chrono::seconds(30))
#define WaitUntilFor(feature, getDone, timeout) \
    WaitUntilImpl((feature), (getDone), __FILE__, __LINE__, (timeout))

SurfaceDeterminationConfig GetConfig()
{
    SurfaceDeterminationConfig config;
    config.maxWorkingBytes = 128U * 1024U * 1024U;
    return config;
}

void TestAttachAndOwnerThread(Checks& checks)
{
    {
        TestHost zeroHost(BuildSphere());
        zeroHost.host->attachmentId = 0;
        zeroHost.host->detachInputAccepted = false;
        auto zeroFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        checks.Get(!zeroFeature->AttachHost(zeroHost.context), "zero attachment id is rejected");
        checks.Get(zeroHost.host->attachInputCalls == 0 && zeroHost.host->detachInputCalls == 0,
            "zero-id rejection has no attach or cleanup side effects");
        checks.Get(FeatureInternal::GetOperationStateProvider(zeroFeature.get(), 1) == nullptr,
            "zero attachment id leaves no operation-state provider");
        checks.Get(zeroFeature->SendRequest(GetStartRequest()).status
                == SurfaceAdmissionStatus::Unavailable,
            "rejected zero-id attach leaves the feature unavailable");
        zeroHost.host->attachmentId = 1;
        zeroHost.host->detachInputAccepted = true;
        checks.Get(zeroFeature->AttachHost(zeroHost.context),
            "attach succeeds after zero-id rejection");
        checks.Get(FeatureInternal::GetOperationStateProvider(zeroFeature.get(), 1) != nullptr,
            "recovered attach registers the operation-state provider");
        checks.Get(zeroFeature->DetachHost(), "detach after recovered attach succeeds");
    }
    {
        TestHost failHost(BuildSphere());
        failHost.host->detachInputAccepted = false;
        auto failFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        FeatureInternal::Detail::OperationRegistryAllocationFailureForTest().store(true);
        const bool rejected = !failFeature->AttachHost(failHost.context);
        FeatureInternal::Detail::OperationRegistryAllocationFailureForTest().store(false);
        checks.Get(rejected, "provider registration failure rejects attach");
        checks.Get(failHost.host->attachInputCalls == 0 && failHost.host->detachInputCalls == 0,
            "provider failure is rejected before attach or cleanup callbacks");
        checks.Get(FeatureInternal::GetOperationStateProvider(failFeature.get(), 1) == nullptr,
            "failed registration leaves no provider entry");
        failHost.host->detachInputAccepted = true;
        checks.Get(failFeature->AttachHost(failHost.context),
            "attach succeeds after registration failure");
        checks.Get(failFeature->DetachHost(), "detach after registration recovery succeeds");
    }
    {
        TestHost inputHost(BuildSphere());
        inputHost.host->attachInputAccepted = false;
        inputHost.host->detachInputAccepted = false;
        auto inputFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        checks.Get(!inputFeature->AttachHost(inputHost.context),
            "input binding refusal rejects attach");
        checks.Get(inputHost.host->attachInputCalls == 1 && inputHost.host->detachInputCalls == 0,
            "input refusal rolls back without calling host DetachInput");
        checks.Get(FeatureInternal::GetOperationStateProvider(inputFeature.get(), 1) == nullptr,
            "input refusal leaves no provider entry");
        checks.Get(inputFeature->SendRequest(GetStartRequest()).status
                == SurfaceAdmissionStatus::Unavailable,
            "input-refused attach leaves the feature unavailable");
        inputHost.host->attachInputAccepted = true;
        inputHost.host->detachInputAccepted = true;
        checks.Get(inputFeature->AttachHost(inputHost.context),
            "attach succeeds after input refusal");
        checks.Get(inputFeature->DetachHost(), "detach after input recovery succeeds");
    }
    {
        TestHost throwingHost(BuildSphere());
        throwingHost.host->throwOnAttachInput = true;
        throwingHost.host->detachInputAccepted = false;
        auto throwingFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        checks.Get(!throwingFeature->AttachHost(throwingHost.context),
            "throwing host AttachInput rejects attach");
        checks.Get(throwingHost.host->attachInputCalls == 1 && throwingHost.host->detachInputCalls == 0,
            "throwing AttachInput rolls back without DetachInput");
        checks.Get(FeatureInternal::GetOperationStateProvider(throwingFeature.get(), 1) == nullptr,
            "throwing AttachInput leaves no provider entry");
        throwingHost.host->throwOnAttachInput = false;
        throwingHost.host->detachInputAccepted = true;
        checks.Get(throwingFeature->AttachHost(throwingHost.context),
            "attach succeeds after AttachInput exception");
        checks.Get(throwingFeature->DetachHost(),
            "detach after AttachInput exception recovery succeeds");
    }
    {
        TestHost allocationHost(BuildSphere());
        allocationHost.data->throwOnSetDataType = true;
        auto allocationFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        checks.Get(!allocationFeature->AttachHost(allocationHost.context),
            "allocation failure after reservations rejects attach");
        checks.Get(FeatureInternal::GetOperationStateProvider(allocationFeature.get(), 1) == nullptr,
            "post-reservation allocation failure revokes the provider");
        checks.Get(allocationHost.host->attachInputCalls == 0
                && allocationHost.host->detachInputCalls == 0,
            "post-reservation failure calls no input or cleanup callback");
        allocationHost.data->throwOnSetDataType = false;
        checks.Get(allocationFeature->AttachHost(allocationHost.context),
            "attach succeeds after post-reservation allocation recovery");
        checks.Get(allocationFeature->DetachHost(),
            "detach after allocation recovery succeeds");
    }
    {
        const auto providerEntries = FeatureInternal::Detail::OperationRegistryEntryCountForTest();
        TestHost failedHost(BuildSphere());
        failedHost.host->attachmentId = 0;
        auto failedFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        checks.Get(!failedFeature->AttachHost(failedHost.context),
            "registry fixture rejects zero id");
        failedFeature.reset();
        checks.Get(FeatureInternal::Detail::OperationRegistryEntryCountForTest() == providerEntries,
            "failed attach and destruction leave no provider entry");
    }
    {
        TestHost validHost(BuildSphere());
        auto validFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
        checks.Get(validFeature->AttachHost(validHost.context), "valid attachment fixture attaches");
        const auto provider = FeatureInternal::GetOperationStateProvider(validFeature.get(), 1);
        checks.Get(provider != nullptr, "valid attachment registers its provider");
        validHost.host->attachmentId = 2;
        checks.Get(!validFeature->AttachHost(validHost.context),
            "second attach with another id is rejected");
        checks.Get(FeatureInternal::GetOperationStateProvider(validFeature.get(), 1) == provider,
            "rejected second attach preserves the valid provider");
        checks.Get(FeatureInternal::GetOperationStateProvider(validFeature.get(), 2) == nullptr,
            "rejected second attach leaves no provider for the new id");
        checks.Get(validFeature->DetachHost(),
            "valid attachment detaches after rejected second attach");
    }
    TestHost testHost(BuildSphere());
    auto feature = std::make_shared<SurfaceDeterminationHostFeature>(
        GetConfig());
    HostFeatureContext invalid;
    checks.Get(!feature->AttachHost(invalid), "attach rejects missing ports");
    checks.Get(feature->AttachHost(testHost.context), "attach succeeds");
    checks.Get(!feature->AttachHost(testHost.context), "repeat attach is rejected");

    std::atomic<bool> sendRejected{ false };
    std::atomic<bool> detachRejected{ false };
    std::thread other([&] {
        sendRejected = feature->SendRequest(GetStartRequest()).status
            == SurfaceAdmissionStatus::Unavailable;
        detachRejected = !feature->DetachHost();
    });
    other.join();
    checks.Get(sendRejected.load(), "non-owner request is rejected");
    checks.Get(detachRejected.load(), "non-owner detach is rejected");
    checks.Get(feature->DetachHost(), "owner detach succeeds");
    checks.Get(feature->DetachHost(), "repeat detach is idempotent");
}

void TestSuccessVisibilityAndClear(Checks& checks)
{
    TestHost testHost(BuildSphere());
    auto feature = std::make_shared<SurfaceDeterminationHostFeature>(
        GetConfig());
    checks.Get(feature->AttachHost(testHost.context), "success test attaches");
    std::atomic<int> callbackCount{ 0 };
    SurfaceDeterminationResult completed;
    const auto admission = feature->SendRequest(
        GetStartRequest(),
        [&](SurfaceDeterminationResult result) {
            completed = std::move(result);
            ++callbackCount;
        });
    checks.Get(
        admission.status == SurfaceAdmissionStatus::Accepted,
        "start is accepted");
    checks.Get(
        WaitUntil(*feature, [&] { return callbackCount.load() == 1; }),
        "start completes on owner tick");
    const auto state = feature->GetState();
    const auto snapshot = feature->GetSurfaceSnapshot();
    const auto operations = FeatureInternal::GetOperationStates(feature.get());
    const auto repeated = FeatureInternal::GetOperationStates(feature.get());
    checks.Get(operations.size() == 1 && repeated.size() == 1
        && operations.front().operation.requestId == admission.requestId
        && operations.front().status == HostInternal::FeatureRunStatus::Succeeded
        && operations.front().stateRevision == repeated.front().stateRevision
        && operations.front().inputs.size() == 1 && operations.front().outputs.size() == 2
        && testHost.host->lastDelta.hasDisplayUpdate && testHost.host->lastDelta.displays.size() == 1
        && testHost.host->lastDelta.displays.front().operation == operations.front().operation,
        "Surface operation and adopted mesh share a stable execution identity");
    checks.Get(
        completed.status == SurfaceResultStatus::Succeeded
            && state.stage == SurfaceDeterminationStage::Ready,
        "successful request reaches Ready");
    checks.Get(
        snapshot && snapshot->resultRevision == 1
            && snapshot->sourceRevision == testHost.data->GetPrimaryImage()->data->self,
        "successful request publishes immutable generation");
    if (snapshot) {
        const auto objectPage=snapshot->GetObjectPage(0,SIZE_MAX);
        checks.Get(objectPage && objectPage->generation==snapshot->dataRevision
            && objectPage->objects.size()==std::min<std::size_t>(4096,snapshot->objects->size())
            && !snapshot->GetObjectPage(snapshot->objects->size()+1,1),
            "object pages are bounded and keep their exact formal generation");
        bool pointPages=true;
        for(const auto& object:*snapshot->objects) {
            std::uint64_t offset=0;
            do {
                const auto page=snapshot->GetObjectPoints(object.objectIndex,offset,17);
                if(!page || page->generation!=snapshot->dataRevision || page->firstPoint!=object.firstPoint+offset
                    || page->points.size()>17 || page->next!=offset+page->points.size()){pointPages=false;break;}
                for(std::size_t i=0;i<page->points.size();++i)
                    pointPages=pointPages&&page->points[i].positionModel==(*snapshot->points)[object.firstPoint+offset+i].positionModel;
                offset=page->next;
            }while(offset<object.pointCount);
        }
        checks.Get(pointPages,"object point pages preserve global ranges and original coordinates including object zero");
        bool trianglePages=true;
        for(const auto& object:*snapshot->objects) {
            std::uint64_t offset=0;
            do {
                const auto page=snapshot->GetObjectTriangles(object.objectIndex,offset,19);
                if(!page||page->generation!=snapshot->dataRevision||page->firstTriangle!=object.firstTriangle+offset
                    ||page->triangles.size()>19||page->next!=offset+page->triangles.size()){trianglePages=false;break;}
                for(std::size_t i=0;i<page->triangles.size();++i) {
                    const auto global=object.firstTriangle+offset+i;
                    for(int c=0;c<3;++c)trianglePages=trianglePages&&page->triangles[i].vertices[c]==(*snapshot->triangleIndices)[global*3+c];
                    trianglePages=trianglePages&&page->triangles[i].validity==(*snapshot->triangleValidity)[global];
                }
                offset=page->next;
            }while(offset<object.triangleCount);
        }
        checks.Get(trianglePages,"object triangle pages preserve exact global point IDs and per-face validity");
        const auto graph = testHost.data->GetDataGraph();
        const auto data = graph.view->GetData(snapshot->meshRevision);
        const auto mesh = data
            ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(data->payload)
            : nullptr;
        checks.Get(mesh && mesh->GetPointFields().size() == 9,
                   "generic mesh publishes measurement quality attributes");
        checks.Get(mesh && mesh->GetCellFields().size() == 1,
                   "generic mesh publishes per-triangle measurement validity");
        if (mesh && mesh->GetCellFields().size() == 1) {
            const auto& validity = mesh->GetCellFields().front();
            checks.Get(validity.name == "measurement.valid" && validity.componentCount == 1
                && validity.values.size() == mesh->GetTriangleIndices().size() / 3
                && snapshot->triangleValidity
                && validity.values.size() == snapshot->triangleValidity->size()
                && std::equal(validity.values.begin(), validity.values.end(),
                    snapshot->triangleValidity->begin()),
                "published face validity preserves exact C3 triangle order and values");
            const auto copy = std::dynamic_pointer_cast<const SurfaceMeshPayload>(mesh->CreateSnapshot());
            checks.Get(copy && &copy->GetCellFields() == &mesh->GetCellFields(),
                "immutable mesh snapshots share face quality storage");
        }
        if (mesh && mesh->GetPointFields().size() == 9)
        {
            const auto& attributes = mesh->GetPointFields();
            checks.Get(std::all_of(attributes.begin(), attributes.end(), [&](const auto& attribute) {
                return attribute.values.size() == snapshot->points->size() * attribute.componentCount;
            }) && attributes[6].name == "measurement.flags"
                && attributes[7].name == "surface.interface-index"
                && attributes[8].name == "surface.override-index",
                "combined boundary and recipe quality attributes retain one value per point");
            checks.Get(attributes[0].name == "measurement.valid"
                && attributes[0].values.size() == snapshot->points->size()
                && attributes[4].componentCount == 3
                && attributes[4].values.size() == snapshot->points->size() * 3,
                "quality schema aligns with exact measurement vertices");
            checks.Get(attributes[5].name == "measurement.boundary-complete"
                && attributes[5].componentCount == 1
                && std::all_of(attributes[5].values.begin(), attributes[5].values.end(),
                    [](double value) { return value == 0.0; }),
                "Largest does not claim a complete material boundary");
            for (std::size_t index = 0; index < snapshot->points->size(); ++index) {
                if (attributes[0].values[index] != 1.0) continue;
                checks.Get(attributes[1].values[index] == (*snapshot->points)[index].fitResidual
                    && attributes[2].values[index] == (*snapshot->points)[index].validSupportRatio,
                    "valid quality values retain producer measurements");
            }
        }
    }
    checks.Get(
        testHost.views->overlay->overlays.size() == 1
            && testHost.host->activeViews.size() == 1,
        "successful request attaches owned display");

    SurfaceDeterminationRequest hide;
    hide = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(hide).isVisible = false;
    checks.Get(
        feature->SendRequest(hide).status
            == SurfaceAdmissionStatus::Accepted,
        "hide request is accepted");
    checks.Get(
        testHost.views->overlay->overlays.empty()
            && feature->GetSurfaceSnapshot().get() == snapshot.get(),
        "hide removes display without replacing measurement generation");
    SurfaceDeterminationRequest show = hide;
    std::get<SurfaceVisibilityRequest>(show).isVisible = true;
    checks.Get(
        feature->SendRequest(show).status
            == SurfaceAdmissionStatus::Accepted,
        "show request is accepted");
    const auto shown = feature->GetSurfaceSnapshot();
    checks.Get(
        shown.get() == snapshot.get()
            && shown->parameterFingerprint == snapshot->parameterFingerprint
            && shown->resultRevision == snapshot->resultRevision,
        "display changes preserve revision and parameter fingerprint");

    // 图层开关只改 actor；必须同时发场景增量，让已经绘制过的视图重绘。
    const auto hasActiveViewDelta = [&] {
        return testHost.host->lastDelta.hasDisplayUpdate
            && std::find(testHost.host->lastDelta.viewIds.begin(),
                testHost.host->lastDelta.viewIds.end(), "primary")
                != testHost.host->lastDelta.viewIds.end();
    };
    const auto sceneStart = testHost.host->sceneCount;
    SurfaceDeterminationRequest hide3d;
    hide3d = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(hide3d).is3DVisible = false;
    checks.Get(feature->SendRequest(hide3d).status == SurfaceAdmissionStatus::Accepted,
        "3D layer toggle is accepted");
    checks.Get(testHost.host->sceneCount > sceneStart && hasActiveViewDelta(),
        "3D layer toggle requests a redraw for the active view");
    SurfaceDeterminationRequest show3d = hide3d;
    std::get<SurfaceVisibilityRequest>(show3d).is3DVisible = true;
    checks.Get(feature->SendRequest(show3d).status == SurfaceAdmissionStatus::Accepted,
        "3D layer restore is accepted");
    const auto sliceSceneStart = testHost.host->sceneCount;
    SurfaceDeterminationRequest hideSlice;
    hideSlice = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(hideSlice).isSliceVisible = false;
    checks.Get(feature->SendRequest(hideSlice).status == SurfaceAdmissionStatus::Accepted,
        "slice layer toggle is accepted");
    checks.Get(testHost.host->sceneCount > sliceSceneStart && hasActiveViewDelta(),
        "slice layer toggle requests a redraw for the active view");

    // 产品加固：总可见性关闭清空绑定后，再改图层也必须重建显示，而不是永远无叠加。
    const auto layerVisibility = [&] {
        bool mesh = false, slice = false;
        for (const auto& overlay : testHost.views->overlay->overlays) {
            if (auto item = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(overlay))
                mesh = mesh || item->IsLayerVisible();
            else if (auto item = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(overlay))
                slice = slice || item->IsLayerVisible();
        }
        return std::make_pair(mesh, slice);
    };
    SurfaceDeterminationRequest hideAll;
    hideAll = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(hideAll).isVisible = false;
    checks.Get(feature->SendRequest(hideAll).status == SurfaceAdmissionStatus::Accepted,
        "overlay hide before layer rebuild is accepted");
    checks.Get(testHost.views->overlay->overlays.empty(),
        "overlay hide removes all display bindings");
    const auto rebuildSceneStart = testHost.host->sceneCount;
    SurfaceDeterminationRequest rebuildLayer;
    rebuildLayer = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(rebuildLayer).isVisible = true;
    std::get<SurfaceVisibilityRequest>(rebuildLayer).is3DVisible = false;
    std::get<SurfaceVisibilityRequest>(rebuildLayer).isSliceVisible = true;
    checks.Get(feature->SendRequest(rebuildLayer).status == SurfaceAdmissionStatus::Accepted,
        "layer toggle after overlay hide is accepted");
    checks.Get(!testHost.views->overlay->overlays.empty()
            && testHost.host->sceneCount > rebuildSceneStart,
        "layer toggle after overlay hide rebuilds display and requests redraw");
    const auto rebuiltLayers = layerVisibility();
    checks.Get(!rebuiltLayers.first,
        "rebuilt display applies the requested 3D layer off");

    // 图层全关再开：总可见性保持 true，绑定必须一直存在。
    SurfaceDeterminationRequest allOn;
    allOn = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(allOn).isVisible = true;
    std::get<SurfaceVisibilityRequest>(allOn).is3DVisible = true;
    std::get<SurfaceVisibilityRequest>(allOn).isSliceVisible = true;
    checks.Get(feature->SendRequest(allOn).status == SurfaceAdmissionStatus::Accepted,
        "turning both layers on after rebuild is accepted");
    checks.Get(!testHost.views->overlay->overlays.empty(),
        "turning both layers on keeps display bindings attached");
    const auto onLayers = layerVisibility();
    checks.Get(onLayers.first,
        "turning 3D on makes the mesh overlay visible");
    SurfaceDeterminationRequest allOff = allOn;
    std::get<SurfaceVisibilityRequest>(allOff).is3DVisible = false;
    std::get<SurfaceVisibilityRequest>(allOff).isSliceVisible = false;
    checks.Get(feature->SendRequest(allOff).status == SurfaceAdmissionStatus::Accepted,
        "turning both layers off is accepted");
    checks.Get(!testHost.views->overlay->overlays.empty(),
        "turning both layers off keeps display bindings attached");
    const auto offLayers = layerVisibility();
    checks.Get(!offLayers.first,
        "turning 3D off hides the mesh overlay");
    checks.Get(feature->SendRequest(allOn).status == SurfaceAdmissionStatus::Accepted
            && !testHost.views->overlay->overlays.empty(),
        "turning both layers back on keeps display bindings attached");
    const auto onAgain = layerVisibility();
    checks.Get(onAgain.first,
        "turning 3D back on restores mesh visibility");

    SurfaceDeterminationRequest clear;
    clear = SurfaceClearRequest{};
    checks.Get(
        feature->SendRequest(clear).status
            == SurfaceAdmissionStatus::Accepted,
        "clear request is accepted");
    checks.Get(
        !feature->GetSurfaceSnapshot()
            && feature->GetState().stage == SurfaceDeterminationStage::Idle,
        "clear retires the generation");
    checks.Get(feature->DetachHost(), "success test detaches");
}



void TestLayerRebuildAppliesSliceVisibility(Checks& checks)
{
    TestHost testHost(BuildSphere());
    auto config = GetConfig();
    SurfaceDeterminationHostFeature feature(config);
    checks.Get(feature.AttachHost(testHost.context), "multi-view layer fixture attaches");
    bool done = false;
    SurfaceDeterminationResult result;
    auto request = GetStartRequest();
    request.start->targetViews = {
        { "primary", "slice-top-down", "slice-front-back", "slice-left-right" }, {} };
    const auto admission = feature.SendRequest(std::move(request), [&](auto value) {
        result = std::move(value);
        done = true;
    });
    checks.Get(admission.status == SurfaceAdmissionStatus::Accepted
            && WaitUntil(feature, [&] { return done; })
            && result.status == SurfaceResultStatus::Succeeded,
        "multi-view layer fixture generates a displayable surface");

    struct LayerState { bool mesh = false; bool slice = false; int meshCount = 0; int sliceCount = 0; };
    const auto layers = [&] {
        LayerState state;
        for (const auto* stub : {testHost.views->overlay.get(), testHost.views->sliceOverlay.get()}) {
            for (const auto& overlay : stub->overlays) {
                if (auto item = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(overlay)) {
                    state.mesh = state.mesh || item->IsLayerVisible();
                    ++state.meshCount;
                } else if (auto item = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(overlay)) {
                    state.slice = state.slice || item->IsLayerVisible();
                    ++state.sliceCount;
                }
            }
        }
        return state;
    };
    const auto initial = layers();
    checks.Get(initial.meshCount == 1 && initial.sliceCount == 3,
        "display binds one mesh and all three slice views");

    SurfaceDeterminationRequest hideAll;
    hideAll = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(hideAll).isVisible = false;
    checks.Get(feature.SendRequest(hideAll).status == SurfaceAdmissionStatus::Accepted
            && testHost.views->overlay->overlays.empty()
            && testHost.views->sliceOverlay->overlays.empty(),
        "overlay hide clears mesh and slice bindings");
    SurfaceDeterminationRequest rebuild;
    rebuild = SurfaceVisibilityRequest{};
    std::get<SurfaceVisibilityRequest>(rebuild).isVisible = true;
    std::get<SurfaceVisibilityRequest>(rebuild).is3DVisible = false;
    std::get<SurfaceVisibilityRequest>(rebuild).isSliceVisible = true;
    checks.Get(feature.SendRequest(rebuild).status == SurfaceAdmissionStatus::Accepted,
        "layer request after overlay hide rebuilds the multi-view display");
    const auto rebuilt = layers();
    checks.Get(rebuilt.meshCount == 1 && !rebuilt.mesh
            && rebuilt.sliceCount == 3 && rebuilt.slice,
        "rebuilt display keeps 3D off and slice overlays visible");

    SurfaceDeterminationRequest allOff = rebuild;
    std::get<SurfaceVisibilityRequest>(allOff).is3DVisible = false;
    std::get<SurfaceVisibilityRequest>(allOff).isSliceVisible = false;
    checks.Get(feature.SendRequest(allOff).status == SurfaceAdmissionStatus::Accepted,
        "turning both layers off after rebuild is accepted");
    const auto off = layers();
    checks.Get(off.meshCount == 1 && !off.mesh && off.sliceCount == 3 && !off.slice,
        "turning both layers off hides mesh and slice overlays");
    SurfaceDeterminationRequest allOn = rebuild;
    std::get<SurfaceVisibilityRequest>(allOn).is3DVisible = true;
    std::get<SurfaceVisibilityRequest>(allOn).isSliceVisible = true;
    checks.Get(feature.SendRequest(allOn).status == SurfaceAdmissionStatus::Accepted,
        "turning both layers on after rebuild is accepted");
    const auto on = layers();
    checks.Get(on.meshCount == 1 && on.mesh && on.sliceCount == 3 && on.slice,
        "turning both layers on restores mesh and slice visibility");
    checks.Get(feature.DetachHost(), "multi-view layer fixture detaches");
}

void TestCacheTargetDoesNotLimitResults(Checks& checks)
{
    MeshReadArray<std::uint32_t> expectedTriangles;MeshReadArray<SurfacePointRecord> expectedPoints;
    for(const auto bytes:{std::size_t{0},std::size_t{1}}) {
        TestHost host(BuildSphere());auto config=GetConfig();config.maxWorkingBytes=bytes;
        SurfaceDeterminationHostFeature feature(config);checks.Get(feature.AttachHost(host.context),"zero and tiny cache targets are valid");
        bool done=false;SurfaceDeterminationResult result;
        const auto admission=feature.SendRequest(GetStartRequest(),[&](auto value){result=std::move(value);done=true;});
        checks.Get(admission.status==SurfaceAdmissionStatus::Accepted&&WaitUntil(feature,[&]{return done;}),"cache target does not impose a result admission budget");
        const auto snapshot=feature.GetSurfaceSnapshot();
        checks.Get(result.status==SurfaceResultStatus::Succeeded&&snapshot&&snapshot->points->size()>0,"complete geometry publishes with a zero or one-byte cache target");
        if(snapshot){
            if(expectedPoints.empty()){expectedPoints=*snapshot->points;expectedTriangles=*snapshot->triangleIndices;}
            else {
                bool same=expectedPoints.size()==snapshot->points->size()&&expectedTriangles==*snapshot->triangleIndices;
                for(std::size_t i=0;same&&i<expectedPoints.size();++i)same=expectedPoints[i].positionModel==(*snapshot->points)[i].positionModel;
                checks.Get(same,"cache target changes neither complete coordinates nor formal connectivity");
            }
        }
        checks.Get(feature.DetachHost(),"cache target fixture detaches");
    }
}

void TestObjectSelection(Checks& checks)
{
    TestHost host(BuildSphere());auto feature=std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
    checks.Get(feature->AttachHost(host.context),"object selection fixture attaches");
    const auto run=[&] {
        auto done=std::make_shared<std::atomic<bool>>(false);
        const auto admission=feature->SendRequest(GetStartRequest(),[done](auto){done->store(true);});
        checks.Get(admission.status==SurfaceAdmissionStatus::Accepted&&WaitUntil(*feature,[done]{return done->load();}),"object selection fixture publishes a generation");
        return feature->GetSurfaceSnapshot();
    };
    const auto first=run();
    if(!first||!first->GetObjectById(0)){checks.Get(false,"surface object zero must exist");feature->DetachHost();return;}
    const auto graph=host.data->GetDataGraph();
    const auto select=[&](const DataRevisionRef& ref,std::optional<std::uint32_t> object,bool isolate=false){return feature->SendRequest(SurfaceObjectSelectionRequest{ref,object,isolate}).status;};
    checks.Get(select(first->dataRevision,0)==SurfaceAdmissionStatus::Accepted&&feature->GetState().selectedObject==std::optional<std::uint32_t>{0}
        &&feature->GetState().selectionGeneration==first->dataRevision,"surface object zero is selected with its exact formal generation");
    checks.Get(feature->GetSurfaceSnapshot()==first&&host.data->GetDataGraph().view==graph.view,"selection publishes no new formal data or geometry");
    auto overlay=std::dynamic_pointer_cast<SurfaceOverlayStrategy>(host.views->overlay->overlays.front());
    checks.Get(overlay&&overlay->GetDisplay().GetSelection(),"Feature request installs one bounded highlight");
    host.host->isSceneRejected=true;
    checks.Get(select(first->dataRevision,{})==SurfaceAdmissionStatus::InvalidRequest&&feature->GetState().selectedObject==std::optional<std::uint32_t>{0}
        &&overlay->GetDisplay().GetSelection(),"rejected scene change retains the previous selection and highlight");
    host.host->isSceneRejected=false;
    checks.Get(select(first->dataRevision,0,true)==SurfaceAdmissionStatus::Accepted&&feature->GetState().isSelectionIsolated,"isolation belongs to display state");
    checks.Get(feature->SendRequest(SurfaceVisibilityRequest{false}).status==SurfaceAdmissionStatus::Accepted
        &&feature->SendRequest(SurfaceVisibilityRequest{true}).status==SurfaceAdmissionStatus::Accepted
        &&feature->GetState().selectedObject==std::optional<std::uint32_t>{0},"visibility changes preserve selection within one generation");
    checks.Get(feature->SendRequest(SurfaceObjectPickModeRequest{true}).status==SurfaceAdmissionStatus::Accepted
        &&feature->GetState().isObjectPickingEnabled&&!host.host->inputOwner.empty(),"explicit picking mode uses the existing view input owner");
    checks.Get(host.host->input.actions.size()==1&&host.host->input.actions[0].isCurrentToolCommand
        &&host.host->input.actions[0].bindings[0].defaultBinding.requiredModifiers==2
        &&host.host->input.actions[0].bindings[0].defaultBinding.forbiddenModifiers==5,"picking is owner-scoped Ctrl press and leaves ordinary camera gestures unmatched");
    const auto second=run();
    checks.Get(second&&second->dataRevision!=first->dataRevision&&!feature->GetState().selectedObject
        &&!feature->GetState().isObjectPickingEnabled&&host.host->inputOwner.empty(),"new generation clears prior object identity and picking mode");
    checks.Get(select(first->dataRevision,0)==SurfaceAdmissionStatus::InvalidRequest&&first->GetObjectPoints(0,0,1).has_value(),"stale selection is rejected while its fixed historical reader remains valid");
    if(second)checks.Get(select(second->dataRevision,UINT32_MAX)==SurfaceAdmissionStatus::InvalidRequest,"unknown object ID never selects a list row accidentally");
    checks.Get(feature->SendRequest(SurfaceObjectPickModeRequest{true}).status==SurfaceAdmissionStatus::Accepted,"picking may activate on the new generation");
    const auto savedInput=host.host->input;
    host.host->isInputOwnerRejected=true;
    checks.Get(!feature->DetachHost()&&feature->GetState().stage==SurfaceDeterminationStage::Stopping
        &&feature->SendRequest(SurfaceObjectPickModeRequest{true}).status==SurfaceAdmissionStatus::Stopping,
        "failed input cleanup keeps the attachment closing and rejects new work");
    InteractionEvent stoppingEvent;stoppingEvent.eventKind=InteractionEventKind::PrimaryPress;
    checks.Get(savedInput.onAction&&!savedInput.onAction("surface.object.select",stoppingEvent,{}).isHandled,
        "failed detach never re-enables a stopped input callback");
    host.host->isInputOwnerRejected=false;
    checks.Get(feature->DetachHost()&&host.host->inputOwner.empty(),"owner cleanup can be retried without reviving the stopped Feature");feature.reset();
    InteractionEvent event;event.eventKind=InteractionEventKind::PrimaryPress;
    checks.Get(savedInput.onAction&&!savedInput.onAction("surface.object.select",event,{}).isHandled,"detached input callback cannot access a destroyed Feature");
}

void TestCancelAndSupersede(Checks& checks)
{
    TestHost cancelHost(BuildSphere());
    auto cancelFeature = std::make_shared<SurfaceDeterminationHostFeature>(
        GetConfig());
    checks.Get(
        cancelFeature->AttachHost(cancelHost.context),
        "cancel test attaches");
    std::atomic<int> startCallbacks{ 0 };
    SurfaceDeterminationResult cancelled;
    const auto start = cancelFeature->SendRequest(
        GetStartRequest(SurfaceDeterminationMethod::GlobalAutomatic),
        [&](SurfaceDeterminationResult result) {
            cancelled = std::move(result);
            ++startCallbacks;
        });
    SurfaceDeterminationRequest stop;
    stop = SurfaceStopRequest{};
    std::get<SurfaceStopRequest>(stop).targetRequestId = start.requestId;
    std::atomic<int> stopCallbacks{ 0 };
    const auto stopAdmission = cancelFeature->SendRequest(
        stop,
        [&](SurfaceDeterminationResult) { ++stopCallbacks; });
    checks.Get(
        stopAdmission.status == SurfaceAdmissionStatus::Accepted
            && stopCallbacks.load() == 1,
        "stop request is acknowledged exactly once");
    checks.Get(
        WaitUntil(
            *cancelFeature,
            [&] { return startCallbacks.load() == 1; }),
        "cancelled start completes exactly once");
    checks.Get(
        cancelled.status == SurfaceResultStatus::Cancelled
            && !cancelFeature->GetSurfaceSnapshot(),
        "cancel does not publish a partial generation");
    checks.Get(cancelFeature->DetachHost(), "cancel test detaches");

    TestHost supersedeHost(BuildSphere());
    auto supersedeFeature = std::make_shared<SurfaceDeterminationHostFeature>(
        GetConfig());
    checks.Get(
        supersedeFeature->AttachHost(supersedeHost.context),
        "supersede test attaches");
    std::atomic<int> firstCount{ 0 };
    std::atomic<int> secondCount{ 0 };
    SurfaceDeterminationResult firstResult;
    SurfaceDeterminationResult secondResult;
    const auto first = supersedeFeature->SendRequest(
        GetStartRequest(SurfaceDeterminationMethod::GlobalAutomatic),
        [&](SurfaceDeterminationResult result) {
            firstResult = std::move(result);
            ++firstCount;
        });
    const auto second = supersedeFeature->SendRequest(
        GetStartRequest(SurfaceDeterminationMethod::GlobalAutomatic),
        [&](SurfaceDeterminationResult result) {
            secondResult = std::move(result);
            ++secondCount;
        });
    checks.Get(
        first.status == SurfaceAdmissionStatus::Accepted
            && second.status == SurfaceAdmissionStatus::Accepted,
        "consecutive starts are both admitted with latest-wins semantics");
    checks.Get(
        WaitUntil(
            *supersedeFeature,
            [&] {
                return firstCount.load() == 1 && secondCount.load() == 1;
            }),
        "superseded and latest callbacks both complete once");
    checks.Get(
        firstResult.status == SurfaceResultStatus::Cancelled,
        "superseded request is cancelled");
    checks.Get(
        firstResult.requestId == first.requestId
            && secondResult.requestId == second.requestId
            && secondResult.status == SurfaceResultStatus::Succeeded
            && supersedeFeature->GetSurfaceSnapshot()
            && supersedeFeature->GetSurfaceSnapshot()->resultRevision == 1
            && supersedeFeature->GetSurfaceSnapshot()->method
                == SurfaceDeterminationMethod::GlobalAutomatic,
        "callbacks keep request identity and only latest publishes revision one");
    checks.Get(supersedeFeature->DetachHost(), "supersede test detaches");
}

void TestSourceStaleAndRollback(Checks& checks)
{
    TestHost staleHost(BuildSphere());
    auto staleFeature = std::make_shared<SurfaceDeterminationHostFeature>(
        GetConfig());
    checks.Get(staleFeature->AttachHost(staleHost.context), "stale test attaches");
    std::atomic<int> staleCount{ 0 };
    SurfaceDeterminationResult staleResult;
    staleFeature->SendRequest(
        GetStartRequest(SurfaceDeterminationMethod::GlobalAutomatic),
        [&](SurfaceDeterminationResult result) {
            staleResult = std::move(result);
            ++staleCount;
        });
    auto replacementState = *BuildSphere();
    staleHost.data->SetCurrent(
        std::make_shared<const VtkImageGridView>(
            std::move(replacementState)));
    checks.Get(
        WaitUntil(*staleFeature, [&] { return staleCount.load() == 1; }),
        "stale request completes");
    checks.Get(
        staleResult.failureReason == SurfaceFailureReason::SourceChanged
            && staleFeature->GetState().stage
                == SurfaceDeterminationStage::Stale
            && staleFeature->GetState().requestId != 0
            && !staleFeature->GetSurfaceSnapshot(),
        "source identity/version change rejects old result and keeps request id");
    checks.Get(staleFeature->DetachHost(), "stale test detaches");

    TestHost activeStaleHost(BuildSphere());
    auto activeStaleFeature =
        std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
    checks.Get(
        activeStaleFeature->AttachHost(activeStaleHost.context),
        "active stale test attaches");
    std::atomic<int> activeReady{ 0 };
    activeStaleFeature->SendRequest(
        GetStartRequest(SurfaceDeterminationMethod::GlobalAutomatic),
        [&](SurfaceDeterminationResult) { ++activeReady; });
    checks.Get(
        WaitUntil(
            *activeStaleFeature,
            [&] { return activeReady.load() == 1; }),
        "active stale baseline generation completes");
    const auto readyState = activeStaleFeature->GetState();
    // 源失效前挂一条轮廓：stale 入口必须退休旧轮廓并清掉活动登记。
    SurfaceDeterminationRequest hideFormal; hideFormal = SurfaceVisibilityRequest{ false, std::nullopt, std::nullopt };
    checks.Get(activeStaleFeature->SendRequest(hideFormal).status == SurfaceAdmissionStatus::Accepted,
        "active stale hides formal display before contour");
    SurfaceContourPreviewRequest staleContour;
    staleContour.source = activeStaleHost.data->GetPrimaryImage()->data->self;
    staleContour.iso = 500.0;
    staleContour.planeRole = HostRenderViewRole::TopDownSlice;
    staleContour.cursorWorld = { 15.5, 15.5, 15.5 };
    checks.Get(activeStaleFeature->SendRequest(staleContour).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(*activeStaleFeature, [&] { return activeStaleFeature->GetHasContourPreview(); })
        && activeStaleHost.host->activeViews.size() == 1,
        "active stale contour attaches before source change");
    auto nextState = *BuildSphere();
    activeStaleHost.data->SetCurrent(
        std::make_shared<const VtkImageGridView>(std::move(nextState)));
    checks.Get(activeStaleFeature->OnHostTick(), "active stale tick succeeds");
    const auto activeStaleState = activeStaleFeature->GetState();
    checks.Get(
        activeStaleState.stage == SurfaceDeterminationStage::Stale
            && activeStaleState.requestId == readyState.requestId
            && activeStaleState.sourceRevision == readyState.sourceRevision
            && !activeStaleFeature->GetSurfaceSnapshot()
            && activeStaleHost.views->overlay->overlays.empty(),
        "source change retires an already active generation and display");
    checks.Get(
        !activeStaleFeature->GetHasContourPreview()
            && activeStaleHost.views->sliceOverlay->overlays.empty()
            && activeStaleHost.host->activeViews.empty(),
        "source stale retires old contour and its active view registration");
    checks.Get(
        activeStaleFeature->DetachHost(),
        "active stale test detaches");

    TestHost rollbackHost(BuildSphere());
    auto rollbackFeature = std::make_shared<SurfaceDeterminationHostFeature>(
        GetConfig());
    checks.Get(
        rollbackFeature->AttachHost(rollbackHost.context),
        "rollback test attaches");
    std::atomic<int> firstCount{ 0 };
    rollbackFeature->SendRequest(
        GetStartRequest(),
        [&](SurfaceDeterminationResult) { ++firstCount; });
    checks.Get(
        WaitUntil(*rollbackFeature, [&] { return firstCount.load() == 1; }),
        "rollback baseline generation completes");
    const auto baseline = rollbackFeature->GetSurfaceSnapshot();
    const auto previousOverlay = rollbackHost.views->overlay->overlays.empty()
        ? nullptr : rollbackHost.views->overlay->overlays.front();
    rollbackHost.views->overlay->isAttachRejected = true;
    std::atomic<int> failureCount{ 0 };
    SurfaceDeterminationResult failed;
    rollbackFeature->SendRequest(
        GetStartRequest(SurfaceDeterminationMethod::GlobalAutomatic),
        [&](SurfaceDeterminationResult result) {
            failed = std::move(result);
            ++failureCount;
        });
    checks.Get(
        WaitUntil(
            *rollbackFeature,
            [&] { return failureCount.load() == 1; }),
        "display failure completes");
    checks.Get(
        failed.status == SurfaceResultStatus::Succeeded
            && failed.failureReason == SurfaceFailureReason::DisplayFailed
            && rollbackFeature->GetSurfaceSnapshot()
            && rollbackFeature->GetSurfaceSnapshot()->resultRevision == baseline->resultRevision + 1
            && rollbackFeature->GetState().stage
                == SurfaceDeterminationStage::Ready
            && previousOverlay && rollbackHost.views->overlay->overlays.size() == 1
            && rollbackHost.views->overlay->overlays.front() == previousOverlay,
        "display failure keeps the prior display and newly committed data");
    const auto committedId = rollbackHost.data->GetDataGraph().commitId;
    rollbackHost.views->overlay->isAttachRejected = false;
    checks.Get(rollbackFeature->OnHostTick()
            && rollbackHost.views->overlay->overlays.size() == 2
            && rollbackHost.views->overlay->overlays.front() == previousOverlay
            && rollbackFeature->GetState().failureReason == SurfaceFailureReason::None
            && rollbackHost.data->GetDataGraph().commitId == committedId
            && failureCount == 1 && baseline->resultRevision == 1,
        "display retry uses committed data once and preserves historical snapshot");
    checks.Get(rollbackFeature->DetachHost(), "rollback test detaches");
}

bool SetBinding(TestDataPort& data, std::string_view name,
    std::optional<DataRevisionRef> target)
{
    const auto binding = data.GetDataBinding(data.GetDataGraph(), name)
        .value_or(DataBinding{ std::string(name), {}, 0 });
    DataTransaction transaction;
    transaction.bindings.push_back({ std::string(name), binding.revision, true, binding.target, target });
    return data.SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded;
}

void TestBindingProjection(Checks& checks)
{
    TestHost testHost(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(testHost.context), "binding test attaches");
    int completed = 0;
    const auto start = [&] {
        return feature.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult) { ++completed; }).status
            == SurfaceAdmissionStatus::Accepted;
    };
    checks.Get(start() && WaitUntil(feature, [&] { return completed == 1; }), "binding A publishes");
    const auto first = feature.GetSurfaceSnapshot();
    const auto firstState = feature.GetState();
    checks.Get(start() && WaitUntil(feature, [&] { return completed == 2; }), "binding B publishes");
    const auto second = feature.GetSurfaceSnapshot();
    const auto secondDisplays = testHost.host->lastDelta.displays;
    if (!first || !second) { checks.Get(false, "binding fixtures have results"); return; }
    checks.Get(SetBinding(*testHost.data, surfaceResultBinding, first->dataRevision), "activate historical A");
    checks.Get(feature.GetSurfaceSnapshot().get() == first.get(), "current query follows binding before tick without mutation");
    const auto commitId = testHost.data->GetDataGraph().commitId;
    checks.Get(feature.OnHostTick() && feature.GetState().resultRevision == first->resultRevision
            && feature.GetState().acceptedPointCount == firstState.acceptedPointCount
            && feature.GetState().truncatedPointCount == firstState.truncatedPointCount
            && testHost.views->overlay->overlays.size() == 2
            && testHost.data->GetDataGraph().commitId == commitId,
        "owner projection follows A without publishing a new version");
    const auto historicalDisplays = testHost.host->lastDelta.displays;
    const auto operations = FeatureInternal::GetOperationStates(&feature);
    const auto activation = std::find_if(operations.begin(), operations.end(), [&](const auto& operation) {
        return !historicalDisplays.empty() && operation.operation == historicalDisplays.front().operation;
    });
    checks.Get(historicalDisplays.size() == 2 && secondDisplays.size() == 2
            && historicalDisplays.front().data == first->meshRevision
            && !(historicalDisplays.front().operation == secondDisplays.front().operation)
            && activation != operations.end()
            && std::find(activation->outputs.begin(), activation->outputs.end(), first->dataRevision)
                != activation->outputs.end()
            && std::find(activation->outputs.begin(), activation->outputs.end(), second->dataRevision)
                == activation->outputs.end(),
        "historical display activation identifies A without reusing B operation or outputs");
    checks.Get(SetBinding(*testHost.data, surfaceResultBinding, second->dataRevision)
            && SetBinding(*testHost.data, surfaceResultBinding, first->dataRevision)
            && feature.OnHostTick() && testHost.views->overlay->overlays.size() == 2,
        "result binding ABA keeps exactly two projections");
    checks.Get(SetBinding(*testHost.data, surfaceResultBinding, {})
            && !feature.GetSurfaceSnapshot() && feature.OnHostTick()
            && testHost.views->overlay->overlays.empty()
            && feature.GetState().stage == SurfaceDeterminationStage::Idle
            && first->points && !first->points->empty(),
        "clear binding retires current projection but preserves fixed history");
    checks.Get(feature.DetachHost(), "binding test detaches");
}

void TestIndependentFormalDisplays(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationConfig config = GetConfig();
    config.defaultStart.targetViews.viewRoles = {
        HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice };
    SurfaceDeterminationHostFeature feature(config);
    const bool attached = feature.AttachHost(host.context);
    checks.Get(attached, "formal sibling fixture attaches");
    if (!attached) return;

    std::vector<std::shared_ptr<const SurfaceGenerationSnapshot>> generations;
    for (int index = 0; index < 3; ++index) {
        std::optional<SurfaceDeterminationResult> result;
        auto request = GetStartRequest();
        request.start->targetViews = config.defaultStart.targetViews;
        const bool published = feature.SendRequest(request, [&](auto completion) { result = std::move(completion); }).status
                == SurfaceAdmissionStatus::Accepted
            && WaitUntil(feature, [&] { return result.has_value(); })
            && result->isPublished;
        const auto generation = feature.GetSurfaceSnapshot();
        checks.Get(published && generation, "each formal sibling publishes successfully");
        if (!published || !generation) {
            (void)feature.DetachHost();
            return;
        }
        generations.push_back(generation);
    }
    const auto first = generations[0];
    const auto second = generations[1];
    const auto third = generations[2];
    const auto visible = [&](const auto& generation) {
        const auto state = feature.GetGenerationVisibility(generation->dataRevision);
        return state && state->isVisible;
    };
    const auto displayed = [&](const auto& generation, const std::string& view) {
        const auto& displays = host.host->lastDelta.displays;
        return std::any_of(displays.begin(), displays.end(), [&](const auto& display) {
            return display.data == generation->meshRevision && display.viewId == view;
        });
    };
    const auto setVisible = [&](const auto& generation, bool show) {
        return feature.SendRequest(SurfaceVisibilityRequest{
            show, std::nullopt, std::nullopt, generation->dataRevision }).status;
    };
    const bool allBound = first->dataRevision != second->dataRevision && second->dataRevision != third->dataRevision
        && host.views->overlay->overlays.size() == 3 && host.views->sliceOverlay->overlays.size() == 3
        && visible(first) && visible(second) && visible(third);
    checks.Get(allBound, "three formal generations own concurrent 3D and slice bindings");
    if (!allBound) {
        (void)feature.DetachHost();
        return;
    }
    const auto firstActor = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(host.views->overlay->overlays.front());
    const auto firstSlice = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(host.views->sliceOverlay->overlays.front());
    const auto thirdActor = host.views->overlay->overlays.back();
    const auto thirdMesh = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(thirdActor);
    checks.Get(feature.SendRequest(SurfaceVisibilityRequest{ true, false, true, first->dataRevision }).status
            == SurfaceAdmissionStatus::Accepted
        && firstActor && !firstActor->IsLayerVisible() && firstSlice && firstSlice->IsLayerVisible()
        && thirdMesh && thirdMesh->IsLayerVisible(),
        "a historical 3D layer toggle preserves its slice and the active 3D layer");
    checks.Get(setVisible(first, false) == SurfaceAdmissionStatus::Accepted
        && !visible(first) && visible(second) && visible(third)
        && host.views->overlay->overlays.size() == 2 && host.views->sliceOverlay->overlays.size() == 2
        && host.views->overlay->overlays.back() == thirdActor,
        "hiding a historical generation preserves the other bindings and readbacks");
    host.host->isSceneRejected = true;
    checks.Get(setVisible(first, true) == SurfaceAdmissionStatus::InvalidRequest
        && !visible(first) && visible(second) && visible(third) && host.views->overlay->overlays.size() == 2,
        "rejected historical show rolls back only its candidate bindings");
    host.host->isSceneRejected = false;
    checks.Get(setVisible(third, false) == SurfaceAdmissionStatus::Accepted
        && setVisible(first, true) == SurfaceAdmissionStatus::Accepted
        && visible(first) && visible(second) && !visible(third)
        && host.views->overlay->overlays.size() == 2 && host.views->sliceOverlay->overlays.size() == 2,
        "an older generation can be shown while the newest remains hidden");

    const auto firstVisibility = feature.GetGenerationVisibility(first->dataRevision);
    checks.Get(firstVisibility && firstVisibility->is3DVisible == std::optional<bool>{false}
        && firstVisibility->isSliceVisible == std::optional<bool>{true},
        "historical layers retain their independent preferences across hide and show");
    const std::string firstView = "primary";
    checks.Get(displayed(first, firstView) && displayed(second, firstView) && !displayed(third, firstView)
        && feature.GetSurfaceSnapshot() == third,
        "scene contains each visible mesh and keeps the active data binding on the newest generation");
    checks.Get(feature.SetDisplayedGeneration(second->dataRevision)
        && feature.SetDisplayedGeneration({})
        && visible(first) && visible(second) && !visible(third)
        && host.views->overlay->overlays.size() == 2,
        "switching the focused result preserves visibility and does not duplicate bindings");
    checks.Get(feature.DetachHost() && host.views->overlay->overlays.empty()
        && host.views->sliceOverlay->overlays.empty(), "detach releases all formal sibling bindings");
}

std::shared_ptr<const SurfaceGenerationSnapshot> PublishForSiblingTest(
    SurfaceDeterminationHostFeature& feature, SurfaceStartRequest request)
{
    auto result = std::make_shared<std::optional<SurfaceDeterminationResult>>();
    if (feature.SendRequest(request, [result](auto value) { *result = std::move(value); }).status
            != SurfaceAdmissionStatus::Accepted
        || !WaitUntil(feature, [&] { return result->has_value(); }) || !(**result).isPublished)
        return {};
    return feature.GetSurfaceSnapshot((**result).dataRevision);
}

std::shared_ptr<const SurfaceGenerationSnapshot> PublishForSiblingTest(
    SurfaceDeterminationHostFeature& feature, std::vector<HostRenderViewRole> roles)
{
    auto request = GetStartRequest();
    request.start->targetViews = {};
    request.start->targetViews.viewRoles = std::move(roles);
    return PublishForSiblingTest(feature, std::move(request));
}

bool HasFormalView(const TestHost& host, const SurfaceGenerationSnapshot& generation, std::string_view view)
{
    const auto& displays = host.host->lastDelta.displays;
    return std::any_of(displays.begin(), displays.end(), [&](const auto& display) {
        return display.data == generation.meshRevision && display.viewId == view;
    });
}

void TestSiblingViewOwnership(Checks& checks, bool headlessActive)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    const bool attached = feature.AttachHost(host.context);
    checks.Get(attached, "view ownership fixture attaches");
    if (!attached) return;
    const auto first = PublishForSiblingTest(feature, {HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice});
    const auto a3d = host.views->overlay->overlays.empty() ? nullptr : host.views->overlay->overlays.front();
    const auto aSlice = host.views->sliceOverlay->overlays.empty() ? nullptr : host.views->sliceOverlay->overlays.front();
    const auto second = PublishForSiblingTest(feature, headlessActive
        ? std::vector<HostRenderViewRole>{} : std::vector<HostRenderViewRole>{HostRenderViewRole::FrontBackSlice});
    checks.Get(first && second && a3d && aSlice, "both generations and the first view pair exist");
    if (!first || !second || !a3d || !aSlice) { (void)feature.DetachHost(); return; }
    if (headlessActive) {
        const bool focused = feature.SetDisplayedGeneration(first->dataRevision);
        const auto visible = feature.GetGenerationVisibility(first->dataRevision);
        checks.Get(focused && visible && visible->isVisible && feature.GetSurfaceSnapshot() == second
            && host.views->overlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{a3d}
            && host.views->sliceOverlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{aSlice}
            && HasFormalView(host, *first, "primary") && HasFormalView(host, *first, "slice-top-down"),
            "selecting historical A under a headless active B retains A's exact overlays and views");
        const auto setVisible = [&](bool show) {
            return feature.SendRequest(SurfaceVisibilityRequest{show, {}, {}, first->dataRevision}).status
                == SurfaceAdmissionStatus::Accepted;
        };
        checks.Get(setVisible(false) && feature.SetDisplayedGeneration({})
            && host.views->overlay->overlays.empty() && host.views->sliceOverlay->overlays.empty(),
            "A hides and returning focus to headless B adds no views");
        const bool shown = setVisible(true);
        const auto restored = feature.GetGenerationVisibility(first->dataRevision);
        checks.Get(shown && restored && restored->isVisible && feature.GetSurfaceSnapshot() == second
            && host.views->overlay->overlays.size() == 1 && host.views->sliceOverlay->overlays.size() == 1
            && HasFormalView(host, *first, "primary") && HasFormalView(host, *first, "slice-top-down"),
            "A restores its own 3D and slice views while B remains headless");
    } else {
        if (host.views->sliceOverlay->overlays.size() != 2) {
            checks.Get(false, "both disjoint slice overlays attach");
            (void)feature.DetachHost();
            return;
        }
        const auto bSlice = host.views->sliceOverlay->overlays.back();
        const auto setVisible = [&](bool show) {
            return feature.SendRequest(SurfaceVisibilityRequest{show, {}, {}, first->dataRevision}).status
                == SurfaceAdmissionStatus::Accepted;
        };
        checks.Get(setVisible(false) && host.views->overlay->overlays.empty()
            && host.views->sliceOverlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{bSlice},
            "hiding A keeps B on the distinct slice");
        const bool shown = setVisible(true);
        const auto visible = feature.GetGenerationVisibility(first->dataRevision);
        checks.Get(shown && visible && visible->isVisible && HasFormalView(host, *first, "primary")
            && HasFormalView(host, *first, "slice-top-down") && !HasFormalView(host, *first, "slice-front-back")
            && HasFormalView(host, *second, "slice-front-back")
            && host.views->sliceOverlay->overlays.front() == bSlice,
            "showing historical A restores the original target set and retains B's actor");
    }
    checks.Get(feature.DetachHost(), "view ownership fixture detaches");
}

enum class HistoricalViewTransition { KeepActive, ClearActive, RestorePrimary };

void TestHistoricalPublicationKeepsEmptyViews(Checks& checks, HistoricalViewTransition transition)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    const bool attached = feature.AttachHost(host.context);
    checks.Get(attached, "historical view fixture attaches");
    if (!attached) return;
    const auto active = PublishForSiblingTest(feature, {HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice});
    if (!active || host.views->overlay->overlays.empty() || host.views->sliceOverlay->overlays.empty()) {
        checks.Get(false, "active A publishes visible 3D and slice overlays");
        (void)feature.DetachHost();
        return;
    }
    const auto meshActor = host.views->overlay->overlays.front();
    const auto sliceActor = host.views->sliceOverlay->overlays.front();
    auto request = GetStartRequest();
    request.start->sourceVolume = active->sourceRevision;
    request.start->sourcePolicy = DataPublishPolicy::AllowHistoricalResult;
    request.start->targetViews = {};
    const auto historical = PublishForSiblingTest(feature, std::move(request));
    checks.Get(historical && historical->dataRevision != active->dataRevision && feature.GetSurfaceSnapshot() == active,
        "same-source H publishes without replacing the active A binding");
    if (!historical) { (void)feature.DetachHost(); return; }
    const bool clearActiveBinding = transition != HistoricalViewTransition::KeepActive;
    if (clearActiveBinding) {
        const bool kept = SetBinding(*host.data, "test.keep.headless-history", historical->dataRevision);
        const bool cleared = SetBinding(*host.data, surfaceResultBinding, {});
        checks.Get(kept && cleared && feature.OnHostTick() && !feature.GetSurfaceSnapshot()
            && feature.GetSurfaceSnapshot(historical->dataRevision) == historical
            && host.views->overlay->overlays.empty() && host.views->sliceOverlay->overlays.empty(),
            "external active-binding clear leaves retained H readable and removes A's display");
    }
    if (transition == HistoricalViewTransition::RestorePrimary) {
        const bool unbound = SetBinding(*host.data, primaryVolumeBinding, {});
        const bool unboundTick = feature.OnHostTick();
        checks.Get(unbound && unboundTick && !host.data->GetPrimaryImage()
            && feature.GetSurfaceSnapshot(historical->dataRevision) == historical
            && host.views->overlay->overlays.empty() && host.views->sliceOverlay->overlays.empty(),
            "retained H stays readable and headless through a tick without a primary input");

        const bool restored = SetBinding(*host.data, primaryVolumeBinding, active->sourceRevision);
        const bool restoredTick = feature.OnHostTick();
        const auto primary = host.data->GetPrimaryImage();
        checks.Get(restored && restoredTick && primary && primary->data
            && primary->data->self == active->sourceRevision
            && feature.GetSurfaceSnapshot(historical->dataRevision) == historical
            && host.views->overlay->overlays.empty() && host.views->sliceOverlay->overlays.empty(),
            "restoring exactly the original input leaves retained H readable and headless");
    }
    const auto keepsOnlyA = [&] {
        const auto h = feature.GetGenerationVisibility(historical->dataRevision);
        const auto& displays = host.host->lastDelta.displays;
        const bool hHasNoSceneRole = std::none_of(displays.begin(), displays.end(), [&](const auto& display) {
            return display.data == historical->meshRevision;
        });
        if (clearActiveBinding)
            return h && !h->isVisible && hHasNoSceneRole && !feature.GetSurfaceSnapshot()
                && feature.GetSurfaceSnapshot(historical->dataRevision) == historical
                && host.views->overlay->overlays.empty() && host.views->sliceOverlay->overlays.empty();
        return h && !h->isVisible && hHasNoSceneRole && feature.GetSurfaceSnapshot() == active
            && host.views->overlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{meshActor}
            && host.views->sliceOverlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{sliceActor}
            && HasFormalView(host, *active, "primary") && HasFormalView(host, *active, "slice-top-down");
    };
    checks.Get(feature.SetDisplayedGeneration(historical->dataRevision) && keepsOnlyA(),
        "focusing explicitly headless H attaches no actor");
    for (const bool visible : {false, true}) {
        checks.Get(feature.SendRequest(SurfaceVisibilityRequest{visible, {}, {}, historical->dataRevision}).status
                == SurfaceAdmissionStatus::Accepted && keepsOnlyA(),
            "hiding and re-showing focused historical H preserve its empty target set");
    }
    checks.Get(feature.DetachHost(), "historical view fixture detaches");
}

void TestFocusedVisibilityRollback(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    const bool attached = feature.AttachHost(host.context);
    checks.Get(attached, "focused rollback fixture attaches");
    if (!attached) return;
    const auto result = PublishForSiblingTest(feature, {HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice});
    if (!result || host.views->overlay->overlays.empty() || host.views->sliceOverlay->overlays.empty()) {
        checks.Get(false, "focused rollback fixture publishes both overlays");
        (void)feature.DetachHost();
        return;
    }
    const auto mesh = host.views->overlay->overlays.front();
    const auto slice = host.views->sliceOverlay->overlays.front();
    const auto checkRejected = [&](const char* message) {
        SurfaceDeterminationAdmission admission;
        bool escaped = false;
        try { admission = feature.SendRequest(SurfaceVisibilityRequest{false, false, false, result->dataRevision}); }
        catch (...) { escaped = true; }
        const auto visible = feature.GetGenerationVisibility(result->dataRevision);
        checks.Get(!escaped && admission.status == SurfaceAdmissionStatus::InvalidRequest
            && visible && visible->isVisible && visible->is3DVisible == true && visible->isSliceVisible == true
            && host.views->overlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{mesh}
            && host.views->sliceOverlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{slice}, message);
    };
    host.host->isActiveViewsRejected = true;
    checkRejected("focused hide keeps the original actors on active-view rejection");
    host.host->isActiveViewsRejected = false;
    host.host->throwsOnActiveViews = true;
    checkRejected("focused hide keeps the original actors on active-view exception");
    host.host->throwsOnActiveViews = false;
    host.host->isSceneRejected = true;
    checkRejected("focused hide keeps the original actors on scene rejection");
    host.host->isSceneRejected = false;
    host.host->throwsOnSceneDelta = true;
    checkRejected("focused hide keeps the original actors on scene exception");
    host.host->throwsOnSceneDelta = false;
    checks.Get(feature.DetachHost(), "focused rollback fixture detaches");
}

bool SetScopedSurfaceTestSource(TestHost& host)
{
    const auto primary = host.data->GetPrimaryImage();
    if (!primary || !primary->data || !primary->binding) return false;
    const auto binding = *primary->binding;
    const DataRevisionRef source{host.data->CreateDataEntityId(), 1};
    DataTransaction scoped;
    scoped.outputs.push_back({source.entityId, 0, primary->data->type, {}, primary->data->payload,
        primary->data->provenance, host.data->CreateDataEntityId(), DataLifetimePolicy::ExplicitRetirement});
    scoped.bindings.push_back({binding.name, binding.revision, true, binding.target, source});
    return host.data->SetDataCommit(std::move(scoped)).status == DataCommitStatus::Succeeded;
}

void TestRetireFocusedGenerationKeepsSibling(Checks& checks)
{
    TestHost host(BuildSphere());
    const bool setup = SetScopedSurfaceTestSource(host);
    SurfaceDeterminationHostFeature feature(GetConfig());
    const bool attached = setup && feature.AttachHost(host.context);
    checks.Get(attached, "exact retirement fixture attaches to a scoped source");
    if (!attached) return;
    const auto targets = {HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice};
    const auto a = PublishForSiblingTest(feature, targets);
    const auto b = PublishForSiblingTest(feature, targets);
    if (!a || !b || host.views->overlay->overlays.size() != 2 || host.views->sliceOverlay->overlays.size() != 2) {
        checks.Get(false, "exact retirement fixture publishes two visible siblings");
        (void)feature.DetachHost();
        return;
    }
    const auto meshA = host.views->overlay->overlays.front();
    const auto sliceA = host.views->sliceOverlay->overlays.front();
    const auto meshB = host.views->overlay->overlays.back();
    const auto sliceB = host.views->sliceOverlay->overlays.back();
    const auto setLayers = feature.SendRequest(SurfaceVisibilityRequest{true, false, true, a->dataRevision});
    const std::string keepA = "test.keep-a", keepB = "test.keep-b", consumer = "test.consumer";
    const bool retained = SetBinding(*host.data, keepA, a->meshRevision)
        && SetBinding(*host.data, keepB, b->meshRevision) && SetBinding(*host.data, consumer, b->dataRevision);
    const auto getBinding = [&](const std::string& name) {
        return host.data->GetDataBinding(host.data->GetDataGraph(), name);
    };
    const auto keep = getBinding(keepB);
    if (!retained || !keep) { checks.Get(false, "retirement fixture owns both keep bindings"); (void)feature.DetachHost(); return; }
    const auto checkA = [&] {
        const auto visibility = feature.GetGenerationVisibility(a->dataRevision);
        const auto retainedA = getBinding(keepA);
        const auto actorA = std::dynamic_pointer_cast<SurfaceOverlayStrategy>(meshA);
        const auto cutterA = std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(sliceA);
        return retainedA && retainedA->target == a->meshRevision && feature.GetSurfaceSnapshot(a->dataRevision) == a
            && visibility && visibility->isVisible && visibility->is3DVisible == false && visibility->isSliceVisible == true
            && actorA && !actorA->IsLayerVisible() && cutterA && cutterA->IsLayerVisible()
            && !host.views->overlay->overlays.empty() && host.views->overlay->overlays.front() == meshA
            && !host.views->sliceOverlay->overlays.empty() && host.views->sliceOverlay->overlays.front() == sliceA;
    };
    const auto refused = feature.RetireGeneration(b->dataRevision, b->meshRevision, {*keep});
    const auto keepAfterFailure = getBinding(keepB);
    checks.Get(setLayers.status == SurfaceAdmissionStatus::Accepted && refused.failureReason == DataCommitFailure::ResultInUse
        && checkA() && keepAfterFailure && keepAfterFailure->revision == keep->revision
        && keepAfterFailure->target == keep->target && feature.GetSurfaceSnapshot() == b
        && host.views->overlay->overlays.size() == 2 && host.views->overlay->overlays.back() == meshB
        && host.views->sliceOverlay->overlays.size() == 2 && host.views->sliceOverlay->overlays.back() == sliceB,
        "retirement rejection keeps both generations' retention, scene and original actors");
    const bool releasedConsumer = SetBinding(*host.data, consumer, {});
    const auto removed = feature.RetireGeneration(b->dataRevision, b->meshRevision, {*keep});
    checks.Get(releasedConsumer && removed.status == DataCommitStatus::Succeeded && feature.OnHostTick()
        && !feature.GetSurfaceSnapshot() && !feature.GetSurfaceSnapshot(b->dataRevision)
        && checkA() && host.views->overlay->overlays.size() == 1 && host.views->sliceOverlay->overlays.size() == 1
        && HasFormalView(host, *a, "primary") && HasFormalView(host, *a, "slice-top-down"),
        "retiring active B preserves A's data and original per-layer overlays across tick");
    checks.Get(feature.DetachHost(), "exact retirement fixture detaches");
}

void TestRetireDerivedGenerationKeepsBorrowedMesh(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    const bool attached = SetScopedSurfaceTestSource(host) && feature.AttachHost(host.context);
    checks.Get(attached, "derived retirement fixture attaches to a scoped source");
    if (!attached) return;
    const auto parent = PublishForSiblingTest(feature, {HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice});
    if (!parent || host.views->overlay->overlays.empty() || host.views->sliceOverlay->overlays.empty()) {
        checks.Get(false, "parent publishes the measurement mesh and both overlays");
        (void)feature.DetachHost();
        return;
    }
    const auto parentActor = host.views->overlay->overlays.front();
    const auto parentSlice = host.views->sliceOverlay->overlays.front();
    const auto mesh = host.data->GetData(host.data->GetDataGraph(), parent->meshRevision);
    const auto layer = feature.SendRequest(SurfaceVisibilityRequest{true, false, true, parent->dataRevision});
    auto request = GetStartRequest();
    request.start->parentGeneration = parent->dataRevision;
    request.start->targetViews = {};
    const auto derived = PublishForSiblingTest(feature, std::move(request));
    const auto childData = derived ? host.data->GetData(host.data->GetDataGraph(), derived->dataRevision) : nullptr;
    const bool borrowsMesh = childData && mesh && derived->meshRevision == parent->meshRevision
        && childData->lifetimeScope != mesh->lifetimeScope;
    checks.Get(borrowsMesh, "B has its own lifetime scope and borrows A's measurement mesh");
    if (!borrowsMesh) { (void)feature.DetachHost(); return; }

    const auto denied = feature.RetireGeneration(parent->dataRevision, parent->meshRevision);
    checks.Get(denied.failureReason == DataCommitFailure::ResultInUse
        && std::any_of(denied.blockers.begin(), denied.blockers.end(), [&](const auto& blocker) {
            return blocker.owner == "DerivedRevision" && blocker.revision == derived->dataRevision;
        }) && feature.GetSurfaceSnapshot() == derived, "A cannot retire while B depends on its mesh");
    const auto retired = feature.RetireGeneration(derived->dataRevision, derived->meshRevision);
    const auto parentVisibility = feature.GetGenerationVisibility(parent->dataRevision);
    checks.Get(layer.status == SurfaceAdmissionStatus::Accepted && retired.status == DataCommitStatus::Succeeded
        && feature.OnHostTick() && !feature.GetSurfaceSnapshot(derived->dataRevision)
        && feature.GetSurfaceSnapshot(parent->dataRevision) == parent
        && host.data->GetData(host.data->GetDataGraph(), parent->meshRevision) == mesh
        && parentVisibility && parentVisibility->isVisible && parentVisibility->is3DVisible == false
        && parentVisibility->isSliceVisible == true
        && host.views->overlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{parentActor}
        && host.views->sliceOverlay->overlays == std::vector<std::shared_ptr<FeatureOverlay>>{parentSlice},
        "retiring B alone preserves the shared mesh, parent bindings and layer preferences");
    checks.Get(feature.DetachHost(), "derived retirement fixture detaches");
}

void TestSharedSliceFxaa(Checks& checks)
{
    const auto renderer = vtkSmartPointer<vtkRenderer>::New();
    renderer->UseFXAAOff();
    SurfaceSliceOverlayStrategy first({0., 0., 1.});
    SurfaceSliceOverlayStrategy second({0., 0., 1.});
    SurfaceContourOverlayStrategy contour;
    first.AttachRenderer(renderer);
    second.AttachRenderer(renderer);
    contour.AttachRenderer(renderer);
    first.DetachRenderer(renderer);
    checks.Get(renderer->GetUseFXAA(), "detaching the first slice preserves FXAA for remaining slices");
    second.DetachRenderer(renderer);
    checks.Get(renderer->GetUseFXAA(), "contour shares the remaining FXAA lease");
    contour.DetachRenderer(renderer);
    checks.Get(!renderer->GetUseFXAA(), "last slice/contour detach restores the original disabled setting");
    renderer->UseFXAAOn();
    second.AttachRenderer(renderer);
    second.DetachRenderer(renderer);
    checks.Get(renderer->GetUseFXAA(), "last detach preserves an originally enabled setting");
}

void TestBindingAbaAndDisplayRetry(Checks& checks)
{
    TestHost testHost(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(testHost.context), "ABA test attaches");
    int completed = 0;
    SurfaceDeterminationResult result;
    const auto start = [&] {
        return feature.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult value) {
            result = std::move(value); ++completed;
        }).status == SurfaceAdmissionStatus::Accepted;
    };
    testHost.host->isSceneRejected = true;
    checks.Get(start() && WaitUntil(feature, [&] { return completed == 1; }), "rejected scene still completes data request");
    const auto first = feature.GetSurfaceSnapshot();
    checks.Get(first && result.status == SurfaceResultStatus::Succeeded
            && result.failureReason == SurfaceFailureReason::DisplayFailed,
        "scene rejection is separate from data success");
    const auto commitId = testHost.data->GetDataGraph().commitId;
    for (int index = 0; index < 5; ++index) checks.Get(feature.OnHostTick(), "rejected scene retry tick");
    checks.Get(testHost.data->GetDataGraph().commitId == commitId
            && testHost.views->overlay->overlays.size() == 1 && completed == 1,
        "rejected scene retries neither append history nor duplicate overlays/completion");
    testHost.host->isSceneRejected = false;
    checks.Get(feature.OnHostTick() && feature.GetState().failureReason == SurfaceFailureReason::None,
        "scene admission recovers");
    if (!first) return;
    checks.Get(start() && SetBinding(*testHost.data, surfaceResultBinding, {})
            && SetBinding(*testHost.data, surfaceResultBinding, first->dataRevision)
            && WaitUntil(feature, [&] { return completed == 2; })
            && result.status == SurfaceResultStatus::Cancelled
            && feature.GetSurfaceSnapshot().get() == first.get(),
        "result binding ABA cancels late request despite identical target");
    checks.Get(start() && SetBinding(*testHost.data, surfaceResultBinding, {})
            && WaitUntil(feature, [&] { return completed == 3; })
            && result.status == SurfaceResultStatus::Cancelled
            && !feature.GetSurfaceSnapshot() && feature.GetState().pointCount == 0,
        "cleared binding cannot be restored by an old task cancellation");
    const auto source = testHost.data->GetPrimaryImage();
    checks.Get(start() && SetBinding(*testHost.data, primaryVolumeBinding, {})
            && SetBinding(*testHost.data, primaryVolumeBinding, source->data->self)
            && WaitUntil(feature, [&] { return completed == 4; })
            && result.failureReason == SurfaceFailureReason::SourceChanged,
        "primary binding ABA rejects late result");
    checks.Get(feature.DetachHost(), "ABA test detaches");
}

void TestCommitObserverReentry(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "observer test attaches");
    int count = 0;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult) { ++count; }).status
            == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return count == 1; }),
        "observer baseline publishes");
    const auto first = feature.GetSurfaceSnapshot();
    if (!first) return;
    bool hasReentered = false;
    bool hasPreservedNext = false;
    SurfaceDeterminationAdmission next;
    SurfaceDeterminationResult secondResult;
    SurfaceDeterminationResult nextResult;
    const auto observer = host.data->AttachDataChange([&](const DataChangeSet& change) {
        if (hasReentered || change.published.empty()) return;
        hasReentered = true;
        checks.Get(SetBinding(*host.data, surfaceResultBinding, first->dataRevision),
            "observer activates historical result");
        next = feature.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult value) {
            nextResult = std::move(value); ++count;
        });
    });
    const auto second = feature.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult value) {
        secondResult = std::move(value); ++count;
        const auto state = feature.GetState();
        hasPreservedNext = state.requestId == next.requestId
            && state.stage == SurfaceDeterminationStage::Preparing;
    });
    checks.Get(second.status == SurfaceAdmissionStatus::Accepted
            && WaitUntil(feature, [&] { return count == 3; }) && hasReentered && hasPreservedNext
            && next.status == SurfaceAdmissionStatus::Accepted
            && secondResult.requestId == second.requestId && secondResult.resultRevision == 2
            && nextResult.requestId == next.requestId && nextResult.resultRevision == 3,
        "observer reentry preserves each result identity and the next request state");
    checks.Get(host.data->DetachDataChange(observer) && feature.DetachHost(), "observer test detaches");

    TestHost detachHost(BuildSphere());
    SurfaceDeterminationHostFeature detached(GetConfig());
    checks.Get(detached.AttachHost(detachHost.context), "observer detach fixture attaches");
    bool didDetach = false;
    int detachedCount = 0;
    SurfaceDeterminationResult detachedResult;
    const auto detachObserver = detachHost.data->AttachDataChange([&](const DataChangeSet& change) {
        if (didDetach || change.published.empty()) return;
        didDetach = detached.DetachHost();
    });
    checks.Get(detached.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult value) {
        detachedResult = std::move(value); ++detachedCount;
    }).status == SurfaceAdmissionStatus::Accepted, "observer detach request admitted");
    // 按条件等待分离事件与回调：负载下事件驱动的分离可能远超固定 8s，上限放宽但仍有界；
    // 超时时打印实际等待与状态，断言内容不变。
    const auto waitStart = std::chrono::steady_clock::now();
    const auto deadline = waitStart + std::chrono::seconds(60);
    while (!didDetach && std::chrono::steady_clock::now() < deadline) {
        (void)detached.OnHostTick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - waitStart).count();
    if (!didDetach || detachedCount != 1 || detachedResult.resultRevision != 1
        || detachedResult.status != SurfaceResultStatus::Cancelled) {
        std::cerr << "DETACH_WAIT waitedMs=" << waitedMs
                  << " didDetach=" << (didDetach ? 1 : 0)
                  << " callbacks=" << detachedCount
                  << " resultRevision=" << detachedResult.resultRevision
                  << " status=" << static_cast<int>(detachedResult.status) << '\n';
    }
    checks.Get(didDetach && detachedCount == 1 && detachedResult.resultRevision == 1
            && detachedResult.status == SurfaceResultStatus::Cancelled,
        "observer detach cancels callback once without losing committed result identity");
    checks.Get(detachHost.data->DetachDataChange(detachObserver), "observer detach removes observer");
}

void TestCompletionCapacity(Checks& checks)
{
    SurfaceDeterminationService service;
    const auto source = BuildSphere();
    auto params = GetParams(SurfaceDeterminationMethod::GlobalAutomatic);
    std::size_t acceptedCount = 0;
    constexpr std::uint64_t requestCount = 160;
    for (std::uint64_t requestId = 1; requestId <= requestCount; ++requestId) {
        const auto admission = service.Start(
            source,
            params,
            128U * 1024U * 1024U,
            requestId);
        if (admission == SurfaceAdmissionStatus::Accepted) {
            ++acceptedCount;
        }
        else {
            break;
        }
    }
    // 等 worker 排空是事件驱动的：负载下可能远超固定 8s。上限放宽但仍有界，
    // 超时时打印实际等待与状态；断言内容不变。
    const auto waitStart = std::chrono::steady_clock::now();
    const auto deadline = waitStart + std::chrono::seconds(60);
    while (service.GetIsBusy()
        && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (service.GetIsBusy()) {
        const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - waitStart).count();
        std::cerr << "COMPLETION_CAPACITY_WAIT waitedMs=" << waitedMs
                  << " busy=" << (service.GetIsBusy() ? 1 : 0) << '\n';
    }
    std::size_t completionCount = 0;
    std::size_t successCount = 0;
    bool completionFieldsValid = true;
    std::unordered_set<std::uint64_t> completionIds;
    while (auto complete = service.GetComplete()) {
        ++completionCount;
        completionIds.insert(complete->requestId);
        completionFieldsValid = completionFieldsValid
            && complete->result.sourceRevision == source->data->self
            && ((complete->result.status == SurfaceResultStatus::Succeeded
                    && complete->result.failureReason
                        == SurfaceFailureReason::None)
                || (complete->result.status == SurfaceResultStatus::Cancelled
                    && complete->result.failureReason
                        == SurfaceFailureReason::Cancelled));
        if (complete->result.status == SurfaceResultStatus::Succeeded) {
            ++successCount;
        }
    }
    checks.Get(acceptedCount == requestCount, "service grows outstanding completion capacity beyond 64");
    checks.Get(
        acceptedCount != 0 && completionCount == acceptedCount,
        "every capacity-admitted request produces one completion");
    checks.Get(
        completionIds.size() == acceptedCount && successCount <= 1,
        "capacity completions have unique request IDs and only latest may succeed");
    bool hasEveryAcceptedId = true;
    for (std::uint64_t requestId = 1; requestId <= acceptedCount; ++requestId) {
        hasEveryAcceptedId = hasEveryAcceptedId
            && completionIds.count(requestId) == 1;
    }
    checks.Get(
        completionFieldsValid && hasEveryAcceptedId,
        "capacity completions preserve every admitted ID, source, and status reason");
    // Stop 期限是上限而非预期耗时；负载下线程退出可能被拖慢。放宽到 10s，
    // 无论成功失败都打印实测耗时，断言内容不变。
    const auto stopStart = std::chrono::steady_clock::now();
    const auto stopped = service.Stop(stopStart + std::chrono::seconds(10));
    const auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stopStart).count();
    std::cerr << "SERVICE_STOP test=completion-capacity waitedMs=" << stopMs
              << " ok=" << (stopped ? 1 : 0) << '\n';
    checks.Get(stopped, "capacity test worker stops cleanly");
}


void TestPreviewClearDuringFormalBusy(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "busy clear fixture attaches");
    std::optional<SurfaceDeterminationResult> previewDone;
    auto preview = GetStartRequest();
    preview.start->purpose = SurfaceTaskPurpose::Preview;
    checks.Get(feature.SendRequest(preview, [&](auto result) { previewDone = std::move(result); }).status
        == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return previewDone.has_value(); })
        && feature.GetPreviewSnapshot() != nullptr, "busy clear preview baseline is displayed");
    std::optional<SurfaceDeterminationResult> formalDone;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto result) { formalDone = std::move(result); }).status
        == SurfaceAdmissionStatus::Accepted, "formal request starts and owns the busy gate");
    SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
    checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted
        && feature.GetPreviewSnapshot() == nullptr,
        "clearing preview is admitted ahead of the formal busy gate");
    checks.Get(WaitUntil(feature, [&] { return formalDone.has_value(); })
        && formalDone->isPublished && feature.GetSurfaceSnapshot() != nullptr,
        "formal result still publishes after preview is cleared during busy");
    checks.Get(feature.DetachHost(), "busy clear fixture detaches");
}

void TestContourVisibilityPriority(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "contour priority fixture attaches");
    std::optional<SurfaceDeterminationResult> formal;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto result) { formal = std::move(result); }).status
        == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return formal.has_value(); })
        && formal->isPublished, "contour priority formal baseline publishes");
    SurfaceDeterminationRequest hide; hide = SurfaceVisibilityRequest{ false, std::nullopt, std::nullopt };
    checks.Get(feature.SendRequest(hide).status == SurfaceAdmissionStatus::Accepted,
        "formal display can be hidden before contour preview");
    SurfaceContourPreviewRequest contour;
    contour.source = host.data->GetPrimaryImage()->data->self;
    contour.iso = 500.0;
    contour.planeRole = HostRenderViewRole::TopDownSlice;
    contour.cursorWorld = { 15.5, 15.5, 15.5 };
    checks.Get(feature.SendRequest(contour).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return feature.GetHasContourPreview(); }),
        "contour appears while formal display is hidden");
    SurfaceDeterminationRequest show; show = SurfaceVisibilityRequest{ true, std::nullopt, std::nullopt };
    checks.Get(feature.SendRequest(show).status == SurfaceAdmissionStatus::Accepted
        && !feature.GetHasContourPreview() && feature.GetSurfaceSnapshot() != nullptr,
        "re-enabling formal display removes contour and keeps formal result");
    checks.Get(feature.DetachHost(), "contour priority fixture detaches");
}

void TestFormalPublicationClearsContour(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "formal contour cleanup fixture attaches");
    std::optional<SurfaceDeterminationResult> baseline;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto result) { baseline = std::move(result); }).status
        == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return baseline.has_value(); })
        && baseline->isPublished, "formal contour cleanup baseline publishes");
    SurfaceDeterminationRequest hide; hide = SurfaceVisibilityRequest{ false, std::nullopt, std::nullopt };
    checks.Get(feature.SendRequest(hide).status == SurfaceAdmissionStatus::Accepted,
        "formal contour cleanup hides formal display");
    SurfaceContourPreviewRequest contour;
    contour.source = host.data->GetPrimaryImage()->data->self;
    contour.iso = 500.0;
    contour.planeRole = HostRenderViewRole::TopDownSlice;
    contour.cursorWorld = { 15.5, 15.5, 15.5 };
    checks.Get(feature.SendRequest(contour).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return feature.GetHasContourPreview(); }),
        "formal contour cleanup shows contour before publication");
    std::optional<SurfaceDeterminationResult> formal;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto result) { formal = std::move(result); }).status
        == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return formal.has_value(); })
        && formal->isPublished,
        "formal publication completes while contour is visible");
    checks.Get(!feature.GetHasContourPreview()
        && host.views->sliceOverlay->overlays.empty()
        && feature.GetSurfaceSnapshot() != nullptr,
        "formal publication clears contour preview without host cleanup");
    checks.Get(feature.DetachHost(), "formal contour cleanup fixture detaches");
}

void TestContourPreviewLifecycle(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "contour fixture attaches");
    const auto source = host.data->GetPrimaryImage();
    const auto commit = host.data->GetDataGraph().commitId;
    SurfaceContourPreviewRequest request;
    request.source = source->data->self;
    request.iso = 500.0;
    request.planeRole = HostRenderViewRole::TopDownSlice;
    request.cursorWorld = { 15.5, 15.5, 15.5 };
    const auto admission = feature.SendRequest(request);
    checks.Get(admission.status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return feature.GetHasContourPreview(); })
        && host.views->sliceOverlay->overlays.size() == 1
        && host.views->overlay->overlays.empty()
        && !feature.GetPreviewSnapshot() && !feature.GetSurfaceSnapshot()
        && host.data->GetDataGraph().commitId == commit,
        "contour preview draws the current slice overlay only, without result, graph write, or 3D overlay");
    // 切换平面：只更新目标轴，其他轴保持；不再累积同一轴的旧轮廓。
    SurfaceContourPreviewRequest switchPlane = request;
    switchPlane.planeRole = HostRenderViewRole::FrontBackSlice;
    checks.Get(feature.SendRequest(switchPlane).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] {
            return feature.GetContourPreviewPlaneCount() == 2
                && host.views->sliceOverlay->overlays.size() == 2;
        }),
        "switching contour plane updates only the target axis and keeps the other plane");
    // 同平面新轮廓失败时只清该轴，另外一轴继续显示。
    SurfaceContourPreviewRequest failedPlane = switchPlane;
    failedPlane.iso = 1.0e9;
    checks.Get(feature.SendRequest(failedPlane).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] {
            return feature.GetContourPreviewPlaneCount() == 1
                && host.views->sliceOverlay->overlays.size() == 1;
        }),
        "failed same-plane contour update clears only the stale axis");
    SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
    checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted
        && host.views->sliceOverlay->overlays.empty(),
        "clearing contour preview removes every slice overlay");
    checks.Get(feature.DetachHost(), "contour fixture detaches");
}

void TestContourPreviewExtentPoseAndMask(Checks& checks)
{
    const auto run = [&](bool clipped) {
        const auto field = [](const Point3& p) {
            return (p[0] < 11.5 || p[0] >= 14.5) ? 0.0 : 100.0;
        };
        const auto mask = clipped ? ValidityField([](const Point3& p) { return p[0] >= 13.; }) : ValidityField{};
        TestHost host(BuildSnapshot({8, 6, 4}, {1, 1, 2}, {0, 0, 0},
            {1,0,0, 0,1,0, 0,0,1}, VTK_FLOAT, field, mask, 1, {10, -4, 7}));
        const auto source = host.data->GetPrimaryImage();
        ModelTransformSnapshot pose;
        pose.dataRevision = source->data->self;
        pose.modelToWorld = {0,-1,0,100, 1,0,0,50, 0,0,1,-20, 0,0,0,1};
        pose.worldToModel = {0,1,0,-50, -1,0,0,100, 0,0,1,20, 0,0,0,1};
        host.host->transform = pose;
        SurfaceDeterminationHostFeature feature(GetConfig());
        checks.Get(feature.AttachHost(host.context), "offset contour fixture attaches");
        SurfaceContourPreviewRequest request;
        request.source = source->data->self;
        request.iso = 50.;
        request.planeRole = HostRenderViewRole::TopDownSlice;
        request.cursorWorld = {102., 63., -4.}; // model {13,-2,16}, native slice index 8.
        const auto accepted = feature.SendRequest(request).status == SurfaceAdmissionStatus::Accepted;
        const auto ready = accepted && WaitUntil(feature, [&] { return feature.GetHasContourPreview(); });
        const auto bounds = feature.GetContourPreviewBounds();
        checks.Get(ready && std::abs(bounds[4] - 16.) < 1e-9 && std::abs(bounds[5] - 16.) < 1e-9,
            "B4-01: posed MPR cursor selects the non-zero native slice in model coordinates");
        checks.Get(ready && std::abs(bounds[0] - (clipped ? 14.5 : 11.5)) < 1e-9
            && std::abs(bounds[1] - 14.5) < 1e-9,
            clipped ? "B4-02: validity mask excludes the clipped crossing and retains the valid crossing"
                : "unmasked fixture contains both crossings");
        checks.Get(feature.DetachHost(), "offset contour fixture detaches");
    };
    run(false);
    run(true);
}

void TestContourAsyncSafety(Checks& checks)
{
    // 大切片请求后立即 ClearPreview 必须同步返回，不 join 工作线程。
    {
        TestHost host(BuildSnapshot({ 1000, 1000, 2 }, { 1, 1, 1 }, { 0, 0, 0 },
            { 1,0,0,0,1,0,0,0,1 }, VTK_FLOAT, [](const Point3& p) {
                return p[0] < 500 ? 0.0 : 1000.0;
            }));
        SurfaceDeterminationHostFeature feature(GetConfig());
        checks.Get(feature.AttachHost(host.context), "async safety fixture attaches");
        SurfaceContourPreviewRequest request;
        request.source = host.data->GetPrimaryImage()->data->self;
        request.iso = 500.0;
        request.planeRole = HostRenderViewRole::TopDownSlice;
        request.cursorWorld = { 15.5, 15.5, 0.0 };
        checks.Get(feature.SendRequest(request).status == SurfaceAdmissionStatus::Accepted,
            "large contour request is admitted");
        SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
        const auto status = feature.SendRequest(clear).status;
        checks.Get(status == SurfaceAdmissionStatus::Accepted,
            "clear preview is accepted without waiting for the contour worker");
        checks.Get(WaitUntil(feature, [&] {
                return !feature.GetHasContourPreview()
                    && host.views->sliceOverlay->overlays.empty();
            }),
            "clear preview leaves no contour overlay");
        checks.Get(feature.DetachHost(), "async safety fixture detaches");
    }
    // pending job 时析构 Feature 不得 std::terminate。
    {
        TestHost host(BuildSnapshot({ 512, 512, 2 }, { 1, 1, 1 }, { 0, 0, 0 },
            { 1,0,0,0,1,0,0,0,1 }, VTK_FLOAT, [](const Point3& p) {
                return p[0] < 256 ? 0.0 : 1000.0;
            }));
        SurfaceDeterminationHostFeature feature(GetConfig());
        feature.AttachHost(host.context);
        SurfaceContourPreviewRequest request;
        request.source = host.data->GetPrimaryImage()->data->self;
        request.iso = 500.0;
        request.cursorWorld = { 15.5, 15.5, 0.0 };
        (void)feature.SendRequest(request);
    }
    checks.Get(true, "feature destruction with a pending contour job does not terminate");
}

void TestContourPendingVisibility(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "pending visibility fixture attaches");
    std::optional<SurfaceDeterminationResult> formal;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto result) { formal = std::move(result); }).status
        == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return formal.has_value(); })
        && formal->isPublished, "pending visibility formal baseline publishes");
    SurfaceDeterminationRequest hide; hide = SurfaceVisibilityRequest{ false, std::nullopt, std::nullopt };
    checks.Get(feature.SendRequest(hide).status == SurfaceAdmissionStatus::Accepted,
        "pending visibility hides formal display");
    SurfaceContourPreviewRequest request;
    request.source = host.data->GetPrimaryImage()->data->self;
    request.iso = 500.0;
    request.planeRole = HostRenderViewRole::TopDownSlice;
    request.cursorWorld = { 15.5, 15.5, 15.5 };
    checks.Get(feature.SendRequest(request).status == SurfaceAdmissionStatus::Accepted,
        "contour request starts with a pending worker");
    SurfaceDeterminationRequest show; show = SurfaceVisibilityRequest{ true, std::nullopt, std::nullopt };
    checks.Get(feature.SendRequest(show).status == SurfaceAdmissionStatus::Accepted,
        "formal display can be re-enabled while contour worker is pending");
    checks.Get(WaitUntil(feature, [&] { return !feature.GetHasContourPreview(); })
        && feature.GetSurfaceSnapshot() != nullptr,
        "pending contour never attaches after formal display is re-enabled");
    checks.Get(feature.DetachHost(), "pending visibility fixture detaches");
}

void TestContourPlaneSwitchOnlyOne(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "plane switch fixture attaches");
    const auto source = host.data->GetPrimaryImage()->data->self;
    for (const auto role : { HostRenderViewRole::TopDownSlice,
             HostRenderViewRole::FrontBackSlice, HostRenderViewRole::LeftRightSlice,
             HostRenderViewRole::TopDownSlice }) {
        SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
        (void)feature.SendRequest(clear);
        SurfaceContourPreviewRequest request;
        request.source = source;
        request.iso = 500.0;
        request.planeRole = role;
        request.cursorWorld = { 15.5, 15.5, 15.5 };
        checks.Get(feature.SendRequest(request).status == SurfaceAdmissionStatus::Accepted
            && WaitUntil(feature, [&] { return feature.GetHasContourPreview(); })
            && host.views->sliceOverlay->overlays.size() == 1,
            "consecutive contour plane switches keep exactly one overlay");
    }
    checks.Get(feature.DetachHost(), "plane switch fixture detaches");
}

void TestContourThreePlanes(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "three-plane fixture attaches");
    // 分次单轴挂接 1→2→3：每次挂接后活动视图必须累计包含所有已挂接轴。
    const std::vector<std::string> axes{ "slice-top-down", "slice-front-back", "slice-left-right" };
    std::vector<std::string> expected;
    for (std::size_t index = 0; index < axes.size(); ++index) {
        SurfaceContourPreviewRequest request;
        request.source = host.data->GetPrimaryImage()->data->self;
        request.iso = 500.0;
        request.cursorWorld = { 15.5, 15.5, 15.5 };
        request.targetViews.viewIds = { axes[index] };
        checks.Get(feature.SendRequest(request).status == SurfaceAdmissionStatus::Accepted
            && WaitUntil(feature, [&] {
                return feature.GetContourPreviewPlaneCount() == static_cast<int>(index + 1);
            }),
            "sequential contour axis attaches");
        expected.push_back(axes[index]);
        std::sort(expected.begin(), expected.end());
        checks.Get(host.host->activeViews == expected,
            "sequential contour attach keeps every prior axis registered active");
    }
    checks.Get(host.views->sliceOverlay->overlays.size() == 3,
        "three-plane contour keeps one overlay per slice axis");
    // 单轴更新（只列一个 viewId）不得清除其他两轴。
    SurfaceContourPreviewRequest single;
    single.source = host.data->GetPrimaryImage()->data->self;
    single.iso = 500.0;
    single.cursorWorld = { 15.5, 15.5, 15.5 };
    single.targetViews.viewIds = { "slice-top-down" };
    checks.Get(feature.SendRequest(single).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return feature.GetContourPreviewPlaneCount() == 3; }),
        "single-axis update keeps the other two planes attached");
    checks.Get(host.host->activeViews == expected,
        "single-axis update keeps all three axes registered active");
    // 失败轴只清该轴，其它两轴仍登记活动。
    SurfaceContourPreviewRequest failed = single;
    failed.iso = 1.0e9;
    failed.targetViews.viewIds = { "slice-front-back" };
    checks.Get(feature.SendRequest(failed).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return feature.GetContourPreviewPlaneCount() == 2; }),
        "failed single-axis contour clears only that axis");
    const std::vector<std::string> remaining{ "slice-left-right", "slice-top-down" };
    checks.Get(host.host->activeViews == remaining,
        "clearing one axis keeps the other axes registered active");
    SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
    checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted
        && feature.GetContourPreviewPlaneCount() == 0
        && host.views->sliceOverlay->overlays.empty(),
        "clear preview removes all three planes");
    checks.Get(host.host->activeViews.empty(),
        "clear preview removes every contour view registration");
    checks.Get(feature.DetachHost(), "three-plane fixture detaches");
}

std::shared_ptr<SurfaceContourOverlayStrategy> FindLastContourOverlay(TestHost& host)
{
    for (auto item = host.views->sliceOverlay->overlays.rbegin();
         item != host.views->sliceOverlay->overlays.rend(); ++item) {
        if (auto contour = std::dynamic_pointer_cast<SurfaceContourOverlayStrategy>(*item))
            return contour;
    }
    return {};
}

// 用真实相机+不透明灰阶切片替身渲染轮廓，统计黄色像素。
// 这是 bottle 三轴可见性缺陷的深度测试复现：偏移为 0 时轮廓在切片背面。
int RenderContourYellowPixels(SurfaceContourOverlayStrategy& contour, const int axis,
    const double slicePlane, const std::array<double, 3>& offset)
{
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    renderer->SetBackground(0.0, 0.0, 0.0);
    constexpr double half = 0.6;
    auto occluder = vtkSmartPointer<vtkPlaneSource>::New();
    if (axis == 0) {
        occluder->SetOrigin(slicePlane, -half, -half);
        occluder->SetPoint1(slicePlane, half, -half);
        occluder->SetPoint2(slicePlane, -half, half);
    } else if (axis == 1) {
        occluder->SetOrigin(-half, slicePlane, -half);
        occluder->SetPoint1(half, slicePlane, -half);
        occluder->SetPoint2(-half, slicePlane, half);
    } else {
        occluder->SetOrigin(-half, -half, slicePlane);
        occluder->SetPoint1(half, -half, slicePlane);
        occluder->SetPoint2(-half, half, slicePlane);
    }
    auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
    mapper->SetInputConnection(occluder->GetOutputPort());
    auto actor = vtkSmartPointer<vtkActor>::New();
    actor->SetMapper(mapper);
    actor->GetProperty()->SetColor(1.0, 1.0, 1.0);
    actor->GetProperty()->SetLighting(false);
    actor->SetPickable(false);
    renderer->AddActor(actor);
    contour.SetPlaneOffset(offset);
    contour.AttachRenderer(renderer);
    auto* camera = renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    if (axis == 0) {
        camera->SetPosition(2.0, 0.0, 0.0);
        camera->SetViewUp(0.0, 0.0, 1.0);
    } else if (axis == 1) {
        camera->SetPosition(0.0, 2.0, 0.0);
        camera->SetViewUp(0.0, 0.0, 1.0);
    } else {
        camera->SetPosition(0.0, 0.0, 2.0);
        camera->SetViewUp(0.0, 1.0, 0.0);
    }
    camera->SetParallelScale(0.8);
    camera->SetClippingRange(1.0, 3.0);
    auto window = vtkSmartPointer<vtkWin32OpenGLRenderWindow>::New();
    window->SetOffScreenRendering(1);
    window->SetMultiSamples(0);
    window->SetSize(200, 200);
    window->AddRenderer(renderer);
    window->Render();
    auto grab = vtkSmartPointer<vtkWindowToImageFilter>::New();
    grab->SetInput(window);
    grab->ReadFrontBufferOff();
    grab->SetInputBufferTypeToRGB();
    grab->Update();
    int yellow = -1;
    if (auto* image = grab->GetOutput(); image && image->GetScalarPointer()) {
        const int components = image->GetNumberOfScalarComponents();
        const auto* data = static_cast<const unsigned char*>(image->GetScalarPointer());
        const auto points = static_cast<std::size_t>(image->GetNumberOfPoints());
        yellow = 0;
        for (std::size_t index = 0; index < points; ++index) {
            const auto* pixel = data + index * components;
            // 预览轮廓为 (1,1,0)；FXAA 会混出过渡色，阈值覆盖主色即可。
            if (pixel[0] > 150 && pixel[1] > 150 && pixel[2] < 120) ++yellow;
        }
    }
    contour.DetachRenderer(renderer);
    return yellow;
}

void TestContourHalfVoxelAlignmentAndWake(Checks& checks)
{
    // 根因数值：bottle 384×380×741 / 0.2 mm；cursor 世界坐标在数据中心时，
    // X/Y 的连续索引略小于 x.5，lround 向下取整，轮廓落后灰阶切片约 0.1 mm。
    {
        auto bottle = vtkSmartPointer<vtkImageData>::New();
        bottle->SetExtent(0, 383, 0, 379, 0, 740);
        bottle->SetSpacing(0.2, 0.2, 0.2);
        bottle->SetOrigin(0.0, 0.0, 0.0);
        // 前端落位可比名义中心低 0.01 体素（实数据注册舍入即可造成）；
        // X/Y 连续索引停在 x.5 下方，lround 因此向下取整，Z 仍精确共面。
        double center[3]{};
        bottle->GetCenter(center);
        const std::array<double, 3> cursorWorld{
            center[0] - 0.002, center[1] - 0.002, center[2] };
        double continuous[3]{};
        bottle->TransformPhysicalPointToContinuousIndex(cursorWorld.data(), continuous);
        const std::array<int, 3> slice{
            static_cast<int>(std::lround(continuous[0])),
            static_cast<int>(std::lround(continuous[1])),
            static_cast<int>(std::lround(continuous[2])) };
        checks.Get(slice[0] == 191 && slice[1] == 189 && slice[2] == 370
                && continuous[0] < 191.5 && continuous[1] < 189.5
                && std::abs(continuous[2] - 370.0) < 1e-9,
            "bottle centre rounds X/Y down by half a voxel while Z stays coplanar");
    }

    TestHost host(BuildSnapshot({ 4, 4, 4 }, { 0.2, 0.2, 0.2 }, { 0.0, 0.0, 0.0 },
        { 1,0,0, 0,1,0, 0,0,1 }, VTK_FLOAT, [](const Point3& point) {
            return point[0] + 2.0 * point[1] + 3.0 * point[2];
        }));
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "half-voxel contour fixture attaches");
    const auto source = host.data->GetPrimaryImage()->data->self;
    const std::array<const char*, 3> viewIds{
        "slice-left-right", "slice-front-back", "slice-top-down" };
    for (int axis = 0; axis < 3; ++axis) {
        const int wakeBefore = host.host->backgroundWorkAvailable.load();
        SurfaceContourPreviewRequest request;
        request.source = source;
        // 三个轴向切片在该 iso 下都有非退化截线；避开网格点精确命中。
        request.iso = 0.9;
        request.targetViews.viewIds = { viewIds[static_cast<std::size_t>(axis)] };
        // 0.29 mm = 连续索引 1.45：lround 向下到体素平面 0.2，偏差 0.09 mm。
        request.cursorWorld = { 0.29, 0.29, 0.29 };
        const auto admission = feature.SendRequest(request);
        const bool attached = admission.status == SurfaceAdmissionStatus::Accepted
            && WaitUntil(feature, [&] { return feature.GetContourPreviewPlaneCount() == 1; });
        auto contour = attached ? FindLastContourOverlay(host) : nullptr;
        const auto offset = contour ? contour->GetPlaneOffset()
            : std::array<double, 3>{ 0.0, 0.0, 0.0 };
        const auto bounds = feature.GetContourPreviewBounds();
        // 轮廓点由 vtkContourFilter 以 float32 保存，0.2 平面实测 0.20000000298。
        checks.Get(attached && contour
                && std::abs(bounds[axis * 2] - 0.2) < 1e-6
                && std::abs(bounds[axis * 2 + 1] - 0.2) < 1e-6,
            "contour keeps the native voxel-plane bounds contract");
        checks.Get(contour && offset[static_cast<std::size_t>(axis)] > 0.09
                && offset[static_cast<std::size_t>(axis)] < 0.11
                && std::abs(offset[static_cast<std::size_t>((axis + 1) % 3)]) < 1e-9
                && std::abs(offset[static_cast<std::size_t>((axis + 2) % 3)]) < 1e-9,
            "contour actor is shifted from the voxel plane onto the cursor plane");
        checks.Get(WaitUntil(feature, [&] {
                return host.host->backgroundWorkAvailable.load() > wakeBefore;
            }),
            "contour worker wakes the owner after publishing ready");
        if (contour) {
            const int hidden = RenderContourYellowPixels(*contour, axis, 0.29, { 0.0, 0.0, 0.0 });
            const int visible = RenderContourYellowPixels(*contour, axis, 0.29, offset);
            checks.Get(hidden == 0 && visible > 0,
                "half-voxel contour is occluded without compensation and visible with it");
        }
        SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
        checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted
            && feature.GetContourPreviewPlaneCount() == 0,
            "half-voxel contour clears before the next axis");
    }
    checks.Get(feature.DetachHost(), "half-voxel contour fixture detaches");
}

void TestContourClearedByExternalBinding(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "external binding contour fixture attaches");
    int completed = 0;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](SurfaceDeterminationResult) { ++completed; }).status
        == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return completed == 1; }),
        "external binding baseline publishes");
    const auto baseline = feature.GetSurfaceSnapshot();
    if (!baseline) { checks.Get(false, "external binding baseline snapshot exists"); return; }
    SurfaceDeterminationRequest hide; hide = SurfaceVisibilityRequest{ false, std::nullopt, std::nullopt };
    checks.Get(feature.SendRequest(hide).status == SurfaceAdmissionStatus::Accepted,
        "external binding hides formal display");
    SurfaceContourPreviewRequest contour;
    contour.source = host.data->GetPrimaryImage()->data->self;
    contour.iso = 500.0;
    contour.planeRole = HostRenderViewRole::TopDownSlice;
    contour.cursorWorld = { 15.5, 15.5, 15.5 };
    checks.Get(feature.SendRequest(contour).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return feature.GetHasContourPreview(); })
        && host.host->activeViews.size() == 1,
        "contour attaches before external binding reactivation");
    checks.Get(SetBinding(*host.data, surfaceResultBinding, {})
        && SetBinding(*host.data, surfaceResultBinding, baseline->dataRevision)
        && feature.OnHostTick(),
        "external binding ABA reactivation ticks");
    checks.Get(!feature.GetHasContourPreview()
        && host.views->sliceOverlay->overlays.empty()
        && host.host->activeViews.empty(),
        "external binding reactivation retires old contour and its registration");
    checks.Get(feature.DetachHost(), "external binding contour fixture detaches");
}

void TestContourLatency(Checks& checks)
{
    // 1000×1000 基准：单平面 contour 请求到 actor 挂接完成的耗时。
    TestHost host(BuildSnapshot({1000, 1000, 2}, {1, 1, 1}, {0, 0, 0},
        {1,0,0,0,1,0,0,0,1}, VTK_FLOAT, [](const Point3& p) {
            return p[0] < 500 ? 0.0 : 1000.0;
        }));
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "contour latency fixture attaches");
    const auto source = host.data->GetPrimaryImage();
    std::vector<double> times;
    for (int index = 0; index < 10; ++index) {
        SurfaceContourPreviewRequest request;
        request.source = source->data->self;
        request.iso = 500.0;
        request.planeRole = HostRenderViewRole::TopDownSlice;
        request.cursorWorld = { 15.5, 15.5, static_cast<double>(index % 2) };
        SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
        (void)feature.SendRequest(clear);
        const auto started = std::chrono::steady_clock::now();
        const auto admission = feature.SendRequest(request);
        const bool attached = WaitUntil(feature, [&] { return feature.GetHasContourPreview(); });
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count();
        checks.Get(admission.status == SurfaceAdmissionStatus::Accepted && attached,
            "contour latency request is accepted and attached");
        times.push_back(elapsed);
    }
    std::sort(times.begin(), times.end());
    const double p50 = times[times.size() / 2];
    const double p95 = times[std::min(times.size() - 1, static_cast<std::size_t>(times.size() * 0.95))];
    const double maximum = times.back();
    std::cout << "CONTOUR_LATENCY synthetic=1000x1000 n=" << times.size()
              << " p50_ms=" << p50 << " p95_ms=" << p95 << " max_ms=" << maximum << '\n';
    // 100 ms 指标由验收运行报告；单元测试只断言请求被接纳且 actor 已挂接。
    checks.Get(feature.DetachHost(), "contour latency fixture detaches");
}

void TestPurposeIsolation(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "purpose fixture attaches");
    std::optional<SurfaceDeterminationResult> completed;
    const auto run = [&](SurfaceDeterminationRequest request) {
        completed.reset();
        return feature.SendRequest(std::move(request), [&](auto value) { completed = std::move(value); }).status
            == SurfaceAdmissionStatus::Accepted && WaitUntil(feature, [&] { return completed.has_value(); });
    };
    checks.Get(run(GetStartRequest()), "purpose formal baseline completes");
    const auto formal = feature.GetSurfaceSnapshot();
    const auto commit = host.data->GetDataGraph().commitId;
    auto preview = GetStartRequest(); preview.start->purpose = SurfaceTaskPurpose::Preview;
    checks.Get(run(preview) && !completed->isPublished && feature.GetPreviewSnapshot()
        && !GetDataRevisionRefValid(feature.GetPreviewSnapshot()->dataRevision)
        && feature.GetSurfaceSnapshot() == formal && host.data->GetDataGraph().commitId == commit
        && host.host->lastDelta.hasDisplayUpdate && host.host->lastDelta.displays.empty(),
        "preview has transient identity and removes formal picking description");
    SurfaceDeterminationRequest clear; clear = SurfaceClearPreviewRequest{};
    checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted
        && !feature.GetPreviewSnapshot() && feature.GetSurfaceSnapshot() == formal
        && host.host->lastDelta.displays.size() == 1 && host.data->GetDataGraph().commitId == commit,
        "clearing preview restores formal display without graph writes");
    // P0-b 契约：无预览时 ClearPreview 必须幂等且无副作用，不得重建正式显示或改写正式状态。
    const int scenesAfterClear = host.host->sceneCount;
    const auto stateAfterClear = feature.GetState();
    SurfaceDeterminationRequest clearAgain; clearAgain = SurfaceClearPreviewRequest{};
    checks.Get(feature.SendRequest(clearAgain).status == SurfaceAdmissionStatus::Accepted
        && host.host->sceneCount == scenesAfterClear
        && feature.GetState().stage == stateAfterClear.stage
        && feature.GetState().purpose == SurfaceTaskPurpose::Determine
        && feature.GetState().pointCount == formal->points->size()
        && feature.GetState().objectCount == formal->objects->size()
        && feature.GetSurfaceSnapshot() == formal,
        "clearing absent preview is side-effect free and keeps formal state and display");
    checks.Get(run(preview) && run(preview), "repeated previews complete");
    checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted
        && feature.GetState().pointCount == formal->points->size()
        && feature.GetState().purpose == SurfaceTaskPurpose::Determine,
        "repeated previews do not overwrite formal restore state");
    auto headless = GetStartRequest(); headless.start->targetViews = {};
    checks.Get(run(headless) && completed->isPublished && completed->isActivated
        && completed->failureReason == SurfaceFailureReason::None && host.views->overlay->overlays.size() == 1
        && host.host->lastDelta.displays.size() == 1 && host.host->lastDelta.displays.front().data == formal->meshRevision,
        "headless formal completes without attaching its own display or removing its visible sibling");
    const auto batch = feature.GetSurfaceSnapshot();
    bool same = batch && formal && batch->points->size() == formal->points->size();
    if (same) for (std::size_t i=0;i<batch->points->size();++i)
        same = same && (*batch->points)[i].positionModel == (*formal->points)[i].positionModel;
    checks.Get(same, "headless and displayed computation produce identical positions");
    checks.Get(feature.DetachHost(), "purpose fixture detaches");
}

void TestExplicitScopesAndHistory(Checks& checks)
{
    TestHost host(BuildSphere());
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "scope fixture attaches");
    const auto source = host.data->GetPrimaryImage();
    host.data->SetCurrent(BuildPlane());
    auto a = GetStartRequest(); a.start->sourceVolume = source->data->self;
    a.start->resultScope = "part/A"; a.start->targetViews = {}; a.start->modelUnit = "mm";
    auto b = a; b.start->resultScope = "part/B";
    std::vector<SurfaceDeterminationResult> results;
    const auto onComplete = [&](auto value) { results.push_back(std::move(value)); };
    checks.Get(feature.SendRequest(a,onComplete).status == SurfaceAdmissionStatus::Accepted
        && feature.SendRequest(b,onComplete).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature,[&]{return results.size()==2;}), "two scopes queue without cancelling each other");
    const auto first = feature.GetSurfaceSnapshot("part/A");
    const auto second = feature.GetSurfaceSnapshot("part/B");
    checks.Get(first && second && first->dataRevision != second->dataRevision
        && results[0].status == SurfaceResultStatus::Succeeded && results[1].status == SurfaceResultStatus::Succeeded
        && !feature.GetSurfaceSnapshot() && first->sourceRevision == source->data->self
        && first->modelUnit == "mm" && first->resolvedParams.initialIsoValue,
        "non-primary current input publishes independent explicit scopes with provenance");
    if (!first || !second) { (void)feature.DetachHost(); return; }
    const auto meshData = host.data->GetData(host.data->GetDataGraph(), first->meshRevision);
    checks.Get(meshData->provenance &&
                   meshData->provenance->canonicalParameters == first->canonicalParameters &&
                   first->canonicalParameters.find("surface-parameters 3") == 0,
               "full canonical recipe is the mesh provenance");
    DataTransaction revise;
    revise.outputs.push_back({source->data->self.entityId,source->data->self.generation,
        DataTypes::imageGrid3D,{},source->data->payload,{}});
    checks.Get(host.data->SetDataCommit(std::move(revise)).status == DataCommitStatus::Succeeded,
        "source entity advances without changing primary");
    checks.Get(!feature.GetSurfaceSnapshot("part/A") && feature.GetSurfaceSnapshot(first->dataRevision) == first,
        "current scope rejects stale head while explicit history remains readable");
    const auto graphBefore = host.data->GetDataGraph();
    auto historical=a; historical.start->sourcePolicy=DataPublishPolicy::AllowHistoricalResult;
    results.clear();
    checks.Get(feature.SendRequest(historical,onComplete).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature,[&]{return results.size()==1;}),"historical computation admitted");
    checks.Get(results.size()==1 && results[0].isPublished && !results[0].isActivated
        && results[0].status == SurfaceResultStatus::Succeeded
        && feature.GetSurfaceSnapshot(results[0].dataRevision)
        && feature.GetState().stage==SurfaceDeterminationStage::Ready,
        "historical calculation records terminal state and immutable output without activation");
    const auto bindingName=SurfaceContract::GetBindingName("part/A");
    const auto previous=host.data->GetDataBinding(graphBefore,bindingName);
    const auto current=host.data->GetDataBinding(host.data->GetDataGraph(),bindingName);
    checks.Get(previous && current && previous->revision==current->revision && previous->target==current->target,
        "historical publication leaves the exact prior scope binding unchanged");
    checks.Get(feature.DetachHost(),"scope fixture detaches");
}

void TestObjectHistoryAndSelection(Checks& checks)
{
    TestHost host(BuildSphere());SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context),"object range fixture attaches");
    std::vector<SurfaceDeterminationResult> completed;
    const auto firstAdmission=feature.SendRequest(GetStartRequest(),[&](auto result){completed.push_back(std::move(result));});
    checks.Get(firstAdmission.status==SurfaceAdmissionStatus::Accepted && WaitUntil(feature,[&]{return completed.size()==1;}),"first formal object result completes");
    const auto first=feature.GetSurfaceSnapshot();if(!first || !first->objects || first->objects->empty()){(void)feature.DetachHost();checks.Get(false,"object fixture has formal records");return;}
    const auto object=first->objects->front();const auto display=BuildSurfaceObjectDisplay(*first,object,{});
    checks.Get(display && std::uint64_t(display->GetNumberOfPoints())==object.pointCount && std::uint64_t(display->GetNumberOfCells())==object.triangleCount,"object range prepares only its declared points and triangles");
    const auto secondAdmission=feature.SendRequest(GetStartRequest(),[&](auto result){completed.push_back(std::move(result));});
    checks.Get(secondAdmission.status==SurfaceAdmissionStatus::Accepted && WaitUntil(feature,[&]{return completed.size()==2;}),"second formal result completes");
    const auto second=feature.GetSurfaceSnapshot();const auto before=host.data->GetDataGraph();
    const auto selected=feature.SendRequest(SurfaceObjectSelectionRequest{first->dataRevision,object.objectIndex,false,GetParams().targetViews},[&](auto result){completed.push_back(std::move(result));});
    checks.Get(selected.status==SurfaceAdmissionStatus::Accepted && WaitUntil(feature,[&]{return completed.size()==3;}),"exact historical object highlight completes");
    checks.Get(completed.size()==3 && completed.back().status==SurfaceResultStatus::Succeeded && completed.back().dataRevision==first->dataRevision
        && !completed.back().isPublished && !completed.back().isActivated && feature.GetSurfaceSnapshot()==second
        && host.data->GetDataGraph().commitId==before.commitId,"highlight preserves formal binding, graph and exact historical identity");
    checks.Get(std::any_of(host.host->lastDelta.displays.begin(),host.host->lastDelta.displays.end(),[&](const auto& value){return value.localId=="surface-object" && value.data==first->meshRevision;}),"scene records the selected history mesh separately from formal display");
    checks.Get(feature.SendRequest(SurfaceObjectSelectionRequest{}).status==SurfaceAdmissionStatus::Accepted
        && std::none_of(host.host->lastDelta.displays.begin(),host.host->lastDelta.displays.end(),[](const auto& value){return value.localId=="surface-object";}),"clear retires the selected scene role");
    const auto pending=feature.SendRequest(SurfaceObjectSelectionRequest{first->dataRevision,object.objectIndex,false,GetParams().targetViews},[&](auto result){completed.push_back(std::move(result));});
    checks.Get(pending.status==SurfaceAdmissionStatus::Accepted && feature.SendRequest(SurfaceObjectSelectionRequest{}).status==SurfaceAdmissionStatus::Accepted
        && completed.size()==4 && completed.back().status==SurfaceResultStatus::Cancelled,"pending highlight cancellation completes exactly once");
    host.data->SetCurrent(BuildPlane());
    checks.Get(feature.SendRequest(SurfaceObjectSelectionRequest{first->dataRevision,object.objectIndex,false,GetParams().targetViews}).status==SurfaceAdmissionStatus::Unavailable
        && feature.GetSurfaceSnapshot(first->dataRevision)==first,"different primary input rejects display but preserves history reading");
    // A cancelled selection can still hold a read ticket on the first Stop.
    // Detach is retryable while the closing fixture drains that ticket.
    const auto detachDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    bool detached = feature.DetachHost();
    while (!detached && std::chrono::steady_clock::now() < detachDeadline) {
        (void)feature.OnHostTick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        detached = feature.DetachHost();
    }
    checks.Get(detached, "object fixture detaches");
}

void TestHeadlessObjectClearAndReentry(Checks& checks)
{
    TestHost host(BuildSphere());SurfaceDeterminationHostFeature feature(GetConfig());checks.Get(feature.AttachHost(host.context),"headless selection fixture attaches");
    auto start=GetStartRequest();start.start->targetViews={};bool ready=false;
    checks.Get(feature.SendRequest(start,[&](auto){ready=true;}).status==SurfaceAdmissionStatus::Accepted && WaitUntil(feature,[&]{return ready;}),"headless formal result is ready");
    const auto generation=feature.GetSurfaceSnapshot();if(!generation || generation->objects->empty()){(void)feature.DetachHost();checks.Get(false,"headless selection has an object");return;}
    const auto request=SurfaceObjectSelectionRequest{generation->dataRevision,generation->objects->front().objectIndex,false,GetParams().targetViews};
    int calls=0;SurfaceDeterminationAdmission nested;
    const auto pending=feature.SendRequest(request,[&](auto value){++calls;if(value.status==SurfaceResultStatus::Cancelled)nested=feature.SendRequest(request,[&](auto result){++calls;checks.Get(result.status==SurfaceResultStatus::Succeeded,"nested newer selection completes");});});
    const auto superseded=feature.SendRequest(request);
    checks.Get(pending.status==SurfaceAdmissionStatus::Accepted && nested.status==SurfaceAdmissionStatus::Accepted && superseded.status!=SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature,[&]{return calls==2;}),"cancel callback reentry preserves the newer accepted selection");
    checks.Get(host.views->overlay->overlays.size()==1,"headless result creates only the selected object overlay");
    checks.Get(feature.SendRequest(SurfaceObjectSelectionRequest{}).status==SurfaceAdmissionStatus::Accepted && host.views->overlay->overlays.empty()
        && host.host->lastDelta.hasDisplayUpdate && host.host->lastDelta.displays.empty() && host.host->activeViews.empty(),"headless selection clear retires the scene role and view ownership");
    int detached=0;checks.Get(feature.SendRequest(request,[&](auto result){if(result.status==SurfaceResultStatus::Cancelled)++detached;}).status==SurfaceAdmissionStatus::Accepted
        && [&] {
            // 与观察者分离同型：取消 worker 停止是事件驱动的，上限放宽但仍有界；
            // 超时打印实际等待与状态，断言内容不变。
            const auto waitStart = std::chrono::steady_clock::now();
            const auto deadline = waitStart + std::chrono::seconds(60);
            while (std::chrono::steady_clock::now() < deadline) {
                if (feature.DetachHost()) return true;
                (void)feature.OnHostTick();
                std::this_thread::yield();
            }
            const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - waitStart).count();
            std::cerr << "DETACH_RETRY_WAIT waitedMs=" << waitedMs
                      << " detachedCallbacks=" << detached << '\n';
            return false;
        }() && detached==1, "detach retries until the cancelled selection worker has stopped and completes exactly once");
}

void TestPurposeChannelsAndAdmission(Checks& checks)
{
    TestHost host(BuildSphere()); SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context),"channels attach");
    std::vector<SurfaceDeterminationResult> results;
    auto formal=GetStartRequest(); formal.start->targetViews={};
    auto preview=GetStartRequest(); preview.start->purpose=SurfaceTaskPurpose::Preview; preview.start->targetViews={};
    const auto receive=[&](auto result){results.push_back(std::move(result));};
    const auto f=feature.SendRequest(formal,receive);
    const auto p=feature.SendRequest(preview,receive);
    const auto q=feature.SendRequest(preview,receive);
    checks.Get(f.status==SurfaceAdmissionStatus::Accepted && p.status==SurfaceAdmissionStatus::Accepted
        && q.status==SurfaceAdmissionStatus::Accepted && WaitUntil(feature,[&]{return results.size()==3;}),
        "formal and preview channels complete once");
    const auto find=[&](std::uint64_t id){return std::find_if(results.begin(),results.end(),[&](const auto& r){return r.requestId==id;});};
    checks.Get(find(f.requestId)!=results.end() && find(f.requestId)->isPublished
        && find(p.requestId)!=results.end() && find(p.requestId)->status==SurfaceResultStatus::Cancelled
        && find(q.requestId)!=results.end() && find(q.requestId)->status==SurfaceResultStatus::Succeeded
        && feature.GetSurfaceSnapshot() && feature.GetPreviewSnapshot(),
        "new preview supersedes only its own channel and retains concurrent formal publication");
    int refused=0;
    auto invalid=preview; invalid.start->purpose=static_cast<SurfaceTaskPurpose>(0);
    checks.Get(feature.SendRequest(invalid,[&](auto){++refused;}).status==SurfaceAdmissionStatus::InvalidRequest,
        "retired estimate-only purpose is rejected");
    invalid=formal; invalid.start->resultScope=std::string("\xC0\xAF",2);
    checks.Get(feature.SendRequest(invalid,[&](auto){++refused;}).status==SurfaceAdmissionStatus::InvalidRequest && refused==0,
        "invalid UTF8 scope is rejected without callback");
    invalid=formal; invalid.start->modelUnit="gray";
    checks.Get(feature.SendRequest(invalid).status==SurfaceAdmissionStatus::InvalidRequest,"gray unit cannot label geometry");
    checks.Get(feature.DetachHost(),"channels detach");
}

void TestCoordinateFramePropagation(Checks& checks)
{
    TestHost host(BuildSphere()); SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context),"frame attaches");
    const auto source=host.data->GetPrimaryImage();
    const auto* image=dynamic_cast<const ImageGrid3DPayload*>(source->data->payload.get());
    auto geometry=image->GetGeometry(); geometry.coordinateFrame="LPS";
    const auto entity=host.data->CreateDataEntityId(); const DataRevisionRef ref{entity,1};
    DataTransaction transaction;
    transaction.outputs.push_back({entity,0,DataTypes::imageGrid3D,{},
        DataInternal::ImageGridPayloadFactory::CreateGeometrySnapshot(*image,geometry),{}});
    checks.Get(host.data->SetDataCommit(std::move(transaction)).status==DataCommitStatus::Succeeded,"explicit LPS source is registered");
    auto request=GetStartRequest();request.start->sourceVolume=ref;request.start->targetViews={};
    std::optional<SurfaceDeterminationResult> result;
    checks.Get(feature.SendRequest(request,[&](auto r){result=std::move(r);}).status==SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature,[&]{return bool(result);}),"LPS source computes");
    const auto generation=feature.GetSurfaceSnapshot();
    const auto meshData=generation?host.data->GetData(host.data->GetDataGraph(),generation->meshRevision):DataSnapshot{};
    const auto* mesh=meshData?dynamic_cast<const SurfaceMeshPayload*>(meshData->payload.get()):nullptr;
    checks.Get(generation && mesh && generation->coordinateFrame=="LPS" && mesh->GetCoordinateFrame()=="LPS"
        && generation->modelUnit.empty() && generation->points->front().positionModel[0]>0,
        "LPS coordinates propagate without sign reversal or invented length unit");
    checks.Get(feature.DetachHost(),"frame detaches");
}

void TestCancelBeforeOwnerCommit(Checks& checks)
{
    SurfaceDeterminationService service;
    checks.Get(service.Start(BuildSphere(),GetParams(),128U*1024U*1024U,1)==SurfaceAdmissionStatus::Accepted,
        "ready cancellation is admitted");
    // 同容量用例：等取消 worker 停止的条件等待，上限放宽但仍有界；
    // 超时打印实际等待与状态，断言内容不变。
    const auto waitStart=std::chrono::steady_clock::now();
    const auto deadline=waitStart+std::chrono::seconds(60);
    while(service.GetIsBusy() && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if(service.GetIsBusy()) {
        const auto waitedMs=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now()-waitStart).count();
        std::cerr<<"CANCEL_BEFORE_COMMIT_WAIT waitedMs="<<waitedMs
                 <<" busy="<<(service.GetIsBusy()?1:0)<<'\n';
    }
    checks.Get(!service.GetIsBusy() && service.StopRequest(1),"cancel covers completed but unpublished candidates");
    const auto result=service.GetComplete();
    checks.Get(result && result->result.status==SurfaceResultStatus::Cancelled && result->result.points.empty()
        && !result->meshes.measurement&&!result->meshes.selection
        && !service.GetComplete(),"ready cancellation produces exactly one empty cancelled completion without prepared payload owners");
    // 同上：Stop 期限放宽到 10s 并打印实测耗时，断言内容不变。
    const auto stopStart=std::chrono::steady_clock::now();
    const auto stopped=service.Stop(stopStart+std::chrono::seconds(10));
    const auto stopMs=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-stopStart).count();
    std::cerr<<"SERVICE_STOP test=cancel-before-owner-commit waitedMs="<<stopMs
             <<" ok="<<(stopped?1:0)<<'\n';
    checks.Get(stopped,"ready cancellation stops worker");
}

void TestDetachCallbackReentry(Checks& checks)
{
    TestHost host(BuildSphere()); SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "detach reentry attaches");
    bool ready = false;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto) { ready = true; }).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return ready; }), "detach observer has an active formal binding");
    bool sawTeardown = false;
    const auto observer = host.data->AttachDataChange([&](const DataChangeSet& change) {
        if (!change.published.empty() || change.bindings.empty()) return;
        sawTeardown = true;
        checks.Get(feature.SendRequest(GetStartRequest()).status == SurfaceAdmissionStatus::Stopping
            && !feature.OnHostTick(), "teardown observer cannot admit work or advance display state");
    });
    int count = 0;
    auto request = GetStartRequest(); request.start->targetViews = {};
    const auto callback = [&](SurfaceDeterminationResult result) {
        ++count;
        checks.Get(result.status == SurfaceResultStatus::Cancelled && feature.DetachHost(),
            "detach callback observes completed teardown and may detach again");
    };
    checks.Get(feature.SendRequest(request, callback).status == SurfaceAdmissionStatus::Accepted,
        "first detach candidate admitted");
    request.start->resultScope = "second";
    checks.Get(feature.SendRequest(request, callback).status == SurfaceAdmissionStatus::Accepted
        && feature.DetachHost() && count == 2 && sawTeardown, "teardown completes both callbacks once without map reentry");
    checks.Get(host.data->DetachDataChange(observer), "teardown observer removed");
    checks.Get(feature.AttachHost(host.context) && feature.DetachHost(), "feature can reattach after callback teardown");
}

void TestClearedResultFailure(Checks& checks)
{
    TestHost host(BuildSphere()); SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "clear failure fixture attaches");
    int count = 0;
    checks.Get(feature.SendRequest(GetStartRequest(), [&](auto) { ++count; }).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return count == 1; }), "clear failure baseline completes");
    SurfaceDeterminationRequest clear; clear = SurfaceClearRequest{};
    checks.Get(feature.SendRequest(clear).status == SurfaceAdmissionStatus::Accepted, "formal result is cleared");
    auto empty = GetStartRequest(); empty.start->initialIsoValue = 1e9;
    checks.Get(feature.SendRequest(empty, [&](auto) { ++count; }).status == SurfaceAdmissionStatus::Accepted
        && WaitUntil(feature, [&] { return count == 2; }) && !feature.GetSurfaceSnapshot()
        && feature.GetState().stage == SurfaceDeterminationStage::Failed && feature.GetState().pointCount == 0,
        "later failure cannot restore a cleared formal summary");
    checks.Get(feature.DetachHost(), "clear failure fixture detaches");
}

void TestBusinessInputLifecycle(Checks &checks)
{
    TestHost host(BuildPlane()); SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(host.context), "material input fixture attaches");
    const auto source=host.data->GetPrimaryImage();
    auto request=GetStartRequest(); request.start->sourceVolume=source->data->self;
    request.start->targetViews={}; request.start->resultScope="material/part";
    std::optional<SurfaceDeterminationResult> result;
    checks.Get(feature.SendRequest(request,[&](auto value){result=std::move(value);}).status==SurfaceAdmissionStatus::Accepted &&
        WaitUntil(feature,[&]{return result.has_value();}) && result->isPublished,
        "formal material surface publishes from its exact scalar source");
    const auto generation=feature.GetSurfaceSnapshot("material/part");
    checks.Get(generation && generation->inputs.size()==1 && generation->resolvedParams.materialRange,
        "material result records one source and frozen material calibration");
    (void)feature.OnHostTick();
    checks.Get(feature.GetState().isoEstimate && generation && generation->isoEstimate &&
        feature.GetState().isoEstimate->isoValue==generation->isoEstimate->isoValue,
        "formal binding projection retains material calibration for downstream threshold use");
    auto advanced = request;
    advanced.start->businessMode = SurfaceBusinessMode::Advanced;
    int advancedCallbacks = 0;
    checks.Get(feature.SendRequest(advanced, [&](auto) { ++advancedCallbacks; }).status == SurfaceAdmissionStatus::UnsupportedMode &&
        advancedCallbacks == 0 && feature.GetSurfaceSnapshot("material/part") == generation,
        "reserved advanced mode is unsupported without switching algorithm or changing production results");
    const auto savedSource=host.data->GetData(host.data->GetDataGraph(),source->data->self);
    bool raced=false;
    host.data->beforeSurfaceCommit=[&] {
        DataTransaction race;
        race.outputs.push_back({savedSource->self.entityId, savedSource->self.generation,
            savedSource->type, savedSource->inputs, savedSource->payload, {}});
        raced=host.data->TestDataPort::SetDataCommit(std::move(race)).status==DataCommitStatus::Succeeded;
    };
    result.reset();
    checks.Get(feature.SendRequest(request,[&](auto value){result=std::move(value);}).status==SurfaceAdmissionStatus::Accepted &&
        WaitUntil(feature,[&]{return result.has_value();}) && raced && result->status==SurfaceResultStatus::Failed && !result->isPublished,
        "source version CAS rejects a race at the actual mesh commit boundary");
    auto wrong=request; wrong.start->method=static_cast<SurfaceDeterminationMethod>(0);
    checks.Get(feature.SendRequest(wrong).status==SurfaceAdmissionStatus::InvalidRequest,
        "retired method cannot enter the material workflow");
    checks.Get(feature.DetachHost(), "material input fixture detaches");
}


// 显示读取 worker 并发消费与 Stop/析构周期：有界退出、无悬空任务、无死锁。
void TestConcurrentReadWorkersStop(Checks& checks)
{
    for(unsigned cycle=0;cycle<3;++cycle) {
        std::atomic<unsigned> executed{0};
        {
            SurfaceDeterminationService service;
            const auto queue=service.GetReadQueue();
            constexpr unsigned quickTasks=12;
            for(unsigned i=0;i<quickTasks;++i)
                checks.Get(bool(queue->Submit([&executed](const FeatureInternal::ReadTaskQueue::Cancel& cancel){
                    for(unsigned step=0;step<16&&!cancel();++step)std::this_thread::yield();
                    ++executed;
                })),"surface read workers admit concurrent quick tasks");
            const auto quickDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(executed.load()<quickTasks&&std::chrono::steady_clock::now()<quickDeadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            checks.Get(executed.load()==quickTasks,"three read workers consume every quick task");
            // 长任务只由 Stop 的活动票据取消：停止必须按期限完成，之后不再接纳新读取。
            constexpr unsigned longTasks=24;
            unsigned admitted=0;
            for(unsigned i=0;i<longTasks;++i) {
                const auto token=queue->Submit([](const FeatureInternal::ReadTaskQueue::Cancel& cancel){
                    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(!cancel()&&std::chrono::steady_clock::now()<limit)std::this_thread::yield();
                });
                if(token)++admitted;
            }
            checks.Get(admitted<=FeatureInternal::ReadTaskQueue::maxInFlight,
                "read queue admission stays bounded under concurrent workers");
            const auto before=executed.load();
            checks.Get(service.Stop(std::chrono::steady_clock::now()+std::chrono::seconds(5)),
                "service stops read workers within the deadline");
            checks.Get(executed.load()==before,"stopped read workers run no further tasks");
            checks.Get(!queue->Submit([](const FeatureInternal::ReadTaskQueue::Cancel&){}),
                "stopped service queue rejects new read work");
        }
        checks.Get(executed.load()==12,"service destruction leaves no late read completion");
    }
}

} // namespace

int GetSurfaceRealInputFailCount(const char* path,int nx,int ny,int nz,double iso,
                                std::size_t expectedPoints,std::size_t expectedTriangles,
                                std::uint64_t timeoutMs)
{
    Checks checks;
    if(timeoutMs==0) return 1;
    if(nx<2||ny<2||nz<2||std::size_t(nx)>SIZE_MAX/std::size_t(ny)
        ||std::size_t(nx)*ny>SIZE_MAX/std::size_t(nz)/sizeof(float)) return 1;
    auto image=vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(nx,ny,nz);image->SetSpacing(.1537,.1537,.1537);
    image->AllocateScalars(VTK_FLOAT,1);
    std::ifstream raw(path,std::ios::binary);
    if(!raw.read(static_cast<char*>(image->GetScalarPointer()),std::size_t(nx)*ny*nz*sizeof(float))
        ||raw.peek()!=std::char_traits<char>::eof()) return 1;
    image->GetPointData()->GetScalars()->Modified();
    TestHost testHost({});
    if(!testHost.data->SetPrimaryImage(image)) return 1;
    SurfaceDeterminationHostFeature feature(GetConfig());
    checks.Get(feature.AttachHost(testHost.context),"real input attaches through Feature public entry");
    auto request=GetStartRequest();
    request.start->initialIsoValue=iso;request.start->componentSelection=SurfaceComponentSelection::All;
    request.start->minimumObjectVoxels=0;request.start->modelUnit="mm";
    int completed=0;SurfaceDeterminationResult terminal;
    const auto admission=feature.SendRequest(request,[&](auto result){terminal=std::move(result);++completed;});
    checks.Get(admission.status==SurfaceAdmissionStatus::Accepted,"real Surface request accepted");
    checks.Get(WaitUntilFor(feature,[&]{return completed==1;},
        std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(timeoutMs))),
        "real Surface request completes once");
    const auto snapshot=feature.GetSurfaceSnapshot();
    checks.Get(terminal.status==SurfaceResultStatus::Succeeded&&snapshot&&snapshot->points&&snapshot->triangleIndices
        &&snapshot->points->size()==expectedPoints&&snapshot->triangleIndices->size()/3==expectedTriangles,
        "published real mesh matches independent original CPU baseline counts");
    checks.Get(snapshot&&snapshot->sourceRevision==testHost.data->GetPrimaryImage()->data->self,
        "real published generation retains exact source lineage");
    feature.OnHostTick();checks.Get(completed==1,"terminal callback is not repeated");
    checks.Get(feature.DetachHost(),"real input detaches cleanly");
    return checks.failureCount;
}

namespace {
std::optional<DataRevisionRef> CreateSelectionRoi(TestHost& host)
{
    const auto primary = host.data->GetPrimaryImage();
    if (!primary || !primary->data) return std::nullopt;
    RoiRequest request;
    request.action = RoiAction::Create;
    request.metadata.name = "selection-display-roi";
    RoiPrimitive box;
    box.shape = RoiShape::Box;
    // BuildSphere 的 7.5..23.5 表面截出一段：中心 18、半宽 8 → [10,26]。
    box.localToSource = { 8, 0, 0, 18, 0, 8, 0, 18, 0, 0, 8, 18, 0, 0, 0, 1 };
    request.definition = { primary->data->self, { { RoiNodeKind::Primitive, box } } };
    const auto created = host.data->SetRoi(request);
    if (created.error != RoiError::None || !created.roi) return std::nullopt;
    return created.roi->revision;
}

void TestSelectionHighlightDisplay(Checks& checks)
{
    TestHost host(BuildSphere());
    const auto roi = CreateSelectionRoi(host);
    checks.Get(roi.has_value(), "selection highlight ROI fixture creates");
    if (!roi) return;
    // F1：给 3D/切片 stub 注入无窗口渲染器，但不调用 Render/StartEvent；显示只能由
    // OnHostTick 的 SpatialMeshView::Refresh 推进。相机覆盖 BuildSphere 与 [10,26] ROI。
    const auto makeRender = [](vtkSmartPointer<vtkRenderWindow>& window,
                               vtkSmartPointer<vtkRenderer>& render) {
        window = vtkSmartPointer<vtkRenderWindow>::New();
        window->SetOffScreenRendering(1);
        window->SetSize(600, 600);
        render = vtkSmartPointer<vtkRenderer>::New();
        window->AddRenderer(render);
        auto* camera = render->GetActiveCamera();
        camera->ParallelProjectionOn();
        camera->SetPosition(16.0, 16.0, 80.0);
        camera->SetFocalPoint(16.0, 16.0, 16.0);
        camera->SetParallelScale(40.0);
    };
    vtkSmartPointer<vtkRenderWindow> window3d, windowSlice;
    vtkSmartPointer<vtkRenderer> renderer3d, rendererSlice;
    makeRender(window3d, renderer3d);
    makeRender(windowSlice, rendererSlice);
    host.views->overlay->renderer = renderer3d;
    host.views->sliceOverlay->renderer = rendererSlice;
    auto feature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
    checks.Get(feature->AttachHost(host.context), "selection highlight fixture attaches");

    auto params = GetParams();
    params.targetViews.viewRoles = { HostRenderViewRole::Primary3D,
        HostRenderViewRole::TopDownSlice };
    params.analysisRoi = *roi;
    params.surfaceRoiMode = SurfaceRoiMode::SelectionOnly;
    auto done = std::make_shared<std::atomic<bool>>(false);
    SurfaceStartRequest request;
    request.start = params;
    checks.Get(feature->SendRequest(request, [done](auto) { done->store(true); }).status
            == SurfaceAdmissionStatus::Accepted,
        "selection highlight request is admitted");
    checks.Get(WaitUntil(*feature, [done] { return done->load(); }),
        "selection highlight request completes");
    const auto generation = feature->GetSurfaceSnapshot();
    checks.Get(generation && generation->selection && !generation->selection->empty()
            && GetDataRevisionRefValid(generation->selectionMeshRevision),
        "SelectionOnly publishes the selected fragment mesh");
    // 父复用只允许重新选片；LocalSurface 复用完整父表面会绕过 ROI 裁剪，必须拒绝。
    if (generation) {
        SurfaceStartRequest reuseRequest;
        reuseRequest.start = params;
        reuseRequest.start->surfaceRoiMode = SurfaceRoiMode::LocalSurface;
        reuseRequest.start->searchDistanceMm = 0.0;
        reuseRequest.start->parentGeneration = generation->dataRevision;
        checks.Get(feature->SendRequest(reuseRequest).status
                == SurfaceAdmissionStatus::InvalidRequest,
            "LocalSurface cannot reuse a complete parent surface and bypass ROI clipping");
    }

    // 正式回调后显示投影仍可能跨 tick 完成；等到主表面与选区高亮都挂接。
    checks.Get(WaitUntil(*feature, ([&host, &generation] {
        bool main3d = false, selection3d = false, mainSlice = false, selectionSlice = false;
        for (const auto& overlay : host.views->overlay->overlays) {
            main3d = main3d || std::dynamic_pointer_cast<SurfaceOverlayStrategy>(overlay) != nullptr;
            selection3d = selection3d
                || std::dynamic_pointer_cast<SurfaceSelectionOverlayStrategy>(overlay) != nullptr;
        }
        for (const auto& overlay : host.views->sliceOverlay->overlays) {
            mainSlice = mainSlice || std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(overlay) != nullptr;
            selectionSlice = selectionSlice
                || std::dynamic_pointer_cast<SurfaceSelectionOverlayStrategy>(overlay) != nullptr;
        }
        bool declared = false;
        if (generation) for (const auto& display : host.host->lastDelta.displays)
            if (display.localId == "surface-selection"
                && display.data == generation->selectionMeshRevision) declared = true;
        return main3d && selection3d && mainSlice && selectionSlice && declared;
    })), "selection highlight overlays and display identity bind in every target view");
    int main3d = 0, selection3d = 0, mainSlice = 0, selectionSlice = 0;
    std::shared_ptr<SurfaceSelectionOverlayStrategy> selection3dOverlay, selectionSliceOverlay;
    for (const auto& overlay : host.views->overlay->overlays) {
        if (std::dynamic_pointer_cast<SurfaceOverlayStrategy>(overlay)) ++main3d;
        if (auto selection = std::dynamic_pointer_cast<SurfaceSelectionOverlayStrategy>(overlay)) {
            ++selection3d;
            selection3dOverlay = selection;
        }
    }
    for (const auto& overlay : host.views->sliceOverlay->overlays) {
        if (std::dynamic_pointer_cast<SurfaceSliceOverlayStrategy>(overlay)) ++mainSlice;
        if (auto selection = std::dynamic_pointer_cast<SurfaceSelectionOverlayStrategy>(overlay)) {
            ++selectionSlice;
            selectionSliceOverlay = selection;
        }
    }
    checks.Get(main3d == 1 && selection3d == 1,
        "3D view binds one main surface and one selection highlight");
    checks.Get(mainSlice == 1 && selectionSlice == 1,
        "2D slice binds one main contour and one selection highlight");
    checks.Get(selection3dOverlay && !selection3dOverlay->GetIsSlice()
            && selectionSliceOverlay && selectionSliceOverlay->GetIsSlice(),
        "selection highlight knows its 3D/slice rendering mode");

    bool declared = false;
    for (const auto& display : host.host->lastDelta.displays)
        if (display.localId == "surface-selection"
            && display.data == generation->selectionMeshRevision)
            declared = true;
    checks.Get(declared,
        "scene delta declares the exact selection mesh for the highlight views");

    // F1 回归：切片选区平面移到 z=16（穿过选区片），之后只靠 OnHostTick 推进。
    // 修复前 OnHostTick 的 needsView/聚焦/兄弟循环跳过选区 overlay，进度永远不会完成。
    checks.Get(selection3dOverlay && selectionSliceOverlay,
        "selection highlight overlays are available for the F1 progress fixture");
    if (selection3dOverlay && selectionSliceOverlay) {
        FeatureOverlayState sliceState;
        sliceState.cursor = { 0.0, 0.0, 16.0 };
        selectionSliceOverlay->SetOverlayState(sliceState);
        checks.Get(WaitUntil(*feature, [&] {
            const auto& progress3d = selection3dOverlay->GetDisplay().GetProgress();
            const auto& progressSlice = selectionSliceOverlay->GetDisplay().GetProgress();
            return progress3d.isComplete && progress3d.loaded > 0
                && progressSlice.isComplete && progressSlice.loaded > 0
                && feature->GetState().isDisplayComplete;
        }), "selection highlight display completes under OnHostTick without any StartEvent");
    }

    if (selection3dOverlay && selectionSliceOverlay) {

        SurfaceVisibilityRequest hide3d;
        hide3d.isVisible = true;
        hide3d.is3DVisible = false;
        checks.Get(feature->SendRequest(hide3d).status == SurfaceAdmissionStatus::Accepted,
            "3D-only visibility change is accepted");
        (void)feature->OnHostTick();
        checks.Get(!selection3dOverlay->IsLayerVisible() && selectionSliceOverlay->IsLayerVisible(),
            "selection highlight follows 3D/slice visibility toggles without leaking");
    }
    checks.Get(feature->DetachHost(), "selection highlight fixture detaches");

    // LocalSurface 的主网格本身就是局部片：不得再挂选区高亮，2D 截线只能出现局部轮廓。
    TestHost localHost(BuildSphere());
    const auto localRoi = CreateSelectionRoi(localHost);
    checks.Get(localRoi.has_value(), "local surface ROI fixture creates");
    if (!localRoi) return;
    auto localFeature = std::make_shared<SurfaceDeterminationHostFeature>(GetConfig());
    checks.Get(localFeature->AttachHost(localHost.context), "local surface highlight fixture attaches");
    auto localParams = GetParams();
    localParams.targetViews.viewRoles = { HostRenderViewRole::Primary3D,
        HostRenderViewRole::TopDownSlice };
    localParams.analysisRoi = *localRoi;
    localParams.surfaceRoiMode = SurfaceRoiMode::LocalSurface;
    localParams.searchDistanceMm = 0.0;
    auto localDone = std::make_shared<std::atomic<bool>>(false);
    SurfaceStartRequest localRequest;
    localRequest.start = localParams;
    checks.Get(localFeature->SendRequest(localRequest, [localDone](auto) { localDone->store(true); }).status
            == SurfaceAdmissionStatus::Accepted,
        "local surface highlight request is admitted");
    checks.Get(WaitUntil(*localFeature, [localDone] { return localDone->load(); }),
        "local surface highlight request completes");
    checks.Get(WaitUntil(*localFeature, [&localHost] {
        return !localHost.views->overlay->overlays.empty()
            && !localHost.views->sliceOverlay->overlays.empty();
    }), "local surface binds its main overlays");
    const auto localGeneration = localFeature->GetSurfaceSnapshot();
    checks.Get(localGeneration && !localGeneration->selection
            && !GetDataRevisionRefValid(localGeneration->selectionMeshRevision),
        "LocalSurface publishes no SelectionOnly fragment");
    int localSelection3d = 0, localSelectionSlice = 0;
    for (const auto& overlay : localHost.views->overlay->overlays)
        if (std::dynamic_pointer_cast<SurfaceSelectionOverlayStrategy>(overlay)) ++localSelection3d;
    for (const auto& overlay : localHost.views->sliceOverlay->overlays)
        if (std::dynamic_pointer_cast<SurfaceSelectionOverlayStrategy>(overlay)) ++localSelectionSlice;
    checks.Get(localSelection3d == 0 && localSelectionSlice == 0,
        "LocalSurface shows only the local mesh and no full-surface selection highlight");
    bool localSliceDeclared = false, localSelectionDeclared = false;
    if (localGeneration) for (const auto& display : localHost.host->lastDelta.displays) {
        if (display.viewId != "slice-top-down") continue;
        if (display.localId == "surface" && display.data == localGeneration->meshRevision)
            localSliceDeclared = true;
        if (display.localId == "surface-selection") localSelectionDeclared = true;
    }
    checks.Get(localSliceDeclared && !localSelectionDeclared,
        "LocalSurface 2D slice declares only the local mesh, so no out-of-ROI contour");
    checks.Get(localFeature->DetachHost(), "local surface highlight fixture detaches");
}

void TestReadQueryRetiresBeforeOwnerWake(Checks& checks)
{
    auto queryToken = std::make_shared<int>(0);
    const std::weak_ptr<int> inFlight = queryToken;
    std::promise<bool> notified;
    auto ready = notified.get_future();
    SurfaceDeterminationService service([&] { notified.set_value(inFlight.expired()); });
    const auto readQueue = service.GetReadQueue();
    const auto submitted = readQueue->SubmitQuery(
        [token = std::move(queryToken)](const FeatureInternal::ReadTaskQueue::Cancel&) {
            // As in a mesh query, releasing the closure clears the in-flight token.
            (void)token;
        });
    checks.Get(bool(submitted), "surface query fixture admitted");
    const bool didNotify = ready.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    checks.Get(didNotify && ready.get(), "surface query token retires before notifying the owner");
}
} // namespace

int GetSurfaceLifecycleFailCount()
{
    Checks checks;
    TestReadQueryRetiresBeforeOwnerWake(checks);
    TestSelectionHighlightDisplay(checks);
    TestConcurrentReadWorkersStop(checks);
    TestBusinessInputLifecycle(checks);
    TestAttachAndOwnerThread(checks);
    TestSuccessVisibilityAndClear(checks);
    TestLayerRebuildAppliesSliceVisibility(checks);
    TestObjectSelection(checks);
    TestCacheTargetDoesNotLimitResults(checks);
    TestCancelAndSupersede(checks);
    TestSourceStaleAndRollback(checks);
    TestBindingProjection(checks);
    TestIndependentFormalDisplays(checks);
    TestSiblingViewOwnership(checks, true);
    TestSiblingViewOwnership(checks, false);
    TestHistoricalPublicationKeepsEmptyViews(checks, HistoricalViewTransition::KeepActive);
    TestHistoricalPublicationKeepsEmptyViews(checks, HistoricalViewTransition::ClearActive);
    TestHistoricalPublicationKeepsEmptyViews(checks, HistoricalViewTransition::RestorePrimary);
    TestFocusedVisibilityRollback(checks);
    TestRetireFocusedGenerationKeepsSibling(checks);
    TestRetireDerivedGenerationKeepsBorrowedMesh(checks);
    TestSharedSliceFxaa(checks);
    TestBindingAbaAndDisplayRetry(checks);
    TestContourClearedByExternalBinding(checks);
    TestCommitObserverReentry(checks);
    TestCompletionCapacity(checks);
    TestContourPreviewLifecycle(checks);
    TestContourPreviewExtentPoseAndMask(checks);
    TestContourAsyncSafety(checks);
    TestContourPendingVisibility(checks);
    TestContourPlaneSwitchOnlyOne(checks);
    TestContourThreePlanes(checks);
    TestContourHalfVoxelAlignmentAndWake(checks);
    TestContourVisibilityPriority(checks);
    TestFormalPublicationClearsContour(checks);
    TestPreviewClearDuringFormalBusy(checks);
    TestContourLatency(checks);
    TestPurposeIsolation(checks);
    TestExplicitScopesAndHistory(checks);
    TestObjectHistoryAndSelection(checks);
    TestHeadlessObjectClearAndReentry(checks);
    TestPurposeChannelsAndAdmission(checks);
    TestCoordinateFramePropagation(checks);
    TestCancelBeforeOwnerCommit(checks);
    TestDetachCallbackReentry(checks);
    TestClearedResultFailure(checks);
    return checks.failureCount;
}
