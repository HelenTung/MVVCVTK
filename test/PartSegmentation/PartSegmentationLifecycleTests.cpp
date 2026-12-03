// 测试用途：验证分割请求的启动、取消、超时、预算、回调和编辑提交生命周期。
#include "PartSegmentationTestCases.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "../TestDataPort.h"

#include "App/Services/FeatureViewService.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/PartCaptureGuard.h"

#include "Host/PartSegmentationHostFeature.h"
#include "Interaction/InteractionControllerAccess.h"
#include "Render/Contracts/OverlayService.h"
#include "Services/PartSegmentationService.h"

#include <vtkImageData.h>
#include <vtkRenderWindow.h>
#include <vtkActor.h>
#include <vtkCellData.h>
#include <vtkMapper.h>
#include <vtkDataArray.h>
#include <vtkImageResliceMapper.h>
#include <vtkImageSlice.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkSOADataArrayTemplate.h>
#include <vtkSmartPointer.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <functional>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

bool GetCaseResult(const bool passed, const std::string_view name)
{
    std::cout << (passed ? "[PASS] " : "[FAIL] ") << name << '\n';
    return passed;
}

class OverlayStub final : public OverlayService {
public:
    bool AttachOverlay(
        std::shared_ptr<FeatureOverlay> overlay) override
    {
        if (!overlay || m_failNextAttach) {
            m_failNextAttach = false;
            return false;
        }
        m_overlays.push_back(std::move(overlay));
        ++m_attachCount;
        return true;
    }

    void RemoveOverlay(
        std::shared_ptr<FeatureOverlay> overlay) noexcept override
    {
        const auto found = std::find(
            m_overlays.begin(), m_overlays.end(), overlay);
        if (found == m_overlays.end()) return;
        m_overlays.erase(found);
        ++m_removeCount;
    }

    void ClearOverlays() noexcept override
    {
        m_removeCount += static_cast<int>(m_overlays.size());
        m_overlays.clear();
    }

    void SetFailNextAttach() noexcept { m_failNextAttach = true; }
    std::size_t GetOverlayCount() const noexcept
    {
        return m_overlays.size();
    }
    std::shared_ptr<FeatureOverlay> GetLastOverlay() const noexcept
    {
        return m_overlays.empty() ? nullptr : m_overlays.back();
    }
    int GetAttachCount() const noexcept { return m_attachCount; }
    int GetRemoveCount() const noexcept { return m_removeCount; }
    double GetMaxSurfaceLabel() const
    {
        if (m_overlays.empty()) return 0;
        vtkNew<vtkRenderer> renderer;
        const auto& overlay = m_overlays.back();
        overlay->AttachRenderer(renderer);
        auto* props = renderer->GetViewProps(); props->InitTraversal();
        auto* actor = vtkActor::SafeDownCast(props->GetNextProp());
        auto* data = actor && actor->GetMapper() ? actor->GetMapper()->GetInput() : nullptr;
        auto* scalars = data && data->GetCellData() ? data->GetCellData()->GetScalars() : nullptr;
        const auto maximum = scalars && scalars->GetNumberOfTuples() ? scalars->GetRange()[1] : 0;
        overlay->DetachRenderer(renderer);
        return maximum;
    }
    const void* GetLabelPointer() const
    {
        if (m_overlays.empty()) return nullptr;
        vtkNew<vtkRenderer> renderer;
        const auto& overlay = m_overlays.back();
        overlay->AttachRenderer(renderer);
        auto* props = renderer->GetViewProps();
        props->InitTraversal();
        auto* slice = vtkImageSlice::SafeDownCast(props->GetNextProp());
        auto* mapper = slice
            ? vtkImageResliceMapper::SafeDownCast(slice->GetMapper())
            : nullptr;
        auto* image = mapper
            ? vtkImageData::SafeDownCast(mapper->GetInput())
            : nullptr;
        const void* pointer = image ? image->GetScalarPointer() : nullptr;
        overlay->DetachRenderer(renderer);
        return pointer;
    }

private:
    std::vector<std::shared_ptr<FeatureOverlay>> m_overlays;
    int m_attachCount = 0;
    int m_removeCount = 0;
    bool m_failNextAttach = false;
};

class FeatureViewStub final : public FeatureViewService {
public:
    bool SetInteracting(const InteractionSource&, bool) override
    {
        return true;
    }

    std::optional<std::array<double, 16>> GetModelToWorld() const override
    {
        return std::nullopt;
    }

    std::optional<std::array<double, 3>> GetWorldPosition(
        const std::array<double, 3>&) const override
    {
        return std::nullopt;
    }

    std::optional<RenderInputStamp> GetRenderInputStamp() const override
    {
        return m_stamp;
    }

    bool AttachRenderEffect(std::shared_ptr<RenderEffect>) override
    {
        return true;
    }

    bool DetachRenderEffect(const RenderEffect*) override
    {
        return true;
    }

    bool SetRenderNeeded() override
    {
        ++m_renderNeededCount;
        return true;
    }

    int GetRenderNeededCount() const noexcept { return m_renderNeededCount; }

    void SetInputStamp(const RenderInputStamp stamp) noexcept
    {
        m_stamp = stamp;
    }

private:
    std::optional<RenderInputStamp> m_stamp;
    int m_renderNeededCount = 0;
};

class ViewDirectoryStub final : public FeatureViewDirectory {
public:
    ViewDirectoryStub()
        : m_views{
            { "part-primary", HostRenderViewRole::Primary3D },
            { "part-top", HostRenderViewRole::TopDownSlice },
            { "part-front", HostRenderViewRole::FrontBackSlice },
            { "part-left", HostRenderViewRole::LeftRightSlice }
        }
    {
        for (const auto& view : m_views) {
            m_overlays.emplace(
                view.id, std::make_shared<OverlayStub>());
            m_featureViews.emplace(
                view.id, std::make_shared<FeatureViewStub>());
        }
    }

    std::vector<HostFeatureView> GetViews(
        const HostViewTargets& targets) const override
    {
        std::vector<HostFeatureView> selected;
        for (const auto& view : m_views) {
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
        const std::string& viewId) const override
    {
        const auto found = m_featureViews.find(viewId);
        return found != m_featureViews.end() ? found->second : nullptr;
    }

    std::shared_ptr<OverlayService> GetOverlayPort(
        const std::string& viewId) const override
    {
        return GetOverlay(viewId);
    }

    std::optional<HostInputView> GetInputView(
        const HostViewTarget& target) const override
    {
        if (!m_pickRenderer) return std::nullopt;
        HostInputView view;
        view.view.id = target.viewId;
        view.view.role = HostRenderViewRole::Primary3D;
        view.renderer = m_pickRenderer;
        return view;
    }

    void SetPickRenderer(vtkRenderer* renderer) noexcept
    {
        m_pickRenderer = renderer;
    }

    std::shared_ptr<OverlayStub> GetOverlay(
        const std::string& viewId) const
    {
        const auto found = m_overlays.find(viewId);
        return found != m_overlays.end() ? found->second : nullptr;
    }

    std::size_t GetOverlayCount() const noexcept
    {
        std::size_t count = 0;
        for (const auto& item : m_overlays) {
            count += item.second->GetOverlayCount();
        }
        return count;
    }

    int GetRenderNeededCount(const std::string& viewId) const
    {
        const auto found = m_featureViews.find(viewId);
        return found != m_featureViews.end()
            ? found->second->GetRenderNeededCount() : 0;
    }

    void SetInputStamp(const RenderInputStamp stamp) const
    {
        for (const auto& item : m_featureViews) {
            item.second->SetInputStamp(stamp);
        }
    }

    void ClearFeaturePort(const std::string& viewId)
    {
        m_featureViews.erase(viewId);
    }

private:
    std::vector<HostFeatureView> m_views;
    std::unordered_map<std::string, std::shared_ptr<OverlayStub>> m_overlays;
    std::unordered_map<std::string, std::shared_ptr<FeatureViewStub>>
        m_featureViews;
    vtkRenderer* m_pickRenderer = nullptr;
};

class HostControlStub final : public FeatureHostControl {
public:
    bool AttachInput(HostInputBinding value) override
    {
        ++attachInputCalls;
        if (throwOnAttachInput) throw std::runtime_error("attach input injection");
        if (!attachInputAccepted) return false;
        binding = std::move(value);
        return true;
    }
    bool DetachInput(std::string_view) override
    {
        ++detachInputCalls;
        if (!detachInputAccepted) return false;
        binding = {};
        return true;
    }
    bool GetSemanticTargetValid(const HostSemanticTarget&) const override
    {
        return isSemanticTargetValid;
    }
    std::optional<HostSemanticTarget> GetDisplayTarget(
        const std::string& viewId, const std::string&) const override
    {
        if (!displayTarget || displayTarget->display.viewId != viewId)
            return std::nullopt;
        return displayTarget;
    }
    std::uint64_t GetAttachmentId() const noexcept override
    {
        return attachmentId;
    }
    HostInputBinding binding;
    std::optional<HostSemanticTarget> displayTarget;
    // A real Host assigns a non-zero attachmentId; B4 rejects zero ids.
    std::uint64_t attachmentId = 1;
    bool isSemanticTargetValid = false;
    bool attachInputAccepted = true;
    bool detachInputAccepted = true;
    bool throwOnAttachInput = false;
    int attachInputCalls = 0;
    int detachInputCalls = 0;

    bool SetActiveViews(
        const std::vector<std::string>& viewIds) override
    {
        if (m_failSetActiveViews) return false;
        m_activeViews = viewIds;
        ++m_setActiveCount;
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
        if (m_isSceneRejected || delta.requestId == 0
            || delta.viewIds.empty()) return false;
        m_sceneDeltas.push_back(std::move(delta));
        return true;
    }

    void SetSceneRejected(const bool isRejected) noexcept
    {
        m_isSceneRejected = isRejected;
    }

    std::size_t GetSceneDeltaCount() const noexcept
    {
        return m_sceneDeltas.size();
    }

    const FeatureSceneDelta& GetLastSceneDelta() const { return m_sceneDeltas.back(); }

    bool SendOwnerComplete(
        std::function<void()> complete) override
    {
        if (!complete) return false;
        ++m_ownerCompleteCount;
        if (m_deferOwnerCompletes) {
            m_ownerCompletes.push_back(std::move(complete));
        }
        else {
            complete();
        }
        return true;
    }

    void SetFailActiveViews(const bool fail) noexcept
    {
        m_failSetActiveViews = fail;
    }

    const std::vector<std::string>& GetActiveViews() const noexcept
    {
        return m_activeViews;
    }

    int GetOwnerCompleteCount() const noexcept
    {
        return m_ownerCompleteCount;
    }

    void SetDeferOwnerCompletes(const bool defer) noexcept
    {
        m_deferOwnerCompletes = defer;
    }

    std::size_t GetPendingOwnerCompleteCount() const noexcept
    {
        return m_ownerCompletes.size();
    }

    void SendOwnerCompletions()
    {
        auto completes = std::move(m_ownerCompletes);
        m_ownerCompletes.clear();
        for (auto& complete : completes) complete();
    }

private:
    std::vector<std::string> m_activeViews;
    std::vector<FeatureSceneDelta> m_sceneDeltas;
    int m_setActiveCount = 0;
    int m_ownerCompleteCount = 0;
    bool m_failSetActiveViews = false;
    bool m_isSceneRejected = false;
    bool m_deferOwnerCompletes = false;
    std::vector<std::function<void()>> m_ownerCompletes;
};

std::string GetPartObjectText(const PartObjectId& object)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string text(32, '0');
    for (std::size_t index = 0; index < 16; ++index) {
        text[15 - index] = digits[(object.high >> (index * 4)) & 15U];
        text[31 - index] = digits[(object.low >> (index * 4)) & 15U];
    }
    return text;
}

vtkSmartPointer<vtkImageData> BuildImage(const int side)
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(side, side, side);
    image->SetSpacing(0.5, 0.75, 1.25);
    image->SetOrigin(1.0, 2.0, 3.0);
    image->AllocateScalars(VTK_FLOAT, 1);

    const std::size_t voxelCount = static_cast<std::size_t>(side)
        * static_cast<std::size_t>(side)
        * static_cast<std::size_t>(side);
    auto* values = static_cast<float*>(image->GetScalarPointer());
    std::fill(values, values + voxelCount, 0.0F);
    for (int z = 1; z <= 2; ++z) {
        for (int y = 1; y <= 2; ++y) {
            for (int x = 1; x <= 2; ++x) {
                const auto first = static_cast<std::size_t>(
                    x + side * (y + side * z));
                const int farX = side - 1 - x;
                const int farY = side - 1 - y;
                const int farZ = side - 1 - z;
                const auto second = static_cast<std::size_t>(
                    farX + side * (farY + side * farZ));
                values[first] = 1.0F;
                values[second] = 1.0F;
            }
        }
    }

    return image;
}

vtkSmartPointer<vtkImageData> BuildMask()
{
    auto mask = vtkSmartPointer<vtkImageData>::New();
    mask->SetDimensions(8, 8, 8);
    mask->SetSpacing(0.5, 0.75, 1.25);
    mask->SetOrigin(1.0, 2.0, 3.0);
    mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* values = static_cast<unsigned char*>(mask->GetScalarPointer());
    std::fill(values, values + 512, static_cast<unsigned char>(255));
    return mask;
}

vtkSmartPointer<vtkImageData> BuildCheckerImage()
{
    constexpr int side = 21;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(side, side, side);
    image->AllocateScalars(VTK_FLOAT, 1);
    auto* values = static_cast<float*>(image->GetScalarPointer());
    for (int z = 0; z < side; ++z) {
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                const auto index = static_cast<std::size_t>(
                    x + side * (y + side * z));
                values[index] = (x + y + z) % 2 == 0 ? 1.0F : 0.0F;
            }
        }
    }
    return image;
}

vtkSmartPointer<vtkImageData> BuildSoaImage()
{
    constexpr int side = 4;
    constexpr vtkIdType voxelCount = side * side * side;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(side, side, side);
    vtkNew<vtkSOADataArrayTemplate<float>> scalars;
    scalars->SetNumberOfComponents(1);
    scalars->SetNumberOfTuples(voxelCount);
    scalars->FillComponent(0, 1.0);
    image->GetPointData()->SetScalars(scalars);

    return image;
}

PartSegmentationConfig GetConfig(
    const std::size_t maxWorkingBytes = 512U * 1024U * 1024U,
    const bool isSelectionEnabled = false)
{
    PartSegmentationConfig config;
    config.isSelectionEnabled = isSelectionEnabled;
    config.defaultStart.targetViews.viewRoles = {
        HostRenderViewRole::Primary3D,
        HostRenderViewRole::TopDownSlice,
        HostRenderViewRole::FrontBackSlice,
        HostRenderViewRole::LeftRightSlice
    };
    config.defaultStart.threshold = 0.5;
    config.defaultStart.minPartVoxels = 1;
    config.maxWorkingBytes = maxWorkingBytes;
    return config;
}

PartSegmentationRequest GetRequest(const PartSegmentationAction action)
{
    PartSegmentationRequest request;
    request.action = action;
    return request;
}

