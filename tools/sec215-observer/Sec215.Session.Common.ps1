$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')

function Get-Sec215RoundSessionPaths {
    param([Parameter(Mandatory = $true)][string]$RoundPath)
    return [ordered]@{
        identity = Join-Path $RoundPath 'event-worker-start.json'
        go = Join-Path $RoundPath 'event-worker-go.json'
        active = Join-Path $RoundPath 'event-query-child-active.json'
        stop = Join-Path $RoundPath 'event-worker-stop.json'
        status = Join-Path $RoundPath 'event-query-status.json'
        events = Join-Path $RoundPath 'event-events.ndjson'
        ready = Join-Path $RoundPath 'event-worker-ready.json'
        finalRequest = Join-Path $RoundPath 'event-final-request.json'
        finalResponse = Join-Path $RoundPath 'event-final-response.json'
        childGo = Join-Path $RoundPath 'event-query-child-go.json'
        workerExit = Join-Path $RoundPath 'event-worker-exit.json'
        session = Join-Path $RoundPath 'event-session-start.json'
        cleanup = Join-Path $RoundPath 'event-session-cleanup.json'
    }
}

function Start-Sec215RoundSession {
    param(
        [Parameter(Mandatory = $true)][string]$RoundPath,
        [Parameter(Mandatory = $true)][string]$ConfigPath,
        [Parameter(Mandatory = $true)][string]$SessionScriptPath,
        [string]$QueryScriptPath = '',
        [string]$NativeTypePath = '',
        [string]$BaselinePath = '',
        [int64]$LastGoodApplication = -1,
        [int64]$LastGoodSystem = -1,
        [int]$StartBarrierTimeoutMs = 30000,
        [int]$ReadyTimeoutMs = 30000,
        [int]$WorkerStopGraceMs = 5000,
        [string]$StdoutPath = '',
        [string]$StderrPath = ''
    )
    $paths = Get-Sec215RoundSessionPaths -RoundPath $RoundPath
    $pwsh = (Get-Command pwsh -ErrorAction Stop).Source
    $args = @(
        '-NoProfile', '-File', $SessionScriptPath,
        '-RoundPath', $RoundPath,
        '-ConfigPath', $ConfigPath,
        '-StartBarrierTimeoutMs', [string]$StartBarrierTimeoutMs,
        '-ReadyTimeoutMs', [string]$ReadyTimeoutMs,
        '-WorkerStopGraceMs', [string]$WorkerStopGraceMs
    )
    if (-not [string]::IsNullOrWhiteSpace($QueryScriptPath)) { $args += @('-QueryScriptPath', $QueryScriptPath) }
    if (-not [string]::IsNullOrWhiteSpace($NativeTypePath)) { $args += @('-NativeTypePath', $NativeTypePath) }
    if (-not [string]::IsNullOrWhiteSpace($BaselinePath)) { $args += @('-BaselinePath', $BaselinePath) }
    if ($LastGoodApplication -ge 0) { $args += @('-LastGoodApplication', [string]$LastGoodApplication) }
    if ($LastGoodSystem -ge 0) { $args += @('-LastGoodSystem', [string]$LastGoodSystem) }

    $startArgs = @{
        FilePath = $pwsh
        ArgumentList = $args
        PassThru = $true
        WindowStyle = 'Hidden'
    }
    if (-not [string]::IsNullOrWhiteSpace($StdoutPath)) { $startArgs['RedirectStandardOutput'] = $StdoutPath }
    if (-not [string]::IsNullOrWhiteSpace($StderrPath)) { $startArgs['RedirectStandardError'] = $StderrPath }
    $process = Start-Process @startArgs
    $deadline = (Get-Date).AddMilliseconds([Math]::Max(1000, $ReadyTimeoutMs + 2000))
    while (-not ((Test-Path -LiteralPath $paths.ready) -and (Test-Path -LiteralPath $paths.session))) {
        if ($process.HasExited) {
            $stderrTail = if ($StderrPath -and (Test-Path -LiteralPath $StderrPath)) { Get-Content -LiteralPath $StderrPath -Tail 20 -ErrorAction SilentlyContinue } else { @() }
            throw ('worker session exited before ready: rc=' + $process.ExitCode + ' ' + (@($stderrTail) -join ' | '))
        }
        if ((Get-Date) -gt $deadline) {
            Write-Sec215AtomicJson -Path $paths.stop -Value ([ordered]@{ schemaVersion = 1; at = Get-Sec215UtcNow; reason = 'round session ready timeout' })
            try { if (-not $process.HasExited) { $process.Kill() } } catch {}
            try { [void]$process.WaitForExit(5000) } catch {}
            $timeoutCleanup = Read-Sec215Json -Path $paths.cleanup
            $timeoutRecord = [ordered]@{
                schemaVersion = 1; at = Get-Sec215UtcNow; reason = 'worker session ready timeout'; sessionPid = $process.Id
                exited = [bool]$process.HasExited; forced = $true; cleanupPresent = ($null -ne $timeoutCleanup)
                cleanup = $timeoutCleanup; queryChildResidual = if ($timeoutCleanup) { [bool]$timeoutCleanup.queryChildResidual } else { $true }
            }
            Write-Sec215AtomicJson -Path (Join-Path $RoundPath 'SESSION_START_TIMEOUT.json') -Value $timeoutRecord
            throw ('worker session ready timeout; cleanupPresent=' + $timeoutRecord.cleanupPresent + ' residual=' + $timeoutRecord.queryChildResidual)
        }
        Start-Sleep -Milliseconds 100
    }
    return [pscustomobject]@{
        Process = $process
        Paths = $paths
        Ready = Read-Sec215Json -Path $paths.ready
        SessionStart = Read-Sec215Json -Path $paths.session
        StdoutPath = $StdoutPath
        StderrPath = $StderrPath
    }
}

