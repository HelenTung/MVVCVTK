// 测试用途：验证零件叠加显示、选择状态和颜色投影。
#include "PartSegmentationTestCases.h"

#include "Model/PartCatalog.h"
#include "Render/PartRenderStateTable.h"
#include "Render/Strategies/PartOverlayStrategies.h"
#include "Render/Internal/PartSurfaceProductBuilder.h"

#include <vtkActor.h>
#include <vtkProperty.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <stdexcept>
#include <vtkImageData.h>
#include <vtkImageProperty.h>
#include <vtkImageResliceMapper.h>
#include <vtkImageSlice.h>
#include <vtkLookupTable.h>
#include <vtkMatrix3x3.h>
#include <vtkNew.h>
#include <vtkPlane.h>
#include <vtkPolyDataMapper.h>
#include <vtkPolyDataNormals.h>
#include <vtkCellData.h>
#include <vtkIdList.h>
#include <vtkPointData.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkUnsignedIntArray.h>
#include <vtkTextActor.h>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <limits>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

bool GetCaseResult(const bool passed, const std::string_view name)
{
    std::cout << (passed ? "[PASS] " : "[FAIL] ") << name << '\n';
    return passed;
}

vtkSmartPointer<vtkImageData> BuildLabelImage()
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->AllocateScalars(VTK_UNSIGNED_INT, 1);
    auto* labels = static_cast<unsigned int*>(image->GetScalarPointer());
    std::fill(labels, labels + 64, 0U);
    labels[0] = 1U;
    labels[63] = 2U;
    return image;
}

PartCatalog BuildRenderCatalog(const bool swapLabels = false)
{
    PartCatalog catalog;
    catalog.partSetId = { 1, 2 };
    catalog.resultRevision = 1;
    catalog.catalogRevision = 1;
    catalog.partsByLabel.resize(3);
    const std::array<PartObjectId, 2> ids{ {
        { 10, 11 }, { 20, 21 }
    } };
    for (PartLabelId label = 1; label <= 2; ++label) {
        const std::size_t objectIndex = swapLabels
            ? static_cast<std::size_t>(2U - label)
            : static_cast<std::size_t>(label - 1U);
        auto& entry = catalog.partsByLabel[label];
        entry.labelId = label;
        entry.objectId = ids[objectIndex];
        entry.presentation.color = GetPartStableColor(entry.objectId);
        catalog.labelByObject.emplace(entry.objectId, label);
    }
    return catalog;
}

class PartControlStub final : public PartOverlayControl {
public:
    explicit PartControlStub(const bool isFailing = false)
        : m_isFailing(isFailing)
    {
    }

    bool SetPartStates(
        const PartRenderStateTable& states) noexcept override
    {
        ++m_setCount;
        if (m_isFailing) return false;
        m_states = states;
        return true;
    }

    const PartRenderStateTable& GetStates() const noexcept
    {
        return m_states;
    }

    int GetSetCount() const noexcept { return m_setCount; }

private:
    PartRenderStateTable m_states;
    int m_setCount = 0;
    bool m_isFailing = false;
};

class PartiallyFailingControl final : public PartOverlayControl {
public:
    bool SetPartStates(
        const PartRenderStateTable& states) noexcept override
    {
        ++m_setCount;
        m_states = states;
        if (!m_hasFailed) {
            m_hasFailed = true;
            return false;
        }
        return true;
    }

    const PartRenderStateTable& GetStates() const noexcept
    {
        return m_states;
    }

    int GetSetCount() const noexcept { return m_setCount; }

private:
    PartRenderStateTable m_states;
    int m_setCount = 0;
    bool m_hasFailed = false;
};

std::uint64_t GetWorkingSetBytes() noexcept
{
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    return GetProcessMemoryInfo(
        GetCurrentProcess(), &counters, sizeof(counters))
        ? static_cast<std::uint64_t>(counters.WorkingSetSize)
        : 0;
}

vtkPolyData* GetFormalSurface(vtkPolyDataMapper* mapper)
{
    auto* normals=mapper ? vtkPolyDataNormals::SafeDownCast(mapper->GetInputAlgorithm()) : nullptr;
    return normals ? vtkPolyData::SafeDownCast(normals->GetInput()) : nullptr;
}

bool GetGeometryExactlyShared(vtkPolyDataMapper* mapper,vtkPolyData* formal)
{
    auto* display=mapper ? mapper->GetInput() : nullptr;
    if(!display || !formal || GetFormalSurface(mapper)!=formal
        || display->GetPoints()!=formal->GetPoints()
        || display->GetNumberOfCells()!=formal->GetNumberOfCells()
        || display->GetCellData()->GetScalars()!=formal->GetCellData()->GetScalars()
        || !display->GetPointData()->GetNormals())return false;
    vtkNew<vtkIdList> first; vtkNew<vtkIdList> second;
    for(vtkIdType cell=0;cell<formal->GetNumberOfCells();++cell) {
        formal->GetCellPoints(cell,first);display->GetCellPoints(cell,second);
        if(first->GetNumberOfIds()!=second->GetNumberOfIds())return false;
        for(vtkIdType i=0;i<first->GetNumberOfIds();++i)if(first->GetId(i)!=second->GetId(i))return false;
    }
    return true;
}

} // namespace

