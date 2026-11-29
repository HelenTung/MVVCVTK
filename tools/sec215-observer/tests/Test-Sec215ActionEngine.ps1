param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-action-engine-20261118'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$engine = Join-Path $root 'Invoke-Sec215Action.ps1'
$catalog = Join-Path $root 'sec215-real-actions.config.json'
$helper = Join-Path $PSScriptRoot 'Start-Sec215SyntheticWindow.ps1'
$pwsh = (Get-Command pwsh -ErrorAction Stop).Source
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Actions.Common.ps1')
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
function Get-ProcessIdentityRecord([int]$ProcessId) {
    try {
        $process = Get-Process -Id $ProcessId -ErrorAction Stop
        return [ordered]@{
            pid = $ProcessId
            processStartTimeUtc = $process.StartTime.ToUniversalTime().ToString('o')
            executablePath = [string]$process.Path
        }
    } catch { return $null }
}
$targetRegistration = $null
$guardInvocation = $null
$guardExpectedIdentityPath = ''
$roundStop = $null
$blockedPrecondition = $null
$blockedLaunchIdentity = $null
$blockedPostIdentity = $null
$blockedCallStart = ''
$blockedCallEnd = ''
$blockedEngineStartedAt = $null
$blockedEngineCompletedAt = $null
$targetReadyValid = $false
$targetIdentityStable = $false
$actionResults = New-Object System.Collections.Generic.List[object]

if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }
$round = Join-Path $EvidenceDir 'round'
New-Item -ItemType Directory -Force -Path $round | Out-Null
$shots = Join-Path $EvidenceDir 'shots'
New-Item -ItemType Directory -Force -Path $shots | Out-Null
$resultsDir = Join-Path $EvidenceDir 'results'
New-Item -ItemType Directory -Force -Path $resultsDir | Out-Null

