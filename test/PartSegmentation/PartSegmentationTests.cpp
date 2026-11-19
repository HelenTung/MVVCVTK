// 测试用途：调度零件分割的算法、目录、谱系、显示、规模、编辑和生命周期测试。
#include "../VtkTestDiagnostics.h"
#include "PartSegmentationTestCases.h"

#include <iostream>
#include <string_view>

namespace {

int GetSuiteFailCount(const std::string_view suite)
{
    if (suite == "algorithm") return GetPartAlgorithmFailCount();
    if (suite == "catalog") return GetPartCatalogFailCount();
    if (suite == "lifecycle") return GetPartLifecycleFailCount();
    if (suite == "scope-lifecycle") return GetPartScopeLifecycleFailCount();
    if (suite == "lineage") return GetPartLineageFailCount();
    if (suite == "display") return GetPartDisplayFailCount();
    if (suite == "surface-product") return GetPartSurfaceProductFailCount();
    if (suite == "scale") return GetPartScaleFailCount();
    if (suite == "edit-profile") return GetPartEditProfileFailCount();
    if (suite == "edit") return GetPartEditFailCount();
    if (suite == "all") {
        return GetPartAlgorithmFailCount()
            + GetPartCatalogFailCount()
            + GetPartLifecycleFailCount()
            + GetPartScopeLifecycleFailCount()
            + GetPartLineageFailCount()
            + GetPartDisplayFailCount()
            + GetPartSurfaceProductFailCount()
            + GetPartScaleFailCount()
            + GetPartEditFailCount();
    }
    return 1;
}

} // namespace

static int Run(int argc, char* argv[])
{
    const std::string_view suite = argc > 1 && argv[1]
        ? std::string_view{ argv[1] }
        : std::string_view{ "all" };
    const int failureCount = GetSuiteFailCount(suite);
    std::cout << "PartSegmentation suite=" << suite
        << " failures=" << failureCount << '\n';
    return failureCount == 0 ? 0 : 1;
}

int main(int argc, char* argv[])
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
