#include "SurfaceOverlayStrategy.h"
#include "Render/Support/SliceContourPlane.h"

#include <vtkActor.h>
#include <vtkCutter.h>
#include <vtkDataObject.h>
#include <vtkInformation.h>
#include <vtkInformationIntegerKey.h>
#include <vtkPlane.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>

#include <cmath>
#include <limits>
#include <utility>

namespace {

// 3D 网格保持原有银灰；只有 2D 切片截线用浅暖白高亮当前阈值，
// 预览仍用黄色区分。正式网格颜色不随模式变化。
constexpr double kFormalMeshRed = 0.78;
constexpr double kFormalMeshGreen = 0.78;
constexpr double kFormalMeshBlue = 0.79;
constexpr double kFormalSliceRed = 1.0;
constexpr double kFormalSliceGreen = 0.96;
constexpr double kFormalSliceBlue = 0.75;
constexpr double kPreviewMeshRed = 0.15;
constexpr double kPreviewMeshGreen = 0.85;
constexpr double kPreviewMeshBlue = 1.0;
constexpr double kPreviewSliceRed = 1.0;
constexpr double kPreviewSliceGreen = 1.0;
constexpr double kPreviewSliceBlue = 0.0;

bool SetNormalized(std::array<double, 3>& normal)
{
    const double length = std::sqrt(
        normal[0] * normal[0]
        + normal[1] * normal[1]
        + normal[2] * normal[2]);
    if (!std::isfinite(length)
        || length <= std::numeric_limits<double>::epsilon()) {
        return false;
    }
    for (double& value : normal) value /= length;
    return true;
}

void SetFxaaRenderer(vtkWeakPointer<vtkRenderer>& bound, vtkRenderer* next)
{
    if (bound.GetPointer() == next) return;
    static auto* users = vtkInformationIntegerKey::MakeKey("SurfaceFxaaUsers", "MVVCVTK");
    static auto* previous = vtkInformationIntegerKey::MakeKey("SurfacePreviousFxaa", "MVVCVTK");
    if (auto* renderer = bound.GetPointer()) {
        auto* info = renderer->GetInformation();
        if (info && info->Has(users)) {
            const int remaining = info->Get(users) - 1;
            if (remaining == 0) {
                renderer->SetUseFXAA(info->Get(previous));
                info->Remove(users);
                info->Remove(previous);
            } else {
                info->Set(users, remaining);
            }
        }
    }
    bound = next;
    if (!next) return;
    if (!next->GetInformation()) {
        vtkNew<vtkInformation> info;
        next->SetInformation(info);
    }
    auto* info = next->GetInformation();
    if (!info->Has(users)) info->Set(previous, next->GetUseFXAA());
    info->Set(users, info->Get(users) + 1);
    next->UseFXAAOn();
}

void SetActorStyle(vtkActor& actor, bool isSlice, bool isPreview)
{
    // 3D 网格保持银灰不变；2D 截线用浅暖白高亮阈值，预览线仍为黄色。
    if (isPreview && isSlice)
        actor.GetProperty()->SetColor(kPreviewSliceRed, kPreviewSliceGreen, kPreviewSliceBlue);
    else if (isPreview)
        actor.GetProperty()->SetColor(kPreviewMeshRed, kPreviewMeshGreen, kPreviewMeshBlue);
    else if (isSlice)
        actor.GetProperty()->SetColor(kFormalSliceRed, kFormalSliceGreen, kFormalSliceBlue);
    else
        actor.GetProperty()->SetColor(kFormalMeshRed, kFormalMeshGreen, kFormalMeshBlue);
    actor.GetProperty()->SetOpacity(isSlice ? 1.0 : isPreview ? 0.35 : 1.0);
    actor.GetProperty()->SetLighting(!isSlice && !isPreview);
    actor.GetProperty()->SetAmbient(0.30);
    actor.GetProperty()->SetDiffuse(0.70);
    if (!isSlice && !isPreview) {
        // 仅正式三维网格带轻微高光，避免与体数据叠加时显得平或发白。
        actor.GetProperty()->SetSpecular(0.12);
        actor.GetProperty()->SetSpecularPower(18.0);
    }
    if (isPreview && !isSlice) actor.GetProperty()->SetRepresentationToWireframe();
    actor.SetPickable(false);
}

} // namespace