bool SendTicks(
    PartSegmentationHostFeature& feature,
    const std::function<bool()>& isComplete,
    const std::function<void()>& onTick = nullptr)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((!isComplete() || feature.GetState().isDisplayPreparing) && std::chrono::steady_clock::now() < deadline) {
        if (!feature.OnHostTick()) return false;
        if (onTick) onTick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return isComplete() && !feature.GetState().isDisplayPreparing;
}

// Fresh-attach failure must never run the normal detach cleanup transaction.
class CleanupRefusingDataPort final : public TestDataPort {
public:
    bool refuseStartDataChanges = false;
    int startDataChangesCalls = 0;
    std::unique_ptr<DataChangeBatch> StartDataChanges() override
    {
        ++startDataChangesCalls;
        if (refuseStartDataChanges) return nullptr;
        return TestDataPort::StartDataChanges();
    }
};

// Simulates an allocation failure after the attach reservations were taken.
class ThrowingDataPort final : public TestDataPort {
public:
    bool throwOnSetDataType = false;
    int startDataChangesCalls = 0;
    bool SetDataType(DataTypeDescriptor descriptor) override
    {
        if (throwOnSetDataType) throw std::bad_alloc();
        return TestDataPort::SetDataType(std::move(descriptor));
    }
    std::unique_ptr<DataChangeBatch> StartDataChanges() override
    {
        ++startDataChangesCalls;
        return TestDataPort::StartDataChanges();
    }
};

struct TestHost final {
    explicit TestHost(
        const int side = 8,
        const std::size_t maxWorkingBytes = 512U * 1024U * 1024U,
        const bool isSelectionEnabled = false)
        : views(std::make_shared<ViewDirectoryStub>())
        , data(std::make_shared<TestDataPort>())
        , host(std::make_shared<HostControlStub>())
        , feature(std::make_shared<PartSegmentationHostFeature>(
            GetConfig(maxWorkingBytes, isSelectionEnabled)))
    {
        (void)data->SetPrimaryImage(BuildImage(side));
        const auto snapshot = data->GetPrimaryImage();
        if (snapshot && snapshot->data) views->SetInputStamp({ snapshot->data->self });
    }

    bool Attach()
    {
        const auto source = data->GetPrimaryImage();
        if (source && source->data) views->SetInputStamp({ source->data->self });
        HostFeatureContext context;
        context.views = views;
        context.data = data;
        context.host = host;
        return feature->AttachHost(context);
    }

    std::shared_ptr<ViewDirectoryStub> views;
    std::shared_ptr<TestDataPort> data;
    std::shared_ptr<HostControlStub> host;
    std::shared_ptr<PartSegmentationHostFeature> feature;
};

int GetPreviousPartFailCount()
{
    int failureCount = 0;
    const auto check = [&](bool condition, const char* name) {
        failureCount += GetCaseResult(condition, name) ? 0 : 1;
    };
    TestHost test;
    check(test.feature->SetPreviousPart(0).status == PartMutationStatus::Unavailable,
        "Previous part rejects an unattached Feature");
    check(test.Attach(), "Previous part fixture attaches");
    check(test.feature->SetPreviousPart(0).status == PartMutationStatus::Unavailable,
        "Previous part rejects a missing result");
    std::optional<PartSegmentationResult> completed;
    const auto start = test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
        [&](PartSegmentationResult result) { completed = std::move(result); });
    const bool didComplete = SendTicks(*test.feature, [&] { return completed.has_value(); });
    const auto initial = test.feature->GetPartSetSnapshot();
    check(start.status == PartAdmissionStatus::Accepted && didComplete && initial
        && initial->parts.size() == 2, "Previous part fixture produces two parts");
    if (!initial || initial->parts.size() != 2) {
        (void)test.feature->DetachHost();
        return failureCount;
    }
    const auto initialLabels = test.feature->GetState().labelMap;
    PartMutationResult wrongThread;
    std::thread caller([&] { wrongThread = test.feature->SetPreviousPart(initial->catalogRevision); });
    caller.join();
    check(wrongThread.status == PartMutationStatus::Unavailable,
        "Previous part rejects non-owner calls");
    PartStatePatch hidden;
    hidden.isVisible = false;
    check(test.feature->SetPartState(initial->parts.back().binding, hidden,
        initial->catalogRevision).status == PartMutationStatus::Succeeded,
        "Previous part fixture hides the last part");
    const auto hiddenSnapshot = test.feature->GetPartSetSnapshot();
    const auto first = test.feature->SetPreviousPart(hiddenSnapshot->catalogRevision);
    const auto selectedLast = test.feature->GetPartSetSnapshot();
    check(first.status == PartMutationStatus::Succeeded
        && selectedLast->parts.back().presentation.isSelected
        && !selectedLast->parts.back().presentation.isVisible
        && !selectedLast->parts.front().presentation.isSelected
        && !initial->parts.back().presentation.isSelected
        && test.feature->GetState().labelMap == initialLabels
        && test.feature->GetState().resultRevision == initial->resultRevision,
        "Previous selects the last unselected part, preserving visibility, labels and old snapshots");
    check(test.feature->SetPreviousPart(selectedLast->catalogRevision).status == PartMutationStatus::Succeeded
        && test.feature->GetPartSetSnapshot()->parts.front().presentation.isSelected,
        "Previous advances toward the first part");
    const auto selectedFirst = test.feature->GetPartSetSnapshot();
    check(test.feature->SetPreviousPart(selectedFirst->catalogRevision).status == PartMutationStatus::Succeeded
        && test.feature->GetPartSetSnapshot()->parts.back().presentation.isSelected,
        "Previous wraps from the first part to the last");
    const auto beforeRejected = test.feature->GetPartSetSnapshot();
    check(test.feature->SetPreviousPart(initial->catalogRevision).status == PartMutationStatus::RevisionConflict
        && test.feature->GetPartSetSnapshot() == beforeRejected,
        "Previous rejects a stale catalog revision without mutation");
    test.host->SetSceneRejected(true);
    check(test.feature->SetPreviousPart(beforeRejected->catalogRevision).status == PartMutationStatus::DisplayFailed
        && test.feature->GetPartSetSnapshot() == beforeRejected,
        "Previous rolls back when the frame intent is rejected");
    test.host->SetSceneRejected(false);
    completed.reset();
    check(test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
        [&](PartSegmentationResult result) { completed = std::move(result); }).status == PartAdmissionStatus::Accepted,
        "Previous busy fixture starts replacement");
    check(test.feature->SetPreviousPart(beforeRejected->catalogRevision).status == PartMutationStatus::Busy,
        "Previous rejects selection during replacement");
    (void)test.feature->SendRequest(GetRequest(PartSegmentationAction::Stop));
    check(SendTicks(*test.feature, [&] { return completed.has_value(); }), "Previous busy fixture stops");
    (void)test.data->SetPrimaryImage(BuildImage(8));
    (void)test.feature->OnHostTick();
    check(test.feature->SetPreviousPart(beforeRejected->catalogRevision).status == PartMutationStatus::StaleReference,
        "Previous rejects an outdated source");
    check(test.feature->DetachHost(), "Previous part fixture detaches");

    for (const bool hasPart : {false, true}) {
        TestHost single;
        auto image = BuildImage(8);
        auto* values = static_cast<float*>(image->GetScalarPointer());
        std::fill(values, values + 512, 0.0F);
        if (hasPart) for (int z = 1; z <= 2; ++z)
            for (int y = 1; y <= 2; ++y) for (int x = 1; x <= 2; ++x)
                values[x + 8 * (y + 8 * z)] = 1.0F;
        (void)single.data->SetPrimaryImage(image);
        check(single.Attach(), "Single/empty previous fixture attaches");
        completed.reset();
        (void)single.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) { completed = std::move(result); });
        const bool isComplete = SendTicks(*single.feature, [&] { return completed.has_value(); });
        const auto snapshot = single.feature->GetPartSetSnapshot();
        check(isComplete && snapshot && snapshot->parts.size() == (hasPart ? 1U : 0U),
            "Single/empty previous fixture publishes expected count");
        if (snapshot) {
            const auto result = single.feature->SetPreviousPart(snapshot->catalogRevision);
            if (hasPart) {
                const auto selected = single.feature->GetPartSetSnapshot();
                const auto repeated = single.feature->SetPreviousPart(selected->catalogRevision);
                check(result.status == PartMutationStatus::Succeeded && selected->parts[0].presentation.isSelected
                    && repeated.status == PartMutationStatus::Succeeded
                    && repeated.catalogRevision == selected->catalogRevision,
                    "Single-part previous selection is idempotent");
            }
            else check(result.status == PartMutationStatus::NotFound
                && single.feature->GetPartSetSnapshot() == snapshot,
                "Empty previous selection returns NotFound without mutation");
        }
        check(single.feature->DetachHost(), "Single/empty previous fixture detaches");
    }
    return failureCount;
}

bool GetSurfaceRetentionValid()
{
    const auto config = GetConfig();
    TestDataPort data;
    const auto source = data.SetPrimaryImage(BuildImage(8));
    PartSegmentationService service;
    if (service.Start(source, config.defaultStart, config.maxWorkingBytes, 1) != PartAdmissionStatus::Accepted) return false;
    std::optional<PartLabelCandidate> candidate;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!candidate && std::chrono::steady_clock::now() < deadline) {
        candidate = service.GetComplete();
        if (!candidate) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!candidate || candidate->status != PartResultStatus::Succeeded || !candidate->catalog
        || !candidate->labels || !candidate->labelPayload || candidate->surface || candidate->surfaceBytes != 0) return false;
    PartSurfaceBuildRequest display;
    display.extent = candidate->extent; display.dimensions = candidate->dimensions;
    display.spacing = candidate->spacing; display.origin = candidate->origin; display.direction = candidate->direction;
    display.labels = candidate->labels; display.partCount = static_cast<std::uint32_t>(candidate->catalog->partsByLabel.size() - 1);
    display.maxWorkingBytes = 1; // Explicit display failure injection, after business completion.
    if (!service.StartSurface(std::move(display), source->data->self, 2)) return false;
    std::optional<PartSurfaceCompletion> completed;
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!completed && std::chrono::steady_clock::now() < deadline) {
        completed = service.RemoveSurfaceComplete();
        if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return completed && completed->result.failureReason == PartFailureReason::BudgetExceeded
        && !completed->result.product && candidate->status == PartResultStatus::Succeeded
        && candidate->catalog->partsByLabel.size() == 3
        && candidate->labelPayload->GetLabels() == candidate->labels
        && service.Stop(std::chrono::steady_clock::now() + std::chrono::seconds(1));
}

int GetZeroAttachmentIdRejectedFailCount()
{
    int failureCount = 0;
    const auto check = [&](bool condition, const char* name) {
        failureCount += GetCaseResult(condition, name) ? 0 : 1;
    };
    {
        TestHost test;
        test.host->attachmentId = 0;
        test.host->detachInputAccepted = false;
        check(!test.Attach(), "zero attachment id is rejected");
        check(test.host->attachInputCalls == 0 && test.host->detachInputCalls == 0,
            "zero-id rejection has no attach or cleanup side effects");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == nullptr,
            "zero attachment id leaves no operation-state provider");
        check(test.feature->SendRequest(GetRequest(PartSegmentationAction::Start)).status
                == PartAdmissionStatus::Unavailable,
            "rejected zero-id attach leaves the feature unavailable");
        test.host->attachmentId = 1;
        test.host->detachInputAccepted = true;
        check(test.Attach(), "attach succeeds after zero-id rejection");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) != nullptr,
            "recovered attach registers the operation-state provider");
        check(test.feature->DetachHost(), "detach after recovered attach succeeds");
    }
    {
        TestHost test;
        test.host->detachInputAccepted = false;
        FeatureInternal::Detail::OperationRegistryAllocationFailureForTest().store(true);
        const bool rejected = !test.Attach();
        FeatureInternal::Detail::OperationRegistryAllocationFailureForTest().store(false);
        check(rejected, "provider registration failure rejects attach");
        check(test.host->attachInputCalls == 0 && test.host->detachInputCalls == 0,
            "provider failure is rejected before attach or cleanup callbacks");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == nullptr,
            "failed registration leaves no provider entry");
        test.host->detachInputAccepted = true;
        check(test.Attach(), "attach succeeds after registration failure");
        check(test.feature->DetachHost(), "detach after registration recovery succeeds");
    }
    {
        TestHost test(8, 512U * 1024U * 1024U, true);
        test.host->attachInputAccepted = false;
        test.host->detachInputAccepted = false;
        check(!test.Attach(), "input binding refusal rejects attach");
        check(test.host->attachInputCalls == 1 && test.host->detachInputCalls == 0,
            "input refusal rolls back without calling host DetachInput");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == nullptr,
            "input refusal leaves no provider entry");
        check(test.feature->SendRequest(GetRequest(PartSegmentationAction::Start)).status
                == PartAdmissionStatus::Unavailable,
            "input-refused attach leaves the feature unavailable");
        test.host->attachInputAccepted = true;
        test.host->detachInputAccepted = true;
        check(test.Attach(), "attach succeeds after input refusal");
        check(test.feature->DetachHost(), "detach after input recovery succeeds");
    }
    {
        TestHost test(8, 512U * 1024U * 1024U, true);
        test.host->throwOnAttachInput = true;
        test.host->detachInputAccepted = false;
        check(!test.Attach(), "throwing host AttachInput rejects attach");
        check(test.host->attachInputCalls == 1 && test.host->detachInputCalls == 0,
            "throwing AttachInput rolls back without DetachInput");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == nullptr,
            "throwing AttachInput leaves no provider entry");
        check(FeatureInternal::GetAttachedPartCaptureGuard(test.feature.get(), 1) == nullptr,
            "throwing AttachInput leaves no guard entry");
        test.host->throwOnAttachInput = false;
        test.host->detachInputAccepted = true;
        check(test.Attach(), "attach succeeds after AttachInput exception");
        check(test.feature->DetachHost(), "detach after AttachInput exception recovery succeeds");
    }
    {
        auto port = std::make_shared<ThrowingDataPort>();
        (void)port->SetPrimaryImage(BuildImage(8));
        TestHost test;
        test.data = port;
        port->throwOnSetDataType = true;
        check(!test.Attach(), "allocation failure after reservations rejects attach");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == nullptr,
            "post-reservation allocation failure revokes the provider");
        check(FeatureInternal::GetAttachedPartCaptureGuard(test.feature.get(), 1) == nullptr,
            "post-reservation allocation failure revokes the guard");
        check(port->startDataChangesCalls == 0 && test.host->attachInputCalls == 0
                && test.host->detachInputCalls == 0,
            "post-reservation failure calls no cleanup transaction or input callback");
        port->throwOnSetDataType = false;
        check(test.Attach(), "attach succeeds after post-reservation allocation recovery");
        check(test.feature->DetachHost(), "detach after allocation recovery succeeds");
    }
    {
        auto port = std::make_shared<CleanupRefusingDataPort>();
        (void)port->SetPrimaryImage(BuildImage(8));
        TestHost test;
        test.data = port;
        test.host->attachmentId = 0;
        test.host->detachInputAccepted = false;
        port->refuseStartDataChanges = true;
        check(!test.Attach(), "zero id is rejected when cleanup data transaction would refuse");
        check(port->startDataChangesCalls == 0,
            "rejected fresh attach never runs the cleanup data transaction");
        check(test.host->attachInputCalls == 0 && test.host->detachInputCalls == 0,
            "cleanup-refusing port sees no attach or DetachInput callbacks");
        test.host->attachmentId = 1;
        port->refuseStartDataChanges = false;
        check(test.Attach(), "attach succeeds when cleanup refusal is lifted");
        check(test.feature->DetachHost(), "detach after cleanup-refusal recovery succeeds");
    }
    {
        TestHost test;
        FeatureInternal::Detail::GuardRegistryAllocationFailureForTest().store(true);
        const bool rejected = !test.Attach();
        FeatureInternal::Detail::GuardRegistryAllocationFailureForTest().store(false);
        check(rejected, "capture-guard registration failure rejects attach");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == nullptr,
            "guard failure revokes the pre-registered provider");
        check(FeatureInternal::GetAttachedPartCaptureGuard(test.feature.get(), 1) == nullptr,
            "guard failure leaves no capture-guard entry");
        check(test.Attach(), "attach succeeds after guard registration failure");
        check(test.feature->DetachHost(), "detach after guard recovery succeeds");
    }
    {
        const auto providerEntries = FeatureInternal::Detail::OperationRegistryEntryCountForTest();
        const auto guardEntries = FeatureInternal::Detail::GuardRegistryEntryCountForTest();
        TestHost test;
        test.host->attachmentId = 0;
        check(!test.Attach(), "registry fixture rejects zero id");
        test.feature.reset();
        check(FeatureInternal::Detail::OperationRegistryEntryCountForTest() == providerEntries,
            "failed attach and destruction leave no provider entry");
        check(FeatureInternal::Detail::GuardRegistryEntryCountForTest() == guardEntries,
            "failed attach and destruction leave no guard entry");
    }
    {
        TestHost test;
        check(test.Attach(), "valid attachment fixture attaches");
        const auto provider = FeatureInternal::GetOperationStateProvider(test.feature.get(), 1);
        check(provider != nullptr, "valid attachment registers its provider");
        test.host->attachmentId = 2;
        check(!test.Attach(), "second attach with another id is rejected");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 1) == provider,
            "rejected second attach preserves the valid provider");
        check(FeatureInternal::GetOperationStateProvider(test.feature.get(), 2) == nullptr,
            "rejected second attach leaves no provider for the new id");
        check(FeatureInternal::GetAttachedPartCaptureGuard(test.feature.get(), 1) != nullptr,
            "rejected second attach preserves the valid capture guard");
        check(FeatureInternal::GetAttachedPartCaptureGuard(test.feature.get(), 2) == nullptr,
            "rejected second attach leaves no guard for the new id");
        check(test.feature->DetachHost(), "valid attachment detaches after rejected second attach");
    }
    return failureCount;
}

