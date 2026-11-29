param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [Parameter(Mandatory=$true)][string]$ConfigPath,
    [Parameter(Mandatory=$true)][string]$IdentityPath,
    [Parameter(Mandatory=$true)][string]$GoPath,
    [Parameter(Mandatory=$true)][string]$ActiveChildPath,
    [Parameter(Mandatory=$true)][string]$StopPath,
    [Parameter(Mandatory=$true)][string]$StatusPath,
    [Parameter(Mandatory=$true)][string]$EventsPath,
    [Parameter(Mandatory=$true)][string]$FinalRequestPath,
    [Parameter(Mandatory=$true)][string]$FinalResponsePath,
    [string]$ReadyPath = '',
    [string]$WorkerExitPath = '',
    [int]$StartBarrierTimeoutMs = 30000,
    [int]$IntervalMs = 30000,
    [int]$QueryTimeoutMs = 20000,
    [int]$WorkerStopGraceMs = 5000,
    [string]$QueryScriptPath = (Join-Path $PSScriptRoot 'query-increment.ps1'),
    [ValidateSet('job','identity-suspended')][string]$ChildMode = 'job',
    [string]$ChildGoPath = '',
    [string]$NativeTypePath = (Join-Path $PSScriptRoot 'Sec215.Native.cs'),
    [string]$BaselinePath = '',
    [int64]$LastGoodApplication = -1,
    [int64]$LastGoodSystem = -1
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
if ([string]::IsNullOrWhiteSpace($ReadyPath)) { $ReadyPath = Join-Path $RoundPath 'event-worker-ready.json' }
if ([string]::IsNullOrWhiteSpace($WorkerExitPath)) { $WorkerExitPath = Join-Path $RoundPath 'event-worker-exit.json' }
if (-not (Test-Path -LiteralPath $RoundPath)) { New-Item -ItemType Directory -Force -Path $RoundPath | Out-Null }
$script:activeNative = $null
$script:activeProcess = $null
$script:seen = @{}
$script:seq = 0
$script:publishValid = $true
$script:newEventsTotal = 0
$script:periodicQueryCount = 0
$script:lastGoodApp = [int64]$LastGoodApplication
$script:lastGoodSys = [int64]$LastGoodSystem
$script:workerIdentity = $null

function Write-WorkerExit([int]$Code, [string]$Reason, [bool]$ChildCleanupOk = $false) {
    $obj = [ordered]@{
        schemaVersion = 1; at = Get-Sec215UtcNow; workerPid = $PID; exitCode = $Code;
        reason = $Reason; identity = $script:workerIdentity; lastGoodApplication = $script:lastGoodApp;
        lastGoodSystem = $script:lastGoodSys; activeQueryPid = $null; childCleanupOk = $ChildCleanupOk
    }
    try { Write-Sec215AtomicJson -Path $WorkerExitPath -Value $obj } catch {}
    exit $Code
}

if ([string]::IsNullOrWhiteSpace($BaselinePath)) { $BaselinePath = Join-Path $RoundPath 'event-baseline.json' }
if ($script:lastGoodApp -lt 0 -or $script:lastGoodSys -lt 0) {
    $baseline = Read-Sec215Json -Path $BaselinePath
    if ($null -eq $baseline -or $null -eq $baseline.Application -or $null -eq $baseline.System) {
        Write-WorkerExit 3 ('baseline L required: ' + $BaselinePath)
    }
    $script:lastGoodApp = [int64]$baseline.Application
    $script:lastGoodSys = [int64]$baseline.System
}

