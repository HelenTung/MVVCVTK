param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [Parameter(Mandatory = $true)][string]$IntentId,
    [string]$CatalogPath = '',
    [string]$ResultPath = '',
    [string]$ScreenshotDir = '',
    [string]$QtProcessName = '',
    [string]$QtWindowTitleContains = '',
    [int]$QtPid = 0,
    [int]$ActionTimeoutMs = 0,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
Start-Sleep -Seconds 30
exit 0
