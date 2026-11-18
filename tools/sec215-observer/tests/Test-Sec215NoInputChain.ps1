param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-v7-chain-20261118',
    [int]$TimeoutSeconds = 240
)
$ErrorActionPreference = 'Stop'
# Dynamic no-input chain harness: it runs the real outer-host/inner-observer, the real
# WorkerSession/event-worker/query-increment and the real finalize path. The product window
# is replaced by a test-only WinForms stand-in process named QtFeatureManual.exe. No action
# engine, no SendInput and no product GUI input is invoked. The harness never deletes an
# existing evidence directory; it creates a unique subdirectory when one is non-empty.
# Process ownership: the harness itself and its ancestors are excluded; BasePath/RoundPath
# command-line references alone are diagnostic and never authorize termination; only
# registered roots with verified creation time/image and their verified descendants may be
# cleaned up, and identity is re-checked immediately before every termination.
$root = Split-Path -Parent $PSScriptRoot
$outer = Join-Path $root 'runtime\outer-host.ps1'
$inner = Join-Path $root 'runtime\inner-observer.ps1'
$gate = Join-Path $PSScriptRoot 'Test-Sec215HandshakeGate.ps1'
$stubQtScript = Join-Path $PSScriptRoot 'Stub-QtWindow.ps1'
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $PSScriptRoot 'Sec215.ProcessOwnership.ps1')
$chainText = Get-Content -LiteralPath $PSCommandPath -Raw -Encoding UTF8
$actionEnginePattern = 'Invoke-' + 'Sec215Action'
$checks = New-Object System.Collections.Generic.List[object]
$failures = New-Object System.Collections.Generic.List[string]
function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $failures.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}
function Read-Json([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    try { return Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json -ErrorAction Stop } catch { return $null }
}
function Get-Sha([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash }
function Get-ChainProcRows {
    return @(Get-CimInstance Win32_Process | Select-Object ProcessId, ParentProcessId, Name, CreationDate, ExecutablePath, CommandLine)
}
function Get-ChainSnapshot([string]$RoundPath, [string]$BasePath, [hashtable]$KnownRoots) {
    return Get-Sec215ProcessOwnership -Rows (Get-ChainProcRows) -KnownRoots $KnownRoots -HarnessPid $PID -RoundPath $RoundPath -BasePath $BasePath
}
function Test-ChainProcessIdentity([int]$ProcessId, $ExpectedTicks, [string]$ExpectedPath) {
    $row = @(Get-CimInstance Win32_Process -Filter ("ProcessId=" + $ProcessId) -ErrorAction SilentlyContinue | Select-Object ProcessId, CreationDate, ExecutablePath)[0]
    if ($null -eq $row) { return [ordered]@{ alive = $false; matches = $false; reason = 'process exited'; ticks = $null; executablePath = $null } }
    $ticks = ConvertTo-Sec215UtcTicks $row.CreationDate
    $path = [string]$row.ExecutablePath
    $matches = ($null -ne $ExpectedTicks -and $null -ne $ticks -and [int64]$ticks -eq [int64]$ExpectedTicks -and
        -not [string]::IsNullOrWhiteSpace($path) -and ([string]::IsNullOrWhiteSpace($ExpectedPath) -or $path -eq $ExpectedPath))
    return [ordered]@{ alive = $true; matches = $matches; ticks = $ticks; executablePath = $path }
}

if (Test-Path -LiteralPath $EvidenceDir) {
    $existing = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existing.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }
$stubDir = Join-Path $EvidenceDir 'stub'
New-Item -ItemType Directory -Force -Path $stubDir | Out-Null

$roundName = 'noinput-' + [guid]::NewGuid().ToString('N').Substring(0, 12)
$round = Join-Path $EvidenceDir $roundName
$seenPath = Join-Path $round 'priority-ready-seen.json'
$startPath = Join-Path $round 'start.json'
$endPath = Join-Path $round 'end.json'
$endCutPath = Join-Path $round 'END_CUT.json'
$readbackPath = Join-Path $round 'priority-readback.json'
$statusPath = Join-Path $round 'event-query-status.json'
$qtExitsPath = Join-Path $round 'qt-process-exits.json'
$sessionStartPath = Join-Path $round 'event-session-start.json'
$stubReadyPath = Join-Path $round 'stub-qt-ready.json'
$outerGate = Join-Path $EvidenceDir ('OUTER_GATE_' + $roundName + '_141_20261114.START.json')
$outerPriorityReadyPath = Join-Path $EvidenceDir ('OUTER_OBSERVER_PRIORITY_READY_' + $roundName + '.json')
$gateOut = Join-Path $EvidenceDir 'HANDSHAKE_GATE.json'
$entryLabel = 'synthetic-noinput;stub Qt window;no action engine;no input APIs'

$tokenHead = 'SEC215-NOINPUT-HEAD-' + [guid]::NewGuid().ToString('N')
$tokenExe = Join-Path $stubDir 'token-fixture.bin'
[IO.File]::WriteAllText($tokenExe, ('token fixture for -Exe/-ExpectedSha/-Head only; embedded head=' + $tokenHead + "`n"), (New-Object System.Text.ASCIIEncoding))
$seed = Join-Path $EvidenceDir 'seed-layout.ini'
[IO.File]::WriteAllText($seed, "[layout]`nname=noinput`n", (New-Object System.Text.ASCIIEncoding))
$winPs = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
if (-not (Test-Path -LiteralPath $winPs -PathType Leaf)) { throw ('Windows PowerShell host missing: ' + $winPs) }
$stubQtExe = Join-Path $stubDir 'QtFeatureManual.exe'
Copy-Item -LiteralPath $winPs -Destination $stubQtExe -Force
$launcher = Join-Path $stubDir 'launcher.cmd'
$launcherText = '@echo off' + "`r`n" + 'start "" "' + $stubQtExe + '" -NoProfile -ExecutionPolicy Bypass -STA -File "' + $stubQtScript + '" -RoundPath "' + $round + '" -AutoCloseMs 15000' + "`r`n" + 'exit /b 0' + "`r`n"
[IO.File]::WriteAllText($launcher, $launcherText, (New-Object System.Text.ASCIIEncoding))

$windowStart = (Get-Date).AddMinutes(-1)
$businessStop = (Get-Date).AddMinutes(2)
$hardEnd = (Get-Date).AddMinutes(5)
$outerStdout = Join-Path $EvidenceDir 'outer.stdout.log'
$outerStderr = Join-Path $EvidenceDir 'outer.stderr.log'
$timedOut = $false
$outerKilled = $false
$forcedCleanup = $false
$preSnapshot = $null
$postSnapshot = $null
$cleanupFailures = @()
$observerPid = 0
$observerSource = 'none'
$outerProcess = $null
$gateRc = 127
try {
    # Start-Process joins an ArgumentList array with spaces without quoting; the spaced
    # EntryLabel must therefore carry its own quotes so outer receives one argument.
    $outerArgs = @('-NoProfile', '-File', $outer,
        '-ObserverScript', $inner, '-ObserverScriptSha', (Get-Sha $inner),
        '-RoundName', $roundName, '-Exe', $tokenExe, '-ExpectedSha', (Get-Sha $tokenExe), '-Head', $tokenHead,
        '-Launcher', $launcher, '-BasePath', $EvidenceDir, '-CapRoot', $EvidenceDir,
        '-WindowStart', $windowStart.ToString('o'), '-BusinessStop', $businessStop.ToString('o'), '-HardEnd', $hardEnd.ToString('o'),
        '-SeedLayoutPath', $seed, '-SeedLayoutSha', (Get-Sha $seed),
        '-DataLabel', 'synthetic-noinput', '-EntryLabel', ('"' + $entryLabel + '"'),
        '-WorkerReadyGraceMs', '30000', '-FinalQueryWaitMs', '30000', '-WorkerStopGraceMs', '5000',
        '-EventQueryIntervalMs', '5000', '-QueryTimeoutMs', '20000')
    $outerProcess = Start-Process -FilePath $pwsh -ArgumentList $outerArgs -PassThru -WindowStyle Hidden -RedirectStandardOutput $outerStdout -RedirectStandardError $outerStderr
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline -and -not $outerProcess.HasExited) {
        if ((Test-Path -LiteralPath $seenPath) -and (Test-Path -LiteralPath $startPath)) { break }
        Start-Sleep -Milliseconds 200
    }
    if (-not $outerProcess.WaitForExit([int]($TimeoutSeconds * 1000))) { $timedOut = $true }
    if ((Test-Path -LiteralPath $seenPath) -and (Test-Path -LiteralPath $startPath) -and (Test-Path -LiteralPath $outerGate)) {
        & $pwsh -NoProfile -File $gate -RoundPath $round -OuterGatePath $outerGate -OutPath $gateOut *> (Join-Path $EvidenceDir 'handshake-gate.log')
        $gateRc = $LASTEXITCODE
    }
} catch {
    Add-Check 'harness' $false $_.Exception.Message
} finally {
    # Register this round's roots from verified sources. The harness body and its ancestor
    # chain are excluded later by Get-Sec215ProcessOwnership.
    $knownRoots = @{}
    if ($outerProcess) {
        $outerTicks = ConvertTo-Sec215UtcTicks $outerProcess.StartTime
        $outerPath = ''
        try { $outerPath = [string]$outerProcess.Path } catch {}
        $knownRoots[[int]$outerProcess.Id] = [ordered]@{ createdTicks = $outerTicks; executablePath = $outerPath; source = 'outer-handle' }
    }
    $outerGateStart = Read-Json $outerGate
    $priorityReadyEvidence = Read-Json $outerPriorityReadyPath
    $observerIdentity = $null
    if ($outerGateStart -and [int]$outerGateStart.observerPid -gt 0) {
        $observerPid = [int]$outerGateStart.observerPid
        $observerIdentity = $outerGateStart.observerIdentity
        $observerSource = 'outer-start'
    } elseif ($priorityReadyEvidence -and [int]$priorityReadyEvidence.observerPid -gt 0) {
        $observerPid = [int]$priorityReadyEvidence.observerPid
        $observerIdentity = $priorityReadyEvidence.observerIdentity
        $observerSource = 'priority-ready'
    }
    if ($observerPid -gt 0 -and $null -ne $observerIdentity) {
        $knownRoots[$observerPid] = [ordered]@{
            createdTicks = ConvertTo-Sec215UtcTicks $observerIdentity.processStartTimeUtc
            executablePath = [string]$observerIdentity.executablePath
            source = ('observer-' + $observerSource)
        }
    }
    $sessionStartEvidence = Read-Json $sessionStartPath
    if ($sessionStartEvidence) {
        $sid = [int]$sessionStartEvidence.sessionPid
        if ($sid -gt 0) {
            $sIdentity = $sessionStartEvidence.sessionIdentity
            $knownRoots[$sid] = [ordered]@{
                createdTicks = if ($sIdentity) { ConvertTo-Sec215UtcTicks $sIdentity.processStartTimeUtc } else { $null }
                executablePath = if ($sIdentity) { [string]$sIdentity.executablePath } else { '' }
                source = 'session-json'
            }
        }
        $workerIdentityRecord = if ($sessionStartEvidence.workerIdentity -and $sessionStartEvidence.workerIdentity.identity) { $sessionStartEvidence.workerIdentity.identity } else { $null }
        $wid = if ($workerIdentityRecord) { [int]$workerIdentityRecord.pid } else { 0 }
        if ($wid -le 0) { $wid = [int]$sessionStartEvidence.workerPid }
        if ($wid -gt 0) {
            $knownRoots[$wid] = [ordered]@{
                createdTicks = if ($workerIdentityRecord) { ConvertTo-Sec215UtcTicks $workerIdentityRecord.processStartTimeUtc } else { $null }
                executablePath = if ($workerIdentityRecord) { [string]$workerIdentityRecord.executablePath } else { '' }
                source = 'worker-identity'
            }
        }
    }
    $stubReadyEvidence = Read-Json $stubReadyPath
    if ($stubReadyEvidence -and [int]$stubReadyEvidence.pid -gt 0) {
        $knownRoots[[int]$stubReadyEvidence.pid] = [ordered]@{
            createdTicks = ConvertTo-Sec215UtcTicks $stubReadyEvidence.processStartTimeUtc
            executablePath = [string]$stubReadyEvidence.executablePath
            source = 'stub-ready'
        }
    }
    # Failure path with no outer START/priority-ready: bind the leftover inner by the exact
    # inner script, dedicated RoundName and BasePath, and only when it is a child of the
    # registered outer process. This is registration, not a command-line kill authorization.
    if ($observerPid -eq 0 -and $outerProcess) {
        $bindRows = @(Get-ChainProcRows)
        foreach ($row in $bindRows) {
            $commandLine = [string]$row.CommandLine
            if ([string]::IsNullOrWhiteSpace($commandLine)) { continue }
            if ($commandLine.IndexOf($inner, [StringComparison]::OrdinalIgnoreCase) -lt 0) { continue }
            if ($commandLine.IndexOf('-RoundName ' + $roundName, [StringComparison]::Ordinal) -lt 0) { continue }
            if ($commandLine.IndexOf('-BasePath ' + $EvidenceDir, [StringComparison]::OrdinalIgnoreCase) -lt 0) { continue }
            $cursor = [int]$row.ProcessId
            $isDescendant = $false
            $guard = 0
            while ($cursor -gt 0 -and $guard -lt 32) {
                $parentRow = @($bindRows | Where-Object { [int]$_.ProcessId -eq $cursor })[0]
                if ($null -eq $parentRow) { break }
                $parent = [int]$parentRow.ParentProcessId
                if ($parent -eq [int]$outerProcess.Id) { $isDescendant = $true; break }
                $cursor = $parent
                $guard++
            }
            if ($isDescendant) {
                $observerPid = [int]$row.ProcessId
                $knownRoots[$observerPid] = [ordered]@{
                    createdTicks = ConvertTo-Sec215UtcTicks $row.CreationDate
                    executablePath = [string]$row.ExecutablePath
                    source = 'observer-command-binding'
                }
                $observerSource = 'command-binding'
                break
            }
        }
    }
    # PRE snapshot BEFORE any termination.
    $preSnapshot = Get-ChainSnapshot $round $EvidenceDir $knownRoots
    $preCleanupRecord = [ordered]@{
        schemaVersion = 1; at = (Get-Date).ToUniversalTime().ToString('o'); round = $round; basePath = $EvidenceDir
        knownRoots = @($knownRoots.Keys); observerPid = $observerPid; observerSource = $observerSource
        owned = @($preSnapshot.owned); unowned = @($preSnapshot.unowned); failures = @($preSnapshot.failures)
        excludedPids = @($preSnapshot.excludedPids); outerAlive = [bool]($outerProcess -and -not $outerProcess.HasExited)
    }
    $preCleanupRecord | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $EvidenceDir 'PRE_CLEANUP_RESIDUALS.json') -Encoding UTF8
    $cleanupFailures = New-Object System.Collections.Generic.List[object]
    # The outer process handle is already held; verify identity before using it.
    if ($outerProcess -and -not $outerProcess.HasExited) {
        $outerExpected = $knownRoots[[int]$outerProcess.Id]
        $outerCheck = Test-ChainProcessIdentity ([int]$outerProcess.Id) $outerExpected.createdTicks ([string]$outerExpected.executablePath)
        if ($outerCheck.alive -and $outerCheck.matches) {
            try { $outerProcess.Kill(); $null = $outerProcess.WaitForExit(5000); $outerKilled = $true; $forcedCleanup = $true } catch { $cleanupFailures.Add([ordered]@{ pid = [int]$outerProcess.Id; reason = $_.Exception.Message }) }
        } elseif ($outerCheck.alive) {
            $cleanupFailures.Add([ordered]@{ pid = [int]$outerProcess.Id; reason = 'outer identity changed before termination'; observedTicks = $outerCheck.ticks; observedPath = $outerCheck.executablePath })
        }
    }
    # Only PRE-owned, terminable rows; re-verify creation time/image immediately before kill.
    foreach ($item in @($preSnapshot.owned)) {
        if (-not $item.terminable) { continue }
        if ($outerProcess -and [int]$item.pid -eq [int]$outerProcess.Id) { continue }
        $check = Test-ChainProcessIdentity ([int]$item.pid) $item.createdTicks ([string]$item.executablePath)
        if (-not $check.alive) { continue }
        if (-not $check.matches) {
            $cleanupFailures.Add([ordered]@{ pid = [int]$item.pid; reason = 'identity changed before termination'; expectedTicks = $item.createdTicks; observedTicks = $check.ticks; expectedPath = $item.executablePath; observedPath = $check.executablePath })
            continue
        }
        try { Stop-Process -Id ([int]$item.pid) -Force -ErrorAction Stop; $forcedCleanup = $true } catch { $cleanupFailures.Add([ordered]@{ pid = [int]$item.pid; reason = $_.Exception.Message }) }
    }
    Start-Sleep -Milliseconds 500
    $postSnapshot = Get-ChainSnapshot $round $EvidenceDir $knownRoots
    $postCleanupRecord = [ordered]@{
        schemaVersion = 1; at = (Get-Date).ToUniversalTime().ToString('o'); round = $round; basePath = $EvidenceDir
        owned = @($postSnapshot.owned); unowned = @($postSnapshot.unowned); failures = @($postSnapshot.failures)
        cleanupFailures = @($cleanupFailures.ToArray()); forcedCleanup = [bool]$forcedCleanup; outerKilled = [bool]$outerKilled
    }
    $postCleanupRecord | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $EvidenceDir 'POST_CLEANUP_RESIDUALS.json') -Encoding UTF8
}