function Write-ActiveChild($Process, [string]$QueryType, [string]$State, [bool]$Suspended) {
    $identity = $null
    $procId = $null
    if ($Process) {
        if ($Process.PSObject.Properties['Pid'] -and $Process.Pid) { $procId = [int]$Process.Pid }
        elseif ($Process.PSObject.Properties['Id'] -and $Process.Id) { $procId = [int]$Process.Id }
    }
    if ($procId) {
        if ($Process -is [System.Diagnostics.Process]) {
            try {
                $cim = Get-CimInstance Win32_Process -Filter ("ProcessId=" + $procId) -ErrorAction SilentlyContinue
                $identity = [ordered]@{
                    pid = $procId; processStartTimeUtc = $Process.StartTime.ToUniversalTime().ToString('o');
                    executablePath = $Process.Path; commandLine = if ($cim) { $cim.CommandLine } else { $null };
                    parentPid = $PID
                }
            } catch { $identity = $null }
        }
        if ($null -eq $identity -and $Process.PSObject.Properties['ExecutablePath'] -and $Process.PSObject.Properties['StartTimeUtc']) {
            $identity = [ordered]@{
                pid = $procId; processStartTimeUtc = [string]$Process.StartTimeUtc;
                executablePath = [string]$Process.ExecutablePath; commandLine = [string]$Process.CommandLine;
                parentPid = $PID
            }
        }
        if ($null -eq $identity) {
            try { $identity = Get-Sec215ProcessIdentity -ProcessId $procId } catch {}
        }
    }
    $obj = [ordered]@{
        schemaVersion = 1; at = Get-Sec215UtcNow; pid = if ($identity) { [int]$identity.pid } else { $null };
        processStartTimeUtc = if ($identity) { $identity.processStartTimeUtc } else { $null };
        executablePath = if ($identity) { $identity.executablePath } else { $null };
        commandLine = if ($identity) { $identity.commandLine } else { $null };
        parentPid = $PID; queryType = $QueryType; querySeq = $script:seq; state = $State;
        suspended = $Suspended; workerPid = $PID
    }
    Write-Sec215AtomicJson -Path $ActiveChildPath -Value $obj
}

function Clear-ActiveChild {
    try {
        if (Test-Path -LiteralPath $ActiveChildPath) { Remove-Item -LiteralPath $ActiveChildPath -Force -ErrorAction SilentlyContinue }
    } catch {}
    $script:activeNative = $null
    $script:activeProcess = $null
}

function Stop-ActiveChild([string]$Reason) {
    $active = Read-Sec215Json -Path $ActiveChildPath
    $nativeIdentity = $null
    if ($null -ne $script:activeNative) {
        $nativeIdentity = [ordered]@{
            pid = [int]$script:activeNative.Pid; processStartTimeUtc = [string]$script:activeNative.StartTimeUtc;
            executablePath = [string]$script:activeNative.ExecutablePath; commandLine = [string]$script:activeNative.CommandLine;
            parentPid = $PID; querySeq = $script:seq; suspended = $true; state = 'residual'
        }
    }
    $hadChild = ($null -ne $script:activeNative -or $null -ne $script:activeProcess -or ($active -and $active.pid) -or $null -ne $nativeIdentity)
    $confirmed = (-not $hadChild)
    $childPid = if ($active -and $active.pid) { [int]$active.pid } elseif ($nativeIdentity) { [int]$nativeIdentity.pid } else { $null }
    if ($null -ne $script:activeNative) {
        $native = $script:activeNative
        try { [Sec215.Native]::Kill($native) } catch {}
        try { $confirmed = [Sec215.Native]::WaitForExit($native, [Math]::Max(1000, $WorkerStopGraceMs)) } catch { $confirmed = $false }
        if ($confirmed) { try { [Sec215.Native]::Close($native) } catch {}; $script:activeNative = $null }
    }
    if ($null -ne $script:activeProcess) {
        $proc = $script:activeProcess
        try { if (-not $proc.HasExited) { $proc.Kill() } } catch {}
        try {
            $exited = $proc.WaitForExit([Math]::Max(1000, $WorkerStopGraceMs))
            $confirmed = ($exited -and $proc.HasExited)
        } catch { $confirmed = $false }
        if ($confirmed) { $script:activeProcess = $null }
    }
    if ($childPid -and $childPid -gt 0) {
        try {
            $now = Get-Sec215ProcessIdentity -ProcessId $childPid
            if ($now.processStartTimeUtc -eq $active.processStartTimeUtc -and $now.executablePath -eq $active.executablePath) {
                Stop-Process -Id $childPid -Force -ErrorAction SilentlyContinue
            }
        } catch {}
        $deadline = (Get-Date).AddMilliseconds([Math]::Max(1000, $WorkerStopGraceMs))
        do {
            $alive = $false
            try { $alive = [Sec215.Native]::IsProcessAlive($childPid) } catch { $alive = $true }
            if (-not $alive) { break }
            Start-Sleep -Milliseconds 50
        } while ((Get-Date) -lt $deadline)
        if ($alive) { $confirmed = $false } elseif ($hadChild) { $confirmed = $true }
    }
    if ($confirmed) {
        Clear-ActiveChild
    } else {
        # Keep/write the identity record for observer/residual; never infer closure from deletion.
        if ($null -ne $nativeIdentity) {
            $nativeIdentity.reason = $Reason
            Write-Sec215AtomicJson -Path $ActiveChildPath -Value $nativeIdentity
        }
    }
    return [pscustomobject]@{ reason=$Reason; hadChild=$hadChild; confirmed=$confirmed; pid=$childPid; residual=(-not $confirmed) }
}

