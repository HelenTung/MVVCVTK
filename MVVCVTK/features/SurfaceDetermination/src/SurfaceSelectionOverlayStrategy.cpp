#include "SurfaceSelectionOverlayStrategy.h"

#include <vtkDataObject.h>
#include <vtkMapper.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>

#include <utility>

SurfaceSelectionOverlayStrategy::SurfaceSelectionOverlayStrategy(
    std::array<double, 3> normalModel, const bool isSlice)
    : m_actor(m_stream.GetActor())
    , m_normalModel(std::move(normalModel))
    , m_isSlice(isSlice)
{
    // 选区必须一眼区别于银灰主表面：3D 用实心橙红，2D 用同色加粗截线。
    auto* property = m_actor->GetProperty();
    property->SetColor(1.0, 0.42, 0.05);
    property->SetOpacity(1.0);
    // 不依赖场景光照，白色表面和深色背景上都能保持同一醒目颜色。
    property->SetLighting(false);
    if (m_isSlice) {
        property->SetLineWidth(2.5F);
        // 主表面截线偏移 -1；选区再向相机偏移一档，保证橙色截线压在白色线之上。
        m_stream.GetMapper()->SetRelativeCoincidentTopologyLineOffsetParameters(-2.0, -2.0);
    }
    else {
        property->SetLineWidth(1.0F);
        // 与主表面共面：向相机偏移两档，避免 Z 竞争闪烁或被主表面吞没。
        m_stream.GetMapper()->SetRelativeCoincidentTopologyPolygonOffsetParameters(-2.0, -2.0);
    }
    m_actor->SetPickable(false);
    AttachProp(m_actor);
}

void SurfaceSelectionOverlayStrategy::SetInputData(vtkSmartPointer<vtkDataObject>)
{
    // 选区几何只通过显示缓存流进入，不走一次性 vtkPolyData 输入。
}

void SurfaceSelectionOverlayStrategy::SetDisplayCache(
    std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,
    const std::size_t capacity, std::function<void()> requestFrame)
{
    if (m_isSlice)
        m_stream.SetCache(std::move(cache), capacity, std::move(requestFrame), m_normalModel);
    else
        m_stream.SetCache(std::move(cache), capacity, std::move(requestFrame));
}

void SurfaceSelectionOverlayStrategy::SetOverlayState(
    const FeatureOverlayState& state)
{
    Set3DPropsTransform(state.modelToWorld);
    m_stream.SetState(state);
}

void SurfaceSelectionOverlayStrategy::AttachRenderer(
    vtkSmartPointer<vtkRenderer> renderer)
{
    FeatureOverlayBase::AttachRenderer(renderer);
    m_stream.AttachRenderer(renderer);
}

void SurfaceSelectionOverlayStrategy::DetachRenderer(
    vtkSmartPointer<vtkRenderer> renderer)
{
    m_stream.DetachRenderer();
    FeatureOverlayBase::DetachRenderer(renderer);
}
