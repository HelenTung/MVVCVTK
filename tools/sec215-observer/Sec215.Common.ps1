$ErrorActionPreference = 'Stop'

function Get-Sec215UtcNow { [DateTime]::UtcNow.ToString('o') }

function ConvertTo-Sec215UtcTicks {
    param($Value)
    if ($null -eq $Value) { return $null }
    if ($Value -is [datetime]) { return $Value.ToUniversalTime().Ticks }
    if ($Value -is [datetimeoffset]) { return $Value.UtcTicks }
    if ($Value -is [int64] -or $Value -is [int] -or $Value -is [long]) { return [int64]$Value }
    $text = [string]$Value
    if ([string]::IsNullOrWhiteSpace($text)) { return $null }
    try {
        $parsed = [datetimeoffset]::Parse($text, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::AssumeUniversal -bor [Globalization.DateTimeStyles]::AdjustToUniversal)
        return $parsed.UtcTicks
    } catch { return $null }
}

function ConvertTo-Sec215MicrosecondTicks {
    param($Value)
    $ticks = ConvertTo-Sec215UtcTicks $Value
    if ($null -eq $ticks) { return $null }
    $value64 = [int64]$ticks
    return [int64]($value64 - ($value64 % 10))
}

function Get-Sec215ForegroundRestoreConfirmReasons {
    param([int64]$ForegroundHwnd = 0, [int]$FocusedPid = 0, [int64]$RestoreHwnd = 0, [int]$TargetPid = 0)
    $reasons = New-Object System.Collections.Generic.List[string]
    if ($RestoreHwnd -le 0) { $reasons.Add('restore hwnd missing') }
    if ($TargetPid -le 0) { $reasons.Add('restore target pid missing') }
    if ([int64]$ForegroundHwnd -ne [int64]$RestoreHwnd) { $reasons.Add('foreground hwnd ' + $ForegroundHwnd + ' != restore ' + $RestoreHwnd) }
    if ([int]$FocusedPid -ne [int]$TargetPid) { $reasons.Add('focused pid ' + $FocusedPid + ' != restore target ' + $TargetPid) }
    return @($reasons.ToArray())
}

