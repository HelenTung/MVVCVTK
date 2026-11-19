// 测试用途：汇总正交裁剪的算法、着色器预览、桥接与应用任务回归。
#include "../VtkTestDiagnostics.h"
#include "CropBridgeTests.h"
#include "PlanarTestSuites.h"

#include <iostream>
#include <string_view>

int GetCropHistoryFailures();
int GetCropGeometryFailures();
int GetCropMeshFailures();
int GetCropCurveWidgetFailures();
int GetCropSphereVisualFailures();
int GetCropCylinderVisualFailures();

static int Run(int argc, char* argv[])
{
    const std::string_view suite =
        argc > 1 && argv[1] ? argv[1] : "all";
    if (suite == "widgets") return GetCropCurveWidgetFailures() == 0 ? 0 : 1;
    if (suite == "sphere-visual") return GetCropSphereVisualFailures() == 0 ? 0 : 1;
    if (suite == "cylinder-visual") return GetCropCylinderVisualFailures() == 0 ? 0 : 1;
    if (suite == "history") return GetCropHistoryFailures() == 0 ? 0 : 1;
    if (suite == "mesh") return GetCropMeshFailures() == 0 ? 0 : 1;
    if (suite == "geometry") return GetCropGeometryFailures() == 0 ? 0 : 1;
    // 性能/回归基准：需要显式 --dims 与真实规模内存，不注册为常规 CTest 用例。
    if (suite == "bench") return RunCropAlgorithmBenchmark(argc, argv);
    if (suite == "algorithm") {
        return CropAlgorithmSuite().GetFailCount() == 0
            ? 0 : 1;
    }
    if (suite == "bridge") {
        return CropBridgeSuite().GetFailCount() == 0
            ? 0 : 1;
    }
    if (suite == "shader") {
        return CropShaderPreviewSuite().GetFailCount() == 0
            ? 0 : 1;
    }
    if (suite == "app") {
        return AppTaskSuite().GetFailCount() == 0
            ? 0 : 1;
    }
    if (suite != "all") {
        std::cerr << "Unknown suite: " << suite << '\n';
        return 2;
    }

    int failureCount = GetCropHistoryFailures() + GetCropGeometryFailures() + GetCropMeshFailures() + GetCropCurveWidgetFailures();
    failureCount += GetCropSphereVisualFailures();
    failureCount += GetCropCylinderVisualFailures();
    failureCount += CropAlgorithmSuite().GetFailCount();
    failureCount += CropBridgeSuite().GetFailCount();
    failureCount += CropShaderPreviewSuite().GetFailCount();
    failureCount += AppTaskSuite().GetFailCount();

    if (failureCount != 0) {
        std::cerr << "PlanarCropTests failed: " << failureCount << '\n';
        return 1;
    }

    std::cout << "PlanarCropTests passed.\n";
    return 0;
}

int main(int argc, char* argv[])
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