SurfaceOverlayStrategy::SurfaceOverlayStrategy(bool isPreview)
    : m_actor(m_stream.GetActor())
    , m_mapper(m_stream.GetMapper())
{
    m_mapper->ScalarVisibilityOff();
    m_mapper->SetResolveCoincidentTopologyToPolygonOffset();
    m_actor->SetMapper(m_mapper);
    SetActorStyle(*m_actor, false, isPreview);
    AttachProp(m_actor);
}

void SurfaceOverlayStrategy::SetInputData(
    vtkSmartPointer<vtkDataObject> data)
{
    auto* surface = vtkPolyData::SafeDownCast(data);
    if (!surface) return;
    m_mapper->SetInputData(surface);
}
void SurfaceOverlayStrategy::SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,
    std::size_t capacity,std::function<void()> requestFrame)
{
    m_stream.SetCache(std::move(cache),capacity,std::move(requestFrame));
}
void SurfaceOverlayStrategy::AttachRenderer(vtkSmartPointer<vtkRenderer> renderer)
{
    FeatureOverlayBase::AttachRenderer(renderer);m_stream.AttachRenderer(renderer);
}
void SurfaceOverlayStrategy::DetachRenderer(vtkSmartPointer<vtkRenderer> renderer)
{
    m_stream.DetachRenderer();FeatureOverlayBase::DetachRenderer(renderer);
}

void SurfaceOverlayStrategy::SetOverlayState(
    const FeatureOverlayState& state)
{
    Set3DPropsTransform(state.modelToWorld);
    m_stream.SetState(state);
}

