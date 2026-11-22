#include "ThicknessOverlay.h"
#include "Render/Contracts/SlicePlaneState.h"
#include "Render/Support/AnalysisColorStyle.h"
#include "Render/Support/SliceContourPlane.h"
#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#include <vtkNew.h>
#include <vtkCellData.h>
#include <vtkCellPicker.h>
#include <vtkCutter.h>
#include <vtkIdTypeArray.h>
#include <vtkLookupTable.h>
#include <vtkLegendBoxActor.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLCellToVTKCellMap.h>
#include <vtkOpenGLIndexBufferObject.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkPointData.h>
#include <vtkPlane.h>
#include <vtkRenderer.h>
#include <vtkTextureObject.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkScalarBarActor.h>
#include <vtkTextProperty.h>
#include <vtkUnsignedCharArray.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <unordered_map>
#include <utility>

// Immutable model-space index built with the display mesh on the worker. The
// GUI queries only the leaves meeting the current plane and keeps VTK's
// intersection and cell-data interpolation for their original triangles.
class ThicknessSliceIndex final
{
    using Bounds = std::array<double, 6>;
    struct Node {
        Bounds bounds;
        std::size_t begin, end, right = 0;
    };
    struct Cell {
        Bounds bounds;
        vtkIdType id;
        double Center(std::size_t axis) const {
            return bounds[2 * axis] * 0.5 + bounds[2 * axis + 1] * 0.5;
        }
    };

public:
    explicit ThicknessSliceIndex(vtkPolyData& mesh, const std::function<bool()>& isCancelled)
    {
        constexpr vtkIdType leafSize = 32;
        if (mesh.GetNumberOfPolys() <= leafSize) return;
        std::vector<Cell> cells;
        cells.reserve(static_cast<std::size_t>(mesh.GetNumberOfPolys()));
        auto iterator = vtk::TakeSmartPointer(mesh.GetPolys()->NewIterator());
        for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell()) {
            const auto id = iterator->GetCurrentCellId();
            if (id % 4096 == 0 && isCancelled && isCancelled()) return;
            vtkIdType count;
            const vtkIdType* points;
            iterator->GetCurrentCell(count, points);
            double point[3];
            mesh.GetPoint(points[0], point);
            Cell cell{{point[0], point[0], point[1], point[1], point[2], point[2]}, id};
            for (vtkIdType k = 1; k < count; ++k) {
                mesh.GetPoint(points[k], point);
                for (std::size_t j = 0; j < 3; ++j) {
                    cell.bounds[2 * j] = std::min(cell.bounds[2 * j], point[j]);
                    cell.bounds[2 * j + 1] = std::max(cell.bounds[2 * j + 1], point[j]);
                }
            }
            cells.push_back(cell);
        }

