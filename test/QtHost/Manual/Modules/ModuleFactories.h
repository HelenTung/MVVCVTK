// 测试用途：声明功能测试页面的创建入口，供共享测试窗口组合。
#pragma once
#include "ModulePanel.h"
#include <QJsonArray>
#include <QMap>
class CropHostFeature;
class GapHostFeature;
class PartSegmentationHostFeature;
class SurfaceDeterminationHostFeature;
class ArtifactReductionHostFeature;
class ModelRotationHostFeature;
class MetrologyAlignmentHostFeature;
class WallThicknessHostFeature;
class RoiEditingHostFeature;
namespace Manual {
class ReferenceDataSource;
ModulePanel* CreateDataTest(TestContext, std::shared_ptr<ReferenceDataSource>, QWidget*,
    std::shared_ptr<RoiEditingHostFeature>);
ModulePanel* CreateViewTest(TestContext, QWidget*);
ModulePanel* CreateCropTest(TestContext, std::shared_ptr<CropHostFeature>, QWidget*);
ModulePanel* CreateGapTest(TestContext, std::shared_ptr<GapHostFeature>, QWidget*);
ModulePanel* CreatePartTest(TestContext, std::shared_ptr<PartSegmentationHostFeature>, QWidget*);
void AttachPartEditActions(ModulePanel*, std::shared_ptr<PartSegmentationHostFeature>,
    std::shared_ptr<QJsonArray> batches, std::shared_ptr<QMap<QString, int>> batchCounters);
ModulePanel* CreateSurfaceTest(TestContext, std::shared_ptr<SurfaceDeterminationHostFeature>, QWidget*);
ModulePanel* CreateArtifactTest(TestContext, std::shared_ptr<ArtifactReductionHostFeature>, QWidget*);
ModulePanel* CreateWallTest(TestContext, std::shared_ptr<WallThicknessHostFeature>, QWidget*);
ModulePanel* CreateRotationTest(TestContext, std::shared_ptr<ModelRotationHostFeature>, QWidget*);
ModulePanel* CreateRoiTest(TestContext, std::shared_ptr<RoiEditingHostFeature>, QWidget*);
ModulePanel* CreateAlignmentTest(TestContext, std::shared_ptr<MetrologyAlignmentHostFeature>,
    std::shared_ptr<ReferenceDataSource>, QWidget*);
void AttachInspectionActions(ModulePanel*, std::shared_ptr<MetrologyAlignmentHostFeature>,
    std::function<DataRevisionRef()> currentAlignment);
}
