param(
    [string]$OutputDir = (Join-Path $PSScriptRoot 'callers'),
    [string]$IntentListPath = (Join-Path $PSScriptRoot 'caller-intents.txt')
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $OutputDir)) { New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null }
$template = Join-Path (Split-Path -Parent $OutputDir) 'caller.template.ps1'
if (-not (Test-Path -LiteralPath $template)) { $template = Join-Path $PSScriptRoot 'caller.template.ps1' }
$intents = @(Get-Content -LiteralPath $IntentListPath -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
foreach ($intent in $intents) {
    $path = Join-Path $OutputDir ($intent + '.caller.ps1')
    $body = @"
param(
    [Parameter(Mandatory=`$true)][string]`$RoundPath,
    [string]`$InputMarkerPath = '',
    [string]`$HardEvidencePath = ''
)
`$template = Join-Path (Split-Path -Parent `$PSScriptRoot) 'caller.template.ps1'
& `$template -RoundPath `$RoundPath -IntentId '$intent' -InputMarkerPath `$InputMarkerPath -HardEvidencePath `$HardEvidencePath
exit `$LASTEXITCODE
"@
    [IO.File]::WriteAllText($path, $body, [Text.UTF8Encoding]::new($false))
}
Write-Output ('SEC215_CALLERS ' + $intents.Count + ' -> ' + $OutputDir)