        const auto partition = [&](const auto& build, std::size_t begin, std::size_t end) -> bool {
            if (end - begin >= 4096 && isCancelled && isCancelled()) return false;
            auto bounds = cells[begin].bounds;
            for (auto i = begin + 1; i < end; ++i)
                for (std::size_t j = 0; j < 6; j += 2) {
                    bounds[j] = std::min(bounds[j], cells[i].bounds[j]);
                    bounds[j + 1] = std::max(bounds[j + 1], cells[i].bounds[j + 1]);
                }
            auto node = m_nodes.size();
            m_nodes.push_back({bounds, begin, end});
            if (end - begin <= leafSize) return true;
            std::size_t axis = 0;
            for (std::size_t j = 1; j < 3; ++j)
                if (bounds[2 * j + 1] - bounds[2 * j] > bounds[2 * axis + 1] - bounds[2 * axis])
                    axis = j;
            const auto middle = begin + (end - begin) / 2;
            std::nth_element(cells.begin() + begin, cells.begin() + middle, cells.begin() + end,
                [axis](const Cell& a, const Cell& b) { return a.Center(axis) < b.Center(axis); });
            if (!build(build, begin, middle)) return false;
            m_nodes[node].right = m_nodes.size();
            return build(build, middle, end);
        };
        if (!partition(partition, 0, cells.size())) {
            m_nodes.clear();
            return;
        }
        m_ids.reserve(cells.size());
        for (const auto& cell : cells) m_ids.push_back(cell.id);
    }

    vtkSmartPointer<vtkPolyData> Extract(vtkPolyData* mesh, vtkPlane& plane) const
    {
        if (m_nodes.empty()) return mesh;
        std::vector<vtkIdType> candidates;
        const auto* origin = plane.GetOrigin();
        const auto* normal = plane.GetNormal();
        const auto select = [&](const auto& visit, std::size_t i) -> void {
            const auto& node = m_nodes[i];
            double minimum = 0, maximum = 0, magnitude = 0;
            for (std::size_t j = 0; j < 3; ++j) {
                const double a = (node.bounds[2 * j] - origin[j]) * normal[j];
                const double b = (node.bounds[2 * j + 1] - origin[j]) * normal[j];
                minimum += std::min(a, b);
                maximum += std::max(a, b);
                magnitude += std::max(std::abs(a), std::abs(b));
            }
            // Retain boundary and numerically uncertain nodes for the cutter.
            const double error = magnitude * (16 * std::numeric_limits<double>::epsilon());
            if (minimum > error || maximum < -error) return;
            if (node.right) {
                visit(visit, i + 1);
                visit(visit, node.right);
                return;
            }
            candidates.insert(candidates.end(), m_ids.begin() + node.begin, m_ids.begin() + node.end);
        };
        select(select, 0);
        if (candidates.size() >= m_ids.size() / 2) return mesh;
        std::sort(candidates.begin(), candidates.end());

        auto subset = vtkSmartPointer<vtkPolyData>::New();
        vtkNew<vtkPoints> points;
        points->SetDataTypeToDouble();
        vtkNew<vtkCellArray> polygons;
        const auto count = static_cast<vtkIdType>(candidates.size());
        if (!points->Allocate(count * 3) || !polygons->AllocateExact(count, count * 3))
            throw std::bad_alloc{};
        auto* sourceData = mesh->GetCellData();
        auto* targetData = subset->GetCellData();
        targetData->CopyAllocate(sourceData, count);
        std::unordered_map<vtkIdType, vtkIdType> remap;
        remap.reserve(candidates.size());
        auto iterator = vtk::TakeSmartPointer(mesh->GetPolys()->NewIterator());
        for (const auto id : candidates) {
            vtkIdType size;
            const vtkIdType* oldIds;
            iterator->GetCellAtId(id, size, oldIds);
            vtkIdType triangle[3];
            for (vtkIdType k = 0; k < size; ++k) {
                const auto point = remap.try_emplace(oldIds[k], points->GetNumberOfPoints());
                if (point.second) {
                    double xyz[3];
                    mesh->GetPoint(oldIds[k], xyz);
                    points->InsertNextPoint(xyz);
                }
                triangle[k] = point.first->second;
            }
            targetData->CopyData(sourceData, id, polygons->InsertNextCell(size, triangle));
        }
        subset->SetPoints(points);
        subset->SetPolys(polygons);
        return subset;
    }

private:
    std::vector<Node> m_nodes;
    std::vector<vtkIdType> m_ids;
};

namespace {
bool IsDisplayProfileEnabled()
{
    static const bool enabled = [] {
        char* value = nullptr;
        std::size_t length = 0;
        const auto status = _dupenv_s(&value, &length, "MVVCVTK_WALL_DISPLAY_PROFILE");
        const bool isEnabled = status == 0 && length == 2 && value && value[0] == '1';
        std::free(value);
        return isEnabled;
    }();
    return enabled;
}

// The worker certifies this topology before publication: each polygon is a
// single OpenGL triangle. Primitive order is also the RGBA tuple order.
// All other representations and uncertified inputs stay on VTK's mapper path.
class ThicknessSurfaceMapper final : public vtkOpenGLPolyDataMapper {
public:
    static ThicknessSurfaceMapper* New();
    vtkTypeMacro(ThicknessSurfaceMapper, vtkOpenGLPolyDataMapper);

