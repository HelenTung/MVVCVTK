param(
    [string]$EvidenceDir = 'E:\ctdata\temp\sec215-noinput-chain-20261118',
    [int]$TimeoutSeconds = 240
)
$ErrorActionPreference = 'Stop'
# Dynamic no-input chain harness: it runs the real outer-host/inner-observer, the real
# WorkerSession/event-worker/query-increment and the real finalize path. The product window
# is replaced by a test-only WinForms stand-in process named QtFeatureManual.exe. No action
# engine, no SendInput and no product GUI is invoked.
$root = Split-Path -Parent $PSScriptRoot
$outer = Join-Path $root 'runtime\outer-host.ps1'
$inner = Join-Path $root 'runtime\inner-observer.ps1'
$gate = Join-Path $PSScriptRoot 'Test-Sec215HandshakeGate.ps1'
$stubQtScript = Join-Path $PSScriptRoot 'Stub-QtWindow.ps1'
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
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

if (Test-Path -LiteralPath $EvidenceDir) { Remove-Item -LiteralPath $EvidenceDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
$stubDir = Join-Path $EvidenceDir 'stub'
New-Item -ItemType Directory -Force -Path $stubDir | Out-Null

$roundName = 'noinput-' + [guid]::NewGuid().ToString('N').Substring(0, 12)
$round = Join-Path $EvidenceDir $roundName
$seenPath = Join-Path $round 'priority-ready-seen.json'
$startPath = Join-Path $round 'start.json'
$endPath = Join-Path $round 'end.json'
$outerGate = Join-Path $EvidenceDir ('OUTER_GATE_' + $roundName + '_141_20261114.START.json')
$gateOut = Join-Path $EvidenceDir 'HANDSHAKE_GATE.json'

$head = 'SEC215-NOINPUT-HEAD-' + [guid]::NewGuid().ToString('N')
$stubExe = Join-Path $stubDir 'stub-exe.bin'
[IO.File]::WriteAllText($stubExe, ('chain stand-in exe; embedded head=' + $head + "`n"), (New-Object System.Text.ASCIIEncoding))
$seed = Join-Path $EvidenceDir 'seed-layout.ini'
[IO.File]::WriteAllText($seed, "[layout]`nname=noinput`n", (New-Object System.Text.ASCIIEncoding))
$winPs = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
if (-not (Test-Path -LiteralPath $winPs -PathType Leaf)) { throw ('Windows PowerShell host missing: ' + $winPs) }
$fakeQt = Join-Path $stubDir 'QtFeatureManual.exe'
Copy-Item -LiteralPath $winPs -Destination $fakeQt -Force
$launcher = Join-Path $stubDir 'launcher.cmd'
$launcherText = '@echo off' + "`r`n" + 'start "" "' + $fakeQt + '" -NoProfile -ExecutionPolicy Bypass -STA -File "' + $stubQtScript + '" -RoundPath "' + $round + '" -AutoCloseMs 15000' + "`r`n" + 'exit /b 0' + "`r`n"
[IO.File]::WriteAllText($launcher, $launcherText, (New-Object System.Text.ASCIIEncoding))

$windowStart = (Get-Date).AddMinutes(-1)
$businessStop = (Get-Date).AddMinutes(2)
$hardEnd = (Get-Date).AddMinutes(5)
$outerStdout = Join-Path $EvidenceDir 'outer.stdout.log'
$outerStderr = Join-Path $EvidenceDir 'outer.stderr.log'
$timedOut = $false
$outerProcess = $null
$gateRc = 127
try {
    $outerArgs = @('-NoProfile', '-File', $outer,
        '-ObserverScript', $inner, '-ObserverScriptSha', (Get-Sha $inner),
        '-RoundName', $roundName, '-Exe', $stubExe, '-ExpectedSha', (Get-Sha $stubExe), '-Head', $head,
        '-Launcher', $launcher, '-BasePath', $EvidenceDir, '-CapRoot', $EvidenceDir,
        '-WindowStart', $windowStart.ToString('o'), '-BusinessStop', $businessStop.ToString('o'), '-HardEnd', $hardEnd.ToString('o'),
        '-SeedLayoutPath', $seed, '-SeedLayoutSha', (Get-Sha $seed),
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
    if ($outerProcess -and -not $outerProcess.HasExited) {
        try { $outerProcess.Kill(); $null = $outerProcess.WaitForExit(5000) } catch {}
    }
    Start-Sleep -Milliseconds 500
    $mine = @(Get-CimInstance Win32_Process | Where-Object {
        $_.CommandLine -and $_.CommandLine.IndexOf($round, [StringComparison]::OrdinalIgnoreCase) -ge 0 -and
        $_.Name -in @('pwsh.exe', 'powershell.exe', 'QtFeatureManual.exe', 'cmd.exe')
    })
    foreach ($p in $mine) {
        if ([int]$p.ProcessId -ne $PID) { try { Stop-Process -Id $p.ProcessId -Force -ErrorAction Stop } catch {} }
    }
}

$outerExit = if ($outerProcess -and $outerProcess.HasExited) { $outerProcess.ExitCode } else { $null }
$start = Read-Json $startPath
$end = Read-Json $endPath
$seen = Read-Json $seenPath
$wait = Read-Json (Join-Path $round 'priority-wait-start.json')
$status = Read-Json (Join-Path $round 'event-query-status.json')
$finalState = Read-Json (Join-Path $round 'FINAL_EVENT_STATE.json')
$stubQtReady = Read-Json (Join-Path $round 'stub-qt-ready.json')
$gateResult = Read-Json $gateOut
$stopMarkers = @()
foreach ($name in @('STOP_NEW_BUSINESS.json', 'STOP_0840.json', 'COORDINATOR_HOLD.json', 'FIRST_STOP.json')) {
    if (Test-Path -LiteralPath (Join-Path $EvidenceDir $name)) { $stopMarkers += $name }
}
foreach ($f in @(Get-ChildItem -LiteralPath $EvidenceDir -Filter 'OBSERVED_STOP_*.json' -File -ErrorAction SilentlyContinue)) { $stopMarkers += $f.Name }
foreach ($f in @(Get-ChildItem -LiteralPath $EvidenceDir -Filter 'OUTER_GATE_STOP_*.json' -File -ErrorAction SilentlyContinue)) { $stopMarkers += $f.Name }
$residual = @(Get-CimInstance Win32_Process | Where-Object {
    $_.CommandLine -and $_.CommandLine.IndexOf($round, [StringComparison]::OrdinalIgnoreCase) -ge 0 -and
    $_.Name -in @('pwsh.exe', 'powershell.exe', 'QtFeatureManual.exe')
})
$testResult = [ordered]@{
    schemaVersion = 1
    at = (Get-Date).ToString('o')
    evidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path
    roundName = $roundName
    head = $head
    outerExit = $outerExit
    timedOut = [bool]$timedOut
    gateExitCode = $gateRc
    inputApiUsed = $false
    chain = 'real outer-host + real inner-observer + real WorkerSession + stub Qt window; no SendInput'
    files = [ordered]@{
        start = $startPath; seen = $seenPath; end = $endPath; outerGate = $outerGate; gateResult = $gateOut
        workerReady = (Join-Path $round 'event-worker-ready.json')
        sessionStart = (Join-Path $round 'event-session-start.json')
        sessionCleanup = (Join-Path $round 'event-session-cleanup.json')
        finalState = (Join-Path $round 'FINAL_EVENT_STATE.json')
        stubQtReady = (Join-Path $round 'stub-qt-ready.json')
    }
    start = $start
    seen = $seen
    wait = $wait
    end = $end
    status = $status
    finalState = $finalState
    stubQtReady = $stubQtReady
    gate = $gateResult
    stopMarkers = @($stopMarkers)
    residual = @($residual)
    checks = @($checks.ToArray())
    failures = @($failures.ToArray())
}
$resultPath = Join-Path $EvidenceDir 'TEST_RESULT.json'

Add-Check 'chain.stub_qt_window_seen' ($null -ne $stubQtReady -and [int]$stubQtReady.pid -gt 0) $(if ($stubQtReady) { 'pid=' + $stubQtReady.pid } else { 'no stub window' })
Add-Check 'chain.outer_exit_zero' ($outerExit -eq 0 -and -not $timedOut) ('exit=' + [string]$outerExit + ' timedOut=' + $timedOut)
Add-Check 'chain.handshake_gate' ($gateRc -eq 0 -and $null -ne $gateResult -and $gateResult.pass -eq $true) ('rc=' + $gateRc)
Add-Check 'chain.priority_before_qt' ($null -ne $start -and $start.prioritySetBeforeQt -eq $true) ([string]$start.prioritySetBeforeQt)
Add-Check 'chain.worker_priority_recorded' ($null -ne $start -and -not [string]::IsNullOrWhiteSpace([string]$start.workerPriorityReadback) -and [string]$start.workerPriorityReadback -ne 'High') ([string]$start.workerPriorityReadback)
Add-Check 'chain.queries_nonzero' ($null -ne $status -and [int]$status.querySeq -gt 0 -and $null -ne $end -and [int]$end.lastWorkerSeq -gt 0) ('statusSeq=' + [string]$status.querySeq + ' endSeq=' + [string]$end.lastWorkerSeq)
Add-Check 'chain.final_state_acceptance' ($null -ne $end -and $end.acceptanceValid -eq $true -and $null -ne $finalState -and $finalState.acceptanceValid -eq $true) ([string]$end.acceptanceValid)
Add-Check 'chain.cleanup_closed' ($null -ne $end -and $end.workerJobTerminated -eq $true -and $end.queryChildResidual -eq $false) ('job=' + [string]$end.workerJobTerminated + ' residual=' + [string]$end.queryChildResidual)
Add-Check 'chain.no_stop_markers' ($stopMarkers.Count -eq 0) (@($stopMarkers) -join ';')
Add-Check 'chain.no_residual_processes' ($residual.Count -eq 0) ('residual=' + $residual.Count)
$testResult['checks'] = @($checks.ToArray())
$testResult['failures'] = @($failures.ToArray())
$testResult['pass'] = ($failures.Count -eq 0)
$testResult | ConvertTo-Json -Depth 16 | Set-Content -LiteralPath $resultPath -Encoding UTF8
if ($failures.Count -gt 0) { Write-Output ('SEC215_NOINPUT_CHAIN_FAIL ' + $failures.Count); exit 1 }
Write-Output 'SEC215_NOINPUT_CHAIN_PASS'
exit 0