int GetPartDisplayFailCount()
{
    int failureCount = 0;
    const auto labels = BuildLabelImage();
    auto surfaceLabels =
        std::make_shared<std::vector<std::uint32_t>>(64, 0U);
    for (int z = 1; z <= 2; ++z) {
        for (int y = 1; y <= 2; ++y) {
            for (int x = 1; x <= 2; ++x) {
                (*surfaceLabels)[static_cast<std::size_t>(
                    x + 4 * (y + 4 * z))] = 1U;
            }
        }
    }
    PartSurfaceBuildRequest surfaceRequest;
    surfaceRequest.extent = { 0, 3, 0, 3, 0, 3 };
    surfaceRequest.dimensions = { 4, 4, 4 };
    surfaceRequest.labels = surfaceLabels;
    surfaceRequest.partCount = 1;
    surfaceRequest.maxWorkingBytes = 1024U * 1024U;
    const std::uint64_t surfaceRssBefore = GetWorkingSetBytes();
    std::uint64_t surfaceRssPeak = surfaceRssBefore;
    const auto surfaceProduct = PartSurfaceProductBuilder::BuildProduct(
        surfaceRequest, {},
        [&surfaceRssPeak](double) {
            surfaceRssPeak = std::max(
                surfaceRssPeak, GetWorkingSetBytes());
        });
    const std::uint64_t surfaceRssAfter = GetWorkingSetBytes();
    std::cout
        << "PART_SURFACE_RSS: before=" << surfaceRssBefore
        << " peak=" << surfaceRssPeak
        << " after=" << surfaceRssAfter
        << " product="
        << (surfaceProduct.product
            ? surfaceProduct.product->actualBytes : 0)
        << '\n';

    vtkNew<vtkRenderer> surfaceRenderer;
    auto surface = std::make_shared<PartSurfaceOverlayStrategy>();
    if (surfaceProduct.product) {
        surface->SetInputData(surfaceProduct.product->surface);
    }
    surface->AttachRenderer(surfaceRenderer);
    vtkNew<vtkRenderer> secondSurfaceRenderer;
    auto secondSurface =
        std::make_shared<PartSurfaceOverlayStrategy>();
    if (surfaceProduct.product) {
        secondSurface->SetInputData(surfaceProduct.product->surface);
    }
    secondSurface->AttachRenderer(secondSurfaceRenderer);
    auto getSurfaceInput = [](vtkRenderer* renderer) {
        auto* props = renderer ? renderer->GetViewProps() : nullptr;
        if (!props) return static_cast<vtkPolyData*>(nullptr);
        props->InitTraversal();
        auto* actor = vtkActor::SafeDownCast(props->GetNextProp());
        auto* mapper = actor
            ? vtkPolyDataMapper::SafeDownCast(actor->GetMapper())
            : nullptr;
        return GetFormalSurface(mapper);
    };
    failureCount += GetCaseResult(
        surfaceProduct.failureReason == PartFailureReason::None
            && surfaceProduct.product
            && surfaceProduct.product->surface
            && surfaceProduct.product->surface->GetNumberOfCells() > 0
            && surfaceProduct.product->actualBytes > 0
            && surfaceRssBefore > 0
            && surfaceRssPeak >= surfaceRssBefore
            && surfaceRssAfter > 0
            && surfaceRenderer->GetViewProps()->GetNumberOfItems() == 2
            && secondSurfaceRenderer->GetViewProps()
                ->GetNumberOfItems() == 2
            && !vtkTextActor::SafeDownCast(surfaceRenderer->GetViewProps()->GetItemAsObject(0))
            && !vtkTextActor::SafeDownCast(surfaceRenderer->GetViewProps()->GetItemAsObject(1))
            && getSurfaceInput(surfaceRenderer)
                == surfaceProduct.product->surface.GetPointer()
            && getSurfaceInput(secondSurfaceRenderer)
                == surfaceProduct.product->surface.GetPointer(),
        "Surface overlays share one materialized polydata product") ? 0 : 1;
    surface->DetachRenderer(surfaceRenderer);
    secondSurface->DetachRenderer(secondSurfaceRenderer);
    failureCount += GetCaseResult(
        surfaceRenderer->GetViewProps()->GetNumberOfItems() == 0,
        "Surface overlay detaches its aggregate prop") ? 0 : 1;

    const auto cancelledSurface =
        PartSurfaceProductBuilder::BuildProduct(
            surfaceRequest, [] { return true; }, {});
    failureCount += GetCaseResult(
        cancelledSurface.failureReason == PartFailureReason::Cancelled
            && !cancelledSurface.product,
        "Cancelled surface extraction publishes no partial product")
        ? 0 : 1;

    // 用旋转方向、非零 extent 和两个离散标签核验边界裁取不改变表面。
    PartSurfaceBuildRequest boundedRequest;
    boundedRequest.extent = {10,33,-8,15,1,24};
    boundedRequest.dimensions = {24,24,24};
    boundedRequest.spacing = {0.5,0.75,1.25};
    boundedRequest.origin = {7.0,8.0,9.0};
    boundedRequest.direction = {0,-1,0,1,0,0,0,0,1};
    auto boundedLabels = std::make_shared<std::vector<std::uint32_t>>(24U*24U*24U, 0U);
    for (int label = 1; label <= 2; ++label) {
        const int begin = label == 1 ? 6 : 14;
        for (int z = begin; z < begin + 4; ++z)
            for (int y = begin; y < begin + 4; ++y)
                for (int x = begin; x < begin + 4; ++x)
                    (*boundedLabels)[x + 24 * (y + 24 * z)] = static_cast<std::uint32_t>(label);
    }
    boundedRequest.labels = boundedLabels;
    boundedRequest.partCount = 2;
    boundedRequest.maxWorkingBytes = 4U*1024U*1024U;
    const auto fullSurface = PartSurfaceProductBuilder::BuildProduct(boundedRequest, {}, {});
    boundedRequest.foregroundExtent = std::array<int,6>{16,27,-2,9,7,18};
    const auto boundedSurface = PartSurfaceProductBuilder::BuildProduct(boundedRequest, {}, {});
    bool isSameSurface = fullSurface.product && boundedSurface.product;
    if (isSameSurface) {
        auto* full = fullSurface.product->surface.GetPointer();
        auto* bounded = boundedSurface.product->surface.GetPointer();
        isSameSurface = full->GetNumberOfPoints() == bounded->GetNumberOfPoints()
            && full->GetNumberOfCells() == bounded->GetNumberOfCells();
        for (vtkIdType index = 0; isSameSurface && index < full->GetNumberOfPoints(); ++index) {
            double first[3]{}, second[3]{};
            full->GetPoint(index, first); bounded->GetPoint(index, second);
            for (int axis = 0; axis < 3; ++axis)
                isSameSurface = isSameSurface && std::abs(first[axis] - second[axis]) < 1e-9;
        }
    }
    failureCount += GetCaseResult(isSameSurface,
        "Bounded extraction preserves full-resolution surface geometry and voxel halo") ? 0 : 1;
    boundedRequest.maxWorkingBytes = boundedLabels->size() * sizeof(std::uint32_t);
    const auto boundedBudget = PartSurfaceProductBuilder::BuildProduct(boundedRequest, {}, {});
    failureCount += GetCaseResult(boundedBudget.failureReason == PartFailureReason::BudgetExceeded
        && !boundedBudget.product, "Bounded extraction reserves its temporary cropped labels") ? 0 : 1;

    constexpr std::array<Orientation, 3> orientations{
        Orientation::Top_down,
        Orientation::Front_back,
        Orientation::Left_right
    };
    for (const auto orientation : orientations) {
        vtkNew<vtkRenderer> renderer;
        auto slice = std::make_shared<PartSliceOverlayStrategy>(orientation);
        slice->SetInputData(labels);
        FeatureOverlayState state;
        state.cursor = { 1.0, 2.0, 3.0 };
        slice->SetOverlayState(state);
        slice->AttachRenderer(renderer);
        slice->AttachRenderer(renderer);
        failureCount += GetCaseResult(
            renderer->GetViewProps()->GetNumberOfItems() == 2
                && !vtkTextActor::SafeDownCast(renderer->GetViewProps()->GetItemAsObject(0))
                && !vtkTextActor::SafeDownCast(renderer->GetViewProps()->GetItemAsObject(1)),
            "Slice overlay owns only label fill and selection contour per View") ? 0 : 1;
        slice->DetachRenderer(renderer);
        failureCount += GetCaseResult(
            renderer->GetViewProps()->GetNumberOfItems() == 0,
            "Slice overlay detaches without residue") ? 0 : 1;
    }

    auto rotatedLabels = BuildLabelImage();
    auto direction = vtkSmartPointer<vtkMatrix3x3>::New();
    direction->DeepCopy(std::array<double, 9>{
        0.0, 0.0, 1.0,
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0
    }.data());
    rotatedLabels->SetDirectionMatrix(direction);
    vtkNew<vtkRenderer> rotatedRenderer;
    auto rotatedSlice = std::make_shared<PartSliceOverlayStrategy>(
        Orientation::Top_down);
    rotatedSlice->SetInputData(rotatedLabels);
    rotatedSlice->AttachRenderer(rotatedRenderer);
    auto* props = rotatedRenderer->GetViewProps();
    props->InitTraversal();
    auto* sliceProp = vtkImageSlice::SafeDownCast(props->GetNextProp());
    auto* mapper = sliceProp
        ? vtkImageResliceMapper::SafeDownCast(sliceProp->GetMapper())
        : nullptr;
    double normal[3]{};
    if (mapper && mapper->GetSlicePlane()) {
        mapper->GetSlicePlane()->GetNormal(normal);
    }
    failureCount += GetCaseResult(
        mapper
            && std::abs(normal[0]) < 1e-12
            && std::abs(normal[1]) < 1e-12
            && std::abs(normal[2] - 1.0) < 1e-12,
        "Slice overlay keeps the main world plane for non-identity image direction") ? 0 : 1;
    FeatureOverlayState rotatedState;
    rotatedState.cursor = {7,8,9};
    rotatedState.modelToWorld = {0,-3,0,10, 2,0,0,20, 0,0,4,30, 0,0,0,1};
    rotatedSlice->SetOverlayState(rotatedState);
    if (mapper && mapper->GetSlicePlane()) {
        mapper->GetSlicePlane()->GetNormal(normal);
        const auto* origin = mapper->GetSlicePlane()->GetOrigin();
        failureCount += GetCaseResult(normal[0] == 0 && normal[1] == 0 && normal[2] == 1
            && origin[0] == 7 && origin[1] == 8 && std::abs(origin[2]-9.001)<1e-10
            && sliceProp->GetUserMatrix()->GetElement(0,1) == -3,
            "Rotated/scaled label data uses the same world cursor plane") ? 0 : 1;
    }
    rotatedSlice->DetachRenderer(rotatedRenderer);

    // 两幅不同范围的同坐标标签图只在一个像素有变化；差分必须对齐采样网格。
    vtkNew<vtkImageData> previous;
    previous->SetExtent(0,3,0,3,0,3); previous->AllocateScalars(VTK_UNSIGNED_INT,1);
    std::fill_n(static_cast<unsigned int*>(previous->GetScalarPointer()),64,0U);
    *static_cast<unsigned int*>(previous->GetScalarPointer(2,2,2))=1;
    vtkNew<vtkImageData> edited;
    edited->SetExtent(-2,5,-2,5,-2,5); edited->AllocateScalars(VTK_UNSIGNED_INT,1);
    std::fill_n(static_cast<unsigned int*>(edited->GetScalarPointer()),512,0U);
    *static_cast<unsigned int*>(edited->GetScalarPointer(2,2,2))=1;
    *static_cast<unsigned int*>(edited->GetScalarPointer(3,2,2))=1;
    const auto previousTime=previous->GetMTime(), editedTime=edited->GetMTime();
    auto editSlice=std::make_shared<PartSliceOverlayStrategy>(Orientation::Top_down,previous);
    editSlice->SetInputData(edited);
    FeatureOverlayState editState; editState.cursor={2,2,2}; editSlice->SetOverlayState(editState);
    editSlice->SetPartStates(*BuildPartRenderStateTable(BuildRenderCatalog()));
    vtkNew<vtkRenderer> editRenderer; editSlice->AttachRenderer(editRenderer);
    editRenderer->GetViewProps()->InitTraversal(); editRenderer->GetViewProps()->GetNextProp();
    auto* changedActor=vtkActor::SafeDownCast(editRenderer->GetViewProps()->GetNextProp());
    auto* changedMapper=changedActor ? vtkPolyDataMapper::SafeDownCast(changedActor->GetMapper()) : nullptr;
    if(changedMapper)changedMapper->Update();
    double changedBounds[6]{};
    if(changedMapper)changedActor->GetBounds(changedBounds);
    std::cout << "EDIT_DIFFERENCE: points=" << (changedMapper ? changedMapper->GetInput()->GetNumberOfPoints() : 0)
        << " bounds=" << changedBounds[0] << ',' << changedBounds[1] << ',' << changedBounds[2] << ',' << changedBounds[3]
        << " sourceUnchanged=" << (previous->GetMTime()==previousTime && edited->GetMTime()==editedTime) << '\n';
    failureCount += GetCaseResult(changedMapper && changedMapper->GetInput()->GetNumberOfPoints()>0
        && std::abs(changedBounds[0]-2.5)<1e-10 && std::abs(changedBounds[1]-3.5)<1e-10
        && std::abs(changedBounds[2]-1.5)<1e-10 && std::abs(changedBounds[3]-2.5)<1e-10
        && previous->GetMTime()==previousTime && edited->GetMTime()==editedTime,
        "Edit difference is localized on a common grid and leaves both label inputs unchanged") ? 0 : 1;
    editSlice->DetachRenderer(editRenderer);

    auto editSurface=std::make_shared<PartSurfaceOverlayStrategy>(false,true);
    editSurface->SetInputData(surfaceProduct.product->surface);
    editSurface->SetPartStates(*BuildPartRenderStateTable(BuildRenderCatalog()));
    editSurface->AttachRenderer(editRenderer);
    editRenderer->GetViewProps()->InitTraversal();
    auto* previewActor=vtkActor::SafeDownCast(editRenderer->GetViewProps()->GetNextProp());
    auto* previewOutline=vtkActor::SafeDownCast(editRenderer->GetViewProps()->GetNextProp());
    failureCount += GetCaseResult(previewActor && previewOutline && previewOutline->GetVisibility()
        && previewOutline->GetProperty()->GetColor()[0]==1.0
        && GetGeometryExactlyShared(vtkPolyDataMapper::SafeDownCast(previewActor->GetMapper()),surfaceProduct.product->surface),
        "Edit preview has its own amber silhouette while retaining the exact candidate surface") ? 0 : 1;
    editSurface->DetachRenderer(editRenderer);

    static_assert(std::is_same_v<std::uint32_t, unsigned int>);
    auto candidateOwner =
        std::make_shared<std::vector<std::uint32_t>>(64, 1U);
    const std::weak_ptr<std::vector<std::uint32_t>> weakOwner =
        candidateOwner;
    auto borrowedImage = vtkSmartPointer<vtkImageData>::New();
    borrowedImage->SetDimensions(4, 4, 4);
    auto borrowedScalars =
        vtkSmartPointer<vtkUnsignedIntArray>::New();
    borrowedScalars->SetNumberOfComponents(1);
    borrowedScalars->SetArray(candidateOwner->data(), 64, 1);
    borrowedImage->GetPointData()->SetScalars(borrowedScalars);
    auto activeOwner = candidateOwner;
    candidateOwner.reset();
    const bool keptAfterCandidate =
        !weakOwner.expired()
        && borrowedImage->GetScalarPointer() == activeOwner->data();
    borrowedImage = nullptr;
    borrowedScalars = nullptr;
    activeOwner.reset();
    failureCount += GetCaseResult(
        keptAfterCandidate && weakOwner.expired(),
        "Borrowed VTK labels remain owned until the active image retires")
        ? 0 : 1;

    auto firstCatalog = BuildRenderCatalog();
    auto reorderedCatalog = BuildRenderCatalog(true);
    firstCatalog.partsByLabel[1].presentation.opacity = 0.5;
    firstCatalog.partsByLabel[2].presentation.isVisible = false;
    const auto firstStates = BuildPartRenderStateTable(firstCatalog);
    const auto reorderedStates = BuildPartRenderStateTable(reorderedCatalog);
    auto* sharedSurface = surfaceProduct.product
        ? surfaceProduct.product->surface.GetPointer() : nullptr;
    const auto surfaceMTime = sharedSurface ? sharedSurface->GetMTime() : 0;
    auto hiddenCatalog = firstCatalog;
    hiddenCatalog.partsByLabel[1].presentation.isVisible = false;
    const auto hiddenStates = BuildPartRenderStateTable(hiddenCatalog);
    const bool didSetSurfaceStates = firstStates && hiddenStates
        && surface->SetPartStates(*firstStates)
        && secondSurface->SetPartStates(*firstStates)
        && surface->SetPartStates(*hiddenStates);
    surface->AttachRenderer(surfaceRenderer);
    auto* surfaceProps = surfaceRenderer->GetViewProps();
    surfaceProps->InitTraversal();
    auto* surfaceActor = vtkActor::SafeDownCast(surfaceProps->GetNextProp());
    auto* surfaceMapper = surfaceActor
        ? vtkPolyDataMapper::SafeDownCast(surfaceActor->GetMapper()) : nullptr;
    auto* surfaceLut = surfaceMapper
        ? vtkLookupTable::SafeDownCast(surfaceMapper->GetLookupTable()) : nullptr;
    double hiddenSurfaceColor[4]{ 1.0, 1.0, 1.0, 1.0 };
    if (surfaceLut) surfaceLut->GetTableValue(1, hiddenSurfaceColor);
    failureCount += GetCaseResult(
        didSetSurfaceStates && sharedSurface && surfaceMapper && surfaceLut
            && GetGeometryExactlyShared(surfaceMapper,sharedSurface)
            && sharedSurface->GetMTime() == surfaceMTime
            && hiddenSurfaceColor[3] == 0.0
            && surfaceMapper->GetScalarRange()[0] == 0.0
            && surfaceMapper->GetScalarRange()[1] == 2.0,
        "Surface presentation changes preserve shared geometry and label indexing")
        ? 0 : 1;
    surface->DetachRenderer(surfaceRenderer);
    failureCount += GetCaseResult(
        firstStates && reorderedStates
            && firstStates->statesByLabel.size() == 3
            && firstStates->statesByLabel[0].color
                == std::array<double, 4>{}
            && firstStates->statesByLabel[1].color[3]
                == firstCatalog.partsByLabel[1].presentation.color[3] * 0.5
            && firstStates->statesByLabel[2].color[3] == 0.0
            && firstStates->statesByLabel[1].color[0]
                == reorderedStates->statesByLabel[2].color[0]
            && firstStates->statesByLabel[1].color[1]
                == reorderedStates->statesByLabel[2].color[1]
            && firstStates->statesByLabel[1].color[2]
                == reorderedStates->statesByLabel[2].color[2],
        "Render table is dense, transparent, and stable across relabeling")
        ? 0 : 1;

    auto selectedCatalog = BuildRenderCatalog();
    selectedCatalog.partsByLabel[1].presentation.isSelected = true;
    const auto selectedStates = BuildPartRenderStateTable(selectedCatalog);
    // 体渲染仅显示半透明选择标记；无选择时不覆盖原始灰度体。
    auto marker = std::make_shared<PartSurfaceOverlayStrategy>(true);
    marker->SetInputData(sharedSurface);
    vtkNew<vtkRenderer> markerRenderer; marker->AttachRenderer(markerRenderer);
    auto* markerProps = markerRenderer->GetViewProps(); markerProps->InitTraversal();
    auto* markerActor = vtkActor::SafeDownCast(markerProps->GetNextProp());
    auto* markerMapper = vtkPolyDataMapper::SafeDownCast(markerActor->GetMapper());
    auto* markerLut = vtkLookupTable::SafeDownCast(markerMapper->GetLookupTable());
    const bool noSelection = marker->SetPartStates(*reorderedStates) && !markerActor->GetVisibility();
    const bool hasSelection = marker->SetPartStates(*selectedStates) && markerActor->GetVisibility();
    double markerColor[4]{}, otherColor[4]{};
    markerLut->GetTableValue(1, markerColor); markerLut->GetTableValue(2, otherColor);
    failureCount += GetCaseResult(noSelection && hasSelection && markerColor[3] > 0 && markerColor[3] < 0.4
        && otherColor[3] == 0 && GetGeometryExactlyShared(markerMapper,sharedSurface)
        && marker->SetPartStates(*hiddenStates) && !markerActor->GetVisibility(),
        "DVR selection marker preserves source volume, shares geometry, and retires when hidden") ? 0 : 1;
    vtkNew<vtkRenderWindow> pickWindow; pickWindow->SetSize(256, 256); pickWindow->AddRenderer(markerRenderer);
    if (sharedSurface) markerRenderer->ResetCamera(sharedSurface->GetBounds());
    const bool pickedUnselected = marker->SetPartStates(*reorderedStates)
        && marker->GetPickedLabel(128, 128, markerRenderer) == std::optional<PartLabelId>(1);
    const bool rejectedHidden = marker->SetPartStates(*hiddenStates)
        && !marker->GetPickedLabel(128, 128, markerRenderer);
    failureCount += GetCaseResult(pickedUnselected && rejectedHidden && !markerActor->GetVisibility(),
        "DVR geometry picking accepts unselected labels and rejects business-hidden parts without mutating the actor") ? 0 : 1;
    pickWindow->RemoveRenderer(markerRenderer);
    marker->DetachRenderer(markerRenderer);

    // Primary3D：全部零件业务隐藏时整个表面 prop 必须离场，任一可见零件恢复时重新进入渲染。
    auto primarySurface = std::make_shared<PartSurfaceOverlayStrategy>(false);
    primarySurface->SetInputData(sharedSurface);
    vtkNew<vtkRenderer> primaryRenderer;
    primarySurface->AttachRenderer(primaryRenderer);
    vtkNew<vtkRenderWindow> primaryWindow;
    primaryWindow->SetSize(256, 256);
    primaryWindow->AddRenderer(primaryRenderer);
    if (sharedSurface) primaryRenderer->ResetCamera(sharedSurface->GetBounds());
    primaryRenderer->GetViewProps()->InitTraversal();
    auto* primaryActor = vtkActor::SafeDownCast(primaryRenderer->GetViewProps()->GetNextProp());
    auto* primaryOutline = vtkActor::SafeDownCast(primaryRenderer->GetViewProps()->GetNextProp());
    const bool didShowPrimary = primarySurface->SetPartStates(*firstStates)
        && primaryActor && primaryActor->GetVisibility();
    const bool didHidePrimary = primarySurface->SetPartStates(*hiddenStates)
        && primaryActor && !primaryActor->GetVisibility()
        && primaryOutline && !primaryOutline->GetVisibility()
        && !primarySurface->GetPickedLabel(128, 128, primaryRenderer);
    const bool didRestorePrimary = primarySurface->SetPartStates(*firstStates)
        && primaryActor && primaryActor->GetVisibility()
        && primarySurface->GetPickedLabel(128, 128, primaryRenderer) == std::optional<PartLabelId>(1);
    failureCount += GetCaseResult(didShowPrimary && didHidePrimary && didRestorePrimary,
        "Primary3D surface overlay leaves rendering for fully hidden parts and restores with picking")
        ? 0 : 1;
    primaryWindow->RemoveRenderer(primaryRenderer);
    primarySurface->DetachRenderer(primaryRenderer);

    // 2D：切片填充与 3D 同步离场/恢复，拾取在离场时拒绝命中；差分轮廓独立于该可见性。
    auto stateSlice = std::make_shared<PartSliceOverlayStrategy>(Orientation::Top_down);
    stateSlice->SetInputData(labels);
    FeatureOverlayState stateSliceState;
    stateSliceState.cursor = { 1.0, 2.0, 3.0 };
    stateSlice->SetOverlayState(stateSliceState);
    vtkNew<vtkRenderer> stateSliceRenderer;
    stateSlice->AttachRenderer(stateSliceRenderer);
    stateSliceRenderer->GetViewProps()->InitTraversal();
    auto* stateSliceProp = vtkImageSlice::SafeDownCast(
        stateSliceRenderer->GetViewProps()->GetNextProp());
    auto* stateSliceOutline = vtkActor::SafeDownCast(
        stateSliceRenderer->GetViewProps()->GetNextProp());
    const bool didShowSlice = stateSliceProp && stateSliceProp->GetVisibility()
        && stateSlice->SetPartStates(*firstStates)
        && stateSliceProp->GetVisibility();
    const bool didHideSlice = stateSlice->SetPartStates(*hiddenStates)
        && stateSliceProp && !stateSliceProp->GetVisibility()
        && stateSliceOutline && !stateSliceOutline->GetVisibility()
        && !stateSlice->GetPickedLabel(128, 128, stateSliceRenderer);
    const bool didRestoreSlice = stateSlice->SetPartStates(*firstStates)
        && stateSliceProp && stateSliceProp->GetVisibility();
    failureCount += GetCaseResult(didShowSlice && didHideSlice && didRestoreSlice,
        "Slice overlay fill follows all-hidden departure and restoration without changing picking semantics")
        ? 0 : 1;
    stateSlice->DetachRenderer(stateSliceRenderer);

    auto differenceSlice = std::make_shared<PartSliceOverlayStrategy>(
        Orientation::Top_down, previous);
    differenceSlice->SetInputData(edited);
    const bool didHideDifference = differenceSlice->SetPartStates(*hiddenStates);
    vtkNew<vtkRenderer> differenceRenderer;
    differenceSlice->AttachRenderer(differenceRenderer);
    differenceRenderer->GetViewProps()->InitTraversal();
    auto* differenceProp = vtkImageSlice::SafeDownCast(
        differenceRenderer->GetViewProps()->GetNextProp());
    auto* differenceOutline = vtkActor::SafeDownCast(
        differenceRenderer->GetViewProps()->GetNextProp());
    failureCount += GetCaseResult(didHideDifference
        && differenceProp && !differenceProp->GetVisibility()
        && differenceOutline && differenceOutline->GetVisibility(),
        "Edit difference outline stays visible while every part is business-hidden")
        ? 0 : 1;
    differenceSlice->DetachRenderer(differenceRenderer);
    failureCount += GetCaseResult(
        selectedStates
            && selectedStates->statesByLabel[1].isSelected
            && selectedStates->statesByLabel[1].color
                == reorderedStates->statesByLabel[2].color
            && selectedStates->statesByLabel[1].color[3]
                == reorderedStates->statesByLabel[2].color[3],
        "Selection preserves the exact catalog colour and alpha for a separate contour")
        ? 0 : 1;

    auto firstControl = std::make_shared<PartControlStub>();
    auto failingControl = std::make_shared<PartControlStub>(true);
    const PartRenderStateTable previousTable{
        { PartRenderState{ { 0.0, 0.0, 0.0, 0.0 }, false } }
    };
    (void)firstControl->SetPartStates(previousTable);
    const bool didSet = SetPartStates(
        { firstControl, failingControl },
        *selectedStates,
        previousTable);
    failureCount += GetCaseResult(
        !didSet
            && firstControl->GetStates() == previousTable
            && firstControl->GetSetCount() == 3,
        "Multi-overlay state failure restores every applied table") ? 0 : 1;

    auto rollbackControl = std::make_shared<PartControlStub>();
    auto partiallyFailing = std::make_shared<PartiallyFailingControl>();
    (void)rollbackControl->SetPartStates(previousTable);
    const bool didPartiallySet = SetPartStates(
        { rollbackControl, partiallyFailing },
        *selectedStates,
        previousTable);
    failureCount += GetCaseResult(
        !didPartiallySet
            && rollbackControl->GetStates() == previousTable
            && partiallyFailing->GetStates() == previousTable
            && partiallyFailing->GetSetCount() == 2,
        "Rollback also restores the control that reported partial failure")
        ? 0 : 1;

    vtkNew<vtkRenderer> lutRenderer;
    auto lutSlice = std::make_shared<PartSliceOverlayStrategy>(
        Orientation::Top_down);
    lutSlice->SetInputData(labels);
    const bool didSetLut = lutSlice->SetPartStates(*firstStates);
    lutSlice->AttachRenderer(lutRenderer);
    auto* lutProps = lutRenderer->GetViewProps();
    lutProps->InitTraversal();
    auto* lutProp = vtkImageSlice::SafeDownCast(lutProps->GetNextProp());
    auto* lut = lutProp
        ? vtkLookupTable::SafeDownCast(
            lutProp->GetProperty()->GetLookupTable())
        : nullptr;
    double hiddenColor[4]{};
    if (lut) lut->GetTableValue(2, hiddenColor);
    failureCount += GetCaseResult(
        didSetLut && lut && lut->GetNumberOfTableValues() == 3
            && hiddenColor[3] == 0.0,
        "Concrete aggregate overlay consumes the explicit state table")
        ? 0 : 1;
    if (lut) {
        const auto originalTime = lut->GetMTime();
        failureCount += GetCaseResult(lutSlice->SetPartStates(*firstStates)
            && lut->GetMTime() == originalTime, "Unchanged LUT does not mark VTK data modified") ? 0 : 1;
        auto changed = *firstStates;
        changed.statesByLabel[1].color = {0.2, 0.4, 0.6, 0.8};
        const auto oldHidden = std::array<double, 4>{hiddenColor[0], hiddenColor[1], hiddenColor[2], hiddenColor[3]};
        const bool isChanged = lutSlice->SetPartStates(changed);
        double actual[4]{}, stillHidden[4]{};
        lut->GetTableValue(1, actual);
        lut->GetTableValue(2, stillHidden);
        failureCount += GetCaseResult(isChanged && lut->GetMTime() > originalTime
            && std::abs(actual[0] - 0.2) <= 1.0 / 255.0
            && std::abs(actual[3] - 0.8 * 0.18) <= 1.0 / 255.0
            && std::equal(oldHidden.begin(), oldHidden.end(), stillHidden),
            "One changed label preserves unrelated LUT entries") ? 0 : 1;
        auto invalid = changed;
        invalid.statesByLabel[2].color[0] = std::numeric_limits<double>::quiet_NaN();
        const auto changedTime = lut->GetMTime();
        failureCount += GetCaseResult(!lutSlice->SetPartStates(invalid)
            && lut->GetMTime() == changedTime, "Invalid LUT is rejected before any VTK mutation") ? 0 : 1;
        failureCount += GetCaseResult(lutSlice->SetPartStates(*firstStates),
            "Complete previous table restores an incrementally updated LUT") ? 0 : 1;
        vtkNew<vtkCallbackCommand> rejectWrite;
        rejectWrite->SetCallback([](vtkObject*, unsigned long, void*, void*) {
            throw std::runtime_error("Injected LUT write failure");
        });
        const auto observerTag = lut->AddObserver(vtkCommand::ModifiedEvent, rejectWrite);
        const bool isWriteRejected = !lutSlice->SetPartStates(changed);
        lut->RemoveObserver(observerTag);
        const bool isRestored = lutSlice->SetPartStates(*firstStates);
        double restoredColor[4]{};
        lut->GetTableValue(1, restoredColor);
        failureCount += GetCaseResult(isWriteRejected && isRestored
            && std::abs(restoredColor[0] - firstStates->statesByLabel[1].color[0]) <= 1.0 / 255.0
            && std::abs(restoredColor[3] - firstStates->statesByLabel[1].color[3] * 0.18) <= 1.0 / 255.0,
            "Partial VTK write failure invalidates cache so complete rollback repairs the LUT") ? 0 : 1;
        const auto restoredTime = lut->GetMTime();
        failureCount += GetCaseResult(lutSlice->SetPartStates(*firstStates)
            && lut->GetMTime() == restoredTime, "Restored LUT cache describes the last successful table") ? 0 : 1;
    }
    double idleColor[4]{}, selectedColor[4]{};
    if (lut) lut->GetTableValue(1, idleColor);
    const bool didSelectSlice = selectedStates && lutSlice->SetPartStates(*selectedStates);
    if (lut) lut->GetTableValue(1, selectedColor);
    failureCount += GetCaseResult(didSelectSlice
        && idleColor[0] == idleColor[1] && idleColor[1] == idleColor[2]
        && idleColor[3] < 0.2 && selectedColor[3] > 0.5
        && selectedColor[0] == idleColor[0] && selectedColor[1] == idleColor[1] && selectedColor[2] == idleColor[2],
        "Slice selection preserves the source colour and increases only the fill alpha") ? 0 : 1;
    lutProps->InitTraversal();lutProps->GetNextProp();
    auto* outline=vtkActor::SafeDownCast(lutProps->GetNextProp());
    failureCount += GetCaseResult(outline && outline->GetVisibility()
        && outline->GetProperty()->GetColor()[1] > .9 && outline->GetProperty()->GetColor()[2] > .9
        && outline->GetProperty()->GetColor()[0] < .2,
        "Selected part owns a visible cyan contour independent of its LUT colour") ? 0 : 1;
    auto customCatalog = BuildRenderCatalog();
    customCatalog.partsByLabel[1].presentation.colorUse = PartColorUse::Custom;
    customCatalog.partsByLabel[1].presentation.color = {0.2, 0.4, 0.6, 1.0};
    const auto customStates = BuildPartRenderStateTable(customCatalog);
    customCatalog.partsByLabel[1].presentation.isSelected = true;
    const auto customSelected = BuildPartRenderStateTable(customCatalog);
    customCatalog.partsByLabel[1].presentation.isSelected = false;
    const auto customRestored = BuildPartRenderStateTable(customCatalog);
    failureCount += GetCaseResult(customStates && customSelected && customRestored
        && *customStates == *customRestored
        && customSelected->statesByLabel[1].color == customStates->statesByLabel[1].color
        && customSelected->statesByLabel[1].isSelected
        && customStates->statesByLabel[1].color[0] == 0.2,
        "Explicit custom colour survives selection and deselection") ? 0 : 1;
    lutSlice->DetachRenderer(lutRenderer);
    return failureCount;
}
