param(
    [string]$EvidenceDir='E:/feature-qt/tmp/executor141-sec215-runtime-20261114/test-evidence'
)
$ErrorActionPreference='Stop'
$coreRoot=Split-Path -Parent $PSScriptRoot
$runtimeRoot=Join-Path $coreRoot 'runtime'
. (Join-Path $coreRoot 'Sec215.Common.ps1')
$failures=New-Object System.Collections.Generic.List[string]
$results=New-Object System.Collections.Generic.List[object]
function Add-Result([string]$Name,[bool]$Pass,[string]$Detail=''){
    $results.Add([pscustomobject]@{name=$Name;pass=$Pass;detail=$Detail})
    if(-not $Pass){$failures.Add($Name+': '+$Detail)}
    Write-Output (('{0} {1} {2}' -f $(if($Pass){'PASS'}else{'FAIL'}),$Name,$Detail))
}
function Assert-True([bool]$Condition,[string]$Name,[string]$Detail=''){Add-Result $Name $Condition $Detail}
function Read-Json([string]$Path){if(-not(Test-Path -LiteralPath $Path)){return $null};try{return (Get-Content -LiteralPath $Path -Raw -Encoding UTF8|ConvertFrom-Json)}catch{return $null}}
if(Test-Path -LiteralPath $EvidenceDir){
    $existingEvidence=@(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if($existingEvidence.Count -gt 0){$EvidenceDir=Join-Path $EvidenceDir ('run-'+[guid]::NewGuid().ToString('N').Substring(0,12))}
}
if(-not(Test-Path -LiteralPath $EvidenceDir)){New-Item -ItemType Directory -Path $EvidenceDir -Force|Out-Null}
$pwsh=(Get-Command pwsh -ErrorAction Stop).Source
$config=Join-Path $coreRoot 'sec215.config.json'
$native=Join-Path $coreRoot 'Sec215.Native.cs'
$worker=Join-Path $coreRoot 'event-worker.ps1'
$session=Join-Path $coreRoot 'Start-Sec215WorkerSession.ps1'
$finalize=Join-Path $coreRoot 'Finalize-Sec215State.ps1'
$stub=Join-Path $coreRoot 'tests/Stub-Query.ps1'
$cleanup=Join-Path $runtimeRoot 'Finalize-Cleanup.ps1'

# 1. AST parse: every runtime script and this test must parse with zero errors.
$astFiles=@(Get-ChildItem -LiteralPath $runtimeRoot -Filter '*.ps1' -File|ForEach-Object{$_.FullName})
$astFiles+=$PSCommandPath
$astErrors=@()
foreach($file in $astFiles){
    $tokens=$null;$errors=$null
    [void][System.Management.Automation.Language.Parser]::ParseFile($file,[ref]$tokens,[ref]$errors)
    if(@($errors).Count){$astErrors+=@($errors|ForEach-Object{$file+': '+$_.Message})}
}
Assert-True (@($astErrors).Count -eq 0) 'ast_zero_errors' (@($astErrors)-join '; ')

# 2. Worker session with a fast stub query: ready, status, measured cleanup.
$round1=Join-Path $EvidenceDir 'round-worker'
New-Item -ItemType Directory -Path $round1 -Force|Out-Null
$baseline=Join-Path $round1 'event-baseline.json'
@{at=(Get-Date).ToString('o');Application=0;System=0}|ConvertTo-Json|Set-Content -LiteralPath $baseline -Encoding utf8
$sessionOut=Join-Path $round1 'session.stdout.log'
& $pwsh -NoProfile -File $session -RoundPath $round1 -ConfigPath $config -WorkerScriptPath $worker -QueryScriptPath $stub -NativeTypePath $native -StartBarrierTimeoutMs 30000 -ReadyTimeoutMs 30000 -WorkerStopGraceMs 5000 -IntervalMs 5000 -QueryTimeoutMs 20000 -BaselinePath $baseline -StopAfterReady *> $sessionOut
$sessionRc=$LASTEXITCODE
$ready=Read-Json (Join-Path $round1 'event-worker-ready.json')
$status=Read-Json (Join-Path $round1 'event-query-status.json')
$sessionStart=Read-Json (Join-Path $round1 'event-session-start.json')
$sessionCleanup=Read-Json (Join-Path $round1 'event-session-cleanup.json')
Assert-True ($sessionRc -eq 0) 'worker_session_exit_zero' ('rc='+$sessionRc)
Assert-True ($null -ne $ready -and $ready.ready -eq $true) 'worker_ready' ''
Assert-True ($null -ne $status -and $status.valid -eq $true -and $status.application.valid -eq $true -and $status.system.valid -eq $true) 'worker_status_valid' ''
Assert-True ($null -ne $sessionStart -and $sessionStart.jobAssigned -eq $true -and $sessionStart.assignMode -eq 'job') 'session_job_assigned' ''
Assert-True ($null -ne $status -and [int]$status.intervalMs -eq 5000) 'worker_interval_wired' ('interval='+ [string]$status.intervalMs)
Assert-True ($null -ne $sessionStart -and [int]$sessionStart.sessionPid -gt 0 -and [int]$sessionStart.intervalMs -eq 5000 -and [int]$sessionStart.queryTimeoutMs -eq 20000) 'session_interval_recorded' ('sessionPid=' + [string]$sessionStart.sessionPid + ' interval=' + [string]$sessionStart.intervalMs)
Assert-True ($null -ne $sessionCleanup -and $sessionCleanup.workerTerminated -eq $true -and $sessionCleanup.workerJobTerminated -eq $true -and $sessionCleanup.queryChildResidual -eq $false) 'session_cleanup_closed' ''

# 2b. Real serialized identity round-trip: ConvertFrom-Json returns DateTime for ISO strings,
# so identity comparisons must use UTC ticks rather than string equality.
$workerIdentityReal=Read-Sec215Json -Path (Join-Path $round1 'event-worker-start.json')
$sessionIdentityReal=Read-Sec215Json -Path (Join-Path $round1 'event-session-start.json')
$workerRecordTicks=if($workerIdentityReal){ConvertTo-Sec215UtcTicks $workerIdentityReal.identity.processStartTimeUtc}else{$null}
$sessionRecordTicks=if($sessionIdentityReal){ConvertTo-Sec215UtcTicks $sessionIdentityReal.sessionIdentity.processStartTimeUtc}else{$null}
Assert-True ($null -ne $workerRecordTicks -and $null -ne $sessionRecordTicks) 'identity_real_json_ticks' ('worker='+[string]$workerRecordTicks+' session='+[string]$sessionRecordTicks)
$probe=$null
try{
    $probe=Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile','-Command','Start-Sleep -Seconds 20') -PassThru -WindowStyle Hidden
    $probeIdentity=Get-Sec215ProcessIdentity -ProcessId $probe.Id
    $probePath=Join-Path $EvidenceDir 'identity-probe.json'
    Write-Sec215AtomicJson -Path $probePath -Value ([ordered]@{schemaVersion=1;identity=$probeIdentity})
    $probeParsed=Read-Sec215Json -Path $probePath
    $probeFresh=Get-Sec215ProcessIdentity -ProcessId $probe.Id
    $parsedTicks=ConvertTo-Sec215UtcTicks $probeParsed.identity.processStartTimeUtc
    $freshTicks=ConvertTo-Sec215UtcTicks $probeFresh.processStartTimeUtc
    $parsedType=if($null -ne $probeParsed.identity.processStartTimeUtc){$probeParsed.identity.processStartTimeUtc.GetType().FullName}else{$null}
    Assert-True ($null -ne $parsedTicks -and $null -ne $freshTicks -and $parsedTicks -eq $freshTicks -and [string]$probeParsed.identity.executablePath -eq [string]$probeFresh.executablePath) 'identity_json_roundtrip_ticks' ('type='+[string]$parsedType+' parsed='+[string]$parsedTicks+' fresh='+[string]$freshTicks)
}catch{Assert-True $false 'identity_json_roundtrip_ticks' $_.Exception.Message}finally{if($probe -and -not $probe.HasExited){try{$probe.Kill();$null=$probe.WaitForExit(5000)}catch{}}}

# 2c. Start-Process ArgumentList quoting: a spaced label must reach the child as one argument,
# the same boundary used by the no-input chain harness for -EntryLabel.
$argProbeScript=Join-Path $EvidenceDir 'arg-probe.ps1'
[IO.File]::WriteAllText($argProbeScript,'param([string]$Label,[string]$OutPath) [ordered]@{label=$Label;argCount=$args.Count} | ConvertTo-Json | Set-Content -LiteralPath $OutPath -Encoding UTF8',(New-Object System.Text.UTF8Encoding -ArgumentList $false))
$argProbeOut=Join-Path $EvidenceDir 'arg-probe.json'
$spacedLabel='probe label with spaces;and semicolons'
$argProbeProcess=Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile','-File',$argProbeScript,'-Label',('"'+$spacedLabel+'"'),'-OutPath',$argProbeOut) -Wait -PassThru -WindowStyle Hidden
$argProbe=Read-Sec215Json -Path $argProbeOut
Assert-True ($argProbeProcess.ExitCode -eq 0 -and $null -ne $argProbe -and [string]$argProbe.label -eq $spacedLabel) 'start_process_spaced_arg_roundtrip' ('exit='+$argProbeProcess.ExitCode+' label='+[string]$argProbe.label)

# 3. Two-stage final freeze using the measured cleanup from step 2.
$finalResponse=Join-Path $round1 'event-final-response.json'
$query=@{application=@{valid=$true;fromRecordId=1;coveredHigh=1;maxMatchedId=0;eventCount=0;events=@()};system=@{valid=$true;fromRecordId=1;coveredHigh=1;maxMatchedId=0;eventCount=0;events=@()}}
@{schemaVersion=1;type='final';endCut=(Get-Date).ToUniversalTime().ToString('o');valid=$true;publishValid=$true;finalEventValid=$true;finalCoverageHigh=@{application=1;system=1};maxMatchedId=@{application=0;system=0};eventCount=0;postEndCutCount=0;cumulativeNewEvents=0;query=$query}|ConvertTo-Json -Depth 12|Set-Content -LiteralPath $finalResponse -Encoding utf8
& $pwsh -NoProfile -File $finalize -FinalResponsePath $finalResponse -OutDir $round1 -CleanupScriptPath $cleanup -QueueDumpCutoff (Get-Date).ToString('o') *> (Join-Path $round1 'finalize.stdout.log')
$finalizeRc=$LASTEXITCODE
$finalState=Read-Json (Join-Path $round1 'FINAL_EVENT_STATE.json')
$finalQuery=Read-Json (Join-Path $round1 'FINAL_EVENT_QUERY.json')
Assert-True ($finalizeRc -eq 0) 'finalize_exit_zero' ('rc='+$finalizeRc)
Assert-True ($null -ne $finalQuery -and $finalQuery.provisional -eq $true) 'final_query_frozen' ''
Assert-True ($null -ne $finalState -and $finalState.acceptanceValid -eq $true -and $finalState.completionStatus -eq 'complete') 'final_state_complete' ''

# 4. Obsolete parameters fail closed at the controller and at the outer binding.
$paramsPath=Join-Path $EvidenceDir 'obsolete-controller-params.json'
@{ObserverScript='x';ObserverScriptSha=('A'*64);RoundName='R';Exe='x';ExpectedSha=('A'*64);Head='x';Launcher='x';BasePath=$EvidenceDir;CapRoot=$EvidenceDir;WindowStart='2026-01-01T00:00:00+08:00';BusinessStop='2026-01-01T00:10:00+08:00';HardEnd='2026-01-01T00:20:00+08:00';EventQueryGapStopMs=10000}|ConvertTo-Json|Set-Content -LiteralPath $paramsPath -Encoding utf8
& $pwsh -NoProfile -File (Join-Path $runtimeRoot 'Start-Sec215Controller.ps1') -ParametersPath $paramsPath -OuterScript (Join-Path $runtimeRoot 'outer-host.ps1') *> (Join-Path $EvidenceDir 'controller-obsolete.log')
Assert-True ($LASTEXITCODE -ne 0) 'controller_rejects_obsolete' ('rc='+$LASTEXITCODE)
& $pwsh -NoProfile -File (Join-Path $runtimeRoot 'outer-host.ps1') -ObserverScript 'x' -ObserverScriptSha ('A'*64) -RoundName 'R' -Exe 'x' -ExpectedSha ('A'*64) -Head 'x' -Launcher 'x' -BasePath $EvidenceDir -CapRoot $EvidenceDir -WindowStart '2026-01-01T00:00:00+08:00' -BusinessStop '2026-01-01T00:10:00+08:00' -HardEnd '2026-01-01T00:20:00+08:00' -EventQueryGapStopMs 10000 *> (Join-Path $EvidenceDir 'outer-obsolete.log')
Assert-True ($LASTEXITCODE -ne 0) 'outer_rejects_obsolete' ('rc='+$LASTEXITCODE)

# 5. Startup order regression: inner starts the real WorkerSession before waiting for outer
#    priority-ready; outer sets observer High only after worker-ready and writes priority-ready
#    before inner launches Qt. This is the 2026-11-14 deadlock fix.
$innerPath=Join-Path $runtimeRoot 'inner-observer.ps1'
$outerPath=Join-Path $runtimeRoot 'outer-host.ps1'
$sessionPath=Join-Path $coreRoot 'Start-Sec215WorkerSession.ps1'
$innerText=Get-Content -LiteralPath $innerPath -Raw -Encoding UTF8
$outerText=Get-Content -LiteralPath $outerPath -Raw -Encoding UTF8
$sessionText=Get-Content -LiteralPath $sessionPath -Raw -Encoding UTF8
$innerSessionIndex=$innerText.IndexOf('Start-Sec215WorkerSession.ps1')
$innerWorkerReadyIndex=$innerText.IndexOf('event-worker-ready.json')
$innerPriorityWaitIndex=$innerText.IndexOf('observer priority ready timeout')
$innerQtLaunchIndex=$innerText.IndexOf('launcher start failed')
Assert-True ($innerSessionIndex -ge 0 -and $innerWorkerReadyIndex -gt $innerSessionIndex -and $innerPriorityWaitIndex -gt $innerWorkerReadyIndex -and $innerQtLaunchIndex -gt $innerPriorityWaitIndex) 'inner_startup_order' ('session='+$innerSessionIndex+' ready='+$innerWorkerReadyIndex+' priority='+$innerPriorityWaitIndex+' qt='+$innerQtLaunchIndex)
Assert-True ($innerText -notmatch 'AddSeconds\(20\)') 'inner_no_hardcoded_20s' ''
Assert-True ($innerText -match '\$PriorityReadyWaitMs') 'inner_priority_wait_param' ''
Assert-True ($innerText -match 'invalid priority ready wait') 'inner_priority_wait_validation' ''
Assert-True ($innerText -match 'priority-wait-start\.json' -and $innerText -match 'priority-ready-seen\.json') 'inner_priority_evidence' ''
$outerWorkerReadyIndex=$outerText.IndexOf('event-worker-ready.json')
$outerPrioritySetIndex=$outerText.IndexOf('PriorityClass=[Diagnostics.ProcessPriorityClass]::High')
$outerPriorityWriteIndex=$outerText.IndexOf('observerPriorityReady|ConvertTo-Json')
Assert-True ($outerWorkerReadyIndex -ge 0 -and $outerPrioritySetIndex -gt $outerWorkerReadyIndex -and $outerPriorityWriteIndex -gt $outerPrioritySetIndex) 'outer_startup_order' ('ready='+$outerWorkerReadyIndex+' high='+$outerPrioritySetIndex+' write='+$outerPriorityWriteIndex)
Assert-True ($outerText -match 'observer priority set/readback failed' -and $outerText -match 'observerAlive') 'outer_priority_diagnostics' ''
Assert-True ($innerText -match "'-IntervalMs'" -and $innerText -match "'-QueryTimeoutMs'") 'inner_forwards_query_interval' ''
Assert-True ($sessionText -match "'-IntervalMs'" -and $sessionText -match "'-QueryTimeoutMs'") 'session_forwards_query_interval' ''
Assert-True ($innerText -match 'workerPriorityReadback' -and $innerText -match 'already High') 'inner_priority_readback_gate' ''
Assert-True ($outerText -match 'observerPriorityBefore' -and $outerText -match 'workerPriorityReadback' -and $outerText -match 'inherited High') 'outer_priority_readback_gate' ''
Assert-True ($innerText -match 'priority-readback\.json' -and $innerText -match 'worker identity changed before observer raise' -and $innerText -match 'session identity' -and $innerText -match 'statusStaleMs') 'inner_priority_evidence_and_stale' ''
Assert-True ($outerText -match 'priority-readback\.json' -and $outerText -match 'identity changed across observer raise' -and $outerText -match 'empty core/runtime group' -and $outerText -match 'eventQueryGapWarnEffectiveMs') 'outer_priority_evidence_and_gap' ''
Assert-True ($sessionText -match 'sessionIdentity') 'session_identity_recorded' ''
Assert-True ($innerText -match 'ConvertTo-Sec215UtcTicks' -and $outerText -match 'ConvertTo-Sec215UtcTicks' -and -not ($innerText -match '\[string\]\$workerIdentityReadback\.processStartTimeUtc') -and -not ($outerText -match '\[string\]\$workerIdentityNow\.processStartTimeUtc')) 'identity_utc_ticks_compare' ''
Assert-True ($innerText -match 'endCutWorkerSeq' -and $innerText -match 'finalWorkerSeq' -and $innerText -match 'finalStatus') 'end_sequence_fields' ''
$orderBase=Join-Path $EvidenceDir 'startup-order'
New-Item -ItemType Directory -Path $orderBase -Force|Out-Null
$orderStart=(Get-Date).AddMinutes(-1).ToString('o')
$orderStop=(Get-Date).AddMinutes(10).ToString('o')
$orderEnd=(Get-Date).AddMinutes(20).ToString('o')
$badBudgetLog=Join-Path $orderBase 'bad-budget.log'
& $pwsh -NoProfile -File $innerPath -RoundName 'R' -Exe 'x' -ExpectedSha ('A'*64) -Head 'x' -Launcher 'x' -BasePath $orderBase -CapRoot $orderBase -WindowStart $orderStart -BusinessStop $orderStop -HardEnd $orderEnd -PriorityReadyWaitMs 100 *> $badBudgetLog
$badBudgetText=Get-Content -LiteralPath $badBudgetLog -Raw -Encoding UTF8
Assert-True ($LASTEXITCODE -ne 0 -and $badBudgetText -match 'invalid priority ready wait') 'inner_rejects_bad_priority_wait' ('rc='+$LASTEXITCODE)

# 6. Handshake rerun gate self-test: synthetic evidence must pass, out-of-order must fail.
#    A real no-input 04 round still has to produce these files and pass this gate.
$handshakeGate=Join-Path $PSScriptRoot 'Test-Sec215HandshakeGate.ps1'
$gateGood=Join-Path $EvidenceDir 'handshake-gate-good'
$gateBad=Join-Path $EvidenceDir 'handshake-gate-bad'
New-Item -ItemType Directory -Force -Path $gateGood|Out-Null
New-Item -ItemType Directory -Force -Path $gateBad|Out-Null
$t1=(Get-Date).AddSeconds(-10).ToString('o');$t2=(Get-Date).AddSeconds(-8).ToString('o');$t3=(Get-Date).AddSeconds(-6).ToString('o');$t4=(Get-Date).AddSeconds(-4).ToString('o')
@{at=$t2;waitMs=20000;workerReadyAt=$t1;path='priority.json'}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'priority-wait-start.json') -Encoding utf8
@{at=$t3;observerPid=123;priority='High';waitMs=20000;workerReadyAt=$t1}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'priority-ready-seen.json') -Encoding utf8
@{at=$t4;prioritySetBeforeQt=$true;priorityReadySeenAt=$t3;wrapperPid=456;wrapperHandleValid=$true;workerPriorityReadback='Normal';workerSessionPriorityReadback='Normal';eventQueryIntervalMs=5000;statusStaleMs=45000;firstQuerySeq=1;manifestCoreCount=95;manifestRuntimeCount=6}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'start.json') -Encoding utf8
@{at=$t2;workerPriority='Normal';sessionPriority='Normal';workerPid=111;sessionPid=112}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'priority-readback.json') -Encoding utf8
@{at=$t4;querySeq=3;periodicQueryCount=1;lastQueryState='final';valid=$true}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'event-query-status.json') -Encoding utf8
@{at=$t4;acceptanceValid=$true;exitCaptureValid=$true;queryChildResidual=$false;endCutWorkerSeq=2;finalWorkerSeq=3;lastWorkerSeq=2}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'end.json') -Encoding utf8
@{at=$t3;lastWorkerSeq=2}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $gateGood 'END_CUT.json') -Encoding utf8
$outerGood=Join-Path $gateGood 'outer-gate.json'
@{observerPid=123;observerIdentity=@{pid=123;processStartTimeUtc=$t1;executablePath='C:\pwsh.exe'};observerPrioritySet=$true;observerPriorityReadback='High';observerPriorityBefore='Normal';workerPriorityReadback='Normal';workerSessionPriorityReadback='Normal';workerReadyAt=$t1;priorityReadyAt=$t3}|ConvertTo-Json|Set-Content -LiteralPath $outerGood -Encoding utf8
& $pwsh -NoProfile -File $handshakeGate -RoundPath $gateGood -OuterGatePath $outerGood -OutPath (Join-Path $gateGood 'gate-result.json') *> (Join-Path $gateGood 'gate.log')
Assert-True ($LASTEXITCODE -eq 0) 'handshake_gate_good' ('rc='+$LASTEXITCODE)
Copy-Item -LiteralPath (Join-Path $gateGood 'priority-wait-start.json') -Destination (Join-Path $gateBad 'priority-wait-start.json')
Copy-Item -LiteralPath (Join-Path $gateGood 'priority-ready-seen.json') -Destination (Join-Path $gateBad 'priority-ready-seen.json')
Copy-Item -LiteralPath (Join-Path $gateGood 'start.json') -Destination (Join-Path $gateBad 'start.json')
Copy-Item -LiteralPath (Join-Path $gateGood 'end.json') -Destination (Join-Path $gateBad 'end.json')
Copy-Item -LiteralPath (Join-Path $gateGood 'END_CUT.json') -Destination (Join-Path $gateBad 'END_CUT.json')
Copy-Item -LiteralPath (Join-Path $gateGood 'priority-readback.json') -Destination (Join-Path $gateBad 'priority-readback.json')
Copy-Item -LiteralPath (Join-Path $gateGood 'event-query-status.json') -Destination (Join-Path $gateBad 'event-query-status.json')
$outerBad=Join-Path $gateBad 'outer-gate.json'
@{observerPid=123;observerIdentity=@{pid=123;processStartTimeUtc=$t1;executablePath='C:\pwsh.exe'};observerPrioritySet=$true;observerPriorityReadback='High';workerReadyAt=$t1;priorityReadyAt=((Get-Date).AddSeconds(-20).ToString('o'))}|ConvertTo-Json|Set-Content -LiteralPath $outerBad -Encoding utf8
& $pwsh -NoProfile -File $handshakeGate -RoundPath $gateBad -OuterGatePath $outerBad -OutPath (Join-Path $gateBad 'gate-result.json') *> (Join-Path $gateBad 'gate.log')
Assert-True ($LASTEXITCODE -ne 0) 'handshake_gate_bad_rejected' ('rc='+$LASTEXITCODE)

