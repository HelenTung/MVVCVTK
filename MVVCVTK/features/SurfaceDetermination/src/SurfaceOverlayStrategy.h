#pragma once

#include <memory>
#include "Render/Support/FeatureOverlayBase.h"
#include "Render/Support/SpatialMeshView.h"

#include <vtkActor.h>
#include <vtkSmartPointer.h>
#include <vtkWeakPointer.h>

#include <array>
#include <set>

class vtkActor;
class vtkCutter;
class vtkPlane;
class vtkPolyDataMapper;
class vtkRenderer;

class SurfaceOverlayStrategy final : public FeatureOverlayBase {
public:
    explicit SurfaceOverlayStrategy(bool isPreview = false);

    void SetInputData(
        vtkSmartPointer<vtkDataObject> data) override;
    void SetOverlayState(
        const FeatureOverlayState& state) override;
    void SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,
        std::size_t capacity,std::function<void()> requestFrame);
    FeatureInternal::SpatialMeshView& GetDisplay() noexcept {return m_stream;}
    void CollectDisplayCaches(std::set<FeatureInternal::SpatialMeshCache*>& out) const {m_stream.CollectCaches(out);}
    // 图层显隐只切换 actor 可见性，不重建 5.8M 点叠加。
    void SetLayerVisible(bool isVisible) {
        m_isLayerVisible = isVisible;
        if (m_actor) m_actor->SetVisibility(isVisible ? 1 : 0);
    }
    bool IsLayerVisible() const { return m_isLayerVisible; }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;

private:
    FeatureInternal::SpatialMeshView m_stream;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    bool m_isLayerVisible = true;
};

class SurfaceFxaaLease;

class SurfaceContourOverlayStrategy final : public FeatureOverlayBase {
public:
    SurfaceContourOverlayStrategy();
    void SetInputData(vtkSmartPointer<vtkDataObject> data) override;
    void SetOverlayState(const FeatureOverlayState& state) override;
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;
    // 轮廓来自最近整数体素切片，而灰阶切片停在 cursor 连续坐标；两者可差半体素。
    // 这里在模型空间平移到 cursor 平面，并沿相机方向加微偏移，避免被不透明切片遮挡。
    void SetPlaneOffset(const std::array<double, 3>& offset);
    const std::array<double, 3>& GetPlaneOffset() const noexcept { return m_planeOffset; }

private:
    void ApplyTransform();

    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    std::shared_ptr<SurfaceFxaaLease> m_fxaaLease;
    std::array<double, 16> m_modelToWorld = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    };
    // 模型空间平移到 cursor 平面 + 朝相机的微偏移；不改变轮廓数据本身及 bounds 契约。
    std::array<double, 3> m_planeOffset = { 0.0, 0.0, 0.0 };
};

class SurfaceSliceOverlayStrategy final : public FeatureOverlayBase {
public:
    explicit SurfaceSliceOverlayStrategy(
        std::array<double, 3> normalModel, bool isPreview = false);

    void SetInputData(
        vtkSmartPointer<vtkDataObject> data) override;
    void SetOverlayState(
        const FeatureOverlayState& state) override;
    void SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,
        std::size_t capacity,std::function<void()> requestFrame);
    FeatureInternal::SpatialMeshView& GetDisplay() noexcept {return m_stream;}
    void CollectDisplayCaches(std::set<FeatureInternal::SpatialMeshCache*>& out) const {m_stream.CollectCaches(out);}
    void SetLayerVisible(bool isVisible) {
        m_isLayerVisible = isVisible;
        if (m_actor) m_actor->SetVisibility(isVisible ? 1 : 0);
    }
    bool IsLayerVisible() const { return m_isLayerVisible; }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;

private:
    FeatureInternal::SpatialMeshView m_stream;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkCutter> m_cutter;
    vtkSmartPointer<vtkPlane> m_plane;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    std::array<double, 3> m_normalModel{ 0.0, 0.0, 1.0 };
    // 表面截线显示期间临时开启 FXAA；卸载时恢复渲染器原状态。
    std::shared_ptr<SurfaceFxaaLease> m_fxaaLease;
    bool m_isLayerVisible = true;
};