function Wait-Sec215ForegroundRestoreConfirmation {
    param(
        [int64]$RestoreHwnd = 0,
        [int]$TargetPid = 0,
        [int]$TimeoutMs = 3000,
        [int]$PollMs = 20,
        [scriptblock]$GetForeground,
        [scriptblock]$GetFocusedPid,
        [scriptblock]$Pump = $null,
        [scriptblock]$GetNowMs = $null,
        [scriptblock]$WaitMs = $null
    )
    # Read-only bounded wait: never sets foreground, attaches input or focuses. The caller
    # supplies the observations so the same function is exercised by the offline substitute.
    # A single monotonic deadline governs every read: a match is accepted only when the read
    # returned before the deadline; a match that arrives after it is a late match and is
    # rejected with an explicit deadline reason.
    $timeout = [Math]::Max(1, [int]$TimeoutMs)
    $poll = [Math]::Max(1, [int]$PollMs)
    $start = if ($null -ne $GetNowMs) { [int64](& $GetNowMs) } else { [int64][Environment]::TickCount64 }
    $deadline = [int64]($start + $timeout)
    $foreground = [int64]0
    $focusedPid = $null
    $reasons = @()
    while ($true) {
        $before = if ($null -ne $GetNowMs) { [int64](& $GetNowMs) } else { [int64][Environment]::TickCount64 }
        if ($before -ge $deadline) {
            $timeoutReasons = @('restore confirmation deadline exceeded before observation') + @($reasons)
            return [ordered]@{
                confirmed = $false; timedOut = $true; lateMatch = $false; deadlineExceeded = $true
                foreground = [int64]$foreground; focusedPid = $focusedPid
                waitMs = [int]($before - $start); reasons = @($timeoutReasons)
                restoreHwnd = [int64]$RestoreHwnd; targetPid = [int]$TargetPid; timeoutMs = [int]$timeout
            }
        }
        if ($null -ne $GetForeground) { $foreground = [int64](& $GetForeground) }
        # The foreground read is itself an observation: if it returned at or past the
        # deadline, do not start the cross-process UIA focus read. The current round's
        # focus stays unknown (null) and the timeout is recorded before that observation.
        $foregroundAt = if ($null -ne $GetNowMs) { [int64](& $GetNowMs) } else { [int64][Environment]::TickCount64 }
        if ($foregroundAt -ge $deadline) {
            return [ordered]@{
                confirmed = $false; timedOut = $true; lateMatch = $false; deadlineExceeded = $true
                foreground = [int64]$foreground; focusedPid = $null
                waitMs = [int]($foregroundAt - $start); reasons = @('restore confirmation deadline exceeded before focus observation')
                restoreHwnd = [int64]$RestoreHwnd; targetPid = [int]$TargetPid; timeoutMs = [int]$timeout
            }
        }
        if ($null -ne $GetFocusedPid) { $focusedPid = [int](& $GetFocusedPid) }
        $reasons = @(Get-Sec215ForegroundRestoreConfirmReasons -ForegroundHwnd $foreground -FocusedPid $focusedPid -RestoreHwnd $RestoreHwnd -TargetPid $TargetPid)
        $after = if ($null -ne $GetNowMs) { [int64](& $GetNowMs) } else { [int64][Environment]::TickCount64 }
        $elapsed = [int64]($after - $start)
        if ($reasons.Count -eq 0) {
            if ($after -lt $deadline) {
                return [ordered]@{
                    confirmed = $true; timedOut = $false; lateMatch = $false; deadlineExceeded = $false
                    foreground = [int64]$foreground; focusedPid = $focusedPid
                    waitMs = [int]$elapsed; reasons = @(); restoreHwnd = [int64]$RestoreHwnd; targetPid = [int]$TargetPid; timeoutMs = [int]$timeout
                }
            }
            return [ordered]@{
                confirmed = $false; timedOut = $true; lateMatch = $true; deadlineExceeded = $true
                foreground = [int64]$foreground; focusedPid = $focusedPid
                waitMs = [int]$elapsed; reasons = @('restore confirmation late match after deadline')
                restoreHwnd = [int64]$RestoreHwnd; targetPid = [int]$TargetPid; timeoutMs = [int]$timeout
            }
        }
        if ($after -ge $deadline) {
            $timeoutReasons = @('restore confirmation deadline exceeded without match') + @($reasons)
            return [ordered]@{
                confirmed = $false; timedOut = $true; lateMatch = $false; deadlineExceeded = $true
                foreground = [int64]$foreground; focusedPid = $focusedPid
                waitMs = [int]$elapsed; reasons = @($timeoutReasons)
                restoreHwnd = [int64]$RestoreHwnd; targetPid = [int]$TargetPid; timeoutMs = [int]$timeout
            }
        }
        if ($null -ne $Pump) { try { & $Pump } catch {} }
        $afterPump = if ($null -ne $GetNowMs) { [int64](& $GetNowMs) } else { [int64][Environment]::TickCount64 }
        $remaining = [int64]($deadline - $afterPump)
        if ($remaining -le 0) {
            $timeoutReasons = @('restore confirmation deadline exceeded without match') + @($reasons)
            return [ordered]@{
                confirmed = $false; timedOut = $true; lateMatch = $false; deadlineExceeded = $true
                foreground = [int64]$foreground; focusedPid = $focusedPid
                waitMs = [int]($afterPump - $start); reasons = @($timeoutReasons)
                restoreHwnd = [int64]$RestoreHwnd; targetPid = [int]$TargetPid; timeoutMs = [int]$timeout
            }
        }
        $sleepMs = [int]([Math]::Min([int64]$poll, $remaining))
        if ($null -ne $WaitMs) { & $WaitMs $sleepMs } else { Start-Sleep -Milliseconds $sleepMs }
    }
}

function Write-Sec215AtomicJson {
    param([Parameter(Mandatory=$true)][string]$Path, [Parameter(Mandatory=$true)]$Value)
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $tmp = Join-Path $dir ('.' + [IO.Path]::GetFileName($Path) + '.' + [Guid]::NewGuid().ToString('N') + '.tmp')
    $json = $Value | ConvertTo-Json -Depth 24
    $stream = [IO.File]::Open($tmp, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try {
        $bytes = [Text.UTF8Encoding]::new($false).GetBytes($json)
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Flush($true)
    } finally { $stream.Dispose() }
    try {
        if (Test-Path -LiteralPath $Path) {
            [IO.File]::Replace($tmp, $Path, $null, $true)
        } else {
            [IO.File]::Move($tmp, $Path)
        }
    } catch {
        # Disclosed fallback: write temp then copy+flush; the caller records the mode.
        if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue }
        [IO.File]::Move($tmp, $Path)
    }
}

