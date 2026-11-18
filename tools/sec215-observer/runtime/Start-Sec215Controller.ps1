param(
    [Parameter(Mandatory=$true)][string]$ParametersPath,
    [Parameter(Mandatory=$true)][string]$OuterScript,
    [string]$PwshPath=(Get-Command pwsh -ErrorAction Stop).Source
)
$ErrorActionPreference='Stop'
if(-not(Test-Path -LiteralPath $ParametersPath -PathType Leaf)){throw 'controller parameters missing'}
if(-not(Test-Path -LiteralPath $OuterScript -PathType Leaf)){throw 'outer script missing'}
$parameters=Get-Content -LiteralPath $ParametersPath -Raw -Encoding UTF8|ConvertFrom-Json -AsHashtable
if($null -eq $parameters){throw 'controller parameters unreadable'}
$obsolete=@($parameters.Keys|Where-Object{$_ -match '^(EventQueryGapStopMs|MaxEventQueryGapMs)$'})
if($obsolete.Count){throw ('obsolete SEC215 parameter: '+($obsolete -join ', '))}
$required=@('ObserverScript','ObserverScriptSha','RoundName','Exe','ExpectedSha','Head','Launcher','BasePath','CapRoot','WindowStart','BusinessStop','HardEnd')
foreach($name in $required){
    if(-not $parameters.ContainsKey($name)){throw ('controller parameter missing: '+$name)}
    if($null -eq $parameters[$name] -or [string]::IsNullOrWhiteSpace([string]$parameters[$name])){throw ('controller parameter empty: '+$name)}
}
if([string]::IsNullOrWhiteSpace([string]$parameters['BasePath']) -or -not[IO.Path]::IsPathRooted([string]$parameters['BasePath'])){throw 'invalid base path'}
$base=[IO.Path]::GetFullPath([string]$parameters['BasePath']).Replace('\','/')
$round=Join-Path $base ([string]$parameters['RoundName'])
if(-not(Test-Path -LiteralPath $base -PathType Container)){throw 'base directory missing'}
if(Test-Path -LiteralPath $round){throw 'fresh directory required'}
$preRows=@(Get-CimInstance Win32_Process|Select-Object ProcessId,ParentProcessId,Name,CreationDate,CommandLine)
$preQt=@($preRows|Where-Object Name -eq 'QtFeatureManual.exe')
$buildNames=@('cmake.exe','msbuild.exe','cl.exe','nvcc.exe','link.exe','ninja.exe','ctest.exe','vcbuild.exe')
$preBuild=@($preRows|Where-Object{$_.Name -in $buildNames})
$preWorker=@($preRows|Where-Object{$_.Name -eq 'pwsh.exe' -and $_.CommandLine -and ($_.CommandLine.Contains('event-worker.ps1') -or $_.CommandLine.Contains('Start-Sec215WorkerSession.ps1'))})
if($preQt.Count -or $preBuild.Count -or $preWorker.Count){throw 'preflight process conflict: Qt/build/worker non-zero'}
$controllerRoot=Join-Path $base ('CONTROLLER_'+[string]$parameters['RoundName'])
if(Test-Path -LiteralPath $controllerRoot){throw 'controller directory already exists'}
New-Item -ItemType Directory -Path $controllerRoot -ErrorAction Stop|Out-Null
$stdoutPath=Join-Path $controllerRoot 'outer-host.stdout.log'
$stderrPath=Join-Path $controllerRoot 'outer-host.stderr.log'
$args=@('-NoProfile','-File',$OuterScript)
foreach($key in @($parameters.Keys|Sort-Object)){
    $value=$parameters[$key]
    if($null -eq $value){continue}
    $args+=@(('-'+$key),[string]$value)
}
$si=[Diagnostics.ProcessStartInfo]::new()
$si.FileName=$PwshPath
$si.UseShellExecute=$false
$si.CreateNoWindow=$true
$si.RedirectStandardOutput=$true
$si.RedirectStandardError=$true
foreach($a in $args){$si.ArgumentList.Add([string]$a)}
$outer=$null
try{
    $outer=[Diagnostics.Process]::Start($si)
    if(-not $outer){throw 'outer start failed'}
    [void]$outer.Handle
}catch{
    $at=(Get-Date).ToString('o')
    @{at=$at;error=$_.Exception.Message;notProduct=$true}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $controllerRoot 'CONTROLLER_START_FAILED.json') -Encoding utf8
    throw
}
$identity=[ordered]@{at=(Get-Date).ToString('o');outerPid=$outer.Id;outerCreated=$outer.StartTime.ToString('o');command=$si.FileName;arguments=@($si.ArgumentList);notProduct=$true;noInput=$true;parametersPath=[IO.Path]::GetFullPath($ParametersPath);controllerScriptSha=(Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash;outerScriptSha=(Get-FileHash -LiteralPath $OuterScript -Algorithm SHA256).Hash}
$identity|ConvertTo-Json -Depth 12|Set-Content -LiteralPath (Join-Path $base 'LAUNCH_CONTROLLER_IDENTITY.json') -Encoding utf8
$stdoutTask=$outer.StandardOutput.ReadToEndAsync()
$stderrTask=$outer.StandardError.ReadToEndAsync()
$outer.WaitForExit()
[IO.File]::WriteAllText($stdoutPath,$stdoutTask.Result,[Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText($stderrPath,$stderrTask.Result,[Text.UTF8Encoding]::new($false))
$exit=[ordered]@{at=(Get-Date).ToString('o');outerPid=$outer.Id;exit=$outer.ExitCode;exitTime=$outer.ExitTime.ToString('o');stdout=$stdoutPath;stderr=$stderrPath;notProduct=$true}
$exit|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $controllerRoot 'CONTROLLER_EXIT.json') -Encoding utf8
Write-Output ('SEC215_CONTROLLER outerExit='+$outer.ExitCode+' round='+$round)
exit $outer.ExitCode
