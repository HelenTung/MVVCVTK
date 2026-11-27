// 测试用途：调度表面确定的算法、几何、显示与生命周期回归。
#include "../VtkTestDiagnostics.h"
#include "SurfaceDeterminationTestCases.h"
#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceDeterminationTestSupport.h"

#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

int GetSharedHistogramFailCount();

namespace {

int GetSuiteFailCount(const std::string_view suite)
{
    if (suite == "algorithm")
        return GetSurfaceBusinessFailCount() + GetSurfaceAlgorithmFailCount()
            + GetSurfaceContractFailCount() + GetSurfaceRoiModeFailCount();
    if (suite == "geometry") return GetSurfaceGeometryFailCount();
    if (suite == "histogram") return GetSurfaceHistogramFailCount();
    if (suite == "seed-window") return GetSurfaceSeedWindowFailCount();
    if (suite == "optimization") return GetSurfaceOptimizationFailCount();
    if (suite == "lifecycle") return GetSurfaceLifecycleFailCount();
    if (suite == "display") return GetSurfaceDisplayFailCount();
    if (suite == "object-retirement") return GetSurfaceObjectRetirementFailCount();
    if (suite == "object-owner-wait") return GetSurfaceObjectOwnerWaitFailCount();
    if (suite == "object-wakeup") return GetSurfaceObjectWakeupFailCount();
    if (suite == "all") {
        return GetSurfaceBusinessFailCount() + GetSurfaceContractFailCount() +
               GetSurfaceRoiModeFailCount() +
               GetSurfaceAlgorithmFailCount() + GetSurfaceGeometryFailCount() +
               GetSurfaceLifecycleFailCount() + GetSurfaceDisplayFailCount() + GetSurfaceSeedWindowFailCount() +
               GetSurfaceOptimizationFailCount()+GetSurfaceHistogramFailCount() +
               GetSurfaceObjectRetirementFailCount()+GetSurfaceObjectOwnerWaitFailCount()+GetSurfaceObjectWakeupFailCount();
    }
    return 1;
}

} // namespace

static int Run(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "shared-histogram")
        return GetSharedHistogramFailCount();
    if (argc == 2 && std::string_view(argv[1]) == "--histogram-audit-schema") {
        std::cout << "SurfaceDeterminationTests --histogram-samples float32-raw nx ny nz histogram.csv\n"
                     "SurfaceDeterminationTests --histogram-raw raw uint16|float32 nx ny nz histogram.csv\n"
                     "Read-only scalar estimation audit; does not run or validate surface geometry.\n";
        return 0;
    }
    if (argc > 1 && (std::string_view(argv[1]) == "--histogram-samples"
        || std::string_view(argv[1]) == "--histogram-raw")) {
        try { return GetSurfaceHistogramAuditResult(argc, argv); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 2; }
    }
    if (argc>1 && std::string_view(argv[1])=="--real-histogram-session") {
        try { return GetSurfaceHistogramSessionResult(argc,argv); }
        catch (const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
    }
    if((argc==9||argc==10)&&std::string_view(argv[1])=="--real-entry") {
        try {
            // 第 10 个参数为可选等待期限（ms）；缺省保持原 8s 行为。
            const auto timeoutMs=argc==10?std::stoull(argv[9]):std::uint64_t{8000};
            return GetSurfaceRealInputFailCount(argv[2],std::stoi(argv[3]),std::stoi(argv[4]),
                std::stoi(argv[5]),std::stod(argv[6]),std::stoull(argv[7]),std::stoull(argv[8]),
                timeoutMs)?1:0;
        } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 2;}
    }
    // 对外部原始体按生产步长提取的 128^3 float32 样本运行同一算法，
    // 不在测试仓库保存 CT；阈值解析和表面提取使用同一个材料流程。
    if (argc == 5 && std::string_view(argv[1]) == "--iso-samples") {
        try {
            std::vector<float> values(128U*128U*128U);
            std::ifstream input(argv[2], std::ios::binary);
            if (!input.read(reinterpret_cast<char*>(values.data()), values.size()*sizeof(float))
                || input.peek() != std::char_traits<char>::eof()) return 2;
            const auto source = SurfaceTest::BuildSnapshot({128,128,128}, {1,1,1}, {0,0,0},
                {1,0,0,0,1,0,0,0,1}, VTK_FLOAT, [&values](const SurfaceTest::Point3& p) {
                    return values[static_cast<std::size_t>(p[0])+128U*(static_cast<std::size_t>(p[1])+128U*static_cast<std::size_t>(p[2]))];
                });
            auto params = SurfaceTest::GetParams(SurfaceDeterminationMethod::GlobalAutomatic); params.initialIsoValue.reset();
            const auto result = SurfaceDeterminationAlgorithm::BuildSurface(source, params, 256U*1024U*1024U, [] { return false; }, {});
            if (result.status != SurfaceResultStatus::Succeeded || !result.isoEstimate) {
                std::cerr << result.message << '\n'; return 1;
            }
            const auto& estimate = *result.isoEstimate;
            std::cout << std::setprecision(17) << "iso=" << estimate.isoValue << " background=" << estimate.backgroundValue
                << " material=" << estimate.materialValue << " samples=" << estimate.sampleCount
                << " excluded=" << estimate.excludedSampleCount << " workingBytes=" << result.requiredBytes << '\n';
            return estimate.isoValue >= std::stod(argv[3]) && estimate.isoValue <= std::stod(argv[4]) ? 0 : 1;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 2; }
    }
    const std::string_view suite = argc > 1 && argv[1]
        ? std::string_view{ argv[1] }
        : std::string_view{ "all" };
    const int failureCount = GetSuiteFailCount(suite);
    std::cout << "SurfaceDetermination suite=" << suite
        << " failures=" << failureCount << '\n';
    return failureCount == 0 ? 0 : 1;
}

int main(int argc, char* argv[])
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
