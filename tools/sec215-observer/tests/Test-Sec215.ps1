param([string]$EvidenceDir = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
if (-not ('Sec215.Native' -as [type])) { Add-Type -Path (Join-Path $root 'Sec215.Native.cs') }
if ([string]::IsNullOrWhiteSpace($EvidenceDir)) { $EvidenceDir = Join-Path $env:TEMP ('sec215-tests-' + [guid]::NewGuid().ToString('N')) }
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }
$results = New-Object System.Collections.Generic.List[object]
function Assert-True([bool]$Condition, [string]$Name) { if (-not $Condition) { throw ('ASSERT FAILED: ' + $Name) } }
function Add-Result([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $results.Add([ordered]@{ name=$Name; pass=$Pass; detail=$Detail; at=Get-Sec215UtcNow })
    Write-Output (('{0} {1} {2}' -f $(if($Pass){'PASS'}else{'FAIL'}), $Name, $Detail).Trim())
}
$config = Join-Path $root 'sec215.config.json'
$stub = Join-Path $PSScriptRoot 'Stub-Query.ps1'
$worker = Join-Path $root 'event-worker.ps1'
$gate = Join-Path $root 'Test-Sec215ActionGate.ps1'
$caller = Join-Path $root 'callers/I0001_ACTIVATE.caller.ps1'
$callerHard = Join-Path $root 'callers/I0002_OPEN_IMPORT.caller.ps1'

# 1. Real CREATE_SUSPENDED helper proof.
try {
    $t = Join-Path $EvidenceDir 'native-suspended'; New-Item -ItemType Directory -Force $t | Out-Null
    $marker = Join-Path $t 'marker.txt'
    $cmd = "Start-Sleep -Milliseconds 500; Set-Content -LiteralPath '$marker' -Value ran"
    $p = [Sec215.Native]::CreateSuspended((Get-Command pwsh).Source, ('-NoProfile -Command "' + $cmd.Replace('"','\"') + '"'), $t)
    Start-Sleep -Milliseconds 250
    $before = Test-Path -LiteralPath $marker
    $id = [ordered]@{ pid=$p.Pid; start=$p.StartTimeUtc; path=$p.ExecutablePath }
    [Sec215.Native]::Resume($p)
    $exited = [Sec215.Native]::WaitForExit($p, 10000)
    $after = Test-Path -LiteralPath $marker
    [Sec215.Native]::Close($p)
    Assert-True (-not $before) 'suspended marker absent before resume'
    Assert-True $after 'marker present after resume'
    Assert-True $exited 'suspended process exited'
    Add-Result 'native-suspended' $true ('pid=' + $id.pid)
} catch { Add-Result 'native-suspended' $false $_.Exception.Message }

# 2. Job barrier: no child/status before go; worker in Job; ready after go.
$job = [IntPtr]::Zero; $w = $null; $round = Join-Path $EvidenceDir 'job-barrier'
try {
    New-Item -ItemType Directory -Force $round | Out-Null
    $p = [ordered]@{ identity=(Join-Path $round 'event-worker-start.json'); go=(Join-Path $round 'event-worker-go.json'); active=(Join-Path $round 'event-query-child-active.json'); stop=(Join-Path $round 'event-worker-stop.json'); status=(Join-Path $round 'event-query-status.json'); events=(Join-Path $round 'event-events.ndjson'); ready=(Join-Path $round 'event-worker-ready.json'); request=(Join-Path $round 'event-final-request.json'); response=(Join-Path $round 'event-final-response.json'); exit=(Join-Path $round 'event-worker-exit.json') }
    $args = @('-NoProfile','-File',$worker,'-RoundPath',$round,'-ConfigPath',$config,'-IdentityPath',$p.identity,'-GoPath',$p.go,'-ActiveChildPath',$p.active,'-StopPath',$p.stop,'-StatusPath',$p.status,'-EventsPath',$p.events,'-FinalRequestPath',$p.request,'-FinalResponsePath',$p.response,'-ReadyPath',$p.ready,'-WorkerExitPath',$p.exit,'-StartBarrierTimeoutMs','30000','-IntervalMs','30000','-QueryTimeoutMs','20000','-WorkerStopGraceMs','5000','-ChildMode','job','-LastGoodApplication','0','-LastGoodSystem','0','-QueryScriptPath',$stub)
    $w = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList $args -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.identity) -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True (Test-Path $p.identity) 'worker identity exists'
    Assert-True (-not(Test-Path $p.active)) 'no active child before go'
    Assert-True (-not(Test-Path $p.status)) 'no status before go'
    $job = [Sec215.Native]::CreateKillOnCloseJob()
    [Sec215.Native]::Assign($job, $w.Handle)
    Assert-True ([Sec215.Native]::IsInJob($w.Handle, $job)) 'worker assigned to Job'
    Write-Sec215AtomicJson -Path $p.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='job'; jobAssigned=$true })
    $deadline=(Get-Date).AddSeconds(20); while(-not(Test-Path $p.ready) -and (Get-Date)-lt $deadline -and -not $w.HasExited){Start-Sleep -Milliseconds 100}
    Assert-True (Test-Path $p.ready) 'worker ready after go'
    Assert-True (Test-Path $p.status) 'status after first query'
    $st = Read-Sec215Json -Path $p.status
    Assert-True ([int]$st.intervalMs -eq 30000 -and $st.mode -eq 'scheduled-incremental') '30s incremental status'
    $endCut = Get-Sec215UtcNow
    Write-Sec215AtomicJson -Path $p.request -Value ([ordered]@{ schemaVersion=1; requestedAt=$endCut; endCut=$endCut })
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.response) -and (Get-Date)-lt $deadline -and -not $w.HasExited){Start-Sleep -Milliseconds 100}
    $fresp = Read-Sec215Json -Path $p.response
    Assert-True ($null -ne $fresp -and $fresp.finalEventValid -eq $true) 'final query response valid'
    Write-Sec215AtomicJson -Path $p.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test' })
    $deadline=(Get-Date).AddSeconds(10); while(-not $w.HasExited -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True $w.HasExited 'worker exits on stop'
    Add-Result 'job-barrier' $true 'no child before go; Job confirmed; ready/status after go'
} catch { Add-Result 'job-barrier' $false $_.Exception.Message } finally { if(-not $w.HasExited){try{$w.Kill()}catch{}}; if($job -ne [IntPtr]::Zero){[Sec215.Native]::TerminateJob($job,0);[Sec215.Native]::CloseJob($job)} }

