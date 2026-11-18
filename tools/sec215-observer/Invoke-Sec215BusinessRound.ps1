param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [int]$QtPid = 0,
    [string]$QtProcessName = 'QtFeatureManual.exe',
    [string]$QtWindowTitleContains = 'ZF-CT',
    [string]$CatalogPath = (Join-Path $PSScriptRoot 'sec215-real-actions.config.json'),
    [string]$ConfigPath = (Join-Path $PSScriptRoot 'sec215.config.json'),
    [string]$SessionScriptPath = (Join-Path $PSScriptRoot 'Start-Sec215WorkerSession.ps1'),
    [string]$QueryScriptPath = '',
    [string]$ActionScriptPath = (Join-Path $PSScriptRoot 'Invoke-Sec215Action.ps1'),
    [string]$CallersDir = (Join-Path $PSScriptRoot 'callers-real'),
    [string]$FinalizeScriptPath = (Join-Path $PSScriptRoot 'Finalize-Sec215State.ps1'),
    [string]$BaselinePath = '',
    [int64]$LastGoodApplication = -1,
    [int64]$LastGoodSystem = -1,
    [int]$FinalQueryWaitMs = 30000,
    [int]$WorkerStopGraceMs = 5000,
    [int]$ActionTimeoutMs = 0,
    [string]$ExpectedExeSha = '',
    [switch]$SkipActions,
    [switch]$TestFaultAfterSession
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
. (Join-Path $PSScriptRoot 'Sec215.Session.Common.ps1')

$catalog = Read-Sec215Json -Path $CatalogPath
if ($null -eq $catalog) { throw 'catalog unreadable' }
$intents = @($catalog.actions | Sort-Object seq | ForEach-Object { [string]$_.intentId })
if ($intents.Count -ne 27) { throw ('catalog intents != 27: ' + $intents.Count) }
if (-not (Test-Path -LiteralPath $RoundPath -PathType Container)) { throw ('round path missing: ' + $RoundPath) }
if ([string]::IsNullOrWhiteSpace($BaselinePath)) { $BaselinePath = Join-Path $RoundPath 'event-baseline.json' }
if (-not (Test-Path -LiteralPath $BaselinePath -PathType Leaf) -and $LastGoodApplication -ge 0 -and $LastGoodSystem -ge 0) {
    Write-Sec215AtomicJson -Path $BaselinePath -Value ([ordered]@{ at = Get-Sec215UtcNow; Application = $LastGoodApplication; System = $LastGoodSystem })
}
if (-not (Test-Path -LiteralPath $BaselinePath -PathType Leaf)) { throw ('baseline missing: ' + $BaselinePath) }

$runId = [guid]::NewGuid().ToString('N')
$runStartedAt = Get-Sec215UtcNow
Write-Sec215AtomicJson -Path (Join-Path $RoundPath 'ROUND_RUN.json') -Value ([ordered]@{ schemaVersion = 1; runId = $runId; startedAt = $runStartedAt })

$qtIdentity = $null
if (-not $SkipActions) {
    if ($QtPid -le 0) { throw 'QtPid required when actions are enabled' }
    try { $qtIdentity = Get-Sec215ProcessIdentity -ProcessId $QtPid } catch { throw ('Qt process missing: ' + $QtPid) }
    $qtProcess = Get-Process -Id $QtPid -ErrorAction Stop
    if (($qtProcess.ProcessName + '.exe') -ne $QtProcessName) { throw ('Qt process name mismatch: ' + $qtProcess.ProcessName) }
    if (-not [string]::IsNullOrWhiteSpace($ExpectedExeSha)) {
        $actualSha = (Get-FileHash -LiteralPath $qtIdentity.executablePath -Algorithm SHA256).Hash
        if ($actualSha -ne $ExpectedExeSha) { throw ('Qt EXE SHA mismatch: ' + $actualSha) }
    }
}

function Test-Sec215RoundStopMarker {
    return (Test-Path -LiteralPath (Join-Path $RoundPath 'STOP_NEW_BUSINESS.json') -PathType Leaf)
}

