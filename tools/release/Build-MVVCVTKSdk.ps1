[CmdletBinding()]
param(
    [string]$Preset,
    [string]$PackageRevision,
    [string]$DepsRoot,
    [string]$DefXRoot,
    [string]$VerifyRoot,
    [string]$MetrologyMesh,
    [string]$MetrologyMeshSha256,
    [switch]$SkipTests,
    [switch]$SkipCleanRoom,
    [string]$OutputRoot
)

$ErrorActionPreference = 'Stop'

function Start-Command(
    [string]$command,
    [string[]]$arguments)
{
    & $command @arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$command failed with exit code $LASTEXITCODE."
    }
}

function Get-ProcessEnv()
{
    $state = [Collections.Generic.Dictionary[string, string]]::new(
        [StringComparer]::OrdinalIgnoreCase)
    foreach ($item in (Get-ChildItem Env:)) {
        $state[$item.Name] = [string]$item.Value
    }
    return ,$state
}

function Reset-ProcessEnv(
    [Collections.Generic.Dictionary[string, string]]$state)
{
    foreach ($item in @(Get-ChildItem Env:)) {
        if (-not $state.ContainsKey($item.Name)) {
            Remove-Item -LiteralPath "Env:$($item.Name)" `
                -ErrorAction SilentlyContinue
        }
    }
    foreach ($entry in $state.GetEnumerator()) {
        $currentItem = Get-Item -LiteralPath "Env:$($entry.Key)" `
            -ErrorAction SilentlyContinue
        if ($null -ne $currentItem -and
            ([string]$currentItem.Value -ceq $entry.Value)) {
            continue
        }
        [Environment]::SetEnvironmentVariable(
            $entry.Key,
            $entry.Value,
            'Process')
    }
}

function Get-IsPathWithin(
    [string]$base,
    [string]$candidate)
{
    $basePath = [IO.Path]::GetFullPath($base).TrimEnd(
        [IO.Path]::DirectorySeparatorChar)
    $candidatePath = [IO.Path]::GetFullPath($candidate)
    if ($candidatePath.Equals(
            $basePath,
            [StringComparison]::OrdinalIgnoreCase)) {
        return $true
    }
    $prefix = $basePath + [IO.Path]::DirectorySeparatorChar
    return $candidatePath.StartsWith(
        $prefix,
        [StringComparison]::OrdinalIgnoreCase)
}

function Assert-SafeVerifyRoot([string]$repoRoot, [string]$verifyBase)
{
    $probeRoot = Join-Path $verifyBase 'cmake'
    $oldEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
        $entries = & git.exe -C $repoRoot worktree list --porcelain -z
        if ($LASTEXITCODE -ne 0) {
            throw 'Could not enumerate registered worktrees for clean-room verification.'
        }
    }
    finally {
        [Console]::OutputEncoding = $oldEncoding
    }
    $worktrees = @(($entries -join "`n").Split([char]0) | Where-Object { $_.StartsWith('worktree ') })
    if ($worktrees.Count -eq 0) {
        throw 'No registered worktrees found for clean-room verification.'
    }
    foreach ($entry in $worktrees) {
        $worktree = $entry.Substring('worktree '.Length)
        if ((Get-IsPathWithin $worktree $verifyBase) -or
            (Get-IsPathWithin $probeRoot $worktree)) {
            throw "Clean-room verification overlaps a registered worktree: $worktree"
        }
    }
    Get-SafeAncestors $probeRoot
}

function Get-SafeAncestors([string]$path)
{
    $fullPath = [IO.Path]::GetFullPath($path)
    $rootPath = [IO.Path]::GetPathRoot($fullPath)
    $currentPath = $rootPath
    $segments = $fullPath.Substring($rootPath.Length).Split(
        [char[]]@([IO.Path]::DirectorySeparatorChar),
        [StringSplitOptions]::RemoveEmptyEntries)
    foreach ($segment in $segments) {
        $currentPath = Join-Path $currentPath $segment
        if (-not [IO.Directory]::Exists($currentPath) -and
            -not [IO.File]::Exists($currentPath)) {
            break
        }
        $item = Get-Item -LiteralPath $currentPath -Force
        if (($item.Attributes -band
            [IO.FileAttributes]::ReparsePoint) -ne 0) {
            throw "Path contains a reparse point: $currentPath"
        }
    }
}

function Get-PresetBinaryDir(
    [string]$repoRoot,
    [string]$presetName)
{
    $presetFile = Join-Path $repoRoot 'CMakePresets.json'
    $presets = Get-Content -LiteralPath $presetFile -Raw | ConvertFrom-Json

    function Get-BinaryDirTemplate([string]$name, [string[]]$parents)
    {
        if ($parents -ccontains $name) {
            throw "CMake preset inheritance cycle: $name"
        }
        $matchingPresets = @($presets.configurePresets | Where-Object { $_.name -ceq $name })
        if ($matchingPresets.Count -ne 1) {
            throw "Expected one CMake configure preset named $name."
        }
        $preset = $matchingPresets[0]
        if ($null -ne $preset.PSObject.Properties['binaryDir']) {
            return [string]$preset.binaryDir
        }
        foreach ($parent in $preset.inherits) {
            $template = Get-BinaryDirTemplate $parent (@($parents) + $name)
            if ($null -ne $template) { return $template }
        }
        return $null
    }

    $template = Get-BinaryDirTemplate $presetName @()
    if ([string]::IsNullOrWhiteSpace($template)) {
        throw "CMake preset has no binaryDir: $presetName"
    }
    # 继承字段中的 presetName 按最终选择的预设展开；目录模板只由预设维护。
    $binaryDir = $template.Replace('${sourceDir}', $repoRoot).Replace(
        '${presetName}', $presetName)
    if ($binaryDir -match '\$\w*\{') {
        throw "Unsupported macro in SDK preset binaryDir: $template"
    }
    if (-not [IO.Path]::IsPathRooted($binaryDir)) {
        $binaryDir = Join-Path $repoRoot $binaryDir
    }
    return [IO.Path]::GetFullPath($binaryDir)
}

