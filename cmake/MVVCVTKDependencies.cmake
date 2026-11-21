include_guard(GLOBAL)

cmake_path(ABSOLUTE_PATH MVVCVTK_DEPS_ROOT BASE_DIRECTORY "${PROJECT_SOURCE_DIR}"
    NORMALIZE OUTPUT_VARIABLE _mvvcvtk_deps_root)
set(MVVCVTK_DEPS_ROOT "${_mvvcvtk_deps_root}")

if(DEFINED ENV{MVVCVTK_DEFX_ROOT}
    AND NOT "$ENV{MVVCVTK_DEFX_ROOT}" STREQUAL "")
    set(_mvvcvtk_defx_default_root "$ENV{MVVCVTK_DEFX_ROOT}")
else()
    set(_mvvcvtk_defx_default_root
        "${PROJECT_SOURCE_DIR}/deps/third_party/defx")
endif()
set(
    MVVCVTK_DEFX_ROOT
    "${_mvvcvtk_defx_default_root}"
    CACHE PATH
    "Root of the external DefX x64 dependency"
)
cmake_path(
    NORMAL_PATH MVVCVTK_DEFX_ROOT
    OUTPUT_VARIABLE _mvvcvtk_defx_root
)
set(MVVCVTK_DEFX_ROOT "${_mvvcvtk_defx_root}")

set(_mvvcvtk_required_paths
    "vtk/lib/cmake/vtk-9.4/vtk-config.cmake"
    "opencv/x64/vc16/lib/OpenCVConfig.cmake"
)
if(MVVCVTK_BUILD_QT_TESTING OR MVVCVTK_BUILD_QT_MANUAL)
    list(APPEND _mvvcvtk_required_paths
        "qt/lib/cmake/Qt5/Qt5Config.cmake"
    )
endif()
foreach(_mvvcvtk_required_path IN LISTS _mvvcvtk_required_paths)
    if(NOT EXISTS "${MVVCVTK_DEPS_ROOT}/${_mvvcvtk_required_path}")
        message(FATAL_ERROR
            "Locked dependency bundle is incomplete: ${_mvvcvtk_required_path}"
        )
    endif()
endforeach()
if(MVVCVTK_BUILD_GAP_ANALYSIS)
    set(_mvvcvtk_defx_paths
        "include/DefXAnalysisService.h"
        "include/DefXTypes.h"
        "bin/Debug/DefXAnalysis.dll"
        "lib/Debug/DefXAnalysis.lib"
        "bin/Release/DefXAnalysis.dll"
        "lib/Release/DefXAnalysis.lib"
    )
    foreach(_mvvcvtk_defx_path IN LISTS _mvvcvtk_defx_paths)
        if(NOT EXISTS "${MVVCVTK_DEFX_ROOT}/${_mvvcvtk_defx_path}")
            message(FATAL_ERROR
                "DefX dependency is incomplete: ${_mvvcvtk_defx_path}. "
                "Set MVVCVTK_DEFX_ROOT to the external x64 dependency root."
            )
        endif()
    endforeach()
endif()

set(MVVCVTK_VTK_COMPONENTS
    CommonCore
    CommonDataModel
    CommonExecutionModel
    CommonMath
    CommonMisc
    CommonTransforms
    FiltersCore
    FiltersGeneral
    FiltersGeometry
    FiltersSources
    IOCore
    IOGeometry
    IOImage
    IOPLY
    ImagingCore
    ImagingGeneral
    ImagingStatistics
    InteractionStyle
    InteractionWidgets
    RenderingAnnotation
    RenderingCore
    RenderingFreeType
    RenderingImage
    RenderingLOD
    RenderingOpenGL2
    RenderingVolume
    RenderingVolumeOpenGL2
)
set(MVVCVTK_VTK_PUBLIC_TARGETS
    VTK::CommonCore
    VTK::CommonDataModel
    VTK::RenderingCore
)

# Config-mode find_package can reuse a valid cache entry before examining PATHS.
function(_mvvcvtk_pin_package_dir package relative_dir)
    set(expected "${MVVCVTK_DEPS_ROOT}/${relative_dir}")
    if(NOT "${${package}_DIR}" STREQUAL "${expected}")
        set(${package}_DIR "${expected}" CACHE PATH "Locked ${package} package directory" FORCE)
    endif()
    set(${package}_DIR "${expected}" PARENT_SCOPE)
endfunction()

function(_mvvcvtk_check_import_root root)
    file(REAL_PATH "${root}" expected_root)
    foreach(target IN LISTS ARGN)
        if(NOT TARGET "${target}")
            message(FATAL_ERROR "Locked package did not define ${target}")
        endif()
        foreach(config IN ITEMS DEBUG RELEASE)
            foreach(kind IN ITEMS LOCATION IMPLIB)
                set(property "IMPORTED_${kind}_${config}")
                get_target_property(path "${target}" "${property}")
                if(path STREQUAL "path-NOTFOUND" AND kind STREQUAL "IMPLIB")
                    continue()
                endif()
                file(REAL_PATH "${path}" actual_path)
                cmake_path(IS_PREFIX expected_root "${actual_path}" NORMALIZE in_bundle)
                if(NOT in_bundle OR NOT EXISTS "${path}")
                    message(FATAL_ERROR "${target} ${property} is outside the locked bundle or missing: ${path} (root: ${root})")
                endif()
            endforeach()
        endforeach()
    endforeach()
endfunction()

