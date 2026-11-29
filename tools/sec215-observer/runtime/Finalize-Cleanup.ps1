param(
    [Parameter(Mandatory=$true)][string]$FinalResponsePath,
    [Parameter(Mandatory=$true)][string]$OutPath,
    [int]$WorkerStopGraceMs=5000
)
$ErrorActionPreference='Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'Sec215.Common.ps1')
$round=Split-Path -Parent ([IO.Path]::GetFullPath($FinalResponsePath))
$stopPath=Join-Path $round 'event-worker-stop.json'
if(-not(Test-Path -LiteralPath $stopPath)){
    Write-Sec215AtomicJson -Path $stopPath -Value ([ordered]@{schemaVersion=1;at=Get-Sec215UtcNow;reason='finalize cleanup';source='Finalize-Cleanup'})
}
$cleanupPath=Join-Path $round 'event-session-cleanup.json'
$deadline=(Get-Date).AddMilliseconds([Math]::Max(2000,$WorkerStopGraceMs+5000))
while(-not(Test-Path -LiteralPath $cleanupPath) -and (Get-Date) -lt $deadline){Start-Sleep -Milliseconds 100}
$cleanup=Read-Sec215Json -Path $cleanupPath
if($null -eq $cleanup){
    $worker=Read-Sec215Json -Path (Join-Path $round 'event-worker-start.json')
    $active=Read-Sec215Json -Path (Join-Path $round 'event-query-child-active.json')
    $pids=@()
    if($active -and $active.pid){$pids+=[int]$active.pid}
    $result=[ordered]@{
        schemaVersion=1;at=Get-Sec215UtcNow;cleanupExecuted=$false;
        workerTerminated=$false;workerJobTerminated=$false;queryChildResidual=$true;queryChildPids=@($pids);
        activeQueryPid=if($active){$active.pid}else{$null};
        workerPid=if($worker -and $worker.identity){$worker.identity.pid}else{$null};
        exitChildCleanupOk=$null;error='session cleanup missing: '+$cleanupPath
    }
}else{
    $result=[ordered]@{
        schemaVersion=1;at=if($cleanup.at){$cleanup.at}else{Get-Sec215UtcNow};cleanupExecuted=$true;
        workerTerminated=[bool]$cleanup.workerTerminated;workerJobTerminated=[bool]$cleanup.workerJobTerminated;
        queryChildResidual=[bool]$cleanup.queryChildResidual;queryChildPids=@($cleanup.queryChildPids);
        activeQueryPid=$cleanup.activeQueryPid;workerPid=$cleanup.workerPid;
        exitChildCleanupOk=$cleanup.exitChildCleanupOk;assignMode=$cleanup.assignMode;
        workerExitPath=$cleanup.workerExitPath;error=$cleanup.error
    }
}
$result['finalResponsePath']=[IO.Path]::GetFullPath($FinalResponsePath)
$result['stopPath']=$stopPath
$result['sessionCleanupPath']=$cleanupPath
Write-Sec215AtomicJson -Path $OutPath -Value $result
Write-Output ('SEC215_CLEANUP ' + $OutPath)
