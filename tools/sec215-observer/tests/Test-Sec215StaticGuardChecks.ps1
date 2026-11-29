param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-static-guard-20261118'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$checks = New-Object System.Collections.Generic.List[object]
$failures = New-Object System.Collections.Generic.List[string]
function Add-Check([string]$Name, [bool]$Pass, [string]$Detail = '') {
    $checks.Add([ordered]@{ name = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $failures.Add($Name + $(if ($Detail) { ': ' + $Detail } else { '' })) }
    Write-Output (('{0} {1} {2}' -f $(if ($Pass) { 'PASS' } else { 'FAIL' }), $Name, $Detail).Trim())
}
if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }

$ps1 = @(Get-ChildItem -LiteralPath $root -Recurse -Filter '*.ps1' -File)
$astErrors = @()
foreach ($file in $ps1) {
    $tokens = $null; $parseErrors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$tokens, [ref]$parseErrors)
    if (@($parseErrors).Count) { $astErrors += ($file.FullName + ': ' + (@($parseErrors | ForEach-Object { $_.Message }) -join '; ')) }
}
Add-Check 'ast.all_ps1' ($astErrors.Count -eq 0) ('files=' + $ps1.Count + ' errors=' + $astErrors.Count)

$commonPath = Join-Path $root 'Sec215.Actions.Common.ps1'
$enginePath = Join-Path $root 'Invoke-Sec215Action.ps1'
$stubPath = Join-Path $PSScriptRoot 'Stub-InputGuardNegative.ps1'
$helperPath = Join-Path $PSScriptRoot 'Start-Sec215SyntheticWindow.ps1'
$common = Get-Content -LiteralPath $commonPath -Raw -Encoding UTF8
$engine = Get-Content -LiteralPath $enginePath -Raw -Encoding UTF8
$stub = Get-Content -LiteralPath $stubPath -Raw -Encoding UTF8
$helper = Get-Content -LiteralPath $helperPath -Raw -Encoding UTF8

