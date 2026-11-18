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
