param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [Parameter(Mandatory=$true)][string]$IntentId,
    [string]$Action = 'stub',
    [string]$GateScriptPath = (Join-Path $PSScriptRoot 'Test-Sec215ActionGate.ps1'),
    [string]$StopPath = '',
    [string]$TimelinePath = '',
    [string]$InputMarkerPath = '',
    [string]$HardEvidencePath = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
if ([string]::IsNullOrWhiteSpace($StopPath)) { $StopPath = Join-Path $RoundPath 'STOP_NEW_BUSINESS.json' }
if ([string]::IsNullOrWhiteSpace($TimelinePath)) { $TimelinePath = Join-Path $RoundPath 'action-timeline.ndjson' }
if ([string]::IsNullOrWhiteSpace($HardEvidencePath)) { $HardEvidencePath = Join-Path $RoundPath 'hard-evidence.json' }
$started = Get-Sec215UtcNow
$gatePath = Join-Path $RoundPath ('action-gate-' + $IntentId + '.json')
$gateJson = & $GateScriptPath -RoundPath $RoundPath -IntentId $IntentId -HardEvidencePath $HardEvidencePath -OutPath $gatePath
$gate = Read-Sec215Json -Path $gatePath
if ($null -eq $gate) { exit 3 }
if ($gate.sessionStopRequired -eq $true) {
    Write-Sec215AtomicJson -Path $StopPath -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='hard gate: '+($gate.hardReasons -join '; '); intentId=$IntentId; hardReasons=@($gate.hardReasons); softReasons=@($gate.softReasons) })
    exit 2
}
if ($gate.actionAllowed -ne $true) { exit 3 }
if (-not [string]::IsNullOrWhiteSpace($InputMarkerPath)) {
    [IO.File]::WriteAllText($InputMarkerPath, ('input:' + $IntentId), [Text.UTF8Encoding]::new($false))
}
$completed = Get-Sec215UtcNow
$timeline = [ordered]@{
    schemaVersion = 1; round = Split-Path -Leaf $RoundPath; intentId = $IntentId; action = $Action;
    inputSent = $true; inputType = 'stub'; startedAt = $started; completedAt = $completed;
    actionGateMode = 'degraded'; gateObservedStatusSeq = $gate.querySeq;
    gateObservedStatusCompletedAt = $gate.completedAt; gateStatusAgeMs = $gate.eventActionAgeMs;
    lastWorkerQueryAt = $gate.lastWorkerQueryAt; cumulativeEventCount = $gate.newEventsTotal;
    hardReasons = @($gate.hardReasons); softReasons = @($gate.softReasons);
    sessionStopRequired = $false; timestampSource = 'Get-Date().ToUniversalTime()'; timelineValid = $true
}
$line = $timeline | ConvertTo-Json -Depth 10 -Compress
[IO.File]::AppendAllText($TimelinePath, $line + "`n", [Text.UTF8Encoding]::new($false))
exit 0