# 2a. StartSession actual cleanup fields are measured, not literal true.
try {
    $roundS = Join-Path $EvidenceDir 'session-cleanup'
    New-Item -ItemType Directory -Force $roundS | Out-Null
    $sp = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList @('-NoProfile','-File',(Join-Path $root 'Start-Sec215WorkerSession.ps1'),'-RoundPath',$roundS,'-ConfigPath',$config,'-QueryScriptPath',$stub,'-StopAfterReady','-LastGoodApplication','0','-LastGoodSystem','0') -Wait -PassThru -WindowStyle Hidden
    Assert-True ($sp.ExitCode -eq 0) 'StartSession exit 0'
    $clean = Read-Sec215Json -Path (Join-Path $roundS 'event-session-cleanup.json')
    Assert-True ($null -ne $clean -and $clean.workerTerminated -eq $true -and $clean.workerJobTerminated -eq $true -and $clean.queryChildResidual -eq $false) 'StartSession cleanup measured true'
    Add-Result 'session-cleanup' $true 'workerTerminated/workerJobTerminated measured'
} catch { Add-Result 'session-cleanup' $false $_.Exception.Message }

# 2a2. Missing baseline L fails before worker child/query.
try {
    $roundB = Join-Path $EvidenceDir 'missing-baseline'
    New-Item -ItemType Directory -Force $roundB | Out-Null
    $bp = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList @('-NoProfile','-File',(Join-Path $root 'Start-Sec215WorkerSession.ps1'),'-RoundPath',$roundB,'-ConfigPath',$config,'-StopAfterReady') -Wait -PassThru -WindowStyle Hidden
    Assert-True ($bp.ExitCode -ne 0) 'missing baseline exits non-zero'
    Assert-True (-not(Test-Path (Join-Path $roundB 'event-worker-start.json')) -and -not(Test-Path (Join-Path $roundB 'event-query-child-active.json'))) 'missing baseline starts no worker/child'
    Add-Result 'missing-baseline' $true 'baseline L required before worker'
} catch { Add-Result 'missing-baseline' $false $_.Exception.Message }

# 2b. Query child inherits the Job (slow stub keeps it observable).
$job2 = [IntPtr]::Zero; $wslow = $null; $roundSlow = Join-Path $EvidenceDir 'job-inheritance'
try {
    New-Item -ItemType Directory -Force $roundSlow | Out-Null
    $p = [ordered]@{ identity=(Join-Path $roundSlow 'event-worker-start.json'); go=(Join-Path $roundSlow 'event-worker-go.json'); active=(Join-Path $roundSlow 'event-query-child-active.json'); stop=(Join-Path $roundSlow 'event-worker-stop.json'); status=(Join-Path $roundSlow 'event-query-status.json'); events=(Join-Path $roundSlow 'event-events.ndjson'); ready=(Join-Path $roundSlow 'event-worker-ready.json'); request=(Join-Path $roundSlow 'event-final-request.json'); response=(Join-Path $roundSlow 'event-final-response.json'); exit=(Join-Path $roundSlow 'event-worker-exit.json') }
    $args = @('-NoProfile','-File',$worker,'-RoundPath',$roundSlow,'-ConfigPath',$config,'-IdentityPath',$p.identity,'-GoPath',$p.go,'-ActiveChildPath',$p.active,'-StopPath',$p.stop,'-StatusPath',$p.status,'-EventsPath',$p.events,'-FinalRequestPath',$p.request,'-FinalResponsePath',$p.response,'-ReadyPath',$p.ready,'-WorkerExitPath',$p.exit,'-StartBarrierTimeoutMs','30000','-IntervalMs','30000','-QueryTimeoutMs','20000','-WorkerStopGraceMs','5000','-ChildMode','job','-LastGoodApplication','0','-LastGoodSystem','0','-QueryScriptPath',(Join-Path $PSScriptRoot 'Stub-SlowQuery.ps1'))
    $wslow = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList $args -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.identity) -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    $job2 = [Sec215.Native]::CreateKillOnCloseJob()
    [Sec215.Native]::Assign($job2, $wslow.Handle)
    Assert-True ([Sec215.Native]::IsInJob($wslow.Handle, $job2)) 'slow worker in Job'
    Write-Sec215AtomicJson -Path $p.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='job'; jobAssigned=$true })
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.active) -and (Get-Date)-lt $deadline -and -not $wslow.HasExited){Start-Sleep -Milliseconds 100}
    $a = Read-Sec215Json -Path $p.active
    Assert-True ($null -ne $a -and $a.pid) 'slow query child active identity'
    Assert-True ([Sec215.Native]::IsPidInJob($job2, [int]$a.pid)) 'query child inherits Job'
    Assert-True (-not(Test-Path $p.ready)) 'slow child delays ready'
    Write-Sec215AtomicJson -Path $p.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test' })
    $deadline=(Get-Date).AddSeconds(10); while(-not $wslow.HasExited -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True $wslow.HasExited 'slow worker stops'
    Add-Result 'job-inheritance' $true 'query child in Job while running'
} catch { Add-Result 'job-inheritance' $false $_.Exception.Message } finally { if($wslow -and -not $wslow.HasExited){try{$wslow.Kill()}catch{}}; if($job2 -ne [IntPtr]::Zero){[Sec215.Native]::TerminateJob($job2,0);[Sec215.Native]::CloseJob($job2)} }