    void SetThicknessInput(vtkPolyData* mesh, bool hasDirectTriangleBuffers)
    {
        m_preparedAt = hasDirectTriangleBuffers ? mesh->GetMeshMTime() : 0;
        this->SetInputData(mesh);
    }

protected:
    void BuildCellTextures(vtkRenderer* renderer, vtkActor* actor, vtkCellArray* prims[4], int representation) override
    {
        auto* context = vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow());
        auto* colors = this->Colors;
        auto* mesh = this->CurrentInput;
        const bool eligible = CanUseTriangles(renderer, actor, mesh);
        if (context && eligible
            && this->HaveCellScalars && !this->HaveCellNormals && colors
            && colors->GetNumberOfComponents() == 4
            && colors->GetNumberOfTuples() == prims[2]->GetNumberOfCells()) {
            if (!this->CellScalarTexture)
                this->CellScalarTexture = vtkTextureObject::New();
            if (!this->CellScalarBuffer) {
                this->CellScalarBuffer = vtkOpenGLBufferObject::New();
                this->CellScalarBuffer->SetType(vtkOpenGLBufferObject::TextureBuffer);
            }
            this->CellScalarTexture->SetContext(context);
            if (this->CellScalarBuffer->Upload(colors->GetPointer(0), colors->GetNumberOfValues(),
                    vtkOpenGLBufferObject::TextureBuffer)
                && this->CellScalarTexture->CreateTextureBuffer(static_cast<unsigned int>(colors->GetNumberOfTuples()),
                    4, VTK_UNSIGNED_CHAR, this->CellScalarBuffer)) {
                // VTK can drop the old map's entries when it computes offsets for the
                // direct mesh while retaining the old map's build key. Reset both here
                // so revisiting a fallback mesh rebuilds its map and uploads its colors.
                this->CellCellMap = vtkNew<vtkOpenGLCellToVTKCellMap>();
                this->CellTextureBuildState.Clear();
                ProfilePath("BuildCellTextures", mesh, eligible, "direct");
                return;
            }
        }
        ProfilePath("BuildCellTextures", mesh, eligible, "vtk");
        this->Superclass::BuildCellTextures(renderer, actor, prims, representation);
    }

    void BuildIBO(vtkRenderer* renderer, vtkActor* actor, vtkPolyData* mesh) override
    {
        const bool eligible = CanUseTriangles(renderer, actor, mesh);
        if (eligible) {
            auto* context = vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow());
            auto* connectivity = mesh->GetPolys()->GetConnectivityArray32();
            auto* indices = this->Primitives[PrimitiveTris].IBO;
            const auto count = static_cast<std::size_t>(connectivity->GetNumberOfValues());
            const auto fastIndexReady = context && m_context == context
                && m_contextCreation == context->GetContextCreationTime()
                && m_connectivity == connectivity && m_connectivityTime == connectivity->GetMTime()
                && indices->IsReady() && indices->IndexCount == count;
            if (context && (fastIndexReady || indices->Upload(connectivity->GetPointer(0), count,
                    vtkOpenGLBufferObject::ElementArrayBuffer))) {
                for (int i = PrimitiveStart; i < PrimitiveEnd; ++i)
                    this->Primitives[i].IBO->IndexCount = i == PrimitiveTris ? count : 0;
                this->EdgeValues.clear();
                this->IBOBuildState.Clear();
                m_context = context;
                m_contextCreation = context->GetContextCreationTime();
                m_connectivity = connectivity;
                m_connectivityTime = connectivity->GetMTime();
                ProfilePath("BuildIBO", mesh, eligible, fastIndexReady ? "reused" : "direct");
                return;
            }
        }
        m_connectivity = nullptr;
        ProfilePath("BuildIBO", mesh, eligible, "vtk");
        this->Superclass::BuildIBO(renderer, actor, mesh);
    }

