set(MVVCVTK_HOST_METHOD_SOURCES
    QtHostExportTests.cpp
    QtHostLifecycleTests.cpp
    QtHostLabelMapTests.cpp
    QtHostLoadTests.cpp
    QtHostMethodCases.h
    QtHostMethodTests.cpp
    QtHostRenderProductTests.cpp
    QtHostViewTests.cpp
    HostConsumerContractTests.cpp
    RenderProductTestSupport.h
)
if(MVVCVTK_BUILD_ORTHOGONAL_CROP)
    list(APPEND MVVCVTK_HOST_METHOD_SOURCES QtHostCropTests.cpp QtHostCropRealTests.cpp)
endif()
if(MVVCVTK_BUILD_GAP_ANALYSIS)
    list(APPEND MVVCVTK_HOST_METHOD_SOURCES QtHostGapTests.cpp)
endif()
if(MVVCVTK_BUILD_PART_SEGMENTATION)
    list(APPEND MVVCVTK_HOST_METHOD_SOURCES QtHostPartSceneTests.cpp)
endif()

add_executable(
    mvvcvtk_host_method_tests
    ${MVVCVTK_HOST_METHOD_SOURCES}
)
unset(MVVCVTK_HOST_METHOD_SOURCES)

set_target_properties(
    mvvcvtk_host_method_tests
    PROPERTIES
        OUTPUT_NAME QtHostMethodTests
        PROJECT_LABEL QtHostMethodTests
        FOLDER "MVVCVTK/test/Automation"
)

target_include_directories(
    mvvcvtk_host_method_tests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
)
if(MVVCVTK_BUILD_ORTHOGONAL_CROP)
    target_include_directories(
        mvvcvtk_host_method_tests
        PRIVATE
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Algorithms"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Interaction"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Render"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Routing"
    )
    target_compile_definitions(
        mvvcvtk_host_method_tests
        PRIVATE MVVCVTK_HAS_ORTHOGONAL_CROP=1
    )
endif()
if(MVVCVTK_BUILD_GAP_ANALYSIS)
    target_include_directories(
        mvvcvtk_host_method_tests
        PRIVATE
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/include"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/include/Algorithms"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/include/Services"
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/src/Host"
    )
    target_compile_definitions(
        mvvcvtk_host_method_tests
        PRIVATE MVVCVTK_HAS_GAP_ANALYSIS=1
    )
endif()
if(MVVCVTK_BUILD_PART_SEGMENTATION)
    # 纯合成 Part/Gap 叠加合成回归直接构造两个 Feature 的渲染策略。
    target_include_directories(
        mvvcvtk_host_method_tests
        PRIVATE
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/PartSegmentation/include"
    )
    target_compile_definitions(
        mvvcvtk_host_method_tests
        PRIVATE MVVCVTK_HAS_PART_SEGMENTATION=1
    )
endif()

target_link_libraries(
    mvvcvtk_host_method_tests
    PRIVATE
        mvvcvtk_host_test_internal
        MVVCVTK::Host
        MVVCVTKInternal::FeatureSupport
        ${MVVCVTK_VTK_TARGETS}
)
if(MVVCVTK_BUILD_ORTHOGONAL_CROP)
    target_link_libraries(
        mvvcvtk_host_method_tests
        PRIVATE MVVCVTK::OrthogonalCrop
    )
endif()
if(MVVCVTK_BUILD_GAP_ANALYSIS)
    target_link_libraries(
        mvvcvtk_host_method_tests
        PRIVATE MVVCVTK::GapAnalysis
    )
endif()
if(MVVCVTK_BUILD_PART_SEGMENTATION)
    target_link_libraries(
        mvvcvtk_host_method_tests
        PRIVATE MVVCVTK::PartSegmentation
    )
endif()

if(MVVCVTK_BUILD_SURFACE_DETERMINATION)
    target_compile_definitions(mvvcvtk_host_method_tests PRIVATE MVVCVTK_HAS_SURFACE_DETERMINATION=1)
    target_link_libraries(mvvcvtk_host_method_tests PRIVATE MVVCVTK::SurfaceDetermination)
endif()

SetQtTargetDefaults(mvvcvtk_host_method_tests)
vtk_module_autoinit(
    TARGETS mvvcvtk_host_method_tests
    MODULES ${MVVCVTK_VTK_TARGETS}
)