$title = 'SEC215-Synthetic-' + [guid]::NewGuid().ToString('N')
$readyPath = Join-Path $EvidenceDir 'window-ready.json'
$stopPath = Join-Path $EvidenceDir 'window-stop.json'
$helperOut = Join-Path $EvidenceDir 'window.stdout.log'
$helperErr = Join-Path $EvidenceDir 'window.stderr.log'
$windowProcess = $null
$decoyProcess = $null
$blockedProcess = $null
$windowPid = 0
try {
    $windowProcess = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', $helper, '-ReadyPath', $readyPath, '-StopPath', $stopPath, '-Title', $title) -PassThru -WindowStyle Normal -RedirectStandardOutput $helperOut -RedirectStandardError $helperErr
    $deadline = (Get-Date).AddSeconds(20)
    while (-not (Test-Path -LiteralPath $readyPath) -and (Get-Date) -lt $deadline -and -not $windowProcess.HasExited) { Start-Sleep -Milliseconds 100 }
    $ready = Read-Json $readyPath
    Add-Check 'synthetic_window_ready' ($null -ne $ready -and [int]$ready.pid -gt 0) $(if ($ready) { 'pid=' + $ready.pid + ' hwnd=' + $ready.hwnd } else { 'no ready file' })
    if ($null -eq $ready) { throw 'synthetic window did not become ready' }
    $windowPid = [int]$ready.pid
    $targetRegistration = [ordered]@{
        hwnd = [int64]$ready.hwnd
        pid = $windowPid
        title = $title
        identity = Get-ProcessIdentityRecord $windowPid
    }
    $targetReadyValid = ([int64]$ready.hwnd -gt 0 -and $windowPid -gt 0 -and $null -ne $targetRegistration.identity -and -not [string]::IsNullOrWhiteSpace([string]$targetRegistration.identity.processStartTimeUtc) -and -not [string]::IsNullOrWhiteSpace([string]$targetRegistration.identity.executablePath))
    Add-Check 'target_registration_valid' $targetReadyValid ('pid=' + $windowPid + ' hwnd=' + [int64]$ready.hwnd + ' identity=' + ($null -ne $targetRegistration.identity))
    $guardExpectedIdentityPath = Join-Path $EvidenceDir 'guard-expected-identity.json'
    Write-Json $guardExpectedIdentityPath ([ordered]@{
        pid = $windowPid
        hwnd = [int64]$ready.hwnd
        processStartTimeUtc = if ($null -ne $targetRegistration.identity) { [string]$targetRegistration.identity.processStartTimeUtc } else { $null }
        executablePath = if ($null -ne $targetRegistration.identity) { [string]$targetRegistration.identity.executablePath } else { $null }
    })

    function Invoke-EngineAction([string]$IntentId, [string]$RoundPath = $round, [switch]$DryRun, [int]$TargetPid = 0, [string]$TargetTitle = '', [int64]$ScreenshotHwnd = 0) {
        if ($TargetPid -le 0) { $TargetPid = $windowPid }
        if ([string]::IsNullOrEmpty($TargetTitle)) { $TargetTitle = $title }
        if ($ScreenshotHwnd -le 0 -and $null -ne $targetRegistration) { $ScreenshotHwnd = [int64]$targetRegistration.hwnd }
        $resultPath = Join-Path $resultsDir ($IntentId + $(if ($DryRun) { '.dryrun' } else { '' }) + '.' + $TargetPid + '.json')
        $args = @('-NoProfile', '-File', $engine, '-RoundPath', $RoundPath, '-IntentId', $IntentId,
            '-CatalogPath', $catalog, '-QtPid', [string]$TargetPid, '-QtProcessName', 'pwsh.exe',
            '-QtWindowTitleContains', $TargetTitle, '-ResultPath', $resultPath, '-ScreenshotDir', $shots,
            '-ScreenshotHwnd', [string]$ScreenshotHwnd)
        if ($DryRun) { $args += '-DryRun' }
        if ($IntentId -ne 'I0001_ACTIVATE') { $args += '-RequireOwnedFocus' }
        $process = Start-Process -FilePath $pwsh -ArgumentList $args -Wait -PassThru -WindowStyle Hidden
        $result = Read-Json $resultPath
        return [pscustomobject]@{ exitCode = $process.ExitCode; result = $result; resultPath = $resultPath }
    }

    $decoyTitle = 'SEC215-Decoy-' + [guid]::NewGuid().ToString('N')
    $decoyReadyPath = Join-Path $EvidenceDir 'decoy-ready.json'
    $decoyStopPath = Join-Path $EvidenceDir 'decoy-stop.json'
    $decoyProcess = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', $helper, '-ReadyPath', $decoyReadyPath, '-StopPath', $decoyStopPath, '-Title', $decoyTitle, '-TopMost', '-CopyBoundsFromHwnd', [string][int64]$ready.hwnd) -PassThru -WindowStyle Normal -RedirectStandardOutput (Join-Path $EvidenceDir 'decoy.stdout.log') -RedirectStandardError (Join-Path $EvidenceDir 'decoy.stderr.log')
    $decoyDeadline = (Get-Date).AddSeconds(20)
    while (-not (Test-Path -LiteralPath $decoyReadyPath) -and (Get-Date) -lt $decoyDeadline -and -not $decoyProcess.HasExited) { Start-Sleep -Milliseconds 100 }
    $decoyReady = Read-Json $decoyReadyPath
    $decoyPid = if ($decoyReady) { [int]$decoyReady.pid } else { 0 }
    if ($null -ne $targetRegistration) {
        $targetRegistration['decoy'] = [ordered]@{
            hwnd = if ($decoyReady) { [int64]$decoyReady.hwnd } else { 0 }
            pid = $decoyPid
            title = $decoyTitle
            identity = if ($decoyPid -gt 0) { Get-ProcessIdentityRecord $decoyPid } else { $null }
        }
    }
    Add-Check 'decoy_window_ready' ($decoyPid -gt 0) $(if ($decoyReady) { 'pid=' + $decoyPid } else { 'no ready file' })

    $blockedTitle = 'SEC215-ChildRefusal-' + [guid]::NewGuid().ToString('N')
    $blockedReadyPath = Join-Path $EvidenceDir 'blocked-ready.json'
    $blockedStopPath = Join-Path $EvidenceDir 'blocked-stop.json'
    $blockedProcess = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', $helper, '-ReadyPath', $blockedReadyPath, '-StopPath', $blockedStopPath, '-Title', $blockedTitle, '-ChildWindow', '-RestoreForegroundHwnd', [string][int64]$ready.hwnd, '-RestoreTargetPid', [string]$windowPid) -PassThru -WindowStyle Normal -RedirectStandardOutput (Join-Path $EvidenceDir 'blocked.stdout.log') -RedirectStandardError (Join-Path $EvidenceDir 'blocked.stderr.log')
    $blockedDeadline = (Get-Date).AddSeconds(20)
    while (-not (Test-Path -LiteralPath $blockedReadyPath) -and (Get-Date) -lt $blockedDeadline -and -not $blockedProcess.HasExited) { Start-Sleep -Milliseconds 100 }
    $blockedReady = Read-Json $blockedReadyPath
    $blockedPid = if ($blockedReady) { [int]$blockedReady.pid } else { 0 }
    if ($null -ne $targetRegistration) {
        $targetRegistration['blocked'] = [ordered]@{
            hwnd = if ($blockedReady) { [int64]$blockedReady.hwnd } else { 0 }
            parentHwnd = if ($blockedReady) { [int64]$blockedReady.parentHwnd } else { 0 }
            pid = $blockedPid
            title = $blockedTitle
            identity = if ($blockedPid -gt 0) { Get-ProcessIdentityRecord $blockedPid } else { $null }
        }
    }
    Add-Check 'child_window_ready' ($blockedPid -gt 0 -and $null -ne $blockedReady -and $blockedReady.childWindow -eq $true) $(if ($blockedReady) { 'pid=' + $blockedPid + ' parent=' + $blockedReady.parentHwnd } else { 'no ready file' })
    $blockedFixtureOk = ($null -ne $blockedReady -and
        $blockedReady.activationAttempted -eq $true -and
        $blockedReady.activationRefused -eq $true -and
        [int64]$blockedReady.foregroundAfterAttempt -ne [int64]$blockedReady.hwnd -and
        $blockedReady.restoreRequested -eq $true -and
        $blockedReady.restoreResult -eq $true -and
        [int]$blockedReady.restoreTargetPid -eq [int]$windowPid -and
        $blockedReady.foregroundConfirmed -eq $true -and
        [int64]$blockedReady.foregroundAfterConfirm -eq [int64]$ready.hwnd -and
        [int]$blockedReady.focusedPidAfterRestore -eq [int]$windowPid -and
        $blockedReady.restoreTimedOut -eq $false -and
        $blockedReady.restoreLateMatch -eq $false -and
        $blockedReady.restoreDeadlineExceeded -eq $false -and
        $null -ne $blockedReady.restoreWaitMs -and [int64]$blockedReady.restoreWaitMs -ge 0 -and
        [string]::IsNullOrEmpty([string]$blockedReady.readyError) -and
        $blockedReady.childEnabled -eq $false -and $blockedReady.parentEnabled -eq $false)
    Add-Check 'child_window_refused_activation' $blockedFixtureOk $(if ($blockedReady) { 'setResult=' + $blockedReady.setForegroundWindowResult + ' foreground=' + $blockedReady.foregroundAfterAttempt + ' target=' + $blockedReady.hwnd + ' restoreResult=' + $blockedReady.restoreResult + ' foregroundAfterRestore=' + $blockedReady.foregroundAfterRestore + ' foregroundConfirmed=' + $blockedReady.foregroundConfirmed + ' foregroundAfterConfirm=' + $blockedReady.foregroundAfterConfirm + ' focusedPidAfterRestore=' + $blockedReady.focusedPidAfterRestore + ' restoreWaitMs=' + $blockedReady.restoreWaitMs + ' restoreTimedOut=' + $blockedReady.restoreTimedOut + ' restoreLateMatch=' + $blockedReady.restoreLateMatch + ' restoreDeadlineExceeded=' + $blockedReady.restoreDeadlineExceeded + ' readyError=' + $blockedReady.readyError + ' childEnabled=' + $blockedReady.childEnabled + ' parentEnabled=' + $blockedReady.parentEnabled } else { 'no ready file' })
    if (-not $blockedFixtureOk -and $null -eq $roundStop) {
        $roundStop = [ordered]@{
            intentId = 'blocked-fixture'; exitCode = 1; resultAvailable = $true; stopRequired = $true
            error = 'blocked fixture foreground confirmation failed: ' + (@($blockedReady.restoreReasons) -join '; ')
            inputSent = $null; sendAttemptCount = $null; sendSuccessCount = $null
            unreleasedKeyCount = $null; unreleasedMouseCount = $null; inputEvidence = $null
        }
    }

    $guardOut = Join-Path $EvidenceDir 'guard-negative.json'
    $guardFailurePath = Join-Path $EvidenceDir ('guard-failure-' + [guid]::NewGuid().ToString('N') + '.json')
    $guardStdout = Join-Path $EvidenceDir 'guard.stdout.log'
    $guardStderr = Join-Path $EvidenceDir 'guard.stderr.log'
    $guardArgs = @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'Stub-InputGuardNegative.ps1'), '-WindowPid', [string]$windowPid, '-WindowHwnd', [string][int64]$ready.hwnd, '-ExpectedIdentityPath', $guardExpectedIdentityPath, '-Title', $title, '-OutPath', $guardOut, '-FailurePath', $guardFailurePath)
    if ($decoyPid -gt 0) { $guardArgs += @('-DecoyPid', [string]$decoyPid, '-DecoyTitle', $decoyTitle, '-DecoyHwnd', [string][int64]$decoyReady.hwnd) }
    $guardProcess = Start-Process -FilePath $pwsh -ArgumentList $guardArgs -Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $guardStdout -RedirectStandardError $guardStderr
    $guardFormalResult = Read-Json $guardOut
    $guardFailureResult = $null
    if ($guardProcess.ExitCode -ne 0 -and (Test-Path -LiteralPath $guardFailurePath -PathType Leaf)) { $guardFailureResult = Read-Json $guardFailurePath }
    $guardSelection = Resolve-Sec215ActionGuardResult -ExitCode $guardProcess.ExitCode -FormalPath $guardOut -FormalResult $guardFormalResult -FailurePath $guardFailurePath -FailureResult $guardFailureResult
    $guard = $guardSelection.result
    $guardResultPath = $guardSelection.path
    $guardInvocation = New-Sec215ActionGuardInvocationRecord -ExitCode $guardProcess.ExitCode -StdoutPath $guardStdout -StderrPath $guardStderr -ResultPath $guardResultPath -Result $guard -FormalPath $guardOut -FormalResult $guardFormalResult -FailurePath $guardFailurePath -FailureResult $guardFailureResult -Selected $guardSelection.selected
    Write-Json (Join-Path $EvidenceDir 'guard-invocation.json') $guardInvocation
    $guardResults = if ($guard) { @($guard.results) } else { @() }
    $decoyOk = ($decoyPid -gt 0 -and $null -ne $decoyReady -and [int64]$decoyReady.hwnd -gt 0 -and $null -ne $targetRegistration -and $null -ne $targetRegistration.decoy -and [int64]$targetRegistration.decoy.hwnd -eq [int64]$decoyReady.hwnd -and $null -ne $targetRegistration.decoy.identity)
    $guardAdmission = Test-Sec215ActionGuardAdmission -Guard $guard -GuardInvocation $guardInvocation -DecoyOk $decoyOk -ExpectedCases 7
    $guardPass = $guardAdmission.pass
    $guardNamesOk = $guardAdmission.namesOk
    $guardStagesOk = $guardAdmission.stagesOk
    $guardAttributionOk = $guardAdmission.attributionOk
    $guardPreemptorOk = $guardAdmission.preemptorOk
    $guardZeroSend = $guardAdmission.zeroSend
    Add-Check 'input_guard_negative' $guardPass ('exit=' + $guardInvocation.exitCode + ' resultExists=' + $guardInvocation.result.exists + ' parsed=' + $guardInvocation.result.parsed + ' missingResult=' + $guardInvocation.missingResult + ' selected=' + $guardSelection.selected + ' formalExists=' + $guardInvocation.formal.exists + ' failureExists=' + $guardInvocation.failure.exists + ' failurePath=' + $guardFailurePath + ' stdout=' + $guardInvocation.stdout.bytes + ' stderr=' + $guardInvocation.stderr.bytes + ' cases=' + $guardResults.Count + ' names=' + $guardNamesOk + ' stages=' + $guardStagesOk + ' attribution=' + $guardAttributionOk + ' preemptor=' + $guardPreemptorOk + ' zeroSend=' + $guardZeroSend + ' decoy=' + $decoyOk + $(if ($guard -and [string]$guard.firstCause) { ' cause=' + [string]$guard.firstCause + ' stage=' + [string]$guard.stage } else { '' }))

    if ($blockedPid -gt 0) {
        $blockedCallStart = (Get-Date).ToUniversalTime().ToString('o')
        $blockedLaunchIdentity = $null
        try {
            if ($blockedProcess) {
                $blockedLaunchIdentity = [ordered]@{
                    pid = [int]$blockedProcess.Id
                    processStartTimeUtc = $blockedProcess.StartTime.ToUniversalTime().ToString('o')
                    executablePath = [string]$blockedProcess.Path
                }
            }
        } catch { $blockedLaunchIdentity = $null }
        $blockedActivate = Invoke-EngineAction 'I0001_ACTIVATE' -TargetPid $blockedPid -TargetTitle $blockedTitle -ScreenshotHwnd ([int64]$blockedReady.hwnd)
        $blockedCallEnd = (Get-Date).ToUniversalTime().ToString('o')
        $blockedPostIdentity = Get-ProcessIdentityRecord $blockedPid
        $blockedEngineStartedAt = if ($blockedActivate.result) { $blockedActivate.result.startedAt } else { $null }
        $blockedEngineCompletedAt = if ($blockedActivate.result) { $blockedActivate.result.completedAt } else { $null }
        $blockedPrecondition = Test-Sec215ActionBlockedPrecondition -Ready $blockedReady -ReadyIdentity $targetRegistration.blocked.identity -LaunchIdentity $blockedLaunchIdentity -PostIdentity $blockedPostIdentity -ActionStartUtc $blockedCallStart -ActionEndUtc $blockedCallEnd -EngineStartedAt $blockedEngineStartedAt -EngineCompletedAt $blockedEngineCompletedAt -FocusEvidence @($blockedActivate.result.focusEvidence)
        $blockedActivateOk = ($blockedPrecondition.ok -eq $true -and $blockedActivate.exitCode -eq 2 -and $null -ne $blockedActivate.result -and $blockedActivate.result.success -eq $false -and $blockedActivate.result.stopRequired -eq $true -and $blockedActivate.result.inputSent -eq $false -and [int]$blockedActivate.result.sendAttemptCount -eq 0 -and [int]$blockedActivate.result.sendSuccessCount -eq 0 -and [string]$blockedActivate.result.error -match 'focus failed before action')
        Add-Check 'activate_denied_fails_closed' $blockedActivateOk $(if ($blockedActivate.result) { 'exit=' + $blockedActivate.exitCode + ' attempts=' + [string]$blockedActivate.result.sendAttemptCount + ' successes=' + [string]$blockedActivate.result.sendSuccessCount + ' classification=' + [string]$blockedPrecondition.classification + ' reasons=' + (@($blockedPrecondition.reasons) -join ';') + ' error=' + [string]$blockedActivate.result.error } else { 'no result classification=' + [string]$blockedPrecondition.classification })
        $blockedOrdinary = Invoke-EngineAction 'I0002_OPEN_IMPORT' -TargetPid $blockedPid -TargetTitle $blockedTitle -ScreenshotHwnd ([int64]$blockedReady.hwnd)
        $ordinaryFocus = if ($blockedOrdinary.result) { @($blockedOrdinary.result.focusEvidence) } else { @() }
        $strictRefusals = @($ordinaryFocus | Where-Object { $_.result -eq 'strict-observe-only' -and @($_.reasons).Count -gt 0 -and $null -eq $_.setResult })
        $hardFocusAttempts = @($ordinaryFocus | Where-Object { $null -ne $_.setResult -or $_.result -eq 'not-foreground' })
        $blockedOrdinaryOk = ($blockedPrecondition.ok -eq $true -and $blockedOrdinary.exitCode -eq 2 -and $null -ne $blockedOrdinary.result -and $blockedOrdinary.result.success -eq $false -and $blockedOrdinary.result.stopRequired -eq $true -and $blockedOrdinary.result.inputSent -eq $false -and [int]$blockedOrdinary.result.sendAttemptCount -eq 0 -and [int]$blockedOrdinary.result.sendSuccessCount -eq 0 -and [string]$blockedOrdinary.result.error -match 'focus failed before action' -and $strictRefusals.Count -ge 1 -and $hardFocusAttempts.Count -eq 0)
        Add-Check 'action_denied_fails_closed' $blockedOrdinaryOk $(if ($blockedOrdinary.result) { 'exit=' + $blockedOrdinary.exitCode + ' attempts=' + [string]$blockedOrdinary.result.sendAttemptCount + ' successes=' + [string]$blockedOrdinary.result.sendSuccessCount + ' strictRefusals=' + $strictRefusals.Count + ' hardFocus=' + $hardFocusAttempts.Count + ' classification=' + [string]$blockedPrecondition.classification + ' error=' + [string]$blockedOrdinary.result.error } else { 'no result classification=' + [string]$blockedPrecondition.classification })
        $activateFocus = if ($blockedActivate.result) { @($blockedActivate.result.focusEvidence) } else { @() }
        Add-Check 'focus_attempts_recorded' (@($activateFocus).Count -ge 2 -and @($activateFocus | Where-Object { $_.foreground -eq $false }).Count -ge 2 -and $strictRefusals.Count -ge 1 -and $hardFocusAttempts.Count -eq 0 -and $blockedPrecondition.ok -eq $true) ('activateAttempts=' + @($activateFocus).Count + ' strictRefusals=' + $strictRefusals.Count + ' hardFocus=' + $hardFocusAttempts.Count + ' classification=' + [string]$blockedPrecondition.classification)
    } else {
        Add-Check 'activate_denied_fails_closed' $false 'no no-activate window'
        Add-Check 'action_denied_fails_closed' $false 'no no-activate window'
        Add-Check 'focus_attempts_recorded' $false 'no no-activate window'
    }
    foreach ($pair in @(@{ Process = $decoyProcess; Stop = $decoyStopPath; Name = 'decoy' }, @{ Process = $blockedProcess; Stop = $blockedStopPath; Name = 'blocked' })) {
        if ($pair.Process) {
            try {
                if (-not (Test-Path -LiteralPath $pair.Stop)) { [IO.File]::WriteAllText($pair.Stop, 'stop', [Text.UTF8Encoding]::new($false)) }
                $null = $pair.Process.WaitForExit(10000)
                if (-not $pair.Process.HasExited) { $pair.Process.Kill(); $null = $pair.Process.WaitForExit(5000) }
            } catch {}
        }
    }
    Add-Check 'aux_windows_cleanup' ((-not $decoyProcess -or $decoyProcess.HasExited) -and (-not $blockedProcess -or $blockedProcess.HasExited)) ''

    $statusPath = Join-Path $round 'event-query-status.json'
    Write-Json $statusPath ([ordered]@{
        schemaVersion = 1
        querySeq = 1
        queryCompletedAt = [DateTime]::UtcNow.ToString('o')
        valid = $true
        eventPublishValid = $true
        newEventsTotal = 0
        lastGoodApplication = 0
        lastGoodSystem = 0
        pendingAttribution = $false
    })

    $dry = Invoke-EngineAction 'I0002_OPEN_IMPORT' -DryRun
    Add-Check 'dryrun_open_import' ($dry.exitCode -eq 0 -and $null -ne $dry.result -and $dry.result.success -eq $true -and $dry.result.dryRun -eq $true -and $dry.result.inputSent -eq $false) $(if ($dry.result) { 'selector=' + $dry.result.selectorUsed + ' exit=' + $dry.exitCode } else { 'no result' })

    $missingRound = Join-Path $EvidenceDir 'round-missing-window'
    New-Item -ItemType Directory -Force -Path $missingRound | Out-Null
    $missingResult = Join-Path $resultsDir 'I0001.missing-window.json'
    $missingArgs = @('-NoProfile', '-File', $engine, '-RoundPath', $missingRound, '-IntentId', 'I0001_ACTIVATE',
        '-CatalogPath', $catalog, '-QtPid', '999999', '-QtProcessName', 'pwsh.exe', '-QtWindowTitleContains', $title,
        '-ResultPath', $missingResult, '-ScreenshotDir', $shots)
    $missingProcess = Start-Process -FilePath $pwsh -ArgumentList $missingArgs -Wait -PassThru -WindowStyle Hidden
    $missing = Read-Json $missingResult
    Add-Check 'missing_window_fails_closed' ($missingProcess.ExitCode -eq 3 -and $null -ne $missing -and $missing.success -eq $false -and [string]$missing.error -match 'window not found') ('exit=' + $missingProcess.ExitCode)

    $noStatusRound = Join-Path $EvidenceDir 'round-no-status'
    New-Item -ItemType Directory -Force -Path $noStatusRound | Out-Null
    $noStatus = Invoke-EngineAction 'I0002_OPEN_IMPORT' -RoundPath $noStatusRound -DryRun
    Add-Check 'no_status_soft' ($noStatus.exitCode -eq 0 -and $null -ne $noStatus.result -and $noStatus.result.success -eq $true -and [string]$noStatus.result.eventStatusBefore.error -eq 'no_status') $(if ($noStatus.result) { 'error=' + $noStatus.result.eventStatusBefore.error } else { 'no result' })

    $invalid = Start-Process -FilePath $pwsh -ArgumentList @('-NoProfile', '-File', $engine, '-RoundPath', $round, '-IntentId', 'I9999_NOT_IN_CATALOG', '-CatalogPath', $catalog, '-QtPid', [string]$windowPid, '-ResultPath', (Join-Path $resultsDir 'invalid.json')) -Wait -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $EvidenceDir 'invalid.stderr.log')
    Add-Check 'invalid_intent_rejected' ($invalid.ExitCode -ne 0) ('exit=' + $invalid.ExitCode)

    $targetIdentityNow = if ($windowPid -gt 0) { Get-ProcessIdentityRecord $windowPid } else { $null }
    $targetIdentityStable = ($targetReadyValid -and $null -ne $targetIdentityNow -and [string]$targetIdentityNow.processStartTimeUtc -eq [string]$targetRegistration.identity.processStartTimeUtc -and [string]$targetIdentityNow.executablePath -eq [string]$targetRegistration.identity.executablePath)
    if (-not $targetIdentityStable -and $null -eq $roundStop) {
        $roundStop = [ordered]@{
            intentId = 'target'; exitCode = 4; resultAvailable = $false; stopRequired = $true
            error = 'target registration invalid or identity changed'
            inputSent = $null; sendAttemptCount = $null; sendSuccessCount = $null
            unreleasedKeyCount = $null; unreleasedMouseCount = $null; inputEvidence = $null
        }
    }
    $guardEvidenceComplete = ($targetReadyValid -and $targetIdentityStable -and $guardPass -and $blockedFixtureOk)
    if (-not $guardEvidenceComplete -and $null -eq $roundStop) {
        $roundStop = [ordered]@{
            intentId = 'guard-negative'; exitCode = $guardInvocation.exitCode
            resultAvailable = [bool]$guardInvocation.result.parsed; stopRequired = $true
            error = 'guard negative not pass: selected=' + $guardSelection.selected + ' cases=' + $guardResults.Count + ' names=' + $guardNamesOk + ' stages=' + $guardStagesOk + ' attribution=' + $guardAttributionOk + ' preemptor=' + $guardPreemptorOk + ' zeroSend=' + $guardZeroSend + ' decoy=' + $decoyOk + $(if ($guard -and [string]$guard.firstCause) { ' cause=' + [string]$guard.firstCause + ' stage=' + [string]$guard.stage } else { '' })
            inputSent = $null; sendAttemptCount = $null; sendSuccessCount = $null
            unreleasedKeyCount = $null; unreleasedMouseCount = $null; inputEvidence = $null
        }
    }
    $intents = @(Get-Content -LiteralPath (Join-Path $root 'caller-intents.txt') -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    if ($guardEvidenceComplete) {
    foreach ($intent in $intents) {
        $run = Invoke-EngineAction $intent
        $actionRecord = New-Sec215ActionAttemptRecord -IntentId $intent -ExitCode $run.exitCode -ResultPath $run.resultPath -RegisteredTarget $targetRegistration -Result $run.result
        $actionResults.Add($actionRecord)
        $missingEvidence = @(@('sendAttemptCount', 'sendSuccessCount', 'unreleasedKeyCount', 'unreleasedMouseCount') | Where-Object { $null -eq $actionRecord[$_] })
        if ($missingEvidence.Count -gt 0) {
            if ($null -eq $roundStop) {
                $roundStop = [ordered]@{
                    intentId = $intent; exitCode = [int]$run.exitCode
                    resultAvailable = [bool]$actionRecord.resultAvailable; stopRequired = $actionRecord.stopRequired
                    error = 'incomplete action evidence: ' + ($missingEvidence -join ',')
                    inputSent = $actionRecord.inputSent; sendAttemptCount = $actionRecord.sendAttemptCount
                    sendSuccessCount = $actionRecord.sendSuccessCount; unreleasedKeyCount = $actionRecord.unreleasedKeyCount
                    unreleasedMouseCount = $actionRecord.unreleasedMouseCount
                    inputEvidence = if ($run.result) { @($run.result.inputEvidence) } else { $null }
                }
            }
            break
        }
        $ok = ($run.exitCode -eq 0 -and $null -ne $run.result -and $run.result.success -eq $true)
        Add-Check ('action.' + $intent) $ok $(if ($run.result) { 'mode=' + [string]$run.result.operation + ' selector=' + [string]$run.result.selectorUsed + ' sendAttempts=' + [string]$run.result.sendAttemptCount + ' sendSuccess=' + [string]$run.result.sendSuccessCount + ' foreground=' + [string]$run.result.foregroundAfter.processId + ' focused=' + [string]$run.result.focusedAfter.processId + ' error=' + [string]$run.result.error } else { 'no result exit=' + $run.exitCode })
        if (-not $ok) {
            $roundStop = [ordered]@{
                intentId = $intent
                exitCode = [int]$run.exitCode
                resultAvailable = [bool]$actionRecord.resultAvailable
                stopRequired = $actionRecord.stopRequired
                error = $actionRecord.error
                inputSent = $actionRecord.inputSent
                sendAttemptCount = $actionRecord.sendAttemptCount
                sendSuccessCount = $actionRecord.sendSuccessCount
                unreleasedKeyCount = $actionRecord.unreleasedKeyCount
                unreleasedMouseCount = $actionRecord.unreleasedMouseCount
                inputEvidence = if ($run.result) { @($run.result.inputEvidence) } else { $null }
            }
            break
        }
    }
    }

    try {
        $shotIntents = @('I0002_OPEN_IMPORT', 'I0003_CHOOSE_FILE', 'I0004_TYPE_RAW_PATH', 'I0005_CONFIRM_RAW_FILE', 'I0020_IMPORT_04_RAW', 'I0022_GENERATE_FORMAL1', 'I0024_FIND_KEEP_FORMAL1_MENU', 'I0026_EXPAND_SURFACE_PAGE_ACTIONS', 'I0027_GENERATE_FORMAL2_SAME_AUTO')
        if ($targetReadyValid -and $targetIdentityStable) {
            foreach ($intent in $shotIntents) {
                $entry = @($actionResults | Where-Object { $_.intentId -eq $intent })[0]
                if ($null -eq $entry) { Add-Check ('screenshot.' + $intent) $false 'no result'; continue }
                $path = [string]$entry.screenshot
                $shotStatus = $entry.screenshotStatus
                $shotOk = ($path -and (Test-Path -LiteralPath $path) -and ((Get-Item -LiteralPath $path).Length -gt 0) -and $null -ne $shotStatus -and $shotStatus.ok -eq $true -and $shotStatus.identityOk -eq $true -and $shotStatus.identityCheckedAfterCapture -eq $true -and [int]$shotStatus.processId -eq [int]$windowPid -and [int64]$shotStatus.handle -eq [int64]$entry.registeredTarget.hwnd)
                Add-Check ('screenshot.' + $intent) $shotOk $(if ($path) { $path + ' status=' + [string]$shotStatus.reason + ' capturedBy=' + [string]$shotStatus.capturedBy } else { 'missing: ' + [string]$shotStatus.reason })
            }
        } else {
            foreach ($intent in $shotIntents) { Add-Check ('screenshot.' + $intent) $false 'target registration invalid or identity changed' }
        }

        try {
            Add-Check 'all_27_actions_attempted' ($actionResults.Count -eq 27) ('count=' + $actionResults.Count)
        } catch {
            Add-Check 'all_27_actions_attempted.error' $false $_.Exception.Message
        }
        try {
            $failedActions = @($actionResults | Where-Object { $_.exitCode -ne 0 -or $_.success -ne $true })
            Add-Check 'all_27_actions_success' ($failedActions.Count -eq 0) ('failed=' + $failedActions.Count)
        } catch {
            Add-Check 'all_27_actions_success.error' $false $_.Exception.Message
        }
    } catch {
        Add-Check 'post_actions' $false $_.Exception.Message
    }
} catch {
    Add-Check 'test_harness' $false $_.Exception.Message
} finally {
    foreach ($aux in @($decoyProcess, $blockedProcess)) {
        try {
            if ($aux -and -not $aux.HasExited) { $aux.Kill(); $null = $aux.WaitForExit(5000) }
        } catch {}
    }
    if ($windowProcess) {
        try {
            if (-not (Test-Path -LiteralPath $stopPath)) { [IO.File]::WriteAllText($stopPath, 'stop', [Text.UTF8Encoding]::new($false)) }
            $deadline = (Get-Date).AddSeconds(10)
            while (-not $windowProcess.HasExited -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 100 }
        } catch {}
        if (-not $windowProcess.HasExited) {
            try { $windowProcess.Kill(); $windowProcess.WaitForExit(5000) } catch {}
            Add-Check 'synthetic_window_cleanup' $false 'forced kill after stop timeout'
        } else {
            Add-Check 'synthetic_window_cleanup' $true 'exited after stop'
        }
    }
}