$outerExit = if ($outerProcess -and $outerProcess.HasExited) { $outerProcess.ExitCode } else { $null }
$start = Read-Json $startPath
$end = Read-Json $endPath
$endCut = Read-Json $endCutPath
$seen = Read-Json $seenPath
$wait = Read-Json (Join-Path $round 'priority-wait-start.json')
$readback = Read-Json $readbackPath
$status = Read-Json $statusPath
$finalState = Read-Json (Join-Path $round 'FINAL_EVENT_STATE.json')
$stubQtReady = Read-Json $stubReadyPath
$qtExits = @(Read-Json $qtExitsPath)
$gateResult = Read-Json $gateOut
$inputMarkers = @(Get-ChildItem -LiteralPath $round -Filter 'input-*.marker' -File -ErrorAction SilentlyContinue)
$stopMarkers = @()
foreach ($name in @('STOP_NEW_BUSINESS.json', 'STOP_0840.json', 'COORDINATOR_HOLD.json', 'FIRST_STOP.json')) {
    if (Test-Path -LiteralPath (Join-Path $EvidenceDir $name)) { $stopMarkers += $name }
}
foreach ($f in @(Get-ChildItem -LiteralPath $EvidenceDir -Filter 'OBSERVED_STOP_*.json' -File -ErrorAction SilentlyContinue)) { $stopMarkers += $f.Name }
foreach ($f in @(Get-ChildItem -LiteralPath $EvidenceDir -Filter 'OUTER_GATE_STOP_*.json' -File -ErrorAction SilentlyContinue)) { $stopMarkers += $f.Name }
$stubExit = @($qtExits | Where-Object { $null -ne $_ -and [int]$_.pid -eq [int]$stubQtReady.pid })[0]
$tokenIdentity = [ordered]@{ path = $tokenExe; sha256 = (Get-Sha $tokenExe); head = $tokenHead; role = 'token fixture for -Exe/-ExpectedSha/-Head' }
$stubIdentity = [ordered]@{ path = $stubQtExe; sha256 = (Get-Sha $stubQtExe); source = $winPs; role = 'actual running stub Qt process' }
$stubReadyTicks = if ($stubQtReady) { ConvertTo-Sec215UtcTicks $stubQtReady.processStartTimeUtc } else { $null }
$stubExitTicks = if ($stubExit) { ConvertTo-Sec215UtcTicks $stubExit.created } else { $null }
$stubExitCommandNormalized = if ($stubExit) { ([string]$stubExit.command).Replace('\', '/') } else { '' }
$stubExeNormalized = ([IO.Path]::GetFullPath($stubQtExe)).Replace('\', '/')

$testResult = [ordered]@{
    schemaVersion = 1
    at = (Get-Date).ToUniversalTime().ToString('o')
    evidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path
    roundName = $roundName
    chain = 'real outer-host + real inner-observer + real WorkerSession + stub Qt window; synthetic-noinput; no action engine; no SendInput'
    expectedEntryLabel = $entryLabel
    tokenExe = $tokenIdentity
    stubQtExe = $stubIdentity
    outerExit = $outerExit
    timedOut = [bool]$timedOut
    outerKilled = [bool]$outerKilled
    forcedCleanup = [bool]$forcedCleanup
    observerPid = $observerPid
    observerSource = $observerSource
    preCleanup = $preSnapshot
    postCleanup = $postSnapshot
    cleanupFailures = @($cleanupFailures)
    gateExitCode = $gateRc
    actionEngineReferenced = [bool]($chainText -match $actionEnginePattern)
    inputMarkerCount = $inputMarkers.Count
    files = [ordered]@{
        start = $startPath; seen = $seenPath; end = $endPath; endCut = $endCutPath; readback = $readbackPath
        status = $statusPath; qtExits = $qtExitsPath; outerGate = $outerGate; gateResult = $gateOut
        workerReady = (Join-Path $round 'event-worker-ready.json')
        sessionStart = $sessionStartPath
        sessionCleanup = (Join-Path $round 'event-session-cleanup.json')
        finalState = (Join-Path $round 'FINAL_EVENT_STATE.json')
        stubQtReady = $stubReadyPath
    }
    start = $start
    seen = $seen
    wait = $wait
    readback = $readback
    status = $status
    end = $end
    endCut = $endCut
    finalState = $finalState
    stubQtReady = $stubQtReady
    stubQtExit = $stubExit
    gate = $gateResult
    stopMarkers = @($stopMarkers)
    checks = @($checks.ToArray())
    failures = @($failures.ToArray())
}

Add-Check 'chain.token_vs_stub_distinct' ($tokenIdentity.sha256 -ne $stubIdentity.sha256 -and $tokenIdentity.path -ne $stubIdentity.path) ''
Add-Check 'chain.stub_qt_window_seen' ($null -ne $stubQtReady -and [int]$stubQtReady.pid -gt 0) $(if ($stubQtReady) { 'pid=' + $stubQtReady.pid } else { 'no stub window' })
$stubTickDelta = if ($null -ne $stubReadyTicks -and $null -ne $stubExitTicks) { [Math]::Abs([int64]$stubReadyTicks - [int64]$stubExitTicks) } else { $null }
Add-Check 'chain.stub_qt_identity_bound' ($null -ne $stubExit -and $null -ne $stubTickDelta -and [int64]$stubTickDelta -le 10000000 -and [int]$stubExit.pid -eq [int]$stubQtReady.pid -and ([string]$stubQtReady.executablePath).Replace('\', '/') -eq $stubExeNormalized -and [int]$stubExit.exit -eq 0 -and $stubExitCommandNormalized.Length -gt 0 -and $stubExitCommandNormalized.Contains($stubExeNormalized)) $(if ($stubExit) { 'pid=' + $stubExit.pid + ' tickDelta=' + [string]$stubTickDelta + ' readyPath=' + [string]$stubQtReady.executablePath } else { 'no exit record' })
Add-Check 'chain.entry_label_roundtrip' ($null -ne $start -and [string]$start.entry -eq $entryLabel) $(if ($start) { [string]$start.entry } else { 'no start.json' })
Add-Check 'chain.outer_exit_zero' ($outerExit -eq 0 -and -not $timedOut -and -not $outerKilled) ('exit=' + [string]$outerExit + ' timedOut=' + $timedOut + ' killed=' + $outerKilled)
Add-Check 'chain.handshake_gate' ($gateRc -eq 0 -and $null -ne $gateResult -and $gateResult.pass -eq $true) ('rc=' + $gateRc)
Add-Check 'chain.priority_before_qt' ($null -ne $start -and $start.prioritySetBeforeQt -eq $true) ([string]$start.prioritySetBeforeQt)
Add-Check 'chain.priority_readback_before_raise' ($null -ne $readback -and $null -ne $start -and $null -ne (ConvertTo-Sec215UtcTicks $readback.at) -and $null -ne (ConvertTo-Sec215UtcTicks $start.at) -and [int64](ConvertTo-Sec215UtcTicks $readback.at) -le [int64](ConvertTo-Sec215UtcTicks $start.at)) ([string]$readback.at + ' vs start ' + [string]$start.at)
Add-Check 'chain.worker_priority_recorded' ($null -ne $start -and -not [string]::IsNullOrWhiteSpace([string]$start.workerPriorityReadback) -and [string]$start.workerPriorityReadback -ne 'High') ([string]$start.workerPriorityReadback)
Add-Check 'chain.observer_identity_bound' ($null -eq $seen -or ($observerPid -gt 0 -and $observerSource -ne 'none')) ('pid=' + [string]$observerPid + ' source=' + $observerSource)
Add-Check 'chain.synthetic_labels' ($null -ne $start -and [string]$start.data -eq 'synthetic-noinput' -and [string]$start.entry -eq $entryLabel) ([string]$start.data + ' / ' + [string]$start.entry)
Add-Check 'chain.periodic_queries' ($null -ne $status -and $null -ne $start -and [int]$status.periodicQueryCount -ge 1 -and [int]$status.querySeq -gt [int]$start.firstQuerySeq -and [string]$status.lastQueryState -eq 'final') ('periodic=' + [string]$status.periodicQueryCount + ' seq=' + [string]$status.querySeq + ' first=' + [string]$start.firstQuerySeq)
Add-Check 'chain.end_seq_consistency' ($null -ne $end -and $null -ne $endCut -and $null -ne $status -and $null -ne $start -and [int]$end.endCutWorkerSeq -eq [int]$endCut.lastWorkerSeq -and [int]$end.finalWorkerSeq -eq [int]$status.querySeq -and [int]$end.finalWorkerSeq -gt [int]$end.endCutWorkerSeq -and [int]$end.endCutWorkerSeq -gt [int]$start.firstQuerySeq) ('cut=' + [string]$end.endCutWorkerSeq + ' final=' + [string]$end.finalWorkerSeq + ' status=' + [string]$status.querySeq + ' first=' + [string]$start.firstQuerySeq)
Add-Check 'chain.final_state_acceptance' ($null -ne $end -and $end.acceptanceValid -eq $true -and $null -ne $finalState -and $finalState.acceptanceValid -eq $true) ([string]$end.acceptanceValid)
Add-Check 'chain.cleanup_closed' ($null -ne $end -and $end.workerJobTerminated -eq $true -and $end.queryChildResidual -eq $false) ('job=' + [string]$end.workerJobTerminated + ' residual=' + [string]$end.queryChildResidual)
Add-Check 'chain.no_stop_markers' ($stopMarkers.Count -eq 0) (@($stopMarkers) -join ';')
Add-Check 'chain.no_input_markers' ($inputMarkers.Count -eq 0 -and -not [bool]($chainText -match $actionEnginePattern)) ('markers=' + $inputMarkers.Count)
$preOwnedCount = if ($preSnapshot) { @($preSnapshot.owned).Count } else { -1 }
$postOwnedCount = if ($postSnapshot) { @($postSnapshot.owned).Count } else { -1 }
$preFailureCount = if ($preSnapshot) { @($preSnapshot.failures).Count } else { -1 }
$postFailureCount = if ($postSnapshot) { @($postSnapshot.failures).Count } else { -1 }
$unownedCount = if ($preSnapshot) { @($preSnapshot.unowned).Count } else { -1 }
Add-Check 'chain.no_residual_processes' ($preOwnedCount -eq 0 -and $postOwnedCount -eq 0 -and $preFailureCount -eq 0 -and $postFailureCount -eq 0 -and @($cleanupFailures).Count -eq 0 -and -not $forcedCleanup) ('preOwned=' + $preOwnedCount + ' postOwned=' + $postOwnedCount + ' preFail=' + $preFailureCount + ' postFail=' + $postFailureCount + ' cleanupFail=' + @($cleanupFailures).Count + ' forced=' + $forcedCleanup + ' unowned=' + $unownedCount)
$testResult['checks'] = @($checks.ToArray())
$testResult['failures'] = @($failures.ToArray())
$testResult['pass'] = ($failures.Count -eq 0)
$resultPath = Join-Path $EvidenceDir 'TEST_RESULT.json'
$testResult | ConvertTo-Json -Depth 16 | Set-Content -LiteralPath $resultPath -Encoding UTF8
if ($failures.Count -gt 0) { Write-Output ('SEC215_NOINPUT_CHAIN_FAIL ' + $failures.Count); exit 1 }
Write-Output 'SEC215_NOINPUT_CHAIN_PASS'
exit 0