function Read-Sec215Json {
    param([Parameter(Mandatory=$true)][string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    try { return (Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json) } catch { return $null }
}

function Get-Sec215ProcessIdentity {
    param([Parameter(Mandatory=$true)][int]$ProcessId)
    $p = Get-Process -Id $ProcessId -ErrorAction Stop
    $cim = Get-CimInstance Win32_Process -Filter "ProcessId=$ProcessId" -ErrorAction SilentlyContinue
    [ordered]@{
        pid = $ProcessId
        processStartTimeUtc = $p.StartTime.ToUniversalTime().ToString('o')
        executablePath = $p.Path
        commandLine = if ($cim) { $cim.CommandLine } else { $null }
        parentPid = if ($cim) { [int]$cim.ParentProcessId } else { $null }
    }
}

$script:Sec215HardPatterns = @(
    '^invalid ', '^no stop markers', '^stop marker present', '^start ', '^outer ',
    '^observer process', '^outer wrapper process', '^resource ', '^latest resource',
    '^new process snapshot', '^own Qt count', '^unknown external Qt',
    '^event pending attribution', '^new App/System event present',
    '^final Qt/build', '^Qt executable path', '^collector ', '^BusinessStop',
    '^STOP/terminal', '^gate output', '^flag not true scopeOk', '^flag not true outerScopeOk',
    '^flag not true observerAlive', '^flag not true outerAlive',
    '^flag not true resourceOk', '^flag not true processOk', '^real_event'
)
$script:Sec215SoftPatterns = @(
    '^event query', '^event status', '^event\.completedAt', '^event\.lastSuccessful',
    '^event app\.valid', '^event system\.valid', '^event successful query',
    '^event baseline', '^event-baseline', '^new App/System query invalid',
    '^latest event expired', '^no_status', '^status_unreadable',
    '^worker dead', '^publish', '^eventObservationUnavailable', '^query child'
)

function Get-Sec215ReasonClass {
    param([Parameter(Mandatory=$true)][string]$Reason)
    foreach ($p in $script:Sec215HardPatterns) { if ($Reason -match $p) { return 'hard' } }
    foreach ($p in $script:Sec215SoftPatterns) { if ($Reason -match $p) { return 'soft' } }
    return 'hard' # unknown/unmapped is fail-closed
}

function Get-Sec215GateResult {
    param(
        [string[]]$Reasons = @(),
        [bool]$RealEventVisible = $false,
        [bool]$CallerPreflightError = $false
    )
    $hard = New-Object System.Collections.Generic.List[string]
    $soft = New-Object System.Collections.Generic.List[string]
    foreach ($r in @($Reasons)) {
        if ([string]::IsNullOrWhiteSpace($r)) { continue }
        if ((Get-Sec215ReasonClass $r) -eq 'soft') { $soft.Add($r) } else { $hard.Add($r) }
    }
    if ($RealEventVisible) { $hard.Add('real_event: visible event evidence') }
    $sessionStop = ($hard.Count -gt 0)
    [ordered]@{
        schemaVersion = 1
        actionGateMode = 'degraded'
        hardReasons = @($hard.ToArray())
        softReasons = @($soft.ToArray())
        sessionStopRequired = $sessionStop
        actionAllowed = (-not $sessionStop -and -not $CallerPreflightError)
        callerPreflightError = $CallerPreflightError
        primaryReason = if ($hard.Count -gt 0) { $hard[0] } elseif ($soft.Count -gt 0) { $soft[0] } else { $null }
        reasonClass = if ($hard.Count -gt 0) { 'hard' } elseif ($soft.Count -gt 0) { 'soft' } else { 'clean' }
        queryOkMode = 'last-completed-degraded'
        degradationAcknowledged = $true
    }
}

function Test-Sec215ProcessIdentity {
    param($Expected, [int]$ProcessId)
    if ($null -eq $Expected) { return $false }
    try {
        $now = Get-Sec215ProcessIdentity -ProcessId $ProcessId
        return ([int]$Expected.pid -eq $ProcessId -and
            [string]$Expected.processStartTimeUtc -eq [string]$now.processStartTimeUtc -and
            [string]$Expected.executablePath -eq [string]$now.executablePath)
    } catch { return $false }
}
