[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Stage,

    [Parameter(Mandatory = $true)]
    [string]$RepoRoot,

    [Parameter(Mandatory = $true)]
    [string]$BuildRoot
)

$ErrorActionPreference = 'Stop'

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

function Get-RelativePath(
    [string]$root,
    [string]$path)
{
    $rootPath = [IO.Path]::GetFullPath($root)
    $filePath = [IO.Path]::GetFullPath($path)
    $prefix = $rootPath
    if (-not $prefix.EndsWith(
        [string][IO.Path]::DirectorySeparatorChar)) {
        $prefix += [IO.Path]::DirectorySeparatorChar
    }
    if (-not $filePath.StartsWith(
        $prefix,
        [StringComparison]::OrdinalIgnoreCase)) {
        throw "Path is outside its declared root: $filePath"
    }
    return $filePath.Substring($prefix.Length).Replace('\', '/')
}

function Get-SafePath(
    [string]$root,
    [string]$relativePath)
{
    if ([string]::IsNullOrWhiteSpace($relativePath) -or
        [IO.Path]::IsPathRooted($relativePath) -or
        $relativePath.Contains('\') -or
        $relativePath.Contains(':') -or
        $relativePath.Contains([char]0)) {
        throw "Unsafe SDK path: $relativePath"
    }
    $segments = @($relativePath.Split('/'))
    if (@($segments | Where-Object {
            $_ -eq '' -or $_ -eq '.' -or $_ -eq '..'
        }).Count -ne 0) {
        throw "Unsafe SDK path: $relativePath"
    }
    $rootPath = [IO.Path]::GetFullPath($root)
    $prefix = $rootPath
    if (-not $prefix.EndsWith(
        [string][IO.Path]::DirectorySeparatorChar)) {
        $prefix += [IO.Path]::DirectorySeparatorChar
    }
    $fullPath = [IO.Path]::GetFullPath(
        (Join-Path $rootPath $relativePath))
    if (-not $fullPath.StartsWith(
        $prefix,
        [StringComparison]::OrdinalIgnoreCase)) {
        throw "SDK path escapes its root: $relativePath"
    }
    return $fullPath
}

function Get-HeaderSurface(
    [string]$buildRoot,
    [string]$stageRoot)
{
    $surfacePath = Join-Path $buildRoot 'MVVCVTKHeaderSurface.txt'
    if (-not [IO.File]::Exists($surfacePath)) {
        throw "Build-tree header surface metadata is missing: $surfacePath"
    }
    Get-SafeAncestors $surfacePath
    $allowedCategories = @(
        'HostAPI', 'HostSupport',
        'FeatureSPI', 'FeatureSupport',
        'OrthogonalCrop', 'GapAnalysis', 'MetrologyAlignment'
    )
    $seenEntries = [Collections.Generic.HashSet[string]]::new(
        [StringComparer]::OrdinalIgnoreCase)
    $entries = @(
        foreach ($line in (Get-Content -LiteralPath $surfacePath)) {
            $match = [regex]::Match($line, '^([^|]+)\|([^|]+)$')
            if (-not $match.Success) {
                throw "Invalid SDK header surface entry: $line"
            }
            $category = $match.Groups[1].Value
            $headerPath = $match.Groups[2].Value
            $null = Get-SafePath $stageRoot "include/$headerPath"
            if ($category -notin $allowedCategories -or
                $headerPath -cnotmatch '^MVVCVTK/(API|SPI)/.+\.h$' -or
                -not $seenEntries.Add("$category|$headerPath")) {
                throw "Unsafe or duplicate SDK header surface entry: $line"
            }
            [pscustomobject]@{
                category = $category
                path = $headerPath
            }
        }
    )
    if ($entries.Count -eq 0) {
        throw 'SDK header surface metadata is empty.'
    }
    return $entries
}

function Set-SdkIncludeLayout([string]$includeRoot)
{
    $includeItems = @(Get-ChildItem -LiteralPath $includeRoot -Force)
    $includeEntries = @($includeItems.Name | Sort-Object)
    if (($includeEntries -join '|') -cne 'MVVCVTK' -or
        @($includeItems | Where-Object { -not $_.PSIsContainer }).Count -ne 0) {
        throw 'SDK include root must contain only the MVVCVTK directory.'
    }

    $surfaceRoot = Join-Path $includeRoot 'MVVCVTK'
    $surfaceItems = @(Get-ChildItem -LiteralPath $surfaceRoot -Force)
    $surfaceEntries = @($surfaceItems.Name | Sort-Object)
    if (($surfaceEntries -join '|') -cne 'API|SPI' -or
        @($surfaceItems | Where-Object { -not $_.PSIsContainer }).Count -ne 0) {
        throw 'MVVCVTK SDK headers must be partitioned into API and SPI.'
    }
}

$stageRoot = [IO.Path]::GetFullPath($Stage)
$null = @(Get-SafeTreeItems $stageRoot)

$buildInfoPath = Join-Path $BuildRoot 'MVVCVTKBuildInfo.json'
if (-not [IO.File]::Exists($buildInfoPath)) {
    throw "CMake build information is missing: $buildInfoPath"
}
$buildInfo = Get-Content -LiteralPath $buildInfoPath -Raw |
    ConvertFrom-Json
$toolsMatch = [regex]::Match(
    [string]$buildInfo.compilerPath,
    'Tools[/\\]MSVC[/\\]([^/\\]+)[/\\]bin')
if (-not $toolsMatch.Success -or
    [version]$buildInfo.cmakeVersion -lt [version]'4.2' -or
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

$headerSurface = @(Get-HeaderSurface $BuildRoot $stageRoot)
$expectedHeaders = @($headerSurface.path | Sort-Object -Unique)
# 终局公开头面固定为 22 个 API + 12 个 SPI；任何漂移都必须重新评审发布契约。
$apiHeaderCount = @(
    $expectedHeaders | Where-Object { $_ -like 'MVVCVTK/API/*' }
).Count
$spiHeaderCount = @(
    $expectedHeaders | Where-Object { $_ -like 'MVVCVTK/SPI/*' }
).Count
if ($expectedHeaders.Count -ne 34 -or $apiHeaderCount -ne 22 -or
    $spiHeaderCount -ne 12) {
    throw ('SDK public header surface must be 34 headers (22 API + 12 SPI); ' +
        "actual total=$($expectedHeaders.Count) api=$apiHeaderCount " +
        "spi=$spiHeaderCount.")
}
$includeRoot = Join-Path $stageRoot 'include'
Set-SdkIncludeLayout $includeRoot
$actualHeaders = @(
    Get-ChildItem -LiteralPath $includeRoot -Recurse -File |
        ForEach-Object { Get-RelativePath $includeRoot $_.FullName } |
        Sort-Object
)
$expectedHeaderDiff = @(Compare-Object `
        -CaseSensitive `
        -ReferenceObject ($expectedHeaders | Sort-Object) `
        -DifferenceObject $actualHeaders)
if ($actualHeaders.Count -ne $expectedHeaders.Count -or
    $expectedHeaderDiff.Count -ne 0) {
    throw 'SDK public header closure mismatch.'
}

$expectedLibraries = @(
    'Debug/GapAnalysis.lib'
    'Debug/MVVCVTKHost.lib'
    'Debug/MetrologyAlignment.lib'
    'Debug/OrthogonalCrop.lib'
    'Release/GapAnalysis.lib'
    'Release/MVVCVTKHost.lib'
    'Release/MetrologyAlignment.lib'
    'Release/OrthogonalCrop.lib'
    'cmake/MVVCVTK/MVVCVTKConfig.cmake'
    'cmake/MVVCVTK/MVVCVTKInternalDependencies.cmake'
    'cmake/MVVCVTK/MVVCVTKTargets.cmake'
    'cmake/MVVCVTK/MVVCVTKTargets-debug.cmake'
    'cmake/MVVCVTK/MVVCVTKTargets-release.cmake'
)
$libraryRoot = Join-Path $stageRoot 'lib'
$actualLibraries = @(
    Get-ChildItem -LiteralPath $libraryRoot -Recurse -File -Force |
        ForEach-Object { Get-RelativePath $libraryRoot $_.FullName }
)
if (@(Compare-Object $expectedLibraries $actualLibraries -CaseSensitive).Count -ne 0) {
    throw 'SDK library closure mismatch.'
}

$expectedTopLevel = @(
    'deps'
    'include'
    'lib'
)
$actualTopLevel = @(
    Get-ChildItem -LiteralPath $stageRoot -Force |
        ForEach-Object { $_.Name } |
        Sort-Object
)
if (@(Compare-Object ($expectedTopLevel | Sort-Object) $actualTopLevel).Count -ne 0) {
    throw 'SDK root contains an undeclared compatibility directory or file.'
}

$cmakeMetadataRoot = Join-Path $libraryRoot 'cmake'
if (-not [IO.Directory]::Exists($cmakeMetadataRoot)) {
    throw "Installed CMake metadata directory is missing: $cmakeMetadataRoot"
}
$cmakeMetadata = @(
    Get-ChildItem -LiteralPath $cmakeMetadataRoot -Recurse -File -Force
)
if ($cmakeMetadata.Count -eq 0) {
    throw 'Installed CMake metadata is empty.'
}

$forbiddenRoots = @(
    [IO.Path]::GetFullPath($RepoRoot)
    [IO.Path]::GetFullPath($BuildRoot)
)
foreach ($metadataFile in $cmakeMetadata) {
    $content = Get-Content -LiteralPath $metadataFile.FullName -Raw
    foreach ($forbiddenRoot in $forbiddenRoots) {
        if ($content.IndexOf(
                $forbiddenRoot,
                [StringComparison]::OrdinalIgnoreCase) -ge 0 -or
            $content.IndexOf(
                $forbiddenRoot.Replace('\', '/'),
                [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            throw "Installed CMake metadata contains a build path: $($metadataFile.FullName)"
        }
    }
    foreach ($forbiddenMetadataTerm in @(
            'MVVCVTK::FeatureAPI',
            'MVVCVTK::SDK',
            'MVVCVTKInternal::FeatureSupport',
            'MVVCVTKInternal::OpenCVWorld',
            'MVVCVTKInternal::UIPhantomCalib',
            'MVVCVTKInternal::UIReconstruct3D',
            'MVVCVTKDependencyPolicy',
            'MVVCVTKHeaderSurface',
            'DefX::Analysis',
            'DefXAnalysisService.h',
            'DefXTypes.h',
            'MVVCVTK_DEFX_ROOT')) {
        if ($content.IndexOf(
                $forbiddenMetadataTerm,
                [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            throw "Installed CMake metadata exposes a forbidden contract: $forbiddenMetadataTerm"
        }
    }
}

$depsRoot = Join-Path $stageRoot 'deps'
$expectedDependencies = @('official', 'third_party')
$actualDependencies = @(
    Get-ChildItem -LiteralPath $depsRoot -Force |
        ForEach-Object { $_.Name } |
        Sort-Object
)
if (@(Compare-Object `
        ($expectedDependencies | Sort-Object) $actualDependencies).Count -ne 0) {
    throw 'SDK dependency directory closure mismatch.'
}

$officialRoot = Join-Path $depsRoot 'official'
$thirdPartyRoot = Join-Path $depsRoot 'third_party'
$expectedOfficial = @('opencv', 'vtk')
$actualOfficial = @(
    Get-ChildItem -LiteralPath $officialRoot -Directory |
        ForEach-Object { $_.Name } |
        Sort-Object
)
if (@(Compare-Object `
        ($expectedOfficial | Sort-Object) $actualOfficial).Count -ne 0) {
    throw 'SDK official dependency closure mismatch.'
}
$expectedThirdParty = @('defx')
$actualThirdParty = @(
    Get-ChildItem -LiteralPath $thirdPartyRoot -Directory |
        ForEach-Object { $_.Name } |
        Sort-Object
)
if (@(Compare-Object `
        ($expectedThirdParty | Sort-Object) $actualThirdParty).Count -ne 0) {
    throw 'SDK third-party dependency closure mismatch.'
}

$defxRoot = Join-Path $thirdPartyRoot 'defx'
$expectedDefXFiles = @(
    'bin/Debug/DefXAnalysis.dll'
    'bin/Debug/GapKernel.dll'
    'bin/Release/DefXAnalysis.dll'
    'bin/Release/GapKernel.dll'
)
$actualDefXFiles = @(
    Get-ChildItem -LiteralPath $defxRoot -Recurse -File |
        ForEach-Object { Get-RelativePath $defxRoot $_.FullName } |
        Sort-Object
)
if (@(Compare-Object `
        ($expectedDefXFiles | Sort-Object) $actualDefXFiles).Count -ne 0) {
    throw 'SDK private DefX runtime closure mismatch.'
}

foreach ($requiredDependencyPath in @(
        'deps/third_party/defx/bin/Debug/DefXAnalysis.dll',
        'deps/third_party/defx/bin/Debug/GapKernel.dll',
        'deps/third_party/defx/bin/Release/DefXAnalysis.dll',
        'deps/third_party/defx/bin/Release/GapKernel.dll',
        'deps/official/vtk/lib/cmake/vtk-9.4/vtk-config.cmake',
        'deps/official/opencv/x64/vc16/lib/OpenCVConfig.cmake')) {
    if (-not [IO.File]::Exists(
            (Get-SafePath $stageRoot $requiredDependencyPath))) {
        throw "SDK dependency is missing: $requiredDependencyPath"
    }
}

Write-Host "MVVCVTK SDK validated: $stageRoot"
Write-Host "MVVCVTK SDK public headers: $($actualHeaders.Count)"
Write-Host "MVVCVTK SDK libraries: $($actualLibraries.Count)"
