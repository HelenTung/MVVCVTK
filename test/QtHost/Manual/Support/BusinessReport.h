#pragma once
#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <QJsonObject>
#include <QSet>
#include <QVector>
#include "ReportDocument.h"
class GapHostFeature;
class WallThicknessHostFeature;
class SurfaceDeterminationHostFeature;
class MetrologyAlignmentHostFeature;
class ArtifactReductionHostFeature;
namespace Manual {
class TestWorkflow;
#if defined(MANUAL_ARTIFACT)
void AttachReportSource(TestWorkflow&,std::shared_ptr<ArtifactReductionHostFeature>);
#endif
#if defined(MANUAL_GAP)
// 孔隙报告文档只依赖冻结结果读取器和原生结果表分页读取；不依赖工作台窗口或模块面板。
QVector<ReportDocument> BuildGapReportDocuments(std::shared_ptr<GapHostFeature> feature,
    const QJsonObject& record,const QSet<QString>& known,
    const std::function<QJsonObject(DataRevisionRef,std::size_t,std::size_t,
        std::optional<std::array<double,2>>)>& read);
void AttachReportSource(TestWorkflow&,std::shared_ptr<GapHostFeature>);
#endif
#if defined(MANUAL_WALL)
void AttachReportSource(TestWorkflow&,std::shared_ptr<WallThicknessHostFeature>);
#endif
#if defined(MANUAL_SURFACE)
void AttachReportSource(TestWorkflow&,std::shared_ptr<SurfaceDeterminationHostFeature>);
#endif
#if defined(MANUAL_ALIGNMENT)
void AttachReportSource(TestWorkflow&,std::shared_ptr<MetrologyAlignmentHostFeature>);
#endif
}
