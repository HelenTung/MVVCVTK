param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [string]$InputMarkerPath = '',
    [string]$HardEvidencePath = ''
)
$template = Join-Path (Split-Path -Parent $PSScriptRoot) 'caller.template.ps1'
& $template -RoundPath $RoundPath -IntentId 'I0009_TAB_DIM_Y' -InputMarkerPath $InputMarkerPath -HardEvidencePath $HardEvidencePath
exit $LASTEXITCODE