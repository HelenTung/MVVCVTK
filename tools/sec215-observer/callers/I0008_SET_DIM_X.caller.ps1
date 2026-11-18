param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [string]$InputMarkerPath = '',
    [string]$HardEvidencePath = ''
)
$template = Join-Path (Split-Path -Parent $PSScriptRoot) 'caller.template.ps1'
& $template -RoundPath $RoundPath -IntentId 'I0008_SET_DIM_X' -InputMarkerPath $InputMarkerPath -HardEvidencePath $HardEvidencePath
exit $LASTEXITCODE