param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [Parameter(Mandatory=$true)][string]$IntentId,
    [string]$StatusPath = '',
    [string]$EventsPath = '',
    [string]$HardEvidencePath = '',
    [string]$OutPath = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
if ([string]::IsNullOrWhiteSpace($StatusPath)) { $StatusPath = Join-Path $RoundPath 'event-query-status.json' }
if ([string]::IsNullOrWhiteSpace($EventsPath)) { $EventsPath = Join-Path $RoundPath 'event-events.ndjson' }
if ([string]::IsNullOrWhiteSpace($HardEvidencePath)) { $HardEvidencePath = Join-Path $RoundPath 'hard-evidence.json' }
if ([string]::IsNullOrWhiteSpace($OutPath)) { $OutPath = Join-Path $RoundPath ('action-gate-' + $IntentId + '.json') }
$reasons = New-Object System.Collections.Generic.List[string]
$realEvent = $false
$status = $null
if (Test-Path -LiteralPath $StatusPath -PathType Leaf) {
    try { $status = Read-Sec215Json -Path $StatusPath } catch { $reasons.Add('status_unreadable') }
    if ($null -eq $status) { $reasons.Add('status_unreadable') }
} else { $reasons.Add('no_status') }

if (Test-Path -LiteralPath $EventsPath -PathType Leaf) {
    try {
        foreach ($line in @(Get-Content -LiteralPath $EventsPath -Encoding UTF8)) {
            if ([string]::IsNullOrWhiteSpace($line)) { continue }
            $realEvent = $true
            break
        }
    } catch { $reasons.Add('event_events_unreadable') }
}
if ($status) {
    if ([int]$status.newEventsTotal -gt 0 -or $status.pendingAttribution -eq $true) { $realEvent = $true }
    if ($status.valid -eq $false) { $reasons.Add('event query invalid') }
    if ($status.eventPublishValid -eq $false) { $reasons.Add('publish failed') }
    if ($status.queryCompletedAt) {
        try {
            $age = ([datetimeoffset]::UtcNow - [datetimeoffset]$status.queryCompletedAt).TotalMilliseconds
            if ($age -gt 45000) { $reasons.Add('event query stale') }
        } catch { $reasons.Add('event.completedAt invalid timestamp') }
    } else { $reasons.Add('event.completedAt invalid timestamp') }
}
if (Test-Path -LiteralPath $HardEvidencePath -PathType Leaf) {
    $hard = Read-Sec215Json -Path $HardEvidencePath
    if ($null -eq $hard) { $reasons.Add('hard evidence unreadable') }
    else {
        $numericFields = @('buildCount','ownQt','otherQt','resourceAgeMs')
        $boolFields = @('identityOk','stopMarkerPresent')
        $parsed = @{}
        foreach ($field in @($numericFields + $boolFields)) {
            $prop = $hard.PSObject.Properties[$field]
            if ($null -eq $prop -or $null -eq $prop.Value -or ([string]$prop.Value).Length -eq 0) {
                $reasons.Add('hard evidence field missing/null: ' + $field)
                continue
            }
            if ($field -in $numericFields) {
                try { $parsed[$field] = [int64]$prop.Value } catch { $reasons.Add('hard evidence field invalid: ' + $field) }
            } elseif ($field -in $boolFields) {
                if ($prop.Value -is [bool]) { $parsed[$field] = [bool]$prop.Value } else { $reasons.Add('hard evidence field invalid: ' + $field) }
            }
        }
        if ($parsed.ContainsKey('buildCount') -and $parsed['buildCount'] -gt 0) { $reasons.Add('new process snapshot build count ' + $parsed['buildCount']) }
        if ($parsed.ContainsKey('ownQt') -and $parsed['ownQt'] -ne 1) { $reasons.Add('own Qt count ' + $parsed['ownQt'] + ' (expected 1)') }
        if ($parsed.ContainsKey('otherQt') -and $parsed['otherQt'] -gt 0) { $reasons.Add('unknown external Qt count ' + $parsed['otherQt']) }
        if ($parsed.ContainsKey('resourceAgeMs') -and $parsed['resourceAgeMs'] -gt 2000) { $reasons.Add('resource sample gap ' + $parsed['resourceAgeMs'] + 'ms') }
        if ($parsed.ContainsKey('identityOk') -and $parsed['identityOk'] -eq $false) { $reasons.Add('start scope identity mismatch') }
        if ($parsed.ContainsKey('stopMarkerPresent') -and $parsed['stopMarkerPresent'] -eq $true) { $reasons.Add('STOP/terminal present') }
    }
} else {
    $reasons.Add('hard evidence missing: ' + $HardEvidencePath)
}
$result = Get-Sec215GateResult -Reasons @($reasons.ToArray()) -RealEventVisible $realEvent
$result['intentId'] = $IntentId
$result['at'] = Get-Sec215UtcNow
$result['statusPath'] = $StatusPath
$result['eventsPath'] = $EventsPath
Write-Sec215AtomicJson -Path $OutPath -Value $result
Write-Output ($result | ConvertTo-Json -Depth 10 -Compress)
