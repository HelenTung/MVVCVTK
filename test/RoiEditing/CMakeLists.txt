add_executable(mvvcvtk_roi_editing_tests RoiEditingTests.cpp RoiControlPointWidgetTests.cpp)
target_include_directories(mvvcvtk_roi_editing_tests PRIVATE "${PROJECT_SOURCE_DIR}/test"
    "${PROJECT_SOURCE_DIR}/MVVCVTK/features/RoiEditing/include")
target_link_libraries(mvvcvtk_roi_editing_tests PRIVATE mvvcvtk_host_test_internal MVVCVTK::Host MVVCVTK::RoiEditing ${MVVCVTK_VTK_TARGETS})
# Debug 下该测试单文件模板/调试信息节数超过 MSVC 默认对象文件限制。
if(MSVC)
    target_compile_options(mvvcvtk_roi_editing_tests PRIVATE /bigobj)
endif()
SetTargetDefaults(mvvcvtk_roi_editing_tests)
set_target_properties(mvvcvtk_roi_editing_tests PROPERTIES
    PROJECT_LABEL RoiEditingTests FOLDER "MVVCVTK/test/Automation")
vtk_module_autoinit(TARGETS mvvcvtk_roi_editing_tests MODULES ${MVVCVTK_VTK_TARGETS})
add_test(NAME RoiEditing.All COMMAND mvvcvtk_roi_editing_tests)
SetTestRuntime(RoiEditing.All mvvcvtk_roi_editing_tests)
add_test(NAME RoiEditing.ControlPointWidget COMMAND mvvcvtk_roi_editing_tests control-point-widget)
SetTestRuntime(RoiEditing.ControlPointWidget mvvcvtk_roi_editing_tests)
add_test(NAME RoiEditing.ControlPoints COMMAND mvvcvtk_roi_editing_tests control-points)
SetTestRuntime(RoiEditing.ControlPoints mvvcvtk_roi_editing_tests)
add_test(NAME RoiEditing.WorkerDestruction COMMAND mvvcvtk_roi_editing_tests worker-destruction)
SetTestRuntime(RoiEditing.WorkerDestruction mvvcvtk_roi_editing_tests)
add_test(NAME RoiEditing.WorkerCancellation COMMAND mvvcvtk_roi_editing_tests worker-cancellation)
SetTestRuntime(RoiEditing.WorkerCancellation mvvcvtk_roi_editing_tests)
add_test(NAME RoiEditing.NotificationException COMMAND mvvcvtk_roi_editing_tests notification-exception)
SetTestRuntime(RoiEditing.NotificationException mvvcvtk_roi_editing_tests)
# 复用 Display 的生命周期测试安全超时；故障路径独立进程运行。
set_tests_properties(RoiEditing.WorkerDestruction RoiEditing.WorkerCancellation RoiEditing.NotificationException PROPERTIES TIMEOUT 120)
add_test(NAME RoiEditing.Display COMMAND mvvcvtk_roi_editing_tests display)
add_test(NAME RoiEditing.ImplicitBegin COMMAND mvvcvtk_roi_editing_tests implicit-begin)
SetTestRuntime(RoiEditing.Display mvvcvtk_roi_editing_tests)
set_tests_properties(RoiEditing.Display PROPERTIES TIMEOUT 120)
add_library(mvvcvtk_roi_header_probe OBJECT RoiHeaderProbe.cpp)
target_link_libraries(mvvcvtk_roi_header_probe PRIVATE MVVCVTK::RoiEditing)
SetTargetDefaults(mvvcvtk_roi_header_probe)
set_target_properties(mvvcvtk_roi_header_probe PROPERTIES
    PROJECT_LABEL RoiEditingHeaderProbe FOLDER "MVVCVTK/test/Automation/HeaderProbes")

foreach(_roi_wait_case IN ITEMS cancel-operation-wait detach-operation-wait cancel-display-wait detach-display-wait)
    add_test(NAME "RoiEditing.${_roi_wait_case}" COMMAND mvvcvtk_roi_editing_tests "${_roi_wait_case}")
    SetTestRuntime("RoiEditing.${_roi_wait_case}" mvvcvtk_roi_editing_tests)
    # 与现有 WorkerCancellation/Display 使用相同的进程保护期限。
    set_tests_properties("RoiEditing.${_roi_wait_case}" PROPERTIES TIMEOUT 120)
endforeach()
unset(_roi_wait_case)

add_test(NAME RoiEditing.HostDetachRetry COMMAND mvvcvtk_roi_editing_tests host-detach-retry)
SetTestRuntime(RoiEditing.HostDetachRetry mvvcvtk_roi_editing_tests)
add_test(NAME RoiEditing.NotificationWait COMMAND mvvcvtk_roi_editing_tests detach-notification-wait)
SetTestRuntime(RoiEditing.NotificationWait mvvcvtk_roi_editing_tests)
set_tests_properties(RoiEditing.HostDetachRetry RoiEditing.NotificationWait PROPERTIES TIMEOUT 120)
if(MVVCVTK_ROI_REAL_SAMPLE)
    add_test(NAME RoiEditing.RealCt COMMAND mvvcvtk_roi_editing_tests real-ct "${MVVCVTK_ROI_REAL_SAMPLE}")
    SetTestRuntime(RoiEditing.RealCt mvvcvtk_roi_editing_tests)
    set_tests_properties(RoiEditing.RealCt PROPERTIES TIMEOUT 120 LABELS "RealData")
endif()

add_test(NAME RoiEditing.VolumePresentation COMMAND mvvcvtk_roi_editing_tests vg-volume)
SetTestRuntime(RoiEditing.VolumePresentation mvvcvtk_roi_editing_tests)

add_test(NAME RoiEditing.BoundaryPresentation COMMAND mvvcvtk_roi_editing_tests vg-boundary-display)
SetTestRuntime(RoiEditing.BoundaryPresentation mvvcvtk_roi_editing_tests)

add_test(NAME RoiEditing.TrueShell COMMAND mvvcvtk_roi_editing_tests roi-shell)
SetTestRuntime(RoiEditing.TrueShell mvvcvtk_roi_editing_tests)

add_test(NAME RoiEditing.ShellContourOcclusion COMMAND mvvcvtk_roi_editing_tests roi-shell-contour)
SetTestRuntime(RoiEditing.ShellContourOcclusion mvvcvtk_roi_editing_tests)

add_test(NAME RoiEditing.ProjectionRenderDemand COMMAND mvvcvtk_roi_editing_tests projection-render-demand)
SetTestRuntime(RoiEditing.ProjectionRenderDemand mvvcvtk_roi_editing_tests)
