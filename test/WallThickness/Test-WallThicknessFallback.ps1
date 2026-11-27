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

# Verify dependency resolution with the backend loader's search flags.
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class WallFallbackLoader
{
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr LoadLibraryEx(string path, IntPtr reserved, uint flags);

    [DllImport("kernel32.dll")]
    public static extern bool FreeLibrary(IntPtr module);
}
"@

function Invoke-Case {
    param(
        [string]$Name,
        [bool]$WithBackend,
        [string]$BackendOverride = '',
        [hashtable]$Environment = @{}
    )
    $root = Join-Path ([IO.Path]::GetTempPath()) ('wall-fallback-' + [guid]::NewGuid().ToString('N'))
    $temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    $root = [IO.Path]::GetFullPath($root)
    if ((Split-Path -Parent $root) -ne $temp.TrimEnd([IO.Path]::DirectorySeparatorChar)) {
        throw "Unsafe fallback case directory: $root"
    }
    $null = New-Item -ItemType Directory -Path $root
    $old = @{}
    $oldPath = $env:PATH
    try {
        Copy-Item -LiteralPath $exe -Destination (Join-Path $root $ExeName)
        if ($WithBackend) {
            $source = if ($BackendOverride) { $BackendOverride } else { $backend }
            $stagedBackend = Join-Path $root 'WallThicknessCudaBackend.dll'
            Copy-Item -LiteralPath $source -Destination $stagedBackend
            if (-not $BackendOverride) {
                $runtime = @(Get-ChildItem -LiteralPath $bin -File -Filter 'cudart64_*.dll')
                if ($runtime.Count -eq 0) { throw "Missing staged CUDA runtime in $bin" }
                Copy-Item -LiteralPath $runtime.FullName -Destination $root
                $module = [WallFallbackLoader]::LoadLibraryEx($stagedBackend, [IntPtr]::Zero, 0x1100)
                if ($module -eq [IntPtr]::Zero) {
                    throw "Staged backend did not load: Win32 $([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
                }
                $null = [WallFallbackLoader]::FreeLibrary($module)
                Write-Host "Loaded real CUDA backend with local runtime: $($runtime.Name -join ', ')"
            }
        }
        foreach ($key in $Environment.Keys) {
            $old[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
            [Environment]::SetEnvironmentVariable($key, [string]$Environment[$key], 'Process')
        }
        $env:PATH = "$bin;$oldPath"
        Push-Location -LiteralPath $root
        try {
            & (Join-Path $root $ExeName) algorithm *> (Join-Path $root 'stdout.log')
            $rc = $LASTEXITCODE
            $lines = @(Get-Content -LiteralPath (Join-Path $root 'stdout.log'))
        }
        finally {
            Pop-Location
        }
    }
    finally {
        $env:PATH = $oldPath
        foreach ($key in $old.Keys) {
            [Environment]::SetEnvironmentVariable($key, $old[$key], 'Process')
        }
        Remove-Item -LiteralPath $root -Recurse -Force
        if (Test-Path -LiteralPath $root) { throw "Fallback case directory remains: $root" }
        Write-Host "Cleaned fallback case: $root"
    }
    [pscustomobject]@{ name=$Name; rc=$rc; lines=$lines }
}

function Get-Normalized {
    param([object]$Case)
    @($Case.lines | Where-Object { $_ -notmatch '^WallProfile\b' -and $_ -notmatch '^WallCuda\b' -and $_ -notmatch '^\[WallThickness\] cpu-ready reason=' -and $_ -notmatch '^CPU/CUDA parity skipped:' })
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
    if ($case.rc -ne 0) { throw "$($case.name) failed rc=$($case.rc)`n$($case.lines -join "`n")" }
    $profile = @($case.lines | Where-Object { $_ -match '^WallProfile phase=' })
    if (@($profile | Where-Object { $_ -match 'cpu-ready' }).Count -eq 0) {
        throw "$($case.name) did not report cpu-ready`n$($case.lines -join "`n")"
    }
    if (@($case.lines | Where-Object { $_ -match '^WallProfile phase=cuda-ready|^WallCuda ' }).Count -gt 0) {
        throw "$($case.name) used CUDA despite fallback condition`n$($case.lines -join "`n")"
    }
    $normalized = (Get-Normalized $case) -join "`n"
    if ($normalized -ne $baselineText) {
        throw "$($case.name) output differs from cpu-only baseline`n$($case.lines -join "`n")"
    }
    "PASS $($case.name) rc=$($case.rc)"
}
"PASS cpu-only baseline rc=$($baseline.rc)"