SurfaceContourOverlayStrategy::SurfaceContourOverlayStrategy()
    : m_actor(vtkSmartPointer<vtkActor>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
{
    m_mapper->SetInputData(vtkSmartPointer<vtkPolyData>::New());
    m_mapper->ScalarVisibilityOff();
    // 与切片图像共面：线偏移拉向相机，避免深度竞争造成闪烁或断续。
    m_mapper->SetResolveCoincidentTopologyToPolygonOffset();
    m_mapper->SetRelativeCoincidentTopologyLineOffsetParameters(-1.0, -1.0);
    m_actor->SetMapper(m_mapper);
    // 预览阈值轮廓：黄色细线；正式表面仍用浅暖白截线，便于区分预览/正式。
    m_actor->GetProperty()->SetColor(kPreviewSliceRed, kPreviewSliceGreen, kPreviewSliceBlue);
    m_actor->GetProperty()->SetLineWidth(1.0F);
    m_actor->GetProperty()->SetLighting(false);
    m_actor->SetPickable(false);
    AttachProp(m_actor);
}
SurfaceContourOverlayStrategy::~SurfaceContourOverlayStrategy()
{
    if (auto* renderer = m_fxaaRenderer.GetPointer()) DetachRenderer(renderer);
}

void SurfaceContourOverlayStrategy::SetInputData(vtkSmartPointer<vtkDataObject> data)
{
    auto* contour = vtkPolyData::SafeDownCast(data);
    if (!contour) return;
    m_mapper->SetInputData(contour);
}
void SurfaceContourOverlayStrategy::SetOverlayState(const FeatureOverlayState& state)
{
    Set3DPropsTransform(state.modelToWorld);
}
void SurfaceContourOverlayStrategy::AttachRenderer(vtkSmartPointer<vtkRenderer> renderer)
{
    FeatureOverlayBase::AttachRenderer(renderer);
    if (renderer) SetFxaaRenderer(m_fxaaRenderer, renderer);
}
void SurfaceContourOverlayStrategy::DetachRenderer(vtkSmartPointer<vtkRenderer> renderer)
{
    FeatureOverlayBase::DetachRenderer(renderer);
    if (renderer.GetPointer() == m_fxaaRenderer.GetPointer()) {
        SetFxaaRenderer(m_fxaaRenderer, nullptr);
    }
}

SurfaceSliceOverlayStrategy::SurfaceSliceOverlayStrategy(
    std::array<double, 3> normalModel, bool isPreview)
    : m_actor(m_stream.GetActor())
    , m_cutter(vtkSmartPointer<vtkCutter>::New())
    , m_plane(vtkSmartPointer<vtkPlane>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_normalModel(std::move(normalModel))
{
    if (!SetNormalized(m_normalModel)) {
        m_normalModel = { 0.0, 0.0, 1.0 };
    }
    m_plane->SetNormal(m_normalModel.data());
    m_cutter->SetCutFunction(m_plane);
    m_cutter->SetInputData(vtkSmartPointer<vtkPolyData>::New());
    m_cutter->GenerateTrianglesOff();
    m_mapper->SetInputConnection(m_cutter->GetOutputPort());
    m_mapper->ScalarVisibilityOff();
    // 截线与切片图像共面：线偏移拉向相机，避免深度竞争造成闪烁或断续。
    m_mapper->SetResolveCoincidentTopologyToPolygonOffset();
    m_mapper->SetRelativeCoincidentTopologyLineOffsetParameters(-1.0, -1.0);
    m_actor->SetMapper(m_mapper);
    SetActorStyle(*m_actor, true, isPreview);
    // VGMAX 的切片截线为细线；线宽随屏幕像素，不随缩放变化。
    m_actor->GetProperty()->SetLineWidth(1.0F);
    AttachProp(m_actor);
}

void SurfaceSliceOverlayStrategy::SetInputData(
    vtkSmartPointer<vtkDataObject> data)
{
    auto* surface = vtkPolyData::SafeDownCast(data);
    if (surface) {
        m_cutter->SetInputData(surface);
    } else {
        m_cutter->SetInputData(vtkSmartPointer<vtkPolyData>::New());
    }
}
void SurfaceSliceOverlayStrategy::SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,
    std::size_t capacity,std::function<void()> requestFrame)
{
    m_stream.SetCache(std::move(cache),capacity,std::move(requestFrame),m_normalModel);
    m_actor->SetMapper(m_stream.GetMapper());
}
SurfaceSliceOverlayStrategy::~SurfaceSliceOverlayStrategy()
{
    if (auto* renderer = m_boundRenderer.GetPointer()) DetachRenderer(renderer);
}

void SurfaceSliceOverlayStrategy::SetLayerVisible(bool isVisible)
{
    m_isLayerVisible = isVisible;
    m_actor->SetVisibility(isVisible);
    SetFxaaRenderer(m_fxaaRenderer, isVisible ? m_boundRenderer.GetPointer() : nullptr);
}

void SurfaceSliceOverlayStrategy::AttachRenderer(vtkSmartPointer<vtkRenderer> renderer)
{
    if (!renderer) return;
    FeatureOverlayBase::AttachRenderer(renderer);
    m_stream.AttachRenderer(renderer);
    m_boundRenderer = renderer;
    SetFxaaRenderer(m_fxaaRenderer, m_isLayerVisible ? renderer.GetPointer() : nullptr);
}

void SurfaceSliceOverlayStrategy::DetachRenderer(vtkSmartPointer<vtkRenderer> renderer)
{
    FeatureOverlayBase::DetachRenderer(renderer);
    if (renderer.GetPointer() == m_boundRenderer.GetPointer()) {
        m_stream.DetachRenderer();
        SetFxaaRenderer(m_fxaaRenderer, nullptr);
        m_boundRenderer = nullptr;
    }
}

void SurfaceSliceOverlayStrategy::SetOverlayState(
    const FeatureOverlayState& state)
{
    if (!SliceContourPlane::SetPlane(*m_plane, state.cursor, m_normalModel, state.modelToWorld)) return;
    Set3DPropsTransform(state.modelToWorld);
    m_stream.SetState(state);
}