int GetEditLifecycleFailCount()
{
    int failures = 0;
    const auto check = [&](bool passed, const char* text) { failures += GetCaseResult(passed, text) ? 0 : 1; };
    const auto start = [&](TestHost& test) {
        if (!test.Attach()) return false;
        std::optional<PartSegmentationResult> done;
        const auto admission = test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
            [&](auto result) { done = std::move(result); });
        return admission.status == PartAdmissionStatus::Accepted
            && SendTicks(*test.feature, [&] { return done.has_value(); })
            && done->status == PartResultStatus::Succeeded;
    };
    const auto mergeRequest = [](const TestHost& test) {
        const auto state = test.feature->GetState();
        PartEditRequest request;
        request.expectedLabelMap = state.labelMap;
        request.expectedCatalogRevision = state.catalogRevision;
        PartMergeEdit merge;
        for (const auto& part : test.feature->GetPartSetSnapshot()->parts) merge.parts.push_back(part.binding);
        request.operation = std::move(merge);
        return request;
    };
    const auto preview = [&](TestHost& test, PartEditRequest request) {
        std::optional<PartSegmentationResult> done;
        int callbackCount = 0;
        const auto admission = test.feature->SendEditRequest(std::move(request), [&](auto result) {
            done = std::move(result); ++callbackCount;
        });
        const bool completed = admission.status == PartAdmissionStatus::Accepted
            && SendTicks(*test.feature, [&] { return done.has_value(); });
        check(completed && callbackCount == 1 && done->status == PartResultStatus::PreviewReady,
            "Edit request completes once with a preview");
        const auto operations = FeatureInternal::GetOperationStates(test.feature.get());
        const auto operation = std::find_if(operations.begin(), operations.end(), [&](const auto& value) {
            return value.operation.requestId == admission.requestId;
        });
        check(operation != operations.end() && operation->status == HostInternal::FeatureRunStatus::Ready
            && operation->outputs.empty(), "Preview operation is Ready without formal outputs");
        return completed && done->status == PartResultStatus::PreviewReady ? test.feature->GetEditPreview() : nullptr;
    };
    const auto commit = [&](TestHost& test, std::uint64_t id) {
        std::optional<PartSegmentationResult> done;
        int count = 0;
        const auto admission = test.feature->SetEditCommit(id, [&](auto result) { done = std::move(result); ++count; });
        const bool completed = admission.status == PartAdmissionStatus::Accepted
            && SendTicks(*test.feature, [&] { return done.has_value(); });
        check(completed && count == 1, "Edit confirmation completes exactly once");
        const auto operations = FeatureInternal::GetOperationStates(test.feature.get());
        const auto operation = std::find_if(operations.begin(), operations.end(), [&](const auto& value) {
            return value.operation.requestId == admission.requestId;
        });
        const bool published = done && (done->status == PartResultStatus::Succeeded
            || done->status == PartResultStatus::SucceededWithDisplayFailure);
        const auto state = test.feature->GetState();
        check(admission.requestId != id && operation != operations.end()
            && (!published || (operation->status == HostInternal::FeatureRunStatus::Succeeded
                && std::find(operation->outputs.begin(), operation->outputs.end(), state.labelMap) != operation->outputs.end()
                && std::find(operation->outputs.begin(), operation->outputs.end(), state.resultSet) != operation->outputs.end())),
            "Edit confirmation has its own operation and matching formal outputs");
        return done;
    };
    const auto historyRequest = [](const TestHost& test, bool isRedo) {
        const auto state = test.feature->GetState();
        PartEditRequest request;
        request.expectedLabelMap = state.labelMap;
        request.expectedCatalogRevision = state.catalogRevision;
        request.operation = PartHistoryEdit{ isRedo };
        return request;
    };

    // #127：候选表面产品缺失时，编辑预览仍须在 2D 切片视口挂载琥珀色差异层，
    // 只跳过缺少产品的 3D 视图；正式显示仍保持完整表面约束。
    {
        TestHost display;
        const bool isDisplayFixtureStarted = start(display);
        check(isDisplayFixtureStarted, "Preview display fixture publishes a formal segmentation");
        const auto displayParts = display.feature->GetPartSetSnapshot();
        check(displayParts && displayParts->parts.size() == 2,
            "Preview display fixture has two real parts");
        if (displayParts && displayParts->parts.size() == 2) {
            const auto displayState = display.feature->GetState();
            const auto overlayCount = [&](const char* viewId) {
                return static_cast<int>(display.views->GetOverlay(viewId)->GetOverlayCount());
            };
            const auto renderNeededCount = [&](const char* viewId) {
                return display.views->GetRenderNeededCount(viewId);
            };
            const std::array<const char*, 3> slices{ "part-top", "part-front", "part-left" };
            const int formalPrimary = overlayCount("part-primary");
            std::array<int, 3> formalSlices{}, bellsBefore{}, bellsAfter{};
            for (std::size_t index = 0; index < slices.size(); ++index) {
                formalSlices[index] = overlayCount(slices[index]);
                bellsBefore[index] = renderNeededCount(slices[index]);
            }
            check(displayState.isDisplayReady && formalPrimary == 1
                && std::all_of(formalSlices.begin(), formalSlices.end(),
                    [](const int count) { return count == 1; }),
                "Formal display mounts exactly one overlay per target view");
            std::optional<PartSegmentationResult> previewDone;
            const auto previewAdmission = display.feature->SendEditRequest(
                mergeRequest(display),
                [&](auto result) { previewDone = std::move(result); });
            const bool isPreviewComplete = previewAdmission.status == PartAdmissionStatus::Accepted
                && SendTicks(*display.feature, [&] { return previewDone.has_value(); });
            check(isPreviewComplete && previewDone
                && previewDone->status == PartResultStatus::PreviewReady
                && previewDone->message.find("displayed in amber") != std::string::npos,
                "Preview without a candidate surface reports a displayed amber preview");
            bool areSlicePreviewsMounted = true;
            for (std::size_t index = 0; index < slices.size(); ++index) {
                areSlicePreviewsMounted = areSlicePreviewsMounted
                    && overlayCount(slices[index]) == formalSlices[index] + 1;
                bellsAfter[index] = renderNeededCount(slices[index]);
            }
            check(areSlicePreviewsMounted && overlayCount("part-primary") == formalPrimary,
                "Preview without a candidate surface mounts only the 2D slice overlays");
            check(bellsAfter[0] > bellsBefore[0] && bellsAfter[1] > bellsBefore[1]
                && bellsAfter[2] > bellsBefore[2],
                "Slice overlay replacement rings every 2D target view");
            const auto preview = display.feature->GetEditPreview();
            check(preview
                && display.feature->ClearEditPreview(preview->previewId).status
                    == PartMutationStatus::Succeeded
                && std::all_of(slices.begin(), slices.end(),
                    [&](const char* viewId) { return overlayCount(viewId) == 1; })
                && overlayCount("part-primary") == formalPrimary,
                "Clearing the preview removes only its 2D slice overlays");
        }
        check(display.feature->DetachHost(), "Preview display fixture detaches");
    }

    TestHost test;
    check(start(test), "Editing fixture publishes real DataGraph segmentation");
    const auto initial = test.feature->GetPartSetSnapshot();
    if (!initial || initial->parts.size() != 2) { (void)test.feature->DetachHost(); return failures + 1; }
    const auto initialState = test.feature->GetState();
    const auto initialData = test.data->GetData(test.data->GetDataGraph(), initialState.labelMap);
    const auto originalLabels = std::dynamic_pointer_cast<const LabelMap3DPayload>(initialData->payload)->GetLabels();
    const auto request = mergeRequest(test);
    const auto first = preview(test, request);
    check(first && test.feature->GetState().labelMap == initialState.labelMap
        && test.feature->GetPartSetSnapshot() == initial,
        "Preview does not publish formal labels or catalog");
    if (first) {
        check(test.feature->SendEditRequest(request).status == PartAdmissionStatus::Busy,
            "An unconfirmed edit blocks another edit");
        check(test.feature->SetPartState(initial->parts[0].binding, PartStatePatch{std::string("blocked")},
            initial->catalogRevision).status == PartMutationStatus::Busy,
            "An unconfirmed edit blocks catalog mutations");
        check(test.feature->ClearEditPreview(first->previewId).status == PartMutationStatus::Succeeded
            && test.feature->GetState().labelMap == initialState.labelMap,
            "Cancelling a preview preserves formal data");
        const auto cancelledOperations = FeatureInternal::GetOperationStates(test.feature.get());
        check(std::any_of(cancelledOperations.begin(), cancelledOperations.end(), [&](const auto& value) {
            return value.operation.requestId == first->previewId && value.status == HostInternal::FeatureRunStatus::Cancelled
                && value.outputs.empty();
        }), "Cleared edit preview reports cancellation without formal outputs");
        check(test.feature->SetEditCommit(first->previewId).status == PartAdmissionStatus::InvalidRequest,
            "Cancelled preview token cannot commit");
    }
    const auto candidate = preview(test, request);
    bool sawCommitting = false, nestedBusy = false, detachRejected = false, joinedProjection = false;
    const auto observer = test.data->AttachDataChange([&](const auto&) {
        const auto state = test.feature->GetState();
        const auto snapshot = test.feature->GetPartSetSnapshot();
        sawCommitting = state.status == PartSegmentationStatus::Committing;
        joinedProjection = state.labelMap != initialState.labelMap && snapshot
            && snapshot->resultRevision == state.resultRevision
            && test.data->GetData(test.data->GetDataGraph(),state.labelMap)
            && test.data->GetData(test.data->GetDataGraph(),state.resultSet);
        nestedBusy = test.feature->SendEditRequest(request).status == PartAdmissionStatus::Busy;
        detachRejected = !test.feature->DetachHost();
    });
    auto committed = candidate ? commit(test, candidate->previewId) : std::nullopt;
    (void)test.data->DetachDataChange(observer);
    check(committed && committed->status == PartResultStatus::Succeeded
        && sawCommitting && joinedProjection && nestedBusy && detachRejected,
        "DataGraph observer sees joined publication and cannot reenter mutation/detach");
    const auto merged = test.feature->GetPartSetSnapshot();
    check(merged && merged->parts.size() == 1 && merged->retiredFromPrevious.size() == 2
        && test.feature->GetState().labelMap != initialState.labelMap,
        "Confirmation atomically publishes merged labels and identity catalog");
    if (!merged || merged->parts.size() != 1) { (void)test.feature->DetachHost(); return failures + 1; }
    const auto mergedId = merged->parts[0].binding.object.objectId;
    const auto mergedData = test.data->GetData(test.data->GetDataGraph(), test.feature->GetState().labelMap);
    check(mergedData->provenance && mergedData->provenance->operationId == "merge"
        && std::any_of(mergedData->inputs.begin(), mergedData->inputs.end(),
            [&](const auto& edge) { return edge.role == "base-labels" && edge.source == initialState.labelMap; }),
        "Published edits retain exact source-label dependency and operation provenance");
    auto undoPreview = preview(test, historyRequest(test, false));
    if (undoPreview) (void)test.feature->SendRequest(GetRequest(PartSegmentationAction::Stop));
    undoPreview = preview(test, historyRequest(test, false));
    const auto undone = undoPreview ? commit(test, undoPreview->previewId) : std::nullopt;
    const auto restored = test.feature->GetPartSetSnapshot();
    const auto restoredData = test.data->GetData(test.data->GetDataGraph(), test.feature->GetState().labelMap);
    check(undone && undone->status == PartResultStatus::Succeeded && restored && restored->parts.size() == 2
        && restored->parts[0].binding.object == initial->parts[0].binding.object
        && restored->parts[1].binding.object == initial->parts[1].binding.object
        && restored->resultRevision > merged->resultRevision
        && *std::dynamic_pointer_cast<const LabelMap3DPayload>(restoredData->payload)->GetLabels() == *originalLabels,
        "Undo after cancelled preview restores original IDs/labels in a new revision");
    const auto redoPreview = preview(test, historyRequest(test, true));
    const auto redone = redoPreview ? commit(test, redoPreview->previewId) : std::nullopt;
    check(redone && redone->status == PartResultStatus::Succeeded
        && test.feature->GetPartSetSnapshot()->parts[0].binding.object.objectId == mergedId,
        "Redo restores the same merged ID through the formal publication chain");
    check(candidate && first && *candidate->labels == *first->labels,
        "Old externally held previews remain immutable after commit and history operations");
    const auto displayPreview = preview(test, historyRequest(test, false));
    test.host->SetSceneRejected(true);
    const auto displayed = displayPreview ? commit(test, displayPreview->previewId) : std::nullopt;
    test.host->SetSceneRejected(false);
    check(displayed && displayed->status == PartResultStatus::Succeeded
        && test.feature->GetState().failureReason == PartFailureReason::DisplayFailed
        && test.feature->GetPartSetSnapshot()->parts.size() == 2,
        "Display failure preserves the successfully committed edit");
    check(test.feature->DetachHost(), "Edited Feature detaches without retained overlays");

    for (const int changedInput : { 0, 1, 2, 3, 4, 5 }) {
        TestHost stale;
        check(start(stale), "Stale edit fixture starts");
        const auto before = stale.feature->GetState();
        auto editRequest = mergeRequest(stale);
        DataRevisionRef changedRef = changedInput == 5 ? before.sourceRevision : before.labelMap;
        if (changedInput == 2) {
            const auto resultData = stale.data->GetData(stale.data->GetDataGraph(), before.resultSet);
            const auto collection = std::dynamic_pointer_cast<const DataCollectionPayload>(resultData->payload);
            for (const auto& item : collection->GetItems()) if (item.role == "catalog") changedRef = item.data;
        }
        if (changedInput == 3 || changedInput == 4) {
            const auto source = stale.data->GetData(stale.data->GetDataGraph(), before.sourceRevision);
            const auto grid = std::dynamic_pointer_cast<const ImageGrid3DPayload>(source->payload)->GetGeometry();
            auto values = std::make_shared<const std::vector<std::uint8_t>>(*GetGridVoxelCount(grid),
                static_cast<std::uint8_t>(changedInput == 3 ? 1 : 0));
            DataTransaction mask;
            changedRef = { stale.data->CreateDataEntityId(), 1 };
            mask.outputs.push_back({ changedRef.entityId, 0, DataTypes::labelMap3D,
                { { "source-volume", before.sourceRevision } },
                std::make_shared<const LabelMap3DPayload>(grid, LabelMapValues{values}),
                DataProvenance{"external-test", "mask", "1", "{}"} });
            check(stale.data->SetDataCommit(std::move(mask)).status == DataCommitStatus::Succeeded,
                "Formal typed mask is available for the edit");
            RoiNode node; node.primitive.shape=RoiShape::MaskReference; node.primitive.mask=changedRef;
            RoiRequest roiRequest; roiRequest.definition={before.sourceRevision,{node}}; roiRequest.metadata.name="Part edit ROI";
            const auto catalogBinding=stale.data->GetDataBinding(stale.data->GetDataGraph(),roiCatalogBinding);
            roiRequest.expectedCatalogRevision=catalogBinding ? catalogBinding->revision:0;
            const auto region=stale.data->SetRoi(roiRequest);
            check(region.error==RoiError::None && region.roi,"Shared ROI is available for the edit");
            if (region.roi) {
                if (changedInput == 3) editRequest.scope.editRoi = region.roi->revision;
                else editRequest.scope.protectionRoi = region.roi->revision;
            }
        }
        const auto pending = preview(stale, editRequest);
        const auto graph = stale.data->GetDataGraph();
        if (changedInput != 0) {
            const auto label = stale.data->GetData(graph, changedRef);
            DataTransaction external;
            external.outputs.push_back({ label->self.entityId, label->self.generation,
                label->type, label->inputs, label->payload, DataProvenance{"external-test", "head-change", "1", "{}"} });
            check(stale.data->SetDataCommit(std::move(external)).status == DataCommitStatus::Succeeded,
                "An edit input entity head changes without changing the active binding");
        }
        else {
            const auto binding = stale.data->GetDataBinding(graph, "analysis.parts.active");
            DataTransaction clear;
            clear.bindings.push_back({ binding->name, binding->revision, true, binding->target, {} });
            auto cleared = stale.data->SetDataCommit(std::move(clear));
            DataTransaction reset;
            reset.bindings.push_back({ binding->name, cleared.bindings[0].revision, true, {}, binding->target });
            check(stale.data->SetDataCommit(std::move(reset)).status == DataCommitStatus::Succeeded,
                "Result binding undergoes ABA with the same target restored");
        }
        const auto failed = pending ? commit(stale, pending->previewId) : std::nullopt;
        check(failed && failed->status == PartResultStatus::Failed
            && failed->failureReason == PartFailureReason::RevisionConflict
            && stale.feature->GetState().labelMap == before.labelMap,
            changedInput != 0 ? "Entity-head CAS rejects stale source/label/catalog/mask input" : "Binding revision CAS rejects ABA preview");
        check(stale.feature->SendEditRequest(historyRequest(stale, false)).status == PartAdmissionStatus::Unavailable,
            "Rejected confirmation creates no Undo entry");
        (void)stale.feature->DetachHost();
    }

    TestHost deferred;
    check(start(deferred), "Deferred preview fixture starts");
    deferred.host->SetDeferOwnerCompletes(true);
    int callbackCount = 0;
    std::optional<PartSegmentationResult> result;
    (void)deferred.feature->SendEditRequest(mergeRequest(deferred), [&](auto value) { result = std::move(value); ++callbackCount; });
    check(SendTicks(*deferred.feature, [&] { return deferred.feature->GetEditPreview() != nullptr; }),
        "Preview can be ready before queued completion delivery");
    const auto pending = deferred.feature->GetEditPreview();
    if (pending) (void)deferred.feature->ClearEditPreview(pending->previewId);
    deferred.host->SendOwnerCompletions();
    check(result && result->status == PartResultStatus::Cancelled && callbackCount == 1,
        "Cancelled preview cannot later deliver a stale PreviewReady callback");
    (void)deferred.feature->DetachHost();

    TestHost timeout(48);
    auto shortConfig = GetConfig();
    shortConfig.editTimeoutMs = 1;
    timeout.feature = std::make_shared<PartSegmentationHostFeature>(shortConfig);
    check(start(timeout), "Edit deadline fixture starts");
    const auto timedState = timeout.feature->GetState();
    PartEditRequest timedRequest;
    timedRequest.expectedLabelMap = timedState.labelMap;
    timedRequest.expectedCatalogRevision = timedState.catalogRevision;
    PartBrushEdit stroke;
    stroke.target = timeout.feature->GetPartSetSnapshot()->parts[0].binding;
    // 超时负例执行网格内工作；离界笔刷现在会快速拒绝，不能再依赖其旧整卷扫描耗时。
    stroke.radiusMM = 8;
    stroke.sourcePoints.resize(5000, { 12, 12, 12 });
    timedRequest.operation = std::move(stroke);
    result.reset(); callbackCount = 0;
    check(timeout.feature->SendEditRequest(std::move(timedRequest), [&](auto value) {
        result = std::move(value); ++callbackCount;
    }).status == PartAdmissionStatus::Accepted, "Bounded edit task is admitted with an absolute deadline");
    check(SendTicks(*timeout.feature, [&] { return result.has_value(); })
        && callbackCount == 1 && result->failureReason == PartFailureReason::TimedOut
        && timeout.feature->GetState().labelMap == timedState.labelMap
        && !timeout.feature->GetEditPreview(),
        "Deadline failure preserves formal labels and finishes exactly once");
    (void)timeout.feature->DetachHost();

    // 两份 64^3 标签可容纳，第三份无法容纳：候选发布与撤销重做不得重复计费共享缓冲。
    TestHost sharedBudget(64);
    auto sharedConfig = GetConfig();
    sharedConfig.maxHistoryBytes = 5U * 1024U * 1024U / 2U;
    sharedBudget.feature = std::make_shared<PartSegmentationHostFeature>(sharedConfig);
    check(start(sharedBudget), "Shared-label history budget fixture starts");
    const auto sharedPreview = preview(sharedBudget, mergeRequest(sharedBudget));
    const auto sharedCommit = sharedPreview ? commit(sharedBudget, sharedPreview->previewId) : std::nullopt;
    check(sharedCommit && sharedCommit->status == PartResultStatus::Succeeded,
        "Publishing a retained preview charges its immutable label buffer only once");
    if (sharedCommit && sharedCommit->status == PartResultStatus::Succeeded) {
        for (const bool isRedo : {false, true, false}) {
            const auto restoredPreview = preview(sharedBudget, historyRequest(sharedBudget, isRedo));
            const auto restoredCommit = restoredPreview ? commit(sharedBudget, restoredPreview->previewId) : std::nullopt;
            check(restoredCommit && restoredCommit->status == PartResultStatus::Succeeded,
                "History preview and publication reuse already charged immutable labels");
        }
        const auto beforeRejected = sharedBudget.feature->GetState().labelMap;
        std::optional<PartSegmentationResult> rejected;
        const auto admission = sharedBudget.feature->SendEditRequest(mergeRequest(sharedBudget),
            [&](auto value) { rejected = std::move(value); });
        check(admission.status == PartAdmissionStatus::Accepted
            && SendTicks(*sharedBudget.feature, [&] { return rejected.has_value(); })
            && rejected->status == PartResultStatus::PreviewReady
            && sharedBudget.feature->GetState().labelMap == beforeRejected
            && sharedBudget.feature->GetEditPreview(),
            "Historical retention does not veto a valid third business candidate");
    }
    (void)sharedBudget.feature->DetachHost();

    TestHost automaticHistory(64);
    auto automaticConfig = GetConfig();automaticConfig.maxHistoryBytes=0;
    automaticHistory.feature=std::make_shared<PartSegmentationHostFeature>(automaticConfig);
    check(start(automaticHistory), "Default automatic history budget admits a Part result");
    const auto automaticPreview=preview(automaticHistory,mergeRequest(automaticHistory));
    const auto automaticCommit=automaticPreview?commit(automaticHistory,automaticPreview->previewId):std::nullopt;
    const auto automaticUndo=automaticCommit?preview(automaticHistory,historyRequest(automaticHistory,false)):decltype(automaticPreview){};
    check(automaticCommit&&automaticCommit->status==PartResultStatus::Succeeded
        &&automaticUndo,
        "Automatic history budget preserves a valid undo candidate");
    (void)automaticHistory.feature->DetachHost();

    TestHost budget;
    auto budgetConfig = GetConfig();
    budgetConfig.maxHistoryBytes = 1;
    budgetConfig.maxUndoSteps = 1;
    budget.feature = std::make_shared<PartSegmentationHostFeature>(budgetConfig);
    check(start(budget), "History budget fixture starts with existing formal data");
    const auto budgetLabels = budget.feature->GetState().labelMap;
    const auto boundedPreview = preview(budget, mergeRequest(budget));
    check(boundedPreview && budget.feature->GetState().labelMap == budgetLabels,
        "Small history retention budget does not veto an edit candidate");
    if (boundedPreview) (void)budget.feature->ClearEditPreview(boundedPreview->previewId);
    (void)budget.feature->SendRequest(GetRequest(PartSegmentationAction::Clear));
    (void)budget.feature->DetachHost();
    check(start(budget), "History budget fixture reattaches and creates a new active result");
    check(preview(budget, mergeRequest(budget)) != nullptr,
        "Clear and reattach do not accumulate historical publication admission debt");
    (void)budget.feature->DetachHost();

    TestHost late;
    check(start(late), "Committed deferred notification fixture starts");
    const auto latePreview = preview(late, mergeRequest(late));
    late.host->SetDeferOwnerCompletes(true);
    result.reset(); callbackCount = 0;
    if (latePreview) (void)late.feature->SetEditCommit(latePreview->previewId, [&](auto value) { result = std::move(value); ++callbackCount; });
    const auto publishedLabel = late.feature->GetState().labelMap;
    (void)late.feature->DetachHost();
    late.host->SendOwnerCompletions();
    check(result && callbackCount == 1 && result->status == PartResultStatus::SucceededWithDisplayFailure
        && late.data->GetData(late.data->GetDataGraph(), publishedLabel) != nullptr,
        "Detach after data commit cannot turn a successful edit into a cancelled transaction");

    TestHost retained;
    auto retainedConfig = GetConfig();
    retainedConfig.maxHistoryBytes = 64U * 1024U;
    retained.feature = std::make_shared<PartSegmentationHostFeature>(retainedConfig);
    check(start(retained), "Retained preview budget fixture starts");
    std::vector<std::shared_ptr<const std::vector<PartLabelId>>> externalLabels;
    bool wasBudgetRejected = false;
    for (int i = 0; i < 64; ++i) {
        result.reset();
        const auto admitted = retained.feature->SendEditRequest(mergeRequest(retained), [&](auto value) { result = std::move(value); });
        if (admitted.status == PartAdmissionStatus::BudgetExceeded) { wasBudgetRejected = true; break; }
        if (admitted.status != PartAdmissionStatus::Accepted
            || !SendTicks(*retained.feature, [&] { return result.has_value(); })) break;
        if (result->failureReason == PartFailureReason::BudgetExceeded) { wasBudgetRejected = true; break; }
        const auto item = retained.feature->GetEditPreview();
        if (!item) break;
        externalLabels.push_back(item->labels);
        (void)retained.feature->ClearEditPreview(item->previewId);
    }
    check(!wasBudgetRejected && externalLabels.size() == 64
        && retained.feature->GetPartSetSnapshot()->parts.size() == 2,
        "External preview owners retain valid storage without becoming a history admission quota");
    externalLabels.clear();
    result.reset();
    const auto retry = retained.feature->SendEditRequest(mergeRequest(retained), [&](auto value) { result = std::move(value); });
    check(retry.status == PartAdmissionStatus::Accepted
        && SendTicks(*retained.feature, [&] { return result.has_value(); })
        && result->status == PartResultStatus::PreviewReady,
        "Releasing external preview owners permits retry without discarding formal history");
    (void)retained.feature->DetachHost();

    TestHost callbackHost;
    check(start(callbackHost), "Reentrant completion fixture starts");
    bool previewQueriesMatch = false, commitQueriesMatch = false;
    result.reset();
    const auto reentrantAdmission = callbackHost.feature->SendEditRequest(mergeRequest(callbackHost), [&](auto ready) {
        const auto item = callbackHost.feature->GetEditPreview();
        previewQueriesMatch = ready.status == PartResultStatus::PreviewReady && item
            && item->previewId == ready.requestId
            && callbackHost.feature->GetState().labelMap == item->baseLabels;
        if (item) (void)callbackHost.feature->SetEditCommit(item->previewId, [&](auto complete) {
            result = std::move(complete);
            commitQueriesMatch = callbackHost.feature->GetState().status == PartSegmentationStatus::Succeeded
                && callbackHost.feature->GetState().labelMap == result->labelMap
                && callbackHost.feature->GetPartSetSnapshot()->parts.size() == 1;
        });
    });
    check(reentrantAdmission.status == PartAdmissionStatus::Accepted
        && SendTicks(*callbackHost.feature, [&] { return result.has_value(); })
        && previewQueriesMatch && commitQueriesMatch && result->status == PartResultStatus::Succeeded,
        "Preview callback can query and confirm; confirmation callback sees completed state");
    (void)callbackHost.feature->DetachHost();

    TestHost released;
    check(start(released), "Callback-owned lifetime fixture starts");
    const auto releasePreview = preview(released, mergeRequest(released));
    bool wasReleased = false;
    if (releasePreview) (void)released.feature->SetEditCommit(releasePreview->previewId, [&](auto complete) {
        if (complete.status == PartResultStatus::Succeeded) {
            wasReleased = released.feature->DetachHost();
            released.feature.reset();
        }
    });
    check(wasReleased && !released.feature && released.views->GetOverlayCount() == 0,
        "Completion can detach and release the last caller owner without invalidating the current call");
    return failures;
}

} // namespace