# 3. Suspended identity fallback worker path.
$w2 = $null; $round2 = Join-Path $EvidenceDir 'identity-fallback'
try {
    New-Item -ItemType Directory -Force $round2 | Out-Null
    $p = [ordered]@{ identity=(Join-Path $round2 'event-worker-start.json'); go=(Join-Path $round2 'event-worker-go.json'); active=(Join-Path $round2 'event-query-child-active.json'); childGo=(Join-Path $round2 'event-query-child-go.json'); stop=(Join-Path $round2 'event-worker-stop.json'); status=(Join-Path $round2 'event-query-status.json'); events=(Join-Path $round2 'event-events.ndjson'); ready=(Join-Path $round2 'event-worker-ready.json'); request=(Join-Path $round2 'event-final-request.json'); response=(Join-Path $round2 'event-final-response.json'); exit=(Join-Path $round2 'event-worker-exit.json') }
    $args = @('-NoProfile','-File',$worker,'-RoundPath',$round2,'-ConfigPath',$config,'-IdentityPath',$p.identity,'-GoPath',$p.go,'-ActiveChildPath',$p.active,'-StopPath',$p.stop,'-StatusPath',$p.status,'-EventsPath',$p.events,'-FinalRequestPath',$p.request,'-FinalResponsePath',$p.response,'-ReadyPath',$p.ready,'-WorkerExitPath',$p.exit,'-StartBarrierTimeoutMs','30000','-IntervalMs','1000','-QueryTimeoutMs','20000','-WorkerStopGraceMs','5000','-ChildMode','job','-LastGoodApplication','0','-LastGoodSystem','0','-QueryScriptPath',(Join-Path $PSScriptRoot 'Stub-SlowQuery.ps1'))
    $w2 = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList $args -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.identity) -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Write-Sec215AtomicJson -Path $p.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='identity-suspended'; jobAssigned=$false })
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.active) -and (Get-Date)-lt $deadline -and -not $w2.HasExited){Start-Sleep -Milliseconds 100}
    $a = Read-Sec215Json -Path $p.active
    Assert-True ($null -ne $a -and $a.suspended -eq $true) 'suspended child identity published'
    Assert-True (-not(Test-Path $p.ready)) 'not ready before child-go'
    Assert-True (-not(Test-Path $p.status)) 'no status before child-go'
    $nowStart = [Sec215.Native]::GetProcessStartTimeByPid([int]$a.pid)
    $nowPath = [Sec215.Native]::GetProcessPathByPid([int]$a.pid)
    $activeTicks = ([datetimeoffset]$a.processStartTimeUtc).UtcTicks
    $nowTicks = ([datetimeoffset]$nowStart).UtcTicks
    Assert-True ($activeTicks -eq $nowTicks -and $a.executablePath -and $a.executablePath -eq $nowPath) 'suspended child identity verified'
    $go1 = Join-Path $round2 ('event-query-child-go-{0:D5}.json' -f [int]$a.querySeq)
    Write-Sec215AtomicJson -Path $go1 -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='identity-suspended'; verifiedPid=[int]$a.pid; querySeq=[int]$a.querySeq })
    $deadline=(Get-Date).AddSeconds(20); while(-not(Test-Path $p.ready) -and (Get-Date)-lt $deadline -and -not $w2.HasExited){Start-Sleep -Milliseconds 100}
    Assert-True (Test-Path $p.ready) 'ready after suspended child resume'
    # Second child: old seq1 go must not resume it; wait for a suspended seq2 and confirm separately.
    $deadline=(Get-Date).AddSeconds(15); $a2 = $null
    while ((Get-Date) -lt $deadline -and -not $w2.HasExited) {
        $a2 = Read-Sec215Json -Path $p.active
        if ($a2 -and $a2.suspended -eq $true -and [int]$a2.querySeq -ge 2) { break }
        Start-Sleep -Milliseconds 50
    }
    Assert-True ($null -ne $a2 -and $a2.suspended -eq $true -and [int]$a2.querySeq -ge 2) 'second suspended child awaits new go'
    $stBefore = Read-Sec215Json -Path $p.status
    Assert-True ([int]$stBefore.querySeq -lt [int]$a2.querySeq) 'old go did not resume second child'
    $go2 = Join-Path $round2 ('event-query-child-go-{0:D5}.json' -f [int]$a2.querySeq)
    Write-Sec215AtomicJson -Path $go2 -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='identity-suspended'; verifiedPid=[int]$a2.pid; querySeq=[int]$a2.querySeq })
    $deadline=(Get-Date).AddSeconds(15)
    while ((Get-Date) -lt $deadline -and -not $w2.HasExited) {
        $st = Read-Sec215Json -Path $p.status
        if ($st -and [int]$st.querySeq -ge [int]$a2.querySeq) { break }
        Start-Sleep -Milliseconds 100
    }
    $stAfter = Read-Sec215Json -Path $p.status
    Assert-True ($null -ne $stAfter -and [int]$stAfter.querySeq -ge [int]$a2.querySeq) 'second child resumed after new go'
    Write-Sec215AtomicJson -Path $p.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test' })
    $deadline=(Get-Date).AddSeconds(10); while(-not $w2.HasExited -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True $w2.HasExited 'fallback worker exits on stop'
    Add-Result 'identity-fallback' $true 'first and second suspended children verified by per-seq go'
} catch { Add-Result 'identity-fallback' $false $_.Exception.Message } finally { if($w2 -and -not $w2.HasExited){try{$w2.Kill()}catch{}} }

