add_executable(
    mvvcvtk_crop_tests
    AppTaskServiceTests.cpp
    CropAlgorithmTests.cpp
    # 整卷裁切确认段基准（bench 套件，不注册为常规 CTest 用例）。
    CropAlgorithmBenchmark.cpp
    CropHistoryTests.cpp
    CropHistoryQueueTests.cpp
    CropGeometryTests.cpp
    CropMeshTests.cpp
    CropCurveWidgetTests.cpp
    CropSphereVisualTests.cpp
    CropCylinderVisualTests.cpp
    CropBridgeTests.cpp
    CropBridgeTests.h
    CropShaderPreviewTests.cpp
    PlanarCropTests.cpp
    PlanarTestSuites.h
)

set_target_properties(
    mvvcvtk_crop_tests
    PROPERTIES
        OUTPUT_NAME PlanarCropTests
        PROJECT_LABEL OrthogonalCropTests
        FOLDER "MVVCVTK/test/Automation"
)

target_include_directories(
    mvvcvtk_crop_tests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Algorithms"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Interaction"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Render"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/features/OrthogonalCrop/include/Routing"
)

target_link_libraries(
    mvvcvtk_crop_tests
    PRIVATE
        mvvcvtk_host_test_internal
        MVVCVTK::Host
        MVVCVTK::OrthogonalCrop
        MVVCVTKInternal::FeatureSupport
        ${MVVCVTK_VTK_TARGETS}
)

SetTargetDefaults(mvvcvtk_crop_tests)
vtk_module_autoinit(
    TARGETS mvvcvtk_crop_tests
    MODULES ${MVVCVTK_VTK_TARGETS}
)

add_test(
    NAME OrthogonalCrop.All
    COMMAND mvvcvtk_crop_tests all
)
SetTestRuntime(OrthogonalCrop.All mvvcvtk_crop_tests)

add_test(NAME OrthogonalCrop.History COMMAND mvvcvtk_crop_tests history)
SetTestRuntime(OrthogonalCrop.History mvvcvtk_crop_tests)
add_test(NAME OrthogonalCrop.Geometry COMMAND mvvcvtk_crop_tests geometry)
SetTestRuntime(OrthogonalCrop.Geometry mvvcvtk_crop_tests)

add_test(NAME OrthogonalCrop.Bridge COMMAND mvvcvtk_crop_tests bridge)
SetTestRuntime(OrthogonalCrop.Bridge mvvcvtk_crop_tests)

add_test(NAME OrthogonalCrop.Mesh COMMAND mvvcvtk_crop_tests mesh)
SetTestRuntime(OrthogonalCrop.Mesh mvvcvtk_crop_tests)

if(MSVC)
    set_source_files_properties(CropMeshTests.cpp PROPERTIES COMPILE_OPTIONS "/fp:strict")
endif()

add_test(NAME OrthogonalCrop.Widgets COMMAND mvvcvtk_crop_tests widgets)
SetTestRuntime(OrthogonalCrop.Widgets mvvcvtk_crop_tests)

add_test(NAME OrthogonalCrop.SphereVisual COMMAND mvvcvtk_crop_tests sphere-visual)
SetTestRuntime(OrthogonalCrop.SphereVisual mvvcvtk_crop_tests)

add_test(NAME OrthogonalCrop.CylinderVisual COMMAND mvvcvtk_crop_tests cylinder-visual)
SetTestRuntime(OrthogonalCrop.CylinderVisual mvvcvtk_crop_tests)
add_test(NAME OrthogonalCrop.ShaderPreview COMMAND mvvcvtk_crop_tests shader)
SetTestRuntime(OrthogonalCrop.ShaderPreview mvvcvtk_crop_tests)
