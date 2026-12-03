add_library(qt_feature_test_support STATIC
    App/TestWindow.cpp App/TestSession.cpp App/DatasetSessionManager.cpp App/SessionRuntime.cpp App/SessionRuntime.h App/QtHostPump.cpp App/FeatureSetup.cpp App/TestWorkflow.cpp
    App/TopBarLayout.cpp App/TopBarLayout.h App/CropNodeActionFlow.cpp App/CropNodeActionFlow.h
    App/VolumeLayerSync.cpp App/VolumeLayerSync.h Support/AlignedMenuStyle.cpp Support/AlignedMenuStyle.h
    App/SyncProbe.cpp
    App/AlgorithmBusyDialog.cpp App/AlgorithmBusyProbe.cpp
    App/PartBatchEvidence.cpp
    App/RenderBench.cpp App/RenderBench.h App/SurfaceBench.cpp App/SurfaceBench.h App/UiStallSampler.cpp App/UiStallSampler.h
    App/PrototypePages.cpp Support/PrototypePage.cpp Support/HostFieldSync.cpp Support/PrototypeLayout.cpp Support/ThemeTokens.cpp
    App/Pages/PageSpecBuilder.cpp App/Pages/ImportPageSpec.cpp App/Pages/RoiPageSpec.cpp
    App/Pages/AnalysisPageSpecs.cpp App/Pages/ObjectPageSpecs.cpp
    App/Pages/DisplayPageSpec.cpp App/Pages/ResultsPageSpec.cpp App/Pages/CropPageSpec.cpp
    App/Pages/PosePageSpec.cpp App/Pages/ArtifactPageSpec.cpp
    App/ImportDialog.cpp App/ImportDialog.h App/VgmaxWorkbenchExtensions.cpp App/VgmaxWorkbenchExtensions.h
    App/SceneDevicePages.cpp App/SceneDevicePages.h App/RoiToolsDialog.cpp App/RoiToolsDialog.h
    App/SceneCameraDialog.cpp App/SceneCameraDialog.h
    App/SceneLightingDialog.cpp App/SceneLightingDialog.h
    Support/SceneDeviceModel.cpp Support/SceneDeviceModel.h
    Support/ArtifactCorrectionDialog.cpp Support/ArtifactCorrectionDialog.h
    Support/ModelPoseDialog.cpp Support/ModelPoseDialog.h
    Support/VgmaxDialog.cpp Support/VgmaxDialog.h Support/VgmaxColorPicker.cpp Support/VgmaxColorPicker.h
    Support/VgmaxBandPreview.cpp Support/VgmaxBandPreview.h Support/VgmaxUiCompat.cpp Support/VgmaxUiCompat.h
    Support/VgmaxProgressBar.cpp Support/VgmaxProgressBar.h
    Support/CameraLightController.cpp Support/CameraLightController.h
    Support/VgmaxColorSystem.cpp Support/VgmaxColorSystem.h
    Support/VgmaxColorScaleDialog.cpp Support/VgmaxColorScaleDialog.h
    Support/VgmaxAppearanceDialog.cpp Support/VgmaxAppearanceDialog.h
    Support/RenderWindowRebindProbe.cpp Support/RenderWindowRebindProbe.h
    Support/WorkbenchPresentation.cpp Support/WorkbenchPresentation.h
    Support/TransferEditor.cpp Support/TransferEditor.h
    "${PROJECT_SOURCE_DIR}/test/Host/FeatureInput.cpp"
    Modules/ModulePanel.cpp Modules/ModuleBusiness.cpp Modules/DataTest.cpp Modules/ViewTest.cpp
    Support/BusinessStep.cpp Support/ObjectBrowser.cpp
    Support/QtOwnerTaskQueue.h
    Support/ColorLegendEditor.cpp Support/ColorLegendEditor.h
    Support/BusinessStatistics.cpp Support/StatisticsRead.cpp Support/RoiSelection.cpp
    Support/CropRoiBridge.cpp Support/CropRoiBridge.h
    Support/ReportDocument.cpp Support/ReportDocument.h Support/ReportComparison.cpp Support/ReportComparison.h
    Support/ReportStorage.cpp Support/ReportStorage.h
    Support/BusinessReport.cpp Support/BusinessReport.h
    Support/JsonInput.cpp Support/ReferenceDataSource.cpp Support/ResultRetention.cpp Support/TestRecordWriter.cpp Support/ProcessMeasurements.cpp Support/TestResources.cpp Support/UiText.cpp Support/WorkbenchStyle.cpp Support/ActionPolicy.cpp Support/SceneNodes.cpp Support/CatalogNodes.cpp Support/SceneGraph.cpp Support/PathInput.cpp Support/ParameterEditor.cpp Support/ResultReport.cpp)