# 3a. Stop during suspended publish window: worker must settle its own child.
$w5 = $null; $round5 = Join-Path $EvidenceDir 'fallback-stop-window'
try {
    New-Item -ItemType Directory -Force $round5 | Out-Null
    $p = [ordered]@{ identity=(Join-Path $round5 'event-worker-start.json'); go=(Join-Path $round5 'event-worker-go.json'); active=(Join-Path $round5 'event-query-child-active.json'); stop=(Join-Path $round5 'event-worker-stop.json'); status=(Join-Path $round5 'event-query-status.json'); events=(Join-Path $round5 'event-events.ndjson'); ready=(Join-Path $round5 'event-worker-ready.json'); request=(Join-Path $round5 'event-final-request.json'); response=(Join-Path $round5 'event-final-response.json'); exit=(Join-Path $round5 'event-worker-exit.json') }
    $args = @('-NoProfile','-File',$worker,'-RoundPath',$round5,'-ConfigPath',$config,'-IdentityPath',$p.identity,'-GoPath',$p.go,'-ActiveChildPath',$p.active,'-StopPath',$p.stop,'-StatusPath',$p.status,'-EventsPath',$p.events,'-FinalRequestPath',$p.request,'-FinalResponsePath',$p.response,'-ReadyPath',$p.ready,'-WorkerExitPath',$p.exit,'-StartBarrierTimeoutMs','30000','-IntervalMs','30000','-QueryTimeoutMs','20000','-WorkerStopGraceMs','5000','-ChildMode','job','-LastGoodApplication','0','-LastGoodSystem','0','-QueryScriptPath',(Join-Path $PSScriptRoot 'Stub-SlowQuery.ps1'))
    $w5 = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList $args -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.identity) -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Write-Sec215AtomicJson -Path $p.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='identity-suspended'; jobAssigned=$false })
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.active) -and (Get-Date)-lt $deadline -and -not $w5.HasExited){Start-Sleep -Milliseconds 100}
    $a = Read-Sec215Json -Path $p.active
    Assert-True ($null -ne $a -and $a.suspended -eq $true -and $a.pid) 'publish-window child suspended'
    $childPid = [int]$a.pid
    Write-Sec215AtomicJson -Path $p.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test-window-stop' })
    $deadline=(Get-Date).AddSeconds(10); while(-not $w5.HasExited -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True $w5.HasExited 'worker exits on stop during suspended window'
    $exit = Read-Sec215Json -Path $p.exit
    Assert-True ($null -ne $exit -and $exit.exitCode -eq 0 -and $exit.childCleanupOk -eq $true) 'worker exit evidence childCleanupOk'
    Assert-True (-not [Sec215.Native]::IsProcessAlive($childPid)) 'suspended child terminated, no orphan'
    Add-Result 'fallback-stop-window' $true 'worker settled suspended child before exit'
} catch { Add-Result 'fallback-stop-window' $false $_.Exception.Message } finally { if($w5 -and -not $w5.HasExited){try{$w5.Kill()}catch{}} }

