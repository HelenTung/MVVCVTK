# 独立编译纯值数据核心，保持测试不依赖 Host 实现或 VTK。
add_executable(mvvcvtk_data_graph_tests
    DataGraphTests.cpp
    DataLifetimeTests.cpp
    ResultRetentionTests.cpp
    MeshPagedStorageTests.cpp
    DataArrayTests.cpp
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/DataGraphStore.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Geometry/RoiVoxelSet.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Geometry/RoiEvaluator.cpp"
)
target_include_directories(
    mvvcvtk_data_graph_tests
    PRIVATE "${PROJECT_SOURCE_DIR}/MVVCVTK/include"
        "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/Support"
)
SetTargetDefaults(mvvcvtk_data_graph_tests)
set_target_properties(
    mvvcvtk_data_graph_tests
    PROPERTIES PROJECT_LABEL DataGraphTests FOLDER "MVVCVTK/test/Automation/DataGraph"
)
add_test(NAME DataGraph.All COMMAND mvvcvtk_data_graph_tests)
add_test(NAME DataGraph.Lifetime COMMAND mvvcvtk_data_graph_tests lifetime)
add_test(NAME DataGraph.ResultRetention COMMAND mvvcvtk_data_graph_tests retention)
add_test(NAME DataGraph.MeshBlocks COMMAND mvvcvtk_data_graph_tests mesh-blocks)
add_test(NAME DataGraph.ResultArrays COMMAND mvvcvtk_data_graph_tests arrays)

# 手动性能对照入口：不加入正确性回归，也不写死机器相关耗时门槛。
add_executable(mvvcvtk_mesh_storage_benchmark EXCLUDE_FROM_ALL MeshStorageBenchmark.cpp)
target_include_directories(mvvcvtk_mesh_storage_benchmark PRIVATE
    "${PROJECT_SOURCE_DIR}/MVVCVTK/include" "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/Support")
SetTargetDefaults(mvvcvtk_mesh_storage_benchmark)
set_target_properties(mvvcvtk_mesh_storage_benchmark PROPERTIES
    FOLDER "MVVCVTK/test/Automation/DataGraph")

add_executable(mvvcvtk_spatial_mesh_tests SpatialMeshTests.cpp)
target_link_libraries(mvvcvtk_spatial_mesh_tests PRIVATE MVVCVTKInternal::FeatureSupport
    VTK::CommonCore VTK::CommonDataModel)