Add-Check 'guard.function' ($common -match 'function Assert-Sec215ActionInputGuard') ''
Add-Check 'guard.key_release' ($common -match 'function Send-SafetyKeyUp' -and $common -match 'function Send-KeyWithRelease') ''
Add-Check 'guard.mouse_release' ($common -match 'function Send-SafetyMouseUp' -and ([regex]::Matches($common, 'Send-SafetyMouseUp')).Count -ge 2) ''
Add-Check 'guard.no_bypass_primitives' (-not ($common -match 'ClickAt|SendCombo')) ''
Add-Check 'guard.send_counter' ($common -match 'function Reset-Sec215ActionSendCount' -and $common -match 'function Get-Sec215ActionSendCount' -and $common -match 'Add-Sec215ActionSendCount') ''
Add-Check 'guard.hit_test' ($common -match 'function Get-Sec215ActionHitTest' -and $common -match '\-HitTest') ''
Add-Check 'guard.pressed_registry' ($common -match 'function Register-Sec215ActionPressedKey' -and $common -match 'function Unregister-Sec215ActionPressedKey' -and $common -match 'function Get-Sec215ActionUnreleasedKeyCount') ''
Add-Check 'guard.process_identity' ($common -match 'function Set-Sec215ActionExpectedProcessIdentity' -and $common -match 'process identity changed') ''
Add-Check 'guard.focused_pid' ($common -match 'focused pid .* != expected') ''
Add-Check 'engine.focus_checked' ($engine -match 'focus failed before action') ''
Add-Check 'engine.no_post_failure_fallback' (-not ($engine -match 'quickSuccess')) ''
Add-Check 'engine.evidence_fields' ($engine -match 'inputEvidence = @\(Get-Sec215ActionInputEvidence\)' -and $engine -match 'foregroundAfter = Get-Sec215ActionForegroundInfo' -and $engine -match 'focusedAfter = Get-Sec215ActionFocusedElement') ''
Add-Check 'engine.send_count_field' ($engine -match 'sendCount = Get-Sec215ActionSendCount') ''
Add-Check 'engine.pressed_keys_field' ($engine -match 'unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount') ''
Add-Check 'engine.stop_on_input_failure' ($engine -match 'input guard/focus failure' -and $engine -match 'STOP_NEW_BUSINESS') ''
Add-Check 'negative.public_entry' ($stub -match 'Send-Sec215ActionKeySequence' -and $stub -match 'Send-Sec215ActionText' -and $stub -match 'Click-Sec215ActionElement') ''
$headlessPath = Join-Path $PSScriptRoot 'Test-Sec215HeadlessInputNegatives.ps1'
$headless = if (Test-Path -LiteralPath $headlessPath) { Get-Content -LiteralPath $headlessPath -Raw -Encoding UTF8 } else { '' }
Add-Check 'negative.headless_public_entry' ($headless -match 'Send-Sec215ActionKeySequence' -and $headless -match 'Send-Sec215ActionText' -and $headless -match 'sendAttemptCount' -and $headless -match 'sendSuccessCount' -and $headless -match 'pressedMouse' -and $headless -match 'unreleasedMouseCount') ''
$actionTestPath = Join-Path $PSScriptRoot 'Test-Sec215ActionEngine.ps1'
$actionTestText = Get-Content -LiteralPath $actionTestPath -Raw -Encoding UTF8
Add-Check 'action.guard_child_evidence' ($actionTestText -match 'guard\.stdout\.log' -and $actionTestText -match 'guard\.stderr\.log' -and $actionTestText -match 'New-Sec215ActionGuardInvocationRecord' -and $actionTestText -match 'guardInvocation' -and $actionTestText -match 'missingResult') ''
Add-Check 'action.target_registration' ($actionTestText -match 'targetRegistration' -and $actionTestText -match 'processStartTimeUtc' -and $actionTestText -match 'executablePath' -and $actionTestText -match 'screenshotStatus' -and $actionTestText -match 'roundStop') ''
Add-Check 'action.guard_foreign_focus' ($common -match 'function Get-Sec215ActionFocusGuardReasons' -and $common -match 'focused pid .* != expected' -and $headless -match 'foreign_focus' -and $headless -match 'Get-Sec215ActionFocusGuardReasons') ''
Add-Check 'action.prefocus_guard_order' ($engine -match 'strict-observe-only' -and $engine -match "strictScope -ne 'dialog'" -and $actionTestText -match '\-RequireOwnedFocus' -and $actionTestText -match "I0001_ACTIVATE") ''
Add-Check 'action.missing_result_unknown' ($common -match 'function New-Sec215ActionAttemptRecord' -and $common -match 'Get-RecordField' -and $headless -match 'partialAttempt' -and $headless -match 'New-Sec215ActionAttemptRecord') ''
Add-Check 'action.screenshot_target_only' (-not ($common -match 'CopyFromScreen') -and $common -match 'printwindow-failed' -and $common -match 'function Get-Sec215ActionScreenshotIdentityReasons' -and $common -match 'identity-changed-after-capture' -and $common -match 'identityCheckedAfterCapture' -and $engine -match 'screenshot-hwnd-unregistered' -and $engine -match 'ScreenshotHwnd' -and $headless -match 'noCopyFromScreen') ''
Add-Check 'action.harness_common_loaded' ($actionTestText -match 'Sec215\.Actions\.Common\.ps1' -and $actionTestText.IndexOf('Sec215.Actions.Common.ps1') -lt $actionTestText.IndexOf('New-Sec215ActionGuardInvocationRecord') -and $actionTestText -match 'New-Sec215ActionAttemptRecord') ''
Add-Check 'action.focus_refusal_midaction' ($common -match 'strict-observe-only' -and $common -match 'Set-Sec215ActionFocusOwnershipRequired' -and $actionTestText -match 'strictRefusals' -and $actionTestText -match 'hardFocusAttempts') ''
$strictFocusBlock = [regex]::Match($common, '(?s)if \(\$script:Sec215ActionFocusOwnershipRequired\) \{.*?return \$false\n        \}').Value
Add-Check 'action.strict_focus_observe_only' ($strictFocusBlock.Length -gt 0 -and -not ($strictFocusBlock -match 'SetForegroundWindowHard\s*\(') -and -not ($strictFocusBlock -match 'AttachThreadInput\s*\(') -and $strictFocusBlock -match 'strict-observe-only') ''
Add-Check 'action.target_ready_gate' ($actionTestText -match 'targetReadyValid' -and $actionTestText -match 'targetIdentityStable' -and $actionTestText -match 'target_registration_valid' -and $actionTestText -match 'guardEvidenceComplete' -and $actionTestText -match 'target registration invalid or identity changed') ''
Add-Check 'action.guard_unknown_focus' ($common -match 'focused pid unavailable' -and $common -match 'focused element unavailable' -and $common -match 'RequireOwnedFocus' -and $headless -match 'guardNullFocus' -and $headless -match 'guardZeroFocus') ''
Add-Check 'action.guard_single_pass' ($actionTestText -match '\$guardPass = ' -and $actionTestText -match 'Add-Check ''input_guard_negative'' \$guardPass' -and $actionTestText -match '\$guardEvidenceComplete = \(\$targetReadyValid -and \$targetIdentityStable -and \$guardPass -and \$blockedFixtureOk\)' -and $actionTestText -match 'guardNamesOk' -and $actionTestText -match 'guardStagesOk' -and $actionTestText -match 'guardAttributionOk' -and $actionTestText -match 'guardPreemptorOk' -and $actionTestText -match 'decoyOk') ''
Add-Check 'action.empty_release_known' ($common -match '\$pressedKeysValue = \$null' -and $common -match '\$pressedMouseValue = \$null' -and $common -match 'pressedKeys = \$pressedKeysValue' -and $common -match 'pressedMouse = \$pressedMouseValue' -and $headless -match 'emptyReleaseOk') ''
Add-Check 'action.screenshot_error_path' ($engine -match 'screenshot-error' -and $engine -match 'screenshotStatus = \$screenshotStatus' -and $engine -match 'Write-Sec215AtomicJson -Path \$ResultPath') ''
$guardStubPath = Join-Path $PSScriptRoot 'Stub-InputGuardNegative.ps1'
$guardStubText = Get-Content -LiteralPath $guardStubPath -Raw -Encoding UTF8
Add-Check 'action.occlusion_registered_decoy' ($common -match 'function Test-Sec215ActionOcclusionAttribution' -and $common -match 'hitRoot -eq \$ExpectedDecoyHwnd' -and $common -match 'hitPid -eq \$ExpectedDecoyPid' -and $guardStubText -match 'DecoyHwnd' -and $guardStubText -match 'Test-Sec215ActionOcclusionAttribution' -and $actionTestText -match '\-DecoyHwnd' -and $headless -match 'childWrong' -and $headless -match 'admissionWrong' -and $headless -match 'childZero' -and $headless -match 'admissionZero') ''
Add-Check 'action.guard_failure_structured' ($guardStubText -match 'FailurePath' -and $guardStubText -match 'New-Sec215ActionGuardFailureRecord' -and $guardStubText -match 'Sec215CompletedResults\.ToArray\(\)' -and $guardStubText -match '-Evidence \$evidence' -and $guardStubText -match 'Sec215CaseState' -and $guardStubText -match 'Sec215EnteredCases' -and $common -match 'function New-Sec215ActionGuardFailureRecord' -and $common -match 'enteredCases = \$EnteredCases' -and $common -match 'evidence = @\(\$Evidence\)' -and $actionTestText -match 'guardFailurePath' -and $actionTestText -match 'firstCause') ''
Add-Check 'action.guard_failure_attribution' ($common -match 'function Resolve-Sec215ActionGuardResult' -and $actionTestText -match 'guard-failure-' -and $actionTestText -match '\[guid\]::NewGuid' -and $actionTestText -match 'Resolve-Sec215ActionGuardResult' -and $actionTestText -match '-FailurePath \$guardFailurePath' -and -not ($actionTestText -match '\.failure\.json') -and $headless -match 'selFailure' -and $headless -match 'selMissing' -and $headless -match 'this-round failure result missing') ''
Add-Check 'action.guard_failure_write_isolated' ($guardStubText -match '(?s)function Write-StubFailure.*?try \{.*?New-Sec215ActionGuardFailureRecord.*?catch \{\}' -and $guardStubText -match 'Write-StubFailure -Stage \$script:Sec215StubStage -ErrorRecord \$_' -and $guardStubText -match '(?s)catch \{\s*Write-StubFailure[^\n]*\n    throw\s*\n\}') ''
Add-Check 'action.blocked_precondition_bound' ($common -match 'function Test-Sec215ActionBlockedPrecondition' -and $common -match 'ActionStartUtc = \$null' -and -not ($common -match '\[string\]\$ActionStartUtc') -and -not ($common -match '\[string\]\$ActionEndUtc') -and $common -match 'EngineStartedAt' -and $common -match 'EngineCompletedAt' -and $common -match 'actual action start' -and $common -match 'focus time order reversed' -and $common -match 'LaunchIdentity' -and $common -match 'PostIdentity' -and $common -match 'isnot \[bool\]' -and $common -match 'initial foreground readback missing' -and $actionTestText -match 'Test-Sec215ActionBlockedPrecondition' -and $actionTestText -match 'blockedCallStart' -and $actionTestText -match 'blockedCallEnd' -and $actionTestText -match 'blockedEngineStartedAt' -and $actionTestText -match 'blockedLaunchIdentity' -and $actionTestText -match 'blockedPostIdentity' -and $headless -match 'blockedMissingTime' -and $headless -match 'blockedBeforeEngine' -and $headless -match 'blockedSequenceReversed' -and $headless -match 'blockedBadBoolean' -and $headless -match 'blockedBadRefusal' -and $headless -match 'blockedActualFromJson' -and $headless -match 'blockedSameSecondRefused' -and $headless -match 'ConvertFrom-Json' -and $headless -match 'failurePost' -and $headless -match 'time-order-invalid' -and $headless -match 'evidence-incomplete') ''
$initialReadinessBlock = [regex]::Match($guardStubText, "(?s)StubStage = 'initial-readiness'.*?StubStage = 'resolve-button'").Value
$initialIdentityCommonBlock = [regex]::Match($common, '(?s)function Get-Sec215ActionInitialIdentityReasons \{.*?\n\}').Value
$initialReadinessCommonBlock = [regex]::Match($common, '(?s)function Get-Sec215ActionInitialReadinessReasons \{.*?\n\}').Value
Add-Check 'action.initial_readiness_shared' ($initialReadinessBlock.Length -gt 0 -and $initialReadinessBlock -match 'Get-Sec215ActionInitialReadinessReasons' -and $guardStubText -match 'ExpectedIdentityPath' -and $guardStubText -match 'expectedRecord' -and -not ($initialReadinessBlock -match 'Focus-Sec215ActionWindow') -and -not ($initialReadinessBlock -match 'SetForegroundWindow') -and -not ($initialReadinessBlock -match 'AttachThreadInput') -and -not ($initialReadinessBlock -match 'SetFocus') -and -not ($initialReadinessBlock -match 'Send-Sec215Action') -and -not ($initialReadinessBlock -match 'Click-Sec215Action') -and $guardStubText -match 'registered window hwnd missing' -and $guardStubText -match 'synthetic window hwnd mismatch' -and $actionTestText -match 'guardExpectedIdentityPath' -and $actionTestText -match '-ExpectedIdentityPath' -and $headless -match 'Get-Sec215ActionInitialReadinessReasons' -and $headless -match 'readinessReady' -and $guardStubText -match 'expected identity path missing' -and $guardStubText -match 'processStartTimeUtc = \$expectedRecord\.processStartTimeUtc' -and -not ($guardStubText -match '\[string\]\$expectedRecord\.processStartTimeUtc') -and -not ($guardStubText -match '\$null -eq \$script:Sec215TargetIdentity') -and $initialIdentityCommonBlock.Length -gt 0 -and $initialIdentityCommonBlock -match 'ConvertTo-Sec215UtcTicks' -and $initialIdentityCommonBlock -match 'identity-creation-time-unavailable' -and $initialIdentityCommonBlock -match 'identity-executable-path-unavailable' -and -not ($initialIdentityCommonBlock -match '\[string\]\$ObservedProcessStartTimeUtc') -and $initialReadinessCommonBlock.Length -gt 0 -and $initialReadinessCommonBlock -match 'Get-Sec215ActionInitialIdentityReasons' -and -not ($initialReadinessCommonBlock -match '\[string\]\$ObservedProcessStartTimeUtc') -and $headless -match 'identityRoundTripPath' -and $headless -match 'identityTickDiffReasons' -and $headless -match 'identityBothMissingReasons' -and $headless -match 'identityLiveReasons') ''
Add-Check 'action.guard_preemptor_order' ($guardStubText -match 'PreemptorProvider' -and $guardStubText -match 'preemptorBeforeSwitch' -and $guardStubText.IndexOf('& $Call') -lt $guardStubText.IndexOf('$preemptor = if ($null -ne $PreemptorProvider)') -and $guardStubText.IndexOf('Focus-Sec215ActionWindow $decoy') -lt $guardStubText.IndexOf('Sec215ActionPreemptorAfter = Get-Sec215ActionForegroundInfo') -and $guardStubText.IndexOf('Sec215ActionPreemptorAfter = Get-Sec215ActionForegroundInfo') -lt $guardStubText.LastIndexOf('Send-Sec215ActionKeySequence')) ''
Add-Check 'helper.no_focus_timer' (-not ($helper -match 'focusTimer')) ''
Add-Check 'helper.topmost_opt_in' ($helper -match '\[switch\]\$TopMost' -and $helper -match 'if \(\$TopMost\) \{ \$form\.TopMost = \$true \}') ''
$baseCommonForHelper = Get-Content -LiteralPath (Join-Path $root 'Sec215.Common.ps1') -Raw -Encoding UTF8
$restoreWaitBaseBlock = [regex]::Match($baseCommonForHelper, '(?s)function Wait-Sec215ForegroundRestoreConfirmation \{.*?\n\}').Value
Add-Check 'helper.child_refusal' ($helper -match 'Sec215ActivationProbe' -and $helper -match 'activationRefused' -and $helper -match '\$child\.TopLevel = \$false' -and $helper -match 'RestoreForegroundHwnd' -and $helper -match 'RestoreTargetPid' -and $helper -match 'foregroundAfterRestore' -and $helper -match '\$child\.Enabled = \$false' -and $helper -match '\$parent\.Enabled = \$false' -and $helper -match 'Wait-Sec215ForegroundRestoreConfirmation' -and $helper -match 'foregroundConfirmed' -and $helper -match 'foregroundAfterConfirm' -and $helper -match 'focusedPidAfterRestore' -and $helper -match 'restoreWaitMs' -and $helper -match 'restoreTimedOut' -and $helper -match 'restoreLateMatch' -and $helper -match 'restoreDeadlineExceeded' -and $helper -match 'readyError' -and $helper -match 'if \(\$null -ne \$restoreConfirm\.focusedPid\)' -and $actionTestText -match '-RestoreForegroundHwnd' -and $actionTestText -match '-RestoreTargetPid' -and $actionTestText -match 'foregroundAfterRestore' -and $actionTestText -match 'foregroundConfirmed' -and $actionTestText -match 'foregroundAfterConfirm' -and $actionTestText -match 'focusedPidAfterRestore' -and $actionTestText -match 'restoreWaitMs' -and $actionTestText -match 'restoreTimedOut' -and $actionTestText -match 'restoreLateMatch' -and $actionTestText -match 'restoreDeadlineExceeded' -and $actionTestText -match 'blockedFixtureOk' -and $actionTestText -match 'childEnabled' -and $actionTestText -match 'parentEnabled' -and $baseCommonForHelper -match 'function Get-Sec215ForegroundRestoreConfirmReasons' -and $baseCommonForHelper -match 'function Wait-Sec215ForegroundRestoreConfirmation' -and $restoreWaitBaseBlock.Length -gt 0 -and $restoreWaitBaseBlock -match '\$deadline' -and $restoreWaitBaseBlock -match 'late match after deadline' -and $restoreWaitBaseBlock -match 'deadline exceeded without match' -and $restoreWaitBaseBlock -match 'deadline exceeded before focus observation' -and $restoreWaitBaseBlock.IndexOf('& $GetForeground)') -lt $restoreWaitBaseBlock.IndexOf('deadline exceeded before focus observation') -and $restoreWaitBaseBlock.IndexOf('deadline exceeded before focus observation') -lt $restoreWaitBaseBlock.IndexOf('& $GetFocusedPid)') -and -not ($restoreWaitBaseBlock -match 'SetForegroundWindow') -and -not ($restoreWaitBaseBlock -match 'AttachThreadInput') -and -not ($restoreWaitBaseBlock -match 'SetFocus') -and -not ($restoreWaitBaseBlock -match 'Focus-Sec215ActionWindow') -and $headless -match 'Wait-Sec215ForegroundRestoreConfirmation' -and $headless -match 'restoreConfirmOk' -and $headless -match 'RestoreConfirmForegrounds' -and $headless -match 'restoreLate' -and $headless -match 'late match after deadline' -and $headless -match 'restoreBeforeFocus' -and $headless -match 'RestoreBeforeFocusCallsAtDeadline' -and $headless -match 'restoreLateParentPositiveCalls') ''
$finalizePath = Join-Path $root 'Finalize-Sec215State.ps1'
$finalizeText = Get-Content -LiteralPath $finalizePath -Raw -Encoding UTF8
Add-Check 'finalize.attribution_bool_distinct' ($finalizeText -cmatch '\$attributionValidBool' -and $finalizeText -cnotmatch '\$attributionValid\s*=') ''
$sessionCommonPath = Join-Path $root 'Sec215.Session.Common.ps1'
$sessionCommonText = Get-Content -LiteralPath $sessionCommonPath -Raw -Encoding UTF8
Add-Check 'ledger.run_binding' ($sessionCommonText -match 'caller not executed in current run' -and $sessionCommonText -match 'callerRunId') ''
Add-Check 'ledger.sha_binding' ($sessionCommonText -match 'resultShaMatches' -and $sessionCommonText -match 'result SHA mismatch with caller record') ''
Add-Check 'ledger.intent_binding' ($sessionCommonText -match 'resultIntentMatches' -and $sessionCommonText -match 'result intentId mismatch') ''
Add-Check 'ledger.caller_window' ($sessionCommonText -match 'resultInsideCallerWindow' -and $sessionCommonText -match 'result timestamp outside caller window') ''
$ledgerProbePath = Join-Path $PSScriptRoot 'Stub-LedgerBindingProbe.ps1'
$ledgerProbe = if (Test-Path -LiteralPath $ledgerProbePath) { Get-Content -LiteralPath $ledgerProbePath -Raw -Encoding UTF8 } else { '' }
Add-Check 'ledger.binding_probe' ($ledgerProbe -match 'sha-mismatch' -and $ledgerProbe -match 'wrong-intent' -and $ledgerProbe -match 'outside-caller-window') ''
$controllerPath = Join-Path $root 'Invoke-Sec215BusinessRound.ps1'
$controllerText = Get-Content -LiteralPath $controllerPath -Raw -Encoding UTF8
Add-Check 'controller.try_finally' ($controllerText -match 'finally \{' -and $controllerText -match 'TestFaultAfterSession') ''

