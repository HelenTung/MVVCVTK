param(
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
    [string[]]$StopMarkerNames=@('STOP_NEW_BUSINESS.json','STOP_0840.json','COORDINATOR_HOLD.json'),
    [string[]]$ExtraStopMarkers=@(),
    [string[]]$I47PerfWaitArgs=@(),
    [string]$I47PerfWaitArgsJson='',
    [string]$StopMarkerNamesJson='',
    [string]$ExtraStopMarkersJson='',
    [string]$SeedLayoutPath='',
    [string]$SeedLayoutSha='',
    [int]$UnclosedGraceMinutes=15,
    [int]$ProcessPollMs=850,
    [int]$SampleGapStopMs=6000,
    [string]$PriorityReadyPath='',
    [int]$PriorityReadyWaitMs=20000,
    [string]$Sec215ConfigPath='',
    [string]$RuntimeManifestPath='',
    [string]$ActionGateMode='degraded',
    [int]$WorkerReadyGraceMs=30000,
    [int]$FinalQueryWaitMs=30000,
    [int]$WorkerStopGraceMs=5000,
    [int]$EventQueryIntervalMs=30000,
    [int]$QueryTimeoutMs=20000
)
$ErrorActionPreference='Stop'
$coreRoot=Split-Path -Parent $PSScriptRoot
. (Join-Path $coreRoot 'Sec215.Common.ps1')
if([string]::IsNullOrWhiteSpace($Sec215ConfigPath)){$Sec215ConfigPath=Join-Path $coreRoot 'sec215.config.json'}
if([string]::IsNullOrWhiteSpace($RuntimeManifestPath)){$RuntimeManifestPath=Join-Path $coreRoot 'MANIFEST_RUNTIME.json'}
if($RoundName -notmatch '^[A-Za-z0-9_-]+$'){throw 'invalid round name'}
if([string]::IsNullOrWhiteSpace($BasePath) -or -not [IO.Path]::IsPathRooted($BasePath)){throw 'invalid base path'}
if([string]::IsNullOrWhiteSpace($CapRoot) -or -not [IO.Path]::IsPathRooted($CapRoot)){throw 'invalid capRoot'}
$base=[IO.Path]::GetFullPath($BasePath).Replace('\','/')
$capRoot=[IO.Path]::GetFullPath($CapRoot).Replace('\','/')
if(-not(Test-Path -LiteralPath $base -PathType Container)){throw 'base directory missing'}
$round=Join-Path $base $RoundName
if(Test-Path -LiteralPath $round){throw 'fresh directory required'}
if([string]::IsNullOrWhiteSpace($StopFileName) -or [IO.Path]::GetFileName($StopFileName) -ne $StopFileName -or $StopFileName -in @('.','..')){throw 'invalid stop file name'}
if($WindowStart -ge $BusinessStop -or $BusinessStop -ge $HardEnd){throw 'invalid window order'}
if([datetimeoffset]::Now -lt $WindowStart -or [datetimeoffset]::Now -ge $BusinessStop){throw 'outside new-business window'}
if($ProcessPollMs -lt 100 -or $ProcessPollMs -gt 1000){throw 'invalid process poll interval'}
if($UnclosedGraceMinutes -lt 1 -or $UnclosedGraceMinutes -gt 60){throw 'invalid unclosed grace'}
if($SampleGapStopMs -lt 1000 -or $SampleGapStopMs -gt 10000){throw 'invalid sample gap threshold'}
if($WorkerReadyGraceMs -lt 5000 -or $WorkerReadyGraceMs -gt 120000){throw 'invalid worker ready grace'}
if($FinalQueryWaitMs -lt 5000 -or $FinalQueryWaitMs -gt 120000){throw 'invalid final query wait'}
if($WorkerStopGraceMs -lt 1000 -or $WorkerStopGraceMs -gt 60000){throw 'invalid worker stop grace'}
if($EventQueryIntervalMs -lt 5000 -or $EventQueryIntervalMs -gt 300000){throw 'invalid event query interval'}
if($QueryTimeoutMs -lt 2000 -or $QueryTimeoutMs -gt 60000){throw 'invalid query timeout'}
if($PriorityReadyWaitMs -lt 5000 -or $PriorityReadyWaitMs -gt 120000){throw 'invalid priority ready wait'}
$statusStaleMs=[int][Math]::Max(45000,(($EventQueryIntervalMs*1.5)+5000))
if($ActionGateMode -ne 'degraded'){throw 'obsolete or unsupported ActionGateMode'}
if(-not [string]::IsNullOrWhiteSpace($PriorityReadyPath) -and -not [IO.Path]::IsPathRooted($PriorityReadyPath)){throw 'invalid priority ready path'}
if($Phase -eq 'P4'){throw 'P4 is outside SEC167 fallback scope'}
if(-not(Test-Path -LiteralPath $Sec215ConfigPath -PathType Leaf)){throw 'sec215 config missing'}
if(-not(Test-Path -LiteralPath $RuntimeManifestPath -PathType Leaf)){throw 'runtime manifest missing'}
$manifest=Read-Sec215Json -Path $RuntimeManifestPath
if($null -eq $manifest){throw 'runtime manifest unreadable'}
if(@($manifest.core).Count -eq 0 -or @($manifest.runtime).Count -eq 0){throw 'runtime manifest empty core/runtime group'}
$manifestCoreCount=@($manifest.core).Count;$manifestRuntimeCount=@($manifest.runtime).Count
$script:consumerSetVerified=$true
foreach($group in @('core','runtime')){
    foreach($entry in @($manifest.$group)){
        if($null -eq $entry -or [string]::IsNullOrWhiteSpace([string]$entry.path)){throw ('runtime manifest '+$group+' entry invalid')}
        $path=Join-Path $coreRoot ([string]$entry.path)
        if(-not(Test-Path -LiteralPath $path -PathType Leaf)){throw ('runtime manifest file missing: '+$path)}
        if((Get-Item -LiteralPath $path).Length -ne [int64]$entry.bytes){throw ('runtime manifest bytes mismatch: '+$path)}
        if((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne [string]$entry.sha256){throw ('runtime manifest SHA mismatch: '+$path)}
    }
}
if(-not [string]::IsNullOrWhiteSpace($I47PerfWaitArgsJson)){
    try{$parsed=@($I47PerfWaitArgsJson|ConvertFrom-Json -ErrorAction Stop)}catch{throw 'invalid I47PerfWaitArgsJson'}
    $I47PerfWaitArgs=@($parsed|ForEach-Object{if($_ -isnot [string]){throw 'invalid I47PerfWaitArgsJson element'};$_})
}
foreach($arg in @($I47PerfWaitArgs)){
    if($null -eq $arg -or $arg -match '["\r\n\x00%!]'){throw 'unsafe I47PerfWaitArgs element'}
}
if(-not [string]::IsNullOrWhiteSpace($StopMarkerNamesJson)){
    try{$parsed=@($StopMarkerNamesJson|ConvertFrom-Json -ErrorAction Stop)}catch{throw 'invalid StopMarkerNamesJson'}
    $StopMarkerNames=@($parsed|ForEach-Object{if($_ -isnot [string]){throw 'invalid StopMarkerNamesJson element'};$_})
}
if(-not [string]::IsNullOrWhiteSpace($ExtraStopMarkersJson)){
    try{$parsed=@($ExtraStopMarkersJson|ConvertFrom-Json -ErrorAction Stop)}catch{throw 'invalid ExtraStopMarkersJson'}
    $ExtraStopMarkers=@($parsed|ForEach-Object{if($_ -isnot [string]){throw 'invalid ExtraStopMarkersJson element'};$_})
}
if(@($StopMarkerNames).Count -eq 0 -and @($ExtraStopMarkers).Count -eq 0){throw 'no stop markers configured'}
$stopMarkerPaths=@()
foreach($name in @($StopMarkerNames)){
    if([string]::IsNullOrWhiteSpace($name) -or [IO.Path]::GetFileName($name) -ne $name -or $name -in @('.','..')){throw 'invalid stop marker name'}
    $stopMarkerPaths+=(Join-Path $base $name)
}
foreach($path in @($ExtraStopMarkers)){
    if([string]::IsNullOrWhiteSpace($path) -or -not [IO.Path]::IsPathRooted($path)){throw 'invalid extra stop marker'}
    $stopMarkerPaths+=[IO.Path]::GetFullPath($path)
}
$stopMarkerPaths=@($stopMarkerPaths|Select-Object -Unique)
$stopFilePath=Join-Path $base $StopFileName
if($stopMarkerPaths -notcontains $stopFilePath){$stopMarkerPaths+=$stopFilePath}
foreach($flag in $stopMarkerPaths){if(Test-Path -LiteralPath $flag){throw ('stop marker '+$flag)}}
function Write-PreflightStop($reason,$details){
    $at=(Get-Date).ToString('o')
    $path=Join-Path $base ('PREFLIGHT_STOP_'+$at.Replace(':','').Replace('.','')+'.json')
    @{at=$at;reason=$reason;phase=$Phase;round=$RoundName;details=$details;allowedBuildRoot=$capRoot;buildPolicy='strict zero-build; capRoot is identity only';firstStop=$true;preflight=$true}|ConvertTo-Json -Depth 16|Set-Content -LiteralPath $path -Encoding utf8
    return $path
}
function Save($name,$v){$v|ConvertTo-Json -Depth 20|Set-Content -LiteralPath (Join-Path $round $name) -Encoding utf8}
function SaveJson($name,$v){Write-Sec215AtomicJson -Path (Join-Path $round $name) -Value $v}
function Processes { @(Get-CimInstance Win32_Process|Select-Object ProcessId,ParentProcessId,Name,CreationDate,CommandLine,WorkingSetSize,PrivatePageCount) }
function Builds($rows){@($rows|Where-Object{$_.Name -in @('cmake.exe','msbuild.exe','cl.exe','nvcc.exe','link.exe','ninja.exe','ctest.exe','vcbuild.exe')})}
$pre=Processes
$preBuild=@(Builds $pre)
$preQt=@($pre|Where-Object Name -eq 'QtFeatureManual.exe')
$preWorker=@($pre|Where-Object{$_.Name -eq 'pwsh.exe' -and $_.CommandLine -and $_.CommandLine.Contains('event-worker.ps1')})
$preSession=@($pre|Where-Object{$_.Name -eq 'pwsh.exe' -and $_.CommandLine -and $_.CommandLine.Contains('Start-Sec215WorkerSession.ps1')})
if($preBuild.Count -or $preQt.Count -or $preWorker.Count -or $preSession.Count){
    $gatePath=Write-PreflightStop 'strict zero-build preflight violation' @{build=$preBuild;qt=$preQt;worker=$preWorker;session=$preSession}
    throw ('strict zero-build preflight failed: '+$gatePath)
}
$sha=(Get-FileHash -LiteralPath $Exe).Hash;if($sha -ne $ExpectedSha){throw 'exe SHA mismatch'}
if(-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Exe)).Contains($Head)){throw 'embedded HEAD mismatch'}
$seed=$SeedLayoutPath
if([string]::IsNullOrWhiteSpace($seed) -or -not [IO.Path]::IsPathRooted($seed)){throw 'invalid seed path'}
if($SeedLayoutSha -notmatch '^[0-9A-Fa-f]{64}$'){throw 'invalid seed SHA'}
if((Get-FileHash -LiteralPath $seed).Hash -ne $SeedLayoutSha){throw 'seed mismatch'}
New-Item -ItemType Directory -Path $round -ErrorAction Stop|Out-Null;New-Item -ItemType Directory -Path (Join-Path $round 'tmp')|Out-Null;Copy-Item -LiteralPath $seed -Destination (Join-Path $round 'layout.ini')
$resourceStreamPath=Join-Path $round 'resource-samples.ndjson'
$resourceWriter=$null;$resourceStream=$null
try{
    $resourceStream=[IO.File]::Open($resourceStreamPath,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::ReadWrite)
    $resourceWriter=[IO.StreamWriter]::new($resourceStream,[Text.UTF8Encoding]::new($false))
    $resourceWriter.AutoFlush=$false
}catch{
    if($resourceWriter){try{$resourceWriter.Dispose()}catch{}}
    if($resourceStream){try{$resourceStream.Dispose()}catch{}}
    $gatePath=Write-PreflightStop 'resource ndjson open failed' @{path=$resourceStreamPath;error=$_.Exception.Message};throw ('resource ndjson open failed: '+$gatePath)
}
$script:lastValidSampleMtimeUtc=$null
function Write-ResourceSample($record){
    $json=$record|ConvertTo-Json -Depth 20 -Compress
    $resourceWriter.WriteLine($json)
    $resourceWriter.Flush()
    $resourceStream.Flush()
    $script:lastValidSampleMtimeUtc=[IO.File]::GetLastWriteTimeUtc($resourceStreamPath).ToString('o')
}
$dumpDirs=@($round,(Split-Path -Parent $Exe),(Join-Path $env:LOCALAPPDATA 'CrashDumps'))
function DumpSnapshot { @($dumpDirs|ForEach-Object{$dp=$_;try{if(Test-Path -LiteralPath $dp){$f=@(Get-ChildItem -LiteralPath $dp -Filter '*.dmp' -File -Recurse -ErrorAction Stop|ForEach-Object{@{path=$_.FullName;bytes=$_.Length;mtime=$_.LastWriteTimeUtc.ToString('o')}});@{path=$dp;valid=$true;exists=$true;files=$f}}else{@{path=$dp;valid=$true;exists=$false;files=@()}}}catch{@{path=$dp;valid=$false;error=$_.Exception.Message;files=@()}}}) }
function Get-QueueSnapshot { $at=Get-Date;try{@{valid=$true;startedAt=$at.ToString('o');completedAt=(Get-Date).ToString('o');entries=@(Get-ChildItem -LiteralPath 'C:/ProgramData/Microsoft/Windows/WER/ReportQueue' -Directory -ErrorAction Stop|ForEach-Object{@{name=$_.Name;creationUtc=$_.CreationTimeUtc.ToString('o');lastWriteUtc=$_.LastWriteTimeUtc.ToString('o')}})}}catch{@{valid=$false;startedAt=$at.ToString('o');completedAt=(Get-Date).ToString('o');error=$_.Exception.Message;entries=@()}}}
$baseDumps=@(DumpSnapshot);$baseDumpPaths=@($baseDumps|ForEach-Object{$_.files}|ForEach-Object{$_.path})
function Get-EventWatermark($logName){try{return (Get-WinEvent -LogName $logName -MaxEvents 1 -ErrorAction Stop).RecordId}catch{throw ('event baseline query failed: '+$logName+': '+$_.Exception.Message)}}
try{$systemWatermark=Get-EventWatermark 'System';$applicationWatermark=Get-EventWatermark 'Application'}catch{$gatePath=Write-PreflightStop 'event baseline query invalid' @{error=$_.Exception.Message};throw ('event baseline invalid: '+$gatePath)}
$baseline=[ordered]@{at=(Get-Date).ToString('o');System=$systemWatermark;Application=$applicationWatermark;dumps=$baseDumps;knownResidual='LKR/Report.wer contents inaccessible;not TDR safety';eventQueryValid=$true}
try{$baseline.queue=Get-QueueSnapshot}catch{$baseline.queue=@{valid=$false;error=$_.Exception.Message;entries=@()}}
$invalidDumpBaseline=@($baseDumps|Where-Object{-not $_.valid})
if($invalidDumpBaseline.Count -or -not $baseline.queue.valid){$gatePath=Write-PreflightStop 'baseline dump/queue invalid' @{dumps=$invalidDumpBaseline;queue=$baseline.queue};throw ('baseline dump/queue invalid: '+$gatePath)}
$baseQueueNames=@($baseline.queue.entries|ForEach-Object{$_.name})
Save 'event-baseline.json' $baseline
Save 'process-preflight.json' @{at=(Get-Date).ToString('o');all=$pre;activeBuild=$preBuild;strictBuildCount=$preBuild.Count;qt=$preQt;worker=$preWorker;session=$preSession;allowedBuildRoot=$capRoot;authority='SEC119/#94-341 + SEC167 strict zero-build';buildPolicy='any cmake/msbuild/cl/link/nvcc/ninja/ctest/vcbuild process -> STOP; capRoot is identity only'}
$sessionStdout=Join-Path $round 'worker-session.stdout.log';$sessionStderr=Join-Path $round 'worker-session.stderr.log'
$pwsh=(Get-Command pwsh -ErrorAction Stop).Source
$sessionArgs=@('-NoProfile','-File',(Join-Path $coreRoot 'Start-Sec215WorkerSession.ps1'),'-RoundPath',$round,'-ConfigPath',$Sec215ConfigPath,
    '-WorkerScriptPath',(Join-Path $coreRoot 'event-worker.ps1'),'-QueryScriptPath',(Join-Path $coreRoot 'query-increment.ps1'),
    '-NativeTypePath',(Join-Path $coreRoot 'Sec215.Native.cs'),'-StartBarrierTimeoutMs',[string]$WorkerReadyGraceMs,
    '-ReadyTimeoutMs',[string]$WorkerReadyGraceMs,'-WorkerStopGraceMs',[string]$WorkerStopGraceMs,
    '-IntervalMs',[string]$EventQueryIntervalMs,'-QueryTimeoutMs',[string]$QueryTimeoutMs,
    '-BaselinePath',(Join-Path $round 'event-baseline.json'))
$session=$null;$sessionHandleValid=$false
try{
    $session=Start-Process -FilePath $pwsh -ArgumentList $sessionArgs -WorkingDirectory $round -RedirectStandardOutput $sessionStdout -RedirectStandardError $sessionStderr -PassThru -WindowStyle Hidden
    if(-not $session){throw 'worker session start failed'}
    [void]$session.Handle
    $sessionHandleValid=$true
}catch{$gatePath=Write-PreflightStop 'worker session start failed' @{error=$_.Exception.Message};throw ('worker session start failed: '+$gatePath)}
$sessionIdentity=@{schemaVersion=1;at=(Get-Date).ToString('o');sessionPid=$session.Id;created=$session.StartTime.ToString('o');executablePath=$session.Path;commandLine=($sessionArgs -join ' ');stdout=$sessionStdout;stderr=$sessionStderr}
SaveJson 'worker-session.json' $sessionIdentity
$readyPath=Join-Path $round 'event-worker-ready.json';$sessionStartPath=Join-Path $round 'event-session-start.json';$workerStopPath=Join-Path $round 'event-worker-stop.json'
$readyDeadline=(Get-Date).AddMilliseconds($WorkerReadyGraceMs+5000)
while($true){
    if((Test-Path -LiteralPath $readyPath) -and (Test-Path -LiteralPath $sessionStartPath)){break}
    if($session.HasExited){$gatePath=Write-PreflightStop 'worker session exited before ready' @{exit=$session.ExitCode;stderr=$sessionStderr};throw ('worker session exited before ready: '+$gatePath)}
    if((Get-Date) -gt $readyDeadline){Write-Sec215AtomicJson -Path $workerStopPath -Value ([ordered]@{schemaVersion=1;at=Get-Sec215UtcNow;reason='ready timeout'});$gatePath=Write-PreflightStop 'worker ready timeout' @{deadline=$readyDeadline;statusPath=(Join-Path $round 'event-query-status.json')};throw ('worker ready timeout: '+$gatePath)}
    Start-Sleep -Milliseconds 100
}
$firstStatus=Read-Sec215Json -Path (Join-Path $round 'event-query-status.json')
if($null -eq $firstStatus -or $firstStatus.valid -ne $true){$gatePath=Write-PreflightStop 'worker first status invalid' @{status=$firstStatus};throw ('worker first status invalid: '+$gatePath)}
$workerIdentity=Read-Sec215Json -Path (Join-Path $round 'event-worker-start.json')
$workerPid=if($workerIdentity -and $workerIdentity.identity){[int]$workerIdentity.identity.pid}else{$null}
$sessionStart=Read-Sec215Json -Path $sessionStartPath
$workerReady=Read-Sec215Json -Path $readyPath
$firstQuerySeq=if($workerReady){$workerReady.firstQuerySeq}else{$null}
$firstQueryValid=if($workerReady){[bool]$workerReady.firstQueryValid}else{$false}
if($null -eq $workerPid){$gatePath=Write-PreflightStop 'worker identity missing' @{workerStartPath=(Join-Path $round 'event-worker-start.json')};throw ('worker identity missing: '+$gatePath)}
# Record the actual worker/session priority and identity before the observer is raised.
# They must already be alive and must not inherit High from the observer.
$priorityReadbackAt=(Get-Date).ToString('o')
$workerPriorityReadback=$null;$workerSessionPriorityReadback=$null
$workerIdentityReadback=$null;$workerSessionIdentityReadback=$null
try{$workerIdentityReadback=Get-Sec215ProcessIdentity -ProcessId $workerPid}catch{}
try{$workerPriorityReadback=(Get-Process -Id $workerPid -ErrorAction Stop).PriorityClass.ToString()}catch{}
try{$workerSessionIdentityReadback=Get-Sec215ProcessIdentity -ProcessId $session.Id}catch{}
try{$workerSessionPriorityReadback=(Get-Process -Id $session.Id -ErrorAction Stop).PriorityClass.ToString()}catch{}
if($null -eq $workerPriorityReadback -or $null -eq $workerSessionPriorityReadback){$gatePath=Write-PreflightStop 'worker/session priority readback unavailable' @{workerPid=$workerPid;workerPriority=$workerPriorityReadback;sessionPid=$session.Id;sessionPriority=$workerSessionPriorityReadback};throw ('worker/session priority readback unavailable: '+$gatePath)}
if($workerPriorityReadback -eq 'High' -or $workerSessionPriorityReadback -eq 'High'){$gatePath=Write-PreflightStop 'worker/session already High before observer raise' @{workerPid=$workerPid;workerPriority=$workerPriorityReadback;sessionPid=$session.Id;sessionPriority=$workerSessionPriorityReadback};throw ('worker/session already High before observer raise: '+$gatePath)}
$workerIdentityRecord=if($workerIdentity){$workerIdentity.identity}else{$null}
if($null -eq $workerIdentityRecord -or $null -eq $workerIdentityReadback){$gatePath=Write-PreflightStop 'worker identity readback unavailable' @{workerPid=$workerPid;record=$workerIdentityRecord;readback=$workerIdentityReadback};throw ('worker identity readback unavailable: '+$gatePath)}
$workerRecordTicks=ConvertTo-Sec215UtcTicks $workerIdentityRecord.processStartTimeUtc;$workerReadTicks=ConvertTo-Sec215UtcTicks $workerIdentityReadback.processStartTimeUtc
if([int]$workerIdentityReadback.pid -ne [int]$workerIdentityRecord.pid -or $null -eq $workerRecordTicks -or $null -eq $workerReadTicks -or $workerRecordTicks -ne $workerReadTicks -or [string]::IsNullOrWhiteSpace([string]$workerIdentityRecord.executablePath) -or [string]$workerIdentityReadback.executablePath -ne [string]$workerIdentityRecord.executablePath){$gatePath=Write-PreflightStop 'worker identity changed before observer raise' @{record=$workerIdentityRecord;readback=$workerIdentityReadback;recordTicks=$workerRecordTicks;readTicks=$workerReadTicks};throw ('worker identity changed before observer raise: '+$gatePath)}
$sessionIdentityRecord=if($sessionStart){$sessionStart.sessionIdentity}else{$null}
if($null -eq $sessionIdentityRecord -or $null -eq $workerSessionIdentityReadback){$gatePath=Write-PreflightStop 'worker session identity readback unavailable' @{sessionPid=$session.Id;record=$sessionIdentityRecord;readback=$workerSessionIdentityReadback};throw ('worker session identity readback unavailable: '+$gatePath)}
$sessionRecordTicks=ConvertTo-Sec215UtcTicks $sessionIdentityRecord.processStartTimeUtc;$sessionReadTicks=ConvertTo-Sec215UtcTicks $workerSessionIdentityReadback.processStartTimeUtc
if([int]$workerSessionIdentityReadback.pid -ne [int]$sessionIdentityRecord.pid -or $null -eq $sessionRecordTicks -or $null -eq $sessionReadTicks -or $sessionRecordTicks -ne $sessionReadTicks -or [string]::IsNullOrWhiteSpace([string]$sessionIdentityRecord.executablePath) -or [string]$workerSessionIdentityReadback.executablePath -ne [string]$sessionIdentityRecord.executablePath){$gatePath=Write-PreflightStop 'worker session identity changed before observer raise' @{record=$sessionIdentityRecord;readback=$workerSessionIdentityReadback;recordTicks=$sessionRecordTicks;readTicks=$sessionReadTicks};throw ('worker session identity changed before observer raise: '+$gatePath)}
$observerPriorityBeforeRaise=$null
try{$observerPriorityBeforeRaise=(Get-Process -Id $PID -ErrorAction Stop).PriorityClass.ToString()}catch{}
$priorityReadbackPath=Join-Path $round 'priority-readback.json'
SaveJson 'priority-readback.json' @{schemaVersion=1;at=$priorityReadbackAt;workerPid=$workerPid;workerPriority=$workerPriorityReadback;workerIdentity=$workerIdentityRecord;workerIdentityReadback=$workerIdentityReadback;workerIdentityTicks=$workerRecordTicks;sessionPid=$session.Id;sessionPriority=$workerSessionPriorityReadback;sessionIdentity=$sessionIdentityRecord;sessionIdentityReadback=$workerSessionIdentityReadback;sessionIdentityTicks=$sessionRecordTicks;firstQuerySeq=$firstQuerySeq;eventQueryIntervalMs=$EventQueryIntervalMs;statusStaleMs=$statusStaleMs;observerPid=$PID;observerPriorityBeforeRaise=$observerPriorityBeforeRaise}
# Priority handshake must run after the real WorkerSession is ready and before Qt launch.
# Outer-host sets observer High only after event-worker-ready.json; waiting here breaks the old
# inner(priority-ready) <-> outer(worker-ready) startup deadlock while preserving PID/High checks.
$priorityReadySeenAt=$null
if(-not [string]::IsNullOrWhiteSpace($PriorityReadyPath)){
    $priorityWaitStartedAt=(Get-Date).ToString('o')
    Save 'priority-wait-start.json' @{at=$priorityWaitStartedAt;waitMs=$PriorityReadyWaitMs;path=$PriorityReadyPath;workerReadyPath=$readyPath;workerReadyAt=if($sessionStart){$sessionStart.readyAt}else{$null}}
    $priorityDeadline=(Get-Date).AddMilliseconds($PriorityReadyWaitMs)
    while(-not (Test-Path -LiteralPath $PriorityReadyPath)){
        if((Get-Date) -gt $priorityDeadline){$gatePath=Write-PreflightStop 'observer priority ready timeout' @{path=$PriorityReadyPath;waitMs=$PriorityReadyWaitMs;workerReadyAt=if($sessionStart){$sessionStart.readyAt}else{$null}};throw ('observer priority ready timeout: '+$gatePath)}
        Start-Sleep -Milliseconds 50
    }
    $priorityReady=$null
    try{$priorityReady=Get-Content -LiteralPath $PriorityReadyPath -Raw|ConvertFrom-Json}catch{$gatePath=Write-PreflightStop 'observer priority ready unreadable' @{path=$PriorityReadyPath;error=$_.Exception.Message};throw ('observer priority ready unreadable: '+$gatePath)}
    if($null -eq $priorityReady -or [int]$priorityReady.observerPid -ne $PID -or [string]$priorityReady.priority -ne 'High'){$gatePath=Write-PreflightStop 'observer priority readback mismatch' @{path=$PriorityReadyPath;expectedPid=$PID;observedPid=if($priorityReady){$priorityReady.observerPid}else{$null};priority=if($priorityReady){$priorityReady.priority}else{$null}};throw ('observer priority readback mismatch: '+$gatePath)}
    $priorityReadySeenAt=(Get-Date).ToString('o')
    Save 'priority-ready-seen.json' @{at=$priorityReadySeenAt;observerPid=$PID;priority=[string]$priorityReady.priority;priorityReadyPath=$PriorityReadyPath;outerWrapperPid=$priorityReady.outerWrapperPid;prioritySetBeforeQt=$true;waitMs=$PriorityReadyWaitMs;workerReadyAt=if($sessionStart){$sessionStart.readyAt}else{$null};waitStartedAt=$priorityWaitStartedAt}
}
SaveJson 'start.json' @{at=(Get-Date).ToString('o');round=$RoundName;phase=$Phase;data=$DataLabel;exe=$Exe;exeBytes=(Get-Item -LiteralPath $Exe).Length;exeSha=$sha;embeddedHead=$Head;wrapperPid=$null;wrapperHandleValid=$false;command=$null;cwd=$round;layoutBeforeSha=(Get-FileHash -LiteralPath (Join-Path $round 'layout.ini')).Hash;seedPath=$seed;seedSha=$SeedLayoutSha;stdout=(Join-Path $round 'ui-stall-stdout.log');stderr='redacted-by-phase';removedEnvKeys=@();workbenchDir=$round;TEMP=(Join-Path $round 'tmp');TMP=(Join-Path $round 'tmp');interactionTiming=$null;observerSha=(Get-FileHash -LiteralPath $PSCommandPath).Hash;entry=$EntryLabel;allowedBuildRoot=$capRoot;capRootPolicy='identity only; strict zero-build';stopFileName=$StopFileName;stopMarkerPaths=$stopMarkerPaths;forwardedI47Args=$I47PerfWaitArgs;authority='SEC119/#94-341 + SEC167 strict zero-build';strictZeroBuild=$true;functionalOnlyNoTiming=$true;priorityReadySeenAt=$priorityReadySeenAt;priorityReadyPath=$PriorityReadyPath;prioritySetBeforeQt=($null -ne $priorityReadySeenAt);actionGateMode=$ActionGateMode;eventQueryMode='scheduled-incremental';eventQueryIntervalMs=$EventQueryIntervalMs;queryTimeoutMs=$QueryTimeoutMs;priorityReadyWaitMs=$PriorityReadyWaitMs;statusStaleMs=$statusStaleMs;priorityReadbackPath=$priorityReadbackPath;manifestCoreCount=$manifestCoreCount;manifestRuntimeCount=$manifestRuntimeCount;firstQuerySeq=$firstQuerySeq;firstQueryValid=$firstQueryValid;priorityReadbackAt=$priorityReadbackAt;workerPriorityReadback=$workerPriorityReadback;workerSessionPriorityReadback=$workerSessionPriorityReadback;workerIdentityReadback=$workerIdentityReadback;workerSessionIdentityReadback=$workerSessionIdentityReadback;workerPid=$workerPid;workerSessionPid=$session.Id;workerSessionHandleValid=$sessionHandleValid;workerReadyAt=if($sessionStart){$sessionStart.readyAt}else{$null};jobAssigned=if($sessionStart){$sessionStart.jobAssigned}else{$null};assignMode=if($sessionStart){$sessionStart.assignMode}else{$null};consumerSetVerified=$script:consumerSetVerified;sec215ConfigPath=$Sec215ConfigPath;runtimeManifestPath=$RuntimeManifestPath}
$psi=[Diagnostics.ProcessStartInfo]::new();$psi.FileName=$env:ComSpec;$psi.UseShellExecute=$false;$psi.CreateNoWindow=$true;$psi.WorkingDirectory=$round
$removed=@();foreach($k in @($psi.Environment.Keys)){if($k -match '^MVVCVTK_(DATA_UNLOAD_DIAG$|I52_CANCEL_TRACE$|F2_|F3_|USERFLOW_|VOLUME_GPU_LOG$)'){$removed+=$k;[void]$psi.Environment.Remove($k)}}
$psi.Environment['TEMP']=Join-Path $round 'tmp';$psi.Environment['TMP']=Join-Path $round 'tmp';$psi.Environment['MVVCVTK_WORKBENCH_LOG_DIR']=$round
if($Phase -eq 'P4'){$psi.Environment['MVVCVTK_INTERACTION_TIMING']='1'}else{[void]$psi.Environment.Remove('MVVCVTK_INTERACTION_TIMING')}
$stdout=Join-Path $round 'ui-stall-stdout.log';$stderr=Join-Path $round 'stderr.log';$errRedirect=if($Phase -in @('P2','P5')){'2>"'+$stderr+'"'}else{'2>NUL'}
if([string]::IsNullOrWhiteSpace($Launcher) -or $Launcher -match '["\r\n%!]'){throw 'invalid launcher'}
function Quote-CmdArg([string]$arg){if($arg -match '["\r\n\x00]'){throw 'unsafe forwarded argument'};return '"'+$arg+'"'}
$forwarded=if(@($I47PerfWaitArgs).Count){' '+(($I47PerfWaitArgs|ForEach-Object{Quote-CmdArg $_}) -join ' ')}else{''}
$inner='"'+$Launcher+'" --layout-config "'+(Join-Path $round 'layout.ini')+'" --test-data-root "'+$round+'" --ui-stall-ms 100'+$forwarded+' 1>"'+$stdout+'" '+$errRedirect
$psi.Arguments='/d /s /c "'+$inner+'"'
$start=(Get-Date).ToString('o');$wrapper=[Diagnostics.Process]::Start($psi)
if(-not $wrapper -or $null -eq $wrapper.Id){$gatePath=Write-PreflightStop 'launcher start failed' @{};throw ('launcher start failed: '+$gatePath)}
$wrapperHandleValid=$true
try{[void]$wrapper.Handle}catch{$wrapperHandleValid=$false;$gatePath=Write-PreflightStop 'wrapper handle unavailable' @{error=$_.Exception.Message};throw ('wrapper handle unavailable: '+$gatePath)}
$startObj=Read-Sec215Json -Path (Join-Path $round 'start.json')
$startObj.wrapperPid=$wrapper.Id;$startObj.wrapperHandleValid=$wrapperHandleValid;$startObj.command=$psi.FileName+' '+$psi.Arguments;$startObj.at=$start;$startObj.removedEnvKeys=$removed;$startObj.stderr=$errRedirect
SaveJson 'start.json' $startObj
$tracked=@{};$exitRows=[Collections.Generic.List[object]]::new();$eventRows=@{};$count=0;$gaps=[Collections.Generic.List[double]]::new();$previous=$null;$lastEvent=[datetime]::MinValue;$lastValidSampleAt=$null;$observError=$null;$activeBuildSeen=$false;$otherQtSeen=$false;$eventValid=$true;$preEndWritten=$false;$script:firstStopWritten=$false;$gateStopped=$false
$script:eventInfrastructureDegraded=$false;$script:degradedReasons=New-Object System.Collections.Generic.List[string];$script:lastStatus=$null;$script:lastQueueCheck=[datetime]::MinValue
$statusPath=Join-Path $round 'event-query-status.json';$eventsPath=Join-Path $round 'event-events.ndjson'
function Add-Degraded($reason){if(-not $script:degradedReasons.Contains($reason)){$script:degradedReasons.Add($reason)};$script:eventInfrastructureDegraded=$true}
function Read-WorkerStatus {
    if(-not(Test-Path -LiteralPath $statusPath -PathType Leaf)){Add-Degraded 'event status missing';return $null}
    try{$s=Read-Sec215Json -Path $statusPath}catch{Add-Degraded 'event status unreadable';return $null}
    if($null -eq $s){Add-Degraded 'event status unreadable';return $null}
    $script:lastStatus=$s
    if($s.valid -ne $true -or $s.application.valid -ne $true -or $s.system.valid -ne $true){Add-Degraded 'event status invalid'}
    if($s.eventPublishValid -eq $false){Add-Degraded 'event publish failed'}
    if($s.queryCompletedAt){try{$age=([datetimeoffset]::UtcNow-[datetimeoffset]$s.queryCompletedAt).TotalMilliseconds;if($age -gt $statusStaleMs){Add-Degraded 'event status stale'}}catch{Add-Degraded 'event status timestamp invalid'}}
    return $s
}
function Test-RealEventPresent {
    if($script:lastStatus -and ([int]$script:lastStatus.newEventsTotal -gt 0 -or $script:lastStatus.pendingAttribution -eq $true)){return $true}
    if(Test-Path -LiteralPath $eventsPath -PathType Leaf){
        try{
            $fs=[IO.File]::Open($eventsPath,[IO.FileMode]::Open,[IO.FileAccess]::Read,([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
            try{$sr=[IO.StreamReader]::new($fs,[Text.UTF8Encoding]::new($false),$false);$text=$sr.ReadToEnd()}finally{if($sr){$sr.Dispose()};$fs.Dispose()}
            foreach($line in @($text -split "`r?`n")){if(-not [string]::IsNullOrWhiteSpace($line)){return $true}}
        }catch{Add-Degraded 'event events unreadable'}
    }
    return $false
}
function StopMarker($reason,$extra,[bool]$preserveStopFile=$false){
    $now=Get-Date
    $gapMs=if($script:previous){($now-[datetime]$script:previous).TotalMilliseconds}else{$null}
    $m=@{at=$now.ToString('o');reason=$reason;round=$RoundName;details=$extra;lastValidSampleAt=$script:lastValidSampleAt;lastValidSampleMtimeUtc=$script:lastValidSampleMtimeUtc;gapMs=$gapMs;sampleGapKnown=($null -ne $gapMs);sampleCount=$script:count;eventQueryValid=$script:eventValid;eventInfrastructureDegraded=$script:eventInfrastructureDegraded;degradedReasons=@($script:degradedReasons.ToArray());strictZeroBuild=$true}
    if($preserveStopFile){
        $observedPath=Join-Path $base ('OBSERVED_STOP_'+$now.ToString('yyyyMMdd-HHmmssfff')+'.json')
        $m|ConvertTo-Json -Depth 16|Set-Content -LiteralPath $observedPath -Encoding utf8
        $m['observedStopPath']=$observedPath
    }else{
        $m|ConvertTo-Json -Depth 16|Set-Content -LiteralPath (Join-Path $base $StopFileName) -Encoding utf8
    }
    Save 'event-pending.json' $m
    if(-not $script:firstStopWritten){
        $script:firstStopWritten=$true
        $first=$m.Clone()
        $first['firstStop']=$true
        $first['firstStopAt']=$now.ToString('o')
        $first['firstStopReason']=$reason
        $firstPath=Join-Path $base 'FIRST_STOP.json'
        if(Test-Path -LiteralPath $firstPath){$firstPath=Join-Path $base ('FIRST_STOP_'+$now.ToString('yyyyMMdd-HHmmssfff')+'.json')}
        $first|ConvertTo-Json -Depth 16|Set-Content -LiteralPath $firstPath -Encoding utf8
        Save 'FIRST_STOP.json' $first
    }
}
function Stop-OwnedQt($reason){
    $results=@()
    foreach($key in @($tracked.Keys)){
        $t=$tracked[$key]
        if($t.done){continue}
        try{
            if($t.handle -and -not $t.handle.HasExited){
                $closed=$t.handle.CloseMainWindow()
                $exited=$t.handle.WaitForExit(10000)
                $exitCode=if($t.handle.HasExited){$t.handle.ExitCode}else{$null}
                if($exited){$exitRows.Add(@{pid=$t.pid;parent=$t.parent;created=$t.created;command=$t.command;exit=$exitCode;independent=$true;stoppedByStrictGate=$true;observedAt=(Get-Date).ToString('o')})}
                $t.done=[bool]$exited
                $results+=@{pid=$t.pid;closed=[bool]$closed;exited=[bool]$exited;stillAlive=(-not $exited);exit=$exitCode;forced=$false;note='normal close only; no forced kill'}
            }else{$results+=@{pid=$t.pid;alreadyExited=$true}}
        }catch{$results+=@{pid=$t.pid;error=$_.Exception.Message}}
    }
    Save 'strict-gate-qt-stop.json' @{at=(Get-Date).ToString('o');reason=$reason;results=$results;unknownExternalQt='not stopped; only tracked own Qt may be stopped'}
}
try {
 while($true){
  $now=Get-Date;$all=Processes;$build=@(Builds $all);$qt=@($all|Where-Object Name -eq 'QtFeatureManual.exe')
  if($build.Count){$activeBuildSeen=$true;StopMarker 'strict zero-build violation' @{build=$build;policy='any cmake/msbuild/cl/link/nvcc/ninja/ctest/vcbuild process => STOP; capRoot is identity only'};Stop-OwnedQt 'strict zero-build violation';$gateStopped=$true;break}
  $observedStop=@($stopMarkerPaths|Where-Object{Test-Path -LiteralPath $_})
  if($observedStop.Count){StopMarker 'STOP marker observed' @{markers=$observedStop} $true;Stop-OwnedQt 'STOP marker observed';$gateStopped=$true;break}
  foreach($p in $qt){
   $pidKey=[string]$p.ProcessId
   if(-not $tracked.ContainsKey($pidKey) -and (($p.CommandLine -and $p.CommandLine.Contains($round)) -or $p.ParentProcessId -eq $wrapper.Id)){
    try{$handle=Get-Process -Id $p.ProcessId -ErrorAction Stop;[void]$handle.Handle;$tracked[$pidKey]=@{handle=$handle;pid=$p.ProcessId;parent=$p.ParentProcessId;created=$p.CreationDate.ToUniversalTime().ToString('o');command=$p.CommandLine;done=$false}}
    catch{StopMarker 'Qt handle capture failure' @{pid=$p.ProcessId;error=$_.Exception.Message};$observError=$_.Exception.Message;Stop-OwnedQt 'Qt handle capture failure';$gateStopped=$true;break}
   }
  }
  if($gateStopped){break}
  foreach($key in @($tracked.Keys)){$t=$tracked[$key];if(-not $t.done -and $t.handle.HasExited){$x=@{pid=$t.pid;parent=$t.parent;created=$t.created;command=$t.command;exit=$t.handle.ExitCode;independent=$true;observedAt=$now.ToString('o')};$exitRows.Add($x);$t.done=$true;Save 'qt-process-exits.json' @($exitRows.ToArray());if($x.exit -ne 0){StopMarker 'Qt nonzero exit' $x}}}
  $own=@($qt|Where-Object{$tracked.ContainsKey([string]$_.ProcessId)});$other=@($qt|Where-Object{-not $tracked.ContainsKey([string]$_.ProcessId)})
  if($other.Count){$otherQtSeen=$true;StopMarker 'unknown external Qt' $other;Stop-OwnedQt 'unknown external Qt';$gateStopped=$true;break}
  $count++;$sampleGapMs=$null;$previousHeaderAt=$script:lastValidSampleAt;if($previous){$sampleGapMs=($now-$previous).TotalMilliseconds;$gaps.Add($sampleGapMs)};$previous=$now;$script:lastValidSampleAt=$now.ToString('o')
  if($null -ne $sampleGapMs -and $sampleGapMs -gt $SampleGapStopMs){
    $gapDetails=@{gapMs=$sampleGapMs;sample=$count;thresholdMs=$SampleGapStopMs;previousHeaderAt=$previousHeaderAt;currentHeaderAt=$now.ToString('o');previousMtimeUtc=$script:lastValidSampleMtimeUtc;resourceStreamPath=$resourceStreamPath}
    StopMarker 'process sample gap >2s' $gapDetails;Stop-OwnedQt 'process sample gap >2s';$gateStopped=$true;break
  }
  $status=Read-WorkerStatus
  $lastWorkerQueryAt=if($status){$status.queryCompletedAt}else{$null}
  $realEvent=Test-RealEventPresent
  $resourceRecord=[ordered]@{schemaVersion=1;at=$now.ToString('o');own=$own;otherQt=$other;activeBuild=$build;strictBuildCount=$build.Count;allowedBuildRoot=$capRoot;capRootPolicy='identity only; strict zero-build';processSampleGapMs=$sampleGapMs;buildIsTimingEvidence=$false;freeKiB=(Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory;eventInfrastructureDegraded=$script:eventInfrastructureDegraded;eventStatusReason=if($script:degradedReasons.Count){@($script:degradedReasons.ToArray())}else{@()};lastWorkerQueryAt=$lastWorkerQueryAt;workerPid=$workerPid;workerSessionPid=$session.Id;actionGateMode=$ActionGateMode}
  Write-ResourceSample $resourceRecord
  if($realEvent){StopMarker 'new relevant event' @{status=$status;eventsPath=$eventsPath;cumulative=if($status){$status.newEventsTotal}else{$null}};Stop-OwnedQt 'new relevant event';$gateStopped=$true;break}
  if(($now-$script:lastQueueCheck).TotalSeconds -ge 8){
    $script:lastQueueCheck=$now
    $buildNow=@(Builds (Processes))
    if($buildNow.Count){$activeBuildSeen=$true;StopMarker 'strict zero-build violation before queue/dump check' @{build=$buildNow;policy='any build process => STOP; capRoot is identity only'};Stop-OwnedQt 'strict zero-build violation before queue/dump check';$gateStopped=$true;break}
    $queueNow=Get-QueueSnapshot;$dumpNow=@(DumpSnapshot)
    $newQueue=@($queueNow.entries|Where-Object{$_.name -notin $baseQueueNames})
    $newDumps=@($dumpNow|ForEach-Object{$_.files}|Where-Object{$_ -and $_.path -notin $baseDumpPaths})
    Save ('queue-sample-{0:D5}.json' -f $count) @{at=(Get-Date).ToString('o');queue=$queueNow;newEntries=$newQueue}
    Save ('dump-sample-{0:D5}.json' -f $count) @{at=(Get-Date).ToString('o');dumps=$dumpNow;newDumps=$newDumps}
    $invalidDumpRuntime=@($dumpNow|Where-Object{-not $_.valid})
    if($invalidDumpRuntime.Count -or -not $queueNow.valid){StopMarker 'runtime dump/queue invalid' @{dumps=$invalidDumpRuntime;queue=$queueNow};Stop-OwnedQt 'runtime dump/queue invalid';$gateStopped=$true;break}
    if($newQueue.Count -or $newDumps.Count){StopMarker 'runtime new queue/dump' @{queue=$newQueue;dumps=$newDumps};Stop-OwnedQt 'runtime new queue/dump';$gateStopped=$true;break}
  }
  if([datetimeoffset]::Now -ge $businessStop -and -not $preEndWritten){$preEndWritten=$true;StopMarker '08:40 no new business' @{hardEnd=$hardEnd.ToString('o')}}
  $wrapperExited=$false;try{$wrapperExited=$wrapper.HasExited}catch{$observError=$_.Exception.Message;StopMarker 'wrapper handle lost' @{error=$_.Exception.Message};Stop-OwnedQt 'wrapper handle lost';$gateStopped=$true;break}
  if($wrapperExited -and @($qt|Where-Object{$tracked.ContainsKey([string]$_.ProcessId)}).Count -eq 0){break}
  if([datetimeoffset]::Now -ge $hardEnd.AddMinutes($UnclosedGraceMinutes)){StopMarker 'unclosed after hard window' @{wrapperAlive=(-not $wrapperExited);qt=$own};break}
  Start-Sleep -Milliseconds $ProcessPollMs
 }
} catch {$observError=$_.Exception.Message;Save 'observer-fatal.json' @{at=(Get-Date).ToString('o');error=$observError;stack=$_.ScriptStackTrace};try{StopMarker 'observer-fatal' @{error=$observError}}catch{};try{Stop-OwnedQt 'observer-fatal'}catch{Save 'observer-fatal-qt-close.json' @{at=(Get-Date).ToString('o');error=$_.Exception.Message}}}
if($resourceWriter){try{$resourceWriter.Flush()}catch{};try{$resourceWriter.Dispose()}catch{};$resourceWriter=$null}
if($resourceStream){try{$resourceStream.Dispose()}catch{};$resourceStream=$null}
$endCut=Get-Date
$endStatus=Read-Sec215Json -Path $statusPath
SaveJson 'END_CUT.json' ([ordered]@{schemaVersion=1;endCut=$endCut.ToString('o');qtExitObservedAt=if($wrapper.HasExited){$wrapper.ExitTime.ToString('o')}else{$null};lastSampleAt=$script:lastValidSampleAt;lastWorkerStatusAt=if($endStatus){$endStatus.queryCompletedAt}else{$null};lastWorkerSeq=if($endStatus){$endStatus.querySeq}else{$null};workerPid=$workerPid;workerSessionPid=$session.Id;eventInfrastructureDegraded=$script:eventInfrastructureDegraded;degradedReasons=@($script:degradedReasons.ToArray())})
$finalRequestPath=Join-Path $round 'event-final-request.json';$finalResponsePath=Join-Path $round 'event-final-response.json'
Write-Sec215AtomicJson -Path $finalRequestPath -Value ([ordered]@{schemaVersion=1;type='final';requestedAt=$endCut.ToUniversalTime().ToString('o');endCut=$endCut.ToUniversalTime().ToString('o')})
$finalDeadline=(Get-Date).AddMilliseconds($FinalQueryWaitMs+2000);$finalResponse=$null
while((Get-Date) -lt $finalDeadline){
    $finalResponse=Read-Sec215Json -Path $finalResponsePath
    if($null -ne $finalResponse){break}
    Start-Sleep -Milliseconds 100
}
$finalIncompleteReason=$null
if($null -eq $finalResponse){$finalIncompleteReason='final response missing/timeout'}
elseif($finalResponse.finalEventValid -ne $true){$finalIncompleteReason='final response not valid'}
$endTime=Get-Date;$finalDump=@(DumpSnapshot);$finalDumpInvalid=@($finalDump|Where-Object{-not $_.valid});$finalNewDump=@($finalDump|ForEach-Object{$_.files}|Where-Object{$_ -and $_.path -notin $baseDumpPaths});$finalQueue=Get-QueueSnapshot;$finalNewQueue=@($finalQueue.entries|Where-Object{$_.name -notin $baseQueueNames});$finalQueueValid=($finalQueue.valid -and $finalNewQueue.Count -eq 0);$finalDumpValid=($finalDumpInvalid.Count -eq 0 -and $finalNewDump.Count -eq 0)
Save 'final-queue-status.json' @{at=(Get-Date).ToString('o');queue=$finalQueue;newEntries=$finalNewQueue;valid=$finalQueueValid}
Save 'final-dump-status.json' @{at=(Get-Date).ToString('o');dumps=$finalDump;newDumps=$finalNewDump;invalid=$finalDumpInvalid;valid=$finalDumpValid}
$finalQueryPath=Join-Path $round 'FINAL_EVENT_QUERY.json';$finalStatePath=Join-Path $round 'FINAL_EVENT_STATE.json'
$finalState=$null;$finalizeError=$null
if($null -ne $finalResponse){
    try{
        & (Join-Path $coreRoot 'Finalize-Sec215State.ps1') -FinalResponsePath $finalResponsePath -OutDir $round -CleanupScriptPath (Join-Path $PSScriptRoot 'Finalize-Cleanup.ps1') -QueueDumpCutoff $endTime.ToString('o') -AttributionValid $true -FinalQueryPath $finalQueryPath -FinalStatePath $finalStatePath | Out-Null
        $finalState=Read-Sec215Json -Path $finalStatePath
    }catch{$finalizeError=$_.Exception.Message}
}
if($null -eq $finalState){
    # Fail-closed final state when final response/finalize is unavailable.
    $cleanup=Read-Sec215Json -Path (Join-Path $round 'event-session-cleanup.json')
    $finalState=[ordered]@{schemaVersion=1;at=(Get-Date).ToString('o');finalEventQueryPath=$finalQueryPath;finalEventQueryBytes=$null;finalEventQuerySha256=$null;finalEventValid=$false;finalEventCoverage='incomplete';finalCoverageHigh=$null;maxMatchedId=$null;attributionValid=$false;acceptanceValid=$false;completionStatus='NC';workerTerminated=if($cleanup){[bool]$cleanup.workerTerminated}else{$false};workerJobTerminated=if($cleanup){[bool]$cleanup.workerJobTerminated}else{$false};queryChildResidual=if($cleanup){[bool]$cleanup.queryChildResidual}else{$true};queryChildPids=if($cleanup){@($cleanup.queryChildPids)}else{@()};cleanupAt=if($cleanup){$cleanup.at}else{$null};cleanupError=$finalizeError;queueDumpCutoff=$endTime.ToString('o');finalEventIncompleteReason=$finalIncompleteReason}
    SaveJson 'FINAL_EVENT_STATE.json' $finalState
}
$finalQueueValid=($finalQueueValid -and $finalState.acceptanceValid -ne $false)
$wrapperExit=$null;$wrapperHandleLost=$false;try{$wrapperExit=if($wrapper.HasExited){$wrapper.ExitCode}else{$null}}catch{$wrapperHandleLost=$true;$observError=$_.Exception.Message}
$still=@($tracked.Values|Where-Object{-not $_.done});$exitValid=($tracked.Count -gt 0 -and $still.Count -eq 0 -and -not $observError -and $wrapperHandleValid -and -not $wrapperHandleLost)
$finalStatus=Read-Sec215Json -Path $statusPath
$endCutWorkerSeq=if($endStatus -and $null -ne $endStatus.querySeq){[int]$endStatus.querySeq}else{$null}
$finalWorkerSeq=if($finalStatus -and $null -ne $finalStatus.querySeq){[int]$finalStatus.querySeq}else{$null}
$end=[ordered]@{at=$endTime.ToString('o');start=$start;elapsedSeconds=($endTime-[datetime]$start).TotalSeconds;endCutWorkerSeq=$endCutWorkerSeq;finalWorkerSeq=$finalWorkerSeq;lastWorkerSeq=$endCutWorkerSeq;finalWorkerState=if($finalStatus){[string]$finalStatus.lastQueryState}else{$null};periodicQueryCount=if($finalStatus){[int]$finalStatus.periodicQueryCount}else{$null};endCutWorkerQueryAt=if($endStatus){$endStatus.queryCompletedAt}else{$null};finalWorkerQueryAt=if($finalStatus){$finalStatus.queryCompletedAt}else{$null};wrapperPid=$wrapper.Id;wrapperExit=$wrapperExit;wrapperHandleValid=$wrapperHandleValid;wrapperHandleLost=$wrapperHandleLost;exits=@($exitRows.ToArray());qtProcessCountObserved=$tracked.Count;child='N/A when no second Qt observed;not inferred exit0';exitCaptureValid=$exitValid;observerError=$observError;eventObservationValid=$eventValid;eventInfrastructureDegraded=$script:eventInfrastructureDegraded;degradedReasons=@($script:degradedReasons.ToArray());actionGateMode=$ActionGateMode;eventQueryMode='scheduled-incremental';workerPid=$workerPid;workerSessionPid=$session.Id;workerSessionHandleValid=$sessionHandleValid;workerReadyAt=if($sessionStart){$sessionStart.readyAt}else{$null};jobAssigned=if($sessionStart){$sessionStart.jobAssigned}else{$null};assignMode=if($sessionStart){$sessionStart.assignMode}else{$null};consumerSetVerified=$script:consumerSetVerified;finalEventValid=[bool]$finalState.finalEventValid;finalEventCoverage=$finalState.finalEventCoverage;finalCoverageHigh=$finalState.finalCoverageHigh;maxMatchedId=$finalState.maxMatchedId;finalEventIncompleteReason=$finalIncompleteReason;finalEventQueryPath=$finalState.finalEventQueryPath;finalEventQueryBytes=$finalState.finalEventQueryBytes;finalEventQuerySha256=$finalState.finalEventQuerySha256;finalEventStatePath=(Join-Path $round 'FINAL_EVENT_STATE.json');finalEventStateBytes=(Get-Item -LiteralPath (Join-Path $round 'FINAL_EVENT_STATE.json')).Length;finalEventStateSha256=(Get-FileHash -LiteralPath (Join-Path $round 'FINAL_EVENT_STATE.json') -Algorithm SHA256).Hash;acceptanceValid=[bool]$finalState.acceptanceValid;completionStatus=$finalState.completionStatus;workerTerminated=[bool]$finalState.workerTerminated;workerJobTerminated=[bool]$finalState.workerJobTerminated;queryChildResidual=[bool]$finalState.queryChildResidual;queryChildPids=@($finalState.queryChildPids);lateWriteDetected=$false;attributionValid=[bool]$finalState.attributionValid;finalQueueValid=$finalQueueValid;finalDumpValid=$finalDumpValid;finalNewQueue=$finalNewQueue;finalNewDump=$finalNewDump;finalQueue=$finalQueue;finalDump=$finalDump;events=@($eventRows.Values);dumpPost=$finalDump;newDumps=$finalNewDump;resourceSamples=$count;maxSampleGapMs=if($gaps.Count){($gaps|Measure-Object -Maximum).Maximum}else{$null};activeBuildSeen=$activeBuildSeen;otherQtSeen=$otherQtSeen;gateStopped=$gateStopped;strictZeroBuild=$true;capRootPolicy='identity only; strict zero-build';stopFileName=$StopFileName;stopMarkerPaths=$stopMarkerPaths;forwardedI47Args=$I47PerfWaitArgs;processPollMs=$ProcessPollMs;lastWorkerQueryAt=if($endStatus){$endStatus.queryCompletedAt}else{$null};eventQueryStatusPath=$statusPath;layoutAfterSha=(Get-FileHash -LiteralPath (Join-Path $round 'layout.ini')).Hash;remainingQt=@(Get-CimInstance Win32_Process -Filter "Name='QtFeatureManual.exe'"|Select-Object ProcessId,ParentProcessId,CommandLine)}
SaveJson 'end.json' $end
Write-Output ('OBSERVER_END '+$RoundName+' wrapperExit='+$wrapperExit+' qtExits='+(@($exitRows.ToArray())|ConvertTo-Json -Compress)+' events='+$eventRows.Count+' newDumps='+$finalNewDump.Count+' acceptance='+$finalState.acceptanceValid+' observerError='+$observError)