function Get-Sec215ResourceAgeMs {
    $path = Join-Path $RoundPath 'resource-samples.ndjson'
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return 999999 }
    $stream = $null; $reader = $null
    try {
        $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        $reader = [IO.StreamReader]::new($stream, [Text.UTF8Encoding]::new($false), $false)
        $text = $reader.ReadToEnd()
        $lastNewline = $text.LastIndexOf("`n")
        if ($lastNewline -lt 0) { return 999999 }
        $complete = $text.Substring(0, $lastNewline)
        $last = $null
        foreach ($candidate in @($complete -split "`r?`n")) { if (-not [string]::IsNullOrWhiteSpace($candidate)) { $last = $candidate } }
        if (-not $last) { return 999999 }
        $record = $last | ConvertFrom-Json -ErrorAction Stop
        if ($null -eq $record.at) { return 999999 }
        return [int][Math]::Round(([DateTime]::UtcNow - ([datetimeoffset]$record.at).UtcDateTime).TotalMilliseconds)
    } catch {
        return 999999
    } finally {
        if ($reader) { $reader.Dispose() }
        if ($stream) { $stream.Dispose() }
    }
}

function New-Sec215HardEvidence {
    $rows = @(Get-CimInstance Win32_Process | Select-Object ProcessId, ParentProcessId, Name, CreationDate, ExecutablePath, CommandLine)
    $buildNames = @('cmake.exe', 'msbuild.exe', 'cl.exe', 'link.exe', 'nvcc.exe', 'ninja.exe', 'ctest.exe', 'vcbuild.exe')
    $buildCount = 0
    $qtRows = New-Object System.Collections.Generic.List[object]
    foreach ($row in $rows) {
        $name = ([string]$row.Name).ToLowerInvariant()
        if ($buildNames -contains $name) { $buildCount++ }
        if ($name -eq $QtProcessName.ToLowerInvariant()) { $qtRows.Add($row) }
    }
    $ownQt = 0
    $otherQt = 0
    foreach ($row in $qtRows) {
        if ([int]$row.ProcessId -eq $QtPid) { $ownQt++ } else { $otherQt++ }
    }
    $identityOk = $false
    if ($null -ne $qtIdentity) {
        try {
            $now = Get-Sec215ProcessIdentity -ProcessId $QtPid
            $identityOk = ([string]$now.processStartTimeUtc -eq [string]$qtIdentity.processStartTimeUtc -and [string]$now.executablePath -eq [string]$qtIdentity.executablePath)
        } catch { $identityOk = $false }
    }
    return [ordered]@{
        at = Get-Sec215UtcNow
        buildCount = $buildCount
        ownQt = $ownQt
        otherQt = $otherQt
        resourceAgeMs = Get-Sec215ResourceAgeMs
        identityOk = $identityOk
        stopMarkerPresent = Test-Sec215RoundStopMarker
        qtPid = $QtPid
        qtPath = if ($qtIdentity) { [string]$qtIdentity.executablePath } else { $null }
    }
}

$session = $null
try {
    $session = Start-Sec215RoundSession -RoundPath $RoundPath -ConfigPath $ConfigPath -SessionScriptPath $SessionScriptPath -QueryScriptPath $QueryScriptPath -NativeTypePath (Join-Path $PSScriptRoot 'Sec215.Native.cs') -BaselinePath $BaselinePath -LastGoodApplication $LastGoodApplication -LastGoodSystem $LastGoodSystem -WorkerStopGraceMs $WorkerStopGraceMs -StdoutPath (Join-Path $RoundPath 'worker-session.stdout.log') -StderrPath (Join-Path $RoundPath 'worker-session.stderr.log')
} catch {
    $failure = [ordered]@{ schemaVersion = 1; at = Get-Sec215UtcNow; round = Split-Path -Leaf $RoundPath; runId = $runId; stage = 'session-start'; error = $_.Exception.Message; acceptanceValid = $false; completionStatus = 'NC' }
    Write-Sec215AtomicJson -Path (Join-Path $RoundPath 'ROUND_ACCEPTANCE.json') -Value $failure
    exit 3
}