# 3b. Final request preempts an in-flight periodic query.
$w3 = $null; $round3 = Join-Path $EvidenceDir 'final-preemption'
try {
    New-Item -ItemType Directory -Force $round3 | Out-Null
    $p = [ordered]@{ identity=(Join-Path $round3 'event-worker-start.json'); go=(Join-Path $round3 'event-worker-go.json'); active=(Join-Path $round3 'event-query-child-active.json'); stop=(Join-Path $round3 'event-worker-stop.json'); status=(Join-Path $round3 'event-query-status.json'); events=(Join-Path $round3 'event-events.ndjson'); ready=(Join-Path $round3 'event-worker-ready.json'); request=(Join-Path $round3 'event-final-request.json'); response=(Join-Path $round3 'event-final-response.json'); exit=(Join-Path $round3 'event-worker-exit.json') }
    $args = @('-NoProfile','-File',$worker,'-RoundPath',$round3,'-ConfigPath',$config,'-IdentityPath',$p.identity,'-GoPath',$p.go,'-ActiveChildPath',$p.active,'-StopPath',$p.stop,'-StatusPath',$p.status,'-EventsPath',$p.events,'-FinalRequestPath',$p.request,'-FinalResponsePath',$p.response,'-ReadyPath',$p.ready,'-WorkerExitPath',$p.exit,'-StartBarrierTimeoutMs','30000','-IntervalMs','1000','-QueryTimeoutMs','20000','-WorkerStopGraceMs','5000','-ChildMode','job','-LastGoodApplication','0','-LastGoodSystem','0','-QueryScriptPath',(Join-Path $PSScriptRoot 'Stub-FinalFastQuery.ps1'))
    $w3 = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList $args -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.identity) -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Write-Sec215AtomicJson -Path $p.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='job'; jobAssigned=$false })
    $deadline=(Get-Date).AddSeconds(20); while(-not(Test-Path $p.ready) -and (Get-Date)-lt $deadline -and -not $w3.HasExited){Start-Sleep -Milliseconds 100}
    Assert-True (Test-Path $p.ready) 'preemption worker ready'
    $deadline=(Get-Date).AddSeconds(10); $active = $null
    while ((Get-Date) -lt $deadline -and -not $w3.HasExited) {
        $active = Read-Sec215Json -Path $p.active
        if ($active -and [int]$active.querySeq -ge 2 -and $active.state -eq 'running') { break }
        Start-Sleep -Milliseconds 50
    }
    Assert-True ($null -ne $active -and [int]$active.querySeq -ge 2) 'periodic slow child in flight'
    $endCut = Get-Sec215UtcNow; $sw = [Diagnostics.Stopwatch]::StartNew()
    Write-Sec215AtomicJson -Path $p.request -Value ([ordered]@{ schemaVersion=1; requestedAt=$endCut; endCut=$endCut })
    $deadline=(Get-Date).AddSeconds(8)
    while (-not (Test-Path $p.response) -and (Get-Date) -lt $deadline -and -not $w3.HasExited) { Start-Sleep -Milliseconds 50 }
    $sw.Stop()
    $fresp = Read-Sec215Json -Path $p.response
    Assert-True ($null -ne $fresp -and $fresp.finalEventValid -eq $true) 'final completed after preemption'
    Assert-True ($sw.Elapsed.TotalSeconds -lt 9) 'final preemption under 9s (not waiting 10s periodic)'
    Write-Sec215AtomicJson -Path $p.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test' })
    $deadline=(Get-Date).AddSeconds(10); while(-not $w3.HasExited -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True $w3.HasExited 'preemption worker exits'
    Add-Result 'final-preemption' $true 'periodic child cancelled, final under 9s'
} catch { Add-Result 'final-preemption' $false $_.Exception.Message } finally { if($w3 -and -not $w3.HasExited){try{$w3.Kill()}catch{}} }

# 3c. Periodic event remains cumulative: final empty must not restore clean.
$w4 = $null; $round4 = Join-Path $EvidenceDir 'cumulative-final'
try {
    New-Item -ItemType Directory -Force $round4 | Out-Null
    $p = [ordered]@{ identity=(Join-Path $round4 'event-worker-start.json'); go=(Join-Path $round4 'event-worker-go.json'); active=(Join-Path $round4 'event-query-child-active.json'); stop=(Join-Path $round4 'event-worker-stop.json'); status=(Join-Path $round4 'event-query-status.json'); events=(Join-Path $round4 'event-events.ndjson'); ready=(Join-Path $round4 'event-worker-ready.json'); request=(Join-Path $round4 'event-final-request.json'); response=(Join-Path $round4 'event-final-response.json'); exit=(Join-Path $round4 'event-worker-exit.json') }
    $args = @('-NoProfile','-File',$worker,'-RoundPath',$round4,'-ConfigPath',$config,'-IdentityPath',$p.identity,'-GoPath',$p.go,'-ActiveChildPath',$p.active,'-StopPath',$p.stop,'-StatusPath',$p.status,'-EventsPath',$p.events,'-FinalRequestPath',$p.request,'-FinalResponsePath',$p.response,'-ReadyPath',$p.ready,'-WorkerExitPath',$p.exit,'-StartBarrierTimeoutMs','30000','-IntervalMs','1000','-QueryTimeoutMs','20000','-WorkerStopGraceMs','5000','-ChildMode','job','-LastGoodApplication','0','-LastGoodSystem','0','-QueryScriptPath',(Join-Path $PSScriptRoot 'Stub-EventThenEmpty.ps1'))
    $w4 = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList $args -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddSeconds(10); while(-not(Test-Path $p.identity) -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Write-Sec215AtomicJson -Path $p.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='job'; jobAssigned=$false })
    $deadline=(Get-Date).AddSeconds(20); while(-not(Test-Path $p.ready) -and (Get-Date)-lt $deadline -and -not $w4.HasExited){Start-Sleep -Milliseconds 100}
    Assert-True (Test-Path $p.ready) 'cumulative worker ready'
    $st = Read-Sec215Json -Path $p.status
    Assert-True ([int]$st.newEventsTotal -ge 1 -and [int]$st.lastGoodApplication -ge 1) 'periodic event committed and L advanced'
    $endCut = Get-Sec215UtcNow
    Write-Sec215AtomicJson -Path $p.request -Value ([ordered]@{ schemaVersion=1; requestedAt=$endCut; endCut=$endCut })
    $deadline=(Get-Date).AddSeconds(15); while(-not(Test-Path $p.response) -and (Get-Date)-lt $deadline -and -not $w4.HasExited){Start-Sleep -Milliseconds 100}
    $fresp = Read-Sec215Json -Path $p.response
    Assert-True ($null -ne $fresp -and $fresp.finalEventValid -eq $false -and [int]$fresp.cumulativeNewEvents -ge 1) 'final empty does not clear prior event'
    Write-Sec215AtomicJson -Path $p.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test' })
    $deadline=(Get-Date).AddSeconds(10); while(-not $w4.HasExited -and (Get-Date)-lt $deadline){Start-Sleep -Milliseconds 100}
    Assert-True $w4.HasExited 'cumulative worker exits'
    Add-Result 'cumulative-final' $true 'periodic event blocks final clean'
} catch { Add-Result 'cumulative-final' $false $_.Exception.Message } finally { if($w4 -and -not $w4.HasExited){try{$w4.Kill()}catch{}} }

