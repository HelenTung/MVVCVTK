param(
    [Parameter(Mandatory=$true)][string]$ConfigPath,
    [Parameter(Mandatory=$true)][string]$OutPath,
    [int64]$LastGoodApplication = 0,
    [int64]$LastGoodSystem = 0,
    [int]$QueryTimeoutMs = 20000,
    [string]$EndCut = '',
    [switch]$Final
)
$ErrorActionPreference = 'Stop'
$started = [DateTime]::UtcNow
$sw = [Diagnostics.Stopwatch]::StartNew()
$config = Get-Content -LiteralPath $ConfigPath -Raw -Encoding UTF8 | ConvertFrom-Json

function Get-LatestRecordId([string]$logName) {
    try {
        $ev = Get-WinEvent -LogName $logName -MaxEvents 1 -ErrorAction Stop
        if ($null -eq $ev) { return [int64]0 }
        return [int64]$ev.RecordId
    } catch {
        if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { return [int64]0 }
        throw
    }
}

function Escape-XPath([string]$value) { return $value.Replace("'", '&apos;') }

function New-AppXPath([int64]$low, [int64]$high) {
    $parts = @()
    foreach ($f in @($config.Application.Filters)) {
        $parts += "(EventID=$([int]$f.id) and Provider[@Name='$(Escape-XPath ([string]$f.provider))'])"
    }
    if ($parts.Count -eq 0) { throw 'Application filter set is empty' }
    return "*[System[(EventRecordID > $low) and (EventRecordID <= $high) and ($($parts -join ' or '))]]"
}

function New-SystemXPath([int64]$low, [int64]$high) {
    $ids = @($config.System.Ids | ForEach-Object { [int]$_ })
    $providers = @($config.System.Providers | ForEach-Object { [string]$_ })
    $idParts = @($ids | ForEach-Object { "EventID=$_" })
    $providerParts = @($providers | ForEach-Object { "Provider[@Name='$(Escape-XPath $_)']" })
    $all = @($idParts + $providerParts)
    if ($all.Count -eq 0) { throw 'System filter set is empty' }
    return "*[System[(EventRecordID > $low) and (EventRecordID <= $high) and ($($all -join ' or '))]]"
}

function Read-Increment([string]$logName, [int64]$low, [scriptblock]$xpathFactory) {
    $result = [ordered]@{
        log = $logName; valid = $false; fromRecordId = $low + 1; coveredHigh = $null;
        maxMatchedId = $null; eventCount = 0; events = @(); watermarkReadAt = $null;
        queryStartedAt = $null; queryCompletedAt = $null; durationMs = $null;
        noMatchingEvents = $false; postEndCutCount = 0; coverageUnknown = $false; error = $null
    }
    $result.queryStartedAt = [DateTime]::UtcNow.ToString('o')
    try {
        $h = Get-LatestRecordId $logName
        $result.coveredHigh = $h
        $result.watermarkReadAt = [DateTime]::UtcNow.ToString('o')
        if ($h -lt $low) {
            $result.valid = $false
            $result.coverageUnknown = $true
            $result.maxMatchedId = $null
            $result.error = "log watermark regressed/cleared: H=$h < lastGood=$low"
            return $result
        }
        if ($h -eq $low) {
            $result.valid = $true
            $result.maxMatchedId = $low
            $result.noMatchingEvents = $true
            return $result
        }
        $xpath = & $xpathFactory $low $h
        $events = @()
        try {
            $events = @(Get-WinEvent -LogName $logName -FilterXPath $xpath -ErrorAction Stop)
        } catch {
            if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { $events = @() }
            else { throw }
        }
        $filtered = New-Object System.Collections.Generic.List[object]
        foreach ($e in $events) {
            if ([int64]$e.RecordId -le $low -or [int64]$e.RecordId -gt $h) { continue }
            if ($Final -and -not [string]::IsNullOrWhiteSpace($EndCut)) {
                if ($e.TimeCreated.ToUniversalTime() -gt ([datetimeoffset]$EndCut).UtcDateTime) {
                    $result.postEndCutCount++
                    continue
                }
            }
            $filtered.Add([ordered]@{
                log = $logName; recordId = [int64]$e.RecordId; id = [int]$e.Id;
                provider = [string]$e.ProviderName; timeCreated = $e.TimeCreated.ToUniversalTime().ToString('o');
                level = [string]$e.LevelDisplayName; message = [string]$e.Message
            })
        }
        $result.events = @($filtered.ToArray())
        $result.eventCount = $filtered.Count
        $maxMatched = [int64]$low
        foreach ($row in $filtered) {
            if ([int64]$row.recordId -gt $maxMatched) { $maxMatched = [int64]$row.recordId }
        }
        $result.maxMatchedId = $maxMatched
        $result.noMatchingEvents = ($filtered.Count -eq 0)
        $result.valid = $true
    } catch {
        $result.valid = $false
        $result.error = $_.Exception.Message
    } finally {
        $result.queryCompletedAt = [DateTime]::UtcNow.ToString('o')
        $result.durationMs = [int][Math]::Round(($sw.Elapsed.TotalMilliseconds))
    }
    return $result
}

$app = Read-Increment 'Application' ([int64]$LastGoodApplication) { param($l, $h) New-AppXPath $l $h }
if ($sw.Elapsed.TotalMilliseconds -ge $QueryTimeoutMs) {
    $sys = [ordered]@{ log='System'; valid=$false; fromRecordId=$LastGoodSystem+1; coveredHigh=$LastGoodSystem; maxMatchedId=$LastGoodSystem; eventCount=0; events=@(); watermarkReadAt=$null; queryStartedAt=$null; queryCompletedAt=$null; durationMs=0; noMatchingEvents=$false; postEndCutCount=0; error='total query budget exhausted before System' }
} else {
    $sys = Read-Increment 'System' ([int64]$LastGoodSystem) { param($l, $h) New-SystemXPath $l $h }
}
$elapsed = [int][Math]::Round($sw.Elapsed.TotalMilliseconds)
$out = [ordered]@{
    schemaVersion = 1
    sec215Schema = 1
    mode = if ($Final) { 'final-incremental' } else { 'scheduled-incremental' }
    startedAt = $started.ToString('o')
    completedAt = [DateTime]::UtcNow.ToString('o')
    elapsedMs = $elapsed
    budgetMs = $QueryTimeoutMs
    budgetExceeded = ($elapsed -gt $QueryTimeoutMs)
    endCut = if ([string]::IsNullOrWhiteSpace($EndCut)) { $null } else { $EndCut }
    application = $app
    system = $sys
    valid = ($app.valid -and $sys.valid -and $elapsed -le $QueryTimeoutMs)
    xpathConfigSha = (Get-FileHash -LiteralPath $ConfigPath -Algorithm SHA256).Hash
}
$dir = Split-Path -Parent $OutPath
if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
$tmp = Join-Path $dir ('.' + [IO.Path]::GetFileName($OutPath) + '.' + [Guid]::NewGuid().ToString('N') + '.tmp')
$out | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $tmp -Encoding UTF8
Move-Item -LiteralPath $tmp -Destination $OutPath -Force