target_include_directories(qt_feature_test_support PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>")
target_include_directories(qt_feature_test_support PRIVATE "${PROJECT_SOURCE_DIR}/MVVCVTK/src")
target_link_libraries(qt_feature_test_support PUBLIC MVVCVTK::Host MVVCVTK::FeatureSPI
    Qt5::Core Qt5::Gui Qt5::Widgets Qt5::OpenGL VTK::GUISupportQt ${MVVCVTK_VTK_TARGETS})
target_link_libraries(qt_feature_test_support PRIVATE mvvcvtk_host_test_internal MVVCVTKInternal::FeatureSupport)
# C2-3a 后 TestWindow.cpp 的对象节数超过 MSVC 默认 /bigobj 上限；该支持库必须显式开启。
if(MSVC)
    target_compile_options(qt_feature_test_support PRIVATE /bigobj)
endif()
# TestWindow 的 ROI 视图工具矩阵用 QTest 注入真实鼠标事件；支持库把 Test 模块
# 传给所有最终可执行目标，避免 Automation 目标缺 QTest 符号。
if(NOT TARGET Qt5::Test)
    find_package(Qt5 5.14.2 EXACT CONFIG QUIET COMPONENTS Test)
endif()
if(TARGET Qt5::Test)
    target_link_libraries(qt_feature_test_support PUBLIC Qt5::Test)
endif()
if(WIN32)
    # UI 卡顿看门狗用 StackWalk64 采集调用栈。
    target_link_libraries(qt_feature_test_support PRIVATE dbghelp gdi32)
endif()
foreach(spec IN ITEMS "CROP;OrthogonalCrop;Crop" "GAP;GapAnalysis;Gap" "PART;PartSegmentation;Part"
    "SURFACE;SurfaceDetermination;Surface" "ARTIFACT;ArtifactReduction;Artifact" "ROTATION;ModelRotation;Rotation"
    "ALIGNMENT;MetrologyAlignment;Alignment" "WALL;WallThickness;Wall" "ROI;RoiEditing;Roi")
    list(GET spec 0 key)
    list(GET spec 1 feature)
    list(GET spec 2 module)
    if(TARGET MVVCVTK::${feature})
        target_link_libraries(qt_feature_test_support PUBLIC MVVCVTK::${feature})
        target_compile_definitions(qt_feature_test_support PUBLIC MANUAL_${key})
        target_sources(qt_feature_test_support PRIVATE Modules/${module}Test.cpp)
        if(key STREQUAL "CROP")
            target_include_directories(qt_feature_test_support PRIVATE
                "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include")
        elseif(key STREQUAL "GAP")
            target_include_directories(qt_feature_test_support PRIVATE
                "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/src/Host")
        elseif(key STREQUAL "PART")
            target_sources(qt_feature_test_support PRIVATE Modules/PartInput.cpp Modules/PartEditTest.cpp)
        elseif(key STREQUAL "ALIGNMENT")
            target_sources(qt_feature_test_support PRIVATE Modules/AlignmentInput.cpp Modules/AlignmentInspection.cpp
                Support/InspectionReport.cpp Support/InspectionReport.h
                Support/AlignmentReportParameters.cpp Support/AlignmentReportParameters.h)
        elseif(key STREQUAL "WALL")
            target_sources(qt_feature_test_support PRIVATE Support/WallParameters.cpp Support/WallParameters.h)
        elseif(key STREQUAL "SURFACE")
            target_sources(qt_feature_test_support PRIVATE Support/SurfaceRead.cpp Support/SurfaceRead.h
                Support/SurfaceProperties.cpp Support/SurfaceProperties.h)
        endif()
    endif()
endforeach()
if(TARGET MVVCVTK::RoiEditing)
    target_link_libraries(qt_feature_test_support PUBLIC MVVCVTK::RoiEditing)
    target_compile_definitions(qt_feature_test_support PUBLIC MANUAL_ROI)
    # TestWindow.cpp 直接包含 src/Interaction/RoiHandleStyle.h，后者依赖
    # include/Interaction/RoiEditingTheme.h；该公开头不在 roi_editing 的导出接口中。
    target_include_directories(qt_feature_test_support PRIVATE
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/RoiEditing/include")
endif()
execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE manual_head OUTPUT_STRIP_TRAILING_WHITESPACE)
# 工作树的 HEAD 通常只保存符号引用；提交更新分支 ref 时也必须重新生成版本标识。
execute_process(COMMAND git symbolic-ref -q HEAD WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE manual_head_ref OUTPUT_STRIP_TRAILING_WHITESPACE)
foreach(manual_git_ref IN ITEMS HEAD "${manual_head_ref}" packed-refs)
    if(manual_git_ref STREQUAL "")
        continue()
    endif()
    execute_process(COMMAND git rev-parse --git-path "${manual_git_ref}"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE manual_git_path
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    cmake_path(ABSOLUTE_PATH manual_git_path BASE_DIRECTORY "${PROJECT_SOURCE_DIR}" NORMALIZE)
    # A packed ref can acquire a loose file on the next commit. Monitor
    # creation/removal through the generator's regular glob verification.
    file(GLOB manual_git_files CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE "${manual_git_path}")
    if(manual_git_files)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manual_git_path}")
    endif()
endforeach()
file(GLOB_RECURSE manual_inputs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../Automation/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/../Automation/*.cpp")
list(APPEND manual_inputs
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/DataGraphStore.cpp"
    "${PROJECT_SOURCE_DIR}/test/Host/FeatureInput.h"
    "${PROJECT_SOURCE_DIR}/test/Host/FeatureInput.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/src/Interaction/CropBridge.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/src/Render/CropShaderController.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/src/Host/CropHostFeature.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Host/CropHostFeature.h"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/OrthogonalCropTypes.h"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/ArtifactReduction/src/ArtifactReductionHostFeature.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/ArtifactReduction/include/Host/ArtifactReductionHostFeature.h"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/RoiEditing/src/RoiEditingHostFeature.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/RoiEditing/include/Host/RoiEditingHostFeature.h"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/MetrologyAlignment/src/MetrologyAlignmentHostFeature.cpp")
list(APPEND manual_inputs
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/SurfaceDetermination/include/SurfaceRecipe.h"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/SurfaceDetermination/src/SurfaceDeterminationAlgorithm.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${manual_inputs})
set(manual_fingerprints "")
foreach(input IN LISTS manual_inputs)
    file(SHA256 "${input}" input_hash)
    file(RELATIVE_PATH input_name "${PROJECT_SOURCE_DIR}" "${input}")
    string(APPEND manual_fingerprints "${input_name}:${input_hash}\n")
endforeach()
string(SHA256 manual_source_fingerprint "${manual_fingerprints}")
# 版本/指纹宏只在 TestRecordWriter.cpp 中消费；改为源文件级编译定义，
# 避免 HEAD 或输入指纹变化改变整库编译命令、迫使无关源重编。
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/Support/TestRecordWriter.cpp"
    TARGET_DIRECTORY qt_feature_test_support
    PROPERTIES COMPILE_DEFINITIONS
        "MANUAL_CODE_HEAD=\"${manual_head}\";MANUAL_BUILD_CONFIG=\"$<CONFIG>\";MANUAL_SOURCE_FINGERPRINT=\"${manual_source_fingerprint}\"")
SetQtTargetDefaults(qt_feature_test_support)
set_target_properties(qt_feature_test_support PROPERTIES
    PROJECT_LABEL QtFeatureTestSupport FOLDER "MVVCVTK/test/Support")
vtk_module_autoinit(TARGETS qt_feature_test_support MODULES ${MVVCVTK_QT_VTK_TARGETS})

if(MVVCVTK_BUILD_QT_MANUAL)
    add_executable(qt_feature_manual main.cpp)
    target_link_libraries(qt_feature_manual PRIVATE qt_feature_test_support)
    if(WIN32)
        # 稳定性长跑的崩溃捕获用 MiniDumpWriteDump。
        target_link_libraries(qt_feature_manual PRIVATE dbghelp gdi32)
    endif()
    # 真实交互证据：Esc 用 QtTest 键盘事件送到弹层；鼠标用 Win32 SendInput。
    if(NOT TARGET Qt5::Test)
        find_package(Qt5 5.14.2 EXACT CONFIG QUIET COMPONENTS Test)
    endif()
    if(TARGET Qt5::Test)
        target_link_libraries(qt_feature_manual PRIVATE Qt5::Test)
    endif()
    SetQtTargetDefaults(qt_feature_manual)
    set_target_properties(qt_feature_manual PROPERTIES OUTPUT_NAME QtFeatureManual
        PROJECT_LABEL QtFeatureManual FOLDER "MVVCVTK/test/Manual")
    list(JOIN MVVCVTK_RUNTIME_DIRS ";" manual_runtime_path)
    set_property(TARGET qt_feature_manual PROPERTY VS_DEBUGGER_ENVIRONMENT
        "PATH=${manual_runtime_path};%PATH%\nQT_PLUGIN_PATH=${MVVCVTK_QT_PLUGIN_DIR}")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/RunQtFeatureManual-$<CONFIG>.cmd" CONTENT
        "@echo off\nsetlocal\nset \"PATH=${manual_runtime_path};%PATH%\"\nset \"QT_PLUGIN_PATH=${MVVCVTK_QT_PLUGIN_DIR}\"\n\"$<TARGET_FILE:qt_feature_manual>\" %*\n")
    vtk_module_autoinit(TARGETS qt_feature_manual MODULES ${MVVCVTK_QT_VTK_TARGETS})
endif()