private:
    void ProfilePath(const char* stage, vtkPolyData* mesh, bool eligible, const char* path) const
    {
        if (!IsDisplayProfileEnabled()) return;
        const auto* input = mesh ? mesh->GetCellData()->GetScalars() : nullptr;
        std::fprintf(stderr, "WallDisplay stage=%s mesh=%p certified=%d eligible=%d path=%s inputComponents=%d mappedComponents=%d\n",
            stage, static_cast<void*>(mesh), m_preparedAt != 0, eligible, path,
            input ? input->GetNumberOfComponents() : 0, this->Colors ? this->Colors->GetNumberOfComponents() : 0);
    }

    bool CanUseTriangles(vtkRenderer* renderer, vtkActor* actor, vtkPolyData* mesh) const
    {
        auto* property = actor->GetProperty();
        return m_preparedAt && mesh && mesh->GetMeshMTime() == m_preparedAt
            && mesh->GetNumberOfPolys() > 0 && !mesh->GetPolys()->IsStorage64Bit()
            && property->GetRepresentation() == VTK_SURFACE && !property->GetEdgeVisibility()
            && !property->GetVertexVisibility() && !renderer->GetSelector();
    }
    vtkMTimeType m_preparedAt = 0;
    vtkWeakPointer<vtkOpenGLRenderWindow> m_context;
    vtkMTimeType m_contextCreation = 0;
    vtkWeakPointer<vtkDataArray> m_connectivity;
    vtkMTimeType m_connectivityTime = 0;
};
vtkStandardNewMacro(ThicknessSurfaceMapper);

struct PointHash {
    std::size_t operator()(const ThicknessPoint& point) const noexcept {
        std::size_t seed = 0;
        for (const auto coordinate : point)
            seed ^= std::hash<double>{}(coordinate) + 0x9e3779b9U + (seed << 6) + (seed >> 2);
        return seed;
    }
};
void SetThicknessLegend(AnalysisLegend& legend, const char* title)
{
    AnalysisColorStyle::SetLegend(legend, title);

}

AnalysisColorStyle::RampMode GetRampMode(ThicknessColorMode mode)
{
    switch (mode) {
    case ThicknessColorMode::Constant: return AnalysisColorStyle::RampMode::Constant;
    case ThicknessColorMode::Gradient: return AnalysisColorStyle::RampMode::Gradient;
    case ThicknessColorMode::Rainbow: return AnalysisColorStyle::RampMode::Rainbow;
    case ThicknessColorMode::InverseRainbow: return AnalysisColorStyle::RampMode::InverseRainbow;
    case ThicknessColorMode::HueLoop: return AnalysisColorStyle::RampMode::HueLoop;
    default: return static_cast<AnalysisColorStyle::RampMode>(-1);
    }
}
AnalysisColorStyle::RampParams GetColorRamp(const ThicknessDisplay& display)
{
    const auto& band=display.colorBand;
    AnalysisColorStyle::RampParams params;params.mode=GetRampMode(band.mode);
    params.constantColor = band.constantColor; params.lowColor = band.lowColor;
    params.highColor = band.highColor; params.belowColor = band.belowColor;
    params.aboveColor = band.aboveColor;
    params.isReversed=display.colorBand.isReversed;
    params.opacityRange=display.opacityRange;
    params.blend=display.style==ThicknessDisplayStyle::Overlay || display.style==ThicknessDisplayStyle::Constant
        ? AnalysisColorStyle::BlendMode::Constant : display.style==ThicknessDisplayStyle::Inclined
        ? AnalysisColorStyle::BlendMode::Inclined : display.style==ThicknessDisplayStyle::InverseInclined
        ? AnalysisColorStyle::BlendMode::InverseInclined : static_cast<AnalysisColorStyle::BlendMode>(-1);
    for(const auto& segment:band.segments)
        params.segments.push_back({segment.lower,segment.upper,GetRampMode(segment.mode),segment.lowColor,segment.highColor});
    return params;
}

AnalysisColorStyle::RampParams GetDisplayRamp(const ThicknessData::Record& record,
                                              const ThicknessDisplay& display)
{
    auto ramp = GetColorRamp(display);
    if (display.mode == ThicknessDisplayMode::Tolerance) {
        ramp.tolerance = std::array<double, 2>{record.archive.evaluation.lower, record.archive.evaluation.upper};
        ramp.toleranceBelowColor = display.toleranceBelowColor;
        ramp.toleranceAboveColor = display.toleranceAboveColor;
        ramp.toleranceColor = display.toleranceWithinColor;
        ramp.segments.clear();
    }
    AnalysisColorStyle::SetTailColors(ramp);
    return ramp;
}
}

