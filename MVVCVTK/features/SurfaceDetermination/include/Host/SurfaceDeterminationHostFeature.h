#pragma once

#include "Host/HostFeature.h"
#include "Host/SurfaceDeterminationHostTypes.h"

#include <memory>
#include <string_view>

class SurfaceDeterminationHostFeature final : public HostFeature {
public:
    explicit SurfaceDeterminationHostFeature(
        SurfaceDeterminationConfig config = {});
    ~SurfaceDeterminationHostFeature() noexcept override;

    SurfaceDeterminationHostFeature(
        const SurfaceDeterminationHostFeature&) = delete;
    SurfaceDeterminationHostFeature& operator=(
        const SurfaceDeterminationHostFeature&) = delete;
    SurfaceDeterminationHostFeature(
        SurfaceDeterminationHostFeature&&) = delete;
    SurfaceDeterminationHostFeature& operator=(
        SurfaceDeterminationHostFeature&&) = delete;

    std::string_view GetFeatureId() const noexcept override;
    FeatureDataContract GetDataContract() const override;
    std::vector<FeatureOperationState> GetOperationStates() const override;
    bool AttachHost(const HostFeatureContext& context) override;
    bool DetachHost() override;
    bool OnHostTick() override;

    SurfaceDeterminationAdmission SendRequest(
        SurfaceDeterminationRequest request,
        SurfaceDeterminationCallback onComplete = nullptr);
    SurfaceDeterminationState GetState() const;
    std::shared_ptr<const SurfaceGenerationSnapshot>
        GetSurfaceSnapshot() const;
    std::shared_ptr<const SurfaceGenerationSnapshot>
        GetSurfaceSnapshot(std::string_view scope) const;
    // 精确历史读取不隐含对当前输入仍适用。
    std::shared_ptr<const SurfaceGenerationSnapshot>
        GetSurfaceSnapshot(DataRevisionRef revision) const;
    std::shared_ptr<const SurfaceGenerationSnapshot>
        GetPreviewSnapshot() const;
    // 测试/宿主查询：当前是否有 contour-only 预览（不进数据图、不产生结果）。
    // 仅允许在 Host owner 线程调用；内部状态无跨线程同步。
    bool GetHasContourPreview() const;
    // 当前轮廓的三维包围盒（xmin,xmax,ymin,ymax,zmin,zmax）；无轮廓时为零。
    // 仅允许在 Host owner 线程调用。
    std::array<double, 6> GetContourPreviewBounds() const;
    SurfacePointDiagnostic GetPointDiagnostic(DataRevisionRef generation, std::uint64_t pointIndex) const;
    SurfaceRestoreState GetResultValidity(DataRevisionRef generation) const;

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
