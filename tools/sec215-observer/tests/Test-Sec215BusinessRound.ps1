param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-business-round-20261118'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$controller = Join-Path $root 'Invoke-Sec215BusinessRound.ps1'
$sessionCommon = Join-Path $root 'Sec215.Session.Common.ps1'
$finalize = Join-Path $root 'Finalize-Sec215State.ps1'
$config = Join-Path $root 'sec215.config.json'
$stubQuery = Join-Path $PSScriptRoot 'Stub-Query.ps1'
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
$checks = New-Object System.Collections.Generic.List[object]
$failures = New-Object System.Collections.Generic.List[string]
function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $failures.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}
function Read-Json([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    try { return Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json -ErrorAction Stop } catch { return $null }
}
function Write-Json([string]$Path, $Value) {
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $Value | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $Path -Encoding UTF8
}
function New-FinalResponse([string]$Path) {
    Write-Json $Path ([ordered]@{
        schemaVersion = 1; type = 'final'; at = [DateTime]::UtcNow.ToString('o'); requestedAt = [DateTime]::UtcNow.ToString('o'); endCut = [DateTime]::UtcNow.ToString('o')
        valid = $true; publishValid = $true; finalEventValid = $true
        finalCoverageHigh = [ordered]@{ application = 10; system = 10 }
        maxMatchedId = [ordered]@{ application = 0; system = 0 }
        eventCount = 0; postEndCutCount = 0; cumulativeNewEvents = 0
        query = [ordered]@{
            application = [ordered]@{ log='Application'; valid=$true; fromRecordId=1; coveredHigh=10; maxMatchedId=0; eventCount=0; events=@() }
            system = [ordered]@{ log='System'; valid=$true; fromRecordId=1; coveredHigh=10; maxMatchedId=0; eventCount=0; events=@() }
        }
    })
}
function New-CleanupResult([string]$Path) {
    Write-Json $Path ([ordered]@{ at=[DateTime]::UtcNow.ToString('o'); workerTerminated=$true; workerJobTerminated=$true; queryChildResidual=$false; queryChildPids=@(); error=$null })
}
function New-Ledger([string]$Path, [int]$SuccessCount, [switch]$ForceComplete) {
    $entries = @()
    for ($i = 1; $i -le 27; $i++) {
        $entries += [ordered]@{ intentId = ('I{0:D4}' -f $i); success = ($i -le $SuccessCount); stopRequired = $false; durationMs = 1; resultPath = ('result-{0:D2}.json' -f $i); resultSha256 = ('A' * 64); callerExitCode = 0; callerTimedOut = $false; error = if ($i -le $SuccessCount) { '' } else { 'synthetic failure' } }
    }
    $complete = if ($ForceComplete) { $true } else { ($SuccessCount -eq 27) }
    Write-Json $Path ([ordered]@{
        schemaVersion = 1; round = 'synthetic'; at = [DateTime]::UtcNow.ToString('o'); total = 27
        successCount = $SuccessCount; failedCount = (27 - $SuccessCount); actionsComplete = $complete
        timelinePath = 'x'; timelineSha256 = $null; entries = $entries
    })
}

if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }
try {
    $astFiles = @($controller, $sessionCommon, $finalize, $PSCommandPath)
    $astErrors = @()
    foreach ($file in $astFiles) {
        $tokens = $null; $parseErrors = $null
        [void][System.Management.Automation.Language.Parser]::ParseFile($file, [ref]$tokens, [ref]$parseErrors)
        if (@($parseErrors).Count) { $astErrors += @($parseErrors | ForEach-Object { $file + ': ' + $_.Message }) }
    }
    Add-Check 'ast_zero_errors' (@($astErrors).Count -eq 0) (@($astErrors) -join '; ')

    # 1. Finalize with a 27/27 ledger: complete.
    $roundPass = Join-Path $EvidenceDir 'finalize-pass'; New-Item -ItemType Directory -Force -Path $roundPass | Out-Null
    $responsePass = Join-Path $roundPass 'final-response.json'; New-FinalResponse $responsePass
    $cleanupPass = Join-Path $roundPass 'cleanup.json'; New-CleanupResult $cleanupPass
    $ledgerPass = Join-Path $roundPass 'ledger.json'; New-Ledger $ledgerPass 27
    & $pwsh -NoProfile -File $finalize -FinalResponsePath $responsePass -OutDir $roundPass -CleanupResultPath $cleanupPass -ActionLedgerPath $ledgerPass -AttributionValid 1 -QueueDumpCutoff ([DateTime]::UtcNow.ToString('o')) *> (Join-Path $roundPass 'finalize.log')
    $rcPass = $LASTEXITCODE
    $statePass = Read-Json (Join-Path $roundPass 'FINAL_EVENT_STATE.json')
    Add-Check 'finalize_27.exit_0' ($rcPass -eq 0) ('rc=' + $rcPass)
    Add-Check 'finalize_27.business_round_valid' ($null -ne $statePass -and $statePass.businessRoundValid -eq $true -and $statePass.actionsComplete -eq $true -and $statePass.acceptanceValid -eq $true -and $statePass.completionStatus -eq 'complete') $(if ($statePass) { 'status=' + $statePass.completionStatus } else { 'no state' })

    # 2. Finalize with a 26/1 ledger: NC.
    $roundFail = Join-Path $EvidenceDir 'finalize-fail'; New-Item -ItemType Directory -Force -Path $roundFail | Out-Null
    $responseFail = Join-Path $roundFail 'final-response.json'; New-FinalResponse $responseFail
    $cleanupFail = Join-Path $roundFail 'cleanup.json'; New-CleanupResult $cleanupFail
    $ledgerFail = Join-Path $roundFail 'ledger.json'; New-Ledger $ledgerFail 26
    & $pwsh -NoProfile -File $finalize -FinalResponsePath $responseFail -OutDir $roundFail -CleanupResultPath $cleanupFail -ActionLedgerPath $ledgerFail -AttributionValid 0 -QueueDumpCutoff ([DateTime]::UtcNow.ToString('o')) *> (Join-Path $roundFail 'finalize.log')
    $stateFail = Read-Json (Join-Path $roundFail 'FINAL_EVENT_STATE.json')
    Add-Check 'finalize_26.nc' ($null -ne $stateFail -and $stateFail.actionsComplete -eq $false -and $stateFail.businessRoundValid -eq $false -and $stateFail.acceptanceValid -eq $false -and $stateFail.completionStatus -eq 'NC') $(if ($stateFail) { 'status=' + $stateFail.completionStatus } else { 'no state' })

    # 2b. 26/1 ledger that falsely claims actionsComplete=true must still be NC.
    $roundFake = Join-Path $EvidenceDir 'finalize-fake-complete'; New-Item -ItemType Directory -Force -Path $roundFake | Out-Null
    $responseFake = Join-Path $roundFake 'final-response.json'; New-FinalResponse $responseFake
    $cleanupFake = Join-Path $roundFake 'cleanup.json'; New-CleanupResult $cleanupFake
    $ledgerFake = Join-Path $roundFake 'ledger.json'; New-Ledger $ledgerFake 26 -ForceComplete
    & $pwsh -NoProfile -File $finalize -FinalResponsePath $responseFake -OutDir $roundFake -CleanupResultPath $cleanupFake -ActionLedgerPath $ledgerFake -AttributionValid 1 -QueueDumpCutoff ([DateTime]::UtcNow.ToString('o')) *> (Join-Path $roundFake 'finalize.log')
    $stateFake = Read-Json (Join-Path $roundFake 'FINAL_EVENT_STATE.json')
    Add-Check 'finalize_26_fake_complete.nc' ($null -ne $stateFake -and $stateFake.actionsComplete -eq $false -and $stateFake.businessRoundValid -eq $false -and $stateFake.acceptanceValid -eq $false -and $stateFake.completionStatus -eq 'NC' -and -not [string]::IsNullOrWhiteSpace([string]$stateFake.ledgerError)) $(if ($stateFake) { 'error=' + [string]$stateFake.ledgerError } else { 'no state' })

    # 2c. AttributionValid=false/0/invalid must parse to false and block acceptance.
    foreach ($attributionValue in @('false', '0', 'invalid')) {
        $roundAttr = Join-Path $EvidenceDir ('finalize-attribution-' + $attributionValue)
        New-Item -ItemType Directory -Force -Path $roundAttr | Out-Null
        $responseAttr = Join-Path $roundAttr 'final-response.json'; New-FinalResponse $responseAttr
        $cleanupAttr = Join-Path $roundAttr 'cleanup.json'; New-CleanupResult $cleanupAttr
        $ledgerAttr = Join-Path $roundAttr 'ledger.json'; New-Ledger $ledgerAttr 27
        & $pwsh -NoProfile -File $finalize -FinalResponsePath $responseAttr -OutDir $roundAttr -CleanupResultPath $cleanupAttr -ActionLedgerPath $ledgerAttr -AttributionValid $attributionValue -QueueDumpCutoff ([DateTime]::UtcNow.ToString('o')) *> (Join-Path $roundAttr 'finalize.log')
        $stateAttr = Read-Json (Join-Path $roundAttr 'FINAL_EVENT_STATE.json')
        Add-Check ('attribution.' + $attributionValue + '.false_nc') ($null -ne $stateAttr -and $stateAttr.attributionValid -eq $false -and $stateAttr.businessRoundValid -eq $false -and $stateAttr.acceptanceValid -eq $false -and $stateAttr.completionStatus -eq 'NC') $(if ($stateAttr) { 'attribution=' + [string]$stateAttr.attributionValid } else { 'no state' })
    }

    # 3. Controller -SkipActions lifecycle: real session + stub query, 0/27 ledger, NC.
    $roundSkip = Join-Path $EvidenceDir 'round-skip'; New-Item -ItemType Directory -Force -Path $roundSkip | Out-Null
    & $pwsh -NoProfile -File $controller -RoundPath $roundSkip -SkipActions -QueryScriptPath $stubQuery -ConfigPath $config -FinalQueryWaitMs 15000 -WorkerStopGraceMs 5000 -LastGoodApplication 0 -LastGoodSystem 0 *> (Join-Path $roundSkip 'controller.log')
    $rcSkip = $LASTEXITCODE
    $ledgerSkip = Read-Json (Join-Path $roundSkip 'ACTION_LEDGER.json')
    $finalResponseSkip = Read-Json (Join-Path $roundSkip 'event-final-response.json')
    $finalStateSkip = Read-Json (Join-Path $roundSkip 'FINAL_EVENT_STATE.json')
    $cleanupSkip = Read-Json (Join-Path $roundSkip 'event-session-cleanup.json')
    $acceptSkip = Read-Json (Join-Path $roundSkip 'ROUND_ACCEPTANCE.json')
    Add-Check 'controller_skip.exit_nc' ($rcSkip -eq 2) ('rc=' + $rcSkip)
    Add-Check 'controller_skip.ledger_0_27' ($null -ne $ledgerSkip -and $ledgerSkip.total -eq 27 -and $ledgerSkip.successCount -eq 0 -and $ledgerSkip.actionsComplete -eq $false) $(if ($ledgerSkip) { 'success=' + $ledgerSkip.successCount } else { 'no ledger' })
    Add-Check 'controller_skip.final_response' ($null -ne $finalResponseSkip -and $finalResponseSkip.finalEventValid -eq $true) ''
    Add-Check 'controller_skip.final_state_nc' ($null -ne $finalStateSkip -and $finalStateSkip.finalEventValid -eq $true -and $finalStateSkip.actionsComplete -eq $false -and $finalStateSkip.businessRoundValid -eq $false -and $finalStateSkip.acceptanceValid -eq $false -and $finalStateSkip.completionStatus -eq 'NC') $(if ($finalStateSkip) { 'status=' + $finalStateSkip.completionStatus } else { 'no state' })
    Add-Check 'controller_skip.cleanup' ($null -ne $cleanupSkip -and $cleanupSkip.workerTerminated -eq $true -and $cleanupSkip.workerJobTerminated -eq $true -and $cleanupSkip.queryChildResidual -eq $false) ''
    Add-Check 'controller_skip.acceptance' ($null -ne $acceptSkip -and $acceptSkip.acceptanceValid -eq $false -and $acceptSkip.actionsComplete -eq $false -and $acceptSkip.finalizeExitCode -eq 0) $(if ($acceptSkip) { 'finalize=' + $acceptSkip.finalizeExitCode } else { 'no acceptance' })
    Start-Sleep -Milliseconds 500
    $orphans = @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.IndexOf($roundSkip, [StringComparison]::OrdinalIgnoreCase) -ge 0 -and $_.CommandLine -match 'event-worker\.ps1|Start-Sec215WorkerSession\.ps1|query-increment\.ps1|Stub-Query\.ps1' })
    Add-Check 'controller_skip.no_orphans' ($orphans.Count -eq 0) ('orphans=' + $orphans.Count)

    # 3b. SkipActions must not borrow 27 old success result files.
    $roundOld = Join-Path $EvidenceDir 'round-skip-old-results'; New-Item -ItemType Directory -Force -Path $roundOld | Out-Null
    $oldResultsDir = Join-Path $roundOld 'action-results'; New-Item -ItemType Directory -Force -Path $oldResultsDir | Out-Null
    for ($i = 1; $i -le 27; $i++) {
        Write-Json (Join-Path $oldResultsDir ('I{0:D4}.json' -f $i)) ([ordered]@{
            schemaVersion = 1; intentId = ('I{0:D4}' -f $i); startedAt = [DateTime]::UtcNow.ToString('o'); completedAt = [DateTime]::UtcNow.ToString('o'); success = $true; stopRequired = $false; inputSent = $true; operation = 'old'; error = $null
        })
    }
    & $pwsh -NoProfile -File $controller -RoundPath $roundOld -SkipActions -QueryScriptPath $stubQuery -ConfigPath $config -FinalQueryWaitMs 15000 -WorkerStopGraceMs 5000 -LastGoodApplication 0 -LastGoodSystem 0 *> (Join-Path $roundOld 'controller.log')
    $rcOld = $LASTEXITCODE
    $ledgerOld = Read-Json (Join-Path $roundOld 'ACTION_LEDGER.json')
    Add-Check 'controller_skip_old_results.not_borrowed' ($rcOld -eq 2 -and $null -ne $ledgerOld -and $ledgerOld.total -eq 27 -and $ledgerOld.successCount -eq 0 -and $ledgerOld.actionsComplete -eq $false) $(if ($ledgerOld) { 'success=' + $ledgerOld.successCount } else { 'no ledger' })

    # 3c. Controller fault after session start must still stop/cleanup via finally.
    $roundFault = Join-Path $EvidenceDir 'round-fault-finally'; New-Item -ItemType Directory -Force -Path $roundFault | Out-Null
    & $pwsh -NoProfile -File $controller -RoundPath $roundFault -SkipActions -TestFaultAfterSession -QueryScriptPath $stubQuery -ConfigPath $config -FinalQueryWaitMs 15000 -WorkerStopGraceMs 5000 -LastGoodApplication 0 -LastGoodSystem 0 *> (Join-Path $roundFault 'controller.log')
    $rcFault = $LASTEXITCODE
    $acceptFault = Read-Json (Join-Path $roundFault 'ROUND_ACCEPTANCE.json')
    Add-Check 'controller_fault.finally_cleanup' ($rcFault -eq 2 -and $null -ne $acceptFault -and [string]$acceptFault.error -match 'test fault after session start' -and $acceptFault.sessionExited -eq $true -and $null -ne $acceptFault.cleanup -and $acceptFault.cleanup.workerTerminated -eq $true -and $acceptFault.cleanup.workerJobTerminated -eq $true -and $acceptFault.cleanup.queryChildResidual -eq $false) $(if ($acceptFault) { 'error=' + [string]$acceptFault.error } else { 'no acceptance' })

    # 3d. Session ready timeout must kill + record cleanup/residual, no orphan.
    $probe = Join-Path $PSScriptRoot 'Stub-SessionTimeoutProbe.ps1'
    $timeoutEvidence = Join-Path $EvidenceDir 'session-timeout-probe'
    $timeoutProcess = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', $probe, '-EvidenceDir', $timeoutEvidence) -PassThru -Wait -WindowStyle Hidden -RedirectStandardOutput (Join-Path $EvidenceDir 'session-timeout.stdout.log') -RedirectStandardError (Join-Path $EvidenceDir 'session-timeout.stderr.log')
    $timeoutNegative = Read-Json (Join-Path $timeoutEvidence 'SESSION_TIMEOUT_NEGATIVE.json')
    Add-Check 'session_timeout.kill_cleanup_checked' ($timeoutProcess.ExitCode -eq 0 -and $null -ne $timeoutNegative -and $timeoutNegative.pass -eq $true -and $null -ne $timeoutNegative.timeout -and $timeoutNegative.timeout.exited -eq $true -and $timeoutNegative.orphanCount -eq 0) $(if ($timeoutNegative) { 'orphans=' + $timeoutNegative.orphanCount } else { 'no probe result' })
} catch {
    Add-Check 'test_harness' $false $_.Exception.Message
} finally {
    $leftover = @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.IndexOf($EvidenceDir, [StringComparison]::OrdinalIgnoreCase) -ge 0 -and $_.CommandLine -match 'event-worker\.ps1|Start-Sec215WorkerSession\.ps1' })
    foreach ($p in $leftover) { try { Stop-Process -Id $p.ProcessId -Force -ErrorAction Stop } catch {} }
}

$pass = ($failures.Count -eq 0)
$summary = [ordered]@{
    at = [DateTime]::UtcNow.ToString('o')
    evidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path
    total = $checks.Count
    passed = @($checks | Where-Object { $_.pass }).Count
    failed = $failures.Count
    failures = @($failures.ToArray())
    checks = @($checks.ToArray())
}
$summary | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $EvidenceDir 'TEST_RESULT.json') -Encoding UTF8
if (-not $pass) { Write-Output ('SEC215_BUSINESS_ROUND_FAIL ' + $failures.Count); exit 1 }
Write-Output 'SEC215_BUSINESS_ROUND_PASS'
exit 0
