param(
    [Parameter(Mandatory = $true)][int]$WindowPid,
    [Parameter(Mandatory = $true)][string]$Title,
    [Parameter(Mandatory = $true)][string]$OutPath,
    [int]$DecoyPid = 0,
    [string]$DecoyTitle = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Actions.Common.ps1')
Initialize-Sec215ActionUia
$window = Get-Sec215ActionTopWindow -ProcessId $WindowPid -TitleContains $Title
if ($null -eq $window) { throw 'synthetic window not found' }
if (-not (Focus-Sec215ActionWindow $window)) { throw 'synthetic window focus failed' }
$button = Get-Sec215ActionElementByAutomationId $window 'openVolume'
if ($null -eq $button) { throw 'synthetic openVolume button not found' }
$decoy = $null
if ($DecoyPid -gt 0) {
    $decoy = Get-Sec215ActionTopWindow -ProcessId $DecoyPid -TitleContains $DecoyTitle
    if ($null -eq $decoy) { throw 'decoy window not found' }
}
$buttonRect = $button.Current.BoundingRectangle
$pointX = [int]($buttonRect.X + ($buttonRect.Width / 2))
$pointY = [int]($buttonRect.Y + ($buttonRect.Height / 2))
Reset-Sec215ActionInputEvidence
$results = New-Object System.Collections.Generic.List[object]

function Invoke-Negative([string]$Name, [scriptblock]$Call) {
    $sendBefore = Get-Sec215ActionSendCount
    $threw = $false
    $message = $null
    try { & $Call } catch { $threw = $true; $message = $_.Exception.Message }
    $results.Add([ordered]@{
        name = $Name
        threw = $threw
        message = $message
        sendDelta = (Get-Sec215ActionSendCount - $sendBefore)
        unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
        unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
    })
}

Invoke-Negative 'keys' { $null = Send-Sec215ActionKeySequence 'Tab' -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.keys' }
Invoke-Negative 'text' { $null = Send-Sec215ActionText 'x' -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.text' }
Invoke-Negative 'click' { $null = Click-Sec215ActionElement $button 'left' -Window $window -ExpectedProcessId 999999 -Stage 'negative.click' }
Invoke-Negative 'click-point' { $null = Click-Sec215ActionPoint -X $pointX -Y $pointY -Window $window -ExpectedProcessId 999999 -Stage 'negative.click-point' }
if ($null -ne $decoy) {
    Invoke-Negative 'keys-preempted' {
        if (-not (Focus-Sec215ActionWindow $decoy)) { throw 'decoy focus failed' }
        $null = Send-Sec215ActionKeySequence 'Tab' -Window $window -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'negative.keys-preempted'
    }
    Invoke-Negative 'text-preempted' {
        if (-not (Focus-Sec215ActionWindow $decoy)) { throw 'decoy focus failed' }
        $null = Send-Sec215ActionText 'x' -Window $window -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'negative.text-preempted'
    }
    Invoke-Negative 'click-occluded' {
        $null = Click-Sec215ActionElement $button 'left' -Window $window -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'negative.click-occluded'
    }
}

$evidence = @(Get-Sec215ActionInputEvidence)
$failedEvidence = @($evidence | Where-Object { $_.ok -eq $false })
$allThrew = (@($results | Where-Object { $_.threw -ne $true }).Count -eq 0)
$allZeroSend = (@($results | Where-Object { [int]$_.sendDelta -ne 0 }).Count -eq 0)
$allReleased = (@($results | Where-Object { [int]$_.unreleasedKeyCount -ne 0 -or [int]$_.unreleasedMouseCount -ne 0 }).Count -eq 0)
$stageChecks = [ordered]@{}
foreach ($stage in @('negative.keys', 'negative.text', 'negative.click', 'negative.click-point', 'negative.keys-preempted', 'negative.text-preempted', 'negative.click-occluded')) {
    $stageChecks[$stage] = (@($failedEvidence | Where-Object { [string]$_.stage -like ($stage + '*') }).Count -gt 0)
}
$requiredStages = @('negative.keys', 'negative.text', 'negative.click', 'negative.click-point')
if ($null -ne $decoy) { $requiredStages += @('negative.keys-preempted', 'negative.text-preempted', 'negative.click-occluded') }
$allStages = $true
foreach ($stage in $requiredStages) { if (-not $stageChecks[$stage]) { $allStages = $false } }
$expectedCases = 4 + $(if ($null -ne $decoy) { 3 } else { 0 })
$pass = ($results.Count -eq $expectedCases -and $allThrew -and $allZeroSend -and $allReleased -and $allStages)
$result = [ordered]@{
    schemaVersion = 1
    at = Get-Sec215UtcNow
    pass = $pass
    expectedCases = $expectedCases
    results = @($results.ToArray())
    stageChecks = $stageChecks
    evidence = $evidence
}
Write-Sec215AtomicJson -Path $OutPath -Value $result
if (-not $pass) { exit 1 }
exit 0