add_test(
    NAME QtHost.Methods
    COMMAND mvvcvtk_host_method_tests
)
SetTestRuntime(QtHost.Methods mvvcvtk_host_method_tests)
add_test(NAME QtHost.VtkObjectErrorGate COMMAND "${CMAKE_COMMAND}"
    "-DprobeExecutable=$<TARGET_FILE:mvvcvtk_host_method_tests>"
    "-DprobeArgument=--vtk-object-error-probe"
    "-DprobeCounts=VTK_ERROR_COUNT=2 VTK_WARNING_COUNT=0"
    "-DprobePayloads=Object error probe payload;Expected wrapped error with unexpected suffix"
    -P "${PROJECT_SOURCE_DIR}/test/VerifyVtkDiagnostics.cmake")
SetTestRuntime(QtHost.VtkObjectErrorGate mvvcvtk_host_method_tests)
if(WIN32)
    foreach(mode IN ITEMS default custom)
        add_test(NAME QtHost.VtkWin32Output.${mode} COMMAND "${CMAKE_COMMAND}"
            "-DprobeExecutable=$<TARGET_FILE:mvvcvtk_host_method_tests>"
            "-DprobeMode=${mode}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/VerifyWin32OutputWindow.cmake")
        SetTestRuntime(QtHost.VtkWin32Output.${mode} mvvcvtk_host_method_tests)
    endforeach()
endif()
add_test(NAME Host.HistogramExport COMMAND mvvcvtk_host_method_tests --case histogram-export)
SetTestRuntime(Host.HistogramExport mvvcvtk_host_method_tests)
add_test(NAME Host.ConsumerContract COMMAND mvvcvtk_host_method_tests --case consumer-contract)
SetTestRuntime(Host.ConsumerContract mvvcvtk_host_method_tests)
add_test(NAME Host.LabelMap COMMAND mvvcvtk_host_method_tests --case label-map)
SetTestRuntime(Host.LabelMap mvvcvtk_host_method_tests)
set(MVVCVTK_HOST_CONSUMER_REAL_MANIFEST "" CACHE FILEPATH "Real CT ROI manifest for Host consumer contract regression")
if(MVVCVTK_HOST_CONSUMER_REAL_MANIFEST)
    if(NOT EXISTS "${MVVCVTK_HOST_CONSUMER_REAL_MANIFEST}")
        message(FATAL_ERROR "Host consumer real-data manifest is missing")
    endif()
    add_test(NAME Host.ConsumerRealContract COMMAND mvvcvtk_host_method_tests --case consumer-contract)
    SetTestRuntime(Host.ConsumerRealContract mvvcvtk_host_method_tests)
    set_property(TEST Host.ConsumerRealContract APPEND PROPERTY ENVIRONMENT
        "MVVCVTK_HOST_CONSUMER_REAL_MANIFEST=${MVVCVTK_HOST_CONSUMER_REAL_MANIFEST}")
endif()
target_link_libraries(mvvcvtk_host_method_tests PRIVATE Qt5::Core)
if(MVVCVTK_BUILD_ORTHOGONAL_CROP)
    add_test(NAME OrthogonalCrop.Lifecycle COMMAND mvvcvtk_host_method_tests --case crop-lifecycle)
    SetTestRuntime(OrthogonalCrop.Lifecycle mvvcvtk_host_method_tests)
    add_test(NAME OrthogonalCrop.Archive COMMAND mvvcvtk_host_method_tests --case crop-archive)
    SetTestRuntime(OrthogonalCrop.Archive mvvcvtk_host_method_tests)
    add_test(NAME OrthogonalCrop.TreeUx COMMAND mvvcvtk_host_method_tests --case crop-tree-ux)
    SetTestRuntime(OrthogonalCrop.TreeUx mvvcvtk_host_method_tests)
endif()

add_executable(
    mvvcvtk_qt_host_smoke
    QtHostSmoke.cpp
)

set_target_properties(
    mvvcvtk_qt_host_smoke
    PROPERTIES
        OUTPUT_NAME QtHostSmoke
        PROJECT_LABEL QtHostSmokeTests
        FOLDER "MVVCVTK/test/Automation"
)