$inputCallSites = @()
foreach ($name in @('SendUnicodeText', 'SendVirtualKey', 'MouseButtonCurrent')) {
    $inputCallSites += @(Select-String -LiteralPath $commonPath -Pattern ('\[Sec215ActionNative\]::' + $name) | ForEach-Object {
        [ordered]@{ name = $name; line = $_.LineNumber; text = $_.Line.Trim() }
    })
}
Add-Check 'input.direct_callsites_recorded' ($inputCallSites.Count -gt 0) ('count=' + $inputCallSites.Count)

$commonLines = Get-Content -LiteralPath $commonPath -Encoding UTF8
$allowedEnclosing = @('Send-Sec215ActionKeySequence', 'Send-Sec215ActionText', 'Send-SafetyMouseUp', 'Click-Sec215ActionElement', 'Click-Sec215ActionPoint')
$enclosure = @()
foreach ($site in $inputCallSites) {
    $enclosing = $null
    for ($i = $site.line - 1; $i -ge 0; $i--) {
        if ($commonLines[$i] -match '^function\s+([A-Za-z0-9_-]+)') { $enclosing = $Matches[1]; break }
    }
    $enclosure += [ordered]@{ name = $site.name; line = $site.line; enclosing = $enclosing; allowed = ($allowedEnclosing -contains $enclosing) }
}
$enclosureBad = @($enclosure | Where-Object { -not $_.allowed })
Add-Check 'input.enclosed_by_wrappers' ($enclosure.Count -ge 3 -and $enclosureBad.Count -eq 0) ('sites=' + $enclosure.Count + ' bad=' + $enclosureBad.Count)

