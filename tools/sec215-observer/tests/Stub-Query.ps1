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
$obj = [ordered]@{
    schemaVersion = 1; sec215Schema = 1
    mode = if ($Final) { 'final-incremental' } else { 'scheduled-incremental' }
    startedAt = $now; completedAt = $now; elapsedMs = 1; budgetMs = $QueryTimeoutMs
    budgetExceeded = $false; endCut = if ($EndCut) { $EndCut } else { $null }
    application = [ordered]@{ log='Application'; valid=$true; fromRecordId=$LastGoodApplication+1; coveredHigh=$LastGoodApplication+1; maxMatchedId=$LastGoodApplication; eventCount=0; events=@(); watermarkReadAt=$now; queryStartedAt=$now; queryCompletedAt=$now; durationMs=1; noMatchingEvents=$true; postEndCutCount=0; error=$null }
    system = [ordered]@{ log='System'; valid=$true; fromRecordId=$LastGoodSystem+1; coveredHigh=$LastGoodSystem+1; maxMatchedId=$LastGoodSystem; eventCount=0; events=@(); watermarkReadAt=$now; queryStartedAt=$now; queryCompletedAt=$now; durationMs=1; noMatchingEvents=$true; postEndCutCount=0; error=$null }
    valid = $true
    xpathConfigSha = (Get-FileHash -LiteralPath $ConfigPath -Algorithm SHA256).Hash
}
$dir = Split-Path -Parent $OutPath
if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
$obj | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $OutPath -Encoding UTF8
