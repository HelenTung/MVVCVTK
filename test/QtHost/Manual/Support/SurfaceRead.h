#pragma once
#include "Host/SurfaceDeterminationHostTypes.h"
#include "ReportDocument.h"
#include <QByteArray>
#include <QString>
namespace Manual {
struct SurfaceMeasurementCriteria final { double support=.5, sigma=.5, residual=1.; };
// 只保存当前一次筛选的完整原始编号，读取页不会重扫正式几何。
struct SurfaceMeasurementSelection final {
    DataRevisionRef generation,source,mesh;
    DataArray<std::uint64_t> vertices,triangles;
    std::uint64_t totalVertices=0,totalTriangles=0,degenerate=0,rejectedQuality=0;
};
std::shared_ptr<const SurfaceMeasurementSelection> ReadSurfaceMeasurement(
    const SurfaceGenerationSnapshot&,SurfaceMeasurementCriteria,const ReportCheckpoint& = {});
using SurfaceFileCommit = std::function<void(const std::function<void()>&)>;
void ExportSurfaceComparison(const QString&,const SurfaceGenerationSnapshot&,const ReportCheckpoint& = {},const SurfaceFileCommit& = {});
std::uint64_t ExportSurfaceFixture(const QString&,const SurfaceGenerationSnapshot&,
    const std::array<double,16>&,bool selectionOnly,const ReportCheckpoint& = {},const SurfaceFileCommit& = {});
// 逐位校验：与文件导出相同的列/顺序/17 位精度，流式 SHA-256；CSV 为正文（不含 metadata 表头）。
QByteArray DigestSurfaceComparisonBody(const SurfaceGenerationSnapshot&,const ReportCheckpoint& = {});
QByteArray DigestSurfaceFixture(const SurfaceGenerationSnapshot&,const std::array<double,16>&,bool selectionOnly,const ReportCheckpoint& = {});
}