$sendInputDecls = @(Select-String -LiteralPath $commonPath -Pattern 'public static extern uint SendInput')
Add-Check 'input.single_sendinput_pinvoke' ($sendInputDecls.Count -eq 1) ('decls=' + $sendInputDecls.Count)
$otherSendInput = @()
$legacyInput = @()
foreach ($file in $ps1) {
    if ($file.FullName -eq $PSCommandPath) { continue }
    $hits = @(Select-String -LiteralPath $file.FullName -Pattern 'SendInput\s*\(')
    if ($hits.Count -and $file.FullName -ne $commonPath) { $otherSendInput += $hits }
    $legacy = @(Select-String -LiteralPath $file.FullName -Pattern 'keybd_event|mouse_event|\bSendKeys\b' -CaseSensitive)
    if ($legacy.Count) { $legacyInput += $legacy }
}
Add-Check 'input.sendinput_only_common' ($otherSendInput.Count -eq 0) ('hits=' + $otherSendInput.Count)
Add-Check 'input.no_legacy_input_api' ($legacyInput.Count -eq 0) ('hits=' + $legacyInput.Count)

Add-Check 'guard.mouse_registry' ($common -match 'function Register-Sec215ActionPressedMouse' -and $common -match 'function Unregister-Sec215ActionPressedMouse' -and $common -match 'function Get-Sec215ActionUnreleasedMouseCount') ''
Add-Check 'guard.hit_test_same_root' (-not ($common -match 'RequireHitTestOwnership') -and ([regex]::Matches($common, "Move-Sec215ActionCursor[^\r\n]*-Stage \(\`$Stage \+ '\.up'\)")).Count -ge 2 -and $common -match 'function Move-Sec215ActionCursor' -and $common -match 'RequireHitTest \$true') ''
Add-Check 'guard.mouse_release_unregister' ($common -match 'function Send-SafetyMouseUp' -and $common -match 'Unregister-Sec215ActionPressedMouse') ''
Add-Check 'guard.cursor_readback' ($common -match 'public static CURSORRESULT MoveCursorAndRead' -and $common -match 'GetCursorPos' -and $common -match 'cursor position not honored' -and $common -match 'public static CURSORPOS TryGetCursorPoint') ''
Add-Check 'guard.cursor_restore_trusted' ($common -match 'cursor-restore-skipped' -and $common -match 'cursor origin unavailable; restore skipped' -and $common -match 'beforeOk') ''
Add-Check 'guard.up_precheck' (([regex]::Matches($common, "Assert-Sec215ActionInputGuard[^\r\n]*-Stage \(\`$Stage \+ '\.up\.pre'\)")).Count -ge 2) ''
$mouseSendBlock = [regex]::Match($common, '(?s)public static uint MouseButtonCurrent\(.*?\n    \}').Value
Add-Check 'guard.mouse_send_no_move' ($mouseSendBlock.Length -gt 0 -and -not ($mouseSendBlock -match 'SetCursorPos')) ''
Add-Check 'guard.mouse_release_no_move' ($common -match "mode = 'safety-release-no-cursor-move'" -and $common -match 'no registered pressed button; safety release not sent') ''
Add-Check 'guard.no_legacy_mouse_api' (-not ($common -match 'MouseButtonAt')) ''
Add-Check 'focus.evidence' ($common -match 'function Get-Sec215ActionFocusEvidence' -and $engine -match 'focusEvidence = @\(Get-Sec215ActionFocusEvidence\)') ''
Add-Check 'engine.system_input_flag' ($engine -match 'systemInputSent = \(\[int\]\(Get-Sec215ActionSendSuccessCount\) -gt 0\)' -and $engine -match 'systemInputAttempted = \(\[int\]\(Get-Sec215ActionSendAttemptCount\) -gt 0\)') ''
Add-Check 'engine.identity_gate' ($engine -match "if \(-not \(Set-Sec215ActionExpectedProcessIdentity" -and $engine -match "throw 'process identity unavailable'") ''
Add-Check 'engine.mouse_lifecycle_fields' ($engine -match 'pressedMouse = @\(Get-Sec215ActionPressedMouse\)' -and $engine -match 'unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount') ''

