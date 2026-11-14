param(
    [Parameter(Mandatory=$true)][string]$ConfigPath,
    [Parameter(Mandatory=$true)][string]$OutPath,
    [int64]$LastGoodApplication = 0,
    [int64]$LastGoodSystem = 0,
    [int]$QueryTimeoutMs = 20000,
    [string]$EndCut = '',
    [switch]$Final
)
if (-not $Final -and $LastGoodApplication -gt 0) { Start-Sleep -Seconds 10 }
& (Join-Path $PSScriptRoot 'Stub-Query.ps1') -ConfigPath $ConfigPath -OutPath $OutPath -LastGoodApplication $LastGoodApplication -LastGoodSystem $LastGoodSystem -QueryTimeoutMs $QueryTimeoutMs -EndCut $EndCut -Final:$Final
