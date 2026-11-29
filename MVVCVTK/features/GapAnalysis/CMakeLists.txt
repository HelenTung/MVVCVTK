set(MVVCVTK_GAP_SOURCES
    include/Algorithms/GapSurfaceBuilder.h
    include/Algorithms/GapOccupiedBlocks.h
    include/Render/GapDisplayData.h
    include/Render/GapLabelLookupTable.h
    include/Render/Strategies/GapOverlayStrategies.h
    include/Services/GapAnalysisService.h
    src/GapParentRecord.h
    src/Host/GapHostDiagnostics.h
    src/Host/GapHostFeature.cpp
    src/GapResultReader.cpp
    src/GapResultReader.h
    src/Services/GapAnalysisService.cpp
    src/Services/GapInputBuffer.h
)
set(MVVCVTK_GAP_KERNEL_SOURCES
    src/Services/GapKernelBridge.cpp
    src/Services/GapKernelBridge.h
    src/Services/GapKernelLabelView.cpp
    src/Services/GapKernelLabelView.h
)

add_library(gap_kernel MODULE ${MVVCVTK_GAP_KERNEL_SOURCES})
target_include_directories(
    gap_kernel
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Services"
)
target_compile_definitions(
    gap_kernel
    PRIVATE MVVCVTK_GAP_KERNEL_EXPORTS=1
)
target_link_libraries(
    gap_kernel
    PRIVATE
        DefX::Analysis
        ${MVVCVTK_VTK_TARGETS}
)
SetTargetDefaults(gap_kernel)
set_target_properties(
    gap_kernel
    PROPERTIES
        OUTPUT_NAME GapKernel
        PROJECT_LABEL GapKernel
        FOLDER "MVVCVTK/Features/Private"
)
# build tree 与 SDK install tree 都让私有 kernel 和 DefX runtime 成对出现；
# C++ 加载器据此解析唯一绝对路径，不修改外部供应商根中的原始工件。
# The imported DLL can change independently of the kernel link inputs.
function(_gap_refresh_defx config runtime_dir)
    string(TOUPPER "${config}" import_config)
    if(NOT import_config STREQUAL "DEBUG")
        set(import_config RELEASE)
    endif()
    get_target_property(defx DefX::Analysis "IMPORTED_LOCATION_${import_config}")
    configure_file("${defx}" "${runtime_dir}/DefXAnalysis.dll" COPYONLY)
endfunction()

set(_gap_runtime_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(CMAKE_CONFIGURATION_TYPES)
    foreach(_gap_config IN LISTS CMAKE_CONFIGURATION_TYPES)
        _gap_refresh_defx("${_gap_config}" "${_gap_runtime_dir}/${_gap_config}")
    endforeach()
    string(APPEND _gap_runtime_dir "/$<CONFIG>")
else()
    _gap_refresh_defx("${CMAKE_BUILD_TYPE}" "${_gap_runtime_dir}")
endif()

# Track the DLL as an output so deleting it repairs even an up-to-date kernel.
set(_gap_defx_output "${_gap_runtime_dir}/DefXAnalysis.dll")
add_custom_command(
    OUTPUT "${_gap_defx_output}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gap_runtime_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:DefX::Analysis>" "${_gap_defx_output}"
    DEPENDS "$<TARGET_FILE:DefX::Analysis>"
    VERBATIM
)
set_source_files_properties("${_gap_defx_output}" PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(gap_kernel PRIVATE "${_gap_defx_output}")
add_custom_command(
    TARGET gap_kernel POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:DefX::Analysis>" "$<TARGET_FILE_DIR:gap_kernel>"
    VERBATIM
)
source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${MVVCVTK_GAP_KERNEL_SOURCES}
)
# GapHostFeature 是模块入口，GapHostTypes 是其公开签名的值类型闭包。
SetHeaderSurface(
    MVVCVTK_GAP_API_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}"
    include/Host/GapHostFeature.h
    include/Host/GapHostTypes.h
)