# 7. Runtime manifest covers all core files and all runtime scripts.
$manifest=Read-Json (Join-Path $coreRoot 'MANIFEST_RUNTIME.json')
$coreCount=if($manifest){@($manifest.core).Count}else{0}
$runtimeCount=if($manifest){@($manifest.runtime).Count}else{0}
$testCount=if($manifest){@($manifest.runtimeTests).Count}else{0}
$manifestOk=($coreCount -eq 97 -and $runtimeCount -eq 6 -and $testCount -eq 3)
$manifestEntries=@()
foreach($entry in @($manifest.core)+@($manifest.runtime)+@($manifest.runtimeTests)){
    if($null -eq $entry){continue}
    $manifestEntries+=[string]$entry.path
    $p=Join-Path $coreRoot $entry.path
    if(-not(Test-Path -LiteralPath $p -PathType Leaf)){$manifestOk=$false;break}
    if((Get-Item -LiteralPath $p).Length -ne [int64]$entry.bytes){$manifestOk=$false;break}
    if((Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ne $entry.sha256){$manifestOk=$false;break}
}
foreach($must in @('Invoke-Sec215Action.ps1','Sec215.Actions.Common.ps1','Sec215.Session.Common.ps1','Invoke-Sec215BusinessRound.ps1','runtime/inner-observer.ps1','runtime/outer-host.ps1','tests/Test-Sec215NoInputChain.ps1','tests/Test-Sec215HandshakeGate.ps1','tests/Stub-QtWindow.ps1','tests/Sec215.ProcessOwnership.ps1','tests/Test-Sec215ProcessOwnership.ps1')){
    if($manifestEntries -notcontains $must){$manifestOk=$false}
}
Assert-True $manifestOk 'runtime_manifest_verified' ('core='+$coreCount+' runtime='+$runtimeCount+' runtimeTests='+$testCount)

$passed=0;foreach($r in $results){if($r.pass){$passed++}}
$summary=[ordered]@{at=(Get-Date).ToString('o');evidenceDir=(Resolve-Path -LiteralPath $EvidenceDir).Path;total=$results.Count;passed=$passed;failed=$failures.Count;results=@($results.ToArray());failures=@($failures.ToArray())}
$summary|ConvertTo-Json -Depth 10|Set-Content -LiteralPath (Join-Path $EvidenceDir 'TEST_RESULT.json') -Encoding utf8
if($failures.Count){exit 1}
exit 0