function Request-Sec215RoundFinal {
    param(
        [Parameter(Mandatory = $true)][string]$RoundPath,
        [Parameter(Mandatory = $true)][string]$FinalResponsePath,
        [int]$FinalQueryWaitMs = 30000,
        [string]$FinalRequestPath = ''
    )
    if ([string]::IsNullOrWhiteSpace($FinalRequestPath)) { $FinalRequestPath = Join-Path $RoundPath 'event-final-request.json' }
    if (Test-Path -LiteralPath $FinalResponsePath) { Remove-Item -LiteralPath $FinalResponsePath -Force -ErrorAction SilentlyContinue }
    $endCut = Get-Sec215UtcNow
    Write-Sec215AtomicJson -Path $FinalRequestPath -Value ([ordered]@{ schemaVersion = 1; requestedAt = $endCut; endCut = $endCut })
    $deadline = (Get-Date).AddMilliseconds([Math]::Max(1000, $FinalQueryWaitMs))
    while (-not (Test-Path -LiteralPath $FinalResponsePath -PathType Leaf)) {
        if ((Get-Date) -gt $deadline) { break }
        Start-Sleep -Milliseconds 100
    }
    $timedOut = -not (Test-Path -LiteralPath $FinalResponsePath -PathType Leaf)
    $response = Read-Sec215Json -Path $FinalResponsePath
    if ($null -eq $response) {
        $timedOut = $true
        $response = [ordered]@{
            schemaVersion = 1; type = 'final-timeout'; at = Get-Sec215UtcNow; requestedAt = $endCut; endCut = $endCut
            valid = $false; publishValid = $false; finalEventValid = $false
            finalCoverageHigh = [ordered]@{ application = $null; system = $null }
            maxMatchedId = [ordered]@{ application = $null; system = $null }
            eventCount = 0; postEndCutCount = 0; cumulativeNewEvents = $null
            query = [ordered]@{
                application = [ordered]@{ log='Application'; valid=$false; fromRecordId=$null; coveredHigh=$null; maxMatchedId=$null; eventCount=0; events=@(); error='final response missing/timeout' }
                system = [ordered]@{ log='System'; valid=$false; fromRecordId=$null; coveredHigh=$null; maxMatchedId=$null; eventCount=0; events=@(); error='final response missing/timeout' }
            }
            error = 'final response missing/timeout'
        }
        Write-Sec215AtomicJson -Path $FinalResponsePath -Value $response
    }
    return [pscustomobject]@{ Response = $response; TimedOut = [bool]$timedOut; EndCut = $endCut; ResponsePath = $FinalResponsePath }
}

