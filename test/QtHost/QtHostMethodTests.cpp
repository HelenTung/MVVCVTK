// 测试用途：统一调度加载、渲染、标签、视图、功能集成、导出和生命周期方法回归。
#include "../VtkTestDiagnostics.h"
#include "../../MVVCVTK/src/Render/Internal/VtkErrorEvent.h"
#include "QtHostMethodCases.h"

#include <array>
#include <cstddef>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <crtdbg.h>
#include <windows.h>
#endif

namespace {

std::string methodExecutable;

struct MethodCase {
    const char* name;
    int (*getFailCount)();
};

constexpr std::size_t methodCaseCount =
    7
#if defined(MVVCVTK_HAS_ORTHOGONAL_CROP)
    + 3
#endif
#if defined(MVVCVTK_HAS_GAP_ANALYSIS)
    + 1
#endif
#if defined(MVVCVTK_HAS_PART_SEGMENTATION)
    + 1
#endif
    ;

constexpr std::array<MethodCase, methodCaseCount> methodCases{{
    { "load", &GetLoadFailCount },
    { "consumer-contract", &GetConsumerContractFailCount },
    { "render", &GetRenderProductFailCount },
    { "label-map", &GetLabelMapFailCount },
    { "view", &GetViewFailCount },
#if defined(MVVCVTK_HAS_ORTHOGONAL_CROP)
    { "crop", &GetCropFailCount },
    { "crop-lifecycle", &GetCropLifecycleFailCount },
    { "crop-archive", &GetCropArchiveFailCount },
#endif
#if defined(MVVCVTK_HAS_GAP_ANALYSIS)
    { "gap", &GetGapFailCount },
#endif
#if defined(MVVCVTK_HAS_PART_SEGMENTATION)
    { "part-scene", &GetPartSceneFailCount },
#endif
    { "export", &GetExportFailCount },
    { "lifecycle", &GetLifecycleFailCount }
}};

constexpr std::string_view methodCaseNames =
    "load|consumer-contract|render|label-map|view|histogram-export"
#if defined(MVVCVTK_HAS_ORTHOGONAL_CROP)
    "|crop|crop-lifecycle|crop-archive|crop-real"
#endif
#if defined(MVVCVTK_HAS_GAP_ANALYSIS)
    "|gap"
#endif
#if defined(MVVCVTK_HAS_PART_SEGMENTATION)
    "|part-scene"
#endif
    "|export|lifecycle";

} // namespace

const std::string& GetMethodExecutable()
{
    return methodExecutable;
}

void SetMethodExecutable(std::string executable)
{
    methodExecutable = std::move(executable);
}

bool GetCaseResult(bool isExpected, const char* caseName)
{
    std::cout << (isExpected ? "PASS: " : "FAIL: ") << caseName << '\n';
    return isExpected;
}

static int RunObjectErrorProbe()
{
    auto object = vtkSmartPointer<vtkObject>::New();
    auto observer = vtkSmartPointer<vtkCallbackCommand>::New();
    unsigned events = 0;
    observer->SetClientData(&events);
    observer->SetCallback([](vtkObject*, unsigned long, void* count, void* message) {
        ++*static_cast<unsigned*>(count);
        RenderInternal::ForwardVtkErrorEvent(message);
    });
    const auto tag = object->AddObserver(vtkCommand::ErrorEvent, observer);

    object->InvokeEvent(vtkCommand::ErrorEvent);
    char emptyMessage[] = "";
    object->InvokeEvent(vtkCommand::ErrorEvent, emptyMessage);
    vtkErrorWithObjectMacro(object.GetPointer(), << "Object error probe payload");
    object->RemoveObserver(tag);

    TestSupport::ExpectedVtkError expected(object, "Expected wrapped error");
    vtkErrorWithObjectMacro(object.GetPointer(), << "Expected wrapped error");
    vtkErrorWithObjectMacro(object.GetPointer(), << "Expected wrapped error with unexpected suffix");
    return events == 3 && expected.GetCount() == 1 ? 0 : 2;
}

static int Run(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--vtk-object-error-probe") {
        return RunObjectErrorProbe();
    }
    SetMethodExecutable(
        argc > 0 && argv[0] ? argv[0] : "");
    if (argc == 3
        && std::string_view(argv[1]) == "--death") {
#ifdef _WIN32
        SetErrorMode(
            SEM_FAILCRITICALERRORS
            | SEM_NOGPFAULTERRORBOX);
        _set_abort_behavior(
            0,
            _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        _CrtSetReportMode(
            _CRT_WARN,
            _CRTDBG_MODE_FILE);
        _CrtSetReportMode(
            _CRT_ERROR,
            _CRTDBG_MODE_FILE);
        _CrtSetReportMode(
            _CRT_ASSERT,
            _CRTDBG_MODE_FILE);
#endif
        std::signal(SIGABRT, [](int) {
            std::_Exit(86);
        });
        std::set_terminate([]() {
            std::_Exit(86);
        });
        return StartLifecycleDeathCase(argv[2]);
    }

    const bool isAllCases = argc == 1;
    const bool isSingleCase =
        argc == 3 && std::string_view(argv[1]) == "--case";
    if (!isAllCases && !isSingleCase) {
        std::cerr
            << "ERROR: use --case "
            << methodCaseNames << '\n';
        return 2;
    }

    const std::string_view selectedCase =
        isSingleCase ? std::string_view(argv[2]) : std::string_view{};
    if(isSingleCase&&selectedCase=="histogram-export")return GetHistogramExportFailCount()?1:0;
#if defined(MVVCVTK_HAS_ORTHOGONAL_CROP)
    // Real production inputs are explicit; absence is NOT RUN with a nonzero
    // exit status, never a passing synthetic/default test case.
    if(isSingleCase&&selectedCase=="crop-real")return GetCropRealFailCount();
#endif
    int failureCount{0};
    bool hasSelectedCase{isAllCases};
    for (const auto& methodCase : methodCases) {
        if (isSingleCase && selectedCase != methodCase.name) {
            continue;
        }
        hasSelectedCase = true;
        failureCount += methodCase.getFailCount();
    }

    if (!hasSelectedCase) {
        std::cerr
            << "ERROR: unknown case '" << selectedCase << "'; use "
            << methodCaseNames << '\n';
        return 2;
    }
    if (failureCount != 0) {
        std::cerr << "Qt Host method cases failed: " << failureCount << '\n';
        return 1;
    }
    std::cout << "Qt Host method cases passed.\n";
    return 0;
}

int main(int argc, char* argv[])
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
