param(
    [string]$OutputDir = (Join-Path $PSScriptRoot 'callers-real'),
    [string]$IntentListPath = (Join-Path $PSScriptRoot 'caller-intents.txt')
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $OutputDir)) { New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null }
$intents = @(Get-Content -LiteralPath $IntentListPath -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
if ($intents.Count -ne 27) { throw ('expected 27 intents, got ' + $intents.Count) }
$wrapper = @'
param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [string]$CatalogPath = '',
    [string]$ActionScriptPath = '',
    [string]$GateScriptPath = '',
    [string]$StopPath = '',
    [string]$TimelinePath = '',
    [string]$ResultPath = '',
    [string]$ScreenshotDir = '',
    [string]$InputMarkerPath = '',
    [string]$HardEvidencePath = '',
    [int]$QtPid = 0,
    [string]$QtProcessName = 'QtFeatureManual.exe',
    [string]$QtWindowTitleContains = 'ZF-CT',
    [int]$ActionTimeoutMs = 0,
    [int]$ActionKillGraceMs = 15000,
    [switch]$DryRun
)
$template = Join-Path (Split-Path -Parent $PSScriptRoot) 'caller.real-actions.template.ps1'
if (-not (Test-Path -LiteralPath $template -PathType Leaf)) { throw ('real-action caller template missing: ' + $template) }
$forward = @{}
foreach ($key in $PSBoundParameters.Keys) {
    if ($key -ne 'RoundPath') { $forward[$key] = $PSBoundParameters[$key] }
}
& $template -RoundPath $RoundPath -IntentId '__INTENT__' @forward
exit $LASTEXITCODE
'@
$written = 0
foreach ($intent in $intents) {
    $path = Join-Path $OutputDir ($intent + '.caller.ps1')
    $body = $wrapper.Replace('__INTENT__', $intent)
    [IO.File]::WriteAllText($path, $body, [Text.UTF8Encoding]::new($false))
    $written++
}
Write-Output ('SEC215_REAL_ACTION_CALLERS ' + $written + ' -> ' + $OutputDir)
