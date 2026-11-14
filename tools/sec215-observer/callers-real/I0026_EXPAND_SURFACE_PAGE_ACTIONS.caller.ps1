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
& $template -RoundPath $RoundPath -IntentId 'I0026_EXPAND_SURFACE_PAGE_ACTIONS' @forward
exit $LASTEXITCODE