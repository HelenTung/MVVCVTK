param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [Parameter(Mandatory = $true)][string]$IntentId,
    [string]$CatalogPath = (Join-Path $PSScriptRoot 'sec215-real-actions.config.json'),
    [string]$ActionScriptPath = (Join-Path $PSScriptRoot 'Invoke-Sec215Action.ps1'),
    [string]$GateScriptPath = (Join-Path $PSScriptRoot 'Test-Sec215ActionGate.ps1'),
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
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')

if ([string]::IsNullOrWhiteSpace($StopPath)) { $StopPath = Join-Path $RoundPath 'STOP_NEW_BUSINESS.json' }
if ([string]::IsNullOrWhiteSpace($TimelinePath)) { $TimelinePath = Join-Path $RoundPath 'action-timeline.ndjson' }
if ([string]::IsNullOrWhiteSpace($HardEvidencePath)) { $HardEvidencePath = Join-Path $RoundPath 'hard-evidence.json' }
if ([string]::IsNullOrWhiteSpace($ResultPath)) { $ResultPath = Join-Path $RoundPath ('action-results\' + $IntentId + '.json') }
if ([string]::IsNullOrWhiteSpace($ScreenshotDir)) { $ScreenshotDir = Join-Path $RoundPath 'action-shots' }
if ($ActionKillGraceMs -lt 0 -or $ActionKillGraceMs -gt 60000) { throw 'invalid action kill grace' }

function Write-RealActionStop([string]$Reason, $Details) {
    $payload = [ordered]@{ schemaVersion = 1; at = Get-Sec215UtcNow; reason = $Reason; intentId = $IntentId }
    if ($Details -is [System.Collections.IDictionary]) {
        foreach ($key in $Details.Keys) { $payload[$key] = $Details[$key] }
    } else {
        $payload['details'] = $Details
    }
    Write-Sec215AtomicJson -Path $StopPath -Value $payload
}

function Write-RealActionTimeline($Timeline) {
    $line = $Timeline | ConvertTo-Json -Depth 12 -Compress
    [IO.File]::AppendAllText($TimelinePath, $line + "`n", [Text.UTF8Encoding]::new($false))
}

function Get-CatalogActionTimeout([string]$Path, [string]$Id) {
    $catalog = Read-Sec215Json -Path $Path
    if ($null -eq $catalog) { return 300000 }
    $action = @($catalog.actions | Where-Object { [string]$_.intentId -eq $Id })[0]
    if ($null -eq $action -or $null -eq $action.timeoutMs) { return 300000 }
    return [int]$action.timeoutMs
}

$started = Get-Sec215UtcNow
$gatePath = Join-Path $RoundPath ('action-gate-' + $IntentId + '.json')
try {
    $null = & $GateScriptPath -RoundPath $RoundPath -IntentId $IntentId -HardEvidencePath $HardEvidencePath -OutPath $gatePath
} catch {
    $timeline = [ordered]@{
        schemaVersion = 1; round = Split-Path -Leaf $RoundPath; intentId = $IntentId; action = 'none'
        inputSent = $false; inputType = 'real-gui'; startedAt = $started; completedAt = Get-Sec215UtcNow
        actionGateMode = 'degraded'; gateObservedStatusSeq = $null; gateObservedStatusCompletedAt = $null
        gateStatusAgeMs = $null; lastWorkerQueryAt = $null; cumulativeEventCount = $null
        hardReasons = @(); softReasons = @(); sessionStopRequired = $false
        timestampSource = 'Get-Date().ToUniversalTime()'; timelineValid = $false
        actionSuccess = $false; actionStopRequired = $false; actionExitCode = 3; actionMode = $null
        fallbackUsed = $null; actionResultPath = $null; actionResultSha256 = $null
        actionError = ('gate invocation failed: ' + $_.Exception.Message); actionDurationMs = 0
        eventStatusBeforeSeq = $null; eventStatusAfterSeq = $null
        eventStatusBeforeNewEvents = $null; eventStatusAfterNewEvents = $null; dryRun = [bool]$DryRun
    }
    Write-RealActionTimeline $timeline
    exit 3
}
$gate = Read-Sec215Json -Path $gatePath
if ($null -eq $gate) {
    $timeline = [ordered]@{
        schemaVersion = 1; round = Split-Path -Leaf $RoundPath; intentId = $IntentId; action = 'none'
        inputSent = $false; inputType = 'real-gui'; startedAt = $started; completedAt = Get-Sec215UtcNow
        actionGateMode = 'degraded'; gateObservedStatusSeq = $null; gateObservedStatusCompletedAt = $null
        gateStatusAgeMs = $null; lastWorkerQueryAt = $null; cumulativeEventCount = $null
        hardReasons = @(); softReasons = @(); sessionStopRequired = $false
        timestampSource = 'Get-Date().ToUniversalTime()'; timelineValid = $false
        actionSuccess = $false; actionStopRequired = $false; actionExitCode = 3; actionMode = $null
        fallbackUsed = $null; actionResultPath = $null; actionResultSha256 = $null
        actionError = 'gate output unreadable'; actionDurationMs = 0
        eventStatusBeforeSeq = $null; eventStatusAfterSeq = $null
        eventStatusBeforeNewEvents = $null; eventStatusAfterNewEvents = $null; dryRun = [bool]$DryRun
    }
    Write-RealActionTimeline $timeline
    exit 3
}
if ($gate.sessionStopRequired -eq $true) {
    Write-Sec215AtomicJson -Path $StopPath -Value ([ordered]@{
        schemaVersion = 1; at = Get-Sec215UtcNow; reason = 'hard gate: ' + ($gate.hardReasons -join '; ')
        intentId = $IntentId; hardReasons = @($gate.hardReasons); softReasons = @($gate.softReasons)
    })
    $timeline = [ordered]@{
        schemaVersion = 1; round = Split-Path -Leaf $RoundPath; intentId = $IntentId; action = 'none'
        inputSent = $false; inputType = 'real-gui'; startedAt = $started; completedAt = Get-Sec215UtcNow
        actionGateMode = 'degraded'; gateObservedStatusSeq = $gate.querySeq; gateObservedStatusCompletedAt = $gate.completedAt
        gateStatusAgeMs = $gate.eventActionAgeMs; lastWorkerQueryAt = $gate.lastWorkerQueryAt
        cumulativeEventCount = $gate.newEventsTotal; hardReasons = @($gate.hardReasons); softReasons = @($gate.softReasons)
        sessionStopRequired = $true; timestampSource = 'Get-Date().ToUniversalTime()'; timelineValid = $true
        actionSuccess = $false; actionStopRequired = $true; actionExitCode = 2; actionMode = $null
        fallbackUsed = $null; actionResultPath = $null; actionResultSha256 = $null
        actionError = 'hard gate'; actionDurationMs = 0
        eventStatusBeforeSeq = $null; eventStatusAfterSeq = $null
        eventStatusBeforeNewEvents = $null; eventStatusAfterNewEvents = $null; dryRun = [bool]$DryRun
    }
    Write-RealActionTimeline $timeline
    exit 2
}
if ($gate.actionAllowed -ne $true) {
    $timeline = [ordered]@{
        schemaVersion = 1; round = Split-Path -Leaf $RoundPath; intentId = $IntentId; action = 'none'
        inputSent = $false; inputType = 'real-gui'; startedAt = $started; completedAt = Get-Sec215UtcNow
        actionGateMode = 'degraded'; gateObservedStatusSeq = $gate.querySeq; gateObservedStatusCompletedAt = $gate.completedAt
        gateStatusAgeMs = $gate.eventActionAgeMs; lastWorkerQueryAt = $gate.lastWorkerQueryAt
        cumulativeEventCount = $gate.newEventsTotal; hardReasons = @($gate.hardReasons); softReasons = @($gate.softReasons)
        sessionStopRequired = $false; timestampSource = 'Get-Date().ToUniversalTime()'; timelineValid = $true
        actionSuccess = $false; actionStopRequired = $false; actionExitCode = 3; actionMode = $null
        fallbackUsed = $null; actionResultPath = $null; actionResultSha256 = $null
        actionError = 'gate not allowed'; actionDurationMs = 0
        eventStatusBeforeSeq = $null; eventStatusAfterSeq = $null
        eventStatusBeforeNewEvents = $null; eventStatusAfterNewEvents = $null; dryRun = [bool]$DryRun
    }
    Write-RealActionTimeline $timeline
    exit 3
}

if (Test-Path -LiteralPath $ResultPath) { Remove-Item -LiteralPath $ResultPath -Force -ErrorAction SilentlyContinue }
$effectiveTimeout = if ($ActionTimeoutMs -gt 0) { $ActionTimeoutMs } else { Get-CatalogActionTimeout $CatalogPath $IntentId }
$childArgs = @(
    '-NoProfile', '-File', $ActionScriptPath,
    '-RoundPath', $RoundPath,
    '-IntentId', $IntentId,
    '-CatalogPath', $CatalogPath,
    '-ResultPath', $ResultPath,
    '-ScreenshotDir', $ScreenshotDir,
    '-QtProcessName', $QtProcessName,
    '-QtWindowTitleContains', $QtWindowTitleContains,
    '-ActionTimeoutMs', [string]$effectiveTimeout
)
if ($QtPid -gt 0) { $childArgs += @('-QtPid', [string]$QtPid) }
if ($DryRun) { $childArgs += '-DryRun' }

$actionStarted = Get-Sec215UtcNow
$startWatch = [Diagnostics.Stopwatch]::StartNew()
$child = $null
$timedOut = $false
try {
    $child = Start-Process -FilePath (Get-Command pwsh -ErrorAction Stop).Source -ArgumentList $childArgs -PassThru -WindowStyle Hidden
} catch {
    $child = $null
}
if ($null -ne $child) {
    $waitMs = [Math]::Max(1000, $effectiveTimeout + $ActionKillGraceMs)
    if (-not $child.WaitForExit($waitMs)) {
        $timedOut = $true
        try { if (-not $child.HasExited) { $child.Kill() } } catch {}
        try { [void]$child.WaitForExit(5000) } catch {}
    }
}
$childExitCode = if ($null -ne $child -and $child.HasExited) { $child.ExitCode } else { $null }
$result = Read-Sec215Json -Path $ResultPath
$resultSynthesized = $false
if ($null -eq $result) {
    $resultSynthesized = $true
    $result = [ordered]@{
        schemaVersion = 1; intentId = $IntentId; success = $false; stopRequired = $true; inputSent = $false
        operation = 'unknown'; selectorUsed = $null; fallbackUsed = $null; error = if ($timedOut) { 'action timeout' } else { 'action result missing' }
        readback = @{}; eventStatusBefore = $null; eventStatusAfter = $null; screenshot = $null; durationMs = [int]$startWatch.Elapsed.TotalMilliseconds
    }
}
$actionSuccess = ($result.success -eq $true -and $timedOut -eq $false)
$actionStopRequired = ($result.stopRequired -eq $true -or $null -eq $child -or $timedOut -or $childExitCode -eq 2)
if (-not $actionSuccess) { $actionStopRequired = $true }
$actionError = [string]$result.error
if ($timedOut) { $actionError = 'action timeout' }
if ($null -eq $child) { $actionError = 'action process start failed' }
if (-not $actionSuccess -and [string]::IsNullOrWhiteSpace($actionError)) { $actionError = 'action failed' }

$resultSha = $null
if (Test-Path -LiteralPath $ResultPath -PathType Leaf) {
    $resultSha = (Get-FileHash -LiteralPath $ResultPath -Algorithm SHA256).Hash
}
if ($result.inputSent -eq $true -and -not [string]::IsNullOrWhiteSpace($InputMarkerPath)) {
    [IO.File]::WriteAllText($InputMarkerPath, ('input:' + $IntentId), [Text.UTF8Encoding]::new($false))
}
if (-not $actionSuccess) {
    Write-RealActionStop ('action failed: ' + $IntentId) ([ordered]@{
        actionError = $actionError; actionExitCode = $childExitCode; actionResultPath = $ResultPath
        actionResultSha256 = $resultSha; actionMode = $result.selectorUsed; actionFallback = $result.fallbackUsed
        actionDurationMs = [int]$startWatch.Elapsed.TotalMilliseconds; timedOut = $timedOut
    })
}

$timeline = [ordered]@{
    schemaVersion = 1
    round = Split-Path -Leaf $RoundPath
    intentId = $IntentId
    action = [string]$result.operation
    inputSent = [bool]$result.inputSent
    inputType = 'real-gui'
    startedAt = $started
    completedAt = Get-Sec215UtcNow
    actionGateMode = 'degraded'
    gateObservedStatusSeq = $gate.querySeq
    gateObservedStatusCompletedAt = $gate.completedAt
    gateStatusAgeMs = $gate.eventActionAgeMs
    lastWorkerQueryAt = $gate.lastWorkerQueryAt
    cumulativeEventCount = $gate.newEventsTotal
    hardReasons = @($gate.hardReasons)
    softReasons = @($gate.softReasons)
    sessionStopRequired = [bool]$actionStopRequired
    timestampSource = 'Get-Date().ToUniversalTime()'
    timelineValid = (-not $resultSynthesized -and $result.schemaVersion -eq 1)
    actionSuccess = [bool]$actionSuccess
    actionStopRequired = [bool]$actionStopRequired
    actionExitCode = $childExitCode
    actionMode = [string]$result.selectorUsed
    fallbackUsed = [string]$result.fallbackUsed
    actionResultPath = $ResultPath
    actionResultSha256 = $resultSha
    actionError = $actionError
    actionDurationMs = [int]$startWatch.Elapsed.TotalMilliseconds
    actionStartedAt = $actionStarted
    eventStatusBeforeSeq = if ($result.eventStatusBefore) { $result.eventStatusBefore.querySeq } else { $null }
    eventStatusAfterSeq = if ($result.eventStatusAfter) { $result.eventStatusAfter.querySeq } else { $null }
    eventStatusBeforeNewEvents = if ($result.eventStatusBefore) { $result.eventStatusBefore.newEventsTotal } else { $null }
    eventStatusAfterNewEvents = if ($result.eventStatusAfter) { $result.eventStatusAfter.newEventsTotal } else { $null }
    dryRun = [bool]$DryRun
}
Write-RealActionTimeline $timeline
if ($actionStopRequired) { exit 2 }
if ($actionSuccess) { exit 0 }
exit 3
