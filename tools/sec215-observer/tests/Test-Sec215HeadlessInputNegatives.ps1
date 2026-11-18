param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-headless-20261118'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Actions.Common.ps1')
Initialize-Sec215ActionUia
if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }

$results = New-Object System.Collections.Generic.List[object]
function Invoke-HeadlessNegative([string]$Name, [scriptblock]$Call) {
    $attemptBefore = Get-Sec215ActionSendAttemptCount
    $successBefore = Get-Sec215ActionSendSuccessCount
    $threw = $false
    $message = $null
    try { & $Call } catch { $threw = $true; $message = $_.Exception.Message }
    $results.Add([ordered]@{
        name = $Name
        threw = $threw
        message = $message
        sendAttemptDelta = (Get-Sec215ActionSendAttemptCount - $attemptBefore)
        sendSuccessDelta = (Get-Sec215ActionSendSuccessCount - $successBefore)
        sendAttemptCount = Get-Sec215ActionSendAttemptCount
        sendSuccessCount = Get-Sec215ActionSendSuccessCount
        pressedKeys = @(Get-Sec215ActionPressedKeys)
        unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
        pressedMouse = @(Get-Sec215ActionPressedMouse)
        unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
    })
}

# No window: the public wrappers must reject on foreground PID before any SendInput.
Reset-Sec215ActionInputState
Invoke-HeadlessNegative 'keys' { $null = Send-Sec215ActionKeySequence 'Tab' -Window $null -ExpectedProcessId 999999 -Stage 'headless.keys' }
Invoke-HeadlessNegative 'text' { $null = Send-Sec215ActionText 'x' -Window $null -ExpectedProcessId 999999 -Stage 'headless.text' }
Invoke-HeadlessNegative 'ctrl-a' { $null = Send-Sec215ActionKeySequence 'Ctrl+A' -Window $null -ExpectedProcessId 999999 -Stage 'headless.ctrla' }
Invoke-HeadlessNegative 'click-point' { $null = Click-Sec215ActionPoint -X 10 -Y 10 -Window $null -ExpectedProcessId 999999 -Stage 'headless.click-point' }

$evidence = @(Get-Sec215ActionInputEvidence)
$allThrew = (@($results | Where-Object { $_.threw -ne $true }).Count -eq 0)
$allZeroSend = (@($results | Where-Object { [int]$_.sendAttemptDelta -ne 0 -or [int]$_.sendSuccessDelta -ne 0 }).Count -eq 0)
$allZeroPressed = (@($results | Where-Object { [int]$_.unreleasedKeyCount -ne 0 -or [int]$_.unreleasedMouseCount -ne 0 }).Count -eq 0)
$requiredFields = @('pressedMouse', 'unreleasedMouseCount', 'sendAttemptDelta', 'sendSuccessDelta', 'sendAttemptCount', 'sendSuccessCount')
$missingFields = @()
foreach ($entry in $results) {
    foreach ($field in $requiredFields) {
        if ($entry -is [System.Collections.IDictionary]) {
            if (-not $entry.Contains($field)) { $missingFields += ([string]$entry['name'] + ':' + $field) }
        } elseif ($null -eq $entry.PSObject.Properties[$field]) {
            $missingFields += ([string]$entry.name + ':' + $field)
        }
    }
}
$failedEvidence = @($evidence | Where-Object { $_.ok -eq $false })
$hasKeyStage = @($failedEvidence | Where-Object { [string]$_.stage -like 'headless.keys*' }).Count -gt 0
$hasTextStage = @($failedEvidence | Where-Object { [string]$_.stage -like 'headless.text*' }).Count -gt 0
$hasClickStage = @($failedEvidence | Where-Object { [string]$_.stage -like 'headless.click-point*' }).Count -gt 0
$pass = ($results.Count -eq 4 -and $allThrew -and $allZeroSend -and $allZeroPressed -and
    $missingFields.Count -eq 0 -and $hasKeyStage -and $hasTextStage -and $hasClickStage)
$out = [ordered]@{
    schemaVersion = 1
    at = [DateTime]::UtcNow.ToString('o')
    pass = $pass
    requiredFields = @($requiredFields)
    missingFields = @($missingFields)
    results = @($results.ToArray())
    evidence = $evidence
    sendAttemptCount = Get-Sec215ActionSendAttemptCount
    sendSuccessCount = Get-Sec215ActionSendSuccessCount
    pressedKeys = @(Get-Sec215ActionPressedKeys)
    unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
    pressedMouse = @(Get-Sec215ActionPressedMouse)
    unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
}
$outPath = Join-Path $EvidenceDir 'HEADLESS_NEGATIVES.json'
$out | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
Write-Output ('SEC215_HEADLESS_NEGATIVES ' + $outPath)
if (-not $pass) { exit 1 }
exit 0
