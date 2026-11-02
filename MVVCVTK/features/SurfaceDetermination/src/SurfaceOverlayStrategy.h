#pragma once

#include "Render/Support/FeatureOverlayBase.h"
#include "Render/Support/SpatialMeshView.h"

#include <vtkSmartPointer.h>
#include <vtkWeakPointer.h>

#include <array>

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
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override;

private:
    FeatureInternal::SpatialMeshView m_stream;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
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
    vtkWeakPointer<vtkRenderer> m_fxaaRenderer;
    bool m_previousFxaa = false;
};