function Clear-SafeDirectory(
    [string]$base,
    [string]$target)
{
    $basePath = [IO.Path]::GetFullPath($base)
    $targetPath = [IO.Path]::GetFullPath($target)
    $prefix = $basePath
    if (-not $prefix.EndsWith(
        [string][IO.Path]::DirectorySeparatorChar)) {
        $prefix += [IO.Path]::DirectorySeparatorChar
    }
    if ($targetPath -eq $basePath -or
        -not $targetPath.StartsWith(
            $prefix,
            [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to clear unsafe directory: $targetPath"
    }
    Get-SafeAncestors $basePath
    Get-SafeAncestors $targetPath
    if (-not [IO.Directory]::Exists($targetPath)) {
        return
    }
    $null = @(Get-SafeTreeItems $targetPath)
    Get-SafeAncestors $targetPath
    Remove-Item -LiteralPath $targetPath -Recurse -Force
}

function Get-SafeTreeItems([string]$root)
{
    $rootPath = [IO.Path]::GetFullPath($root)
    if (-not [IO.Directory]::Exists($rootPath)) {
        throw "Directory is missing: $rootPath"
    }
    Get-SafeAncestors $rootPath
    $items = @(
        (Get-Item -LiteralPath $rootPath -Force)
        (Get-ChildItem -LiteralPath $rootPath -Recurse -Force)
    )
    $reparseItems = @($items | Where-Object {
            ($_.Attributes -band
                [IO.FileAttributes]::ReparsePoint) -ne 0
        })
    if ($reparseItems.Count -ne 0) {
        throw "Directory tree contains a reparse point: $($reparseItems[0].FullName)"
    }
    return $items
}

function Build-SdkDependencies(
    [string]$source,
    [string]$destination)
{
    if (-not [IO.Directory]::Exists($source)) {
        throw "Dependency bundle is missing: $source"
    }
    Get-SafeAncestors (Split-Path -Parent $destination)
    [IO.Directory]::CreateDirectory($destination) | Out-Null
    Get-SafeAncestors $destination

    foreach ($dependencyName in @('vtk', 'opencv')) {
        $sourcePath = Join-Path $source $dependencyName
        $destinationPath = Join-Path $destination $dependencyName
        if (-not [IO.Directory]::Exists($sourcePath)) {
            throw "Required SDK dependency is missing: $sourcePath"
        }
        $null = @(Get-SafeTreeItems $sourcePath)
        [IO.Directory]::CreateDirectory($destinationPath) | Out-Null
        Get-SafeAncestors $destinationPath
        & $script:robocopyPath $sourcePath $destinationPath /E /COPY:DAT /DCOPY:DAT /XJ /R:2 /W:1 /NFL /NDL /NJH /NJS /NP
        $robocopyCode = $LASTEXITCODE
        if ($robocopyCode -gt 7) {
            throw "robocopy failed with exit code $robocopyCode."
        }
        $global:LASTEXITCODE = 0
        $null = @(Get-SafeTreeItems $destinationPath)
    }
}

function Set-Utf8File(
    [string]$path,
    [string]$content)
{
    $parent = Split-Path -Parent $path
    Get-SafeAncestors $parent
    [IO.Directory]::CreateDirectory($parent) | Out-Null
    Get-SafeAncestors $parent
    $normalized = $content.Replace("`r`n", "`n").Replace("`r", "`n")
    if (-not $normalized.EndsWith("`n")) {
        $normalized += "`n"
    }
    [IO.File]::WriteAllText(
        $path,
        $normalized,
        [Text.UTF8Encoding]::new($false))
}

function Build-CleanRoomSource([string]$sourceRoot)
{
    Get-SafeAncestors (Split-Path -Parent $sourceRoot)
    [IO.Directory]::CreateDirectory($sourceRoot) | Out-Null
    Get-SafeAncestors $sourceRoot

    $cmakeContent = @'
cmake_minimum_required(VERSION 4.2)

project(MVVCVTKCleanRoomProbe LANGUAGES CXX)

option(MVVCVTK_PROBE_CROP "Link the OrthogonalCrop SDK module." ON)
option(MVVCVTK_PROBE_GAP "Link the GapAnalysis SDK module." ON)
option(MVVCVTK_PROBE_METROLOGY "Link the MetrologyAlignment SDK module." ON)
set(
    MVVCVTK_VERIFY_SURFACE_FILE
    ""
    CACHE FILEPATH
    "Build-tree MVVCVTK header surface used only by release verification."
)
if(NOT EXISTS "${MVVCVTK_VERIFY_SURFACE_FILE}")
    message(FATAL_ERROR
        "MVVCVTK verification surface is missing: "
        "${MVVCVTK_VERIFY_SURFACE_FILE}"
    )
endif()

set(_mvvcvtk_components Host)
set(_mvvcvtk_api_links MVVCVTK::HostAPI MVVCVTK::Host)
set(_mvvcvtk_api_surface_categories HostAPI HostSupport)
set(_mvvcvtk_spi_surface_categories FeatureSPI FeatureSupport)
if(MVVCVTK_PROBE_CROP)
    list(APPEND _mvvcvtk_components OrthogonalCrop)
    list(APPEND _mvvcvtk_api_links MVVCVTK::OrthogonalCrop)
    list(APPEND _mvvcvtk_api_surface_categories OrthogonalCrop)
endif()
if(MVVCVTK_PROBE_GAP)
    list(APPEND _mvvcvtk_components GapAnalysis)
    list(APPEND _mvvcvtk_api_links MVVCVTK::GapAnalysis)
    list(APPEND _mvvcvtk_api_surface_categories GapAnalysis)
endif()
if(MVVCVTK_PROBE_METROLOGY)
    list(APPEND _mvvcvtk_components MetrologyAlignment)
    list(APPEND _mvvcvtk_api_links MVVCVTK::MetrologyAlignment)
    list(APPEND _mvvcvtk_api_surface_categories MetrologyAlignment)
endif()

find_package(
    MVVCVTK
    CONFIG REQUIRED
    COMPONENTS ${_mvvcvtk_components}
)
if(NOT TARGET opencv_world)
    message(FATAL_ERROR "The staged OpenCV package has no opencv_world target.")
endif()
get_filename_component(
    _mvvcvtk_stage_include
    "${MVVCVTK_DIR}/../../../include"
    ABSOLUTE
)

set(_mvvcvtk_api_dependency_dir
    "${CMAKE_CURRENT_BINARY_DIR}/source-dependencies/$<CONFIG>/api")
set(_mvvcvtk_metrology_dependency_dir
    "${CMAKE_CURRENT_BINARY_DIR}/source-dependencies/$<CONFIG>/metrology")
foreach(_mvvcvtk_config IN ITEMS Debug Release)
    file(MAKE_DIRECTORY
        "${CMAKE_CURRENT_BINARY_DIR}/source-dependencies/${_mvvcvtk_config}/api"
        "${CMAKE_CURRENT_BINARY_DIR}/source-dependencies/${_mvvcvtk_config}/metrology"
    )
endforeach()

# API-only consumer: public API headers plus HostFeatureEntry identity only.
add_executable(mvvcvtk_api_only_consumer main-api.cpp)
target_compile_features(mvvcvtk_api_only_consumer PRIVATE cxx_std_17)
target_link_libraries(
    mvvcvtk_api_only_consumer
    PRIVATE ${_mvvcvtk_api_links} opencv_world
)
target_compile_options(
    mvvcvtk_api_only_consumer
    PRIVATE /sourceDependencies "${_mvvcvtk_api_dependency_dir}"
)
if(MVVCVTK_PROBE_CROP)
    target_compile_definitions(
        mvvcvtk_api_only_consumer
        PRIVATE MVVCVTK_PROBE_CROP=1
    )
else()
    target_compile_definitions(
        mvvcvtk_api_only_consumer
        PRIVATE MVVCVTK_PROBE_CROP=0
    )
endif()
if(MVVCVTK_PROBE_GAP)
    target_compile_definitions(
        mvvcvtk_api_only_consumer
        PRIVATE MVVCVTK_PROBE_GAP=1
    )
else()
    target_compile_definitions(
        mvvcvtk_api_only_consumer
        PRIVATE MVVCVTK_PROBE_GAP=0
    )
endif()
target_compile_definitions(mvvcvtk_api_only_consumer PRIVATE MVVCVTK_PROBE_METROLOGY=$<BOOL:${MVVCVTK_PROBE_METROLOGY}>)

# SPI extension probe: an external plugin explicitly includes the SPI contract.
add_executable(mvvcvtk_spi_extension_probe main-spi.cpp)
target_compile_features(mvvcvtk_spi_extension_probe PRIVATE cxx_std_17)
target_link_libraries(
    mvvcvtk_spi_extension_probe
    PRIVATE
        MVVCVTK::HostAPI
        MVVCVTK::Host
        MVVCVTK::FeatureSPI
        opencv_world
)

set(MVVCVTK_VERIFY_METROLOGY_MESH "" CACHE FILEPATH "Frozen real C3 mesh used only by verification")
if(MVVCVTK_PROBE_METROLOGY AND MVVCVTK_VERIFY_METROLOGY_MESH)
    add_executable(mvvcvtk_metrology_sdk_pipeline MetrologySdkPipeline.cpp)
    target_compile_features(mvvcvtk_metrology_sdk_pipeline PRIVATE cxx_std_17)
    target_link_libraries(mvvcvtk_metrology_sdk_pipeline PRIVATE ${_mvvcvtk_api_links}
        VTK::IOXML VTK::RenderingOpenGL2 VTK::InteractionStyle bcrypt)
    target_compile_options(mvvcvtk_metrology_sdk_pipeline
        PRIVATE /sourceDependencies "${_mvvcvtk_metrology_dependency_dir}")
    vtk_module_autoinit(TARGETS mvvcvtk_metrology_sdk_pipeline MODULES VTK::RenderingOpenGL2 VTK::InteractionStyle)
endif()
file(STRINGS
    "${MVVCVTK_VERIFY_SURFACE_FILE}"
    _mvvcvtk_surface_entries
    ENCODING UTF-8
)
set(_mvvcvtk_api_entry_headers)
set(_mvvcvtk_api_entry_keys)
set(_mvvcvtk_spi_entry_headers)
set(_mvvcvtk_spi_entry_keys)
foreach(_mvvcvtk_surface_entry IN LISTS _mvvcvtk_surface_entries)
    if(NOT _mvvcvtk_surface_entry MATCHES "^([^|]+)\\|([^|]+)$")
        message(FATAL_ERROR
            "Invalid MVVCVTK header surface entry: ${_mvvcvtk_surface_entry}"
        )
    endif()
    set(_mvvcvtk_surface_category "${CMAKE_MATCH_1}")
    set(_mvvcvtk_surface_header "${CMAKE_MATCH_2}")
    if(NOT _mvvcvtk_surface_header MATCHES
        "^MVVCVTK/(API|SPI)/.+\\.h$")
        message(FATAL_ERROR
            "Unpartitioned MVVCVTK SDK header: ${_mvvcvtk_surface_header}"
        )
    endif()
    if(_mvvcvtk_surface_category IN_LIST _mvvcvtk_api_surface_categories)
        string(TOLOWER "${_mvvcvtk_surface_header}" _mvvcvtk_surface_key)
        list(FIND
            _mvvcvtk_api_entry_keys
            "${_mvvcvtk_surface_key}"
            _mvvcvtk_key_index
        )
        if(_mvvcvtk_key_index EQUAL -1)
            list(APPEND _mvvcvtk_api_entry_headers "${_mvvcvtk_surface_header}")
            list(APPEND _mvvcvtk_api_entry_keys "${_mvvcvtk_surface_key}")
        endif()
    elseif(_mvvcvtk_surface_category IN_LIST _mvvcvtk_spi_surface_categories)
        string(TOLOWER "${_mvvcvtk_surface_header}" _mvvcvtk_surface_key)
        list(FIND
            _mvvcvtk_spi_entry_keys
            "${_mvvcvtk_surface_key}"
            _mvvcvtk_key_index
        )
        if(_mvvcvtk_key_index EQUAL -1)
            list(APPEND _mvvcvtk_spi_entry_headers "${_mvvcvtk_surface_header}")
            list(APPEND _mvvcvtk_spi_entry_keys "${_mvvcvtk_surface_key}")
        endif()
    endif()
endforeach()
if(NOT _mvvcvtk_api_entry_headers)
    message(FATAL_ERROR "MVVCVTK API probe selected no public headers.")
endif()

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/headers")
set(_mvvcvtk_api_header_sources)
foreach(_mvvcvtk_header IN LISTS _mvvcvtk_api_entry_headers)
    string(MAKE_C_IDENTIFIER "${_mvvcvtk_header}" _mvvcvtk_source_name)
    set(
        _mvvcvtk_source
        "${CMAKE_CURRENT_BINARY_DIR}/headers/api-${_mvvcvtk_source_name}.cpp"
    )
    file(CONFIGURE
        OUTPUT "${_mvvcvtk_source}"
        CONTENT "#include <${_mvvcvtk_header}>\n"
        NEWLINE_STYLE UNIX
    )
    list(APPEND _mvvcvtk_api_header_sources "${_mvvcvtk_source}")
endforeach()
add_library(
    mvvcvtk_api_installed_headers
    OBJECT
    ${_mvvcvtk_api_header_sources}
)
target_link_libraries(
    mvvcvtk_api_installed_headers
    PRIVATE ${_mvvcvtk_api_links}
)
target_compile_options(
    mvvcvtk_api_installed_headers
    PRIVATE /sourceDependencies "${_mvvcvtk_api_dependency_dir}"
)
add_dependencies(mvvcvtk_api_only_consumer mvvcvtk_api_installed_headers)

set(_mvvcvtk_spi_header_sources)
foreach(_mvvcvtk_header IN LISTS _mvvcvtk_spi_entry_headers)
    string(MAKE_C_IDENTIFIER "${_mvvcvtk_header}" _mvvcvtk_source_name)
    set(
        _mvvcvtk_source
        "${CMAKE_CURRENT_BINARY_DIR}/headers/spi-${_mvvcvtk_source_name}.cpp"
    )
    file(CONFIGURE
        OUTPUT "${_mvvcvtk_source}"
        CONTENT "#include <${_mvvcvtk_header}>\n"
        NEWLINE_STYLE UNIX
    )
    list(APPEND _mvvcvtk_spi_header_sources "${_mvvcvtk_source}")
endforeach()
add_library(
    mvvcvtk_spi_installed_headers
    OBJECT
    ${_mvvcvtk_spi_header_sources}
)
target_link_libraries(
    mvvcvtk_spi_installed_headers
    PRIVATE MVVCVTK::HostAPI MVVCVTK::FeatureSPI
)
add_dependencies(mvvcvtk_spi_extension_probe mvvcvtk_spi_installed_headers)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/forbidden")
function(SetForbiddenHeader headerName)
    if(EXISTS "${_mvvcvtk_stage_include}/${headerName}")
        message(FATAL_ERROR
            "Installed SDK contains a private header: ${headerName}"
        )
    endif()
    string(MAKE_C_IDENTIFIER "${headerName}" headerId)
    set(sourceFile
        "${CMAKE_CURRENT_BINARY_DIR}/forbidden/${headerId}.cpp"
    )
    file(CONFIGURE
        OUTPUT "${sourceFile}"
        CONTENT "#include <${headerName}>\nint main() { return 0; }\n"
        NEWLINE_STYLE UNIX
    )
    try_compile(
        isForbiddenHeaderAccepted
        SOURCES "${sourceFile}"
        NO_CACHE
        CMAKE_FLAGS
            "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
        COMPILE_DEFINITIONS
            "/utf-8"
        LINK_LIBRARIES ${_mvvcvtk_api_links}
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        OUTPUT_VARIABLE forbiddenCompileOutput
    )
    if(isForbiddenHeaderAccepted)
        message(FATAL_ERROR
            "Installed SDK exposes a private header: ${headerName}"
        )
    endif()
    string(FIND "${forbiddenCompileOutput}" "C1083" missingHeaderIndex)
    if(missingHeaderIndex EQUAL -1)
        message(FATAL_ERROR
            "Private-header probe failed for an unrelated reason:\n"
            "${forbiddenCompileOutput}"
        )
    endif()
endfunction()
SetForbiddenHeader(Data/DataManager.h)
SetForbiddenHeader(Host/HostViewRuntimeRegistry.h)
SetForbiddenHeader(Host/Internal/HostLoadActivationRequest.h)
SetForbiddenHeader(Render/Contracts/SharedUploadContext.h)
SetForbiddenHeader(MVVCVTK/API/Render/Contracts/SharedUploadContext.h)
# API-only 消费者在任何 Feature 组合下都不能解析 SPI 头。
SetForbiddenHeader(Host/HostFeature.h)
SetForbiddenHeader(SPI/Host/HostFeature.h)
SetForbiddenHeader(Data/DataPayloads.h)
SetForbiddenHeader(Data/DataTransactionTypes.h)
SetForbiddenHeader(Render/Strategies/SliceStrategy.h)
SetForbiddenHeader(Render/Support/FeatureOverlayBase.h)
if(MVVCVTK_PROBE_CROP)
    SetForbiddenHeader(Algorithms/CropAlgorithm.h)
endif()
if(MVVCVTK_PROBE_GAP)
    SetForbiddenHeader(Services/GapAnalysisService.h)
endif()
if(MVVCVTK_PROBE_METROLOGY)
    SetForbiddenHeader(AlignmentSolver.h)
    SetForbiddenHeader(AlignmentMeshQuery.h)
    SetForbiddenHeader(MVVCVTK/API/Features/MetrologyAlignment/AlignmentSolver.h)
    SetForbiddenHeader(MVVCVTK/API/Features/MetrologyAlignment/AlignmentMeshQuery.h)
endif()
'@

    $mainContent = @'
#include "MVVCVTK/API/Host/VtkAppHostSession.h"
#include "MVVCVTK/API/Host/HostFeatureEntry.h"
#include "MVVCVTK/API/Host/Types/HostRequestTypes.h"
#include <opencv2/core/utility.hpp>
#if MVVCVTK_PROBE_METROLOGY
#include "MVVCVTK/API/Features/MetrologyAlignment/Host/MetrologyAlignmentHostFeature.h"
#endif

#if MVVCVTK_PROBE_CROP
#include "MVVCVTK/API/Features/OrthogonalCrop/Host/CropHostFeature.h"
#endif
#if MVVCVTK_PROBE_GAP
#include "MVVCVTK/API/Features/GapAnalysis/Host/GapHostFeature.h"
#endif

#include <memory>
#include <string_view>
#include "MVVCVTK/API/Interaction/InteractionController.h"
#include "MVVCVTK/API/Interaction/ViewNavigation.h"
#include <cmath>

class CleanRoomNavigation final:public ViewNavigation {
public:
    ZoomRequest BuildZoom(const NavigationInput& input,const NavigationContext& context) const override {
        auto request=ViewNavigation::BuildZoom(input,context);
        if(context.crosshairWorld)request.anchor=ZoomAnchor::WorldPoint(*context.crosshairWorld);
        request.factor*=request.factor;
        return request;
    }
};

int main()
{
    if (cv::getBuildInformation().empty()) {
        return 5;
    }

    auto customNavigation=std::make_shared<CleanRoomNavigation>();
    auto navigationOptions=customNavigation->GetOptions();navigationOptions.zoom.wheelFactorPerStep=1.08;
    if(customNavigation->SetOptions(navigationOptions)!=NavigationStatus::Applied
        ||customNavigation->ZoomBy(1.2)!=NavigationStatus::Unbound)return 8;
    HostSessionConfig navigationConfig;HostRenderViewConfig navigationView;
    navigationView.id="navigation-probe";navigationView.role=HostRenderViewRole::Primary3D;
    navigationConfig.renderViews={navigationView};
    VtkAppHostSession navigationSession{std::move(navigationConfig)};
    if(!navigationSession.BuildSession())return 9;
    auto interaction=navigationSession.GetInteractionController();
    if(!interaction||!interaction->GetNavigation("navigation-probe")||interaction->GetNavigation("missing"))return 10;
    if(interaction->SetNavigation("navigation-probe",customNavigation)!=NavigationStatus::Applied)return 11;
    BindingPatch bindings;bindings.Disable("navigation.camera.zoom.forward");
    if(!interaction->ApplyBindings(bindings).GetIsSucceeded())return 12;
    if(customNavigation->ZoomBy(1.2)!=NavigationStatus::Applied)return 13;
    ActionContext navigationAction;navigationAction.viewId="navigation-probe";
    navigationAction.input.isWheel=true;navigationAction.input.wheelDelta=1;
    if(interaction->Trigger("navigation.zoom",navigationAction).GetFinalStatus()!=ActionFinalStatus::Completed)return 14;
    const auto navigationState=customNavigation->GetState();
    if(!navigationState||std::abs(navigationState->zoomRatio-1.2*1.08*1.08)>1e-9)return 15;
    if(!navigationSession.Stop()||customNavigation->ZoomBy(1.2)!=NavigationStatus::Unbound)return 16;
    VtkAppHostSession session{ HostSessionConfig{} };
    if (!session.GetIsStopped() || session.SendUpdates() || session.SendRender()) {
        return 1;
    }

    const HostViewTarget sceneTarget{};
    if (session.GetSceneViewState(sceneTarget)
        || !session.GetSceneViewStates().empty()) {
        return 6;
    }

    HostViewSetRequest viewRequest{};
    HostVolumeTransferFunction volumeTransferFunction{};
    volumeTransferFunction.colorNodes = {
        { -1000.0, 0.0, 0.0, 0.0 },
        { 3000.0, 1.0, 1.0, 1.0 }
    };
    volumeTransferFunction.opacityNodes = {
        { -1000.0, 0.0 },
        { 3000.0, 1.0 }
    };
    viewRequest.volumeTransferFunction = volumeTransferFunction;
    viewRequest.volumeQuality = HostVolumeQuality::High;
    if (!viewRequest.volumeTransferFunction
        || !viewRequest.volumeQuality
        || *viewRequest.volumeQuality != HostVolumeQuality::High
        || viewRequest.volumeTransferFunction->colorNodes.size() != 2) {
        return 4;
    }

#if MVVCVTK_PROBE_CROP
    const std::shared_ptr<HostFeatureEntry> crop =
        std::make_shared<CropHostFeature>();
    if (!crop || crop->GetFeatureId()
            != std::string_view{ "OrthogonalCrop" }) {
        return 2;
    }
    // 普通上位机只经身份基类挂接；未构建会话时结果为 false，不作为失败条件。
    (void)session.AttachFeature(crop);
    (void)session.DetachFeature(*crop);
#endif

#if MVVCVTK_PROBE_METROLOGY
    const std::shared_ptr<HostFeatureEntry> metrology =
        std::make_shared<MetrologyAlignmentHostFeature>(AlignmentConfig{});
    if (!metrology || metrology->GetFeatureId() != std::string_view{"metrology-alignment"}) return 7;
    (void)session.AttachFeature(metrology);
    (void)session.DetachFeature(*metrology);
#endif

#if MVVCVTK_PROBE_GAP
    const auto gap =
        std::make_shared<GapHostFeature>(GapHostConfig{});
    if (!gap || gap->GetFeatureId()
            != std::string_view{ "GapAnalysis" }) {
        return 3;
    }
    (void)session.AttachFeature(gap);
    (void)session.DetachFeature(*gap);
    // 安装态必须实际链接新增 reader/选择入口；无 Host 时保持 Unavailable 契约。
    if(gap->GetResultReader({}))return 17;
    GapHostRequest selection;selection.action=GapHostAction::SelectObject;
    selection.selection=GapObjectSelection{};
    if(gap->SendRequest(selection).status!=GapAdmissionStatus::Unavailable)return 18;
    GapHostRequest picking;picking.action=GapHostAction::SetObjectPicking;picking.isObjectPickingEnabled=false;
    if(gap->SendRequest(picking).status!=GapAdmissionStatus::Unavailable)return 19;
#endif

    return 0;
}
'@

    $spiContent = @'
#include "MVVCVTK/API/Host/VtkAppHostSession.h"
#include "MVVCVTK/API/Host/HostFeatureEntry.h"
#include "MVVCVTK/SPI/Host/HostFeature.h"

#include <memory>
#include <string_view>

class CleanRoomFeature final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override
    {
        return "CleanRoomFeature";
    }
    bool AttachHost(const HostFeatureContext&) override { return true; }
    bool DetachHost() override { return true; }
    bool OnHostTick() override { return true; }
};

int main()
{
    auto plugin = std::make_shared<CleanRoomFeature>();
    std::shared_ptr<HostFeatureEntry> entry = plugin;
    VtkAppHostSession session{ HostSessionConfig{} };
    (void)session.AttachFeature(plugin);
    (void)session.DetachFeature(*plugin);
    return entry && entry->GetFeatureId()
        == std::string_view{ "CleanRoomFeature" } ? 0 : 1;
}
'@

    Set-Utf8File (Join-Path $sourceRoot 'CMakeLists.txt') $cmakeContent
    Set-Utf8File (Join-Path $sourceRoot 'main-api.cpp') $mainContent
    Set-Utf8File (Join-Path $sourceRoot 'main-spi.cpp') $spiContent
    Set-Utf8File (Join-Path $sourceRoot 'MetrologySdkPipeline.cpp') ([IO.File]::ReadAllText(
        (Join-Path $repoRoot 'test/SdkBoundary/MetrologySdkPipeline.cpp'), [Text.Encoding]::UTF8))
    $null = @(Get-SafeTreeItems $sourceRoot)
}

function Get-PackageRevision([string]$repoRoot)
{
    $gitStatus = @(& $script:gitPath -C $repoRoot status --porcelain)
    if ($LASTEXITCODE -ne 0) {
        throw 'Cannot inspect the SDK source state.'
    }
    $dateVersion = Get-Date -Format 'yyyy.MM.dd'
    if ($gitStatus.Count -eq 0) {
        $gitShort = [string]::Join(
            '',
            (& $script:gitPath -C $repoRoot rev-parse --short=12 HEAD))
        if ($LASTEXITCODE -ne 0) {
            throw 'Cannot resolve the SDK source commit.'
        }
        return "$dateVersion-git.$gitShort"
    }
    return "$dateVersion-rev.$(Get-Date -Format 'HHmmss')"
}

function Get-BuildInfo([string]$buildRoot)
{
    $buildInfoPath = Join-Path $buildRoot 'MVVCVTKBuildInfo.json'
    if (-not [IO.File]::Exists($buildInfoPath)) {
        throw "Cannot locate CMake build information: $buildInfoPath"
    }
    $buildInfo = Get-Content -LiteralPath $buildInfoPath -Raw |
        ConvertFrom-Json
    if ([version]$buildInfo.cmakeVersion -lt [version]'4.2' -or
        $buildInfo.generator -ne 'Visual Studio 18 2026' -or
        $buildInfo.generatorToolset -ne 'v145,host=x64' -or
        $buildInfo.compilerId -ne 'MSVC' -or
        $buildInfo.msvcToolsetVersion -ne '145' -or
        $buildInfo.msvcVersion -notmatch '^195\d$' -or
        $buildInfo.compilerVersion -notmatch '^19\.5\d\.' -or
        $buildInfo.windowsSdkVersion -notmatch '^10\.0\.' -or
        $buildInfo.releaseInstructionSet -ne 'AVX2') {
        throw 'CMake build information does not match the fixed SDK toolchain.'
    }
    $match = [regex]::Match(
        [string]$buildInfo.compilerPath,
        'Tools[/\\]MSVC[/\\]([^/\\]+)[/\\]bin')
    if (-not $match.Success) {
        throw 'Cannot resolve the MSVC tools version from the configured compiler.'
    }
    Add-Member -InputObject $buildInfo -NotePropertyName msvcToolsVersion `
        -NotePropertyValue $match.Groups[1].Value
    return $buildInfo
}

function Clear-BuildEnv()
{
    $exactNames = @(
        'CC', 'CXX', 'RC',
        'CL', '_CL_', 'LINK', '_LINK_', 'INCLUDE', 'LIB', 'LIBPATH',
        'CMAKE_PREFIX_PATH', 'CMAKE_TOOLCHAIN_FILE', 'CMAKE_GENERATOR',
        'CMAKE_GENERATOR_INSTANCE', 'CMAKE_GENERATOR_PLATFORM',
        'CMAKE_GENERATOR_TOOLSET', 'CMAKE_BUILD_TYPE',
        'DirectoryBuildPropsPath', 'DirectoryBuildTargetsPath',
        'ImportDirectoryBuildProps', 'ImportDirectoryBuildTargets',
        'MSBuildProjectExtensionsPath', 'VCTargetsPath',
        'VSINSTALLDIR', 'VCINSTALLDIR', 'VCToolsInstallDir',
        'VCToolsVersion', 'WindowsSdkDir', 'WindowsSDKVersion',
        'UniversalCRTSdkDir', 'UCRTVersion', 'VSCMD_ARG_TGT_ARCH',
        'QTDIR', 'QT_PLUGIN_PATH'
    )
    foreach ($name in $exactNames) {
        $item = Get-Item -LiteralPath "Env:$name" `
            -ErrorAction SilentlyContinue
        if ($null -ne $item -and
            -not [string]::IsNullOrEmpty([string]$item.Value)) {
            Remove-Item -LiteralPath "Env:$name"
        }
    }
    foreach ($item in (Get-ChildItem Env:)) {
        if ($item.Name -match
            '^(CMAKE_PROJECT_|CMAKE_FIND_|MVVCVTK_|QMAKE_|VCPKG_)' -and
            -not [string]::IsNullOrEmpty([string]$item.Value)) {
            Remove-Item -LiteralPath "Env:$($item.Name)" `
                -ErrorAction SilentlyContinue
        }
    }
}

function Get-RuntimeDirs([string]$depsRoot)
{
    return @(
        (Join-Path $depsRoot 'official\opencv\x64\vc16\bin')
        (Join-Path $depsRoot 'official\vtk\bin')
    )
}

function Start-RuntimeExecutable(
    [string]$executable,
    [string]$depsRoot,
    [string]$configuration,
    [bool]$isGapEnabled,
    [string[]]$executableArguments = @())
{
    $oldPath = $env:PATH
    $hasPluginPath = Test-Path -LiteralPath Env:QT_PLUGIN_PATH
    $oldPluginPath = $env:QT_PLUGIN_PATH
    $hasGapRuntime = Test-Path -LiteralPath Env:MVVCVTK_GAP_RUNTIME_DIR
    $oldGapRuntime = $env:MVVCVTK_GAP_RUNTIME_DIR
    $oldLocation = (Get-Location).Path
    try {
        $systemPath = @(
            (Join-Path $env:SystemRoot 'System32')
            $env:SystemRoot
        )
        $env:PATH = (@(Get-RuntimeDirs $depsRoot) +
                $systemPath) -join ';'
        if ($isGapEnabled) {
            $gapRuntime = [IO.Path]::GetFullPath(
                (Join-Path $depsRoot `
                    "third_party\defx\bin\$configuration"))
            if (-not [IO.Directory]::Exists($gapRuntime)) {
                throw "Gap runtime directory is missing: $gapRuntime"
            }
            $env:MVVCVTK_GAP_RUNTIME_DIR = $gapRuntime
        }
        else {
            Remove-Item -LiteralPath Env:MVVCVTK_GAP_RUNTIME_DIR `
                -ErrorAction SilentlyContinue
        }
        if (-not [string]::IsNullOrEmpty($oldPluginPath)) {
            Remove-Item -LiteralPath Env:QT_PLUGIN_PATH
        }
        Set-Location -LiteralPath (Split-Path -Parent $executable)
        Start-Command $executable $executableArguments
    }
    finally {
        try {
            $env:PATH = $oldPath
            if (-not $hasPluginPath) {
                Remove-Item -LiteralPath Env:QT_PLUGIN_PATH `
                    -ErrorAction SilentlyContinue
            }
            elseif (-not [string]::IsNullOrEmpty($oldPluginPath)) {
                $env:QT_PLUGIN_PATH = $oldPluginPath
            }
            if (-not $hasGapRuntime) {
                Remove-Item -LiteralPath Env:MVVCVTK_GAP_RUNTIME_DIR `
                    -ErrorAction SilentlyContinue
            }
            else {
                $env:MVVCVTK_GAP_RUNTIME_DIR = $oldGapRuntime
            }
        }
        finally {
            Set-Location -LiteralPath $oldLocation
        }
    }
}

function Assert-CleanRoomApiOnlyDependencies(
    [string]$dependencyRoot,
    [string]$requiredDependencyFile = '')
{
    if (-not [IO.Directory]::Exists($dependencyRoot)) {
        throw "Clean-room source dependency directory is missing: $dependencyRoot"
    }
    $dependencyFiles = @(
        Get-ChildItem -LiteralPath $dependencyRoot -Recurse -File `
            -Filter '*.json' -Force
    )
    if ($dependencyFiles.Count -eq 0) {
        throw "Clean-room source dependency scan found no translation units: $dependencyRoot"
    }
    if (-not [string]::IsNullOrWhiteSpace($requiredDependencyFile)) {
        $requiredDependency = @(
            $dependencyFiles | Where-Object {
                $_.Name -ieq $requiredDependencyFile
            }
        )
        if ($requiredDependency.Count -eq 0) {
            throw ("Clean-room dependency scan is missing the required " +
                "translation unit '$requiredDependencyFile': $dependencyRoot")
        }
    }
    $spiHits = [Collections.Generic.List[string]]::new()
    foreach ($dependencyFile in $dependencyFiles) {
        $dependencyJson = Get-Content -LiteralPath $dependencyFile.FullName `
            -Raw | ConvertFrom-Json
        foreach ($includePath in @($dependencyJson.Data.Includes)) {
            $includeText = [string]$includePath
            if ([string]::IsNullOrWhiteSpace($includeText)) { continue }
            $normalizedInclude = $includeText.Replace('\', '/')
            if ($normalizedInclude.IndexOf(
                    'MVVCVTK/SPI/',
                    [StringComparison]::OrdinalIgnoreCase) -ge 0) {
                $spiHits.Add("$($dependencyFile.FullName): $includeText")
            }
        }
    }
    if ($spiHits.Count -ne 0) {
        throw ("Clean-room API-only dependencies include MVVCVTK/SPI headers " +
            "($($spiHits.Count) hits): $($spiHits -join '; ')")
    }
    Write-Output ("Clean-room API-only dependency scan: " +
        "$($dependencyFiles.Count) TUs, 0 MVVCVTK/SPI/ includes: " +
        "$dependencyRoot")
}

function Start-CleanRoomProbe(
    [string]$verifyBase,
    [string]$stage,
    [string]$productBuildRoot)
{
    $probeRoot = Join-Path $verifyBase 'cmake'
    Assert-SafeVerifyRoot $repoRoot $verifyBase
    Clear-SafeDirectory $verifyBase $probeRoot
    $sourceRoot = Join-Path $probeRoot 'src'
    Build-CleanRoomSource $sourceRoot
    $probeCases = @(
        [ordered]@{ name = 'host'; crop = 'OFF'; gap = 'OFF'; metrology = 'OFF' }
        [ordered]@{ name = 'host-crop'; crop = 'ON'; gap = 'OFF'; metrology = 'OFF' }
        [ordered]@{ name = 'host-gap'; crop = 'OFF'; gap = 'ON'; metrology = 'OFF' }
        [ordered]@{ name = 'host-crop-gap'; crop = 'ON'; gap = 'ON'; metrology = 'OFF' }
        [ordered]@{ name = 'host-metrology'; crop = 'OFF'; gap = 'OFF'; metrology = 'ON' }
        [ordered]@{ name = 'host-crop-metrology'; crop = 'ON'; gap = 'OFF'; metrology = 'ON' }
        [ordered]@{ name = 'host-gap-metrology'; crop = 'OFF'; gap = 'ON'; metrology = 'ON' }
        [ordered]@{ name = 'host-crop-gap-metrology'; crop = 'ON'; gap = 'ON'; metrology = 'ON' }
    )
    foreach ($probeCase in $probeCases) {
        $caseBuildRoot = Join-Path $probeRoot "build-$($probeCase.name)"
        Start-Command $script:cmakePath @(
            '-S', $sourceRoot,
            '-B', $caseBuildRoot,
            '-G', 'Visual Studio 18 2026',
            '-A', 'x64',
            '-T', 'v145,host=x64',
            "-DCMAKE_PREFIX_PATH=$stage",
            "-DMVVCVTK_VERIFY_SURFACE_FILE=$(Join-Path $productBuildRoot 'MVVCVTKHeaderSurface.txt')",
            "-DMVVCVTK_PROBE_CROP=$($probeCase.crop)",
            "-DMVVCVTK_PROBE_GAP=$($probeCase.gap)",
            "-DMVVCVTK_PROBE_METROLOGY=$($probeCase.metrology)"
            "-DMVVCVTK_VERIFY_METROLOGY_MESH=$MetrologyMesh"
        )
        foreach ($configuration in @('Debug', 'Release')) {
            Start-Command $script:cmakePath @(
                '--build', $caseBuildRoot,
                '--config', $configuration,
                '--', '/nr:false', '/m:6'
            )
            Start-RuntimeExecutable (
                Join-Path $caseBuildRoot `
                    "$configuration\mvvcvtk_api_only_consumer.exe") (
                Join-Path $stage 'deps') $configuration (
                $probeCase.gap -eq 'ON')
            Start-RuntimeExecutable (
                Join-Path $caseBuildRoot `
                    "$configuration\mvvcvtk_spi_extension_probe.exe") (
                Join-Path $stage 'deps') $configuration (
                $probeCase.gap -eq 'ON')
            if ($probeCase.metrology -eq 'ON' -and -not [string]::IsNullOrWhiteSpace($MetrologyMesh)) {
                Start-RuntimeExecutable (Join-Path $caseBuildRoot "$configuration\mvvcvtk_metrology_sdk_pipeline.exe") (
                    Join-Path $stage 'deps') $configuration ($probeCase.gap -eq 'ON') @($MetrologyMesh, $MetrologyMeshSha256)
            }
            Assert-CleanRoomApiOnlyDependencies (
                Join-Path $caseBuildRoot "source-dependencies\$configuration\api") `
                'main-api.cpp.json'
            if ($probeCase.metrology -eq 'ON' -and
                -not [string]::IsNullOrWhiteSpace($MetrologyMesh)) {
                Assert-CleanRoomApiOnlyDependencies (
                    Join-Path $caseBuildRoot "source-dependencies\$configuration\metrology") `
                    'metrologysdkpipeline.cpp.json'
            }
        }
    }
}

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if ([string]::IsNullOrWhiteSpace($MetrologyMesh)) {
    $MetrologyMesh = ''
    $MetrologyMeshSha256 = ''
}
else {
    $MetrologyMesh = [IO.Path]::GetFullPath($MetrologyMesh)
    if (-not [IO.File]::Exists($MetrologyMesh)) { throw "Metrology mesh input is missing: $MetrologyMesh" }
    Get-SafeAncestors $MetrologyMesh
    $actualMeshSha256 = (Get-FileHash -LiteralPath $MetrologyMesh -Algorithm SHA256).Hash.ToLowerInvariant()
    if ([string]::IsNullOrWhiteSpace($MetrologyMeshSha256)) { $MetrologyMeshSha256 = $actualMeshSha256 }
    if ($MetrologyMeshSha256 -notmatch '^[0-9a-fA-F]{64}$' -or $actualMeshSha256 -ne $MetrologyMeshSha256) {
        throw 'Frozen Metrology mesh SHA256 does not match the input.'
    }
    $MetrologyMeshSha256 = $MetrologyMeshSha256.ToLowerInvariant()
    Write-Output "Frozen Metrology mesh: $MetrologyMesh SHA256=$MetrologyMeshSha256"
}
$releasePreset = if ($SkipTests) { 'vs2026-sdk-products-x64' } else { 'vs2026-sdk-tested-x64' }
if ([string]::IsNullOrWhiteSpace($Preset)) {
    $Preset = $releasePreset
}
elseif ($Preset -cne $releasePreset) {
    throw "SDK build requires preset $releasePreset for -SkipTests=$SkipTests."
}
$buildRoot = Get-PresetBinaryDir $repoRoot $Preset
if ($buildRoot -eq $repoRoot -or -not (Get-IsPathWithin $repoRoot $buildRoot)) {
    throw "SDK preset binaryDir must belong to this worktree: $buildRoot"
}
Get-SafeAncestors $buildRoot
$outputBase = Join-Path $repoRoot 'out'
if (-not [string]::IsNullOrWhiteSpace($OutputRoot)) {
    $outputBase = [IO.Path]::GetFullPath($OutputRoot)
    Assert-SafeVerifyRoot $repoRoot $outputBase
    $buildRoot = Join-Path $outputBase "build\$Preset"
    Get-SafeAncestors $buildRoot
}
$stageBase = Join-Path $outputBase 'stage'
$verifyBase = if ([string]::IsNullOrWhiteSpace($VerifyRoot)) {
    Join-Path (Split-Path -Parent $repoRoot) 'MVVCVTK-sdk-verify'
}
else {
    # 并行工作树显式隔离 clean-room；不改变 SDK stage/ZIP 的闭包。
    [IO.Path]::GetFullPath($VerifyRoot)
}
Assert-SafeVerifyRoot $repoRoot $verifyBase
$packageRoot = Join-Path $outputBase 'packages'
if ([string]::IsNullOrWhiteSpace($DepsRoot)) {
    $DepsRoot = Join-Path $repoRoot 'deps\official'
}
$depsRootPath = [IO.Path]::GetFullPath($DepsRoot)
if (-not [IO.Directory]::Exists($depsRootPath)) {
    throw "Dependency bundle is missing: $depsRootPath"
}
Get-SafeAncestors $depsRootPath
if ([string]::IsNullOrWhiteSpace($DefXRoot)) {
    $DefXRoot = Join-Path $repoRoot 'deps\third_party\defx'
}
$defxRootPath = [IO.Path]::GetFullPath($DefXRoot)
foreach ($defxArtifact in @(
        'include\DefXAnalysisService.h',
        'include\DefXTypes.h',
        'bin\Debug\DefXAnalysis.dll',
        'lib\Debug\DefXAnalysis.lib',
        'bin\Release\DefXAnalysis.dll',
        'lib\Release\DefXAnalysis.lib')) {
    $artifactPath = Join-Path $defxRootPath $defxArtifact
    if (-not [IO.File]::Exists($artifactPath)) {
        throw "DefX artifact is missing: $artifactPath"
    }
    Get-SafeAncestors $artifactPath
}
$script:cmakePath = (Get-Command cmake.exe -CommandType Application `
        -ErrorAction Stop).Source
$script:gitPath = (Get-Command git.exe -CommandType Application `
        -ErrorAction Stop).Source
$script:robocopyPath = (Get-Command robocopy.exe -CommandType Application `
        -ErrorAction Stop).Source
$ctestPath = Join-Path (
    Split-Path -Parent $script:cmakePath) 'ctest.exe'
$powerShellPath = (Get-Command powershell.exe -CommandType Application `
        -ErrorAction Stop).Source

if ([string]::IsNullOrWhiteSpace($PackageRevision)) {
    $PackageRevision = Get-PackageRevision $repoRoot
}
if (-not [regex]::IsMatch(
        $PackageRevision,
        '^\d{4}\.\d{2}\.\d{2}-(git\.[0-9a-fA-F]{7,40}|rev\.\d+)$')) {
    throw "Unsafe package revision: $PackageRevision"
}
$directoryVersion = "$PackageRevision-win-x64"
$stage = Join-Path $stageBase $directoryVersion
$archiveName = "MVVCVTK-SDK-$directoryVersion.zip"

$processEnv = Get-ProcessEnv
$originalLocation = (Get-Location).Path
if ((Get-IsPathWithin $stage $originalLocation) -or
    (Get-IsPathWithin (Join-Path $verifyBase 'cmake') $originalLocation)) {
    throw "The caller location would be removed by this SDK build: $originalLocation"
}
try {
    Set-Location -LiteralPath $repoRoot
    Clear-BuildEnv
    $env:MSBUILDDISABLENODEREUSE = '1'
    $configure = @('--preset', $Preset, '-B', $buildRoot,
        "-DMVVCVTK_DEPS_ROOT=$depsRootPath", "-DMVVCVTK_DEFX_ROOT=$defxRootPath",
        "-DMVVCVTK_METROLOGY_SDK_MESH=$MetrologyMesh", "-DMVVCVTK_METROLOGY_SDK_MESH_SHA256=$MetrologyMeshSha256")
    Start-Command $script:cmakePath $configure
    $null = Get-BuildInfo $buildRoot
    foreach ($configuration in @('Debug', 'Release')) {
        if ($SkipTests) {
            Start-Command $script:cmakePath @(
                '--build', $buildRoot,
                '--config', $configuration,
                '--target',
                'mvvcvtk_host',
                'orthogonal_crop',
                'gap_analysis',
                'metrology_alignment',
                '--', '/nr:false', '/m:6'
            )
        }
        else {
            Start-Command $script:cmakePath @(
                '--build', $buildRoot,
                '--config', $configuration,
                '--', '/nr:false', '/m:6'
            )
        }
        if (-not $SkipTests) {
            Start-Command $ctestPath @(
                '--test-dir', $buildRoot,
                '-C', $configuration,
                '--output-on-failure'
            )
        }
    }

    Get-SafeAncestors (Split-Path -Parent $stageBase)
    [IO.Directory]::CreateDirectory($stageBase) | Out-Null
    Get-SafeAncestors $stageBase
    Clear-SafeDirectory $stageBase $stage
    foreach ($configuration in @('Debug', 'Release')) {
        Start-Command $script:cmakePath @(
            '--install', $buildRoot,
            '--config', $configuration,
            '--prefix', $stage
        )
    }
    Build-SdkDependencies $depsRootPath (Join-Path $stage 'deps\official')

    Start-Command $powerShellPath @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', (Join-Path $repoRoot 'tools\release\Test-MVVCVTKSdk.ps1'),
        '-Stage', $stage,
        '-RepoRoot', $repoRoot,
        '-BuildRoot', $buildRoot
    )

    if (-not $SkipCleanRoom) {
        Get-SafeAncestors (Split-Path -Parent $verifyBase)
        [IO.Directory]::CreateDirectory($verifyBase) | Out-Null
        Get-SafeAncestors $verifyBase
        Clear-BuildEnv
        Start-CleanRoomProbe $verifyBase $stage $buildRoot
    }

    Start-Command $powerShellPath @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', (Join-Path $repoRoot 'tools\release\Pack-MVVCVTKSdk.ps1'),
        '-Stage', $stage,
        '-PackageRoot', $packageRoot,
        '-ArchiveName', $archiveName
    )

    Write-Host "MVVCVTK SDK stage: $stage"
    Write-Host "MVVCVTK SDK package directory: $packageRoot"
    if ([string]::IsNullOrWhiteSpace($MetrologyMesh)) {
        Write-Host 'Real C3 VTP validation: NOT_RUN (未执行; -MetrologyMesh not provided).'
    }
    elseif ($SkipTests -and $SkipCleanRoom) {
        Write-Host 'Real C3 VTP validation: NOT_RUN (未执行; -SkipTests and -SkipCleanRoom).'
    }
    else {
        Write-Host 'Real C3 VTP validation: PASS.'
    }
}
finally {
    try {
        Reset-ProcessEnv $processEnv
    }
    finally {
        Set-Location -LiteralPath $originalLocation
    }
}