$sessionPath = Join-Path $root 'Start-Sec215WorkerSession.ps1'
$innerPath = Join-Path $root 'runtime\inner-observer.ps1'
$outerPath = Join-Path $root 'runtime\outer-host.ps1'
$sessionText = Get-Content -LiteralPath $sessionPath -Raw -Encoding UTF8
$innerText = Get-Content -LiteralPath $innerPath -Raw -Encoding UTF8
$outerText = Get-Content -LiteralPath $outerPath -Raw -Encoding UTF8
Add-Check 'runtime.interval_wiring' ($sessionText -match "'-IntervalMs'" -and $sessionText -match "'-QueryTimeoutMs'" -and $innerText -match "'-IntervalMs'" -and $innerText -match "'-QueryTimeoutMs'") ''
Add-Check 'runtime.priority_readback' ($innerText -match 'workerPriorityReadback' -and $innerText -match 'already High before observer raise' -and $outerText -match 'observerPriorityBefore' -and $outerText -match 'workerPriorityReadback' -and $outerText -match 'inherited High') ''
Add-Check 'runtime.priority_evidence_file' ($innerText -match 'priority-readback\.json' -and $outerText -match 'priority-readback\.json') ''
Add-Check 'runtime.identity_crosscheck' ($innerText -match 'worker identity changed before observer raise' -and $innerText -match 'session identity changed before observer raise' -and $outerText -match 'identity changed across observer raise' -and $sessionText -match 'sessionIdentity') ''
$baseCommonText = Get-Content -LiteralPath (Join-Path $root 'Sec215.Common.ps1') -Raw -Encoding UTF8
Add-Check 'runtime.identity_utc_ticks' ($innerText -match 'ConvertTo-Sec215UtcTicks' -and $outerText -match 'ConvertTo-Sec215UtcTicks' -and -not ($innerText -match '\[string\]\$workerIdentityReadback\.processStartTimeUtc') -and -not ($outerText -match '\[string\]\$workerIdentityNow\.processStartTimeUtc') -and $baseCommonText -match 'function ConvertTo-Sec215UtcTicks') ''
Add-Check 'runtime.end_sequence_fields' ($innerText -match 'endCutWorkerSeq' -and $innerText -match 'finalWorkerSeq' -and $innerText -match 'finalStatus') ''
Add-Check 'runtime.manifest_nonempty' ($innerText -match 'empty core/runtime group' -and $outerText -match 'empty core/runtime group') ''
Add-Check 'runtime.stale_alignment' ($innerText -match 'statusStaleMs' -and $innerText -match '\$EventQueryIntervalMs\*1\.5' -and $outerText -match 'effectiveEventQueryGapWarnMs') ''

