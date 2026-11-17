param(
    [Parameter(Mandatory=$true)][string]$FinalResponsePath,
    [Parameter(Mandatory=$true)][string]$OutDir,
    [string]$CleanupScriptPath = '',
    [string]$CleanupResultPath = '',
    [string]$ActionLedgerPath = '',
    [string]$QueueDumpCutoff = '',
    [string]$AttributionValid = 'true',
    [string]$FinalQueryPath = '',
    [string]$FinalStatePath = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
$attributionValidBool = ($AttributionValid -match '^(?i:true|1)$')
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
    attributionValid = $attributionValidBool
    queueDumpCutoff = $QueueDumpCutoff
}
Write-Sec215AtomicJson -Path $FinalQueryPath -Value $queryFreeze

$cleanup = [ordered]@{ schemaVersion=1; at=Get-Sec215UtcNow; workerTerminated=$false; workerJobTerminated=$false; queryChildResidual=$true; queryChildPids=@(); error=$null; cleanupExecuted=$false }
try {
    if (-not [string]::IsNullOrWhiteSpace($CleanupResultPath)) {
        $cleanupJson = Read-Sec215Json -Path $CleanupResultPath
        if ($null -eq $cleanupJson) { throw ('cleanup result missing/unreadable: ' + $CleanupResultPath) }
        $cleanup.cleanupExecuted = $true
        $cleanup.at = $cleanupJson.at
        $cleanup.workerTerminated = [bool]$cleanupJson.workerTerminated
        $cleanup.workerJobTerminated = [bool]$cleanupJson.workerJobTerminated
        $cleanup.queryChildResidual = [bool]$cleanupJson.queryChildResidual
        $cleanup.queryChildPids = @($cleanupJson.queryChildPids)
        $cleanup.error = $cleanupJson.error
    } elseif (-not [string]::IsNullOrWhiteSpace($CleanupScriptPath)) {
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
        $cleanup.error = 'cleanup script/result not supplied; residual unknown'
    }
} catch {
    $cleanup.workerTerminated = $false
    $cleanup.workerJobTerminated = $false
    $cleanup.queryChildResidual = $true
    $cleanup.error = $_.Exception.Message
}

$ledgerSupplied = -not [string]::IsNullOrWhiteSpace($ActionLedgerPath)
$actionsTotal = $null
$actionsCompleted = $null
$actionsFailed = $null
$actionsComplete = $false
$ledgerSha = $null
$ledgerError = $null
if ($ledgerSupplied) {
    $ledgerSha = if (Test-Path -LiteralPath $ActionLedgerPath -PathType Leaf) { (Get-FileHash -LiteralPath $ActionLedgerPath -Algorithm SHA256).Hash } else { $null }
    $ledger = Read-Sec215Json -Path $ActionLedgerPath
    if ($null -eq $ledger) {
        $ledgerError = 'action ledger missing/unreadable'
        $actionsComplete = $false
    } else {
        $actionsTotal = [int]$ledger.total
        $actionsCompleted = [int]$ledger.successCount
        $actionsFailed = [int]$ledger.failedCount
        $ledgerClaimsComplete = [bool]$ledger.actionsComplete
        $entries = @($ledger.entries)
        $entryIntents = @($entries | ForEach-Object { [string]$_.intentId } | Where-Object { $_ } | Select-Object -Unique)
        $entryResultPaths = @($entries | ForEach-Object { [string]$_.resultPath } | Where-Object { $_ } | Select-Object -Unique)
        $allEntriesSuccess = ($entries.Count -gt 0 -and @($entries | Where-Object { $_.success -ne $true }).Count -eq 0)
        $computedComplete = ($actionsTotal -eq 27 -and $actionsCompleted -eq 27 -and $actionsFailed -eq 0 -and
            $entries.Count -eq 27 -and $entryIntents.Count -eq 27 -and $entryResultPaths.Count -eq 27 -and $allEntriesSuccess)
        if ($actionsTotal -ne 27) { $ledgerError = 'action ledger total != 27' }
        if ($actionsCompleted + $actionsFailed -ne $actionsTotal) { $ledgerError = 'action ledger counts inconsistent' }
        if ($ledgerClaimsComplete -and -not $computedComplete) { $ledgerError = 'ledger claims actionsComplete but entries/counts do not prove 27/27 unique' }
        if ((-not $ledgerClaimsComplete) -and $computedComplete) { $ledgerError = 'ledger actionsComplete=false despite 27/27 counts; fail-closed' }
        $actionsComplete = ($ledgerClaimsComplete -and $computedComplete)
        if ($ledgerError) { $actionsComplete = $false }
    }
}

$finalEventValid = [bool]$response.finalEventValid
$oldAcceptance = ($finalEventValid -and $attributionValidBool -and $cleanup.workerTerminated -eq $true -and $cleanup.workerJobTerminated -eq $true -and $cleanup.queryChildResidual -eq $false)
$businessRoundValid = if ($ledgerSupplied) { [bool]($actionsComplete -and $finalEventValid -and $attributionValidBool) } else { $true }
$acceptance = ($oldAcceptance -and $businessRoundValid)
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
    attributionValid = $attributionValidBool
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
if ($ledgerSupplied) {
    $state['actionLedgerPath'] = if (Test-Path -LiteralPath $ActionLedgerPath -PathType Leaf) { (Resolve-Path -LiteralPath $ActionLedgerPath).Path } else { $ActionLedgerPath }
    $state['actionLedgerSha256'] = $ledgerSha
    $state['actionsTotal'] = $actionsTotal
    $state['actionsCompleted'] = $actionsCompleted
    $state['actionsFailed'] = $actionsFailed
    $state['actionsComplete'] = $actionsComplete
    $state['businessRoundValid'] = $businessRoundValid
    $state['ledgerError'] = $ledgerError
    $state['acceptanceValid'] = $acceptance
    $state['completionStatus'] = $completion
}
Write-Sec215AtomicJson -Path $FinalStatePath -Value $state
Write-Output ('SEC215_FINAL_STATE ' + $FinalStatePath)
