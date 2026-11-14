param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [Parameter(Mandatory = $true)][string]$OuterGatePath,
    [string]$OutPath = ''
)
$ErrorActionPreference = 'Stop'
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
function Parse-Time([string]$Text) {
    if ([string]::IsNullOrWhiteSpace($Text)) { return $null }
    try { return [datetimeoffset]$Text } catch { return $null }
}

$waitPath = Join-Path $RoundPath 'priority-wait-start.json'
$seenPath = Join-Path $RoundPath 'priority-ready-seen.json'
$startPath = Join-Path $RoundPath 'start.json'
$wait = Read-Json $waitPath
$seen = Read-Json $seenPath
$start = Read-Json $startPath
$outer = Read-Json $OuterGatePath
Add-Check 'evidence.priority_wait_start' ($null -ne $wait) $waitPath
Add-Check 'evidence.priority_ready_seen' ($null -ne $seen) $seenPath
Add-Check 'evidence.start_json' ($null -ne $start) $startPath
Add-Check 'evidence.outer_gate' ($null -ne $outer) $OuterGatePath

$waitAt = if ($wait) { Parse-Time ([string]$wait.at) } else { $null }
$waitWorkerReadyAt = if ($wait) { Parse-Time ([string]$wait.workerReadyAt) } else { $null }
$seenAt = if ($seen) { Parse-Time ([string]$seen.at) } else { $null }
$startAt = if ($start) { Parse-Time ([string]$start.at) } else { $null }
$startSeenAt = if ($start) { Parse-Time ([string]$start.priorityReadySeenAt) } else { $null }
$outerPriorityAt = if ($outer) { Parse-Time ([string]$outer.priorityReadyAt) } else { $null }
$outerWorkerAt = if ($outer) { Parse-Time ([string]$outer.workerReadyAt) } else { $null }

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
}
if ($null -ne $outer) {
    Add-Check 'outer.observer_priority_set' ($outer.observerPrioritySet -eq $true) ([string]$outer.observerPrioritySet)
    Add-Check 'outer.observer_priority_high' ([string]$outer.observerPriorityReadback -eq 'High') ([string]$outer.observerPriorityReadback)
    Add-Check 'outer.priority_after_worker_ready' ($null -ne $outerPriorityAt -and $null -ne $outerWorkerAt -and $outerPriorityAt -ge $outerWorkerAt) JSON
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
