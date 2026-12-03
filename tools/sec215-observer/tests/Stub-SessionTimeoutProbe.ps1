param(
    [Parameter(Mandatory = $true)][string]$EvidenceDir
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Session.Common.ps1')
$round = Join-Path $EvidenceDir 'round-session-timeout'
if (-not (Test-Path -LiteralPath $round)) { New-Item -ItemType Directory -Force -Path $round | Out-Null }
$baseline = Join-Path $round 'event-baseline.json'
Write-Sec215AtomicJson -Path $baseline -Value ([ordered]@{ at = Get-Sec215UtcNow; Application = 0; System = 0 })
$threw = $false
$message = $null
try {
    $null = Start-Sec215RoundSession -RoundPath $round -ConfigPath (Join-Path $root 'sec215.config.json') -SessionScriptPath (Join-Path $PSScriptRoot 'Stub-SessionNoReady.ps1') -BaselinePath $baseline -ReadyTimeoutMs 500 -StartBarrierTimeoutMs 500 -WorkerStopGraceMs 1000
} catch {
    $threw = $true
    $message = $_.Exception.Message
}
$timeout = Read-Sec215Json -Path (Join-Path $round 'SESSION_START_TIMEOUT.json')
$orphans = @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine -match 'Stub-SessionNoReady\.ps1' -and $_.CommandLine.Contains($round) })
$result = [ordered]@{
    schemaVersion = 1
    at = Get-Sec215UtcNow
    threw = $threw
    message = $message
    timeout = $timeout
    orphanCount = $orphans.Count
    pass = ($threw -and $null -ne $timeout -and $timeout.exited -eq $true -and $orphans.Count -eq 0)
}
$outPath = Join-Path $EvidenceDir 'SESSION_TIMEOUT_NEGATIVE.json'
Write-Sec215AtomicJson -Path $outPath -Value $result
if (-not $result.pass) { exit 1 }
exit 0
