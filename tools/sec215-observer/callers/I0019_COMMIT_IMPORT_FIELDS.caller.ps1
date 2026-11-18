param(
    [Parameter(Mandatory=$true)][string]$RoundPath,
    [string]$InputMarkerPath = '',
    [string]$HardEvidencePath = ''
)
$template = Join-Path (Split-Path -Parent $PSScriptRoot) 'caller.template.ps1'
& $template -RoundPath $RoundPath -IntentId 'I0019_COMMIT_IMPORT_FIELDS' -InputMarkerPath $InputMarkerPath -HardEvidencePath $HardEvidencePath
exit $LASTEXITCODE