class ScopeFaultDataPort final : public TestDataPort {
public:
    bool rejectsPublication = false;
    std::function<void()> onRetirement;
    std::function<void(const char*)> onProgress;
    std::size_t publicationCalls = 0;
    std::size_t retirementCalls = 0;
    std::size_t retirementInUse = 0;
    double publicationMs = 0;
    double retirementMs = 0;
    DataCommitResult SetDataCommit(DataTransaction transaction, DataCommitReceipt* receipt = nullptr) override {
        if (rejectsPublication && !transaction.outputs.empty()) return {};
        const bool isRetirement = !transaction.retireScopes.empty();
        const bool isPublication = !transaction.outputs.empty();
        const auto began = std::chrono::steady_clock::now();
        auto result = TestDataPort::SetDataCommit(std::move(transaction), receipt);
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - began).count();
        if (isPublication) { ++publicationCalls; publicationMs += elapsed; }
        if (isRetirement) {
            ++retirementCalls;
            retirementMs += elapsed;
            if (result.failureReason == DataCommitFailure::ResultInUse) ++retirementInUse;
            if (onRetirement) onRetirement();
        }
        if (onProgress) onProgress(isRetirement ? "retirement-validation" : "publication");
        return result;
    }
};

int GetPartScopeLifecycleFailCount()
{
    using Clock = std::chrono::steady_clock;
    int failures = 0;
    const auto check = [&](bool value, const char* message) {
        if (!GetCaseResult(value, message)) ++failures;
    };
    TestHost test(8);
    // D-12: a real Host attachment id makes the operation-state provider and
    // the D-01 capture guard observable for this lifecycle regression.
    test.host->attachmentId = 1;
    auto data = std::make_shared<ScopeFaultDataPort>();
    test.data = data;
    (void)data->SetPrimaryImage(BuildImage(8));
    DataRevisionRef source;
    {
        const auto original = data->GetPrimaryImage();
        source = {data->CreateDataEntityId(), 1};
        DataRevisionDraft draft{source.entityId, 0, DataTypes::imageGrid3D, {}, original->data->payload, {}};
        draft.lifetimeScope = data->CreateDataEntityId();
        DataTransaction tx;
        tx.outputs.push_back(std::move(draft));
        tx.bindings.push_back({std::string(primaryVolumeBinding), original->binding->revision, true,
            original->binding->target, source});
        check(data->SetDataCommit(std::move(tx)).status == DataCommitStatus::Succeeded,
              "Part scope source uses an actual OwnerRetirement volume");
    }
    check(test.Attach(), "Part scope fixture attaches");
    auto hide = GetRequest(PartSegmentationAction::SetVisibility);
    hide.isVisible = false;
    check(test.feature->SendRequest(hide).status == PartAdmissionStatus::Accepted,
          "scope regression disables display preparation");

    // 只长期保留值类型身份；读取用的 graph/node/snapshot 均在 Clear 前离开局部作用域。
    std::vector<DataEntityId> scopes;
    DataRevisionRef ancestorLabels, ancestorResult, firstChildLabels;
    PartSetId partSetId;
    std::array<PartObjectId, 2> objectIds{};
    std::size_t requestsStarted = 0, requestsCompleted = 0, protectionTimeouts = 0;
    double admissionMs = 0, driverMs = 0, ownerTickMs = 0, sleepMs = 0, callbackMs = 0;
    const auto publicationBase = data->publicationCalls;
    const auto publicationMsBase = data->publicationMs;
    const auto retirementBase = data->retirementCalls;
    const auto retirementMsBase = data->retirementMs;
    const auto retirementInUseBase = data->retirementInUse;
    std::ofstream progressLog("PartScopeProgress.log", std::ios::trunc);
    check(progressLog.good(), "task progress log opens for directly flushed diagnostics");
    const auto sequenceBegan = Clock::now();
    auto lastProgress = sequenceBegan;
    const auto progress = [&](const char* phase, bool force) {
        const auto now = Clock::now();
        // 30 秒只控制诊断日志频率，不影响接纳、次数、业务结果或通过判定。
        if (!force && now - lastProgress < std::chrono::seconds(30)) return;
        lastProgress = now;
        std::ostringstream line;
        line << "PART_SCOPE_PROGRESS phase=" << phase
            << " requestsStarted=" << requestsStarted << " requestsCompleted=" << requestsCompleted
            << " retainedScopeIds=" << scopes.size()
            << " wallMs=" << std::chrono::duration<double, std::milli>(now - sequenceBegan).count()
            << " admissionMs=" << admissionMs << " driverMs=" << driverMs
            << " ownerTickMs=" << ownerTickMs << " sleepMs=" << sleepMs
            << " callbackMs=" << callbackMs << " protectionTimeouts=" << protectionTimeouts
            << " publicationCalls=" << data->publicationCalls - publicationBase
            << " publicationCoreMs=" << data->publicationMs - publicationMsBase
            << " retirementCalls=" << data->retirementCalls - retirementBase
            << " retirementInUse=" << data->retirementInUse - retirementInUseBase
            << " retirementCoreMs=" << data->retirementMs - retirementMsBase << '\n';
        std::cerr << line.str() << std::flush;
        progressLog << line.str() << std::flush;
    };
    data->onProgress = [&](const char* phase) { progress(phase, false); };
    const auto start = [&]() {
        struct Completion final {
            std::optional<PartSegmentationResult> result;
            int count = 0;
            double elapsedMs = 0;
        };
        auto completed = std::make_shared<Completion>();
        ++requestsStarted;
        const auto requested = Clock::now();
        const auto admission = test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
            [completed, requested](PartSegmentationResult value) {
                completed->result = std::move(value);
                ++completed->count;
                completed->elapsedMs = std::chrono::duration<double, std::milli>(Clock::now() - requested).count();
            });
        admissionMs += std::chrono::duration<double, std::milli>(Clock::now() - requested).count();
        bool tickSucceeded = true;
        const auto pumpBegan = Clock::now();
        // 与 SendTicks 相同的 5 秒测试保护，仅等待完成回调/显示准备，不等待旧作用域退役。
        const auto deadline = pumpBegan + std::chrono::seconds(5);
        if (admission.status == PartAdmissionStatus::Accepted) {
            while ((!completed->result || test.feature->GetState().isDisplayPreparing) && Clock::now() < deadline) {
                const auto tickBegan = Clock::now();
                tickSucceeded = test.feature->OnHostTick();
                ownerTickMs += std::chrono::duration<double, std::milli>(Clock::now() - tickBegan).count();
                if (!tickSucceeded) break;
                const auto sleepBegan = Clock::now();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                sleepMs += std::chrono::duration<double, std::milli>(Clock::now() - sleepBegan).count();
            }
            if ((!completed->result || test.feature->GetState().isDisplayPreparing) && Clock::now() >= deadline)
                ++protectionTimeouts;
        }
        driverMs += std::chrono::duration<double, std::milli>(Clock::now() - pumpBegan).count();
        const bool done = admission.status == PartAdmissionStatus::Accepted && tickSucceeded
            && completed->result && !test.feature->GetState().isDisplayPreparing;
        if (done) { ++requestsCompleted; callbackMs += completed->elapsedMs; }
        check(done && completed->count == 1, "accepted scoped Part Start completes exactly once");
        return completed->result.value_or(PartSegmentationResult{});
    };
    const auto hasInput = [](const DataSnapshot& node, const char* role, const DataRevisionRef& expected) {
        if (!node) return false;
        return std::count_if(node->inputs.begin(), node->inputs.end(), [&](const auto& input) {
            return input.role == role;
        }) == 1 && std::any_of(node->inputs.begin(), node->inputs.end(), [&](const auto& input) {
            return input.role == role && input.source == expected;
        });
    };

    // d0d0660b 的累计门槛为 1024；同一临时输入的第 1025 次必须仍可发布。
    constexpr std::size_t submissions = 1024 + 1;
    for (std::size_t submission = 0; submission < submissions; ++submission) {
        const auto previous = test.feature->GetState();
        const auto previousScope = scopes.empty() ? DataEntityId{} : scopes.back();
        const auto result = start();
        check(result.status == PartResultStatus::Succeeded && result.partCount == 2
              && GetDataRevisionRefValid(result.resultSet), "every scoped Part Start beyond the former limit publishes two parts");
        if (result.status == PartResultStatus::Succeeded) {
            const auto graph = data->GetDataGraph();
            const auto node = data->GetData(graph, result.resultSet);
            const auto labels = data->GetData(graph, result.labelMap);
            const auto binding = data->GetDataBinding(graph, "analysis.parts.active");
            const auto state = test.feature->GetState();
            const auto parts = test.feature->GetPartSetSnapshot();
            check(node && labels && GetDataEntityIdValid(node->lifetimeScope)
                  && node->lifetimePolicy == DataLifetimePolicy::OwnerRetirement
                  && labels->lifetimeScope == node->lifetimeScope
                  && labels->lifetimePolicy == DataLifetimePolicy::OwnerRetirement,
                  "Part result retains producer retirement ownership");
            check(node && binding && binding->target == result.resultSet && state.resultSet == result.resultSet
                  && result.resultSet != previous.resultSet && state.labelMap == result.labelMap
                  && state.sourceRevision == source && state.status == PartSegmentationStatus::Succeeded
                  && parts && !parts->isStale && parts->sourceRevision == source,
                  "each Part publication becomes the readable current binding and valid public snapshot");
            check(result.resultRevision == 1 && state.resultRevision == result.resultRevision
                  && result.catalogRevision == 1
                  && parts && parts->resultRevision == result.resultRevision && parts->catalogRevision == result.catalogRevision,
                  "each independent Part Start publishes its own result and catalog revision 1");
            if (parts && parts->parts.size() == 2) {
                if (submission == 0) {
                    partSetId = parts->partSetId;
                    objectIds = {parts->parts[0].binding.object.objectId, parts->parts[1].binding.object.objectId};
                }
                check(partSetId != PartSetId{} && objectIds[0] != PartObjectId{} && objectIds[1] != PartObjectId{}
                      && parts->partSetId != PartSetId{} && state.partSetId == parts->partSetId
                      && (submission == 0 || parts->partSetId != partSetId)
                      && parts->parts[0].binding.object.objectId != PartObjectId{}
                      && parts->parts[1].binding.object.objectId != PartObjectId{},
                      "each independent Start publishes a distinct PartSet with valid object identities");
            } else check(false, "public Part snapshot contains the two independently known components");
            if (GetDataRevisionRefValid(previous.resultSet)) {
                check(labels && std::none_of(labels->inputs.begin(), labels->inputs.end(), [](const auto& input) {
                    return input.role == "previous-labels" || input.role == "previous-result";
                }), "independent Start does not invent previous generation inputs");
                check(data->GetData(graph, previous.labelMap) && data->GetData(graph, previous.resultSet)
                      && FeatureInternal::GetLifetimeState(*data, previousScope).status == DataLifetimeStatus::Published,
                      "kept previous nodes remain readable and their scope Published");
                if (submission == 1) firstChildLabels = result.labelMap;
            } else {
                check(labels && std::none_of(labels->inputs.begin(), labels->inputs.end(), [](const auto& input) {
                    return input.role == "previous-labels" || input.role == "previous-result";
                }), "first Part Start has no invented previous generation");
                ancestorLabels = result.labelMap;
                ancestorResult = result.resultSet;
            }
            if (node) scopes.push_back(node->lifetimeScope);
        }
        progress("public-start", submission == 0 || (submission + 1) % 128 == 0 || submission + 1 == submissions);
    }
    check(scopes.size() == submissions, "all 1025 Part publications succeeded on one temporary input");
    if (scopes.size() > 1) {
        const auto before = data->GetDataGraph();
        const auto bindingBefore = data->GetDataBinding(before, "analysis.parts.active");
        const auto ancestor = FeatureInternal::GetLifetimeState(*data, scopes.front());
        DataTransaction retirement;
        retirement.retireScopes.push_back({scopes.front(), DataLifetimeStatus::Published, ancestor.ownedRevisions, true});
        const auto retired = data->SetDataCommit(std::move(retirement));
        // 独立 Start 不再把上一次结果作为输入派生；旧结果保留到显式释放，释放应被接受。
        check(retired.status == DataCommitStatus::Succeeded
              || retired.status == DataCommitStatus::SucceededHistorical,
              "explicit retirement of a kept ancestor is accepted after independent Starts");
        const auto after = data->GetDataGraph();
        const auto bindingAfter = data->GetDataBinding(after, "analysis.parts.active");
        check(bindingBefore && bindingAfter
              && bindingAfter->revision == bindingBefore->revision && bindingAfter->target == bindingBefore->target
              && data->GetData(after, test.feature->GetState().resultSet),
              "explicit ancestor retirement keeps the current binding and latest result intact");
    }
    if (!scopes.empty()) {
        const auto previous = test.feature->GetState();
        data->rejectsPublication = true;
        const auto failed = start();
        data->rejectsPublication = false;
        check(failed.status == PartResultStatus::Failed && test.feature->GetState().resultSet == previous.resultSet
              && FeatureInternal::GetLifetimeState(*data, scopes.back()).status == DataLifetimeStatus::Published,
              "rejected Part publication preserves the previous result, binding, and owner scope");
        const auto recovered = start();
        check(recovered.status == PartResultStatus::Succeeded, "Part publishes again after commit rejection");
        if (const auto node = data->GetData(data->GetDataGraph(), recovered.resultSet)) scopes.push_back(node->lifetimeScope);
    }
    std::size_t clearRetirementCallbacks = 0;
    data->onRetirement = [&] {
        ++clearRetirementCallbacks;
        check(test.feature->SendRequest(GetRequest(PartSegmentationAction::Start)).status == PartAdmissionStatus::Busy
              && !test.feature->DetachHost(), "Part cleanup rejects reentrant mutation and detach until all state is cleared");
        check(FeatureInternal::GetOperationStateProvider(
                  test.feature.get(), test.host->attachmentId) != nullptr,
              "Rejected Part Detach keeps the D-12 operation-state provider for retry");
    };
    std::optional<PartSegmentationResult> cleared;
    check(test.feature->SendRequest(GetRequest(PartSegmentationAction::Clear),
              [&](PartSegmentationResult value) { cleared = std::move(value); }).status == PartAdmissionStatus::Accepted
          && cleared && cleared->status == PartResultStatus::Succeeded, "public Part Clear succeeds after repeated publication");
    data->onRetirement = {};
    check(clearRetirementCallbacks != 0, "Part Clear actually exercised retirement reentry");
    std::size_t notReleased = 0;
    int firstBadStatus = -1;
    for (const auto& scope : scopes) {
        const auto status = FeatureInternal::GetLifetimeState(*data, scope).status;
        if (status == DataLifetimeStatus::Released) continue;
        if (firstBadStatus < 0) firstBadStatus = static_cast<int>(status);
        ++notReleased;
    }
    std::cerr << "PART_SCOPE_CLEAR notReleased=" << notReleased << " total=" << scopes.size()
              << " firstBad=" << firstBadStatus << '\n';
    if (firstBadStatus >= 0) {
        for (const auto& scope : scopes) {
            const auto state = FeatureInternal::GetLifetimeState(*data, scope);
            if (state.status == DataLifetimeStatus::Released) continue;
            std::cerr << "PART_SCOPE_BLOCKERS count=" << state.blockers.size();
            for (std::size_t index = 0; index < std::min<std::size_t>(state.blockers.size(), 4); ++index)
                std::cerr << " owner=" << state.blockers[index].owner;
            std::cerr << '\n';
            break;
        }
    }
    check(notReleased == 0, "Part Clear releases every replaced scope after its display and payload owners end");
    check(test.feature->DetachHost(), "scoped Part lifecycle detaches without retirement debt");
    check(FeatureInternal::GetOperationStateProvider(
              test.feature.get(), test.host->attachmentId) == nullptr,
          "Successful Part Detach unregisters the D-12 operation-state provider");
    progress("complete", true);
    data->onProgress = {};
    return failures;
}

