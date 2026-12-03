set(_wall_headers
    include/Host/WallThicknessHostFeature.h
    include/Host/WallThicknessHostTypes.h)
add_library(wall_thickness STATIC)
add_library(MVVCVTK::WallThickness ALIAS wall_thickness)
option(MVVCVTK_WALL_CUDA "Build the optional private CUDA WallThickness backend" ON)
set(MVVCVTK_WALL_CUDA_ARCHITECTURES "75-real;80-real;86-real;89-real;75-virtual"
    CACHE STRING "Supported private WallThickness CUDA architectures")

set(_wall_cuda_backend OFF)
if(MVVCVTK_WALL_CUDA)
    include(CheckLanguage)
    check_language(CUDA)
    if(CMAKE_CUDA_COMPILER)
        enable_language(CUDA)
        find_package(CUDAToolkit 13.2 QUIET)
        if(CUDAToolkit_FOUND)
            set(_wall_cuda_backend ON)
        else()
            message(STATUS "WallThickness: CUDA Toolkit 13.2 not found; building the CPU path only.")
        endif()
    else()
        message(STATUS "WallThickness: CUDA compiler not found; building the CPU path only.")
    endif()
endif()

if(_wall_cuda_backend)
    add_library(wall_thickness_cuda_backend SHARED
        src/ThicknessCudaPath.cu src/ThicknessCudaBackendExports.cpp
        src/ThicknessCudaPath.h src/ThicknessCudaBackendApi.h src/ThicknessCudaCompat.h
        src/ThicknessCudaExactSign.h src/ThicknessCudaExactPolynomial.h
        src/ThicknessCudaMaterialPath.h src/ThicknessPositivePath.h src/ThicknessCudaMath.h
        src/ThicknessFieldView.h src/ThicknessRayMath.h)
    target_include_directories(wall_thickness_cuda_backend PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(wall_thickness_cuda_backend PROPERTIES
        CUDA_STANDARD 17 CUDA_STANDARD_REQUIRED ON
        CUDA_ARCHITECTURES "${MVVCVTK_WALL_CUDA_ARCHITECTURES}"
        CUDA_RUNTIME_LIBRARY Shared MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        MSVC_DEBUG_INFORMATION_FORMAT ProgramDatabase
        PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
        PDB_NAME WallThicknessCudaBackend
        OUTPUT_NAME WallThicknessCudaBackend
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
        FOLDER "MVVCVTK/Features/Private")
    target_compile_options(wall_thickness_cuda_backend PRIVATE
        --fmad=false --expt-relaxed-constexpr --resource-usage
        -Xcompiler=/fp:strict -Xcompiler=/utf-8
        "-Xcompiler=$<IF:$<CONFIG:Debug>,/MDd,/MD>")
    target_link_libraries(wall_thickness_cuda_backend PRIVATE CUDA::cudart)
    target_link_options(wall_thickness_cuda_backend PRIVATE /DEBUG)
    find_file(_wall_cudart NAMES cudart64_13.dll PATHS "${CUDAToolkit_BIN_DIR}/x64"
        "${CUDAToolkit_BIN_DIR}" NO_DEFAULT_PATH REQUIRED)
    # 只部署到本工作树仓内程序的运行目录；不加入 SDK install/export。
    add_custom_target(wall_thickness_cuda_runtime
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_wall_cudart}" "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
        VERBATIM)
    add_dependencies(wall_thickness_cuda_backend wall_thickness_cuda_runtime)
    add_dependencies(wall_thickness wall_thickness_cuda_backend)
    unset(_wall_cudart)
else()
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        file(REMOVE "${CMAKE_BINARY_DIR}/bin/${config}/WallThicknessCudaBackend.dll")
    endforeach()
endif()
target_compile_definitions(wall_thickness PRIVATE
    MVVCVTK_WALL_CUDA_ENABLED=$<BOOL:${_wall_cuda_backend}>)

target_sources(wall_thickness PRIVATE
    src/ThicknessAlgorithm.h src/ThicknessAlgorithm.cpp
    src/ThicknessMath.h src/ThicknessDisplaySampling.h src/ThicknessGrayField.h src/ThicknessProfile.h src/ThicknessPositivePath.h src/ThicknessEvaluation.cpp
    src/ThicknessData.h src/ThicknessData.cpp
    src/ThicknessOverlay.h src/ThicknessOverlay.cpp
    src/ThicknessCudaPath.h src/ThicknessCpuPath.h src/ThicknessCpuPath.cpp
    src/ThicknessCudaBackendLoader.h src/ThicknessCudaBackendLoader.cpp
    src/ThicknessCudaBackendApi.h src/ThicknessCudaCompat.h
    src/ThicknessCudaExactSign.h src/ThicknessCudaExactPolynomial.h
    src/ThicknessCudaMaterialPath.h src/ThicknessCudaMath.h
    src/ThicknessFieldView.h src/ThicknessRayMath.h
    src/WallThicknessHostFeature.cpp
    PUBLIC FILE_SET api_headers TYPE HEADERS
        BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/include" FILES ${_wall_headers})
target_include_directories(wall_thickness
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(wall_thickness PUBLIC MVVCVTK::FeatureSPI MVVCVTK::HostAPI
    PRIVATE MVVCVTKInternal::FeatureSupport VTK::CommonCore VTK::CommonDataModel
        VTK::FiltersCore VTK::FiltersGeneral VTK::RenderingCore VTK::RenderingAnnotation VTK::RenderingOpenGL2)
SetTargetDefaults(wall_thickness)
target_compile_options(wall_thickness PRIVATE /fp:strict)
set_target_properties(wall_thickness PROPERTIES OUTPUT_NAME WallThickness
    PROJECT_LABEL WallThickness FOLDER "MVVCVTK/Features")
set(MVVCVTK_WALL_CUDA_BACKEND_BUILT "${_wall_cuda_backend}" PARENT_SCOPE)
unset(_wall_headers)
