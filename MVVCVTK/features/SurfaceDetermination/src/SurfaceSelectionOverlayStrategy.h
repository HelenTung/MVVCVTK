#pragma once

#include "Render/Support/FeatureOverlayBase.h"
#include "Render/Support/SpatialMeshView.h"

#include <vtkActor.h>
#include <vtkSmartPointer.h>

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <set>

// 选区裁片高亮：SelectionOnly 的 analysisRoi 选片必须在 3D/2D 中一眼区别于
// 完整银灰表面。本 overlay 复用正式表面的分批显示缓存机制，但使用独立流与
// 高对比橙色材质；3D 视图绘制实心选区面片，2D 切片视图沿同一截面绘制加粗截线。
// 只由 SurfaceDeterminationHostFeature 创建，生命周期与主表面绑定一致。
class SurfaceSelectionOverlayStrategy final : public FeatureOverlayBase {
public:
    explicit SurfaceSelectionOverlayStrategy(
        std::array<double, 3> normalModel = { 0.0, 0.0, 1.0 }, bool isSlice = false);

    void SetInputData(vtkSmartPointer<vtkDataObject> data) override;
    void SetOverlayState(const FeatureOverlayState& state) override;
    void SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,
        std::size_t capacity, std::function<void()> requestFrame);
    FeatureInternal::SpatialMeshView& GetDisplay() noexcept { return m_stream; }
    void CollectDisplayCaches(std::set<FeatureInternal::SpatialMeshCache*>& out) const
    {
        m_stream.CollectCaches(out);
    }
    void SetLayerVisible(bool isVisible)
    {
        m_isLayerVisible = isVisible;
        if (m_actor) m_actor->SetVisibility(isVisible ? 1 : 0);
    }
    bool IsLayerVisible() const { return m_isLayerVisible; }
    bool GetIsSlice() const { return m_isSlice; }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;

private:
    FeatureInternal::SpatialMeshView m_stream;
    vtkSmartPointer<vtkActor> m_actor;
    std::array<double, 3> m_normalModel{ 0.0, 0.0, 1.0 };
    bool m_isSlice = false;
    bool m_isLayerVisible = true;
};
