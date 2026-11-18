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
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'Sec215.Common.ps1')
if ([string]::IsNullOrWhiteSpace($ResultPath)) { $ResultPath = Join-Path $RoundPath ('action-results\' + $IntentId + '.json') }
$result = [ordered]@{
    schemaVersion = 1; intentId = $IntentId; seq = 0; startedAt = Get-Sec215UtcNow; completedAt = Get-Sec215UtcNow
    durationMs = 5; success = $true; stopRequired = $false; inputSent = (-not $DryRun); dryRun = [bool]$DryRun
    operation = 'stub-success'; selectorUsed = 'stub'; fallbackUsed = $null; readback = @{}
    eventStatusBefore = @{ querySeq = 1; newEventsTotal = 0 }; eventStatusAfter = @{ querySeq = 1; newEventsTotal = 0 }
    screenshot = $null; error = $null
}
Write-Sec215AtomicJson -Path $ResultPath -Value $result
exit 0
