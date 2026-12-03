param(
    [Parameter(Mandatory = $true)][string]$EvidenceDir
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Session.Common.ps1')
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }
$runId = 'run-binding-probe'
$runStart = (Get-Date).AddMinutes(-1).ToString('o')
$intent = 'I0001_ACTIVATE'

function New-BindingRound([string]$Name, [string]$ResultIntent, [string]$ResultStarted, [string]$ResultCompleted, [string]$CallerStarted, [string]$CallerCompleted) {
    $round = Join-Path $EvidenceDir $Name
    $resultsDir = Join-Path $round 'action-results'
    New-Item -ItemType Directory -Force -Path $resultsDir | Out-Null
    $resultPath = Join-Path $resultsDir ($intent + '.json')
    [ordered]@{
        schemaVersion = 1; intentId = $ResultIntent; startedAt = $ResultStarted; completedAt = $ResultCompleted
        success = $true; stopRequired = $false; inputSent = $true; operation = 'probe'; selectorUsed = 'probe'
        fallbackUsed = $null; error = $null
    } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $resultPath -Encoding UTF8
    $sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $resultPath).Hash
    $caller = @{}
    $caller[$intent] = [ordered]@{
        runId = $runId; startedAt = $CallerStarted; completedAt = $CallerCompleted
        exitCode = 0; timedOut = $false; resultSha256 = $sha
    }
    $ledgerPath = Join-Path $round 'ACTION_LEDGER.json'
    $ledger = Get-Sec215ActionLedger -RoundPath $round -IntentIds @($intent) -RunId $runId -RunStartedAt $runStart -CallerResults $caller -OutPath $ledgerPath
    return [pscustomobject]@{ Round = $round; Ledger = $ledger; Entry = @($ledger.entries)[0]; ResultPath = $resultPath; ResultSha = $sha; Caller = $caller }
}

$results = New-Object System.Collections.Generic.List[object]
$t0 = (Get-Date).AddSeconds(-5).ToString('o')
$t1 = (Get-Date).AddSeconds(-4).ToString('o')
$t2 = (Get-Date).AddSeconds(-3).ToString('o')
$t3 = (Get-Date).AddSeconds(-1).ToString('o')

$valid = New-BindingRound 'valid' $intent $t1 $t2 $t0 $t3
$results.Add([ordered]@{ name = 'valid'; pass = ($valid.Entry.success -eq $true -and $valid.Entry.resultShaMatches -eq $true -and $valid.Entry.resultIntentMatches -eq $true -and $valid.Entry.resultInsideCallerWindow -eq $true); entry = $valid.Entry })

$shaMismatch = New-BindingRound 'sha-mismatch' $intent $t1 $t2 $t0 $t3
[ordered]@{ schemaVersion = 1; intentId = $intent; startedAt = $t1; completedAt = $t2; success = $true; stopRequired = $false; inputSent = $true; operation = 'replaced'; error = $null } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $shaMismatch.ResultPath -Encoding UTF8
$shaLedger = Get-Sec215ActionLedger -RoundPath $shaMismatch.Round -IntentIds @($intent) -RunId $runId -RunStartedAt $runStart -CallerResults $shaMismatch.Caller -OutPath (Join-Path $shaMismatch.Round 'ACTION_LEDGER_AFTER.json')
$shaEntry = @($shaLedger.entries)[0]
$results.Add([ordered]@{ name = 'sha-mismatch'; pass = ($shaEntry.success -eq $false -and [string]$shaEntry.error -match 'SHA mismatch'); entry = $shaEntry })

$wrongIntent = New-BindingRound 'wrong-intent' 'I9999_WRONG' $t1 $t2 $t0 $t3
$results.Add([ordered]@{ name = 'wrong-intent'; pass = ($wrongIntent.Entry.success -eq $false -and [string]$wrongIntent.Entry.error -match 'intentId mismatch'); entry = $wrongIntent.Entry })

$outside = New-BindingRound 'outside-caller-window' $intent ((Get-Date).AddMinutes(-10).ToString('o')) ((Get-Date).AddMinutes(-9).ToString('o')) $t0 $t3
$results.Add([ordered]@{ name = 'outside-caller-window'; pass = ($outside.Entry.success -eq $false -and [string]$outside.Entry.error -match 'outside caller window'); entry = $outside.Entry })

$pass = (@($results | Where-Object { $_.pass -ne $true }).Count -eq 0)
$out = [ordered]@{
    schemaVersion = 1
    at = [DateTime]::UtcNow.ToString('o')
    pass = $pass
    results = @($results.ToArray())
}
$outPath = Join-Path $EvidenceDir 'LEDGER_BINDING_NEGATIVES.json'
$out | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
Write-Output ('SEC215_LEDGER_BINDING_NEGATIVES ' + $outPath)
if (-not $pass) { exit 1 }
exit 0