function Build-QueryArgs([string]$OutPath, [bool]$Final, [string]$EndCut) {
    $args = @('-NoProfile', '-File', $QueryScriptPath, '-ConfigPath', $ConfigPath, '-OutPath', $OutPath,
        '-LastGoodApplication', [string]$script:lastGoodApp, '-LastGoodSystem', [string]$script:lastGoodSys,
        '-QueryTimeoutMs', [string]$QueryTimeoutMs)
    if ($Final) { $args += '-Final'; if ($EndCut) { $args += @('-EndCut', $EndCut) } }
    return $args
}

function Invoke-QueryChild([bool]$Final, [string]$EndCut, [string]$QueryType) {
    $script:seq++
    $outPath = Join-Path $RoundPath ('query-child-{0:D5}.json' -f $script:seq)
    if (Test-Path -LiteralPath $outPath) { Remove-Item -LiteralPath $outPath -Force }
    $pwsh = (Get-Command pwsh -ErrorAction Stop).Source
    $queryArgs = Build-QueryArgs $outPath $Final $EndCut
    $result = $null
    $timedOut = $false
    $interruptedByFinal = $false
    $interruptedByStop = $false
    if (Test-Path -LiteralPath $StopPath) {
        return [ordered]@{
            schemaVersion = 1; mode = if ($Final) { 'final-incremental' } else { 'scheduled-incremental' };
            valid = $false; timeout = $false; interruptedByFinal = $false; interruptedByStop = $true; error = 'stop requested before query child';
            application = @{ valid = $false; fromRecordId = $script:lastGoodApp + 1; coveredHigh = $script:lastGoodApp; maxMatchedId = $script:lastGoodApp; events = @(); eventCount = 0; error = 'stopped' };
            system = @{ valid = $false; fromRecordId = $script:lastGoodSys + 1; coveredHigh = $script:lastGoodSys; maxMatchedId = $script:lastGoodSys; events = @(); eventCount = 0; error = 'stopped' };
            elapsedMs = 0; budgetMs = $QueryTimeoutMs
        }
    }
    if ($ChildMode -eq 'identity-suspended') {
        if (-not ('Sec215.Native' -as [type])) { Add-Type -Path $NativeTypePath }
        $argLine = ($queryArgs | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"','\"') + '"' } else { $_ } }) -join ' '
        $native = [Sec215.Native]::CreateSuspended($pwsh, $argLine, $RoundPath)
        $script:activeNative = $native
        $proxy = [pscustomobject]@{ Pid = $native.Pid; StartTimeUtc = $native.StartTimeUtc; ExecutablePath = $native.ExecutablePath; CommandLine = $native.CommandLine }
        Write-ActiveChild $proxy $QueryType 'suspended' $true
        $childGo = Join-Path $RoundPath ('event-query-child-go-{0:D5}.json' -f $script:seq)
        if (Test-Path -LiteralPath $childGo) { Remove-Item -LiteralPath $childGo -Force }
        $deadline = (Get-Date).AddMilliseconds([Math]::Max(1000, $WorkerStopGraceMs))
        while (-not (Test-Path -LiteralPath $childGo)) {
            if (Test-Path -LiteralPath $StopPath) { Stop-ActiveChild 'stop marker'; $interruptedByStop = $true; break }
            if (-not $Final -and (Test-Path -LiteralPath $FinalRequestPath)) { Stop-ActiveChild 'final priority'; $interruptedByFinal = $true; break }
            if ((Get-Date) -gt $deadline) { Stop-ActiveChild 'child-go timeout'; $timedOut = $true; break }
            Start-Sleep -Milliseconds 50
        }
        if (-not $timedOut -and -not $interruptedByFinal) {
            $go = Read-Sec215Json -Path $childGo
            $goPid = if ($go -and $go.verifiedPid) { [int]$go.verifiedPid } else { -1 }
            $goSeq = if ($go -and $null -ne $go.querySeq) { [int]$go.querySeq } else { -1 }
            if ($goPid -ne [int]$native.Pid -or $goSeq -ne $script:seq) {
                Stop-ActiveChild 'child-go identity mismatch'; $timedOut = $true
            }
        }
        if (-not $timedOut -and -not $interruptedByFinal) {
            [Sec215.Native]::Resume($native)
            Write-ActiveChild $proxy $QueryType 'running' $false
            $deadline = (Get-Date).AddMilliseconds($QueryTimeoutMs + 1000)
            while ($true) {
                if (Test-Path -LiteralPath $StopPath) { Stop-ActiveChild 'stop marker'; $interruptedByStop = $true; break }
                if (-not $Final -and (Test-Path -LiteralPath $FinalRequestPath)) { Stop-ActiveChild 'final priority'; $interruptedByFinal = $true; break }
                if ([Sec215.Native]::WaitForExit($native, 100)) { break }
                if ((Get-Date) -gt $deadline) { Stop-ActiveChild 'query timeout'; $timedOut = $true; break }
            }
        }
        [Sec215.Native]::Close($native)
    } else {
        $proc = Start-Process -FilePath $pwsh -ArgumentList $queryArgs -PassThru -WindowStyle Hidden
        $script:activeProcess = $proc
        Write-ActiveChild $proc $QueryType 'running' $false
        $deadline = (Get-Date).AddMilliseconds($QueryTimeoutMs + 1000)
        while (-not $proc.HasExited) {
            if (Test-Path -LiteralPath $StopPath) { Stop-ActiveChild 'stop marker'; $interruptedByStop = $true; break }
            if (-not $Final -and (Test-Path -LiteralPath $FinalRequestPath)) { Stop-ActiveChild 'final priority'; $interruptedByFinal = $true; break }
            if ((Get-Date) -gt $deadline) { Stop-ActiveChild 'query timeout'; $timedOut = $true; break }
            Start-Sleep -Milliseconds 50
        }
        if (-not $timedOut -and -not $interruptedByFinal) {
            try { $result = Read-Sec215Json -Path $outPath } catch { $result = $null }
        }
        Clear-ActiveChild
    }
    if (-not $timedOut -and -not $interruptedByFinal -and -not $interruptedByStop) { try { $result = Read-Sec215Json -Path $outPath } catch { $result = $null } }
    if ($null -eq $result) {
        $errText = if ($interruptedByStop) { 'query child preempted by stop request' } elseif ($interruptedByFinal) { 'periodic query preempted by final request' } elseif ($timedOut) { 'query child timeout' } else { 'query child output missing' }
        $result = [ordered]@{
            schemaVersion = 1; mode = if ($Final) { 'final-incremental' } else { 'scheduled-incremental' };
            valid = $false; timeout = $timedOut; interruptedByFinal = $interruptedByFinal; interruptedByStop = $interruptedByStop; error = $errText;
            application = @{ valid = $false; fromRecordId = $script:lastGoodApp + 1; coveredHigh = $script:lastGoodApp; maxMatchedId = $script:lastGoodApp; events = @(); eventCount = 0; error = 'child failed' };
            system = @{ valid = $false; fromRecordId = $script:lastGoodSys + 1; coveredHigh = $script:lastGoodSys; maxMatchedId = $script:lastGoodSys; events = @(); eventCount = 0; error = 'child failed' };
            elapsedMs = $null; budgetMs = $QueryTimeoutMs
        }
    }
    return $result
}

function Append-Events($Query) {
    $appended = 0
    foreach ($section in @(@('Application',$Query.application), @('System',$Query.system))) {
        $log = $section[0]; $res = $section[1]
        foreach ($ev in @($res.events)) {
            if ($null -eq $ev) { continue }
            $key = "$log`:$($ev.recordId)"
            if ($script:seen.ContainsKey($key)) { continue }
            $script:seen[$key] = $true
            $line = $ev | ConvertTo-Json -Depth 10 -Compress
            try {
                [IO.File]::AppendAllText($EventsPath, $line + "`n", [Text.UTF8Encoding]::new($false))
                $appended++
            } catch {
                $script:publishValid = $false
                throw
            }
        }
    }
    $script:newEventsTotal += $appended
    return $appended
}

function Get-StatusSection($Result) {
    return [ordered]@{
        log = $Result.log; valid = $Result.valid; fromRecordId = $Result.fromRecordId;
        coveredHigh = $Result.coveredHigh; maxMatchedId = $Result.maxMatchedId;
        eventCount = $Result.eventCount; queryStartedAt = $Result.queryStartedAt;
        queryCompletedAt = $Result.queryCompletedAt; durationMs = $Result.durationMs;
        noMatchingEvents = $Result.noMatchingEvents; postEndCutCount = $Result.postEndCutCount;
        error = $Result.error; eventsOmitted = $true
    }
}

function Publish-Status($Query, [string]$State, [string]$NextDueAt) {
    $appOk = ($Query.application.valid -eq $true)
    $sysOk = ($Query.system.valid -eq $true)
    $valid = ($Query.valid -eq $true -and $appOk -and $sysOk -and -not $Query.timeout)
    $coverageComplete = $valid -and $Query.application.coveredHigh -ne $null -and $Query.system.coveredHigh -ne $null
    $publishOk = $script:publishValid
    $status = [ordered]@{
        schemaVersion = 1; sec215Schema = 1; mode = 'scheduled-incremental'; async = $true;
        at = Get-Sec215UtcNow; workerPid = $PID; querySeq = $script:seq;
        queryStartedAt = $Query.startedAt; queryCompletedAt = $Query.completedAt;
        durationMs = $Query.elapsedMs; intervalMs = $IntervalMs; nextDueAt = $NextDueAt;
        state = $State; timeout = ($Query.timeout -eq $true); skippedCycles = 0;
        activeQueryPid = $null; activeQueryType = $null;
        queryFromRecordId = [ordered]@{ application = $Query.application.fromRecordId; system = $Query.system.fromRecordId };
        coveredHigh = [ordered]@{ application = $Query.application.coveredHigh; system = $Query.system.coveredHigh };
        maxMatchedId = [ordered]@{ application = $Query.application.maxMatchedId; system = $Query.system.maxMatchedId };
        queryToRecordId = [ordered]@{ application = $Query.application.coveredHigh; system = $Query.system.coveredHigh };
        application = Get-StatusSection $Query.application; system = Get-StatusSection $Query.system;
        valid = $valid; eventPublishValid = $publishOk; coverageComplete = $coverageComplete;
        newEvents = $script:newEventsTotal; newEventsTotal = $script:newEventsTotal; pendingAttribution = ($script:newEventsTotal -gt 0);
        lastGoodApplication = $script:lastGoodApp; lastGoodSystem = $script:lastGoodSys;
        lastSuccessfulAppAt = if ($appOk) { $Query.application.queryCompletedAt } else { $null };
        lastSuccessfulSystemAt = if ($sysOk) { $Query.system.queryCompletedAt } else { $null };
        lastSuccessfulEventQueryAt = if ($valid) { $Query.completedAt } else { $null };
        lastQueryState = $State; periodicQueryCount = $script:periodicQueryCount;
        xpathConfigSha = $Query.xpathConfigSha; gapSec = $null; overLimit = $false;
        consecutiveInvalid = if ($valid) { 0 } else { 1 }; maxGapSec = $null
    }
    try { Write-Sec215AtomicJson -Path $StatusPath -Value $status } catch { $script:publishValid = $false }
    return [pscustomobject]@{ Valid = $valid; PublishOk = ($script:publishValid); AppHigh = $Query.application.coveredHigh; SystemHigh = $Query.system.coveredHigh }
}

function Process-Query($Query, [string]$State) {
    try { $null = Append-Events $Query } catch { $script:publishValid = $false }
    if ($State -eq 'periodic') { $script:periodicQueryCount++ }
    $pub = Publish-Status $Query $State $script:nextDueAt
    if ($pub.Valid -and $pub.PublishOk) {
        $oldApp = $script:lastGoodApp; $oldSys = $script:lastGoodSys
        $script:lastGoodApp = [int64]$pub.AppHigh
        $script:lastGoodSys = [int64]$pub.SystemHigh
        try {
            $st = Read-Sec215Json -Path $StatusPath
            if ($null -eq $st) { throw 'status missing after publish' }
            $st.lastGoodApplication = $script:lastGoodApp
            $st.lastGoodSystem = $script:lastGoodSys
            $st.newEventsTotal = $script:newEventsTotal
            Write-Sec215AtomicJson -Path $StatusPath -Value $st
        } catch {
            # Committed watermark must match persisted status; otherwise revert and stay NC.
            $script:lastGoodApp = $oldApp; $script:lastGoodSys = $oldSys
            $script:publishValid = $false
            $pub.PublishOk = $false
        }
    }
    return $pub
}

# Startup identity; no query child before go.
$script:workerIdentity = Get-Sec215ProcessIdentity -ProcessId $PID
Write-Sec215AtomicJson -Path $IdentityPath -Value ([ordered]@{ schemaVersion = 1; at = Get-Sec215UtcNow; identity = $script:workerIdentity; startBarrier = $GoPath; childMode = $ChildMode })
$goDeadline = (Get-Date).AddMilliseconds([Math]::Max(1000, $StartBarrierTimeoutMs))
while (-not (Test-Path -LiteralPath $GoPath)) {
    if (Test-Path -LiteralPath $StopPath) { Write-WorkerExit 2 'stop before go' $true }
    if ((Get-Date) -gt $goDeadline) { Write-WorkerExit 2 'start barrier timeout' }
    Start-Sleep -Milliseconds 100
}
$go = Read-Sec215Json -Path $GoPath
if ($go -and $go.mode -eq 'identity-suspended') { $ChildMode = 'identity-suspended' }
if ($ChildMode -eq 'identity-suspended' -and -not $ChildGoPath) { $ChildGoPath = Join-Path $RoundPath 'event-query-child-go.json' }

$script:nextDueAt = Get-Sec215UtcNow
$first = Invoke-QueryChild $false '' 'periodic'
$firstPub = Process-Query $first 'first'
if (Test-Path -LiteralPath $StopPath) {
    $stopAfterFirst = Stop-ActiveChild 'stop after first query'
    Write-WorkerExit 0 'stop after first query' ([bool]$stopAfterFirst.confirmed)
}
if (-not $firstPub.Valid -or -not $firstPub.PublishOk) {
    Write-WorkerExit 3 ('first query invalid: ' + ($first.error))
}
Write-Sec215AtomicJson -Path $ReadyPath -Value ([ordered]@{ schemaVersion = 1; at = Get-Sec215UtcNow; workerPid = $PID; ready = $true; jobMode = $ChildMode; firstQuerySeq = $script:seq; firstQueryValid = $true })

$lastScheduled = Get-Date
$nextDue = $lastScheduled.AddMilliseconds($IntervalMs)
while ($true) {
    if (Test-Path -LiteralPath $StopPath) {
        $stopResult = Stop-ActiveChild 'stop marker'
        Write-WorkerExit 0 'stop marker' ([bool]$stopResult.confirmed)
    }
    if (Test-Path -LiteralPath $FinalRequestPath) {
        $req = Read-Sec215Json -Path $FinalRequestPath
        Stop-ActiveChild 'final priority' | Out-Null
        $endCut = if ($req -and $null -ne $req.endCut) {
            if ($req.endCut -is [datetime]) { ([datetime]$req.endCut).ToUniversalTime().ToString('o') } else { [string]$req.endCut }
        } else { Get-Sec215UtcNow }
        $finalQuery = Invoke-QueryChild $true $endCut 'final'
        $finalPub = Process-Query $finalQuery 'final'
        $response = [ordered]@{
            schemaVersion = 1; type = 'final'; at = Get-Sec215UtcNow; workerPid = $PID;
            requestedAt = if ($req -and $req.requestedAt -is [datetime]) { ([datetime]$req.requestedAt).ToUniversalTime().ToString('o') } elseif ($req) { $req.requestedAt } else { $null }; endCut = $endCut;
            query = $finalQuery; valid = $finalPub.Valid; publishValid = $finalPub.PublishOk;
            cumulativeNewEvents = $script:newEventsTotal;
            finalEventValid = ($finalPub.Valid -and $finalPub.PublishOk -and $script:newEventsTotal -eq 0 -and $finalQuery.application.valid -and $finalQuery.system.valid -and $finalQuery.application.eventCount -eq 0 -and $finalQuery.system.eventCount -eq 0);
            finalCoverageHigh = [ordered]@{ application = $finalQuery.application.coveredHigh; system = $finalQuery.system.coveredHigh };
            maxMatchedId = [ordered]@{ application = $finalQuery.application.maxMatchedId; system = $finalQuery.system.maxMatchedId };
            eventCount = [int]$finalQuery.application.eventCount + [int]$finalQuery.system.eventCount;
            postEndCutCount = [int]$finalQuery.application.postEndCutCount + [int]$finalQuery.system.postEndCutCount
        }
        Write-Sec215AtomicJson -Path $FinalResponsePath -Value $response
        try { Remove-Item -LiteralPath $FinalRequestPath -Force } catch {}
        while (-not (Test-Path -LiteralPath $StopPath)) { Start-Sleep -Milliseconds 100 }
        $finalStop = Stop-ActiveChild 'stop after final'
        Write-WorkerExit 0 'final complete' ([bool]$finalStop.confirmed)
    }
    $now = Get-Date
    if ($now -ge $nextDue) {
        $lastScheduled = $now
        $script:nextDueAt = $nextDue.ToUniversalTime().ToString('o')
        $q = Invoke-QueryChild $false '' 'periodic'
        $null = Process-Query $q 'periodic'
        $nextDue = $lastScheduled.AddMilliseconds($IntervalMs)
        if ((Get-Date) -gt $nextDue) { $nextDue = (Get-Date).AddMilliseconds($IntervalMs) }
    }
    Start-Sleep -Milliseconds 250
}
