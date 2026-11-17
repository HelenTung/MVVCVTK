param(
    [Parameter(Mandatory = $true)][int]$WindowPid,
    [Parameter(Mandatory = $true)][string]$Title,
    [Parameter(Mandatory = $true)][string]$OutPath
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
Reset-Sec215ActionInputEvidence
$results = New-Object System.Collections.Generic.List[object]

function Invoke-Negative([string]$Name, [scriptblock]$Call) {
    $threw = $false
    $message = $null
    try { & $Call } catch { $threw = $true; $message = $_.Exception.Message }
    $results.Add([ordered]@{ name = $Name; threw = $threw; message = $message })
}

Invoke-Negative 'keys' { $null = Send-Sec215ActionKeySequence 'Tab' -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.keys' }
Invoke-Negative 'text' { $null = Send-Sec215ActionText 'x' -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.text' }
Invoke-Negative 'click' { $null = Click-Sec215ActionElement $button 'left' -Window $window -ExpectedProcessId 999999 -Stage 'negative.click' }

$evidence = @(Get-Sec215ActionInputEvidence)
$failedEvidence = @($evidence | Where-Object { $_.ok -eq $false })
$allThrew = (@($results | Where-Object { $_.threw -ne $true }).Count -eq 0)
$hasKeys = @($failedEvidence | Where-Object { [string]$_.stage -like 'negative.keys*' }).Count -gt 0
$hasText = @($failedEvidence | Where-Object { [string]$_.stage -like 'negative.text*' }).Count -gt 0
$hasClick = @($failedEvidence | Where-Object { [string]$_.stage -like 'negative.click*' }).Count -gt 0
$pass = ($results.Count -eq 3 -and $allThrew -and $hasKeys -and $hasText -and $hasClick)
$result = [ordered]@{
    schemaVersion = 1
    at = Get-Sec215UtcNow
    pass = $pass
    results = @($results.ToArray())
    evidence = $evidence
}
Write-Sec215AtomicJson -Path $OutPath -Value $result
if (-not $pass) { exit 1 }
exit 0
