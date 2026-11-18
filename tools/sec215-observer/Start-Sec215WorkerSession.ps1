param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [Parameter(Mandatory=$true)][string]$ConfigPath,
    [string]$WorkerScriptPath = (Join-Path $PSScriptRoot 'event-worker.ps1'),
    [string]$QueryScriptPath = '',
    [string]$NativeTypePath = (Join-Path $PSScriptRoot 'Sec215.Native.cs'),
    [int]$StartBarrierTimeoutMs = 30000,
    [int]$ReadyTimeoutMs = 30000,
    [int]$WorkerStopGraceMs = 5000,
    [int]$IntervalMs = 30000,
    [int]$QueryTimeoutMs = 20000,
    [int64]$LastGoodApplication = -1,
    [int64]$LastGoodSystem = -1,
    [string]$BaselinePath = '',
    [switch]$AllowIdentityFallback,
    [switch]$StopAfterReady
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
if (-not ('Sec215.Native' -as [type])) { Add-Type -Path $NativeTypePath }
if (-not (Test-Path -LiteralPath $RoundPath)) { New-Item -ItemType Directory -Force -Path $RoundPath | Out-Null }
if ($IntervalMs -lt 5000 -or $IntervalMs -gt 300000) { throw 'invalid event query interval' }
if ($QueryTimeoutMs -lt 2000 -or $QueryTimeoutMs -gt 60000) { throw 'invalid query timeout' }
if ([string]::IsNullOrWhiteSpace($BaselinePath)) { $BaselinePath = Join-Path $RoundPath 'event-baseline.json' }
if ($LastGoodApplication -lt 0 -or $LastGoodSystem -lt 0) {
    $baseline = Read-Sec215Json -Path $BaselinePath
    if ($null -eq $baseline -or $null -eq $baseline.Application -or $null -eq $baseline.System) {
        throw 'baseline L required: pass -LastGoodApplication/-LastGoodSystem or provide event-baseline.json'
    }
    $LastGoodApplication = [int64]$baseline.Application
    $LastGoodSystem = [int64]$baseline.System
}

$paths = [ordered]@{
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
function Confirm-SuspendedChild {
    $a = Read-Sec215Json -Path $paths.active
    if ($null -eq $a -or $a.suspended -ne $true -or -not $a.pid -or $null -eq $a.querySeq) { return $false }
    $seq = [int]$a.querySeq
    if ($seq -le 0) { return $false }
    $go = Join-Path $RoundPath ('event-query-child-go-{0:D5}.json' -f $seq)
    if (Test-Path -LiteralPath $go) { return $true }
    $nowStart = [Sec215.Native]::GetProcessStartTimeByPid([int]$a.pid)
    $nowPath = [Sec215.Native]::GetProcessPathByPid([int]$a.pid)
    if ([string]::IsNullOrWhiteSpace($nowStart) -or [string]::IsNullOrWhiteSpace($nowPath)) { return $false }
    $activeTicks = ([datetimeoffset]$a.processStartTimeUtc).UtcTicks
    $nowTicks = ([datetimeoffset]$nowStart).UtcTicks
    if ($activeTicks -ne $nowTicks -or $a.executablePath -ne $nowPath) { return $false }
    Write-Sec215AtomicJson -Path $go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='identity-suspended'; verifiedPid=[int]$a.pid; querySeq=$seq })
    return $true
}
foreach ($p in @($paths.identity,$paths.go,$paths.active,$paths.stop,$paths.ready,$paths.finalRequest,$paths.finalResponse,$paths.childGo,$paths.workerExit,$paths.cleanup)) {
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue }
}
$job = [Sec215.Native]::CreateKillOnCloseJob()
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
$workerArgs = @('-NoProfile','-File',$WorkerScriptPath,'-RoundPath',$RoundPath,'-ConfigPath',$ConfigPath,
    '-IdentityPath',$paths.identity,'-GoPath',$paths.go,'-ActiveChildPath',$paths.active,'-StopPath',$paths.stop,
    '-StatusPath',$paths.status,'-EventsPath',$paths.events,'-FinalRequestPath',$paths.finalRequest,
    '-FinalResponsePath',$paths.finalResponse,'-ReadyPath',$paths.ready,'-WorkerExitPath',$paths.workerExit,
    '-StartBarrierTimeoutMs',[string]$StartBarrierTimeoutMs,'-WorkerStopGraceMs',[string]$WorkerStopGraceMs,
    '-IntervalMs',[string]$IntervalMs,'-QueryTimeoutMs',[string]$QueryTimeoutMs,
    '-LastGoodApplication',[string]$LastGoodApplication,'-LastGoodSystem',[string]$LastGoodSystem,
    '-ChildMode','job')