function Stop-Sec215RoundSession {
    param(
        [Parameter(Mandatory = $true)]$Session,
        [int]$WorkerStopGraceMs = 5000,
        [int]$WaitGraceMs = 15000
    )
    $paths = $Session.Paths
    if (-not (Test-Path -LiteralPath $paths.stop)) {
        Write-Sec215AtomicJson -Path $paths.stop -Value ([ordered]@{ schemaVersion = 1; at = Get-Sec215UtcNow; reason = 'round controller stop' })
    }
    $deadline = (Get-Date).AddMilliseconds([Math]::Max(2000, $WorkerStopGraceMs + $WaitGraceMs))
    while (-not $Session.Process.HasExited -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 100 }
    $forced = $false
    if (-not $Session.Process.HasExited) {
        try { $Session.Process.Kill() } catch {}
        try { [void]$Session.Process.WaitForExit(5000) } catch {}
        $forced = $true
    }
    $exitCode = if ($Session.Process.HasExited) { $Session.Process.ExitCode } else { $null }
    $cleanup = Read-Sec215Json -Path $paths.cleanup
    $cleanupPresent = ($null -ne $cleanup)
    $cleanupValid = ($cleanupPresent -and $cleanup.workerTerminated -eq $true -and $cleanup.workerJobTerminated -eq $true -and $cleanup.queryChildResidual -eq $false)
    $record = [ordered]@{
        schemaVersion = 1; at = Get-Sec215UtcNow; sessionPid = $Session.Process.Id; exited = [bool]$Session.Process.HasExited
        forced = [bool]$forced; exitCode = $exitCode; cleanupPresent = $cleanupPresent; cleanupValid = [bool]$cleanupValid
        cleanup = $cleanup; queryChildResidual = if ($cleanupPresent) { [bool]$cleanup.queryChildResidual } else { $true }
    }
    Write-Sec215AtomicJson -Path (Join-Path (Split-Path -Parent $paths.cleanup) 'event-session-stop.json') -Value $record
    return [pscustomobject]@{
        Exited = $Session.Process.HasExited
        Forced = $forced
        ExitCode = $exitCode
        Cleanup = $cleanup
        CleanupPresent = $cleanupPresent
        CleanupValid = $cleanupValid
    }
}

