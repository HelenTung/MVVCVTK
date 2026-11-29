#pragma once

#include "Host/HostFeature.h"
#include "Host/SurfaceDeterminationHostTypes.h"

#include <memory>
#include <optional>
#include <string_view>
#include <vector>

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
    bool AttachHost(const HostFeatureContext& context) override;
    bool DetachHost() override;
    bool OnHostTick() override;

    SurfaceDeterminationAdmission SendRequest(
        SurfaceDeterminationRequest request,
        SurfaceDeterminationCallback onComplete = nullptr);
    SurfaceDeterminationState GetState() const;
    // 在 Host owner 线程读取指定正式代的图层状态。未挂接的正式代报告隐藏。
    std::optional<SurfaceVisibilityRequest> GetGenerationVisibility(DataRevisionRef generation) const;
    // Owner thread. Atomically retires one generation's scope and its checked retention bindings.
    DataCommitResult RetireGeneration(DataRevisionRef generation, DataRevisionRef mesh,
        const std::vector<DataBinding>& retained = {});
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
    // 当前已挂接的轮廓平面数（0–3；按轴独立挂接）。
    // 仅允许在 Host owner 线程调用；仅统计已挂接 actor 的轴。
    std::size_t GetContourPreviewPlaneCount() const;
    // 当前轮廓的三维包围盒（xmin,xmax,ymin,ymax,zmin,zmax）；无轮廓时为零。
    // 仅允许在 Host owner 线程调用；多平面时为已挂接轴的并集。
    std::array<double, 6> GetContourPreviewBounds() const;
    SurfacePointDiagnostic GetPointDiagnostic(DataRevisionRef generation, std::uint64_t pointIndex) const;
    SurfaceRestoreState GetResultValidity(DataRevisionRef generation) const;
    // I-16：只切换显示代（历史网格显示），不改 active 绑定；空/无效 revision 回到 active。
    // 仅同源历史；预览/计算在途、显示准备未收口或跨源时返回 false。仅 Host owner 线程。
    bool SetDisplayedGeneration(DataRevisionRef generation);
    // I-04：表面结果稳定序号（首次发布顺序）；删除不重排、空号不复用；无序号返回空。
    std::optional<std::uint64_t> GetSurfaceDisplayOrdinal(DataRevisionRef generation) const;

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