# worker 结果和内部策略继续使用源码树，SDK consumer 只看到 Host 契约。
ResetSdkStage("${MVVCVTK_GAP_SDK_INCLUDE_DIR}")
ResetSdkStage("${MVVCVTK_GAP_SOURCE_API_INCLUDE_DIR}")
BuildSdkHeaders(
    MVVCVTK_GAP_STAGED_API_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${MVVCVTK_GAP_SDK_INCLUDE_DIR}"
    ${MVVCVTK_GAP_API_HEADERS}
)
BuildSourceHeaders(
    MVVCVTK_GAP_SOURCE_API_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${MVVCVTK_GAP_SOURCE_API_INCLUDE_DIR}"
    ${MVVCVTK_GAP_API_HEADERS}
)

add_library(gap_analysis STATIC)
target_sources(
    gap_analysis
    PRIVATE
        ${MVVCVTK_GAP_SOURCES}
        include/GapAnalysisTypes.h
        ${MVVCVTK_GAP_API_HEADERS}
)
target_include_directories(
    gap_analysis
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/Host"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/Render"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/Render/Strategies"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/Services"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Services"
)
SetTargetDefaults(gap_analysis)
add_library(MVVCVTK::GapAnalysis ALIAS gap_analysis)
set_target_properties(
    gap_analysis
    PROPERTIES
        OUTPUT_NAME GapAnalysis
        EXPORT_NAME GapAnalysis
        PROJECT_LABEL GapAnalysis
        FOLDER "MVVCVTK/Features"
)
target_sources(
    gap_analysis
    PUBLIC
        FILE_SET api_headers
        TYPE HEADERS
        BASE_DIRS "${MVVCVTK_GAP_SDK_INCLUDE_DIR}"
        FILES ${MVVCVTK_GAP_STAGED_API_HEADERS}
)

set(
    _mvvcvtk_gap_ide_files
    ${MVVCVTK_GAP_SOURCES}
    include/GapAnalysisTypes.h
    ${MVVCVTK_GAP_API_HEADERS}
)
list(
    TRANSFORM _mvvcvtk_gap_ide_files
    PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/"
)
source_group(
    TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${_mvvcvtk_gap_ide_files}
)
unset(_mvvcvtk_gap_ide_files)
unset(MVVCVTK_GAP_SOURCES)
unset(MVVCVTK_GAP_KERNEL_SOURCES)
unset(MVVCVTK_GAP_API_HEADERS)
unset(MVVCVTK_GAP_SOURCE_API_HEADERS)
unset(MVVCVTK_GAP_STAGED_API_HEADERS)
target_include_directories(
    gap_analysis
    PUBLIC
        "$<BUILD_INTERFACE:${MVVCVTK_GAP_SOURCE_API_INCLUDE_DIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
SetApiDefaults(gap_analysis)
target_link_libraries(
    gap_analysis
    PUBLIC
        MVVCVTK::HostAPI
        ${MVVCVTK_VTK_PUBLIC_TARGETS}
    PRIVATE
        MVVCVTK::FeatureSPI
        "$<BUILD_INTERFACE:MVVCVTKInternal::FeatureSupport>"
        ${MVVCVTK_VTK_TARGETS}
)
add_dependencies(gap_analysis gap_kernel)

install(
    TARGETS gap_analysis
    EXPORT MVVCVTKTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/$<CONFIG>"
        COMPONENT Host
    FILE_SET api_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        COMPONENT Host
)
install(
    TARGETS gap_kernel
    LIBRARY DESTINATION "deps/third_party/defx/bin/$<CONFIG>"
        COMPONENT Host
    RUNTIME DESTINATION "deps/third_party/defx/bin/$<CONFIG>"
        COMPONENT Host
)
install(
    IMPORTED_RUNTIME_ARTIFACTS DefX::Analysis
    RUNTIME DESTINATION "deps/third_party/defx/bin/$<CONFIG>"
    COMPONENT Host
)