// D-01 private capture lifecycle: the per-gesture identity is created by
// getTarget, survives Host commit, is rolled back on Host rejection, rejects a
// stale result revision, and never survives Detach.
int GetPartCaptureLifecycleFailCount()
{
    int failureCount = 0;
    const auto check = [&](const bool condition, const char* name) {
        failureCount += GetCaseResult(condition, name) ? 0 : 1;
    };
    TestHost test(8, 512U * 1024U * 1024U, true);
    test.host->attachmentId = 1;
    const auto start = [&] {
        std::optional<PartSegmentationResult> result;
        if (test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
                [&](PartSegmentationResult value) { result = std::move(value); }).status
            != PartAdmissionStatus::Accepted) return false;
        return SendTicks(*test.feature, [&] { return result.has_value(); })
            && result && result->status == PartResultStatus::Succeeded;
    };
    const auto getGuard = [&] {
        return FeatureInternal::GetAttachedPartCaptureGuard(
            test.feature.get(), test.host->attachmentId);
    };
    bool isValid = test.Attach() && start();
    const auto first = test.feature->GetPartSetSnapshot();
    isValid = isValid && first && first->parts.size() == 2;
    check(isValid && getGuard(), "Part capture fixture attaches with a non-zero attachment");

    vtkNew<vtkRenderWindow> pickWindow;
    vtkNew<vtkRenderer> pickRenderer;
    std::shared_ptr<FeatureOverlay> pickOverlay;
    const auto setPickReady = [&]() -> bool {
        const auto service = test.views->GetOverlay("part-primary");
        auto next = service ? service->GetLastOverlay() : nullptr;
        if (!next) return false;
        if (pickOverlay != next) {
            if (pickOverlay) pickOverlay->DetachRenderer(pickRenderer);
            pickOverlay = std::move(next);
            pickOverlay->AttachRenderer(pickRenderer);
        }
        const auto snapshot = test.feature->GetPartSetSnapshot();
        if (!snapshot || snapshot->parts.empty()) return false;
        std::array<double, 6> bounds{};
        std::copy(snapshot->parts.front().metrics.inputPhysicalBounds.begin(),
            snapshot->parts.front().metrics.inputPhysicalBounds.end(),
            bounds.begin());
        pickRenderer->ResetCamera(bounds.data());
        test.views->SetPickRenderer(pickRenderer);
        HostSemanticTarget displayTarget;
        displayTarget.display.viewId = "part-primary";
        displayTarget.display.featureId = "part-segmentation";
        displayTarget.display.localId = "parts";
        displayTarget.display.data = test.feature->GetState().labelMap;
        test.host->displayTarget = std::move(displayTarget);
        test.host->isSemanticTargetValid = true;
        return true;
    };
    pickWindow->SetSize(256, 256);
    pickWindow->AddRenderer(pickRenderer);
    InteractionEvent click;
    click.viewId = "part-primary";
    click.actionId = "partSegmentation.select";
    click.eventKind = InteractionEventKind::SecondaryPress;
    click.isAltDown = true;
    click.x = 128;
    click.y = 128;

    isValid = isValid && setPickReady();
    auto guard = getGuard();
    isValid = isValid && guard;
    if (isValid) {
        const auto target = test.host->binding.getTarget(click);
        isValid = target.has_value();
        const bool isSameViewBlocked = isValid
            && !test.host->binding.getTarget(click).has_value();
        check(isSameViewBlocked,
            "Part capture rejects a second pick on the same view");
        if (!isValid) {
            if (pickOverlay) pickOverlay->DetachRenderer(pickRenderer);
            pickWindow->RemoveRenderer(pickRenderer);
            (void)test.feature->DetachHost();
            return failureCount;
        }
        guard->RollbackProvisional("part-primary", *target);
        const auto rePick = test.host->binding.getTarget(click);
        check(rePick.has_value(),
            "A Host-rejected pickup is rolled back so the same view can pick again");
        isValid = isValid && rePick.has_value();
        if (isValid) {
            const auto pressed = test.host->binding.onTargetInput(click, *rePick);
            // The registry commits a takeover that the Feature accepted; a
            // later rollback must not erase that committed capture.
            guard->CommitProvisional("part-primary", *rePick);
            guard->RollbackProvisional("part-primary", *rePick);
            click.eventKind = InteractionEventKind::SecondaryRelease;
            const auto released = test.host->binding.onTargetInput(click, *rePick);
            const auto snapshot = test.feature->GetPartSetSnapshot();
            bool isSelected = false;
            if (snapshot) {
                for (const auto& part : snapshot->parts) {
                    if (GetPartObjectText(part.binding.object.objectId) == rePick->objectId)
                        isSelected = part.presentation.isSelected;
                }
            }
            check(pressed.isHandled && pressed.isSucceeded
                    && released.isHandled && released.isSucceeded && isSelected,
                "Part capture survives a committed takeover through release");
        }
    }

    // Cross-result-revision rejection: the old capture cannot address the new
    // result, and the failed press releases it for a fresh pick.
    if (isValid) {
        const auto staleTarget = test.host->binding.getTarget(click);
        isValid = isValid && staleTarget.has_value() && start() && setPickReady();
        if (isValid) {
            const auto snapshot = test.feature->GetPartSetSnapshot();
            PartStatePatch patch;
            patch.isSelected = true;
            const auto stale = test.feature->SetPartState(
                *staleTarget, patch, snapshot ? snapshot->catalogRevision : 0);
            click.eventKind = InteractionEventKind::SecondaryPress;
            const auto rejected = test.host->binding.onTargetInput(click, *staleTarget);
            const auto rePick = test.host->binding.getTarget(click);
            check(stale.status == PartMutationStatus::StaleReference
                    && !rejected.isSucceeded && rePick.has_value(),
                "A capture from an older result revision is rejected and released");
            isValid = isValid && rePick.has_value();
        }
    }

    // Detach must clear every active capture; a fresh attach can pick again.
    if (isValid) {
        isValid = test.feature->DetachHost();
        check(isValid && !getGuard(),
            "Part capture guard leaves the attach registry on Detach");
        isValid = isValid && test.Attach() && start() && setPickReady();
        const auto target = isValid ? test.host->binding.getTarget(click) : std::nullopt;
        check(target.has_value(),
            "Re-attached Part Feature has no residual capture on the same view");
        if (target) {
            auto* reGuard = getGuard();
            if (reGuard) reGuard->RollbackProvisional("part-primary", *target);
        }
    }
    if (pickOverlay) pickOverlay->DetachRenderer(pickRenderer);
    pickWindow->RemoveRenderer(pickRenderer);
    (void)test.feature->DetachHost();
    return failureCount;
}