SetTargetDefaults(mvvcvtk_spatial_mesh_tests)
target_compile_definitions(mvvcvtk_spatial_mesh_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties(mvvcvtk_spatial_mesh_tests PROPERTIES FOLDER "MVVCVTK/test/Automation/DataGraph")
add_test(NAME DataGraph.SpatialMesh COMMAND mvvcvtk_spatial_mesh_tests)
SetTestRuntime(DataGraph.SpatialMesh mvvcvtk_spatial_mesh_tests)

add_executable(mvvcvtk_spatial_mesh_view_tests SpatialMeshViewTests.cpp)
target_link_libraries(mvvcvtk_spatial_mesh_view_tests PRIVATE MVVCVTKInternal::FeatureSupport ${MVVCVTK_VTK_TARGETS})
target_compile_definitions(mvvcvtk_spatial_mesh_view_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
SetTargetDefaults(mvvcvtk_spatial_mesh_view_tests)
set_target_properties(mvvcvtk_spatial_mesh_view_tests PROPERTIES FOLDER "MVVCVTK/test/Automation/DataGraph")
vtk_module_autoinit(TARGETS mvvcvtk_spatial_mesh_view_tests MODULES ${MVVCVTK_VTK_TARGETS})
add_test(NAME DataGraph.SpatialMeshView COMMAND mvvcvtk_spatial_mesh_view_tests)
SetTestRuntime(DataGraph.SpatialMeshView mvvcvtk_spatial_mesh_view_tests)
add_test(NAME DataGraph.SpatialMeshPendingReentry COMMAND mvvcvtk_spatial_mesh_view_tests pending-reentry)
SetTestRuntime(DataGraph.SpatialMeshPendingReentry mvvcvtk_spatial_mesh_view_tests)
# 同步重入应立即返回；沿用生命周期测试的安全超时捕获自锁。
set_tests_properties(DataGraph.SpatialMeshPendingReentry PROPERTIES TIMEOUT 120)

add_executable(mvvcvtk_vtk_data_bridge_tests
    VtkDataBridgeTests.cpp
)
target_include_directories(
    mvvcvtk_vtk_data_bridge_tests
    PRIVATE "${PROJECT_SOURCE_DIR}/MVVCVTK/include"
)
target_link_libraries(
    mvvcvtk_vtk_data_bridge_tests
    PRIVATE MVVCVTK::Host MVVCVTKInternal::FeatureSupport
)
SetTargetDefaults(mvvcvtk_vtk_data_bridge_tests)
set_target_properties(
    mvvcvtk_vtk_data_bridge_tests
    PROPERTIES PROJECT_LABEL VtkDataBridgeTests FOLDER "MVVCVTK/test/Automation/DataGraph"
)
add_test(NAME DataGraph.VtkBridge COMMAND mvvcvtk_vtk_data_bridge_tests)
SetTestRuntime(DataGraph.VtkBridge mvvcvtk_vtk_data_bridge_tests)

add_executable(mvvcvtk_roi_tests
    RoiTests.cpp
    RoiReadExecutionTests.cpp
    RoiMaskArchiveTests.cpp
    RoiArchiveTestReader.h
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/RoiService.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/RoiOperations.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/RoiArchive.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/DataGraphStore.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Geometry/RoiVoxelSet.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Geometry/RoiEvaluator.cpp"
)
target_include_directories(mvvcvtk_roi_tests PRIVATE "${PROJECT_SOURCE_DIR}/MVVCVTK/include"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data")
SetTargetDefaults(mvvcvtk_roi_tests)
set_target_properties(mvvcvtk_roi_tests PROPERTIES
    PROJECT_LABEL RoiTests FOLDER "MVVCVTK/test/Automation/DataGraph")
add_test(NAME DataGraph.Roi COMMAND mvvcvtk_roi_tests)
add_test(NAME DataGraph.RoiMaskArchive COMMAND mvvcvtk_roi_tests mask-archive)

add_executable(mvvcvtk_roi_operation_tests RoiOperationsTests.cpp RoiTransformTests.cpp
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/RoiService.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/RoiOperations.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/RoiArchive.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data/DataGraphStore.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Geometry/RoiVoxelSet.cpp"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Geometry/RoiEvaluator.cpp")
target_include_directories(mvvcvtk_roi_operation_tests PRIVATE "${PROJECT_SOURCE_DIR}/MVVCVTK/include"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/src/Data")
target_compile_definitions(mvvcvtk_roi_operation_tests PRIVATE MVVCVTK_ROI_DIAGNOSTICS=1)
SetTargetDefaults(mvvcvtk_roi_operation_tests)
set_target_properties(mvvcvtk_roi_operation_tests PROPERTIES PROJECT_LABEL RoiOperationTests FOLDER "MVVCVTK/test/Automation/DataGraph")
add_test(NAME DataGraph.RoiOperations COMMAND mvvcvtk_roi_operation_tests)
add_test(NAME DataGraph.RoiTransform COMMAND mvvcvtk_roi_operation_tests transform)
add_test(NAME DataGraph.RoiProcessingRegression COMMAND mvvcvtk_roi_operation_tests processing)
add_test(NAME DataGraph.RoiCompressed COMMAND mvvcvtk_roi_operation_tests compressed)
add_test(NAME DataGraph.RoiIslands COMMAND mvvcvtk_roi_operation_tests islands)
add_test(NAME DataGraph.RoiIndexEndpoints COMMAND mvvcvtk_roi_operation_tests endpoints)
add_test(NAME DataGraph.RoiComponentSuccessors COMMAND mvvcvtk_roi_operation_tests successors)
add_test(NAME DataGraph.RoiFinalClipping COMMAND mvvcvtk_roi_operation_tests clipping)
add_test(NAME DataGraph.RoiIntegerRanges COMMAND mvvcvtk_roi_operation_tests integer-range)
add_test(NAME DataGraph.RoiVgGrowth COMMAND mvvcvtk_roi_operation_tests vg-growth)
add_test(NAME DataGraph.RoiVgShapes COMMAND mvvcvtk_roi_operation_tests vg-shapes)
add_test(NAME DataGraph.RoiVgAdaptive COMMAND mvvcvtk_roi_operation_tests vg-adaptive)
add_test(NAME DataGraph.RoiVgBoundary COMMAND mvvcvtk_roi_operation_tests vg-boundary)

add_test(NAME DataGraph.RoiVgPresentation COMMAND mvvcvtk_roi_operation_tests vg-presentation)
SetTestRuntime(DataGraph.RoiVgPresentation mvvcvtk_roi_operation_tests)

add_test(NAME DataGraph.RoiVgAdaptiveScale COMMAND mvvcvtk_roi_operation_tests vg-adaptive-scale)
SetTestRuntime(DataGraph.RoiVgAdaptiveScale mvvcvtk_roi_operation_tests)
add_test(NAME DataGraph.RoiParallelWait COMMAND mvvcvtk_roi_operation_tests r16-parallel)
SetTestRuntime(DataGraph.RoiParallelWait mvvcvtk_roi_operation_tests)
add_test(NAME DataGraph.RoiRefinementAxisX COMMAND mvvcvtk_roi_operation_tests refine-axis x)
add_test(NAME DataGraph.RoiRefinementAxisY COMMAND mvvcvtk_roi_operation_tests refine-axis y)
add_test(NAME DataGraph.RoiRefinementAxisZ COMMAND mvvcvtk_roi_operation_tests refine-axis z)
SetTestRuntime(DataGraph.RoiRefinementAxisX mvvcvtk_roi_operation_tests)
SetTestRuntime(DataGraph.RoiRefinementAxisY mvvcvtk_roi_operation_tests)
SetTestRuntime(DataGraph.RoiRefinementAxisZ mvvcvtk_roi_operation_tests)