$callerResults = @{}
$actionFailure = $null
$sessionStopped = $false
$acceptanceWritten = $false
$controllerError = $null
$stopResult = $null
$ledger = $null
$final = $null
$finalizeProcess = $null
$ledgerPath = Join-Path $RoundPath 'ACTION_LEDGER.json'
try {
    if ($TestFaultAfterSession) { throw 'test fault after session start' }
    if (-not $SkipActions) {
        $timelinePath = Join-Path $RoundPath 'action-timeline.ndjson'
        $resultsDir = Join-Path $RoundPath 'action-results'
        $shotsDir = Join-Path $RoundPath 'action-shots'
        New-Item -ItemType Directory -Force -Path $resultsDir | Out-Null
        New-Item -ItemType Directory -Force -Path $shotsDir | Out-Null
        foreach ($intent in $intents) {
            if (Test-Sec215RoundStopMarker) { $actionFailure = 'STOP marker present before ' + $intent; break }
            $hardEvidencePath = Join-Path $RoundPath 'hard-evidence.json'
            Write-Sec215AtomicJson -Path $hardEvidencePath -Value (New-Sec215HardEvidence)
            $callerPath = Join-Path $CallersDir ($intent + '.caller.ps1')
            if (-not (Test-Path -LiteralPath $callerPath -PathType Leaf)) { $actionFailure = 'caller missing: ' + $callerPath; break }
            $resultPath = Join-Path $resultsDir ($intent + '.json')
            $callerArgs = @(
                '-NoProfile', '-File', $callerPath, '-RoundPath', $RoundPath,
                '-HardEvidencePath', $hardEvidencePath, '-ActionScriptPath', $ActionScriptPath,
                '-CatalogPath', $CatalogPath, '-QtPid', [string]$QtPid, '-QtProcessName', $QtProcessName,
                '-QtWindowTitleContains', $QtWindowTitleContains, '-ResultPath', $resultPath,
                '-TimelinePath', $timelinePath, '-ScreenshotDir', $shotsDir,
                '-InputMarkerPath', (Join-Path $RoundPath ('input-' + $intent + '.marker'))
            )
            if ($ActionTimeoutMs -gt 0) { $callerArgs += @('-ActionTimeoutMs', [string]$ActionTimeoutMs) }
            $catalogTimeout = 300000
            $entry = @($catalog.actions | Where-Object { [string]$_.intentId -eq $intent })[0]
            if ($entry -and $null -ne $entry.timeoutMs) { $catalogTimeout = [int]$entry.timeoutMs }
            $callerWaitMs = if ($ActionTimeoutMs -gt 0) { $ActionTimeoutMs } else { $catalogTimeout }
            $callerWaitMs += 30000
            $callerStartedAt = Get-Sec215UtcNow
            $caller = Start-Process -FilePath (Get-Command pwsh -ErrorAction Stop).Source -ArgumentList $callerArgs -PassThru -WindowStyle Hidden
            $timedOut = $false
            if (-not $caller.WaitForExit($callerWaitMs)) {
                $timedOut = $true
                try { if (-not $caller.HasExited) { $caller.Kill() } } catch {}
                try { [void]$caller.WaitForExit(5000) } catch {}
            }
            $callerCompletedAt = Get-Sec215UtcNow
            $exitCode = if ($caller.HasExited) { $caller.ExitCode } else { $null }
            $callerResultSha = if (Test-Path -LiteralPath $resultPath -PathType Leaf) { (Get-FileHash -LiteralPath $resultPath -Algorithm SHA256).Hash } else { $null }
            $callerResults[$intent] = [ordered]@{
                runId = $runId; startedAt = $callerStartedAt; completedAt = $callerCompletedAt
                exitCode = $exitCode; timedOut = [bool]$timedOut; resultSha256 = $callerResultSha
                error = if ($timedOut) { 'caller timeout' } else { $null }
            }
            if ($timedOut -or $exitCode -ne 0) {
                $actionFailure = if ($timedOut) { 'caller timeout: ' + $intent } else { 'caller failed: ' + $intent + ' rc=' + $exitCode }
                break
            }
        }
    }

    $ledger = Get-Sec215ActionLedger -RoundPath $RoundPath -IntentIds $intents -RunId $runId -RunStartedAt $runStartedAt -CallerResults $callerResults -OutPath $ledgerPath

    $final = Request-Sec215RoundFinal -RoundPath $RoundPath -FinalResponsePath (Join-Path $RoundPath 'event-final-response.json') -FinalQueryWaitMs $FinalQueryWaitMs
    $stopResult = Stop-Sec215RoundSession -Session $session -WorkerStopGraceMs $WorkerStopGraceMs
    $sessionStopped = $true

    $finalizeProcess = Start-Process -FilePath (Get-Command pwsh -ErrorAction Stop).Source -ArgumentList @(
        '-NoProfile', '-File', $FinalizeScriptPath,
        '-FinalResponsePath', $final.ResponsePath,
        '-OutDir', $RoundPath,
        '-CleanupResultPath', $session.Paths.cleanup,
        '-ActionLedgerPath', $ledgerPath,
        '-AttributionValid', $(if ($ledger.actionsComplete) { '1' } else { '0' }),
        '-QueueDumpCutoff', $final.EndCut
    ) -PassThru -WindowStyle Hidden -Wait

    $finalStatePath = Join-Path $RoundPath 'FINAL_EVENT_STATE.json'
    $acceptance = Write-Sec215RoundAcceptance -RoundPath $RoundPath -LedgerPath $ledgerPath -FinalStatePath $finalStatePath -CleanupResultPath $session.Paths.cleanup -OutPath (Join-Path $RoundPath 'ROUND_ACCEPTANCE.json')
    $cleanupValid = ($null -ne $stopResult -and $stopResult.CleanupValid -eq $true -and -not $stopResult.Forced)
    $acceptance['finalizeExitCode'] = $finalizeProcess.ExitCode
    $acceptance['actionFailure'] = $actionFailure
    $acceptance['finalQueryTimedOut'] = [bool]$final.TimedOut
    $acceptance['sessionExitCode'] = $stopResult.ExitCode
    $acceptance['sessionForcedStop'] = [bool]$stopResult.Forced
    $acceptance['cleanupPresent'] = [bool]$stopResult.CleanupPresent
    $acceptance['cleanupValid'] = [bool]$cleanupValid
    if (-not $cleanupValid) {
        $acceptance['acceptanceValid'] = $false
        $acceptance['completionStatus'] = 'NC'
    }
    Write-Sec215AtomicJson -Path (Join-Path $RoundPath 'ROUND_ACCEPTANCE.json') -Value $acceptance
    $acceptanceWritten = $true
} catch {
    $controllerError = $_.Exception.Message
} finally {
    if (-not $sessionStopped -and $null -ne $session) {
        try {
            $stopResult = Stop-Sec215RoundSession -Session $session -WorkerStopGraceMs $WorkerStopGraceMs
        } catch {
            if (-not $controllerError) { $controllerError = $_.Exception.Message }
            $stopResult = $null
        }
        $sessionStopped = $true
    }
    if (-not $acceptanceWritten) {
        $cleanup = $null
        if ($null -ne $session -and (Test-Path -LiteralPath $session.Paths.cleanup -PathType Leaf)) {
            $cleanup = Read-Sec215Json -Path $session.Paths.cleanup
        }
        $failure = [ordered]@{
            schemaVersion = 1; at = Get-Sec215UtcNow; round = Split-Path -Leaf $RoundPath; runId = $runId
            stage = 'controller'; error = $controllerError; actionFailure = $actionFailure
            ledgerPath = $ledgerPath; finalQueryTimedOut = if ($final) { [bool]$final.TimedOut } else { $null }
            sessionExited = if ($stopResult) { [bool]$stopResult.Exited } else { $null }
            sessionForcedStop = if ($stopResult) { [bool]$stopResult.Forced } else { $null }
            cleanup = $cleanup; acceptanceValid = $false; completionStatus = 'NC'
        }
        Write-Sec215AtomicJson -Path (Join-Path $RoundPath 'ROUND_ACCEPTANCE.json') -Value $failure
        $acceptanceWritten = $true
    }
}

if ($controllerError) { exit 2 }
if ($null -ne $finalizeProcess -and $finalizeProcess.ExitCode -ne 0) { exit 2 }
$finalAcceptance = Read-Sec215Json -Path (Join-Path $RoundPath 'ROUND_ACCEPTANCE.json')
if ($null -ne $finalAcceptance -and $finalAcceptance.acceptanceValid -eq $true) { exit 0 }
exit 2
