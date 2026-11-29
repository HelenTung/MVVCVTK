param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [Parameter(Mandatory = $true)][string]$ConfigPath,
    [int]$StartBarrierTimeoutMs = 30000,
    [int]$ReadyTimeoutMs = 30000,
    [int]$WorkerStopGraceMs = 5000,
    [string]$QueryScriptPath = '',
    [string]$NativeTypePath = '',
    [string]$BaselinePath = '',
    [int64]$LastGoodApplication = -1,
    [int64]$LastGoodSystem = -1
)
$ErrorActionPreference = 'Stop'
# Test-only session stub: never writes ready/session; used to prove bounded timeout cleanup.
Start-Sleep -Seconds 30
exit 0
