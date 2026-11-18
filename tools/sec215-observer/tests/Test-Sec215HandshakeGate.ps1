param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [Parameter(Mandatory = $true)][string]$OuterGatePath,
    [string]$OutPath = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'Sec215.Common.ps1')
$checks = New-Object System.Collections.Generic.List[object]
$errors = New-Object System.Collections.Generic.List[string]
function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $errors.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}
function Read-Json([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    try { return Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json -ErrorAction Stop } catch { return $null }
}
function Parse-Time($Value) {
    return ConvertTo-Sec215UtcTicks $Value
}

$waitPath = Join-Path $RoundPath 'priority-wait-start.json'
$seenPath = Join-Path $RoundPath 'priority-ready-seen.json'
$startPath = Join-Path $RoundPath 'start.json'
$endPath = Join-Path $RoundPath 'end.json'
$endCutPath = Join-Path $RoundPath 'END_CUT.json'
$readbackPath = Join-Path $RoundPath 'priority-readback.json'
$statusPath = Join-Path $RoundPath 'event-query-status.json'
$wait = Read-Json $waitPath
$seen = Read-Json $seenPath
$start = Read-Json $startPath
$end = Read-Json $endPath
$endCut = Read-Json $endCutPath
$readback = Read-Json $readbackPath
$status = Read-Json $statusPath
$outer = Read-Json $OuterGatePath
Add-Check 'evidence.priority_wait_start' ($null -ne $wait) $waitPath
Add-Check 'evidence.priority_ready_seen' ($null -ne $seen) $seenPath
Add-Check 'evidence.start_json' ($null -ne $start) $startPath
Add-Check 'evidence.end_json' ($null -ne $end) $endPath
Add-Check 'evidence.end_cut' ($null -ne $endCut) $endCutPath
Add-Check 'evidence.priority_readback' ($null -ne $readback) $readbackPath
Add-Check 'evidence.event_status' ($null -ne $status) $statusPath
Add-Check 'evidence.outer_gate' ($null -ne $outer) $OuterGatePath

$waitAt = if ($wait) { Parse-Time $wait.at } else { $null }
$waitWorkerReadyAt = if ($wait) { Parse-Time $wait.workerReadyAt } else { $null }
$seenAt = if ($seen) { Parse-Time $seen.at } else { $null }
$startAt = if ($start) { Parse-Time $start.at } else { $null }
$startSeenAt = if ($start) { Parse-Time $start.priorityReadySeenAt } else { $null }
$outerPriorityAt = if ($outer) { Parse-Time $outer.priorityReadyAt } else { $null }
$outerWorkerAt = if ($outer) { Parse-Time $outer.workerReadyAt } else { $null }

if ($null -ne $wait) {
    Add-Check 'wait.has_budget' ([int]$wait.waitMs -gt 0) ([string]$wait.waitMs)
    Add-Check 'wait.worker_ready_at' ($null -ne $waitWorkerReadyAt) ([string]$wait.workerReadyAt)
    Add-Check 'wait.at_after_worker_ready' ($null -ne $waitAt -and $null -ne $waitWorkerReadyAt -and $waitAt -ge $waitWorkerReadyAt) JSON
}
if ($null -ne $seen -and $null -ne $outer) {
    Add-Check 'seen.observer_pid_matches_outer' ([int]$seen.observerPid -eq [int]$outer.observerPid) ([string]$seen.observerPid + ' vs ' + [string]$outer.observerPid)
    Add-Check 'seen.priority_high' ([string]$seen.priority -eq 'High') ([string]$seen.priority)
}
if ($null -ne $seen -and $null -ne $waitAt) {
    Add-Check 'seen.after_wait_start' ($null -ne $seenAt -and $seenAt -ge $waitAt) JSON
    Add-Check 'seen.wait_budget_matches' ([int]$seen.waitMs -eq [int]$wait.waitMs) ([string]$seen.waitMs + ' vs ' + [string]$wait.waitMs)
}
if ($null -ne $start) {
    Add-Check 'start.priority_before_qt' ($start.prioritySetBeforeQt -eq $true) ([string]$start.prioritySetBeforeQt)
    Add-Check 'start.priority_ready_seen_at' ($null -ne $startSeenAt) ([string]$start.priorityReadySeenAt)
    Add-Check 'start.after_priority_ready' ($null -ne $startAt -and $null -ne $startSeenAt -and $startAt -ge $startSeenAt) JSON
    Add-Check 'start.wrapper_pid' ($null -ne $start.wrapperPid) ([string]$start.wrapperPid)
    Add-Check 'start.wrapper_handle_valid' ($start.wrapperHandleValid -eq $true) ([string]$start.wrapperHandleValid)
    Add-Check 'start.worker_priority_readback' (-not [string]::IsNullOrWhiteSpace([string]$start.workerPriorityReadback) -and [string]$start.workerPriorityReadback -ne 'High') ([string]$start.workerPriorityReadback)
    Add-Check 'start.worker_session_priority_readback' (-not [string]::IsNullOrWhiteSpace([string]$start.workerSessionPriorityReadback) -and [string]$start.workerSessionPriorityReadback -ne 'High') ([string]$start.workerSessionPriorityReadback)
    Add-Check 'start.event_query_interval_ms' ([int]$start.eventQueryIntervalMs -ge 5000) ([string]$start.eventQueryIntervalMs)
    Add-Check 'start.first_query_seq_nonzero' ([int]$start.firstQuerySeq -gt 0) ([string]$start.firstQuerySeq)
    Add-Check 'start.status_stale_ms' ([int]$start.statusStaleMs -ge 45000) ([string]$start.statusStaleMs)
    Add-Check 'start.manifest_counts' ([int]$start.manifestCoreCount -gt 0 -and [int]$start.manifestRuntimeCount -gt 0) ([string]$start.manifestCoreCount + '/' + [string]$start.manifestRuntimeCount)
}
if ($null -ne $readback) {
    $readbackAt = Parse-Time $readback.at
    Add-Check 'readback.worker_priority_readback' (-not [string]::IsNullOrWhiteSpace([string]$readback.workerPriority) -and [string]$readback.workerPriority -ne 'High') ([string]$readback.workerPriority)
    Add-Check 'readback.worker_session_priority_readback' (-not [string]::IsNullOrWhiteSpace([string]$readback.sessionPriority) -and [string]$readback.sessionPriority -ne 'High') ([string]$readback.sessionPriority)
    Add-Check 'readback.at_before_outer_priority' ($null -ne $readbackAt -and $null -ne $outerPriorityAt -and $readbackAt -le $outerPriorityAt) JSON
}
if ($null -ne $status -and $null -ne $start) {
    Add-Check 'status.periodic_query_count' ([int]$status.periodicQueryCount -ge 1) ([string]$status.periodicQueryCount)
    Add-Check 'status.query_after_first' ([int]$status.querySeq -gt [int]$start.firstQuerySeq) ([string]$status.querySeq + ' vs ' + [string]$start.firstQuerySeq)
    Add-Check 'status.last_query_state_final' ([string]$status.lastQueryState -eq 'final') ([string]$status.lastQueryState)
}
if ($null -ne $outer) {
    Add-Check 'outer.observer_priority_set' ($outer.observerPrioritySet -eq $true) ([string]$outer.observerPrioritySet)
    Add-Check 'outer.observer_priority_high' ([string]$outer.observerPriorityReadback -eq 'High') ([string]$outer.observerPriorityReadback)
    Add-Check 'outer.observer_identity_recorded' ($null -ne $outer.observerIdentity -and [int]$outer.observerIdentity.pid -eq [int]$outer.observerPid -and -not [string]::IsNullOrWhiteSpace([string]$outer.observerIdentity.executablePath)) ([string]$outer.observerPid)
    Add-Check 'outer.observer_priority_before' (-not [string]::IsNullOrWhiteSpace([string]$outer.observerPriorityBefore) -and [string]$outer.observerPriorityBefore -ne 'High') ([string]$outer.observerPriorityBefore)
    Add-Check 'outer.worker_priority_readback' (-not [string]::IsNullOrWhiteSpace([string]$outer.workerPriorityReadback) -and [string]$outer.workerPriorityReadback -ne 'High') ([string]$outer.workerPriorityReadback)
    Add-Check 'outer.worker_session_priority_readback' (-not [string]::IsNullOrWhiteSpace([string]$outer.workerSessionPriorityReadback) -and [string]$outer.workerSessionPriorityReadback -ne 'High') ([string]$outer.workerSessionPriorityReadback)
    Add-Check 'outer.priority_after_worker_ready' ($null -ne $outerPriorityAt -and $null -ne $outerWorkerAt -and $outerPriorityAt -ge $outerWorkerAt) JSON
}
if ($null -ne $end) {
    Add-Check 'end.acceptance_valid' ($end.acceptanceValid -eq $true) ([string]$end.acceptanceValid)
    Add-Check 'end.exit_capture_valid' ($end.exitCaptureValid -eq $true) ([string]$end.exitCaptureValid)
    Add-Check 'end.no_query_child_residual' ($end.queryChildResidual -eq $false) ([string]$end.queryChildResidual)
    Add-Check 'end.end_cut_seq_matches_cut' ($null -ne $endCut -and [int]$end.endCutWorkerSeq -eq [int]$endCut.lastWorkerSeq) ([string]$end.endCutWorkerSeq + ' vs ' + [string]$endCut.lastWorkerSeq)
    Add-Check 'end.final_seq_matches_status' ($null -ne $status -and [int]$end.finalWorkerSeq -eq [int]$status.querySeq) ([string]$end.finalWorkerSeq + ' vs ' + [string]$status.querySeq)
    Add-Check 'end.final_after_cut' ([int]$end.finalWorkerSeq -gt [int]$end.endCutWorkerSeq) ([string]$end.finalWorkerSeq + ' vs ' + [string]$end.endCutWorkerSeq)
    Add-Check 'end.end_cut_after_first' ($null -ne $start -and [int]$end.endCutWorkerSeq -gt [int]$start.firstQuerySeq) ([string]$end.endCutWorkerSeq + ' vs ' + [string]$start.firstQuerySeq)
    Add-Check 'end.last_worker_seq_alias' ([int]$end.lastWorkerSeq -eq [int]$end.endCutWorkerSeq) ([string]$end.lastWorkerSeq)
}

$pass = ($errors.Count -eq 0)
$result = [ordered]@{
    schemaVersion = 1
    at = [DateTime]::UtcNow.ToString('o')
    roundPath = $RoundPath
    outerGatePath = $OuterGatePath
    pass = $pass
    errors = @($errors.ToArray())
    checks = @($checks.ToArray())
}
if ($OutPath) {
    $dir = Split-Path -Parent $OutPath
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $result | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $OutPath -Encoding UTF8
    Write-Output ('SEC215_HANDSHAKE_GATE ' + $OutPath)
}
if (-not $pass) { exit 1 }
exit 0
