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
Reset-Sec215ActionInputEvidence
$threw = $false
$message = $null
try {
    $null = Assert-Sec215ActionInputGuard -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.guard'
} catch {
    $threw = $true
    $message = $_.Exception.Message
}
$evidence = @(Get-Sec215ActionInputEvidence)
$result = [ordered]@{
    schemaVersion = 1
    at = Get-Sec215UtcNow
    threw = $threw
    message = $message
    evidence = $evidence
}
Write-Sec215AtomicJson -Path $OutPath -Value $result
if (-not $threw) { exit 1 }
exit 0