if (-not [string]::IsNullOrWhiteSpace($QueryScriptPath)) { $workerArgs += @('-QueryScriptPath',$QueryScriptPath) }
$worker = Start-Process -FilePath $pwsh -ArgumentList $workerArgs -PassThru -WindowStyle Hidden
$workerIdentity = $null
$workerAssigned = $false
$assignMode = 'none'
try {
    $identityDeadline = (Get-Date).AddMilliseconds($StartBarrierTimeoutMs)
    while (-not (Test-Path -LiteralPath $paths.identity)) {
        if ($worker.HasExited) { throw 'worker exited before identity' }
        if ((Get-Date) -gt $identityDeadline) { throw 'worker identity timeout' }
        Start-Sleep -Milliseconds 50
    }
    $workerIdentity = Read-Sec215Json -Path $paths.identity
    try {
        [Sec215.Native]::Assign($job, $worker.Handle)
        $workerAssigned = [Sec215.Native]::IsInJob($worker.Handle, $job)
    } catch { $workerAssigned = $false }
    if (-not $workerAssigned) {
        if (-not $AllowIdentityFallback) {
            try { if (-not $worker.HasExited) { $worker.Kill() } } catch {}
            Write-Sec215AtomicJson -Path $paths.session -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; sessionPid=$PID; sessionIdentity=(Get-Sec215ProcessIdentity -ProcessId $PID); workerPid=$worker.Id; jobAssigned=$false; assignMode='abort'; reason='AssignProcessToJobObject failed; no child/Qt'; intervalMs=$IntervalMs; queryTimeoutMs=$QueryTimeoutMs })
            [Sec215.Native]::CloseJob($job)
            exit 2
        }
        $assignMode = 'identity-suspended'
        Write-Sec215AtomicJson -Path $paths.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='identity-suspended'; jobAssigned=$false })
        $activeDeadline = (Get-Date).AddMilliseconds($StartBarrierTimeoutMs)
        $confirmed = $false
        while (-not $confirmed) {
            if ($worker.HasExited) { throw 'worker exited before suspended child identity' }
            if ((Get-Date) -gt $activeDeadline) { throw 'suspended child identity timeout' }
            $confirmed = Confirm-SuspendedChild
            if (-not $confirmed) { Start-Sleep -Milliseconds 50 }
        }
    } else {
        $assignMode = 'job'
        Write-Sec215AtomicJson -Path $paths.go -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; mode='job'; jobAssigned=$true })
    }
    $readyDeadline = (Get-Date).AddMilliseconds($ReadyTimeoutMs)
    while (-not (Test-Path -LiteralPath $paths.ready)) {
        if ($worker.HasExited) { throw ('worker exited before ready: ' + $worker.ExitCode) }
        if ((Get-Date) -gt $readyDeadline) { throw 'worker ready timeout' }
        if ($assignMode -eq 'identity-suspended') { [void](Confirm-SuspendedChild) }
        Start-Sleep -Milliseconds 100
    }
    Write-Sec215AtomicJson -Path $paths.session -Value ([ordered]@{
        schemaVersion=1; at=Get-Sec215UtcNow; sessionPid=$PID; sessionIdentity=(Get-Sec215ProcessIdentity -ProcessId $PID); workerPid=$worker.Id; workerIdentity=$workerIdentity;
        jobAssigned=$workerAssigned; assignMode=$assignMode; readyAt=(Get-Sec215UtcNow); statusPath=$paths.status;
        intervalMs=$IntervalMs; queryTimeoutMs=$QueryTimeoutMs
    })
    if (-not $StopAfterReady) {
        while (-not (Test-Path -LiteralPath $paths.stop) -and -not $worker.HasExited) {
            if ($assignMode -eq 'identity-suspended') { [void](Confirm-SuspendedChild) }
            Start-Sleep -Milliseconds 100
        }
    } else {
        Write-Sec215AtomicJson -Path $paths.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='test-stop' })
    }
    if (-not (Test-Path -LiteralPath $paths.stop)) {
        Write-Sec215AtomicJson -Path $paths.stop -Value ([ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; reason='cleanup-stop' })
    }
    # Stop admission first: let worker observe stop and settle its own child before any kill.
    $deadline = (Get-Date).AddMilliseconds($WorkerStopGraceMs)
    while (-not $worker.HasExited -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 100 }
    $workerTerminated = $worker.HasExited
    $exitJson = Read-Sec215Json -Path $paths.workerExit
    $activeBeforeKill = Read-Sec215Json -Path $paths.active
    $activeLive = $false
    if ($activeBeforeKill -and $activeBeforeKill.pid) {
        try {
            $now = Get-Sec215ProcessIdentity -ProcessId ([int]$activeBeforeKill.pid)
            $activeTicks = ([datetimeoffset]$activeBeforeKill.processStartTimeUtc).UtcTicks
            $nowTicks = ([datetimeoffset]$now.processStartTimeUtc).UtcTicks
            $activeLive = ($activeTicks -eq $nowTicks -and $now.executablePath -eq $activeBeforeKill.executablePath)
        } catch {}
    }
    if (-not $workerTerminated) {
        try { $worker.Kill() } catch {}
        try { [void]$worker.WaitForExit($WorkerStopGraceMs) } catch {}
        $workerTerminated = $worker.HasExited
    }
    [Sec215.Native]::TerminateJob($job, 0)
    $jobQueryOk = $false; $jobPids = @()
    try { $jobPids = @([Sec215.Native]::GetJobProcessIds($job)); $jobQueryOk = $true } catch { $jobQueryOk = $false }
    $activeAfter = Read-Sec215Json -Path $paths.active
    $activeStillLive = $false
    if ($activeAfter -and $activeAfter.pid) {
        try {
            $now2 = Get-Sec215ProcessIdentity -ProcessId ([int]$activeAfter.pid)
            $aTicks = ([datetimeoffset]$activeAfter.processStartTimeUtc).UtcTicks
            $nTicks = ([datetimeoffset]$now2.processStartTimeUtc).UtcTicks
            $activeStillLive = ($aTicks -eq $nTicks -and $now2.executablePath -eq $activeAfter.executablePath)
        } catch {}
    }
    $exitChildClean = ($null -ne $exitJson -and $exitJson.childCleanupOk -eq $true -and [int]$exitJson.workerPid -eq [int]$worker.Id)
    $jobEmpty = ($jobQueryOk -and $jobPids.Count -eq 0)
    if ($assignMode -eq 'identity-suspended') {
        # An empty Job cannot prove fallback child closure; require worker's own exit evidence.
        $workerJobTerminated = ($workerTerminated -and $exitChildClean -and -not $activeStillLive)
        $queryChildResidual = (-not $workerJobTerminated)
    } else {
        $workerJobTerminated = ($workerTerminated -and $jobEmpty -and -not $activeStillLive)
        $queryChildResidual = ($activeStillLive -or -not $jobEmpty -or -not $jobQueryOk)
    }
    Write-Sec215AtomicJson -Path $paths.cleanup -Value ([ordered]@{
        schemaVersion=1; at=Get-Sec215UtcNow; workerTerminated=$workerTerminated;
        workerJobTerminated=$workerJobTerminated; queryChildResidual=$queryChildResidual; queryChildPids=$jobPids;
        activeQueryPid=if($activeAfter){$activeAfter.pid}else{$null}; activeStillLive=$activeStillLive;
        exitChildCleanupOk=if($exitJson){$exitJson.childCleanupOk}else{$null};
        workerExitPath=$paths.workerExit; jobQueryOk=$jobQueryOk; assignMode=$assignMode; workerPid=$worker.Id
    })
} finally {
    [Sec215.Native]::CloseJob($job)
}
Write-Output ('SEC215_SESSION ' + ($paths.session))