function Get-Sec215ActionLedger {
    param(
        [Parameter(Mandatory = $true)][string]$RoundPath,
        [Parameter(Mandatory = $true)][string[]]$IntentIds,
        [Parameter(Mandatory = $true)][string]$RunId,
        [Parameter(Mandatory = $true)][string]$RunStartedAt,
        [hashtable]$CallerResults = @{},
        [string]$OutPath = ''
    )
    $runStart = $null
    try { $runStart = [datetimeoffset]$RunStartedAt } catch {}
    $entries = New-Object System.Collections.Generic.List[object]
    $successCount = 0
    foreach ($intent in $IntentIds) {
        $resultPath = Join-Path $RoundPath ('action-results\' + $intent + '.json')
        $result = Read-Sec215Json -Path $resultPath
        $resultSha = if (Test-Path -LiteralPath $resultPath -PathType Leaf) { (Get-FileHash -LiteralPath $resultPath -Algorithm SHA256).Hash } else { $null }
        $caller = if ($CallerResults.ContainsKey($intent)) { $CallerResults[$intent] } else { $null }
        $callerError = $null
        $callerOk = $false
        if ($null -eq $caller) {
            $callerError = 'caller not executed in current run'
        } elseif ([string]$caller.runId -ne $RunId) {
            $callerError = 'caller runId mismatch'
        } elseif ([bool]$caller.timedOut) {
            $callerError = 'caller timed out'
        } elseif ([int]$caller.exitCode -ne 0) {
            $callerError = 'caller exit ' + [string]$caller.exitCode
        } else {
            $callerOk = $true
        }
        $callerStart = $null
        $callerEnd = $null
        if ($null -ne $caller) {
            try {
                $callerStart = [datetimeoffset]$caller.startedAt
                $callerEnd = [datetimeoffset]$caller.completedAt
            } catch {
                $callerStart = $null
                $callerEnd = $null
            }
        }
        $resultIntentMatches = ($null -ne $result -and [string]$result.intentId -eq $intent)
        $resultShaMatches = ($null -ne $caller -and -not [string]::IsNullOrWhiteSpace([string]$caller.resultSha256) -and [string]$caller.resultSha256 -eq [string]$resultSha)
        $resultInsideCallerWindow = $false
        if ($null -ne $result -and $null -ne $callerStart -and $null -ne $callerEnd) {
            try {
                $resultStarted = [datetimeoffset]$result.startedAt
                $resultCompleted = [datetimeoffset]$result.completedAt
                $resultInsideCallerWindow = ($resultStarted -ge $callerStart.AddSeconds(-2) -and $resultCompleted -le $callerEnd.AddSeconds(2) -and $resultCompleted -ge $resultStarted)
            } catch { $resultInsideCallerWindow = $false }
        }
        $success = ($callerOk -and $null -ne $result -and $result.success -eq $true -and $resultIntentMatches -and $resultShaMatches -and $resultInsideCallerWindow)
        if ($success) { $successCount++ }
        $entryError = $null
        if ($callerError) { $entryError = $callerError }
        elseif (-not $resultIntentMatches) { $entryError = 'result intentId mismatch' }
        elseif (-not $resultShaMatches) { $entryError = 'result SHA mismatch with caller record' }
        elseif (-not $resultInsideCallerWindow) { $entryError = 'result timestamp outside caller window' }
        elseif ($null -eq $result) { $entryError = 'action result missing' }
        else { $entryError = [string]$result.error }
        $entries.Add([ordered]@{
            intentId = $intent
            success = [bool]$success
            stopRequired = if ($result) { [bool]$result.stopRequired } else { $false }
            durationMs = if ($result) { $result.durationMs } else { $null }
            selectorUsed = if ($result) { [string]$result.selectorUsed } else { $null }
            fallbackUsed = if ($result) { [string]$result.fallbackUsed } else { $null }
            resultPath = $resultPath
            resultSha256 = $resultSha
            resultIntentMatches = [bool]$resultIntentMatches
            resultShaMatches = [bool]$resultShaMatches
            resultInsideCallerWindow = [bool]$resultInsideCallerWindow
            callerRunId = if ($caller) { [string]$caller.runId } else { $null }
            callerExitCode = if ($caller) { $caller.exitCode } else { $null }
            callerTimedOut = if ($caller) { [bool]$caller.timedOut } else { $false }
            callerStartedAt = if ($caller) { [string]$caller.startedAt } else { $null }
            callerCompletedAt = if ($caller) { [string]$caller.completedAt } else { $null }
            error = $entryError
        })
    }
    $failedCount = $entries.Count - $successCount
    $uniqueIntents = @($entries | ForEach-Object { $_.intentId } | Select-Object -Unique).Count
    $actionsComplete = ($entries.Count -eq 27 -and $successCount -eq 27 -and $failedCount -eq 0 -and $uniqueIntents -eq 27)
    $timelinePath = Join-Path $RoundPath 'action-timeline.ndjson'
    $timelineSha = if (Test-Path -LiteralPath $timelinePath -PathType Leaf) { (Get-FileHash -LiteralPath $timelinePath -Algorithm SHA256).Hash } else { $null }
    $ledger = [ordered]@{
        schemaVersion = 1
        round = Split-Path -Leaf $RoundPath
        runId = $RunId
        runStartedAt = $RunStartedAt
        at = Get-Sec215UtcNow
        total = $entries.Count
        successCount = $successCount
        failedCount = $failedCount
        uniqueIntentCount = $uniqueIntents
        actionsComplete = $actionsComplete
        timelinePath = $timelinePath
        timelineSha256 = $timelineSha
        entries = @($entries.ToArray())
    }
    if (-not [string]::IsNullOrWhiteSpace($OutPath)) { Write-Sec215AtomicJson -Path $OutPath -Value $ledger }
    return $ledger
}

function Write-Sec215RoundAcceptance {
    param(
        [Parameter(Mandatory = $true)][string]$RoundPath,
        [Parameter(Mandatory = $true)][string]$LedgerPath,
        [Parameter(Mandatory = $true)][string]$FinalStatePath,
        [string]$CleanupResultPath = '',
        [string]$OutPath = ''
    )
    if ([string]::IsNullOrWhiteSpace($OutPath)) { $OutPath = Join-Path $RoundPath 'ROUND_ACCEPTANCE.json' }
    $ledger = Read-Sec215Json -Path $LedgerPath
    $finalState = Read-Sec215Json -Path $FinalStatePath
    $cleanup = if ($CleanupResultPath) { Read-Sec215Json -Path $CleanupResultPath } else { $null }
    $acceptance = ($null -ne $finalState -and $finalState.acceptanceValid -eq $true)
    $result = [ordered]@{
        schemaVersion = 1
        at = Get-Sec215UtcNow
        round = Split-Path -Leaf $RoundPath
        ledgerPath = $LedgerPath
        ledgerSha256 = if (Test-Path -LiteralPath $LedgerPath -PathType Leaf) { (Get-FileHash -LiteralPath $LedgerPath -Algorithm SHA256).Hash } else { $null }
        actionsTotal = if ($ledger) { $ledger.total } else { $null }
        actionsCompleted = if ($ledger) { $ledger.successCount } else { $null }
        actionsFailed = if ($ledger) { $ledger.failedCount } else { $null }
        actionsComplete = if ($ledger) { [bool]$ledger.actionsComplete } else { $false }
        finalStatePath = $FinalStatePath
        finalStateSha256 = if (Test-Path -LiteralPath $FinalStatePath -PathType Leaf) { (Get-FileHash -LiteralPath $FinalStatePath -Algorithm SHA256).Hash } else { $null }
        finalEventValid = if ($finalState) { [bool]$finalState.finalEventValid } else { $false }
        businessRoundValid = if ($finalState) { $finalState.businessRoundValid } else { $false }
        acceptanceValid = $acceptance
        completionStatus = if ($acceptance) { 'complete' } else { 'NC' }
        cleanup = $cleanup
    }
    Write-Sec215AtomicJson -Path $OutPath -Value $result
    return $result
}
