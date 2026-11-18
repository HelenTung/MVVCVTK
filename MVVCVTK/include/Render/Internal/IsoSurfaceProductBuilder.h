#pragma once

#include "Render/Internal/RenderResourceCoordinator.h"

#include <vtkImageData.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkType.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct IsoSurfaceKey final {
    RenderInputStamp inputStamp;
    const void* inputIdentity = nullptr;
    const void* maskIdentity = nullptr;
    vtkMTimeType inputMTime = 0;
    vtkMTimeType inputScalarMTime = 0;
    vtkMTimeType maskMTime = 0;
    vtkMTimeType maskScalarMTime = 0;
    std::array<int, 3> outputDimensions{};
    double isoValue = 0.0;
};

// 可选CPU上传缓存独立于不可变几何；索引缓冲由产品缓存常驻持有，
// 每次上传首帧取得同一只读共享视图，产品及缓存释放时才归还预算。
// 不支持的表示、上下文变化或上传失败仍沿VTK原路径绘制。
class IsoSurfaceIndexCache final {
public:
    explicit IsoSurfaceIndexCache(std::vector<unsigned int> indices);
    ~IsoSurfaceIndexCache();
    // 返回常驻索引的共享只读视图；缓存继续持有同一缓冲，可重复取得。
    // 窄契约：调用方在使用该视图期间必须同时持有其所属产品（由产品owner
    // 保证几何与租约生命周期）；缓存不单独追踪直接取用者的生命周期。
    std::shared_ptr<const std::vector<unsigned int>> TakeIndices();
    bool GetHasIndices() const;
    std::uint64_t GetExpectedBytes() const noexcept;
    std::uint64_t GetBytes() const noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

struct IsoSurfaceProduct final {
    RenderInputUse inputUse;
    std::uint64_t requestRevision = 0;
    RenderInputStamp inputStamp;
    VolumeQuality requestedQuality = VolumeQuality::Auto;
    std::array<int, 3> inputDimensions{};
    double isoValue = 0.0;
    vtkSmartPointer<vtkPolyData> surface;
    // 单一 surface 的 VTK 三角形索引，vertex offset 为 0；时间为 0 表示走原路径。
    std::unique_ptr<IsoSurfaceIndexCache> triangleIndices;
    vtkMTimeType triangleIndicesTime = 0;
    std::uint64_t meshBytes = 0;
    std::uint64_t GetActualBytes() const noexcept
    { return meshBytes + (triangleIndices ? triangleIndices->GetBytes() : 0); }
    bool isPreview = false;
};

struct IsoSurfaceBuildRequest final {
    RenderInputUse inputUse;
    IsoSurfaceKey key;
    std::uint64_t requestRevision = 0;
    VolumeQuality requestedQuality = VolumeQuality::Auto;
    vtkSmartPointer<vtkImageData> input;
    vtkSmartPointer<vtkImageData> mask;
    bool isPreview = false;
    std::weak_ptr<RenderResourceCoordinator> resources;
};

struct IsoSurfaceBuildResult final {
    RenderProductFailure failureReason = RenderProductFailure::None;
    std::shared_ptr<const IsoSurfaceProduct> product;
    std::string message;
};

class IsoSurfaceProductBuilder final {
public:
    // 首段只准入图像/计数工作区；worker 计数后、提取网格前追加网格预留。
    static std::optional<std::uint64_t> GetEstimatedBytes(
        const IsoSurfaceBuildRequest& request);
    IsoSurfaceBuildResult BuildProduct(
        const IsoSurfaceBuildRequest& request,
        const RenderTaskToken& stopToken) const;
};
