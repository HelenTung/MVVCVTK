add_executable(qt_feature_tests main.cpp TestCaseRunner.cpp
    UiChainSimTests.cpp UiChainSimTests.h
    RecordWriterStress.cpp RecordWriterStress.h
    ReportWorkflowTests.cpp ReportWorkflowTests.h ReportRepairTests.cpp ReportLargeTests.cpp ReportLargeTests.h
    RoiContinuousRegression.py ReportLargeRegression.py
    Stage15_3VgmaxTests.h Stage15_3LaneATests.cpp Stage15_3LaneBTests.cpp
    Stage15_3LaneCTests.cpp Stage15_3LaneDTests.cpp Stage15_3LaneETests.cpp
    Stage15_4Wave1Tests.cpp Stage15_4VgmaxTests.cpp Stage15_4VgmaxTests.h
    Stage15_5UserFixTests.h Stage15_5TestSupport.h Stage15_5TestSupport.cpp
    Stage15_5UiTests.cpp Stage15_5BottleTests.cpp)
if(TARGET MVVCVTK::GapAnalysis)
    target_sources(qt_feature_tests PRIVATE GapReportTests.cpp GapReportTests.h)
endif()
target_link_libraries(qt_feature_tests PRIVATE qt_feature_test_support)
if(WIN32)
    # UI 链模拟逐步记录 WorkingSet/PrivateBytes；DXGI 作为 NVML 不可用时的显存只读回退。
    target_link_libraries(qt_feature_tests PRIVATE psapi dxgi)
endif()
target_include_directories(qt_feature_tests PRIVATE "${PROJECT_SOURCE_DIR}/MVVCVTK/src"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/include")
SetQtTargetDefaults(qt_feature_tests)
set_target_properties(qt_feature_tests PROPERTIES OUTPUT_NAME QtFeatureTests
    PROJECT_LABEL QtFeatureTests FOLDER "MVVCVTK/test/Automation")
list(JOIN MVVCVTK_RUNTIME_DIRS ";" automation_runtime_path)
set_property(TARGET qt_feature_tests PROPERTY VS_DEBUGGER_ENVIRONMENT
    "PATH=${automation_runtime_path};%PATH%\nQT_PLUGIN_PATH=${MVVCVTK_QT_PLUGIN_DIR}")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/RunQtFeatureTests-$<CONFIG>.cmd" CONTENT
    "@echo off\nsetlocal\nset \"PATH=${automation_runtime_path};%PATH%\"\nset \"QT_PLUGIN_PATH=${MVVCVTK_QT_PLUGIN_DIR}\"\n\"$<TARGET_FILE:qt_feature_tests>\" %*\n")
vtk_module_autoinit(TARGETS qt_feature_tests MODULES ${MVVCVTK_QT_VTK_TARGETS})
add_test(NAME QtFeature.CaptureConsistency COMMAND qt_feature_tests --background --capture-consistency-only
    --capture-output "${CMAKE_CURRENT_BINARY_DIR}/capture-consistency-$<CONFIG>")
