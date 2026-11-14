param(
    [Parameter(Mandatory=$true)][string]$ConfigPath,
    [Parameter(Mandatory=$true)][string]$OutPath,
    [int64]$LastGoodApplication = 0,
    [int64]$LastGoodSystem = 0,
    [int]$QueryTimeoutMs = 20000,
    [string]$EndCut = '',
    [switch]$Final
)
$now = [DateTime]::UtcNow.ToString('o')
$count = if (-not $Final -and $LastGoodApplication -eq 0) { 1 } else { 0 }
$appEvents = @()
if ($count -gt 0) {
    $appEvents = @([ordered]@{ log='Application'; recordId=1; id=1000; provider='Application Error'; timeCreated=$now; level='Error'; message='synthetic' })
}
$appHigh = [int64]$LastGoodApplication + $count
$obj = [ordered]@{
    schemaVersion = 1; sec215Schema = 1; mode = if ($Final) { 'final-incremental' } else { 'scheduled-incremental' }
    startedAt = $now; completedAt = $now; elapsedMs = 1; budgetMs = $QueryTimeoutMs; budgetExceeded = $false
    endCut = if ($EndCut) { $EndCut } else { $null }
    application = [ordered]@{ log='Application'; valid=$true; fromRecordId=$LastGoodApplication+1; coveredHigh=$appHigh; maxMatchedId=$appHigh; eventCount=$count; events=$appEvents; watermarkReadAt=$now; queryStartedAt=$now; queryCompletedAt=$now; durationMs=1; noMatchingEvents=($count -eq 0); postEndCutCount=0; coverageUnknown=$false; error=$null }
    system = [ordered]@{ log='System'; valid=$true; fromRecordId=$LastGoodSystem+1; coveredHigh=$LastGoodSystem+1; maxMatchedId=$LastGoodSystem; eventCount=0; events=@(); watermarkReadAt=$now; queryStartedAt=$now; queryCompletedAt=$now; durationMs=1; noMatchingEvents=$true; postEndCutCount=0; coverageUnknown=$false; error=$null }
    valid = $true; xpathConfigSha = (Get-FileHash -LiteralPath $ConfigPath -Algorithm SHA256).Hash
}
$dir = Split-Path -Parent $OutPath
if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
$obj | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $OutPath -Encoding UTF8