target_link_libraries(
    mvvcvtk_qt_host_smoke
    PRIVATE
        mvvcvtk_host_test_internal
        MVVCVTK::Host
        MVVCVTK::FeatureSPI
        Qt5::Core
        Qt5::Gui
        Qt5::Widgets
        Qt5::OpenGL
        VTK::GUISupportQt
        ${MVVCVTK_VTK_TARGETS}
)

SetQtTargetDefaults(mvvcvtk_qt_host_smoke)
vtk_module_autoinit(
    TARGETS mvvcvtk_qt_host_smoke
    MODULES ${MVVCVTK_QT_VTK_TARGETS}
)

add_test(
    NAME QtHost.Smoke
    COMMAND mvvcvtk_qt_host_smoke
)
SetTestRuntime(QtHost.Smoke mvvcvtk_qt_host_smoke)

add_executable(mvvcvtk_qt_host_scheduling_tests QtHostSchedulingTests.cpp)
target_link_libraries(mvvcvtk_qt_host_scheduling_tests PRIVATE
    mvvcvtk_host_test_internal MVVCVTK::Host MVVCVTK::FeatureSPI
    Qt5::Core Qt5::Gui Qt5::Widgets Qt5::OpenGL
    VTK::GUISupportQt ${MVVCVTK_VTK_TARGETS})
SetQtTargetDefaults(mvvcvtk_qt_host_scheduling_tests)
set_target_properties(mvvcvtk_qt_host_scheduling_tests PROPERTIES PROJECT_LABEL QtHostSchedulingTests
    FOLDER "MVVCVTK/test/Automation")
vtk_module_autoinit(TARGETS mvvcvtk_qt_host_scheduling_tests
    MODULES ${MVVCVTK_QT_VTK_TARGETS})
add_test(NAME QtHost.Scheduling COMMAND mvvcvtk_qt_host_scheduling_tests)
SetTestRuntime(QtHost.Scheduling mvvcvtk_qt_host_scheduling_tests)
foreach(feature_spec IN ITEMS "GAP;GapAnalysis" "CROP;OrthogonalCrop" "PART;PartSegmentation" "SURFACE;SurfaceDetermination")
    list(GET feature_spec 0 test_key)
    list(GET feature_spec 1 feature_target)
    if(TARGET MVVCVTK::${feature_target})
        target_link_libraries(mvvcvtk_qt_host_scheduling_tests PRIVATE MVVCVTK::${feature_target})
        target_compile_definitions(mvvcvtk_qt_host_scheduling_tests PRIVATE MVVCVTK_TEST_${test_key})
    endif()