# 4. Real incremental query: empty range still advances H; no full scan assertion by source range.
try {
    $latestApp = [int64](Get-WinEvent -LogName Application -MaxEvents 1).RecordId
    $latestSys = [int64](Get-WinEvent -LogName System -MaxEvents 1).RecordId
    $out = Join-Path $EvidenceDir 'incremental.json'
    & (Join-Path $root 'query-increment.ps1') -ConfigPath $config -OutPath $out -LastGoodApplication $latestApp -LastGoodSystem $latestSys -QueryTimeoutMs 20000
    $q = Read-Sec215Json -Path $out
    Assert-True ($q.valid -eq $true) 'incremental valid'
    Assert-True ([int64]$q.application.coveredHigh -ge $latestApp) 'application H covered'
    Assert-True ([int64]$q.system.coveredHigh -ge $latestSys) 'system H covered'
    Assert-True ([int64]$q.application.fromRecordId -eq ($latestApp + 1)) 'application next start L+1'
    Assert-True ([int64]$q.system.fromRecordId -eq ($latestSys + 1)) 'system next start L+1'
    Assert-True ([int64]$q.application.maxMatchedId -le [int64]$q.application.coveredHigh) 'maxMatched <= H'
    $outBad = Join-Path $EvidenceDir 'incremental-regression.json'
    & (Join-Path $root 'query-increment.ps1') -ConfigPath $config -OutPath $outBad -LastGoodApplication 999999999 -LastGoodSystem 999999999 -QueryTimeoutMs 20000
    $qBad = Read-Sec215Json -Path $outBad
    Assert-True ($qBad.valid -eq $false -and $qBad.application.coverageUnknown -eq $true -and $qBad.system.coverageUnknown -eq $true) 'H < L coverageUnknown, no fake clean'
    Add-Result 'incremental-query' $true ('appH=' + $q.application.coveredHigh + ' sysH=' + $q.system.coveredHigh + ' regression=NC')
} catch { Add-Result 'incremental-query' $false $_.Exception.Message }

# 5. Two-stage final freeze: success and cleanup failure.
try {
    $t = Join-Path $EvidenceDir 'final-freeze'; New-Item -ItemType Directory -Force $t | Out-Null
    $resp = Join-Path $t 'final-response.json'
    Write-Sec215AtomicJson -Path $resp -Value ([ordered]@{ schemaVersion=1; type='final'; endCut=Get-Sec215UtcNow; finalEventValid=$true; finalCoverageHigh=[ordered]@{application=10;system=10}; maxMatchedId=[ordered]@{application=10;system=10}; eventCount=0; postEndCutCount=0; query=@{valid=$true} })
    $okCleanup = Join-Path $t 'cleanup-ok.ps1'
    [IO.File]::WriteAllText($okCleanup, "param(`$FinalResponsePath,`$OutPath)`n@{schemaVersion=1;at=(Get-Date).ToUniversalTime().ToString('o');workerTerminated=`$true;workerJobTerminated=`$true;queryChildResidual=`$false;queryChildPids=@()}|ConvertTo-Json|Set-Content -LiteralPath `$OutPath -Encoding UTF8`n", [Text.UTF8Encoding]::new($false))
    & (Join-Path $root 'Finalize-Sec215State.ps1') -FinalResponsePath $resp -OutDir $t -CleanupScriptPath $okCleanup -AttributionValid $true -QueueDumpCutoff 'cut' | Out-Null
    $q = Read-Sec215Json -Path (Join-Path $t 'FINAL_EVENT_QUERY.json'); $s = Read-Sec215Json -Path (Join-Path $t 'FINAL_EVENT_STATE.json')
    Assert-True ($q.provisional -eq $true) 'query freeze provisional'
    Assert-True ($s.acceptanceValid -eq $true -and $s.completionStatus -eq 'complete') 'final state acceptance true after cleanup'
    $qTime = (Get-Item (Join-Path $t 'FINAL_EVENT_QUERY.json')).LastWriteTimeUtc; $sTime = (Get-Item (Join-Path $t 'FINAL_EVENT_STATE.json')).LastWriteTimeUtc
    Assert-True ($qTime -le $sTime) 'final state written last'
    $t2 = Join-Path $EvidenceDir 'final-freeze-fail'; New-Item -ItemType Directory -Force $t2 | Out-Null
    $resp2 = Join-Path $t2 'final-response.json'; Copy-Item $resp $resp2
    $badCleanup = Join-Path $t2 'cleanup-bad.ps1'; [IO.File]::WriteAllText($badCleanup, "param(`$FinalResponsePath,`$OutPath)`nthrow 'cleanup fail'`n", [Text.UTF8Encoding]::new($false))
    & (Join-Path $root 'Finalize-Sec215State.ps1') -FinalResponsePath $resp2 -OutDir $t2 -CleanupScriptPath $badCleanup -AttributionValid $true 2>$null | Out-Null
    $s2 = Read-Sec215Json -Path (Join-Path $t2 'FINAL_EVENT_STATE.json')
    Assert-True ($s2.acceptanceValid -eq $false -and $s2.completionStatus -eq 'NC' -and $s2.queryChildResidual -eq $true) 'cleanup failure overrides query freeze'
    $t3 = Join-Path $EvidenceDir 'final-freeze-worker-live'; New-Item -ItemType Directory -Force $t3 | Out-Null
    $resp3 = Join-Path $t3 'final-response.json'; Copy-Item $resp $resp3
    $liveCleanup = Join-Path $t3 'cleanup-live.ps1'
    [IO.File]::WriteAllText($liveCleanup, "param(`$FinalResponsePath,`$OutPath)`n@{schemaVersion=1;at=(Get-Date).ToUniversalTime().ToString('o');workerTerminated=`$false;workerJobTerminated=`$true;queryChildResidual=`$false;queryChildPids=@()}|ConvertTo-Json|Set-Content -LiteralPath `$OutPath -Encoding UTF8`n", [Text.UTF8Encoding]::new($false))
    & (Join-Path $root 'Finalize-Sec215State.ps1') -FinalResponsePath $resp3 -OutDir $t3 -CleanupScriptPath $liveCleanup -AttributionValid $true 2>$null | Out-Null
    $s3 = Read-Sec215Json -Path (Join-Path $t3 'FINAL_EVENT_STATE.json')
    Assert-True ($s3.acceptanceValid -eq $false -and $s3.completionStatus -eq 'NC' -and $s3.workerTerminated -eq $false) 'Finalize rejects workerTerminated=false'
    Add-Result 'final-freeze' $true 'query freeze before cleanup; final state actual; live worker rejected'
} catch { Add-Result 'final-freeze' $false $_.Exception.Message }