_mvvcvtk_pin_package_dir(VTK vtk/lib/cmake/vtk-9.4)
_mvvcvtk_pin_package_dir(OpenCV opencv/x64/vc16/lib)
set(_mvvcvtk_needs_qt FALSE)
if(MVVCVTK_BUILD_QT_TESTING OR MVVCVTK_BUILD_QT_MANUAL)
    set(_mvvcvtk_needs_qt TRUE)
    set(_mvvcvtk_qt_components Core Gui Widgets OpenGL)
    _mvvcvtk_pin_package_dir(Qt5 qt/lib/cmake/Qt5)
    foreach(component IN ITEMS Core Gui Widgets OpenGL Test)
        _mvvcvtk_pin_package_dir(Qt5${component} qt/lib/cmake/Qt5${component})
    endforeach()
    find_package(
        Qt5 5.14.2 EXACT
        CONFIG REQUIRED
        COMPONENTS ${_mvvcvtk_qt_components}
        OPTIONAL_COMPONENTS Test
        PATHS "${MVVCVTK_DEPS_ROOT}/qt/lib/cmake/Qt5"
        NO_DEFAULT_PATH
    )
endif()

set(_mvvcvtk_vtk_components ${MVVCVTK_VTK_COMPONENTS})
if(_mvvcvtk_needs_qt)
    list(APPEND _mvvcvtk_vtk_components GUISupportQt)
endif()
find_package(
    VTK 9.4.2 EXACT
    CONFIG REQUIRED
    COMPONENTS ${_mvvcvtk_vtk_components}
    PATHS "${MVVCVTK_DEPS_ROOT}/vtk/lib/cmake/vtk-9.4"
    NO_DEFAULT_PATH
)

if(MVVCVTK_BUILD_GAP_ANALYSIS)
    add_library(DefX::Analysis SHARED IMPORTED GLOBAL)
    set_target_properties(
        DefX::Analysis
        PROPERTIES
            IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
            IMPORTED_LOCATION_DEBUG
                "${MVVCVTK_DEFX_ROOT}/bin/Debug/DefXAnalysis.dll"
            IMPORTED_IMPLIB_DEBUG
                "${MVVCVTK_DEFX_ROOT}/lib/Debug/DefXAnalysis.lib"
            IMPORTED_LOCATION_RELEASE
                "${MVVCVTK_DEFX_ROOT}/bin/Release/DefXAnalysis.dll"
            IMPORTED_IMPLIB_RELEASE
                "${MVVCVTK_DEFX_ROOT}/lib/Release/DefXAnalysis.lib"
            INTERFACE_INCLUDE_DIRECTORIES
                "${MVVCVTK_DEFX_ROOT}/include"
    )
endif()
find_package(
    OpenCV 4.12.0 EXACT
    CONFIG REQUIRED
    PATHS "${MVVCVTK_DEPS_ROOT}/opencv/x64/vc16/lib"
    NO_DEFAULT_PATH
)

set(MVVCVTK_VTK_TARGETS)
foreach(_mvvcvtk_vtk_component IN LISTS MVVCVTK_VTK_COMPONENTS)
    list(APPEND MVVCVTK_VTK_TARGETS "VTK::${_mvvcvtk_vtk_component}")
endforeach()
set(MVVCVTK_QT_VTK_TARGETS)
if(_mvvcvtk_needs_qt)
    set(MVVCVTK_QT_VTK_TARGETS
        ${MVVCVTK_VTK_TARGETS}
        VTK::GUISupportQt
    )
endif()

if(NOT TARGET opencv_world)
    message(FATAL_ERROR "The locked OpenCV package does not define opencv_world.")
endif()

_mvvcvtk_check_import_root("${MVVCVTK_DEPS_ROOT}" ${MVVCVTK_VTK_TARGETS} opencv_world)
if(_mvvcvtk_needs_qt)
    set(_mvvcvtk_qt_targets VTK::GUISupportQt)
    foreach(component IN LISTS _mvvcvtk_qt_components)
        list(APPEND _mvvcvtk_qt_targets Qt5::${component})
    endforeach()
    if(TARGET Qt5::Test)
        list(APPEND _mvvcvtk_qt_targets Qt5::Test)
    endif()
    _mvvcvtk_check_import_root("${MVVCVTK_DEPS_ROOT}" ${_mvvcvtk_qt_targets})
endif()
if(TARGET DefX::Analysis)
    _mvvcvtk_check_import_root("${MVVCVTK_DEFX_ROOT}" DefX::Analysis)
endif()

set(MVVCVTK_RUNTIME_DIRS
    "${MVVCVTK_DEPS_ROOT}/opencv/x64/vc16/bin"
    "${MVVCVTK_DEPS_ROOT}/vtk/bin"
)
set(MVVCVTK_QT_PLUGIN_DIR "")
if(_mvvcvtk_needs_qt)
    list(APPEND MVVCVTK_RUNTIME_DIRS
        "${MVVCVTK_DEPS_ROOT}/qt/bin"
    )
    set(MVVCVTK_QT_PLUGIN_DIR "${MVVCVTK_DEPS_ROOT}/qt/plugins")
endif()

unset(_mvvcvtk_deps_root)
unset(_mvvcvtk_defx_default_root)
unset(_mvvcvtk_defx_root)
unset(_mvvcvtk_defx_path)
unset(_mvvcvtk_defx_paths)
unset(_mvvcvtk_needs_qt)
unset(_mvvcvtk_required_path)
unset(_mvvcvtk_required_paths)
unset(_mvvcvtk_vtk_component)
unset(_mvvcvtk_vtk_components)