endforeach()
if(TARGET MVVCVTK::OrthogonalCrop)
    # 仓内工作台 seam：CropPreviewInternal.h 不进入 SDK 公开闭包。
    target_include_directories(mvvcvtk_qt_host_scheduling_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include")
endif()

if(MVVCVTK_BUILD_GAP_ANALYSIS)
    target_link_libraries(mvvcvtk_qt_host_scheduling_tests PRIVATE MVVCVTKInternal::FeatureSupport)
    add_executable(
        mvvcvtk_qt_gap_smoke
        QtHostGapSmoke.cpp
    )

    set_target_properties(
        mvvcvtk_qt_gap_smoke
        PROPERTIES
            OUTPUT_NAME QtHostGapSmoke
            PROJECT_LABEL QtGapSmokeTests
            FOLDER "MVVCVTK/test/Automation"
    )

    target_include_directories(mvvcvtk_qt_gap_smoke PRIVATE
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/src/Host")
    target_link_libraries(
        mvvcvtk_qt_gap_smoke
        PRIVATE
            mvvcvtk_host_test_internal
            MVVCVTK::Host
            MVVCVTK::GapAnalysis
            Qt5::Core
            Qt5::Gui
            Qt5::Widgets
            Qt5::OpenGL
            VTK::GUISupportQt
            ${MVVCVTK_VTK_TARGETS}
    )

    SetQtTargetDefaults(mvvcvtk_qt_gap_smoke)
    vtk_module_autoinit(
        TARGETS mvvcvtk_qt_gap_smoke
        MODULES ${MVVCVTK_QT_VTK_TARGETS}
    )

    add_test(
        NAME QtHost.GapSmoke
        COMMAND mvvcvtk_qt_gap_smoke
    )
    SetTestRuntime(QtHost.GapSmoke mvvcvtk_qt_gap_smoke)
    set_tests_properties(QtHost.GapSmoke PROPERTIES TIMEOUT 45)

    if(TARGET qt_feature_test_support)
        # 孔隙页受控回归：ROI 契约、动态滚动、异步峰估状态机与取消终态记录映射。
        add_executable(mvvcvtk_qt_gap_ui_tests QtHostGapUiTests.cpp)
        set_target_properties(
            mvvcvtk_qt_gap_ui_tests
            PROPERTIES
                OUTPUT_NAME QtHostGapUiTests
                PROJECT_LABEL QtGapUiTests
                FOLDER "MVVCVTK/test/Automation"
        )
        target_include_directories(mvvcvtk_qt_gap_ui_tests PRIVATE
            "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/src/Host")
        target_link_libraries(
            mvvcvtk_qt_gap_ui_tests
            PRIVATE
                qt_feature_test_support
                mvvcvtk_host_test_internal
                MVVCVTK::Host
                MVVCVTK::GapAnalysis
                Qt5::Core
                Qt5::Gui
                Qt5::Widgets
                Qt5::OpenGL
                VTK::GUISupportQt
                ${MVVCVTK_VTK_TARGETS}
        )
        SetQtTargetDefaults(mvvcvtk_qt_gap_ui_tests)
        vtk_module_autoinit(TARGETS mvvcvtk_qt_gap_ui_tests MODULES ${MVVCVTK_QT_VTK_TARGETS})
        add_test(NAME QtHost.GapUi COMMAND mvvcvtk_qt_gap_ui_tests)
        SetTestRuntime(QtHost.GapUi mvvcvtk_qt_gap_ui_tests)
        set_tests_properties(QtHost.GapUi PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
    endif()
endif()

add_executable(
    mvvcvtk_qt_session_smoke
    QtHostSessionSmoke.cpp
)

set_target_properties(
    mvvcvtk_qt_session_smoke
    PROPERTIES
        OUTPUT_NAME QtHostSessionSmoke
        PROJECT_LABEL QtSessionSmokeTests
        FOLDER "MVVCVTK/test/Automation"
)

target_link_libraries(
    mvvcvtk_qt_session_smoke
    PRIVATE
        mvvcvtk_host_test_internal
        MVVCVTK::Host
        MVVCVTKInternal::FeatureSupport
        Qt5::Core
        Qt5::Gui
        Qt5::Widgets
        Qt5::OpenGL
        VTK::GUISupportQt
        ${MVVCVTK_VTK_TARGETS}
)

SetQtTargetDefaults(mvvcvtk_qt_session_smoke)
vtk_module_autoinit(
    TARGETS mvvcvtk_qt_session_smoke
    MODULES ${MVVCVTK_QT_VTK_TARGETS}
)

add_test(
    NAME QtHost.SessionSmoke
    COMMAND mvvcvtk_qt_session_smoke
)
SetTestRuntime(QtHost.SessionSmoke mvvcvtk_qt_session_smoke)

add_subdirectory(Automation)

if(TARGET MVVCVTK::GapAnalysis AND TARGET MVVCVTK::SurfaceDetermination AND TARGET MVVCVTK::OrthogonalCrop)
    add_executable(feature_render_parity_tests FeatureRenderParityTests.cpp)
    target_include_directories(feature_render_parity_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/GapAnalysis/include"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/SurfaceDetermination/src"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include")
    target_link_libraries(feature_render_parity_tests PRIVATE MVVCVTK::Host MVVCVTK::SurfaceDetermination MVVCVTK::OrthogonalCrop
        MVVCVTKInternal::FeatureSupport ${MVVCVTK_VTK_TARGETS})
    SetTargetDefaults(feature_render_parity_tests)
    set_target_properties(feature_render_parity_tests PROPERTIES
        PROJECT_LABEL FeatureRenderParityTests
        FOLDER "MVVCVTK/test/Automation")
    vtk_module_autoinit(TARGETS feature_render_parity_tests MODULES ${MVVCVTK_VTK_TARGETS})
    add_test(NAME Feature.RenderParity COMMAND feature_render_parity_tests)
    SetTestRuntime(Feature.RenderParity feature_render_parity_tests)
    set_tests_properties(Feature.RenderParity PROPERTIES TIMEOUT 90)
endif()