# 6. Gate/caller hard-soft and no unprotected Get-Content throw.
try {
    $t = Join-Path $EvidenceDir 'gate'; New-Item -ItemType Directory -Force $t | Out-Null
    $status = Join-Path $t 'event-query-status.json'
    Write-Sec215AtomicJson -Path $status -Value ([ordered]@{ valid=$true; eventPublishValid=$true; newEventsTotal=0; pendingAttribution=$false; queryCompletedAt=(Get-Date).AddSeconds(-60).ToUniversalTime().ToString('o'); querySeq=1 })
    Write-Sec215AtomicJson -Path (Join-Path $t 'hard-evidence.json') -Value ([ordered]@{ buildCount=0; ownQt=1; otherQt=0; resourceAgeMs=0; identityOk=$true; stopMarkerPresent=$false })
    $none = Join-Path $t 'none.ndjson'
    & $gate -RoundPath $t -IntentId 'I0001_ACTIVATE' -StatusPath $status -EventsPath $none -OutPath (Join-Path $t 'g1.json') | Out-Null
    $g1 = Read-Sec215Json -Path (Join-Path $t 'g1.json')
    Assert-True ($g1.sessionStopRequired -eq $false -and $g1.actionAllowed -eq $true) 'stale-only soft allows action with clean hard evidence'
    $tMissing = Join-Path $EvidenceDir 'gate-missing-hard'; New-Item -ItemType Directory -Force $tMissing | Out-Null
    Copy-Item $status (Join-Path $tMissing 'event-query-status.json')
    & $gate -RoundPath $tMissing -IntentId 'I0001_MISSING_HARD' -StatusPath (Join-Path $tMissing 'event-query-status.json') -EventsPath $none -OutPath (Join-Path $tMissing 'g.json') | Out-Null
    $gm = Read-Sec215Json -Path (Join-Path $tMissing 'g.json')
    Assert-True ($gm.sessionStopRequired -eq $true -and $gm.primaryReason -match 'hard evidence missing') 'missing hard evidence fail-closed'
    $tNull = Join-Path $EvidenceDir 'gate-null-hard'; New-Item -ItemType Directory -Force $tNull | Out-Null
    Copy-Item $status (Join-Path $tNull 'event-query-status.json')
    Write-Sec215AtomicJson -Path (Join-Path $tNull 'hard-evidence.json') -Value ([ordered]@{ buildCount=$null; ownQt=$null; otherQt=$null; resourceAgeMs=$null; identityOk=$null; stopMarkerPresent=$null })
    & $gate -RoundPath $tNull -IntentId 'I0001_NULL_HARD' -StatusPath (Join-Path $tNull 'event-query-status.json') -EventsPath $none -OutPath (Join-Path $tNull 'g.json') | Out-Null
    $gn = Read-Sec215Json -Path (Join-Path $tNull 'g.json')
    Assert-True ($gn.sessionStopRequired -eq $true -and $gn.primaryReason -match 'hard evidence field missing/null') 'six null hard fields fail-closed'
    $tInvalid = Join-Path $EvidenceDir 'gate-invalid-numeric'; New-Item -ItemType Directory -Force $tInvalid | Out-Null
    Copy-Item $status (Join-Path $tInvalid 'event-query-status.json')
    Write-Sec215AtomicJson -Path (Join-Path $tInvalid 'hard-evidence.json') -Value ([ordered]@{ buildCount='bad'; ownQt=1; otherQt=0; resourceAgeMs=0; identityOk=$true; stopMarkerPresent=$false })
    & $gate -RoundPath $tInvalid -IntentId 'I0001_INVALID_HARD' -StatusPath (Join-Path $tInvalid 'event-query-status.json') -EventsPath $none -OutPath (Join-Path $tInvalid 'g.json') 2>$null | Out-Null
    $gi = Read-Sec215Json -Path (Join-Path $tInvalid 'g.json')
    Assert-True ($null -ne $gi -and $gi.sessionStopRequired -eq $true -and $gi.primaryReason -match 'hard evidence field invalid: buildCount') 'invalid numeric returns hard JSON, no script throw'
    $invProc = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList @('-NoProfile','-File',$caller,'-RoundPath',$tInvalid,'-InputMarkerPath',(Join-Path $tInvalid 'invalid.marker')) -Wait -PassThru -WindowStyle Hidden
    Assert-True ($invProc.ExitCode -eq 2 -and (Test-Path (Join-Path $tInvalid 'STOP_NEW_BUSINESS.json')) -and -not(Test-Path (Join-Path $tInvalid 'invalid.marker'))) 'invalid numeric caller writes STOP, no input'
    $hard = Join-Path $t 'hard.json'; Write-Sec215AtomicJson -Path $hard -Value ([ordered]@{ buildCount=1; ownQt=1; otherQt=0; resourceAgeMs=0; identityOk=$true; stopMarkerPresent=$false })
    & $gate -RoundPath $t -IntentId 'I0002_OPEN_IMPORT' -StatusPath $status -EventsPath $none -HardEvidencePath $hard -OutPath (Join-Path $t 'g2.json') | Out-Null
    $g2 = Read-Sec215Json -Path (Join-Path $t 'g2.json')
    Assert-True ($g2.sessionStopRequired -eq $true -and $g2.primaryReason -match 'build') 'hard reason wins over soft'
    $events = Join-Path $t 'event-events.ndjson'; '{"log":"Application","recordId":1}' | Set-Content $events -Encoding UTF8
    & $gate -RoundPath $t -IntentId 'I0003_CHOOSE_FILE' -StatusPath $status -EventsPath $events -OutPath (Join-Path $t 'g3.json') | Out-Null
    $g3 = Read-Sec215Json -Path (Join-Path $t 'g3.json')
    Assert-True ($g3.sessionStopRequired -eq $true) 'visible event hard'
    & $gate -RoundPath $t -IntentId 'I0004_TYPE_RAW_PATH' -StatusPath (Join-Path $t 'missing.json') -EventsPath $none -OutPath (Join-Path $t 'g4.json') | Out-Null
    $g4 = Read-Sec215Json -Path (Join-Path $t 'g4.json')
    Assert-True ($g4.sessionStopRequired -eq $false -and $g4.actionAllowed -eq $true) 'no-status soft does not throw/block'
    # Caller stubs are separate processes because the caller exits with its gate code.
    Remove-Item -LiteralPath $events -Force -ErrorAction SilentlyContinue
    $softProc = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList @('-NoProfile','-File',$caller,'-RoundPath',$t,'-InputMarkerPath',(Join-Path $t 'soft.marker')) -Wait -PassThru -WindowStyle Hidden
    Assert-True ($softProc.ExitCode -eq 0 -and (Test-Path (Join-Path $t 'soft.marker')) -and (Test-Path (Join-Path $t 'action-timeline.ndjson')) -and -not(Test-Path (Join-Path $t 'STOP_NEW_BUSINESS.json'))) 'caller soft writes timeline, no STOP'
    '{"log":"Application","recordId":1}' | Set-Content $events -Encoding UTF8
    $hardProc = Start-Process -FilePath (Get-Command pwsh).Source -ArgumentList @('-NoProfile','-File',$callerHard,'-RoundPath',$t,'-InputMarkerPath',(Join-Path $t 'hard.marker')) -Wait -PassThru -WindowStyle Hidden
    Assert-True ($hardProc.ExitCode -eq 2 -and (Test-Path (Join-Path $t 'STOP_NEW_BUSINESS.json')) -and -not(Test-Path (Join-Path $t 'hard.marker'))) 'caller hard writes STOP, no input'
    $callers = @(Get-ChildItem (Join-Path $root 'callers') -Filter '*.caller.ps1' -File)
    Assert-True ($callers.Count -eq 27) '27 caller stubs present'
    Add-Result 'gate-caller' $true 'hard/soft, no-status soft, 27 stubs'
} catch { Add-Result 'gate-caller' $false $_.Exception.Message }

$outPath = Join-Path $EvidenceDir 'Test-Sec215.result.json'
[ordered]@{ at=Get-Sec215UtcNow; results=@($results.ToArray()); pass=(@($results|Where-Object{-not $_.pass}).Count -eq 0) } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
$failed = @($results | Where-Object { -not $_.pass })
if ($failed.Count -gt 0) { Write-Output ('SEC215_TEST_FAIL ' + $failed.Count + ' ' + $outPath); exit 1 }
Write-Output ('SEC215_TEST_PASS ' + $outPath)