SetTestRuntime(QtFeature.CaptureConsistency qt_feature_tests)
set_tests_properties(QtFeature.CaptureConsistency PROPERTIES RUN_SERIAL TRUE TIMEOUT 0 LABELS "capture")
add_test(NAME QtFeature.UiDatasetSessions COMMAND qt_feature_tests --background --ui-dataset-sessions)
SetTestRuntime(QtFeature.UiDatasetSessions qt_feature_tests)
set_tests_properties(QtFeature.UiDatasetSessions PROPERTIES RUN_SERIAL TRUE TIMEOUT 120)
add_test(NAME QtFeature.Stage15_4Wave1 COMMAND qt_feature_tests --background --stage15-4-wave1)
SetTestRuntime(QtFeature.Stage15_4Wave1 qt_feature_tests)
set_tests_properties(QtFeature.Stage15_4Wave1 PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
# Stage-15.4 Wave 3：相机/灯光/裁切/ROI 工具/校正与姿态弹窗/对齐 2×2 全专项。
add_test(NAME QtFeature.Stage15_4Vgmax COMMAND qt_feature_tests --background --stage15-4-vgmax
    --stage15-4-vgmax-output "${CMAKE_CURRENT_BINARY_DIR}/stage15-4-vgmax-$<CONFIG>")
SetTestRuntime(QtFeature.Stage15_4Vgmax qt_feature_tests)
set_tests_properties(QtFeature.Stage15_4Vgmax PROPERTIES RUN_SERIAL TRUE TIMEOUT 900)
# Stage-15.5 用户修复：T7/T8 顶栏/菜单与 T1–T6/T9–T11 真瓶闭环；
# 真瓶路径由 cache 变量显式传入，缺省时真瓶用例记 BLOCKED 而不是伪造。
set(MVVCVTK_STAGE15_5_RAW "" CACHE FILEPATH
    "Stage-15.5 真瓶 RAW 路径；为空时真瓶用例记 BLOCKED")
set(stage15_5_args --background --stage15-5-user-fixes
    --stage15-5-output "${CMAKE_CURRENT_BINARY_DIR}/stage15-5-$<CONFIG>")
if(MVVCVTK_STAGE15_5_RAW)
    list(APPEND stage15_5_args --stage15-5-raw "${MVVCVTK_STAGE15_5_RAW}")
endif()
add_test(NAME QtFeature.Stage15_5UserFixes COMMAND qt_feature_tests ${stage15_5_args})
SetTestRuntime(QtFeature.Stage15_5UserFixes qt_feature_tests)
set_tests_properties(QtFeature.Stage15_5UserFixes PROPERTIES RUN_SERIAL TRUE TIMEOUT 0)
# Stage 2C UI/报告/导入回归：合成 8³ 小数据只证明 UI/协议闭环，不冒充真实数据验收。
add_test(NAME QtFeature.Remediation3hUi COMMAND qt_feature_tests --background --remediation3h-ui
    --remediation3h-output "${CMAKE_CURRENT_BINARY_DIR}/remediation3h-ui-$<CONFIG>")
SetTestRuntime(QtFeature.Remediation3hUi qt_feature_tests)
set_tests_properties(QtFeature.Remediation3hUi PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
add_test(NAME QtFeature.VolumeModePixels COMMAND qt_feature_tests --background --volume-mode-pixels)
SetTestRuntime(QtFeature.VolumeModePixels qt_feature_tests)
set_tests_properties(QtFeature.VolumeModePixels PROPERTIES RUN_SERIAL TRUE TIMEOUT 120)
if(TARGET MVVCVTK::PartSegmentation)
    add_test(NAME QtFeature.PartOpacityIntent COMMAND qt_feature_tests --background --part-opacity-intent)
    SetTestRuntime(QtFeature.PartOpacityIntent qt_feature_tests)
    set_tests_properties(QtFeature.PartOpacityIntent PROPERTIES RUN_SERIAL TRUE TIMEOUT 120)
endif()
# Stage-15.3 VGMAX UI：导入弹窗非模态/尺寸识别/字节校验/会话记忆与扩展点基座。
add_test(NAME QtFeature.Stage15_3VgmaxUi COMMAND qt_feature_tests --background --vgmax-stage15-3-tests
    --vgmax-stage15-3-output "${CMAKE_CURRENT_BINARY_DIR}/stage15-3-vgmax-ui-$<CONFIG>")
SetTestRuntime(QtFeature.Stage15_3VgmaxUi qt_feature_tests)
set_tests_properties(QtFeature.Stage15_3VgmaxUi PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
add_test(NAME QtFeature.Reports COMMAND qt_feature_tests --background --reports-only)
SetTestRuntime(QtFeature.Reports qt_feature_tests)
set_tests_properties(QtFeature.Reports PROPERTIES TIMEOUT 0 LABELS "Reports;preview")
if(TARGET MVVCVTK::GapAnalysis)
    add_test(NAME QtFeature.GapReportContract COMMAND qt_feature_tests --background --gap-report-contract)
    SetTestRuntime(QtFeature.GapReportContract qt_feature_tests)
    set_tests_properties(QtFeature.GapReportContract PROPERTIES RUN_SERIAL TRUE TIMEOUT 0 LABELS "Reports;Gap")
    if(MVVCVTK_GAP_REAL_SMALL_INPUT)
        # 真实输入的统计参数必须显式配置，不在测试里猜数据契约。
        set(MVVCVTK_GAP_REAL_SMALL_SPACING_MM "" CACHE STRING "真实孔隙报告输入的等距体素间距 mm")
        set(MVVCVTK_GAP_REAL_SMALL_ISO "" CACHE STRING "真实孔隙报告输入的绝对 ISO 阈值")
        set(MVVCVTK_GAP_REAL_SMALL_BACKGROUND "" CACHE STRING "真实孔隙报告输入的背景灰度均值")
        set(MVVCVTK_GAP_REAL_SMALL_MATERIAL "" CACHE STRING "真实孔隙报告输入的材料灰度均值")
        if(NOT MVVCVTK_GAP_REAL_SMALL_SPACING_MM STREQUAL ""
                AND NOT MVVCVTK_GAP_REAL_SMALL_ISO STREQUAL ""
                AND NOT MVVCVTK_GAP_REAL_SMALL_BACKGROUND STREQUAL ""
                AND NOT MVVCVTK_GAP_REAL_SMALL_MATERIAL STREQUAL "")
            add_test(NAME QtFeature.GapReportContractReal COMMAND qt_feature_tests --background
                --gap-report-contract --gap-report-real-input "${MVVCVTK_GAP_REAL_SMALL_INPUT}"
                --gap-report-real-spacing "${MVVCVTK_GAP_REAL_SMALL_SPACING_MM}"
                --gap-report-real-iso "${MVVCVTK_GAP_REAL_SMALL_ISO}"
                --gap-report-real-background "${MVVCVTK_GAP_REAL_SMALL_BACKGROUND}"
                --gap-report-real-material "${MVVCVTK_GAP_REAL_SMALL_MATERIAL}")
            SetTestRuntime(QtFeature.GapReportContractReal qt_feature_tests)
            set_tests_properties(QtFeature.GapReportContractReal PROPERTIES RUN_SERIAL TRUE TIMEOUT 0 LABELS "real-data;Reports;Gap")
        endif()
    endif()
endif()
# 大报告专项完整读取真实 600 整卷；不裁 ROI、不截取结果行。
set(MVVCVTK_QT_REPORT_INPUT "" CACHE FILEPATH "600x1800x600 float32 报告专项真实 CT")
set(MVVCVTK_QT_REPORT_SPACING_MM "" CACHE STRING "报告专项真实 CT 的等距体素间距，mm")
if(MVVCVTK_QT_REPORT_INPUT)
    if(NOT EXISTS "${MVVCVTK_QT_REPORT_INPUT}" OR NOT MVVCVTK_QT_REPORT_SPACING_MM)
        message(FATAL_ERROR "真实大报告回归需要存在的 RAW 和明确的 MVVCVTK_QT_REPORT_SPACING_MM")
    endif()
    foreach(feature IN ITEMS SurfaceDetermination PartSegmentation GapAnalysis MetrologyAlignment WallThickness)
        if(NOT TARGET MVVCVTK::${feature})
            message(FATAL_ERROR "真实大报告回归缺少 ${feature}")
        endif()
    endforeach()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME QtFeature.ReportsLarge COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/ReportLargeRegression.py"
        --input "${MVVCVTK_QT_REPORT_INPUT}" --spacing "${MVVCVTK_QT_REPORT_SPACING_MM}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/report-large-final-$<CONFIG>" --launcher "${CMAKE_BINARY_DIR}/RunQtFeatureTests-$<CONFIG>.cmd")
    # 整卷按全量完成判定，不因固定小时数终止正常的大数据任务。
    set_tests_properties(QtFeature.ReportsLarge PROPERTIES LABELS "real-data;Reports;large" RUN_SERIAL TRUE TIMEOUT 0)
endif()

# 真实整卷回归显式启用，不用合成输入替代缺失的 CT 或采集间距。
set(MVVCVTK_QT_ROI_CHAIN_INPUT "" CACHE FILEPATH "600x1800x600 float32 真实 CT")
set(MVVCVTK_QT_ROI_CHAIN_SPACING_MM "" CACHE STRING "真实 CT 的等距体素间距，mm")
if(MVVCVTK_QT_ROI_CHAIN_INPUT)
    if(NOT EXISTS "${MVVCVTK_QT_ROI_CHAIN_INPUT}" OR NOT MVVCVTK_QT_ROI_CHAIN_SPACING_MM)
        message(FATAL_ERROR "连续 ROI 真实回归需要存在的 RAW 和明确的 MVVCVTK_QT_ROI_CHAIN_SPACING_MM")
    endif()
    foreach(feature IN ITEMS RoiEditing OrthogonalCrop SurfaceDetermination PartSegmentation
            GapAnalysis ArtifactReduction MetrologyAlignment WallThickness)
        if(NOT TARGET MVVCVTK::${feature})
            message(FATAL_ERROR "连续 ROI 真实回归缺少 ${feature}")
        endif()
    endforeach()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    foreach(scenario IN ITEMS 00-multi-roi-operations 01-alternating-rois 02-roi-revisions
            03-repeat-same-crop 04-mixed-shape-crop 05-independent-crops-complete
            06-multi-level-loop 07-preview-to-roi 08-crop-history-branches
            09-label-edit-wall-repeat 10-surface-metrology-cycle 11-interleaved-old-chain)
        add_test(NAME QtFeature.RoiContinuous.${scenario}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/RoiContinuousRegression.py"
                --input "${MVVCVTK_QT_ROI_CHAIN_INPUT}" --spacing "${MVVCVTK_QT_ROI_CHAIN_SPACING_MM}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/roi-continuous-$<CONFIG>"
                --launcher "${CMAKE_BINARY_DIR}/RunQtFeatureTests-$<CONFIG>.cmd" --case "${scenario}")
        # 以完整业务终态验收，耗时增加不自动中断已接纳的大数据任务。
        set_tests_properties(QtFeature.RoiContinuous.${scenario} PROPERTIES
            LABELS "real-data;roi;continuous;Reports;preview" RUN_SERIAL TRUE TIMEOUT 0)
    endforeach()
endif()

add_test(NAME QtFeature.RoiUiText COMMAND qt_feature_tests --roi-ui-text-only)
SetTestRuntime(QtFeature.RoiUiText qt_feature_tests)
# 壁厚样本定位回归：派发页面 LocateMinimum/SelectSample 动作，校验三向切片游标实际跳转。
if(TARGET MVVCVTK::WallThickness AND TARGET MVVCVTK::PartSegmentation AND TARGET MVVCVTK::SurfaceDetermination)
    add_test(NAME QtFeature.WallWorkflow COMMAND qt_feature_tests --background --wall-workflow)
    SetTestRuntime(QtFeature.WallWorkflow qt_feature_tests)
    set_tests_properties(QtFeature.WallWorkflow PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
endif()
if(MVVCVTK_BUILD_ROI_EDITING)
    add_test(NAME QtFeature.RoiWorkbenchPreferences COMMAND qt_feature_tests --background --roi-workbench-preferences)
    SetTestRuntime(QtFeature.RoiWorkbenchPreferences qt_feature_tests)
    # ROI 运算输入只读状态：树端绑定、主 ROI 标注与清空复位。
    add_test(NAME QtFeature.RoiInputSummary COMMAND qt_feature_tests --background --roi-input-summary)
    SetTestRuntime(QtFeature.RoiInputSummary qt_feature_tests)
endif()

# 记录分发生命周期压力：多写者并发 StartRecord/SetProgress/SetComplete + 并发读者。
add_test(NAME QtFeature.RecordWriterStress COMMAND qt_feature_tests --record-writer-stress)
SetTestRuntime(QtFeature.RecordWriterStress qt_feature_tests)
set_tests_properties(QtFeature.RecordWriterStress PROPERTIES LABELS "stress" TIMEOUT 600)

# 回调重入契约：onChanged 内查询/新增/StopPending 不持锁死锁，终态身份保持稳定。
add_test(NAME QtFeature.RecordWriterReentry COMMAND qt_feature_tests --record-writer-reentry)
SetTestRuntime(QtFeature.RecordWriterReentry qt_feature_tests)
set_tests_properties(QtFeature.RecordWriterReentry PROPERTIES LABELS "unit" TIMEOUT 60)

# 渐进显示增量合并：只命中同一 requestId 的成功 Surface 终态记录，不改写终态身份。
add_test(NAME QtFeature.RecordWriterSurfaceSync COMMAND qt_feature_tests --record-writer-surface-sync)
SetTestRuntime(QtFeature.RecordWriterSurfaceSync qt_feature_tests)
set_tests_properties(QtFeature.RecordWriterSurfaceSync PROPERTIES LABELS "unit" TIMEOUT 60)


if(WIN32 AND TARGET qt_feature_manual AND TARGET MVVCVTK::RoiEditing)
    if(TARGET MVVCVTK::MetrologyAlignment AND TARGET MVVCVTK::SurfaceDetermination)
        set(alignment_ui_dir "${CMAKE_CURRENT_BINARY_DIR}/alignment-ui-$<CONFIG>")
        add_test(NAME QtFeature.AlignmentUiRecipe COMMAND qt_feature_manual --background
            --layout-config "${alignment_ui_dir}/layout.ini" --test-data-root "${alignment_ui_dir}"
            --alignment-ui-probe "${alignment_ui_dir}")
        SetTestRuntime(QtFeature.AlignmentUiRecipe qt_feature_manual)
        set_tests_properties(QtFeature.AlignmentUiRecipe PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
    endif()
    if(TARGET MVVCVTK::OrthogonalCrop)
        set(crop_roi_ui_dir "${CMAKE_CURRENT_BINARY_DIR}/crop-roi-ui-$<CONFIG>")
        add_test(NAME QtFeature.CropRoiSourceSwitch COMMAND qt_feature_manual --background
            --layout-config "${crop_roi_ui_dir}/layout.ini" --test-data-root "${crop_roi_ui_dir}"
            --crop-roi-source-regression "${crop_roi_ui_dir}")
        SetTestRuntime(QtFeature.CropRoiSourceSwitch qt_feature_manual)
        set_tests_properties(QtFeature.CropRoiSourceSwitch PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
    endif()
endif()