$manifestPath = Join-Path $root 'MANIFEST_RUNTIME.json'
$manifest = $null
try { $manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json -ErrorAction Stop } catch {}
$manifestErrors = @()
$manifestPaths = @()
if ($null -eq $manifest) { $manifestErrors += 'manifest unreadable' }
else {
    foreach ($entry in (@($manifest.core) + @($manifest.runtime) + @($manifest.runtimeTests))) {
        if ($null -eq $entry) { continue }
        $manifestPaths += [string]$entry.path
        $p = Join-Path $root ([string]$entry.path)
        if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { $manifestErrors += ('missing ' + $entry.path); continue }
        if ((Get-Item -LiteralPath $p).Length -ne [int64]$entry.bytes) { $manifestErrors += ('bytes ' + $entry.path); continue }
        if ((Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ne [string]$entry.sha256) { $manifestErrors += ('sha ' + $entry.path) }
    }
}
Add-Check 'manifest.entry_integrity' ($manifestErrors.Count -eq 0) ('entries=' + $manifestPaths.Count + ' errors=' + $manifestErrors.Count)
$manifestMust = @('Invoke-Sec215Action.ps1', 'Sec215.Actions.Common.ps1', 'Sec215.Session.Common.ps1', 'Invoke-Sec215BusinessRound.ps1', 'sec215-real-actions.config.json', 'runtime/inner-observer.ps1', 'runtime/outer-host.ps1', 'tests/Test-Sec215NoInputChain.ps1', 'tests/Test-Sec215HandshakeGate.ps1', 'tests/Stub-QtWindow.ps1', 'tests/Sec215.ProcessOwnership.ps1', 'tests/Test-Sec215ProcessOwnership.ps1')
$manifestMissing = @($manifestMust | Where-Object { $manifestPaths -notcontains $_ })
Add-Check 'manifest.covers_final' ($manifestMissing.Count -eq 0) (@($manifestMissing) -join ';')

$chainPath = Join-Path $PSScriptRoot 'Test-Sec215NoInputChain.ps1'
$chainText = if (Test-Path -LiteralPath $chainPath) { Get-Content -LiteralPath $chainPath -Raw -Encoding UTF8 } else { '' }
Add-Check 'chain.harness_present' ($chainText -match 'outer-host\.ps1' -and $chainText -match 'inner-observer\.ps1' -and $chainText -match 'WorkerSession' -and -not ($chainText -match 'Invoke-Sec215Action')) ''
Add-Check 'chain.no_evidence_delete' (-not ($chainText -match 'Remove-Item -LiteralPath \$EvidenceDir') -and $chainText -match "run-") ''
Add-Check 'chain.precleanup_snapshot' ($chainText -match 'PRE_CLEANUP_RESIDUALS' -and $chainText -match 'Get-ChainSnapshot' -and $chainText -match 'forcedCleanup') ''
Add-Check 'chain.ownership_helper' ($chainText -match 'Sec215\.ProcessOwnership\.ps1' -and $chainText -match 'Get-Sec215ProcessOwnership' -and $chainText -match 'Get-ChainSnapshot') ''
Add-Check 'chain.nested_worker_identity' ($chainText -match 'workerIdentity\.identity') ''
Add-Check 'chain.no_pid_termination' (-not ($chainText -match 'Stop-Process -Id')) ''
Add-Check 'chain.same_handle_termination' ($chainText -match 'OpenProcessIdentity' -and $chainText -match 'Test-Sec215HandleIdentity' -and $chainText -match 'TerminateProcessByHandle' -and $chainText -match 'CloseProcessHandle' -and $chainText -match 'terminateRequested' -and $chainText -match 'waitConfirmed' -and $chainText.IndexOf('Test-Sec215HandleIdentity -ExpectedTicks $ExpectedTicks') -lt $chainText.IndexOf('TerminateProcessByHandle($handle.Handle')) ''
Add-Check 'chain.terminable_registered_only' ($chainText -match 'if \(-not \$item\.terminable\) \{ continue \}' -and $chainText -match 'knownRoots\.ContainsKey\(\[int\]\$item\.pid\)' -and $chainText -match 'Stop-ChainOwnedProcess -ProcessId \(\[int\]\$item\.pid\) -ExpectedTicks \$registered\.createdTicks -ExpectedPath') ''
Add-Check 'chain.microsecond_identity' ($chainText -match 'ConvertTo-Sec215MicrosecondTicks' -and $chainText -match 'Test-Sec215HandleIdentity') ''
Add-Check 'chain.observer_launch_identity' ($chainText -match 'OBSERVER_LAUNCH' -and $chainText -match 'Get-Sec215ObserverRootIdentity' -and $chainText -match '-RoundName \$roundName -ObserverScriptSha' -and $chainText -match '-OuterWrapperPid \$expectedOuterPid' -and -not ($chainText -match 'observer-command-binding')) ''
Add-Check 'chain.addcheck_bool_first' ($chainText -match '\$observerBoundOk = ' -and $chainText -match 'Add-Check ''chain\.observer_identity_bound'' \$observerBoundOk') ''
$stopBlock = [regex]::Match($chainText, '(?s)function Stop-ChainOwnedProcess.*?\n\}').Value
Add-Check 'chain.presence_evidence_fail_closed' ($stopBlock.Length -gt 0 -and $stopBlock -match '-ErrorAction Stop' -and $stopBlock -match 'presenceQueryOk' -and $stopBlock -match 'presenceError' -and $stopBlock -match 'Resolve-Sec215StopOutcome' -and -not ($stopBlock -match 'SilentlyContinue')) ''
Add-Check 'chain.outcome_detail_fields' ($chainText -match 'stopResult\.openError' -and $chainText -match 'stopResult\.imageQueryOk' -and $chainText -match 'stopResult\.creationQueryOk' -and $chainText -match 'stopResult\.waitResult' -and $chainText -match 'stopResult\.waitTimedOut' -and $chainText -match 'stopResult\.presenceQueryOk' -and $chainText -match 'cleanupTerminated') ''
Add-Check 'chain.outer_wait_throw_unconfirmed' ($chainText -match 'Resolve-Sec215OuterTerminationOutcome' -and $chainText -match '\$outerWaitError' -and $chainText -match 'outerOutcome\.status -ne ''terminated-confirmed''') ''
$ownershipHelperPath = Join-Path $PSScriptRoot 'Sec215.ProcessOwnership.ps1'
$ownershipHelperText = Get-Content -LiteralPath $ownershipHelperPath -Raw -Encoding UTF8
Add-Check 'ownership.helper_integrity_rules' ($ownershipHelperText -match 'function Test-Sec215HandleIdentity' -and $ownershipHelperText -match 'registered-identity-incomplete' -and $ownershipHelperText -match 'rejectedRootIds' -and $ownershipHelperText -match 'childTicks -lt' -and $ownershipHelperText -match 'presentVerifiedRootIds' -and $ownershipHelperText -match 'function Get-Sec215ObserverRootIdentity') ''
Add-Check 'ownership.stop_outcome_helpers' ($ownershipHelperText -match 'function Resolve-Sec215StopOutcome' -and $ownershipHelperText -match 'function Resolve-Sec215OuterTerminationOutcome' -and $ownershipHelperText -match 'skipped-exited-confirmed' -and $ownershipHelperText -match 'identity-query-failed') ''
$ownershipTestPath = Join-Path $PSScriptRoot 'Test-Sec215ProcessOwnership.ps1'
$ownershipTestText = if (Test-Path -LiteralPath $ownershipTestPath) { Get-Content -LiteralPath $ownershipTestPath -Raw -Encoding UTF8 } else { '' }
Add-Check 'ownership.offline_test' ($ownershipTestText -match 'pureInMemory' -and $ownershipTestText -match 'three_rows' -and $ownershipTestText -match 'empty_time' -and $ownershipTestText -match 'pid_reuse' -and $ownershipTestText -match 'handle_identity' -and $ownershipTestText -match 'absent_root_incomplete' -and $ownershipTestText -match 'orphan_before' -and $ownershipTestText -match 'rejected_root' -and $ownershipTestText -match 'late_descendant\.parent_present' -and $ownershipTestText -match 'late_descendant\.parent_absent' -and $ownershipTestText -match 'observer_identity\.round_rejected' -and $ownershipTestText -match 'observer_identity\.script_rejected' -and $ownershipTestText -match 'observer_identity\.outer_pid_rejected' -and $ownershipTestText -match 'stop_outcome\.presence_query_error_not_exited' -and $ownershipTestText -match 'stop_outcome\.confirmed_exit_recorded' -and $ownershipTestText -match 'stop_outcome\.identity_query_failed_not_open' -and $ownershipTestText -match 'outer_outcome\.wait_throw_requested_unconfirmed' -and $ownershipTestText -match 'chain_summary\.toarray_fields' -and $ownershipTestText -match 'chain_summary\.no_bare_list_wrap' -and $ownershipTestText -match 'chain_summary\.residual_gate_forced') ''
$nativePath = Join-Path $root 'Sec215.Native.cs'
$nativeText = Get-Content -LiteralPath $nativePath -Raw -Encoding UTF8
Add-Check 'native.terminate_wait_semantics' ($nativeText -match 'SYNCHRONIZE' -and $nativeText -match 'OpenError' -and $nativeText -match 'ImageQueryOk' -and $nativeText -match 'CreationQueryOk' -and $nativeText -match 'WaitResult' -and $nativeText -match 'WaitConfirmed' -and $nativeText -match 'WaitTimedOut' -and $nativeText -match 'WaitFailed') ''
Add-Check 'native.same_handle_query' ($nativeText -match 'OpenProcessIdentity' -and $nativeText -match 'QueryFullProcessImageNameW' -and $nativeText -match 'GetProcessTimes') ''
Add-Check 'chain.periodic_query_assertion' ($chainText -match 'periodicQueryCount' -and $chainText -match 'lastQueryState' -and $chainText -match 'firstQuerySeq') ''
Add-Check 'chain.synthetic_labels' ($chainText -match 'synthetic-noinput' -and $chainText -match 'EntryLabel') ''
Add-Check 'chain.identity_binding' ($chainText -match 'token-fixture\.bin' -and $chainText -match 'qt-process-exits' -and $chainText -match 'stubQtExe' -and $chainText -match 'processStartTimeUtc' -and $chainText -match 'executablePath') ''
Add-Check 'chain.entry_label_quoted' ($chainText -match '\$entryLabel' -and $chainText -match 'carry its own quotes' -and $chainText -match 'entry_label_roundtrip') ''
Add-Check 'chain.cleanup_precedes_kill' ($chainText.IndexOf('PRE_CLEANUP_RESIDUALS') -ge 0 -and $chainText.IndexOf('PRE_CLEANUP_RESIDUALS') -lt $chainText.IndexOf('$outerProcess.Kill()') -and $chainText -match 'knownRoots') ''
Add-Check 'chain.end_seq_checks' ($chainText -match 'endCutWorkerSeq' -and $chainText -match 'finalWorkerSeq' -and $chainText -match 'END_CUT') ''
$ctdataHits = @()
foreach ($file in $ps1) {
    if ($file.FullName -eq $PSCommandPath) { continue }
    $hits = @(Select-String -LiteralPath $file.FullName -Pattern 'ctdata' -CaseSensitive)
    if ($hits.Count) { $ctdataHits += $hits }
}
Add-Check 'scope.no_ctdata_paths' ($ctdataHits.Count -eq 0) ('hits=' + $ctdataHits.Count)

$toolFiles = @(Get-ChildItem -LiteralPath $root -Recurse -File)
$badScope = @($toolFiles | Where-Object { $_.Name -ne '.gitattributes' -and $_.Extension -notin @('.ps1', '.cs', '.json', '.md', '.txt') })
Add-Check 'scope.tool_file_types' ($badScope.Count -eq 0) ('bad=' + $badScope.Count)
$productRefs = @()
foreach ($file in $ps1) {
    if ($file.FullName -eq $PSCommandPath) { continue }
    $hits = @(Select-String -LiteralPath $file.FullName -Pattern 'F:\\jicheng|MVVCVTK\\src|CMakeLists\.txt')
    if ($hits.Count) { $productRefs += $hits }
}
Add-Check 'scope.no_product_refs' ($productRefs.Count -eq 0) ('hits=' + $productRefs.Count)

$guardLines = @()
foreach ($pattern in @('function Assert-Sec215ActionInputGuard', 'function Send-Sec215ActionKeySequence', 'function Send-Sec215ActionText', 'function Click-Sec215ActionElement', 'function Click-Sec215ActionPoint', 'function Send-SafetyKeyUp', 'function Send-KeyWithRelease')) {
    $match = Select-String -LiteralPath $commonPath -Pattern ([regex]::Escape($pattern))
    if ($match) { $guardLines += [ordered]@{ pattern = $pattern; line = $match[0].LineNumber } }
}
$engineLines = @()
foreach ($pattern in @('focus failed before action', 'Assert-Sec215ActionInputGuard', 'input guard/focus failure', 'inputEvidence = @\(Get-Sec215ActionInputEvidence\)')) {
    $match = Select-String -LiteralPath $enginePath -Pattern $pattern
    if ($match) { $engineLines += [ordered]@{ pattern = $pattern; line = $match[0].LineNumber } }
}

$result = [ordered]@{
    schemaVersion = 1
    at = [DateTime]::UtcNow.ToString('o')
    toolRoot = $root
    total = $checks.Count
    passed = @($checks | Where-Object { $_.pass }).Count
    failed = $failures.Count
    pass = ($failures.Count -eq 0)
    checks = @($checks.ToArray())
    failures = @($failures.ToArray())
    astErrors = @($astErrors)
    inputCallSites = @($inputCallSites)
    enclosure = @($enclosure)
    manifestErrors = @($manifestErrors)
    guardLines = @($guardLines)
    engineLines = @($engineLines)
}
$outPath = Join-Path $EvidenceDir 'STATIC_CHECKS.json'
$result | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
Write-Output ('SEC215_STATIC_CHECKS ' + $outPath)
if (-not $result.pass) { exit 1 }
exit 0