$pass = ($failures.Count -eq 0)
$summary = [ordered]@{
    at = [DateTime]::UtcNow.ToString('o')
    evidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path
    windowPid = $windowPid
    windowTitle = $title
    targetRegistration = $targetRegistration
    guardInvocation = $guardInvocation
    guardExpectedIdentityPath = $guardExpectedIdentityPath
    blockedPrecondition = $blockedPrecondition
    blockedFixtureConfirmed = $blockedFixtureOk
    blockedLaunchIdentity = $blockedLaunchIdentity
    blockedPostIdentity = $blockedPostIdentity
    blockedCallStartUtc = $blockedCallStart
    blockedCallEndUtc = $blockedCallEnd
    blockedEngineStartedAt = $blockedEngineStartedAt
    blockedEngineCompletedAt = $blockedEngineCompletedAt
    roundStop = $roundStop
    actions = @($actionResults.ToArray())
    total = $checks.Count
    passed = @($checks | Where-Object { $_.pass }).Count
    failed = $failures.Count
    failures = @($failures.ToArray())
    checks = @($checks.ToArray())
}
Write-Json (Join-Path $EvidenceDir 'TEST_RESULT.json') $summary
if (-not $pass) { Write-Output ('SEC215_ACTION_ENGINE_FAIL ' + $failures.Count); exit 1 }
Write-Output 'SEC215_ACTION_ENGINE_PASS'
exit 0