bool ThicknessOverlay::GetColorValid(const ThicknessDisplay& display) noexcept
{
    if(!AnalysisColorStyle::GetColorValid(display.toleranceBelowColor) || !AnalysisColorStyle::GetColorValid(display.toleranceWithinColor)
        || !AnalysisColorStyle::GetColorValid(display.toleranceAboveColor) || display.colorBand.segments.size()>1024 || !AnalysisColorStyle::GetLegendLayoutValid(display))return false;
    try { return AnalysisColorStyle::GetRampValid(GetColorRamp(display))
        && (display.rangeMode == ThicknessRangeMode::Manual
            || display.rangeMode == ThicknessRangeMode::Result
            || display.rangeMode == ThicknessRangeMode::Histogram);
    } catch (...) { return false; }
}

bool ThicknessOverlay::MatchesDisplay(const ThicknessDisplayData& data,
                                      const ThicknessData::Record& record,
                                      const ThicknessDisplay& display)
{
    return data.mesh && data.range == display.range && data.hasValues == (record.statistics.validCount > 0)
        && AnalysisColorStyle::GetRampEqual(data.ramp, GetDisplayRamp(record, display));
}

ThicknessDisplayData ThicknessOverlay::BuildData(const ThicknessData::Record &record,
                                                 const SurfaceMeshPayload &mesh,
                                                 const ThicknessDisplay &display,
                                                 const ThicknessDisplayData* previous,
                                                 const std::function<bool()>& isCancelled)
{
    if (isCancelled && isCancelled()) return {};
    const bool profile = IsDisplayProfileEnabled();
    const auto started = profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    auto ramp = GetDisplayRamp(record, display);
    if (previous && previous->range == display.range && AnalysisColorStyle::GetRampEqual(previous->ramp, ramp))
        return *previous;
    const auto& samples = *record.field.samples;
    const auto cancelledAt = [&](std::size_t i) { return i % 4096 == 0 && isCancelled && isCancelled(); };
    std::size_t count = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (cancelledAt(i)) return {};
        if (samples[i].validity != ThicknessValidity::OutsideEvaluation)
            ++count;
    }
    if (isCancelled && isCancelled()) return {};
    const bool hasAlpha = display.style == ThicknessDisplayStyle::Inclined ||
                          display.style == ThicknessDisplayStyle::InverseInclined;
    const int components = hasAlpha ? 4 : 3;
    // Worst case: each corner is unique and stores three coordinates.
    const auto maxId = static_cast<std::size_t>(std::numeric_limits<vtkIdType>::max());
    if (count > maxId / (previous ? components : 9) || samples.size() > maxId)
        throw std::bad_alloc{};
    const auto activeCount = static_cast<vtkIdType>(count);
    vtkSmartPointer<vtkPoints> points;
    vtkSmartPointer<vtkCellArray> cells;
    vtkSmartPointer<vtkIdTypeArray> ids;
    if (!previous) {
        points = vtkSmartPointer<vtkPoints>::New();
        points->SetDataTypeToDouble();
        cells = vtkSmartPointer<vtkCellArray>::New();
        if (activeCount <= std::numeric_limits<std::int32_t>::max() / 3)
            cells->Use32BitStorage();
        ids = vtkSmartPointer<vtkIdTypeArray>::New();
        ids->SetName("thickness.sample");
        if (!points->Allocate(activeCount * 3) ||
            !cells->AllocateExact(activeCount, activeCount * 3) ||
            !ids->Allocate(activeCount))
            throw std::bad_alloc{};
    }
    auto colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    colors->SetName("thickness.display");
    colors->SetNumberOfComponents(components);
    if (!colors->Allocate(activeCount * components))
        throw std::bad_alloc{};
    auto lookup = AnalysisColorStyle::BuildRamp(display.range, ramp);
    // Use the original evaluated coordinates as the key, preserving even
    // small rounding differences between different source triangles.
    std::unordered_map<ThicknessPoint, vtkIdType, PointHash> pointIds;
    if (!previous) pointIds.reserve(count / 2);
    bool canIndex = true;
    vtkIdType coincidentCorners = 0;
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        if (cancelledAt(i)) return {};
        const auto &sample = samples[i];
        if (sample.validity == ThicknessValidity::OutsideEvaluation)
            continue;
        if(!previous) {
            vtkIdType triangle[3]{};
            const auto corners = ThicknessAlgorithm::GetSampleCorners(mesh, sample);
            for (std::size_t k = 0; k < corners.size(); ++k) {
                const auto& corner = corners[k];
                if (!std::all_of(corner.begin(), corner.end(), [](double value) { return std::isfinite(value); })) {
                    canIndex = false;
                    triangle[k] = points->InsertNextPoint(corner.data());
                    continue;
                }
                const auto vertex = pointIds.try_emplace(corner, points->GetNumberOfPoints());
                if (vertex.second) points->InsertNextPoint(corner.data());
                triangle[k] = vertex.first->second;
            }
            coincidentCorners += triangle[0] == triangle[1] || triangle[0] == triangle[2]
                || triangle[1] == triangle[2];
            cells->InsertNextCell(3,triangle);ids->InsertNextValue(static_cast<vtkIdType>(i));
        }
        unsigned char rgb[4]{128, 128, 128,255};
        if (sample.validity == ThicknessValidity::Valid)
        {
            const auto mapped=AnalysisColorStyle::GetMappedColor(display.range,ramp,sample.thickness);
            for(int k=0;k<3;++k)rgb[k]=static_cast<unsigned char>(std::lround(255*mapped[k]));
            if(hasAlpha)rgb[3]=static_cast<unsigned char>(std::lround(255*mapped[3]));
        }
        colors->InsertNextTypedTuple(rgb);
    }
    if (isCancelled && isCancelled()) return {};
    auto output = vtkSmartPointer<vtkPolyData>::New();
    if(previous)output->ShallowCopy(previous->mesh);
    else { output->SetPoints(points);output->SetPolys(cells);output->GetCellData()->AddArray(ids); }
    // Cell RGB 不在有效样本与无效零占位之间插值。
    output->GetCellData()->SetScalars(colors);
    // Drop the interning table before allocating the spatial index.
    decltype(pointIds){}.swap(pointIds);
    auto sliceIndex = previous ? previous->sliceIndex : nullptr;
    if (!previous && canIndex)
        sliceIndex = std::make_shared<const ThicknessSliceIndex>(*output, isCancelled);
    if (isCancelled && isCancelled()) return {};
    // The default mapper asks for cell bounds and per-coordinate ranges on
    // its first draw. Seed the VTK caches before handing the mesh to the GUI.
    double bounds[6];
    output->GetCellsBounds(bounds);
    if (auto* vertices = output->GetPoints())
        for (int axis = 0; axis < 3; ++axis) vertices->GetData()->GetRange(bounds, axis);
    if (isCancelled && isCancelled()) return {};
    const bool hasDirectTriangleBuffers = canIndex && (previous ? previous->hasDirectTriangleBuffers
        : !cells->IsStorage64Bit() && coincidentCorners == 0);
    if (profile) {
        const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();
        std::fprintf(stderr, "WallDisplay stage=BuildData mesh=%p hasDirectTriangleBuffers=%d inputComponents=%d style=%u "
            "cells=%lld points=%lld coincidentCornerTriangles=%lld elapsedUs=%lld\n",
            static_cast<void*>(output.GetPointer()), hasDirectTriangleBuffers, components,
            static_cast<unsigned>(display.style), static_cast<long long>(activeCount),
            static_cast<long long>(output->GetNumberOfPoints()), static_cast<long long>(coincidentCorners),
            static_cast<long long>(elapsedUs));
    }
    return {output, lookup, ramp, display.range, record.statistics.validCount > 0, {},
        std::move(sliceIndex), hasDirectTriangleBuffers};
}
ThicknessOverlay::ThicknessOverlay(ThicknessDisplayData data, const ThicknessDisplay &display,
                                   ThicknessUnit unit, HostRenderViewRole role)
{
    m_unit=unit;m_resultLabel=data.resultLabel;
    m_actor = vtkSmartPointer<vtkActor>::New();
    m_selectionActor = vtkSmartPointer<vtkActor>::New();
    m_selectionMapper = vtkSmartPointer<vtkPolyDataMapper>::New();
    m_selectionMapper->SetInputData(vtkSmartPointer<vtkPolyData>::New());
    m_legend = vtkSmartPointer<AnalysisLegend>::New();
    m_isSlice = role == HostRenderViewRole::TopDownSlice ||
                role == HostRenderViewRole::FrontBackSlice ||
                role == HostRenderViewRole::LeftRightSlice;
    if (m_isSlice)
    {
        m_mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
        const auto orientation = role == HostRenderViewRole::TopDownSlice ? Orientation::Top_down
                                 : role == HostRenderViewRole::FrontBackSlice
                                     ? Orientation::Front_back
                                     : Orientation::Left_right;
        m_normal = SlicePlaneState::Build(orientation, {}).worldNormal;
        m_plane = vtkSmartPointer<vtkPlane>::New();
        m_plane->SetNormal(m_normal.data());
        m_cutter = vtkSmartPointer<vtkCutter>::New();
        m_cutter->SetCutFunction(m_plane);
        m_cutter->GenerateTrianglesOff();
        m_mapper->SetInputConnection(m_cutter->GetOutputPort());
    }
    else
        m_mapper = vtkSmartPointer<ThicknessSurfaceMapper>::New();
    SetMesh(data.mesh, std::move(data.sliceIndex), data.hasDirectTriangleBuffers);
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetScalarModeToUseCellData();
    m_mapper->SetColorModeToDirectScalars();
    m_mapper->SetResolveCoincidentTopologyToPolygonOffset();
    m_actor->SetMapper(m_mapper);
    m_actor->GetProperty()->LightingOff();
    m_actor->GetProperty()->SetOpacity(display.opacity);
    m_actor->GetProperty()->SetLineWidth(2);
    m_actor->SetVisibility(display.isVisible);
    if (m_isSlice) {
        auto contourMapper = vtkSmartPointer<vtkPolyDataMapper>::New();
        contourMapper->SetInputConnection(m_cutter->GetOutputPort());
        contourMapper->ScalarVisibilityOff();
        m_contourActor = vtkSmartPointer<vtkActor>::New();
        m_contourActor->SetMapper(contourMapper);
        m_contourActor->GetProperty()->SetColor(1, 1, 1);
        m_contourActor->GetProperty()->LightingOff();
        m_contourActor->GetProperty()->SetLineWidth(4);
        m_contourActor->PickableOff();
        m_contourActor->SetVisibility(display.isVisible);
        AttachProp(m_contourActor);
    }
    m_selectionActor->SetMapper(m_selectionMapper);
    m_selectionActor->PickableOff();
    m_selectionActor->GetProperty()->SetColor(1, 1, 1);
    m_selectionActor->GetProperty()->SetLineWidth(3);
    m_selectionActor->GetProperty()->SetPointSize(8);
    m_selectionActor->GetProperty()->RenderPointsAsSpheresOn();
    m_selectionMapper->SetResolveCoincidentTopologyToPolygonOffset();
    m_selectionMapper->SetRelativeCoincidentTopologyPointOffsetParameter(-4);
    m_selectionActor->GetProperty()->LightingOff();
    m_selectionActor->VisibilityOff();
    m_legend->SetLookupTable(data.lookup);
    const std::string title =
        std::string(display.mode == ThicknessDisplayMode::Tolerance ? u8"壁厚公差" : u8"壁厚") +
        (unit == ThicknessUnit::Millimeter ? " [mm]" : " [m]");
    SetThicknessLegend(*m_legend, title.c_str());
    m_legend->SetPosition(display.legendPosition[0],display.legendPosition[1]);
    m_legend->SetPosition(display.legendPosition[0],display.legendPosition[1]);
    m_legend->SetVisibility(display.isVisible && display.hasLegend);
    m_legend->SetMapping(data.range,data.ramp,data.hasValues);
    AttachProp(m_actor);AttachProp(m_selectionActor);AttachProp(m_legend);
}
void ThicknessOverlay::SetDisplayData(const ThicknessDisplayData& data,const ThicknessDisplay& display)
{
    SetMesh(data.mesh, data.sliceIndex, data.hasDirectTriangleBuffers);m_actor->GetProperty()->SetOpacity(display.opacity);m_actor->SetVisibility(display.isVisible);
    if(m_contourActor)m_contourActor->SetVisibility(display.isVisible);
    SetThicknessLegend(*m_legend,(std::string(display.mode==ThicknessDisplayMode::Tolerance ? u8"壁厚公差":u8"壁厚")
        +(m_unit==ThicknessUnit::Millimeter ? " [mm]":" [m]")).c_str());
    m_legend->SetLookupTable(data.lookup);m_legend->SetMapping(data.range,data.ramp,data.hasValues);
    m_legend->SetPosition(display.legendPosition[0],display.legendPosition[1]);
    m_legend->SetVisibility(display.isVisible && display.hasLegend);

}
void ThicknessOverlay::SetInputData(vtkSmartPointer<vtkDataObject> data)
{
    if (auto* mesh = vtkPolyData::SafeDownCast(data)) {
        auto index = mesh == m_mesh ? m_sliceIndex : nullptr;
        SetMesh(mesh, std::move(index), false);
    }
}
void ThicknessOverlay::SetMesh(vtkPolyData* mesh, std::shared_ptr<const ThicknessSliceIndex> sliceIndex,
                               bool hasDirectTriangleBuffers)
{
    if (!mesh || (mesh == m_mesh && sliceIndex == m_sliceIndex)) return;
    if (!m_mesh || mesh->GetPoints() != m_mesh->GetPoints() || mesh->GetPolys() != m_mesh->GetPolys())
        m_selectionActor->VisibilityOff();
    m_mesh = mesh;
    m_sliceIndex = std::move(sliceIndex);
    if (m_cutter)
        UpdateSlice();
    else
        ThicknessSurfaceMapper::SafeDownCast(m_mapper)->SetThicknessInput(mesh, hasDirectTriangleBuffers);
}
void ThicknessOverlay::UpdateSlice()
{
    auto input = m_mesh;
    if (m_sliceIndex) input = m_sliceIndex->Extract(m_mesh, *m_plane);
    m_cutter->SetInputData(input);
}
void ThicknessOverlay::SetOverlayState(const FeatureOverlayState &state)
{
    if (m_plane) {
        const auto before = m_plane->GetMTime();
        if (SliceContourPlane::SetPlane(*m_plane, state.cursor, m_normal, state.modelToWorld)
            && m_plane->GetMTime() != before)
            UpdateSlice();
    }
    Set3DPropsTransform(state.modelToWorld);
}
void ThicknessOverlay::SetSelection(const ThicknessSample *sample)
{
    if (!sample || sample->validity != ThicknessValidity::Valid)
    {
        m_selectionActor->VisibilityOff();
        return;
    }
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToDouble();
    points->InsertNextPoint(sample->source.data());
    // 插值值没有唯一对应的双端；只标记查询位置。
    auto vertices = vtkSmartPointer<vtkCellArray>::New();
    vtkIdType id = 0;
    vertices->InsertNextCell(1, &id);
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetVerts(vertices);
    m_selectionMapper->SetInputData(data);
    m_selectionActor->SetVisibility(m_actor->GetVisibility());
}
std::optional<std::size_t> ThicknessOverlay::GetPickedSample(int x, int y, vtkRenderer *renderer)
{
    if (!renderer || !m_actor->GetVisibility())
        return {};
    auto picker = vtkSmartPointer<vtkCellPicker>::New();
    // 切线是一维屏幕目标；容许像素取整误差，不扩大三维面拾取范围。
    picker->SetTolerance(m_isSlice ? 0.005 : 0.0005);
    picker->PickFromListOn();
    picker->AddPickList(m_actor);
    if (!picker->Pick(x, y, 0, renderer) || picker->GetCellId() < 0)
        return {};
    auto *data = vtkPolyData::SafeDownCast(picker->GetDataSet());
    auto *ids =
        data ? vtkIdTypeArray::SafeDownCast(data->GetCellData()->GetArray("thickness.sample"))
             : nullptr;
    if (!ids || picker->GetCellId() >= ids->GetNumberOfTuples())
        return {};
    const auto value = ids->GetValue(picker->GetCellId());
    return value >= 0 ? std::optional<std::size_t>(static_cast<std::size_t>(value)) : std::nullopt;
}