int GetPartLifecycleFailCount()
{
    const auto getDisplayFailureValid = [] {
        TestHost test;
        if (!test.Attach()) return false;
        std::optional<PartSegmentationResult> result;
        const auto start = [&] {
            result.reset();
            return test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
                [&](PartSegmentationResult value) { result = std::move(value); }).status
                == PartAdmissionStatus::Accepted
                && SendTicks(*test.feature, [&] { return result.has_value(); });
        };
        if (!start() || result->status != PartResultStatus::Succeeded) return false;
        const auto oldOperations = FeatureInternal::GetOperationStates(test.feature.get());
        const auto oldLabels = test.feature->GetState().labelMap;
        const auto overlayCount = test.views->GetOverlayCount();
        test.host->SetSceneRejected(true);
        if (!start() || result->status != PartResultStatus::Succeeded
            || test.feature->GetState().failureReason != PartFailureReason::DisplayFailed) return false;
        const auto operations = FeatureInternal::GetOperationStates(test.feature.get());
        const bool isOldDisplayRetained = operations.size() == 2 && !oldOperations.empty()
            && operations.front().status == HostInternal::FeatureRunStatus::Succeeded
            && operations.front().outputs.front() != oldLabels
            && operations.back().operation == oldOperations.front().operation
            && operations.back().stateRevision == oldOperations.front().stateRevision
            && test.views->GetOverlayCount() == overlayCount;
        test.host->SetSceneRejected(false);
        PartSegmentationRequest show = GetRequest(PartSegmentationAction::SetVisibility);
        show.isVisible = true;
        if (test.feature->SendRequest(show).status != PartAdmissionStatus::Accepted) return false;
        return isOldDisplayRetained && FeatureInternal::GetOperationStates(test.feature.get()).size() == 1
            && test.feature->DetachHost();
    };
    int failureCount = GetPreviousPartFailCount() + GetZeroAttachmentIdRejectedFailCount()
        + GetEditLifecycleFailCount() + GetPartCaptureLifecycleFailCount();
    {
        TestHost test(8, 512U * 1024U * 1024U, true);
        // Real Host supplies a non-zero attachment id; the D-01 private capture
        // guard is registered only for that attachment.
        test.host->attachmentId = 1;
        ConfigurableInputBindings settings;
        settings.SetOverride(std::string(PartSelectionBindingKeys::Select),
            InputBindingOverride::Replace,
            { InputTriggerKind::PointerPress, InputMouseButton::Secondary,
              static_cast<std::uint8_t>(InputModifierFlags::Alt), 0, 0 });
        bool isValid=test.Attach();
        auto interaction=std::make_shared<InteractionController>();
        InteractionControllerAccess::Start(*interaction,{{"part-primary",InteractionViewClass::ThreeD}},{},{});
        for(auto info:test.host->binding.actions)InteractionControllerAccess::Register(*interaction,std::move(info),{},{});
        isValid=interaction->ImportBindings(settings).GetIsSucceeded()&&isValid;
        std::optional<PartSegmentationResult> result;
        if (isValid) {
            isValid = test.feature->SendRequest(
                GetRequest(PartSegmentationAction::Start),
                [&](PartSegmentationResult value) { result = std::move(value); })
                .status == PartAdmissionStatus::Accepted;
        }
        isValid = isValid && SendTicks(*test.feature, [&] {
            return result.has_value();
        });
        const auto before = test.feature->GetPartSetSnapshot();
        isValid = isValid && result && result->status == PartResultStatus::Succeeded
            && before && before->parts.size() == 2
            && bool(test.host->binding.onTargetInput);
        std::shared_ptr<FeatureOverlay> pickOverlay;
        vtkNew<vtkRenderWindow> pickWindow;
        vtkNew<vtkRenderer> pickRenderer;
        bool isPickRendererAdded = false;
        bool isPickOverlayAttached = false;
        if (isValid) {
            pickWindow->SetSize(256, 256);
            pickWindow->AddRenderer(pickRenderer);
            isPickRendererAdded = true;
            const auto overlayService = test.views->GetOverlay("part-primary");
            pickOverlay = overlayService ? overlayService->GetLastOverlay() : nullptr;
            isValid = pickOverlay && before && !before->parts.empty();
            if (isValid) {
                pickOverlay->AttachRenderer(pickRenderer);
                isPickOverlayAttached = true;
                std::array<double, 6> bounds{};
                std::copy(before->parts.front().metrics.inputPhysicalBounds.begin(),
                    before->parts.front().metrics.inputPhysicalBounds.end(),
                    bounds.begin());
                pickRenderer->ResetCamera(bounds.data());
                test.views->SetPickRenderer(pickRenderer);
            }
        }
        if (isValid) {
            HostSemanticTarget displayTarget;
            displayTarget.display.viewId = "part-primary";
            displayTarget.display.featureId = "part-segmentation";
            displayTarget.display.localId = "parts";
            displayTarget.display.data = test.feature->GetState().labelMap;
            test.host->displayTarget = displayTarget;
            test.host->isSemanticTargetValid = true;
            InteractionEvent click;
            click.viewId = "part-primary";
            click.actionId="partSegmentation.select";
            click.eventKind = InteractionEventKind::SecondaryPress;
            click.isAltDown = true;
            click.x = 128;
            click.y = 128;
            // D-01 capture path: the Feature creates the per-gesture identity in
            // getTarget; the Host-facing target is only a Phase 1 projection.
            const auto target = test.host->binding.getTarget(click);
            isValid = target.has_value()
                // A second pick on the same view must not overwrite the active
                // capture before the gesture completes.
                && !test.host->binding.getTarget(click).has_value()
                && bool(test.host->binding.onTargetInput);
            if (isValid) {
                const auto picked = [&](const std::shared_ptr<const PartSetSnapshot>& snapshot) {
                    if (!snapshot) return std::shared_ptr<const PartSnapshot>{};
                    for (const auto& part : snapshot->parts) {
                        if (GetPartObjectText(part.binding.object.objectId) == target->objectId)
                            return std::shared_ptr<const PartSnapshot>(snapshot, &part);
                    }
                    return std::shared_ptr<const PartSnapshot>{};
                };
                const auto pressed = test.host->binding.onTargetInput(click, *target);
                const auto pendingPart = picked(test.feature->GetPartSetSnapshot());
                const bool isNotCommitted = pendingPart && !pendingPart->presentation.isSelected;
                const bool isBusy = interaction->ImportBindings(settings).GetIsSucceeded();
                click.eventKind = InteractionEventKind::PrimaryRelease;
                const auto unrelated = test.host->binding.onTargetInput(click, *target);
                const auto stillPendingPart = picked(test.feature->GetPartSetSnapshot());
                const bool isStillUncommitted = stillPendingPart
                    && !stillPendingPart->presentation.isSelected;
                const bool isStillBusy = interaction->ImportBindings(settings).GetIsSucceeded();
                click.eventKind = InteractionEventKind::SecondaryRelease;
                const auto released = test.host->binding.onTargetInput(click, *target);
                const auto afterPart = picked(test.feature->GetPartSetSnapshot());
                const auto restored = interaction->ImportBindings(settings).GetIsSucceeded();
                const bool selectedAfter = afterPart && afterPart->presentation.isSelected;
                const auto beforePart = picked(before);
                const bool selectedBefore = beforePart && beforePart->presentation.isSelected;
                isValid = pressed.isHandled && pressed.isSucceeded
                    && pendingPart && isNotCommitted && isBusy
                    && !unrelated.isHandled && unrelated.isSucceeded
                    && isStillUncommitted && isStillBusy
                    && released.isHandled && released.isSucceeded
                    && selectedAfter && !selectedBefore
                    && restored;
                if (!isValid) {
                    std::cerr << "Part click: press=" << pressed.isHandled
                        << '/' << pressed.isSucceeded
                        << " pending=" << static_cast<bool>(pendingPart)
                        << '/' << isNotCommitted << " busy=" << isBusy
                        << " unrelated=" << unrelated.isHandled
                        << '/' << unrelated.isSucceeded
                        << " stillPending=" << isStillUncommitted
                        << " stillBusy=" << isStillBusy
                        << " release=" << released.isHandled
                        << '/' << released.isSucceeded
                        << " selectedBefore=" << selectedBefore
                        << " selectedAfter=" << selectedAfter
                        << " restored=" << static_cast<int>(restored) << '\n';
                }
            }
        }
        if (isPickOverlayAttached && pickOverlay)
            pickOverlay->DetachRenderer(pickRenderer);
        if (isPickRendererAdded) pickWindow->RemoveRenderer(pickRenderer);
        if (!GetCaseResult(isValid,
                "Alt+secondary part selection commits only on secondary release"))
            ++failureCount;
        (void)test.feature->DetachHost();
    }
    {
        TestHost test;
        bool isValid = test.Attach();
        std::optional<PartSegmentationResult> result;
        isValid = isValid && test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) { result = std::move(value); }).status == PartAdmissionStatus::Accepted;
        isValid = isValid && SendTicks(*test.feature, [&] { return result.has_value(); });
        const auto fixed = test.feature->GetPartSetSnapshot();
        const auto original = test.data->GetDataBinding(test.data->GetDataGraph(), "analysis.parts.active");
        const auto setBinding = [&](std::optional<DataRevisionRef> target) {
            const auto binding = test.data->GetDataBinding(test.data->GetDataGraph(), "analysis.parts.active");
            if (!binding) return false;
            DataTransaction transaction;
            transaction.bindings.push_back({ binding->name, binding->revision, true, binding->target, target });
            return test.data->SetDataCommit(std::move(transaction)).status == DataCommitStatus::Succeeded;
        };
        isValid = isValid && fixed && original && setBinding({}) && setBinding(original->target);
        const auto external = test.data->GetDataGraph();
        isValid = isValid && test.feature->OnHostTick();
        const auto stale = test.feature->GetPartSetSnapshot();
        isValid = isValid && stale && stale->isStale && !fixed->isStale
            && test.feature->GetState().status == PartSegmentationStatus::Stale
            && test.views->GetOverlayCount() == 0
            && test.data->GetDataGraph().commitId == external.commitId;
        result.reset();
        isValid = isValid && test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) { result = std::move(value); }).status == PartAdmissionStatus::Accepted;
        isValid = isValid && SendTicks(*test.feature, [&] { return result.has_value(); })
            && result && result->status == PartResultStatus::Succeeded;
        result.reset();
        int cancelledCount = 0;
        isValid = isValid && test.feature->SendRequest(GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) { result = std::move(value); ++cancelledCount; }).status
                == PartAdmissionStatus::Accepted;
        isValid = isValid && setBinding({}) && setBinding(original->target);
        const auto changedCommit = test.data->GetDataGraph().commitId;
        isValid = isValid && SendTicks(*test.feature, [&] { return result.has_value(); })
            && result && result->status == PartResultStatus::Cancelled && cancelledCount == 1
            && test.feature->GetState().status == PartSegmentationStatus::Stale
            && test.data->GetDataGraph().commitId == changedCommit;
        isValid = test.feature->DetachHost() && isValid;
        const auto retained = test.data->GetDataBinding(test.data->GetDataGraph(), "analysis.parts.active");
        isValid = isValid && retained && original && retained->target == original->target;
        failureCount += GetCaseResult(isValid,
            "Part result binding ABA retires display and preserves external binding/history") ? 0 : 1;
    }
    failureCount += GetCaseResult(getDisplayFailureValid(),
        "Rejected Part display keeps old resources and operation while new outputs remain readable") ? 0 : 1;
    failureCount += GetCaseResult(
        GetSurfaceRetentionValid(),
        "Optional surface failure preserves complete business labels and catalog")
        ? 0 : 1;

    {
        TestHost test;
        const auto ownerThread = std::this_thread::get_id();
        const bool isAttached = test.Attach();
        const auto primaryBefore = test.data->GetPrimaryImage();
        std::optional<PartSegmentationResult> startResult;
        int startCount = 0;
        std::thread::id callbackThread;
        const auto start = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                ++startCount;
                callbackThread = std::this_thread::get_id();
                startResult = std::move(result);
            });
        int duplicateCount = 0;
        const auto duplicate = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult) { ++duplicateCount; });
        std::vector<double> progressValues;
        const bool didComplete = SendTicks(
            *test.feature,
            [&] { return startResult.has_value(); },
            [&] {
                progressValues.push_back(test.feature->GetState().progress);
            });
        const auto state = test.feature->GetState();
        const auto firstSnapshot = test.feature->GetPartSetSnapshot();
        const void* const firstLabel =
            test.views->GetOverlay("part-top")->GetLabelPointer();

        failureCount += GetCaseResult(
            isAttached
                && start.status == PartAdmissionStatus::Accepted
                && start.requestId != 0
                && duplicate.status == PartAdmissionStatus::Busy
                && duplicate.requestId == 0
                && duplicateCount == 0,
            "Start admission is bounded and rejects a duplicate") ? 0 : 1;
        failureCount += GetCaseResult(
            didComplete && startCount == 1 && startResult
                && startResult->requestId == start.requestId
                && startResult->status == PartResultStatus::Succeeded
                && startResult->partCount == 2
                && startResult->message.find("peakWorkingBytes=")
                    != std::string::npos
                && startResult->message.find("surfaceBytes=")
                    != std::string::npos
                && callbackThread == ownerThread,
            "Accepted Start completes exactly once on the owner thread") ? 0 : 1;
        failureCount += GetCaseResult(
            state.status == PartSegmentationStatus::Succeeded
                && state.progress == 1.0
                && !progressValues.empty()
                && std::is_sorted(
                    progressValues.begin(), progressValues.end())
                && progressValues.back() == 1.0
                && state.partCount == 2
                && state.resultRevision == 1
                && state.catalogRevision == 1
                && firstSnapshot
                && firstSnapshot->partSetId == state.partSetId
                && firstSnapshot->resultRevision == 1
                && firstSnapshot->catalogRevision == 1
                && firstSnapshot->parts.size() == 2
                && firstSnapshot->partSetId != PartSetId{}
                && firstSnapshot->parts[0].binding.object.objectId
                    != PartObjectId{}
                && GetDataRevisionRefValid(state.labelMap)
                && GetDataRevisionRefValid(state.partTable)
                && GetDataRevisionRefValid(state.resultSet)
                && firstLabel != nullptr
                && test.views->GetOverlayCount() == 4
                && test.host->GetActiveViews().size() == 4,
            "Successful commit publishes one overlay per supported View") ? 0 : 1;
        failureCount += GetCaseResult(
            primaryBefore && test.data->GetPrimaryImage()
                && primaryBefore->data->self
                    == test.data->GetPrimaryImage()->data->self
                && primaryBefore->binding->revision
                    == test.data->GetPrimaryImage()->binding->revision,
            "PartSegmentation leaves the primary Binding unchanged") ? 0 : 1;

        const auto firstResultSet = state.resultSet;
        test.views->GetOverlay("part-top")->SetFailNextAttach();
        std::optional<PartSegmentationResult> replaceResult;
        const auto replace = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                replaceResult = std::move(result);
            });
        const bool didReplace = SendTicks(
            *test.feature, [&] { return replaceResult.has_value(); });
        const auto restored = test.feature->GetState();
        const auto restoredSnapshot = test.feature->GetPartSetSnapshot();
        const void* const restoredLabel =
            test.views->GetOverlay("part-top")->GetLabelPointer();
        failureCount += GetCaseResult(
            replace.status == PartAdmissionStatus::Accepted
                && didReplace && replaceResult
                && replaceResult->status == PartResultStatus::Succeeded
                && restored.failureReason == PartFailureReason::DisplayFailed
                && restored.status == PartSegmentationStatus::Succeeded
                && restored.resultRevision == 1
                && restored.catalogRevision == 1
                && restoredSnapshot && restoredSnapshot != firstSnapshot
                && restoredSnapshot->partSetId != firstSnapshot->partSetId
                && restored.resultSet != firstResultSet
                && GetDataRevisionRefValid(restored.labelMap)
                && restoredLabel == firstLabel
                && test.views->GetOverlayCount() == 4
                && test.host->GetActiveViews().size() == 4,
            "Display failure preserves new committed data and the previous display") ? 0 : 1;
        failureCount += GetCaseResult(
            startResult && startResult->status == PartResultStatus::Succeeded
                && replaceResult
                && (replaceResult->status == PartResultStatus::Succeeded
                    || replaceResult->status == PartResultStatus::SucceededWithDisplayFailure)
                && restoredSnapshot
                && restoredSnapshot->partSetId != firstSnapshot->partSetId,
            "Two consecutive Starts each succeed with distinct PartSet ids") ? 0 : 1;

        auto hide = GetRequest(PartSegmentationAction::SetVisibility);
        hide.isVisible = false;
        int hideCount = 0;
        PartSegmentationResult hideResult;
        const auto hideAdmission = test.feature->SendRequest(
            std::move(hide),
            [&](PartSegmentationResult result) {
                ++hideCount;
                hideResult = std::move(result);
            });
        failureCount += GetCaseResult(
            hideAdmission.status == PartAdmissionStatus::Accepted
                && hideCount == 1
                && hideResult.status == PartResultStatus::Succeeded
                && test.views->GetOverlayCount() == 0
                && test.host->GetActiveViews().empty()
                && !test.feature->GetState().isOverlayVisible,
            "Visibility off removes all Part overlays") ? 0 : 1;

        auto show = GetRequest(PartSegmentationAction::SetVisibility);
        show.isVisible = true;
        int showCount = 0;
        const auto showAdmission = test.feature->SendRequest(
            std::move(show),
            [&](PartSegmentationResult result) {
                if (result.status == PartResultStatus::Succeeded) ++showCount;
            });
        failureCount += GetCaseResult(
            showAdmission.status == PartAdmissionStatus::Accepted
                && showCount == 1
                && test.views->GetOverlayCount() == 4
                && test.host->GetActiveViews().size() == 4
                && test.feature->GetState().isOverlayVisible
                && test.views->GetOverlay("part-top")->GetLabelPointer()
                    != nullptr,
            "Visibility on rebinds the committed label image") ? 0 : 1;

        std::optional<PartSegmentationResult> nextResult;
        const auto next = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                nextResult = std::move(result);
            });
        const bool didCommitNext = SendTicks(
            *test.feature, [&] { return nextResult.has_value(); });
        const void* const nextLabel =
            test.views->GetOverlay("part-top")->GetLabelPointer();
        const auto nextSnapshot = test.feature->GetPartSetSnapshot();
        failureCount += GetCaseResult(
            next.status == PartAdmissionStatus::Accepted
                && didCommitNext && nextResult
                && nextResult->status == PartResultStatus::Succeeded
                && nextResult->resultRevision == 1
                && nextSnapshot
                && nextSnapshot != firstSnapshot
                && nextSnapshot->partSetId != firstSnapshot->partSetId
                && nextSnapshot->catalogRevision == 1
                && nextResult->resultSet != restored.resultSet
                && nextLabel != nullptr
                && GetDataRevisionRefValid(nextResult->partTable),
            "Successful replacement atomically swaps the label generation")
            ? 0 : 1;

        int clearCount = 0;
        const auto clear = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Clear),
            [&](PartSegmentationResult result) {
                if (result.status == PartResultStatus::Succeeded) ++clearCount;
            });
        const auto cleared = test.feature->GetState();
        failureCount += GetCaseResult(
            clear.status == PartAdmissionStatus::Accepted
                && clearCount == 1
                && cleared.status == PartSegmentationStatus::Idle
                && cleared.partCount == 0
                && !test.feature->GetPartSetSnapshot()
                && !GetDataRevisionRefValid(cleared.resultSet)
                && test.views->GetOverlayCount() == 0
                && test.host->GetActiveViews().empty(),
            "Clear retires the catalog and display") ? 0 : 1;
        std::optional<PartSegmentationResult> restartedResult;
        const auto restarted = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                restartedResult = std::move(result);
            });
        const bool didRestart = SendTicks(
            *test.feature, [&] { return restartedResult.has_value(); });
        const auto restartedSnapshot = test.feature->GetPartSetSnapshot();
        failureCount += GetCaseResult(
            restarted.status == PartAdmissionStatus::Accepted
                && didRestart && restartedResult
                && restartedResult->status == PartResultStatus::Succeeded
                && restartedSnapshot
                && restartedSnapshot->partSetId != firstSnapshot->partSetId
                && restartedSnapshot->resultRevision == 1
                && restartedSnapshot->catalogRevision == 1,
            "Clear makes the next result a new PartSet generation") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Clean lifecycle detaches successfully") ? 0 : 1;
    }

    {
        TestHost test(8, 1);
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> result;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                result = std::move(value);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return result.has_value(); });
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && result
                && result->failureReason == PartFailureReason::BudgetExceeded
                && result->message.find("requiredBytes=")
                    != std::string::npos
                && result->message.find("maxWorkingBytes=1")
                    != std::string::npos
                && test.feature->GetState().progress < 1.0,
            "Budget failure reports exact required and configured bytes")
            ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Budget failure remains detachable") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> firstResult;
        const auto first = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                firstResult = std::move(result);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return firstResult.has_value(); });
        const auto firstSnapshot = test.feature->GetPartSetSnapshot();
        PartStatePatch namePatch;
        namePatch.name = "retained name";
        namePatch.isReviewed = true;
        const auto named = firstSnapshot
            ? test.feature->SetPartState(
                firstSnapshot->parts[0].binding,
                namePatch,
                firstSnapshot->catalogRevision)
            : PartMutationResult{};
        const auto namedSnapshot = test.feature->GetPartSetSnapshot();
        const auto namedAgain = namedSnapshot
            ? test.feature->SetPartState(
                namedSnapshot->parts[0].binding,
                namePatch,
                namedSnapshot->catalogRevision)
            : PartMutationResult{};
        failureCount += GetCaseResult(
            isAttached
                && first.status == PartAdmissionStatus::Accepted
                && didComplete && firstResult && firstSnapshot
                && named.status == PartMutationStatus::Succeeded
                && named.catalogRevision == 2
                && namedSnapshot
                && namedSnapshot != firstSnapshot
                && namedSnapshot->resultRevision == 1
                && namedSnapshot->parts[0].userState.name == "retained name"
                && namedSnapshot->parts[0].userState.isReviewed
                && namedAgain.status == PartMutationStatus::Succeeded
                && namedAgain.catalogRevision == 2,
            "Part state mutation is immutable, versioned, and idempotent")
            ? 0 : 1;

        PartStatePatch selectPatch;
        selectPatch.isSelected = true;
        const auto previousDeltaCount = test.host->GetSceneDeltaCount();
        test.host->SetSceneRejected(true);
        const auto rejectedSelection = test.feature->SetPartState(
            namedSnapshot->parts[0].binding,
            selectPatch,
            namedSnapshot->catalogRevision);
        test.host->SetSceneRejected(false);
        failureCount += GetCaseResult(
            rejectedSelection.status == PartMutationStatus::DisplayFailed
                && rejectedSelection.catalogRevision
                    == namedSnapshot->catalogRevision
                && test.feature->GetPartSetSnapshot() == namedSnapshot
                && test.host->GetSceneDeltaCount() == previousDeltaCount,
            "Rejected frame intent preserves the Part catalog") ? 0 : 1;
        const auto selectedFirst = test.feature->SetPartState(
            namedSnapshot->parts[0].binding,
            selectPatch,
            namedSnapshot->catalogRevision);
        const auto selectedSnapshot = test.feature->GetPartSetSnapshot();
        const auto selectedSecond = test.feature->SetPartState(
            selectedSnapshot->parts[1].binding,
            selectPatch,
            selectedSnapshot->catalogRevision);
        const auto finalSelection = test.feature->GetPartSetSnapshot();
        failureCount += GetCaseResult(
            selectedFirst.status == PartMutationStatus::Succeeded
                && selectedSecond.status == PartMutationStatus::Succeeded
                && test.host->GetSceneDeltaCount() == previousDeltaCount + 4
                && test.host->GetLastSceneDelta().inputs.back().role == "result-set"
                && test.host->GetLastSceneDelta().inputs.back().source == test.feature->GetState().resultSet
                && finalSelection
                && !finalSelection->parts[0].presentation.isSelected
                && finalSelection->parts[1].presentation.isSelected
                && test.feature->GetState().resultRevision == 1,
            "Part selection remains singular without changing result revision")
            ? 0 : 1;

        PartMutationResult wrongThread;
        std::thread mutationCaller([&] {
            PartStatePatch patch;
            patch.isVisible = false;
            wrongThread = test.feature->SetPartState(
                finalSelection->parts[0].binding,
                patch,
                finalSelection->catalogRevision);
        });
        mutationCaller.join();

        std::optional<PartSegmentationResult> replacementResult;
        const auto replacement = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                replacementResult = std::move(result);
            });
        PartStatePatch busyPatch;
        busyPatch.isVisible = false;
        const auto busyMutation = test.feature->SetPartState(
            finalSelection->parts[0].binding,
            busyPatch,
            finalSelection->catalogRevision);
        const bool didReplace = SendTicks(
            *test.feature, [&] { return replacementResult.has_value(); });
        const auto replacedSnapshot = test.feature->GetPartSetSnapshot();
        failureCount += GetCaseResult(
            wrongThread.status == PartMutationStatus::Unavailable
                && replacement.status == PartAdmissionStatus::Accepted
                && busyMutation.status == PartMutationStatus::Busy
                && didReplace && replacementResult && replacedSnapshot
                && replacedSnapshot->partSetId != firstSnapshot->partSetId
                && replacedSnapshot->resultRevision == 1
                && replacedSnapshot->catalogRevision == 1
                && replacedSnapshot->parts[0].userState.name.empty()
                && !replacedSnapshot->parts[0].userState.isReviewed
                && !replacedSnapshot->parts[1].presentation.isSelected,
            "Independent Start replaces the PartSet and rejects concurrent mutation")
            ? 0 : 1;

        test.data->SetPrimaryImage(BuildImage(8));
        const bool didStale = test.feature->OnHostTick();
        const auto staleSnapshot = test.feature->GetPartSetSnapshot();
        const auto staleMutation = staleSnapshot
            ? test.feature->SetPartState(
                staleSnapshot->parts[0].binding,
                busyPatch,
                staleSnapshot->catalogRevision)
            : PartMutationResult{};
        failureCount += GetCaseResult(
            didStale && staleSnapshot && staleSnapshot->isStale
                && staleMutation.status
                    == PartMutationStatus::StaleReference
                && test.feature->DetachHost(),
            "Stale snapshot remains readable but rejects mutation") ? 0 : 1;
    }

    {
        TestHost test;
        test.data->SetPrimaryImage(BuildSoaImage());
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> result;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                result = std::move(value);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return result.has_value(); });
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && result
                && result->status == PartResultStatus::Succeeded
                && result->failureReason == PartFailureReason::None
                && GetDataRevisionRefValid(result->resultSet)
                && test.views->GetOverlayCount() == 4,
            "DataGraph bridge normalizes non-standard scalar layout")
            ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Normalized scalar layout remains detachable") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        test.views->GetOverlay("part-top")->SetFailNextAttach();
        std::optional<PartSegmentationResult> failedResult;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                failedResult = std::move(result);
            });
        const bool didFail = SendTicks(
            *test.feature, [&] { return failedResult.has_value(); });
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didFail && failedResult
                && failedResult->status == PartResultStatus::Succeeded
                && test.feature->GetState().failureReason == PartFailureReason::DisplayFailed
                && GetDataRevisionRefValid(failedResult->resultSet)
                && test.views->GetOverlayCount() == 0
                && test.host->GetActiveViews().empty(),
            "Partial overlay failure does not roll back committed data") ? 0 : 1;

        std::optional<PartSegmentationResult> retryResult;
        const auto retry = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                retryResult = std::move(result);
            });
        const bool didRetry = SendTicks(
            *test.feature, [&] { return retryResult.has_value(); });
        failureCount += GetCaseResult(
            retry.status == PartAdmissionStatus::Accepted
                && didRetry && retryResult
                && retryResult->status == PartResultStatus::Succeeded
                && test.views->GetOverlayCount() == 4,
            "Display failure leaves the Feature retryable") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Retried lifecycle detaches successfully") ? 0 : 1;
    }

    {
        TestHost test;
        (void)test.data->SetPrimaryImage(BuildImage(8), BuildMask());
        const bool isAttached = test.Attach();
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto pendingClear = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Clear));
        const bool didComplete = SendTicks(
            *test.feature,
            [&] {
                return test.feature->GetState().status
                    != PartSegmentationStatus::Running;
            });
        const auto state = test.feature->GetState();
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && pendingClear.status == PartAdmissionStatus::Busy
                && didComplete
                && state.status == PartSegmentationStatus::Succeeded
                && state.partCount == 2
                && GetDataRevisionRefValid(state.partTable)
                && test.views->GetOverlayCount() == 4,
            "Finite nonzero masks keep voxels without integer truncation") ? 0 : 1;
        const auto clear = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Clear));
        failureCount += GetCaseResult(
            clear.status == PartAdmissionStatus::Accepted
                && test.feature->GetState().status
                    == PartSegmentationStatus::Idle
                && test.feature->DetachHost(),
            "A null Start callback does not retain or wedge the request") ? 0 : 1;
    }

    {
        TestHost test;
        (void)test.data->SetPrimaryImage(BuildCheckerImage());
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> result;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                result = std::move(value);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return result.has_value(); });
        const auto state = test.feature->GetState();
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && result
                && result->status == PartResultStatus::Succeeded
                && state.status == PartSegmentationStatus::Succeeded
                && state.partCount > 4096 && GetDataRevisionRefValid(state.labelMap),
            "Complete labels and catalog preserve all business parts") ? 0 : 1;
        const auto parts = test.feature->GetPartSetSnapshot();
        const auto surface = test.views->GetOverlay("part-primary");
        const auto beforeMaximum = surface->GetMaxSurfaceLabel();
        PartStatePatch selected; selected.isSelected = true;
        const auto mutation = parts && !parts->parts.empty()
            ? test.feature->SetPartState(parts->parts.back().binding, selected, parts->catalogRevision)
            : PartMutationResult{};
        const bool refreshed = SendTicks(*test.feature, [&] { return surface->GetMaxSurfaceLabel() > 4096; });
        failureCount += GetCaseResult(beforeMaximum > 4096
            && mutation.status == PartMutationStatus::Succeeded && refreshed
            && test.feature->GetState().labelMap == state.labelMap
            && test.feature->GetState().partCount == state.partCount,
            "Display already includes parts beyond the former quota before selection") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Complete part surface display remains detachable") ? 0 : 1;
    }

    {
        TestHost test(64);
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> changedResult;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                changedResult = std::move(result);
            });
        (void)test.data->SetPrimaryImage(BuildImage(8));
        const bool didComplete = SendTicks(
            *test.feature, [&] { return changedResult.has_value(); });
        const auto state = test.feature->GetState();
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && changedResult
                && changedResult->status == PartResultStatus::Failed
                && changedResult->failureReason
                    == PartFailureReason::SourceChanged
                && state.status == PartSegmentationStatus::Stale
                && state.failureReason == PartFailureReason::SourceChanged
                && test.views->GetOverlayCount() == 0,
            "Source identity change rejects a late candidate") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Stale lifecycle remains read-only and detachable") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> result;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                result = std::move(value);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return result.has_value(); });
        (void)test.data->SetPrimaryImage(BuildImage(8));
        const bool staleTick = test.feature->OnHostTick();
        const auto staleSnapshot = test.feature->GetPartSetSnapshot();
        auto hide = GetRequest(PartSegmentationAction::SetVisibility);
        hide.isVisible = false;
        const auto hideAdmission = test.feature->SendRequest(
            std::move(hide));
        auto show = GetRequest(PartSegmentationAction::SetVisibility);
        show.isVisible = true;
        const auto showAdmission = test.feature->SendRequest(
            std::move(show));
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && result
                && result->status == PartResultStatus::Succeeded
                && staleTick
                && test.feature->GetState().status
                    == PartSegmentationStatus::Stale
                && staleSnapshot
                && staleSnapshot->isStale
                && staleSnapshot->sourceRevision == result->sourceRevision
                && hideAdmission.status == PartAdmissionStatus::Accepted
                && showAdmission.status == PartAdmissionStatus::Accepted
                && test.views->GetOverlayCount() == 0
                && test.host->GetActiveViews().empty(),
            "Stale labels cannot be made visible again") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Retired stale display detaches successfully") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> result;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                result = std::move(value);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return result.has_value(); });
        test.host->SetFailActiveViews(true);
        (void)test.data->SetPrimaryImage(BuildImage(8));
        const bool firstStaleTick = test.feature->OnHostTick();
        const auto pendingCleanup = test.feature->GetState();
        const bool retiredLocalDisplay =
            test.views->GetOverlayCount() == 0
            && test.host->GetActiveViews().size() == 4
            && test.views->GetOverlay("part-top")->GetLabelPointer()
                == nullptr;
        test.host->SetFailActiveViews(false);
        const bool retryStaleTick = test.feature->OnHostTick();
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && result
                && result->status == PartResultStatus::Succeeded
                && firstStaleTick
                && pendingCleanup.status == PartSegmentationStatus::Stale
                && pendingCleanup.progress == 0.0
                && retiredLocalDisplay
                && retryStaleTick
                && test.views->GetOverlayCount() == 0
                && test.host->GetActiveViews().empty(),
            "Stale cleanup retires local overlays and retries Host metadata")
            ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Retried stale cleanup remains detachable") ? 0 : 1;
    }

    {
        TestHost test(8);
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> startResult;
        int startCount = 0;
        const auto start = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult result) {
                ++startCount;
                startResult = std::move(result);
            });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        int stopCount = 0;
        const auto stop = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Stop),
            [&](PartSegmentationResult result) {
                if (result.status == PartResultStatus::Succeeded) ++stopCount;
            });
        const bool didCancel = SendTicks(
            *test.feature, [&] { return startResult.has_value(); });
        failureCount += GetCaseResult(
            isAttached
                && start.status == PartAdmissionStatus::Accepted
                && stop.status == PartAdmissionStatus::Accepted
                && stopCount == 1
                && didCancel && startCount == 1 && startResult
                && startResult->status == PartResultStatus::Cancelled
                && startResult->failureReason == PartFailureReason::Cancelled
                && test.feature->GetState().status
                    == PartSegmentationStatus::Cancelled
                && test.feature->GetState().progress < 1.0,
            "Stop cancels an accepted but uncommitted candidate") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Cancelled lifecycle detaches successfully") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        test.host->SetDeferOwnerCompletes(true);
        std::optional<PartSegmentationResult> result;
        int callbackCount = 0;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                ++callbackCount;
                result = std::move(value);
            });
        const bool didQueue = SendTicks(
            *test.feature,
            [&] {
                return test.host->GetPendingOwnerCompleteCount() == 1;
            });
        test.views->ClearFeaturePort("part-top");
        test.host->SendOwnerCompletions();
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didQueue && callbackCount == 1 && result
                && result->status == PartResultStatus::Succeeded
                && result->failureReason == PartFailureReason::None
                && GetDataRevisionRefValid(test.feature->GetState().labelMap)
                && test.feature->GetPartSetSnapshot(),
            "Detached target View cannot invalidate completed labels and catalog") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "View-stale completion remains detachable") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        PartSegmentationAdmission otherThread;
        std::thread caller([&] {
            otherThread = test.feature->SendRequest(
                GetRequest(PartSegmentationAction::Clear));
        });
        caller.join();
        failureCount += GetCaseResult(
            isAttached
                && otherThread.status == PartAdmissionStatus::Unavailable,
            "Requests from a non-owner thread are rejected") ? 0 : 1;
        failureCount += GetCaseResult(
            test.feature->DetachHost(),
            "Owner thread can still detach after a rejected request") ? 0 : 1;
    }

    {
        TestHost test;
        const bool isAttached = test.Attach();
        std::optional<PartSegmentationResult> result;
        const auto admission = test.feature->SendRequest(
            GetRequest(PartSegmentationAction::Start),
            [&](PartSegmentationResult value) {
                result = std::move(value);
            });
        const bool didComplete = SendTicks(
            *test.feature, [&] { return result.has_value(); });
        test.host->SetFailActiveViews(true);
        const bool firstDetach = test.feature->DetachHost();
        const auto stateAfterFailure = test.feature->GetState();
        const bool clearedLocally =
            test.views->GetOverlayCount() == 0
            && test.host->GetActiveViews().size() == 4
            && stateAfterFailure.status == PartSegmentationStatus::Idle
            && !GetDataRevisionRefValid(stateAfterFailure.resultSet);
        test.host->SetFailActiveViews(false);
        const bool retryDetach = test.feature->DetachHost();
        failureCount += GetCaseResult(
            isAttached
                && admission.status == PartAdmissionStatus::Accepted
                && didComplete && result
                && result->status == PartResultStatus::Succeeded
                && !firstDetach && clearedLocally
                && retryDetach
                && test.views->GetOverlayCount() == 0
                && test.host->GetActiveViews().empty(),
            "Detach failure retires local data and retries Host metadata") ? 0 : 1;
    }

    return failureCount;
}
