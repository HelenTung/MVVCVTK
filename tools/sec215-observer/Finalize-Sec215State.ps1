param(
    [Parameter(Mandatory=$true)][string]$FinalResponsePath,
    [Parameter(Mandatory=$true)][string]$OutDir,
    [string]$CleanupScriptPath = '',
    [string]$QueueDumpCutoff = '',
    [bool]$AttributionValid = $true,
    [string]$FinalQueryPath = '',
    [string]$FinalStatePath = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
if (-not (Test-Path -LiteralPath $OutDir)) { New-Item -ItemType Directory -Force -Path $OutDir | Out-Null }
if ([string]::IsNullOrWhiteSpace($FinalQueryPath)) { $FinalQueryPath = Join-Path $OutDir 'FINAL_EVENT_QUERY.json' }
if ([string]::IsNullOrWhiteSpace($FinalStatePath)) { $FinalStatePath = Join-Path $OutDir 'FINAL_EVENT_STATE.json' }
$response = Read-Sec215Json -Path $FinalResponsePath
if ($null -eq $response) { throw 'final response missing/unreadable' }
$queryBytes = (Get-Item -LiteralPath $FinalResponsePath).Length
$querySha = (Get-FileHash -LiteralPath $FinalResponsePath -Algorithm SHA256).Hash
$queryFreeze = [ordered]@{
    schemaVersion = 1
    provisional = $true
    at = Get-Sec215UtcNow
    finalResponsePath = (Resolve-Path -LiteralPath $FinalResponsePath).Path
    finalResponseBytes = $queryBytes
    finalResponseSha256 = $querySha
    endCut = $response.endCut
    finalEventValid = [bool]$response.finalEventValid
    finalCoverageHigh = $response.finalCoverageHigh
    maxMatchedId = $response.maxMatchedId
    query = $response.query
    eventCount = $response.eventCount
    postEndCutCount = $response.postEndCutCount
    attributionValid = $AttributionValid
    queueDumpCutoff = $QueueDumpCutoff
}
Write-Sec215AtomicJson -Path $FinalQueryPath -Value $queryFreeze

$cleanup = [ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; workerTerminated=$false; workerJobTerminated=$false; queryChildResidual=$true; queryChildPids=@(); error=$null; cleanupExecuted=$false }
try {
    if (-not [string]::IsNullOrWhiteSpace($CleanupScriptPath)) {
        $cleanupOut = Join-Path $OutDir 'cleanup-result.json'
        & $CleanupScriptPath -FinalResponsePath $FinalResponsePath -OutPath $cleanupOut
        $cleanupJson = Read-Sec215Json -Path $cleanupOut
        if ($null -eq $cleanupJson) { throw 'cleanup result missing' }
        $cleanup.cleanupExecuted = $true
        $cleanup.at = $cleanupJson.at
        $cleanup.workerTerminated = [bool]$cleanupJson.workerTerminated
        $cleanup.workerJobTerminated = [bool]$cleanupJson.workerJobTerminated
        $cleanup.queryChildResidual = [bool]$cleanupJson.queryChildResidual
        $cleanup.queryChildPids = @($cleanupJson.queryChildPids)
        $cleanup.error = $cleanupJson.error
    } else {
        $cleanup.error = 'cleanup script not supplied; residual unknown'
    }
} catch {
    $cleanup.workerTerminated = $false
    $cleanup.workerJobTerminated = $false
    $cleanup.queryChildResidual = $true
    $cleanup.error = $_.Exception.Message
}

$finalEventValid = [bool]$response.finalEventValid
$acceptance = ($finalEventValid -and $AttributionValid -and $cleanup.workerTerminated -eq $true -and $cleanup.workerJobTerminated -eq $true -and $cleanup.queryChildResidual -eq $false)
$completion = if ($acceptance) { 'complete' } else { 'NC' }
$state = [ordered]@{
    schemaVersion = 1
    at = Get-Sec215UtcNow
    finalEventQueryPath = (Resolve-Path -LiteralPath $FinalQueryPath).Path
    finalEventQueryBytes = (Get-Item -LiteralPath $FinalQueryPath).Length
    finalEventQuerySha256 = (Get-FileHash -LiteralPath $FinalQueryPath -Algorithm SHA256).Hash
    finalEventValid = $finalEventValid
    finalEventCoverage = if ($finalEventValid) { 'complete' } else { 'incomplete' }
    finalCoverageHigh = $response.finalCoverageHigh
    maxMatchedId = $response.maxMatchedId
    attributionValid = $AttributionValid
    acceptanceValid = $acceptance
    completionStatus = $completion
    workerTerminated = [bool]$cleanup.workerTerminated
    workerJobTerminated = [bool]$cleanup.workerJobTerminated
    queryChildResidual = [bool]$cleanup.queryChildResidual
    queryChildPids = @($cleanup.queryChildPids)
    cleanupAt = $cleanup.at
    cleanupError = $cleanup.error
    queueDumpCutoff = $QueueDumpCutoff
    finalResponsePath = (Resolve-Path -LiteralPath $FinalResponsePath).Path
    finalResponseBytes = $queryBytes
    finalResponseSha256 = $querySha
}
Write-Sec215AtomicJson -Path $FinalStatePath -Value $state
Write-Output ('SEC215_FINAL_STATE ' + $FinalStatePath)
