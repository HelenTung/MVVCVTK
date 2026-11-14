#requires -Version 7.0
# Static/fallback test driver for the WallThickness private CUDA backend.
# Does not start a GUI; runs the existing algorithm test executable in temp dirs.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\..\out\build\vs2026-x64-cuda'),
    [string]$ExeName = 'WallThicknessTests.exe',
    [string]$MockAbiMismatchDll = '',
    [string]$MockMissingSymbolDll = '',
    [string]$MockInitFailureDll = ''
)

$ErrorActionPreference = 'Stop'
$bin = Join-Path $BuildDir 'bin\Release'
$exe = Join-Path $bin $ExeName
$backend = Join-Path $bin 'WallThicknessCudaBackend.dll'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "missing test exe: $exe" }
if (-not (Test-Path -LiteralPath $backend -PathType Leaf)) { throw "missing backend dll: $backend" }

function Invoke-Case {
    param(
        [string]$Name,
        [bool]$WithBackend,
        [string]$BackendOverride = '',
        [hashtable]$Environment = @{}
    )
    $root = Join-Path ([IO.Path]::GetTempPath()) ('wall-fallback-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force -Path $root | Out-Null
    Copy-Item -LiteralPath $exe -Destination (Join-Path $root $ExeName) -Force
    if ($WithBackend) {
        $source = if ($BackendOverride) { $BackendOverride } else { $backend }
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "missing backend case dll: $source" }
        Copy-Item -LiteralPath $source -Destination (Join-Path $root 'WallThicknessCudaBackend.dll') -Force
    }
    $old = @{}
    foreach ($key in $Environment.Keys) {
        $old[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
        [Environment]::SetEnvironmentVariable($key, [string]$Environment[$key], 'Process')
    }
    $oldPath = $env:PATH
    $env:PATH = "$bin;$oldPath"
    Push-Location $root
    try {
        & (Join-Path $root $ExeName) algorithm *> (Join-Path $root 'stdout.log')
        $rc = $LASTEXITCODE
        $lines = @(Get-Content -LiteralPath (Join-Path $root 'stdout.log'))
    } finally {
        Pop-Location
        $env:PATH = $oldPath
        foreach ($key in $Environment.Keys) {
            [Environment]::SetEnvironmentVariable($key, $old[$key], 'Process')
        }
    }
    [pscustomobject]@{ name=$name; root=$root; rc=$rc; lines=$lines }
}

function Get-Normalized {
    param([object]$Case)
    @($Case.lines | Where-Object { $_ -notmatch '^WallProfile\b' -and $_ -notmatch '^WallCuda\b' })
}

$baseline = Invoke-Case -Name 'cpu-only' -WithBackend $false
if ($baseline.rc -ne 0) { throw "cpu-only case failed rc=$($baseline.rc)" }

$cases = @()
$cases += Invoke-Case -Name 'missing-backend' -WithBackend $false -Environment @{ 'MVVCVTK_WALL_PROFILE'='1' }
$cases += Invoke-Case -Name 'no-device' -WithBackend $true -Environment @{ 'CUDA_VISIBLE_DEVICES'='-1'; 'MVVCVTK_WALL_PROFILE'='1' }
if ($MockInitFailureDll) {
    $cases += Invoke-Case -Name 'mock-init-failure' -WithBackend $true -BackendOverride $MockInitFailureDll -Environment @{ 'MVVCVTK_WALL_PROFILE'='1' }
}
if ($MockAbiMismatchDll) {
    $cases += Invoke-Case -Name 'mock-abi-mismatch' -WithBackend $true -BackendOverride $MockAbiMismatchDll -Environment @{ 'MVVCVTK_WALL_PROFILE'='1' }
}
if ($MockMissingSymbolDll) {
    $cases += Invoke-Case -Name 'mock-missing-symbol' -WithBackend $true -BackendOverride $MockMissingSymbolDll -Environment @{ 'MVVCVTK_WALL_PROFILE'='1' }
}

$baselineText = (Get-Normalized $baseline) -join "`n"
foreach ($case in $cases) {
    if ($case.rc -ne 0) { throw "$($case.name) failed rc=$($case.rc); see $($case.root)\stdout.log" }
    $profile = @($case.lines | Where-Object { $_ -match '^WallProfile phase=' })
    if (@($profile | Where-Object { $_ -match 'cpu-ready' }).Count -eq 0) {
        throw "$($case.name) did not report cpu-ready; see $($case.root)\stdout.log"
    }
    if (@($case.lines | Where-Object { $_ -match '^WallProfile phase=cuda-ready|^WallCuda ' }).Count -gt 0) {
        throw "$($case.name) used CUDA despite fallback condition; see $($case.root)\stdout.log"
    }
    $normalized = (Get-Normalized $case) -join "`n"
    if ($normalized -ne $baselineText) {
        throw "$($case.name) output differs from cpu-only baseline; see $($case.root)\stdout.log"
    }
    "PASS $($case.name) rc=$($case.rc)"
}
"PASS cpu-only baseline rc=$($baseline.rc)"
