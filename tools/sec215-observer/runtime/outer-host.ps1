param(
    [Parameter(Mandatory=$true)][string]$ObserverScript,
    [Parameter(Mandatory=$true)][string]$ObserverScriptSha,
    [Parameter(Mandatory=$true)][string]$RoundName,
    [Parameter(Mandatory=$true)][string]$Exe,
    [Parameter(Mandatory=$true)][string]$ExpectedSha,
    [Parameter(Mandatory=$true)][string]$Head,
    [Parameter(Mandatory=$true)][string]$Launcher,
    [Parameter(Mandatory=$true)][string]$BasePath,
    [Parameter(Mandatory=$true)][string]$CapRoot,
    [Parameter(Mandatory=$true)][datetimeoffset]$WindowStart,
    [Parameter(Mandatory=$true)][datetimeoffset]$BusinessStop,
    [Parameter(Mandatory=$true)][datetimeoffset]$HardEnd,
    [string]$Phase='P1',
    [string]$DataLabel='04',
    [string]$EntryLabel='normal foreground;realGUIload and SkyOS input;no driver/autoload',
    [string]$StopFileName='STOP_NEW_BUSINESS.json',
    [string]$I47PerfWaitArgsJson='[]',
    [string]$StopMarkerNamesJson='',
    [string]$ExtraStopMarkersJson='',
    [string]$SeedLayoutPath='',
    [string]$SeedLayoutSha='',
    [int]$GatePollMs=500,
    [int]$ObserverSampleGapStopMs=6000,
    [int]$StopGraceMs=10000,
    [int]$ObserverStartGraceMs=45000,
    [int]$EventQueryIntervalMs=30000,
    [int]$QueryTimeoutMs=20000,
    [int]$WorkerReadyGraceMs=30000,
    [int]$FinalQueryWaitMs=30000,
    [int]$WorkerStopGraceMs=5000,
    [string]$ActionGateMode='degraded',
    [string]$EventQueryGapWarnMs=45000,
    [string]$EventQueryGapRecordMs='120000',
    [string]$RuntimeManifestPath='',
    [string]$PwshPath=(Get-Command pwsh -ErrorAction Stop).Source
)
$ErrorActionPreference='Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'Sec215.Common.ps1')
if($RoundName -notmatch '^[A-Za-z0-9_-]+$'){throw 'invalid round name'}
if([string]::IsNullOrWhiteSpace($BasePath) -or -not [IO.Path]::IsPathRooted($BasePath)){throw 'invalid base path'}
if([string]::IsNullOrWhiteSpace($CapRoot) -or -not [IO.Path]::IsPathRooted($CapRoot)){throw 'invalid capRoot'}
$base=[IO.Path]::GetFullPath($BasePath).Replace('\','/')
$capRoot=[IO.Path]::GetFullPath($CapRoot).Replace('\','/')
$roundPath=Join-Path $base $RoundName
if(-not(Test-Path -LiteralPath $base -PathType Container)){throw 'base directory missing'}
if(Test-Path -LiteralPath $roundPath){throw 'fresh directory required'}
if($WindowStart -ge $BusinessStop -or $BusinessStop -ge $HardEnd){throw 'invalid window order'}
if([datetimeoffset]::Now -lt $WindowStart -or [datetimeoffset]::Now -ge $BusinessStop){throw 'outside new-business window'}
if($GatePollMs -lt 100 -or $GatePollMs -gt 1000){throw 'invalid gate poll'}
if($ObserverSampleGapStopMs -lt 1000 -or $ObserverSampleGapStopMs -gt 10000){throw 'invalid observer gap threshold'}
if($StopGraceMs -lt 1000 -or $StopGraceMs -gt 60000){throw 'invalid stop grace'}
if($ObserverStartGraceMs -lt 5000 -or $ObserverStartGraceMs -gt 180000){throw 'invalid observer start grace'}
if($EventQueryIntervalMs -lt 5000 -or $EventQueryIntervalMs -gt 300000){throw 'invalid event query interval'}
if($QueryTimeoutMs -lt 2000 -or $QueryTimeoutMs -gt 60000){throw 'invalid query timeout'}
if($WorkerReadyGraceMs -lt 5000 -or $WorkerReadyGraceMs -gt 120000){throw 'invalid worker ready grace'}
if($FinalQueryWaitMs -lt 5000 -or $FinalQueryWaitMs -gt 120000){throw 'invalid final query wait'}
if($WorkerStopGraceMs -lt 1000 -or $WorkerStopGraceMs -gt 60000){throw 'invalid worker stop grace'}
if($ActionGateMode -ne 'degraded'){throw 'obsolete or unsupported ActionGateMode'}
if($Phase -eq 'P4'){throw 'P4 is outside SEC167 fallback scope'}
if([string]::IsNullOrWhiteSpace($StopFileName) -or [IO.Path]::GetFileName($StopFileName) -ne $StopFileName -or $StopFileName -in @('.','..')){throw 'invalid stop file name'}
if(-not(Test-Path -LiteralPath $ObserverScript -PathType Leaf)){throw 'observer script missing'}
if((Get-FileHash -LiteralPath $ObserverScript).Hash -ne $ObserverScriptSha){throw 'observer script SHA mismatch'}
if([string]::IsNullOrWhiteSpace($RuntimeManifestPath)){$RuntimeManifestPath=Join-Path (Split-Path -Parent $PSScriptRoot) 'MANIFEST_RUNTIME.json'}
if(-not(Test-Path -LiteralPath $RuntimeManifestPath -PathType Leaf)){throw 'runtime manifest missing'}
$runtimeManifest=Read-Sec215Json -Path $RuntimeManifestPath
if($null -eq $runtimeManifest){throw 'runtime manifest unreadable'}
if(@($runtimeManifest.core).Count -eq 0 -or @($runtimeManifest.runtime).Count -eq 0){throw 'runtime manifest empty core/runtime group'}
$manifestCoreCount=@($runtimeManifest.core).Count;$manifestRuntimeCount=@($runtimeManifest.runtime).Count
$manifestRoot=Split-Path -Parent $PSScriptRoot
foreach($group in @('core','runtime')){
    foreach($entry in @($runtimeManifest.$group)){
        if($null -eq $entry -or [string]::IsNullOrWhiteSpace([string]$entry.path)){throw ('runtime manifest '+$group+' entry invalid')}
        $manifestEntryPath=Join-Path $manifestRoot ([string]$entry.path)
        if(-not(Test-Path -LiteralPath $manifestEntryPath -PathType Leaf)){throw ('runtime manifest file missing: '+$manifestEntryPath)}
        if((Get-Item -LiteralPath $manifestEntryPath).Length -ne [int64]$entry.bytes){throw ('runtime manifest bytes mismatch: '+$manifestEntryPath)}
        if((Get-FileHash -LiteralPath $manifestEntryPath -Algorithm SHA256).Hash -ne [string]$entry.sha256){throw ('runtime manifest SHA mismatch: '+$manifestEntryPath)}
    }
}
$consumerSetSha=(Get-FileHash -LiteralPath $RuntimeManifestPath -Algorithm SHA256).Hash
$effectiveEventQueryGapWarnMs=[int][Math]::Max([double]$EventQueryGapWarnMs,(($EventQueryIntervalMs*1.5)+5000))
function Parse-JsonStrings($text,$label){
    if([string]::IsNullOrWhiteSpace($text)){return @()}
    try{$value=@($text|ConvertFrom-Json -ErrorAction Stop)}catch{throw ('invalid '+$label)}
    @($value|ForEach-Object{if($_ -isnot [string]){throw ('invalid '+$label+' element')};$_})
}
$stopNames=if([string]::IsNullOrWhiteSpace($StopMarkerNamesJson)){@('STOP_NEW_BUSINESS.json','STOP_0840.json','COORDINATOR_HOLD.json')}else{@(Parse-JsonStrings $StopMarkerNamesJson 'StopMarkerNamesJson')}
$extraStops=@(Parse-JsonStrings $ExtraStopMarkersJson 'ExtraStopMarkersJson')
if($stopNames.Count -eq 0 -and $extraStops.Count -eq 0){throw 'no stop markers configured'}
$stopMarkers=@($stopNames|ForEach-Object{if([string]::IsNullOrWhiteSpace($_) -or [IO.Path]::GetFileName($_) -ne $_ -or $_ -in @('.','..')){throw 'invalid stop marker name'};Join-Path $base $_})
$stopMarkers+=@($extraStops|ForEach-Object{if([string]::IsNullOrWhiteSpace($_) -or -not [IO.Path]::IsPathRooted($_)){throw 'invalid extra stop marker'};[IO.Path]::GetFullPath($_)})
$stopFileMarker=Join-Path $base $StopFileName
if($stopMarkers -notcontains $stopFileMarker){$stopMarkers+=$stopFileMarker}
foreach($marker in $stopMarkers){if(Test-Path -LiteralPath $marker){throw ('stop marker '+$marker)}}
$gateDir=Join-Path $base ('OUTER_GATE_'+$RoundName)
if(Test-Path -LiteralPath $gateDir){throw 'outer gate directory already exists'}
New-Item -ItemType Directory -Path $gateDir -ErrorAction Stop|Out-Null
$gatePrefix=Join-Path $base ('OUTER_GATE_'+$RoundName+'_141_20261114')
function Save-Outer($suffix,$value){$value|ConvertTo-Json -Depth 20|Set-Content -LiteralPath ($gatePrefix+'.'+$suffix+'.json') -Encoding utf8}
function Get-Rows{@(Get-CimInstance Win32_Process|Select-Object ProcessId,ParentProcessId,Name,CreationDate,CommandLine,WorkingSetSize,PrivatePageCount)}
function Builds($rows){@($rows|Where-Object{$_.Name -in @('cmake.exe','msbuild.exe','cl.exe','nvcc.exe','link.exe','ninja.exe','ctest.exe','vcbuild.exe')})}
function Get-OwnedIds($rootPid,$rows){$ids=@([int]$rootPid);do{$added=$false;foreach($p in $rows){if(($ids -contains [int]$p.ParentProcessId) -and -not($ids -contains [int]$p.ProcessId)){$ids+=[int]$p.ProcessId;$added=$true}}}while($added);@($ids)}
function Write-OuterStop($reason,$details){
    $at=(Get-Date).ToString('o')
    $path=Join-Path $base ('OUTER_GATE_STOP_'+$at.Replace(':','').Replace('.','')+'.json')
    @{at=$at;reason=$reason;round=$RoundName;details=$details;observerPid=$observer.Id;observerHandleValid=$observerHandleValid;strictZeroBuild=$true;capRoot=$capRoot;capRootPolicy='identity only; strict zero-build';policy='any build process => STOP; never kill non-owned'}|ConvertTo-Json -Depth 16|Set-Content -LiteralPath $path -Encoding utf8
    $stopSignal=Join-Path $base $StopFileName
    if(Test-Path -LiteralPath $stopSignal){
        $observed=Join-Path $base ('OUTER_OBSERVED_STOP_'+$at.Replace(':','').Replace('.','')+'.json')
        @{at=$at;reason=$reason;outerStop=$path;observedExistingStop=$stopSignal;cooperativeStop=$true}|ConvertTo-Json -Depth 12|Set-Content -LiteralPath $observed -Encoding utf8
    }else{
        @{at=$at;reason=$reason;outerStop=$path;strictZeroBuild=$true;cooperativeStop=$true}|ConvertTo-Json -Depth 12|Set-Content -LiteralPath $stopSignal -Encoding utf8
    }
    return $path
}
function Stop-OwnedTree($reason){
    $rows=@(Get-Rows)
    $ids=@(Get-OwnedIds $observer.Id $rows)
    $qt=@($rows|Where-Object{($_.Name -eq 'QtFeatureManual.exe') -and (($ids -contains [int]$_.ProcessId) -or ($_.CommandLine -and $_.CommandLine.Replace('\','/').Contains($roundPath)))})
    $otherQt=@($rows|Where-Object{($_.Name -eq 'QtFeatureManual.exe') -and -not($ids -contains [int]$_.ProcessId) -and -not($_.CommandLine -and $_.CommandLine.Replace('\','/').Contains($roundPath))})
    $stopped=@()
    foreach($q in $qt){
        try{
            $h=Get-Process -Id $q.ProcessId -ErrorAction Stop
            $closed=$h.CloseMainWindow()
            $exited=$h.WaitForExit($StopGraceMs)
            $stopped+=@{pid=$q.ProcessId;closed=[bool]$closed;exited=[bool]$exited;stillAlive=(-not $exited);exit=if($h.HasExited){$h.ExitCode}else{$null};forced=$false;note='normal close only; no forced kill'}
        }catch{$stopped+=@{pid=$q.ProcessId;error=$_.Exception.Message}}
    }
    $observerStillAlive=$false
    try{if(-not $observer.HasExited){[void]$observer.WaitForExit($StopGraceMs);$observerStillAlive=(-not $observer.HasExited)}}catch{$observerStillAlive=$true}
    Save-Outer ('STOP_'+$reason.Replace(' ','_')) @{at=(Get-Date).ToString('o');reason=$reason;observerPid=$observer.Id;ownedIds=$ids;stoppedQt=$stopped;otherQtNotStopped=$otherQt;observerStillAlive=$observerStillAlive;forcedStop=$false;note='cooperative STOP; no forced kill; unclosed remains for L3'}
}
function Write-WorkerStop($reason){
    if(-not(Test-Path -LiteralPath $roundPath -PathType Container)){return $null}
    $stopPath=Join-Path $roundPath 'event-worker-stop.json'
    if(Test-Path -LiteralPath $stopPath){return $stopPath}
    try{Write-Sec215AtomicJson -Path $stopPath -Value ([ordered]@{schemaVersion=1;at=Get-Sec215UtcNow;reason=$reason;source='outer'})}catch{}
    return $stopPath
}
$preRows=@(Get-Rows);$preBuild=@(Builds $preRows);$preQt=@($preRows|Where-Object Name -eq 'QtFeatureManual.exe')
if($preBuild.Count -or $preQt.Count){
    $at=(Get-Date).ToString('o');$path=Join-Path $base ('OUTER_PREFLIGHT_STOP_'+$at.Replace(':','').Replace('.','')+'.json')
    @{at=$at;reason='strict zero-build preflight violation';build=$preBuild;qt=$preQt;strictZeroBuild=$true;capRoot=$capRoot}|ConvertTo-Json -Depth 16|Set-Content -LiteralPath $path -Encoding utf8
    throw ('outer preflight failed: '+$path)
}
$stdoutPath=Join-Path $gateDir 'outer-observer.stdout.log'
$stderrPath=Join-Path $gateDir 'outer-observer.stderr.log'
function ConvertTo-ProcessArgument([string]$value){
    if($value -notmatch '[\s"]'){return $value}
    $escaped=[regex]::Replace($value,'(\\*)"','$1$1\"')
    $escaped=[regex]::Replace($escaped,'(\\+)$','$1$1')
    return '"'+$escaped+'"'
}
$priorityReadyPath=Join-Path $base ('OUTER_OBSERVER_PRIORITY_READY_'+$RoundName+'.json')
if(Test-Path -LiteralPath $priorityReadyPath){Remove-Item -LiteralPath $priorityReadyPath -Force -ErrorAction Stop}
$observerArgs=@('-NoProfile','-File',$ObserverScript,'-RoundName',$RoundName,'-Exe',$Exe,'-ExpectedSha',$ExpectedSha,'-Head',$Head,'-Launcher',$Launcher,'-BasePath',$base,'-CapRoot',$capRoot,'-WindowStart',$WindowStart.ToString('o'),'-BusinessStop',$BusinessStop.ToString('o'),'-HardEnd',$HardEnd.ToString('o'),'-Phase',$Phase,'-DataLabel',$DataLabel,'-EntryLabel',$EntryLabel,'-StopFileName',$StopFileName,'-I47PerfWaitArgsJson',$I47PerfWaitArgsJson,'-SampleGapStopMs',$ObserverSampleGapStopMs,'-PriorityReadyPath',$priorityReadyPath,'-ActionGateMode',$ActionGateMode,'-WorkerReadyGraceMs',[string]$WorkerReadyGraceMs,'-FinalQueryWaitMs',[string]$FinalQueryWaitMs,'-WorkerStopGraceMs',[string]$WorkerStopGraceMs,'-EventQueryIntervalMs',[string]$EventQueryIntervalMs,'-QueryTimeoutMs',[string]$QueryTimeoutMs,'-RuntimeManifestPath',$RuntimeManifestPath)
if(-not [string]::IsNullOrWhiteSpace($StopMarkerNamesJson)){$observerArgs+=@('-StopMarkerNamesJson',$StopMarkerNamesJson)}
if(-not [string]::IsNullOrWhiteSpace($ExtraStopMarkersJson)){$observerArgs+=@('-ExtraStopMarkersJson',$ExtraStopMarkersJson)}
if(-not [string]::IsNullOrWhiteSpace($SeedLayoutPath)){$observerArgs+=@('-SeedLayoutPath',$SeedLayoutPath)}
if(-not [string]::IsNullOrWhiteSpace($SeedLayoutSha)){$observerArgs+=@('-SeedLayoutSha',$SeedLayoutSha)}
$argumentString=@($observerArgs|ForEach-Object{ConvertTo-ProcessArgument $_}) -join ' '
$observer=$null;$observerHandleValid=$false
try{
    $observer=Start-Process -FilePath $PwshPath -ArgumentList $argumentString -WorkingDirectory $gateDir -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath -PassThru -WindowStyle Hidden
    if(-not $observer){throw 'observer start failed'}
    [void]$observer.Handle
    $observerHandleValid=$true
}catch{$observerHandleValid=$false;try{if($observer -and -not $observer.HasExited){$observer.Kill()}}catch{};$at=(Get-Date).ToString('o');$path=Join-Path $base ('OUTER_START_FAILED_'+$at.Replace(':','').Replace('.','')+'.json');@{at=$at;error=$_.Exception.Message;strictZeroBuild=$true}|ConvertTo-Json -Depth 12|Set-Content -LiteralPath $path -Encoding utf8;throw}
$observerStart=Get-Date
# Persist the observer launch identity immediately so the failure path does not depend on
# the later START/priority-ready records. The handle stays held by this outer process.
$observerLaunchIdentity=$null
try{
    $observer.Refresh()
    $observerLaunchIdentity=[ordered]@{pid=$observer.Id;processStartTimeUtc=$observer.StartTime.ToUniversalTime().ToString('o');executablePath=[string]$observer.Path}
}catch{}
Save-Outer 'OBSERVER_LAUNCH' @{at=$observerStart.ToString('o');round=$RoundName;observerPid=$observer.Id;outerWrapperPid=$PID;observerScriptSha=$ObserverScriptSha;observerHandleValid=$observerHandleValid;observerIdentity=$observerLaunchIdentity;observerScript=$ObserverScript}
# Worker-ready barrier: worker ready must precede observer High readback and Qt start.
$readyPath=Join-Path $roundPath 'event-worker-ready.json'
$readyDeadline=$observerStart.AddMilliseconds($ObserverStartGraceMs)
while(-not(Test-Path -LiteralPath $readyPath)){
    if($observer.HasExited){$path=Write-OuterStop 'observer exited before worker ready' @{exit=$observer.ExitCode};Stop-OwnedTree 'observer_exit_before_ready';throw ('observer exited before worker ready: '+$path)}
    $firstStopNow=Join-Path $roundPath 'FIRST_STOP.json'
    if(Test-Path -LiteralPath $firstStopNow){$path=Write-OuterStop 'observer first-stop before worker ready' @{firstStop=$firstStopNow;sha=(Get-FileHash -LiteralPath $firstStopNow).Hash};Stop-OwnedTree 'first_stop_before_ready';throw ('observer first stop before worker ready: '+$path)}
    if((Get-Date) -gt $readyDeadline){$path=Write-OuterStop 'worker ready timeout' @{readyPath=$readyPath;graceMs=$ObserverStartGraceMs};Write-WorkerStop 'outer worker ready timeout'|Out-Null;Stop-OwnedTree 'worker_ready_timeout';throw ('worker ready timeout: '+$path)}
    Start-Sleep -Milliseconds 100
}
$observerPrioritySet=$false;$observerPriorityReadback=$null;$observerPriorityBefore=$null
$workerPriorityReadback=$null;$workerSessionPriorityReadback=$null
try{$observer.Refresh();$observerPriorityBefore=$observer.PriorityClass.ToString()}catch{}
$sessionStartPath=Join-Path $roundPath 'event-session-start.json'
$sessionIdentityDeadline=(Get-Date).AddMilliseconds(5000)
while(-not(Test-Path -LiteralPath $sessionStartPath) -and (Get-Date) -lt $sessionIdentityDeadline){Start-Sleep -Milliseconds 50}
$priorityReadbackPath=Join-Path $roundPath 'priority-readback.json'
$priorityEvidenceDeadline=(Get-Date).AddMilliseconds(10000)
while(-not(Test-Path -LiteralPath $priorityReadbackPath) -and (Get-Date) -lt $priorityEvidenceDeadline){Start-Sleep -Milliseconds 50}
$outerPriorityReadback=$null
try{$outerPriorityReadback=Read-Sec215Json -Path $priorityReadbackPath}catch{}
try{
    if($null -eq $outerPriorityReadback){throw 'observer priority readback evidence missing before raise'}
    $observer.PriorityClass=[Diagnostics.ProcessPriorityClass]::High
    $observer.Refresh()
    $observerPriorityReadback=$observer.PriorityClass.ToString()
    if($observerPriorityReadback -ne 'High'){throw ('observer priority readback '+$observerPriorityReadback)}
    $observerPrioritySet=$true
    $workerSessionStart=Read-Sec215Json -Path $sessionStartPath
    if($null -eq $workerSessionStart){throw 'worker session identity missing before priority readback'}
    if($workerSessionStart.workerPid){try{$workerPriorityReadback=(Get-Process -Id ([int]$workerSessionStart.workerPid) -ErrorAction Stop).PriorityClass.ToString()}catch{}}
    if($workerSessionStart.sessionPid){try{$workerSessionPriorityReadback=(Get-Process -Id ([int]$workerSessionStart.sessionPid) -ErrorAction Stop).PriorityClass.ToString()}catch{}}
    if($null -eq $workerPriorityReadback -or $null -eq $workerSessionPriorityReadback){throw ('worker/session priority readback unavailable: worker=' + $workerPriorityReadback + ' session=' + $workerSessionPriorityReadback)}
    if($workerPriorityReadback -eq 'High' -or $workerSessionPriorityReadback -eq 'High'){throw ('worker/session inherited High: worker=' + $workerPriorityReadback + ' session=' + $workerSessionPriorityReadback)}
    $workerIdentityNow=$null;$sessionIdentityNow=$null
    if([int]$workerSessionStart.workerPid -gt 0){try{$workerIdentityNow=Get-Sec215ProcessIdentity -ProcessId ([int]$workerSessionStart.workerPid)}catch{}}
    if([int]$workerSessionStart.sessionPid -gt 0){try{$sessionIdentityNow=Get-Sec215ProcessIdentity -ProcessId ([int]$workerSessionStart.sessionPid)}catch{}}
    $preWorkerIdentity=$outerPriorityReadback.workerIdentityReadback
    $preSessionIdentity=$outerPriorityReadback.sessionIdentityReadback
    if($null -eq $workerIdentityNow -or $null -eq $sessionIdentityNow -or $null -eq $preWorkerIdentity -or $null -eq $preSessionIdentity){throw 'worker/session identity readback unavailable after observer raise'}
    $preWorkerTicks=ConvertTo-Sec215UtcTicks $preWorkerIdentity.processStartTimeUtc;$nowWorkerTicks=ConvertTo-Sec215UtcTicks $workerIdentityNow.processStartTimeUtc
    $preSessionTicks=ConvertTo-Sec215UtcTicks $preSessionIdentity.processStartTimeUtc;$nowSessionTicks=ConvertTo-Sec215UtcTicks $sessionIdentityNow.processStartTimeUtc
    if([int]$workerIdentityNow.pid -ne [int]$preWorkerIdentity.pid -or $null -eq $preWorkerTicks -or $null -eq $nowWorkerTicks -or $preWorkerTicks -ne $nowWorkerTicks -or [string]::IsNullOrWhiteSpace([string]$preWorkerIdentity.executablePath) -or [string]$workerIdentityNow.executablePath -ne [string]$preWorkerIdentity.executablePath){throw 'worker identity changed across observer raise'}
    if([int]$sessionIdentityNow.pid -ne [int]$preSessionIdentity.pid -or $null -eq $preSessionTicks -or $null -eq $nowSessionTicks -or $preSessionTicks -ne $nowSessionTicks -or [string]::IsNullOrWhiteSpace([string]$preSessionIdentity.executablePath) -or [string]$sessionIdentityNow.executablePath -ne [string]$preSessionIdentity.executablePath){throw 'worker session identity changed across observer raise'}
}catch{
    $observerAlive=$null
    try{$observerAlive=if($observer){-not $observer.HasExited}else{$null}}catch{$observerAlive=$null}
    $priorityFailureDetails=@{
        error=$_.Exception.Message
        observerPid=if($observer){$observer.Id}else{$null}
        observerAlive=$observerAlive
        priorityAttempt='High'
        priorityReadback=$observerPriorityReadback
        observerPriorityBefore=$observerPriorityBefore
        workerPriorityReadback=$workerPriorityReadback
        workerSessionPriorityReadback=$workerSessionPriorityReadback
        priorityReadbackPath=$priorityReadbackPath
        priorityReadbackAt=if($outerPriorityReadback){[string]$outerPriorityReadback.at}else{$null}
        manifestCoreCount=$manifestCoreCount
        manifestRuntimeCount=$manifestRuntimeCount
        workerReadyPath=$readyPath
        workerReadyAt=if(Test-Path -LiteralPath $readyPath){(Get-Item -LiteralPath $readyPath).LastWriteTimeUtc.ToString('o')}else{$null}
        priorityReadyPath=$priorityReadyPath
        stage='worker-ready-before-qt'
    }
    $path=Write-OuterStop 'observer priority set/readback failed' $priorityFailureDetails
    Write-WorkerStop 'outer priority failure'|Out-Null
    Stop-OwnedTree 'observer_priority_failed'
    throw ('observer priority failure: '+$path)
}
$observerPriorityReadyAt=(Get-Date).ToString('o')
$observerPriorityReady=@{at=$observerPriorityReadyAt;round=$RoundName;observerPid=$observer.Id;observerIdentity=$observerLaunchIdentity;priority=$observerPriorityReadback;observerPriorityBefore=$observerPriorityBefore;workerPriorityReadback=$workerPriorityReadback;workerSessionPriorityReadback=$workerSessionPriorityReadback;workerIdentityTicks=$preWorkerTicks;workerIdentityNowTicks=$nowWorkerTicks;sessionIdentityTicks=$preSessionTicks;sessionIdentityNowTicks=$nowSessionTicks;priorityReadbackPath=$priorityReadbackPath;priorityReadbackAt=if($outerPriorityReadback){[string]$outerPriorityReadback.at}else{$null};manifestCoreCount=$manifestCoreCount;manifestRuntimeCount=$manifestRuntimeCount;outerWrapperPid=$PID;observerScriptSha=$ObserverScriptSha;outerScriptSha=(Get-FileHash -LiteralPath $PSCommandPath).Hash;prioritySetBeforeQt=$true;workerReadyPath=$readyPath;workerReadyAt=(Get-Item -LiteralPath $readyPath).LastWriteTimeUtc.ToString('o')}
$observerPriorityReady|ConvertTo-Json -Depth 12|Set-Content -LiteralPath $priorityReadyPath -Encoding utf8
Save-Outer 'START' @{at=$observerStart.ToString('o');outerWrapperPid=$PID;outerWrapperScriptSha=(Get-FileHash -LiteralPath $PSCommandPath).Hash;round=$RoundName;observerPid=$observer.Id;observerIdentity=$observerLaunchIdentity;observerHandleValid=$observerHandleValid;observerScript=$ObserverScript;observerScriptSha=$ObserverScriptSha;exe=$Exe;expectedSha=$ExpectedSha;head=$Head;base=$base;capRoot=$capRoot;policy='identity only; strict zero-build';windowStart=$WindowStart.ToString('o');businessStop=$BusinessStop.ToString('o');hardEnd=$HardEnd.ToString('o');stopFileName=$StopFileName;stopMarkerNamesJson=$StopMarkerNamesJson;extraStopMarkersJson=$ExtraStopMarkersJson;i47PerfWaitArgsJson=$I47PerfWaitArgsJson;gatePollMs=$GatePollMs;observerSampleGapStopMs=$ObserverSampleGapStopMs;stopGraceMs=$StopGraceMs;observerPrioritySet=$observerPrioritySet;observerPriorityReadback=$observerPriorityReadback;observerPriorityBefore=$observerPriorityBefore;workerPriorityReadback=$workerPriorityReadback;workerSessionPriorityReadback=$workerSessionPriorityReadback;workerIdentityTicks=$preWorkerTicks;workerIdentityNowTicks=$nowWorkerTicks;sessionIdentityTicks=$preSessionTicks;sessionIdentityNowTicks=$nowSessionTicks;priorityReadbackPath=$priorityReadbackPath;priorityReadbackAt=if($outerPriorityReadback){[string]$outerPriorityReadback.at}else{$null};manifestCoreCount=$manifestCoreCount;manifestRuntimeCount=$manifestRuntimeCount;eventQueryGapWarnEffectiveMs=$effectiveEventQueryGapWarnMs;priorityReadyPath=$priorityReadyPath;priorityReadyAt=$observerPriorityReadyAt;actionGateMode=$ActionGateMode;eventQueryMode='scheduled-incremental';eventQueryIntervalMs=$EventQueryIntervalMs;queryTimeoutMs=$QueryTimeoutMs;workerReadyGraceMs=$WorkerReadyGraceMs;finalQueryWaitMs=$FinalQueryWaitMs;workerStopGraceMs=$WorkerStopGraceMs;observerStartGraceMs=$ObserverStartGraceMs;eventQueryGapWarnMs=$EventQueryGapWarnMs;eventQueryGapRecordMs=$EventQueryGapRecordMs;runtimeManifestPath=$RuntimeManifestPath;consumerSetSha=$consumerSetSha;workerReadyPath=$readyPath;workerReadyAt=$observerPriorityReady.workerReadyAt}
function Read-LatestResourceSample {
    $path=Join-Path $roundPath 'resource-samples.ndjson'
    if(-not(Test-Path -LiteralPath $path -PathType Leaf)){return @{record=$null;mtimeUtc=$null;path=$path;error='missing'}}
    $fs=$null;$sr=$null
    try{
        $fs=[IO.File]::Open($path,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::ReadWrite)
        $sr=[IO.StreamReader]::new($fs,[Text.UTF8Encoding]::new($false),$false)
        $text=$sr.ReadToEnd()
        $lastNewline=$text.LastIndexOf("`n")
        if($lastNewline -lt 0){return @{record=$null;mtimeUtc=$null;path=$path;error='no-complete-line'}}
        $complete=$text.Substring(0,$lastNewline)
        $last=$null
        foreach($candidate in @($complete -split "`r?`n")){if(-not [string]::IsNullOrWhiteSpace($candidate)){$last=$candidate}}
        if(-not $last){return @{record=$null;mtimeUtc=$null;path=$path;error='empty'}}
        $record=$last|ConvertFrom-Json -ErrorAction Stop
        $mtime=[IO.File]::GetLastWriteTimeUtc($path)
        return @{record=$record;mtimeUtc=$mtime;path=$path;error=$null}
    }catch{return @{record=$null;mtimeUtc=$null;path=$path;error=$_.Exception.Message}}
    finally{if($sr){$sr.Dispose()};if($fs){$fs.Dispose()}}
}
function Read-EventStatus($path){
    if(-not(Test-Path -LiteralPath $path -PathType Leaf)){return @{ok=$false;reason='missing';status=$null}}
    try{$s=Read-Sec215Json -Path $path}catch{return @{ok=$false;reason='unreadable';status=$null}}
    if($null -eq $s){return @{ok=$false;reason='unreadable';status=$null}}
    $ok=($s.valid -eq $true -and $s.application.valid -eq $true -and $s.system.valid -eq $true -and $s.eventPublishValid -ne $false)
    @{ok=$ok;reason=if($ok){$null}else{'invalid'};status=$s}
}
function Test-RealEventNdjson($path){
    if(-not(Test-Path -LiteralPath $path -PathType Leaf)){return $false}
    try{
        $fs=[IO.File]::Open($path,[IO.FileMode]::Open,[IO.FileAccess]::Read,([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        try{$sr=[IO.StreamReader]::new($fs,[Text.UTF8Encoding]::new($false),$false);$text=$sr.ReadToEnd()}finally{if($sr){$sr.Dispose()};$fs.Dispose()}
        foreach($line in @($text -split "`r?`n")){if(-not [string]::IsNullOrWhiteSpace($line)){return $true}}
    }catch{}
    return $false
}
$gateStop=$false;$gateReason=$null;$observerExit=$null;$observerHandleLost=$false;$lastSampleAt=$null;$lastSampleMtimeUtc=$null;$firstStopSeen=$false;$exitState='unresolved'
$eventInfrastructureDegraded=$false;$degradedReasons=New-Object System.Collections.Generic.List[string];$lastWorkerStatusAt=$null;$lastWorkerSeq=$null
function Add-OuterDegraded($reason){if(-not $degradedReasons.Contains($reason)){$degradedReasons.Add($reason)};$eventInfrastructureDegraded=$true}
try{
    while($true){
        $rows=@(Get-Rows);$build=@(Builds $rows)
        if($build.Count){$gateStop=$true;$gateReason='strict zero-build violation';$path=Write-OuterStop $gateReason @{build=$build;policy='any build process => STOP'};Write-WorkerStop 'outer zero-build stop'|Out-Null;Stop-OwnedTree 'strict_zero_build';break}
        $firstStopPath=Join-Path $roundPath 'FIRST_STOP.json'
        if((Test-Path -LiteralPath $firstStopPath) -and -not $firstStopSeen){$firstStopSeen=$true;$gateStop=$true;$gateReason='observer first-stop observed';$path=Write-OuterStop $gateReason @{firstStop=$firstStopPath;sha=(Get-FileHash -LiteralPath $firstStopPath).Hash};Write-WorkerStop 'outer first-stop stop'|Out-Null;Stop-OwnedTree 'observer_first_stop';break}
        $fatalPath=Join-Path $roundPath 'observer-fatal.json'
        if(Test-Path -LiteralPath $fatalPath){$gateStop=$true;$gateReason='observer fatal observed';$path=Write-OuterStop $gateReason @{fatal=$fatalPath;sha=(Get-FileHash -LiteralPath $fatalPath).Hash};Write-WorkerStop 'outer observer fatal stop'|Out-Null;Stop-OwnedTree 'observer_fatal';break}
        $latestSample=Read-LatestResourceSample
        if($latestSample.record){
            $sampleHeaderAt=$null;try{$sampleHeaderAt=[datetimeoffset]$latestSample.record.at}catch{}
            if($null -eq $sampleHeaderAt){$gateStop=$true;$gateReason='observer sample header unreadable';$path=Write-OuterStop $gateReason @{path=$latestSample.path;error=$latestSample.error;thresholdMs=$ObserverSampleGapStopMs};Write-WorkerStop 'outer sample header stop'|Out-Null;Stop-OwnedTree 'observer_sample_header_unreadable';break}
            $lastSampleAt=$sampleHeaderAt;$lastSampleMtimeUtc=$latestSample.mtimeUtc
            $headerAgeMs=([datetimeoffset]::UtcNow-$sampleHeaderAt).TotalMilliseconds
            $mtimeAgeMs=([datetimeoffset]::UtcNow-$latestSample.mtimeUtc).TotalMilliseconds
            if($headerAgeMs -gt $ObserverSampleGapStopMs){$gateStop=$true;$gateReason='observer sample gap';$path=Write-OuterStop $gateReason @{sampleHeaderAt=$sampleHeaderAt.ToString('o');sampleMtimeUtc=$latestSample.mtimeUtc.ToString('o');headerAgeMs=$headerAgeMs;mtimeAgeMs=$mtimeAgeMs;thresholdMs=$ObserverSampleGapStopMs;resourceStreamPath=$latestSample.path};Write-WorkerStop 'outer sample gap stop'|Out-Null;Stop-OwnedTree 'observer_sample_gap';break}
        }
        elseif(((Get-Date)-$observerStart).TotalMilliseconds -gt $ObserverStartGraceMs){$gateStop=$true;$gateReason='observer first-sample timeout';$path=Write-OuterStop $gateReason @{start=$observerStart.ToString('o');graceMs=$ObserverStartGraceMs;resourceStreamPath=(Join-Path $roundPath 'resource-samples.ndjson')};Write-WorkerStop 'outer first-sample timeout'|Out-Null;Stop-OwnedTree 'observer_first_sample_timeout';break}
        $eventStatusPath=Join-Path $roundPath 'event-query-status.json';$eventStatus=Read-EventStatus $eventStatusPath
        if($eventStatus.status){
            $lastWorkerStatusAt=$eventStatus.status.queryCompletedAt;$lastWorkerSeq=$eventStatus.status.querySeq
            if(-not $eventStatus.ok){Add-OuterDegraded ('event status '+$eventStatus.reason)}
            if($eventStatus.status.queryCompletedAt){try{$esAge=([datetimeoffset]::UtcNow-[datetimeoffset]$eventStatus.status.queryCompletedAt).TotalMilliseconds;if($esAge -gt [double]$effectiveEventQueryGapWarnMs){Add-OuterDegraded 'event status stale'}}catch{Add-OuterDegraded 'event status timestamp invalid'}}
            if([int]$eventStatus.status.newEventsTotal -gt 0 -or $eventStatus.status.pendingAttribution -eq $true){$gateStop=$true;$gateReason='new relevant event';$path=Write-OuterStop $gateReason @{status=$eventStatusPath;sha=(Get-FileHash -LiteralPath $eventStatusPath).Hash;newEventsTotal=$eventStatus.status.newEventsTotal;pendingAttribution=$eventStatus.status.pendingAttribution};Write-WorkerStop 'outer real event stop'|Out-Null;Stop-OwnedTree 'new_relevant_event';break}
        }else{if(((Get-Date)-$observerStart).TotalMilliseconds -gt $ObserverStartGraceMs){Add-OuterDegraded ('event status '+$eventStatus.reason)}}
        if(Test-RealEventNdjson (Join-Path $roundPath 'event-events.ndjson')){$gateStop=$true;$gateReason='new relevant event ndjson';$path=Write-OuterStop $gateReason @{eventsPath=(Join-Path $roundPath 'event-events.ndjson')};Write-WorkerStop 'outer real event ndjson stop'|Out-Null;Stop-OwnedTree 'new_relevant_event_ndjson';break}
        $workerExitPath=Join-Path $roundPath 'event-worker-exit.json'
        if(Test-Path -LiteralPath $workerExitPath){$we=Read-Sec215Json -Path $workerExitPath;if($null -ne $we -and [int]$we.exitCode -ne 0){Add-OuterDegraded ('worker exited '+$we.exitCode)}}
        $observerExitedNow=$false
        try{if($observer.HasExited){$observerExit=$observer.ExitCode;$observerExitedNow=$true}}catch{$observerHandleLost=$true;$gateStop=$true;$gateReason='observer handle lost';$path=Write-OuterStop $gateReason @{error=$_.Exception.Message};Write-WorkerStop 'outer observer handle lost'|Out-Null;Stop-OwnedTree 'observer_handle_lost';break}
        if($observerExitedNow){
            if(Test-Path -LiteralPath $firstStopPath){$firstStopSeen=$true;$gateStop=$true;$gateReason='observer first-stop observed at exit';$path=Write-OuterStop $gateReason @{firstStop=$firstStopPath;sha=(Get-FileHash -LiteralPath $firstStopPath).Hash};Stop-OwnedTree 'observer_first_stop_at_exit'}
            elseif(Test-Path -LiteralPath $fatalPath){$gateStop=$true;$gateReason='observer fatal observed at exit';$path=Write-OuterStop $gateReason @{fatal=$fatalPath;sha=(Get-FileHash -LiteralPath $fatalPath).Hash};Stop-OwnedTree 'observer_fatal_at_exit'}
            break
        }
        Start-Sleep -Milliseconds $GatePollMs
    }
}catch{$gateStop=$true;$gateReason='outer gate exception';$path=Write-OuterStop $gateReason @{error=$_.Exception.Message;stack=$_.ScriptStackTrace};Write-WorkerStop 'outer gate exception'|Out-Null;Stop-OwnedTree 'outer_gate_exception'}
finally{
    $observerStillAlive=$false
    try{if($observer -and -not $observer.HasExited){[void]$observer.WaitForExit($StopGraceMs);$observerStillAlive=(-not $observer.HasExited)}}catch{$observerStillAlive=$true}
    if($observerStillAlive){$gateStop=$true;$gateReason='observer still alive at end';Write-WorkerStop 'outer observer alive stop'|Out-Null}
    try{if($null -eq $observerExit -and $observer -and -not $observerStillAlive){$observerExit=$observer.ExitCode}}catch{$observerHandleLost=$true}
    $sessionCleanupPath=Join-Path $roundPath 'event-session-cleanup.json'
    if(-not(Test-Path -LiteralPath $sessionCleanupPath)){Write-WorkerStop 'outer end cleanup'|Out-Null}
    $cleanupDeadline=(Get-Date).AddMilliseconds($WorkerStopGraceMs+5000)
    while(-not(Test-Path -LiteralPath $sessionCleanupPath) -and (Get-Date) -lt $cleanupDeadline){Start-Sleep -Milliseconds 100}
    $sessionCleanup=Read-Sec215Json -Path $sessionCleanupPath
    $finalRows=@(Get-Rows);$ownQtNow=@($finalRows|Where-Object{($_.Name -eq 'QtFeatureManual.exe') -and $_.CommandLine -and $_.CommandLine.Replace('\','/').Contains($roundPath)})
    if($ownQtNow.Count){$waitUntil=(Get-Date).AddMilliseconds($StopGraceMs);while((Get-Date) -lt $waitUntil){Start-Sleep -Milliseconds 100;$finalRows=@(Get-Rows);$ownQtNow=@($finalRows|Where-Object{($_.Name -eq 'QtFeatureManual.exe') -and $_.CommandLine -and $_.CommandLine.Replace('\','/').Contains($roundPath)});if(-not $ownQtNow.Count){break}}}
    $innerEndPath=Join-Path $roundPath 'end.json';$innerEnd=$null;$innerEndBytes=$null;$innerEndSha=$null;$innerEndOk=$false
    if(Test-Path -LiteralPath $innerEndPath){try{$innerEndBytes=(Get-Item $innerEndPath).Length;$innerEndSha=(Get-FileHash $innerEndPath).Hash;$innerEnd=Get-Content -LiteralPath $innerEndPath -Raw|ConvertFrom-Json;$innerEndOk=($innerEnd.exitCaptureValid -eq $true -and @($innerEnd.remainingQt).Count -eq 0 -and $innerEnd.finalEventValid -eq $true -and $innerEnd.acceptanceValid -eq $true -and $innerEnd.finalQueueValid -eq $true -and $innerEnd.finalDumpValid -eq $true -and @($innerEnd.finalNewQueue).Count -eq 0 -and @($innerEnd.finalNewDump).Count -eq 0 -and $innerEnd.queryChildResidual -eq $false -and $innerEnd.workerJobTerminated -eq $true)}catch{$innerEnd=$null;$innerEndOk=$false}}
    $stopSummary=@()
    foreach($p in @($stopMarkers)){if(Test-Path -LiteralPath $p){$i=Get-Item -LiteralPath $p;$stopSummary+=@{path=$p;bytes=$i.Length;mtime=$i.LastWriteTimeUtc.ToString('o')}}}
    foreach($pattern in @('FIRST_STOP.json','OBSERVED_STOP_*.json','OUTER_GATE_STOP_*.json','OUTER_OBSERVED_STOP_*.json')){foreach($f in @(Get-ChildItem -LiteralPath $base -Filter $pattern -File -ErrorAction SilentlyContinue)){$stopSummary+=@{path=$f.FullName;bytes=$f.Length;mtime=$f.LastWriteTimeUtc.ToString('o')}}}
    $stopSummary=@($stopSummary|Sort-Object path -Unique)
    $remainingQt=@($finalRows|Where-Object Name -eq 'QtFeatureManual.exe'|Select-Object ProcessId,ParentProcessId,CommandLine)
    $exitState=if(-not $gateStop -and -not $observerHandleLost -and $observerExit -eq 0 -and -not $observerStillAlive -and $innerEndOk -and $remainingQt.Count -eq 0 -and $stopSummary.Count -eq 0){'closed-clean'}else{'unresolved'}
    $after=$finalRows
    Save-Outer 'END' @{at=(Get-Date).ToString('o');round=$RoundName;observerPid=if($observer){$observer.Id}else{$null};observerHandleValid=$observerHandleValid;observerHandleLost=$observerHandleLost;observerExit=$observerExit;observerStillAlive=$observerStillAlive;gateStop=$gateStop;gateReason=$gateReason;firstStopSeen=$firstStopSeen;lastSampleAt=if($lastSampleAt){$lastSampleAt.ToString('o')}else{$null};lastSampleMtimeUtc=if($lastSampleMtimeUtc){$lastSampleMtimeUtc.ToString('o')}else{$null};buildPolicy='strict zero-build; capRoot identity only';innerEndPath=$innerEndPath;innerEndBytes=$innerEndBytes;innerEndSha256=$innerEndSha;innerEndOk=$innerEndOk;innerEnd=$innerEnd;stopSummary=$stopSummary;remainingQt=$remainingQt;exitState=$exitState;eventInfrastructureDegraded=$eventInfrastructureDegraded;degradedReasons=@($degradedReasons.ToArray());lastWorkerStatusAt=$lastWorkerStatusAt;lastWorkerSeq=$lastWorkerSeq;sessionCleanupPath=$sessionCleanupPath;sessionCleanup=$sessionCleanup;queryChildResidual=if($sessionCleanup){[bool]$sessionCleanup.queryChildResidual}else{$true};workerJobTerminated=if($sessionCleanup){[bool]$sessionCleanup.workerJobTerminated}else{$false};workerTerminated=if($sessionCleanup){[bool]$sessionCleanup.workerTerminated}else{$false};queryChildPids=if($sessionCleanup){@($sessionCleanup.queryChildPids)}else{@()};actionGateMode=$ActionGateMode;consumerSetSha=$consumerSetSha;processesAfter=$after}
    Write-Output ('OUTER_END '+$RoundName+' observerExit='+$observerExit+' gateStop='+$gateStop+' gateReason='+$gateReason+' exitState='+$exitState+' eventInfrastructureDegraded='+$eventInfrastructureDegraded)
}
if($exitState -ne 'closed-clean'){exit 1}
exit 0
