param(
    [string]$EvidenceDir = 'E:\feature-qt\tmp\sec215-headless-20261118'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Actions.Common.ps1')
Initialize-Sec215ActionUia
if (Test-Path -LiteralPath $EvidenceDir) {
    $existingEvidence = @(Get-ChildItem -LiteralPath $EvidenceDir -Force)
    if ($existingEvidence.Count -gt 0) { $EvidenceDir = Join-Path $EvidenceDir ('run-' + [guid]::NewGuid().ToString('N').Substring(0, 12)) }
}
if (-not (Test-Path -LiteralPath $EvidenceDir)) { New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null }

$results = New-Object System.Collections.Generic.List[object]
function Invoke-HeadlessNegative([string]$Name, [scriptblock]$Call) {
    $attemptBefore = Get-Sec215ActionSendAttemptCount
    $successBefore = Get-Sec215ActionSendSuccessCount
    $threw = $false
    $message = $null
    try { & $Call } catch { $threw = $true; $message = $_.Exception.Message }
    $results.Add([ordered]@{
        name = $Name
        threw = $threw
        message = $message
        sendAttemptDelta = (Get-Sec215ActionSendAttemptCount - $attemptBefore)
        sendSuccessDelta = (Get-Sec215ActionSendSuccessCount - $successBefore)
        sendAttemptCount = Get-Sec215ActionSendAttemptCount
        sendSuccessCount = Get-Sec215ActionSendSuccessCount
        pressedKeys = @(Get-Sec215ActionPressedKeys)
        unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
        pressedMouse = @(Get-Sec215ActionPressedMouse)
        unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
    })
}

# No window: the public wrappers must reject on foreground PID before any SendInput.
Reset-Sec215ActionInputState
Invoke-HeadlessNegative 'keys' { $null = Send-Sec215ActionKeySequence 'Tab' -Window $null -ExpectedProcessId 999999 -Stage 'headless.keys' }
Invoke-HeadlessNegative 'text' { $null = Send-Sec215ActionText 'x' -Window $null -ExpectedProcessId 999999 -Stage 'headless.text' }
Invoke-HeadlessNegative 'ctrl-a' { $null = Send-Sec215ActionKeySequence 'Ctrl+A' -Window $null -ExpectedProcessId 999999 -Stage 'headless.ctrla' }
Invoke-HeadlessNegative 'click-point' { $null = Click-Sec215ActionPoint -X 10 -Y 10 -Window $null -ExpectedProcessId 999999 -Stage 'headless.click-point' }

$evidence = @(Get-Sec215ActionInputEvidence)
$allThrew = (@($results | Where-Object { $_.threw -ne $true }).Count -eq 0)
$allZeroSend = (@($results | Where-Object { [int]$_.sendAttemptDelta -ne 0 -or [int]$_.sendSuccessDelta -ne 0 }).Count -eq 0)
$allZeroPressed = (@($results | Where-Object { [int]$_.unreleasedKeyCount -ne 0 -or [int]$_.unreleasedMouseCount -ne 0 }).Count -eq 0)
$requiredFields = @('pressedMouse', 'unreleasedMouseCount', 'sendAttemptDelta', 'sendSuccessDelta', 'sendAttemptCount', 'sendSuccessCount')
$missingFields = @()
foreach ($entry in $results) {
    foreach ($field in $requiredFields) {
        if ($entry -is [System.Collections.IDictionary]) {
            if (-not $entry.Contains($field)) { $missingFields += ([string]$entry['name'] + ':' + $field) }
        } elseif ($null -eq $entry.PSObject.Properties[$field]) {
            $missingFields += ([string]$entry.name + ':' + $field)
        }
    }
}
$failedEvidence = @($evidence | Where-Object { $_.ok -eq $false })
$hasKeyStage = @($failedEvidence | Where-Object { [string]$_.stage -like 'headless.keys*' }).Count -gt 0
$hasTextStage = @($failedEvidence | Where-Object { [string]$_.stage -like 'headless.text*' }).Count -gt 0
$hasClickStage = @($failedEvidence | Where-Object { [string]$_.stage -like 'headless.click-point*' }).Count -gt 0

# Pure in-memory guard snapshots: foreground correct but a foreign focused element must be
# rejected before any send; a target-owned focus passes.
$focusCases = @(
    [ordered]@{ name = 'foreign_focus'; foreground = [ordered]@{ hwnd = 100; processId = 200; title = 'target' }; focused = [ordered]@{ automationId = 'foreign'; processId = 32116 }; expectedHwnd = [int64]100; expectedPid = 200; expectedProcessId = 0; expectRejected = $true; expectReason = 'focused pid 32116 != expected 200' },
    [ordered]@{ name = 'target_focus'; foreground = [ordered]@{ hwnd = 100; processId = 200; title = 'target' }; focused = [ordered]@{ automationId = 'openVolume'; processId = 200 }; expectedHwnd = [int64]100; expectedPid = 200; expectedProcessId = 0; expectRejected = $false; expectReason = '' },
    [ordered]@{ name = 'foreign_foreground'; foreground = [ordered]@{ hwnd = 555; processId = 32116; title = 'foreign' }; focused = [ordered]@{ automationId = 'openVolume'; processId = 200 }; expectedHwnd = [int64]100; expectedPid = 200; expectedProcessId = 0; expectRejected = $true; expectReason = 'foreground hwnd 555 != expected 100' },
    [ordered]@{ name = 'no_target'; foreground = [ordered]@{ hwnd = 100; processId = 200; title = 'target' }; focused = $null; expectedHwnd = [int64]0; expectedPid = 0; expectedProcessId = 0; expectRejected = $true; expectReason = 'no expected window/process' }
)
$focusResults = @()
foreach ($case in $focusCases) {
    $caseReasons = @(Get-Sec215ActionFocusGuardReasons -Foreground $case.foreground -Focused $case.focused -ExpectedWindowHwnd $case.expectedHwnd -ExpectedWindowPid $case.expectedPid -ExpectedProcessId $case.expectedProcessId)
    $rejected = ($caseReasons.Count -gt 0)
    $focusResults += [ordered]@{
        name = [string]$case.name; rejected = $rejected; expectRejected = [bool]$case.expectRejected
        reasonMatched = ($case.expectReason -eq '' -or @($caseReasons) -contains [string]$case.expectReason)
        reasons = @($caseReasons)
    }
}
$focusOk = (@($focusResults | Where-Object { $_.rejected -ne $_.expectRejected -or -not $_.reasonMatched }).Count -eq 0)

# Guard child evidence: exit code, redirected stdout/stderr and missing-result are traceable.
$guardStdoutPath = Join-Path $EvidenceDir 'fake-guard.stdout.log'
$guardStderrPath = Join-Path $EvidenceDir 'fake-guard.stderr.log'
[IO.File]::WriteAllText($guardStdoutPath, "fake guard stdout`n", [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText($guardStderrPath, "fake guard stderr`n", [Text.UTF8Encoding]::new($false))
$guardInvocation = New-Sec215ActionGuardInvocationRecord -ExitCode 17 -StdoutPath $guardStdoutPath -StderrPath $guardStderrPath -ResultPath (Join-Path $EvidenceDir 'fake-guard.json') -Result ([ordered]@{ pass = $true })
$missingInvocation = New-Sec215ActionGuardInvocationRecord -ExitCode 3 -StdoutPath (Join-Path $EvidenceDir 'absent.stdout.log') -StderrPath (Join-Path $EvidenceDir 'absent.stderr.log') -ResultPath (Join-Path $EvidenceDir 'absent.json') -Result $null
$guardEvidenceOk = ($guardInvocation.exitCode -eq 17 -and $guardInvocation.stdout.exists -eq $true -and $guardInvocation.stderr.exists -eq $true -and [int]$guardInvocation.stdout.bytes -gt 0 -and [int]$guardInvocation.stderr.bytes -gt 0 -and $guardInvocation.result.parsed -eq $true -and $guardInvocation.missingResult -eq $false -and $missingInvocation.exitCode -eq 3 -and $missingInvocation.result.exists -eq $false -and $missingInvocation.missingResult -eq $true -and $missingInvocation.stdout.exists -eq $false)

# Screenshot target rules: registered identity must hold before and after capture; no desktop
# fallback path. Zero-handle call returns a status without touching a desktop.
$commonText = Get-Content -LiteralPath (Join-Path $root 'Sec215.Actions.Common.ps1') -Raw -Encoding UTF8
$fakeIdentity = [ordered]@{ pid = 200; processStartTimeUtc = '2026-11-18T00:00:00.0000000Z'; executablePath = 'C:\fake\pwsh.exe' }
$shotZero = Save-Sec215ActionScreenshot -Handle ([IntPtr]::Zero) -Path (Join-Path $EvidenceDir 'fake-shot.png') -ExpectedIdentity $null
$shotReasonsNoIdentity = @(Get-Sec215ActionScreenshotIdentityReasons -ExpectedIdentity $null -ObservedProcessId 2)
$shotReasonsMismatch = @(Get-Sec215ActionScreenshotIdentityReasons -ExpectedIdentity $fakeIdentity -ObservedProcessId 32116 -ObservedProcessStartTimeUtc $fakeIdentity.processStartTimeUtc -ObservedExecutablePath $fakeIdentity.executablePath)
$shotReasonsMatch = @(Get-Sec215ActionScreenshotIdentityReasons -ExpectedIdentity $fakeIdentity -ObservedProcessId 200 -ObservedProcessStartTimeUtc $fakeIdentity.processStartTimeUtc -ObservedExecutablePath $fakeIdentity.executablePath)
$shotReasonsAfter = @(Get-Sec215ActionScreenshotIdentityReasons -ExpectedIdentity $fakeIdentity -ObservedProcessId 200 -ObservedProcessStartTimeUtc '2026-11-18T00:00:01.0000000Z' -ObservedExecutablePath $fakeIdentity.executablePath)
$shotOk = ($shotZero.ok -eq $false -and $shotZero.reason -eq 'window-handle-missing' -and -not (Test-Path -LiteralPath $shotZero.path) -and $shotReasonsNoIdentity -contains 'identity-unavailable' -and $shotReasonsMismatch -contains 'identity-mismatch' -and $shotReasonsMatch.Count -eq 0 -and $shotReasonsAfter -contains 'identity-changed' -and -not ($commonText -match 'CopyFromScreen') -and $commonText -match 'printwindow-failed' -and $commonText -match 'identity-changed-after-capture')

# Missing engine result keeps send/release counters null (unknown), never zero.
$fakeTarget = [ordered]@{ hwnd = 100; pid = 200; title = 'target'; identity = $fakeIdentity }
$missingAttempt = New-Sec215ActionAttemptRecord -IntentId 'I0002_OPEN_IMPORT' -ExitCode 3 -ResultPath (Join-Path $EvidenceDir 'missing-result.json') -RegisteredTarget $fakeTarget -Result $null
$knownAttempt = New-Sec215ActionAttemptRecord -IntentId 'I0002_OPEN_IMPORT' -ExitCode 0 -ResultPath (Join-Path $EvidenceDir 'known-result.json') -RegisteredTarget $fakeTarget -Result ([ordered]@{ success = $true; stopRequired = $false; inputSent = $true; sendAttemptCount = 3; sendSuccessCount = 3; pressedKeys = @(); unreleasedKeyCount = 0; pressedMouse = @(); unreleasedMouseCount = 0; selectorUsed = 'automationId:openVolume'; selectorTrace = @('selector=automationId:openVolume'); foregroundAfter = $null; focusedAfter = $null; screenshot = 'x.png'; screenshotStatus = $null; error = $null })
$attemptOk = ($missingAttempt.resultAvailable -eq $false -and $null -eq $missingAttempt.sendAttemptCount -and $null -eq $missingAttempt.sendSuccessCount -and $null -eq $missingAttempt.unreleasedKeyCount -and $null -eq $missingAttempt.unreleasedMouseCount -and $null -eq $missingAttempt.inputSent -and $knownAttempt.resultAvailable -eq $true -and $knownAttempt.sendAttemptCount -eq 3 -and $knownAttempt.sendSuccessCount -eq 3 -and $knownAttempt.unreleasedKeyCount -eq 0 -and $knownAttempt.unreleasedMouseCount -eq 0)
$partialAttempt = New-Sec215ActionAttemptRecord -IntentId 'I0004_TYPE_RAW_PATH' -ExitCode 0 -ResultPath (Join-Path $EvidenceDir 'partial-result.json') -RegisteredTarget $fakeTarget -Result ([ordered]@{ success = $true })
$partialOk = ($partialAttempt.resultAvailable -eq $true -and $null -eq $partialAttempt.sendAttemptCount -and $null -eq $partialAttempt.sendSuccessCount -and $null -eq $partialAttempt.unreleasedKeyCount -and $null -eq $partialAttempt.unreleasedMouseCount -and $null -eq $partialAttempt.stopRequired -and $null -eq $partialAttempt.inputSent)
$emptyReleaseAttempt = New-Sec215ActionAttemptRecord -IntentId 'I0002_OPEN_IMPORT' -ExitCode 0 -ResultPath (Join-Path $EvidenceDir 'empty-release.json') -RegisteredTarget $fakeTarget -Result ([ordered]@{ success = $true; stopRequired = $false; inputSent = $true; sendAttemptCount = 1; sendSuccessCount = 1; pressedKeys = @(); unreleasedKeyCount = 0; pressedMouse = @(); unreleasedMouseCount = 0 })
$emptyReleaseRoundTrip = $emptyReleaseAttempt | ConvertTo-Json -Depth 6 | ConvertFrom-Json
$emptyReleaseOk = ($null -ne $emptyReleaseAttempt.pressedKeys -and @($emptyReleaseAttempt.pressedKeys).Count -eq 0 -and $null -ne $emptyReleaseAttempt.pressedMouse -and @($emptyReleaseAttempt.pressedMouse).Count -eq 0 -and $null -ne $emptyReleaseRoundTrip.pressedKeys -and @($emptyReleaseRoundTrip.pressedKeys).Count -eq 0 -and $null -ne $emptyReleaseRoundTrip.pressedMouse -and @($emptyReleaseRoundTrip.pressedMouse).Count -eq 0 -and $null -eq $partialAttempt.pressedKeys -and $null -eq $partialAttempt.pressedMouse)

# Strict observe-only focus: an external switch is rejected with observed foreground/focus;
# a legitimately owned dialog owner (different HWND, same registered identity) passes.
$strictForeignForeground = [ordered]@{ hwnd = 555; processId = 32116; title = 'foreign' }
$strictOwnerForeground = [ordered]@{ hwnd = 100; processId = 200; title = 'dialog' }
$strictForeignFocused = [ordered]@{ automationId = 'chat'; processId = 32116 }
$strictOwnFocused = [ordered]@{ automationId = '1148'; processId = 200 }
$strictForeignReasons = @(Get-Sec215ActionStrictFocusReasons -Foreground $strictForeignForeground -Focused $strictForeignFocused -ExpectedHwnd 100 -ExpectedPid 200 -IdentityReasons @())
$strictOwnerReasons = @(Get-Sec215ActionStrictFocusReasons -Foreground $strictOwnerForeground -Focused $strictOwnFocused -ExpectedHwnd 100 -ExpectedPid 200 -IdentityReasons @())
$strictIdentityReasons = @(Get-Sec215ActionStrictFocusReasons -Foreground $strictOwnerForeground -Focused $strictOwnFocused -ExpectedHwnd 100 -ExpectedPid 200 -IdentityReasons @('identity-changed'))
$strictNullFocusReasons = @(Get-Sec215ActionStrictFocusReasons -Foreground $strictOwnerForeground -Focused $null -ExpectedHwnd 100 -ExpectedPid 200 -IdentityReasons @())
$strictZeroFocusReasons = @(Get-Sec215ActionStrictFocusReasons -Foreground $strictOwnerForeground -Focused ([ordered]@{ automationId = 'x'; processId = 0 }) -ExpectedHwnd 100 -ExpectedPid 200 -IdentityReasons @())
$guardNullFocusReasons = @(Get-Sec215ActionFocusGuardReasons -Foreground $strictOwnerForeground -Focused $null -ExpectedWindowHwnd 100 -ExpectedWindowPid 200 -ExpectedProcessId 0 -RequireOwnedFocus $true)
$guardZeroFocusReasons = @(Get-Sec215ActionFocusGuardReasons -Foreground $strictOwnerForeground -Focused ([ordered]@{ automationId = 'x'; processId = 0 }) -ExpectedWindowHwnd 100 -ExpectedWindowPid 200 -ExpectedProcessId 0 -RequireOwnedFocus $true)
$strictOk = ($strictForeignReasons -contains 'foreground hwnd 555 != owner 100' -and $strictForeignReasons -contains 'focused pid 32116 != owner pid 200' -and $strictOwnerReasons.Count -eq 0 -and $strictIdentityReasons -contains 'identity-changed' -and $strictNullFocusReasons -contains 'focused element unavailable' -and $strictZeroFocusReasons -contains 'focused pid unavailable' -and $guardNullFocusReasons -contains 'focused element unavailable' -and $guardZeroFocusReasons -contains 'focused pid unavailable')
$shotSelectionOk = (@(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd 100 -ResolvedHwnd 100).Count -eq 0 -and @(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd 100 -ResolvedHwnd 200) -contains 'screenshot-hwnd-mismatch' -and @(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd 0 -ResolvedHwnd 100) -contains 'screenshot-hwnd-unregistered')

# Occlusion attribution: hit root/PID must be positive and strictly equal the registered own
# decoy. Fake 9901/990 and 0/0 (registered 3001/300) must reject in both the child attribution
# and the parent admission; only the matching decoy pair passes.
function New-GuardAdmissionFixture([bool]$ClickAttribution) {
    $names = @('keys', 'text', 'click', 'click-point', 'keys-preempted', 'text-preempted', 'click-occluded')
    $results = @($names | ForEach-Object { [ordered]@{ name = $_; threw = $true; sendAttemptDelta = 0; sendSuccessDelta = 0; unreleasedKeyCount = 0; unreleasedMouseCount = 0 } })
    return [ordered]@{
        pass = $true; results = $results
        stageChecks = [ordered]@{ 'negative.keys' = $true; 'negative.text' = $true; 'negative.click' = $true; 'negative.click-point' = $true; 'negative.keys-preempted' = $true; 'negative.text-preempted' = $true; 'negative.click-occluded' = $true }
        attributionChecks = [ordered]@{ 'keys-preempted' = $true; 'text-preempted' = $true; 'click-occluded' = $ClickAttribution }
        preemptorChecks = [ordered]@{ 'keys-preempted' = $true; 'text-preempted' = $true }
    }
}
$fakeGuardInvocation = [ordered]@{ exitCode = 0; stdout = [ordered]@{ exists = $true }; stderr = [ordered]@{ exists = $true }; result = [ordered]@{ exists = $true; parsed = $true } }
$occlusionWrongHwnd = [ordered]@{ foregroundHwnd = 100; hitRootHwnd = 9901; hitPid = 990 }
$occlusionZero = [ordered]@{ foregroundHwnd = 100; hitRootHwnd = 0; hitPid = 0 }
$occlusionMatch = [ordered]@{ foregroundHwnd = 100; hitRootHwnd = 3001; hitPid = 300 }
$childWrong = Test-Sec215ActionOcclusionAttribution -Guard $occlusionWrongHwnd -ExpectedDecoyHwnd 3001 -ExpectedDecoyPid 300 -ExpectedWindowHwnd 100
$childZero = Test-Sec215ActionOcclusionAttribution -Guard $occlusionZero -ExpectedDecoyHwnd 3001 -ExpectedDecoyPid 300 -ExpectedWindowHwnd 100
$childMatch = Test-Sec215ActionOcclusionAttribution -Guard $occlusionMatch -ExpectedDecoyHwnd 3001 -ExpectedDecoyPid 300 -ExpectedWindowHwnd 100
$admissionWrong = (Test-Sec215ActionGuardAdmission -Guard (New-GuardAdmissionFixture $childWrong) -GuardInvocation $fakeGuardInvocation -DecoyOk $true -ExpectedCases 7).pass
$admissionZero = (Test-Sec215ActionGuardAdmission -Guard (New-GuardAdmissionFixture $childZero) -GuardInvocation $fakeGuardInvocation -DecoyOk $true -ExpectedCases 7).pass
$admissionMatch = (Test-Sec215ActionGuardAdmission -Guard (New-GuardAdmissionFixture $childMatch) -GuardInvocation $fakeGuardInvocation -DecoyOk $true -ExpectedCases 7).pass
$occlusionOk = ((-not $childWrong) -and (-not $admissionWrong) -and (-not $childZero) -and (-not $admissionZero) -and $childMatch -and $admissionMatch)
$blockedReadyFixture = [ordered]@{ pid = 300; hwnd = 3001; at = '2026-11-18T00:00:00.0000000Z'; activationAttempted = $true; activationRefused = $true; foregroundAfterAttempt = 9999 }
$blockedIdentityReady = [ordered]@{ pid = 300; processStartTimeUtc = '2026-11-18T00:00:00.0000000Z'; executablePath = 'C:\fake\pwsh.exe' }
$blockedIdentityChanged = [ordered]@{ pid = 301; processStartTimeUtc = '2026-11-18T00:00:01.0000000Z'; executablePath = 'C:\fake\pwsh.exe' }
$blockedStart = '2026-11-18T00:00:00.5000000Z'
$blockedEnd = '2026-11-18T00:00:03.0000000Z'
$blockedEngineStart = '2026-11-18T00:00:00.8000000Z'
$blockedEngineEnd = '2026-11-18T00:00:02.5000000Z'
$focusRefusedHeld = @([ordered]@{ at = '2026-11-18T00:00:01.0000000Z'; hwnd = 3001; foreground = $false; setResult = $true }, [ordered]@{ at = '2026-11-18T00:00:02.0000000Z'; hwnd = 3001; foreground = $false; setResult = $true })
$focusActivatedLater = @([ordered]@{ at = '2026-11-18T00:00:01.0000000Z'; hwnd = 3001; foreground = $false; setResult = $true }, [ordered]@{ at = '2026-11-18T00:00:02.0000000Z'; hwnd = 3001; foreground = $true; setResult = $true })
$focusMissingTime = @([ordered]@{ hwnd = 3001; foreground = $false; setResult = $true })
$focusReversed = @([ordered]@{ at = '2026-11-18T00:00:00.1000000Z'; hwnd = 3001; foreground = $false; setResult = $true })
$focusBeforeEngine = @([ordered]@{ at = '2026-11-18T00:00:00.7000000Z'; hwnd = 3001; foreground = $false; setResult = $true })
$focusSequenceReversed = @([ordered]@{ at = '2026-11-18T00:00:02.0000000Z'; hwnd = 3001; foreground = $false; setResult = $true }, [ordered]@{ at = '2026-11-18T00:00:01.5000000Z'; hwnd = 3001; foreground = $false; setResult = $true })
$focusBareHwnd = @([ordered]@{ hwnd = 3001 })
$blockedRefused = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusRefusedHeld
$blockedActivated = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusActivatedLater
$blockedIdentityMismatch = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityChanged -PostIdentity $blockedIdentityChanged -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusRefusedHeld
$blockedEvidenceMissing = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence @()
$blockedMissingTime = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusMissingTime
$blockedReversed = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusReversed
$blockedBareHwnd = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusBareHwnd
$blockedBeforeEngine = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusBeforeEngine
$blockedSequenceReversed = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusSequenceReversed
$blockedRealIdentity = [ordered]@{ pid = 9832; processStartTimeUtc = '2026-11-18T14:39:46.3367000Z'; executablePath = 'C:\fake\pwsh.exe' }
$blockedRealReady = [ordered]@{ pid = 9832; hwnd = 265120; at = '2026-11-18T14:39:46.9895605Z'; activationAttempted = $true; activationRefused = $true; foregroundAfterAttempt = 461502 }
$blockedRealFocus = @([ordered]@{ at = '2026-11-18T14:39:51.3785762Z'; hwnd = 265120; foreground = $false; setResult = $true }, [ordered]@{ at = '2026-11-18T14:39:51.4439492Z'; hwnd = 265120; foreground = $true; setResult = $true })
$blockedReal = Test-Sec215ActionBlockedPrecondition -Ready $blockedRealReady -ReadyIdentity $blockedRealIdentity -LaunchIdentity $blockedRealIdentity -PostIdentity $blockedRealIdentity -ActionStartUtc '2026-11-18T14:39:50.0000000Z' -ActionEndUtc '2026-11-18T14:39:52.0000000Z' -EngineStartedAt '2026-11-18T14:39:50.4020390Z' -EngineCompletedAt '2026-11-18T14:39:51.5254485Z' -FocusEvidence $blockedRealFocus
$focusBadBoolean = @([ordered]@{ at = '2026-11-18T00:00:01.0000000Z'; hwnd = 3001; foreground = 'false'; setResult = $true })
$blockedBadBoolean = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusBadBoolean
$blockedReadyBadRefusal = [ordered]@{ pid = 300; hwnd = 3001; at = '2026-11-18T00:00:00.0000000Z'; activationAttempted = $true; activationRefused = 'true'; foregroundAfterAttempt = 9999 }
$blockedBadRefusal = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyBadRefusal -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusRefusedHeld
$blockedReadyMissingForeground = [ordered]@{ pid = 300; hwnd = 3001; at = '2026-11-18T00:00:00.0000000Z'; activationAttempted = $true; activationRefused = $true }
$blockedMissingForeground = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyMissingForeground -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence $focusRefusedHeld
$blockedRealJson = @'
{"ready":{"pid":9832,"hwnd":265120,"at":"2026-11-18T14:39:46.9895605Z","activationAttempted":true,"activationRefused":true,"foregroundAfterAttempt":461502},"focus":[{"at":"2026-11-18T14:39:51.3785762Z","hwnd":265120,"foreground":false,"setResult":true},{"at":"2026-11-18T14:39:51.4439492Z","hwnd":265120,"foreground":true,"setResult":true}]}
'@
$blockedRealParsed = $blockedRealJson | ConvertFrom-Json
$blockedRealFromJson = Test-Sec215ActionBlockedPrecondition -Ready $blockedRealParsed.ready -ReadyIdentity $blockedRealIdentity -LaunchIdentity $blockedRealIdentity -PostIdentity $blockedRealIdentity -ActionStartUtc '2026-11-18T14:39:50.0000000Z' -ActionEndUtc '2026-11-18T14:39:52.0000000Z' -EngineStartedAt '2026-11-18T14:39:50.4020390Z' -EngineCompletedAt '2026-11-18T14:39:51.5254485Z' -FocusEvidence @($blockedRealParsed.focus)
$blockedRefusedJson = @'
{"ready":{"pid":300,"hwnd":3001,"at":"2026-11-18T00:00:00Z","activationAttempted":true,"activationRefused":true,"foregroundAfterAttempt":9999},"focus":[{"at":"2026-11-18T00:00:01Z","hwnd":3001,"foreground":false,"setResult":true}]}
'@
$blockedRefusedParsed = $blockedRefusedJson | ConvertFrom-Json
$blockedRefusedFromJson = Test-Sec215ActionBlockedPrecondition -Ready $blockedRefusedParsed.ready -ReadyIdentity $blockedIdentityReady -LaunchIdentity $blockedIdentityReady -PostIdentity $blockedIdentityReady -ActionStartUtc $blockedStart -ActionEndUtc $blockedEnd -EngineStartedAt $blockedEngineStart -EngineCompletedAt $blockedEngineEnd -FocusEvidence @($blockedRefusedParsed.focus)
$blockedActualJson = @'
{"action":{"startedAt":"2026-11-18T14:39:50.402039Z","completedAt":"2026-11-18T14:39:51.5254485Z"},"ready":{"pid":9832,"hwnd":265120,"at":"2026-11-18T14:39:46.9895605Z","activationAttempted":true,"activationRefused":true,"foregroundAfterAttempt":461502},"focus":[{"at":"2026-11-18T14:39:51.3785762Z","hwnd":265120,"foreground":false,"setResult":true},{"at":"2026-11-18T14:39:51.4439492Z","hwnd":265120,"foreground":true,"setResult":true}]}
'@
$blockedActualParsed = $blockedActualJson | ConvertFrom-Json
$blockedActualFromJson = Test-Sec215ActionBlockedPrecondition -Ready $blockedActualParsed.ready -ReadyIdentity $blockedRealIdentity -LaunchIdentity $blockedRealIdentity -PostIdentity $blockedRealIdentity -ActionStartUtc '2026-11-18T14:39:50.0000000Z' -ActionEndUtc '2026-11-18T14:39:52.0000000Z' -EngineStartedAt $blockedActualParsed.action.startedAt -EngineCompletedAt $blockedActualParsed.action.completedAt -FocusEvidence @($blockedActualParsed.focus)
$blockedSameSecondJson = @'
{"action":{"startedAt":"2026-11-18T14:39:51.1000000Z","completedAt":"2026-11-18T14:39:51.4000000Z"},"ready":{"pid":9832,"hwnd":265120,"at":"2026-11-18T14:39:46.9895605Z","activationAttempted":true,"activationRefused":true,"foregroundAfterAttempt":461502},"focus":[{"at":"2026-11-18T14:39:51.2000000Z","hwnd":265120,"foreground":false,"setResult":true}]}
'@
$blockedSameSecondParsed = $blockedSameSecondJson | ConvertFrom-Json
$blockedSameSecondRefused = Test-Sec215ActionBlockedPrecondition -Ready $blockedSameSecondParsed.ready -ReadyIdentity $blockedRealIdentity -LaunchIdentity $blockedRealIdentity -PostIdentity $blockedRealIdentity -ActionStartUtc '2026-11-18T14:39:51.0000000Z' -ActionEndUtc '2026-11-18T14:39:51.5000000Z' -EngineStartedAt $blockedSameSecondParsed.action.startedAt -EngineCompletedAt $blockedSameSecondParsed.action.completedAt -FocusEvidence @($blockedSameSecondParsed.focus)
$blockedSameSecondActivated = Test-Sec215ActionBlockedPrecondition -Ready $blockedSameSecondParsed.ready -ReadyIdentity $blockedRealIdentity -LaunchIdentity $blockedRealIdentity -PostIdentity $blockedRealIdentity -ActionStartUtc '2026-11-18T14:39:51.0000000Z' -ActionEndUtc '2026-11-18T14:39:51.5000000Z' -EngineStartedAt $blockedSameSecondParsed.action.startedAt -EngineCompletedAt $blockedSameSecondParsed.action.completedAt -FocusEvidence @([ordered]@{ at = '2026-11-18T14:39:51.2000000Z'; hwnd = 265120; foreground = $true; setResult = $true })
$blockedPreconditionOk = ($blockedRefused.ok -eq $true -and $blockedRefused.classification -eq 'refused-and-held' -and $blockedActivated.ok -eq $false -and $blockedActivated.classification -eq 'initially-refused-then-activated' -and $blockedIdentityMismatch.ok -eq $false -and $blockedIdentityMismatch.classification -eq 'identity-mismatch' -and $blockedEvidenceMissing.ok -eq $false -and $blockedEvidenceMissing.classification -eq 'evidence-incomplete' -and $blockedMissingTime.ok -eq $false -and $blockedMissingTime.classification -eq 'evidence-incomplete' -and $blockedReversed.ok -eq $false -and $blockedReversed.classification -eq 'time-order-invalid' -and $blockedBareHwnd.ok -eq $false -and $blockedBareHwnd.classification -eq 'evidence-incomplete' -and $blockedReal.ok -eq $false -and $blockedReal.classification -eq 'initially-refused-then-activated' -and $blockedBadBoolean.ok -eq $false -and $blockedBadBoolean.classification -eq 'evidence-incomplete' -and $blockedBadRefusal.ok -eq $false -and $blockedBadRefusal.classification -eq 'evidence-incomplete' -and $blockedMissingForeground.ok -eq $false -and $blockedMissingForeground.classification -eq 'evidence-incomplete' -and $blockedRealFromJson.ok -eq $false -and $blockedRealFromJson.classification -eq 'initially-refused-then-activated' -and $blockedRefusedFromJson.ok -eq $true -and $blockedRefusedFromJson.classification -eq 'refused-and-held' -and $blockedActualFromJson.ok -eq $false -and $blockedActualFromJson.classification -eq 'initially-refused-then-activated' -and $blockedSameSecondRefused.ok -eq $true -and $blockedSameSecondRefused.classification -eq 'refused-and-held' -and $blockedSameSecondActivated.ok -eq $false -and $blockedSameSecondActivated.classification -eq 'initially-refused-then-activated' -and $blockedBeforeEngine.ok -eq $false -and $blockedBeforeEngine.classification -eq 'time-order-invalid' -and $blockedSequenceReversed.ok -eq $false -and $blockedSequenceReversed.classification -eq 'time-order-invalid')
$readinessReady = @(Get-Sec215ActionInitialReadinessReasons -Foreground $strictOwnerForeground -Focused $strictOwnFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $fakeIdentity -ObservedProcessId 200 -ObservedProcessStartTimeUtc $fakeIdentity.processStartTimeUtc -ObservedExecutablePath $fakeIdentity.executablePath)
$readinessExternal = @(Get-Sec215ActionInitialReadinessReasons -Foreground $strictForeignForeground -Focused $strictOwnFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $fakeIdentity -ObservedProcessId 200 -ObservedProcessStartTimeUtc $fakeIdentity.processStartTimeUtc -ObservedExecutablePath $fakeIdentity.executablePath)
$readinessNullFocus = @(Get-Sec215ActionInitialReadinessReasons -Foreground $strictOwnerForeground -Focused $null -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $fakeIdentity -ObservedProcessId 200 -ObservedProcessStartTimeUtc $fakeIdentity.processStartTimeUtc -ObservedExecutablePath $fakeIdentity.executablePath)
$readinessIdentity = @(Get-Sec215ActionInitialReadinessReasons -Foreground $strictOwnerForeground -Focused $strictOwnFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $fakeIdentity -ObservedProcessId 200 -ObservedProcessStartTimeUtc '2026-11-18T00:00:01.0000000Z' -ObservedExecutablePath $fakeIdentity.executablePath)
$readinessOk = ($readinessReady.Count -eq 0 -and $readinessExternal -contains 'foreground hwnd 555 != owner 100' -and $readinessNullFocus -contains 'focused element unavailable' -and $readinessIdentity -contains 'identity-changed')

# Parent Write-Json -> child Read-Json round trip for the registered identity file: the parent
# writes the ISO creation UTC as a string, the child's ConvertFrom-Json returns a DateTime, and
# the initial readiness judgment must compare exact UTC ticks. These samples use the same write
# and read expressions as Test-Sec215ActionEngine.ps1 and Stub-InputGuardNegative.ps1.
$identityRoundTripDir = Join-Path $EvidenceDir 'identity-round-trip'
New-Item -ItemType Directory -Force -Path $identityRoundTripDir | Out-Null
$identityRoundTripPath = Join-Path $identityRoundTripDir 'guard-expected-identity.json'
([ordered]@{ pid = 200; hwnd = 100; processStartTimeUtc = '2026-11-18T14:39:44.5606524Z'; executablePath = 'C:\fake\pwsh.exe' }) | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $identityRoundTripPath -Encoding UTF8
$identityRoundTripRecord = Get-Content -LiteralPath $identityRoundTripPath -Raw -Encoding UTF8 | ConvertFrom-Json
$identityRoundTripForeground = [ordered]@{ hwnd = 100; processId = 200; title = 'round-trip' }
$identityRoundTripFocused = [ordered]@{ automationId = 'openVolume'; processId = 200 }
$identityRoundTripReasons = @(Get-Sec215ActionInitialReadinessReasons -Foreground $identityRoundTripForeground -Focused $identityRoundTripFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $identityRoundTripRecord -ObservedProcessId 200 -ObservedProcessStartTimeUtc '2026-11-18T14:39:44.5606524Z' -ObservedExecutablePath 'C:\fake\pwsh.exe')
$identityRoundTripTicks = ConvertTo-Sec215UtcTicks $identityRoundTripRecord.processStartTimeUtc
$identityRoundTripDate = ($identityRoundTripRecord.processStartTimeUtc -is [datetime])
$identityRoundTripSubsecond = ($null -ne $identityRoundTripTicks -and ([int64]$identityRoundTripTicks % 10000000) -ne 0)
$identityTickShift = [ordered]@{ pid = [int]$identityRoundTripRecord.pid; processStartTimeUtc = ([datetime]$identityRoundTripRecord.processStartTimeUtc).AddTicks(1); executablePath = [string]$identityRoundTripRecord.executablePath }
$identityTickDiffReasons = @(Get-Sec215ActionInitialReadinessReasons -Foreground $identityRoundTripForeground -Focused $identityRoundTripFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $identityTickShift -ObservedProcessId 200 -ObservedProcessStartTimeUtc '2026-11-18T14:39:44.5606524Z' -ObservedExecutablePath 'C:\fake\pwsh.exe')
$identityMissingPath = Join-Path $identityRoundTripDir 'guard-expected-identity-missing.json'
([ordered]@{ pid = 200; hwnd = 100; processStartTimeUtc = $null; executablePath = $null }) | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $identityMissingPath -Encoding UTF8
$identityMissingRecord = Get-Content -LiteralPath $identityMissingPath -Raw -Encoding UTF8 | ConvertFrom-Json
$identityBothMissingReasons = @(Get-Sec215ActionInitialReadinessReasons -Foreground $identityRoundTripForeground -Focused $identityRoundTripFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $identityMissingRecord -ObservedProcessId 200 -ObservedProcessStartTimeUtc '' -ObservedExecutablePath '')
$identityObservedMissingReasons = @(Get-Sec215ActionInitialReadinessReasons -Foreground $identityRoundTripForeground -Focused $identityRoundTripFocused -ExpectedHwnd 100 -ExpectedPid 200 -ExpectedIdentity $identityRoundTripRecord -ObservedProcessId 200 -ObservedProcessStartTimeUtc '' -ObservedExecutablePath 'C:\fake\pwsh.exe')
$identityLivePath = Join-Path $identityRoundTripDir 'guard-expected-identity-live.json'
$identityLiveProcess = Get-Process -Id $PID
$identityLiveStart = $identityLiveProcess.StartTime.ToUniversalTime().ToString('o')
$identityLiveExecutable = [string]$identityLiveProcess.Path
([ordered]@{ pid = $PID; hwnd = 100; processStartTimeUtc = $identityLiveStart; executablePath = $identityLiveExecutable }) | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $identityLivePath -Encoding UTF8
$identityLiveRecord = Get-Content -LiteralPath $identityLivePath -Raw -Encoding UTF8 | ConvertFrom-Json
$identityLiveObserved = Get-Process -Id $PID
$identityLiveObservedStart = $identityLiveObserved.StartTime.ToUniversalTime().ToString('o')
$identityLiveReasons = @(Get-Sec215ActionInitialReadinessReasons -Foreground ([ordered]@{ hwnd = 100; processId = $PID; title = 'round-trip-live' }) -Focused ([ordered]@{ automationId = 'openVolume'; processId = $PID }) -ExpectedHwnd 100 -ExpectedPid $PID -ExpectedIdentity $identityLiveRecord -ObservedProcessId $PID -ObservedProcessStartTimeUtc $identityLiveObservedStart -ObservedExecutablePath ([string]$identityLiveObserved.Path))
$readinessRoundTripOk = ($identityRoundTripDate -and $identityRoundTripSubsecond -and $identityRoundTripReasons.Count -eq 0 -and $identityTickDiffReasons -contains 'identity-changed' -and $identityBothMissingReasons -contains 'identity-creation-time-unavailable' -and $identityBothMissingReasons -contains 'identity-executable-path-unavailable' -and $identityObservedMissingReasons -contains 'identity-creation-time-unavailable' -and $identityLiveReasons.Count -eq 0)
$readinessOk = ($readinessOk -and $readinessRoundTripOk)

# V24/V25: bounded read-only foreground-restore confirmation. The blocked fixture and this
# substitute call the same Wait-Sec215ForegroundRestoreConfirmation function. The samples
# cover cross-queue convergence, the bounded never-matched timeout, and a match that is read
# only after the single monotonic deadline (late match must fail and say so).
$script:RestoreConfirmIndex = 0
$script:RestoreConfirmForegrounds = @([int64]555, [int64]100)
$script:RestoreConfirmFocusedPids = @(300, 200)
$script:RestoreConfirmClock = [int64]0
$restoreConverge = Wait-Sec215ForegroundRestoreConfirmation -RestoreHwnd 100 -TargetPid 200 -TimeoutMs 100 -PollMs 20 `
    -GetForeground { [int64]$script:RestoreConfirmForegrounds[[Math]::Min($script:RestoreConfirmIndex, $script:RestoreConfirmForegrounds.Count - 1)] } `
    -GetFocusedPid { $value = [int]$script:RestoreConfirmFocusedPids[[Math]::Min($script:RestoreConfirmIndex, $script:RestoreConfirmFocusedPids.Count - 1)]; $script:RestoreConfirmIndex++; return $value } `
    -Pump { } `
    -GetNowMs { [int64]$script:RestoreConfirmClock } `
    -WaitMs { param($ms) $script:RestoreConfirmClock += [int64]$ms }
$script:RestoreTimeoutClock = [int64]0
$restoreTimeout = Wait-Sec215ForegroundRestoreConfirmation -RestoreHwnd 100 -TargetPid 200 -TimeoutMs 100 -PollMs 20 `
    -GetForeground { [int64]555 } `
    -GetFocusedPid { [int]300 } `
    -Pump { } `
    -GetNowMs { [int64]$script:RestoreTimeoutClock } `
    -WaitMs { param($ms) $script:RestoreTimeoutClock += [int64]$ms }
$script:RestoreLateIndex = 0
$script:RestoreLateClock = [int64]0
$restoreLate = Wait-Sec215ForegroundRestoreConfirmation -RestoreHwnd 100 -TargetPid 200 -TimeoutMs 100 -PollMs 20 `
    -GetForeground { if ($script:RestoreLateIndex -eq 0) { return [int64]555 }; return [int64]100 } `
    -GetFocusedPid { if ($script:RestoreLateIndex -eq 0) { $script:RestoreLateIndex = 1; return [int]300 }; $script:RestoreLateClock = [int64]120; return [int]200 } `
    -Pump { } `
    -GetNowMs { [int64]$script:RestoreLateClock } `
    -WaitMs { param($ms) $script:RestoreLateClock += [int64]$ms }
# V26: the foreground getter returns at or past the deadline; the focus getter must never
# be started and the current round's focus stays unknown (null).
$script:RestoreBeforeFocusCallsAtDeadline = 0
$script:RestoreBeforeFocusClockAtDeadline = [int64]0
$restoreBeforeFocusAtDeadline = Wait-Sec215ForegroundRestoreConfirmation -RestoreHwnd 100 -TargetPid 200 -TimeoutMs 100 -PollMs 20 `
    -GetForeground { $script:RestoreBeforeFocusClockAtDeadline = [int64]100; return [int64]100 } `
    -GetFocusedPid { $script:RestoreBeforeFocusCallsAtDeadline++; return [int]200 } `
    -Pump { } `
    -GetNowMs { [int64]$script:RestoreBeforeFocusClockAtDeadline } `
    -WaitMs { param($ms) $script:RestoreBeforeFocusClockAtDeadline += [int64]$ms }
$script:RestoreBeforeFocusCallsAfterDeadline = 0
$script:RestoreBeforeFocusClockAfterDeadline = [int64]0
$restoreBeforeFocusAfterDeadline = Wait-Sec215ForegroundRestoreConfirmation -RestoreHwnd 100 -TargetPid 200 -TimeoutMs 100 -PollMs 20 `
    -GetForeground { $script:RestoreBeforeFocusClockAfterDeadline = [int64]120; return [int64]100 } `
    -GetFocusedPid { $script:RestoreBeforeFocusCallsAfterDeadline++; return [int]200 } `
    -Pump { } `
    -GetNowMs { [int64]$script:RestoreBeforeFocusClockAfterDeadline } `
    -WaitMs { param($ms) $script:RestoreBeforeFocusClockAfterDeadline += [int64]$ms }
# Parent gate substitute: a fixture that is not confirmed (late match or focus unread)
# never enters the 27 positive actions.
$restoreLateParentPositiveCalls = 0
$restoreLateFixtureOk = ($restoreLate.confirmed -eq $true -and $restoreLate.timedOut -eq $false -and $restoreLate.lateMatch -eq $false -and $restoreLate.deadlineExceeded -eq $false)
if ($restoreLateFixtureOk) { $restoreLateParentPositiveCalls = 27 }
$restoreBeforeFocusParentPositiveCalls = 0
$restoreBeforeFocusFixtureOk = ($restoreBeforeFocusAtDeadline.confirmed -eq $true -and $restoreBeforeFocusAtDeadline.timedOut -eq $false -and $restoreBeforeFocusAtDeadline.lateMatch -eq $false -and $restoreBeforeFocusAtDeadline.deadlineExceeded -eq $false)
if ($restoreBeforeFocusFixtureOk) { $restoreBeforeFocusParentPositiveCalls = 27 }
$restoreConfirmOk = ($restoreConverge.confirmed -eq $true -and $restoreConverge.timedOut -eq $false -and $restoreConverge.lateMatch -eq $false -and $restoreConverge.deadlineExceeded -eq $false -and [int64]$restoreConverge.foreground -eq 100 -and [int]$restoreConverge.focusedPid -eq 200 -and [int]$restoreConverge.waitMs -eq 20 -and
    $restoreTimeout.confirmed -eq $false -and $restoreTimeout.timedOut -eq $true -and $restoreTimeout.lateMatch -eq $false -and $restoreTimeout.deadlineExceeded -eq $true -and [int]$restoreTimeout.waitMs -ge 100 -and @($restoreTimeout.reasons) -contains 'restore confirmation deadline exceeded before observation' -and @($restoreTimeout.reasons) -contains 'foreground hwnd 555 != restore 100' -and @($restoreTimeout.reasons) -contains 'focused pid 300 != restore target 200' -and
    $restoreLate.confirmed -eq $false -and $restoreLate.timedOut -eq $true -and $restoreLate.lateMatch -eq $true -and $restoreLate.deadlineExceeded -eq $true -and [int64]$restoreLate.foreground -eq 100 -and [int]$restoreLate.focusedPid -eq 200 -and [int]$restoreLate.waitMs -eq 120 -and @($restoreLate.reasons) -contains 'restore confirmation late match after deadline' -and $restoreLateParentPositiveCalls -eq 0 -and
    $restoreBeforeFocusAtDeadline.confirmed -eq $false -and $restoreBeforeFocusAtDeadline.timedOut -eq $true -and $restoreBeforeFocusAtDeadline.lateMatch -eq $false -and $restoreBeforeFocusAtDeadline.deadlineExceeded -eq $true -and [int64]$restoreBeforeFocusAtDeadline.foreground -eq 100 -and $null -eq $restoreBeforeFocusAtDeadline.focusedPid -and [int]$restoreBeforeFocusAtDeadline.waitMs -eq 100 -and @($restoreBeforeFocusAtDeadline.reasons) -contains 'restore confirmation deadline exceeded before focus observation' -and $script:RestoreBeforeFocusCallsAtDeadline -eq 0 -and $restoreBeforeFocusParentPositiveCalls -eq 0 -and
    $restoreBeforeFocusAfterDeadline.confirmed -eq $false -and $restoreBeforeFocusAfterDeadline.timedOut -eq $true -and $restoreBeforeFocusAfterDeadline.lateMatch -eq $false -and $restoreBeforeFocusAfterDeadline.deadlineExceeded -eq $true -and [int64]$restoreBeforeFocusAfterDeadline.foreground -eq 100 -and $null -eq $restoreBeforeFocusAfterDeadline.focusedPid -and [int]$restoreBeforeFocusAfterDeadline.waitMs -eq 120 -and @($restoreBeforeFocusAfterDeadline.reasons) -contains 'restore confirmation deadline exceeded before focus observation' -and $script:RestoreBeforeFocusCallsAfterDeadline -eq 0)

# Structured guard failure: early failure legitimately has zero entered cases; a late failure
# keeps already entered cases with actual values and leaves unknown fields null.
$failureEarly = New-Sec215ActionGuardFailureRecord -FirstCause 'synthetic window focus failed' -Stage 'focus-synthetic' -Target ([ordered]@{ hwnd = 0; pid = 0; identity = $null }) -Decoy ([ordered]@{ hwnd = 0; pid = 0; identity = $null }) -CaseState @{} -EnteredCases 0 -Results @()
$partialState = @{
    keys = [ordered]@{ name = 'keys'; entered = $true; threw = $true; sendAttemptDelta = 0; sendSuccessDelta = 0; unreleasedKeyCount = 0; unreleasedMouseCount = 0 }
    text = [ordered]@{ name = 'text'; entered = $true; threw = $null; sendAttemptDelta = $null; sendSuccessDelta = $null; unreleasedKeyCount = $null; unreleasedMouseCount = $null }
}
$partialResults = @([ordered]@{ name = 'keys'; threw = $true; sendAttemptDelta = 0; sendSuccessDelta = 0; unreleasedKeyCount = 0; unreleasedMouseCount = 0 })
$failurePartial = New-Sec215ActionGuardFailureRecord -FirstCause 'late failure' -Stage 'run-negatives' -Target ([ordered]@{ hwnd = 3001; pid = 300; identity = $blockedIdentityReady }) -Decoy ([ordered]@{ hwnd = 3002; pid = 301; identity = $null }) -CaseState $partialState -EnteredCases 2 -Results $partialResults
$postNames = @('keys', 'text', 'click', 'click-point', 'keys-preempted', 'text-preempted', 'click-occluded')
$postState = @{}
$postResults = @()
foreach ($postName in $postNames) {
    $postRow = [ordered]@{ name = $postName; entered = $true; threw = $false; sendAttemptDelta = 0; sendSuccessDelta = 0; unreleasedKeyCount = 0; unreleasedMouseCount = 0 }
    $postState[$postName] = $postRow
    $postResults += $postRow
}
$failurePost = New-Sec215ActionGuardFailureRecord -FirstCause 'post-cases failure' -Stage 'assemble-result' -Target ([ordered]@{ hwnd = 3001; pid = 300; identity = $blockedIdentityReady }) -Decoy ([ordered]@{ hwnd = 3002; pid = 301; identity = $null }) -CaseState $postState -EnteredCases 7 -Results $postResults
$emptyPerCase = @($failureEarly.perCase)
$partialPerCase = @($failurePartial.perCase)
$postPerCase = @($failurePost.perCase)
$failureRecordOk = ($failureEarly.enteredCases -eq 0 -and @($emptyPerCase | Where-Object { $_.entered -ne $false }).Count -eq 0 -and $failurePartial.enteredCases -eq 2 -and $partialPerCase[0].entered -eq $true -and $partialPerCase[0].sendAttemptDelta -eq 0 -and $partialPerCase[1].entered -eq $true -and $null -eq $partialPerCase[1].sendAttemptDelta -and $partialPerCase[2].entered -eq $false -and $null -eq $partialPerCase[2].sendAttemptDelta -and @($failurePartial.results).Count -eq 1 -and $failurePartial.nativeCounts.known -eq $false -and $null -eq $failurePartial.nativeCounts.attempted -and $failurePost.enteredCases -eq 7 -and @($postPerCase | Where-Object { $_.entered -ne $true }).Count -eq 0 -and @($failurePost.results).Count -eq 7)
$failureEvidence = New-Sec215ActionGuardFailureRecord -FirstCause 'original first cause' -Stage 'run-negatives' -Target ([ordered]@{ hwnd = 3001; pid = 300; identity = $blockedIdentityReady }) -Decoy ([ordered]@{ hwnd = 3002; pid = 301; identity = $null }) -CaseState @{} -EnteredCases 0 -Results @() -Evidence @([ordered]@{ stage = 'negative.keys'; ok = $false; reasons = @('foreground mismatch') })
$evidenceRetainedOk = ($failureEvidence.firstCause -eq 'original first cause' -and @($failureEvidence.evidence).Count -eq 1 -and $failureEvidence.evidence[0].stage -eq 'negative.keys')

# Parent result attribution uses only the exact this-round failure path on non-zero exit.
$formalOld = [ordered]@{ pass = $true; firstCause = $null }
$failureNew = [ordered]@{ pass = $false; firstCause = 'synthetic window focus failed'; stage = 'focus-synthetic' }
$guardOldAux = [ordered]@{ pass = $false; firstCause = 'old fixed failure'; stage = 'old' }
$selFailure = Resolve-Sec215ActionGuardResult -ExitCode 1 -FormalPath 'old-formal.json' -FormalResult $formalOld -FailurePath 'this-round-unique.json' -FailureResult $failureNew
$selFormal = Resolve-Sec215ActionGuardResult -ExitCode 0 -FormalPath 'old-formal.json' -FormalResult $formalOld -FailurePath 'this-round-unique.json' -FailureResult $guardOldAux
$selMissing = Resolve-Sec215ActionGuardResult -ExitCode 1 -FormalPath 'old-formal.json' -FormalResult $formalOld -FailurePath 'this-round-unique.json' -FailureResult $null
$selectionOk = ($selFailure.selected -eq 'failure' -and $selFailure.path -eq 'this-round-unique.json' -and $selFailure.result.firstCause -eq 'synthetic window focus failed' -and $selFormal.selected -eq 'formal' -and $selFormal.result.firstCause -eq $null -and $selMissing.selected -eq 'none' -and $null -eq $selMissing.result -and $selMissing.reason -eq 'this-round failure result missing')

# The action harness must load the shared action functions itself and resolve the new record
# helpers before use; no window or input is involved.
$functionResolutionOk = ($null -ne (Get-Command New-Sec215ActionGuardInvocationRecord -ErrorAction SilentlyContinue) -and $null -ne (Get-Command New-Sec215ActionAttemptRecord -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionFocusGuardReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionScreenshotIdentityReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionStrictFocusReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionScreenshotSelectionReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionProcessIdentityReasons -ErrorAction SilentlyContinue))
$harnessText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'Test-Sec215ActionEngine.ps1') -Raw -Encoding UTF8
$harnessLoadOk = ($harnessText.IndexOf("Sec215.Actions.Common.ps1") -ge 0 -and $harnessText.IndexOf("Sec215.Actions.Common.ps1") -lt $harnessText.IndexOf('New-Sec215ActionGuardInvocationRecord'))
$pass = ($results.Count -eq 4 -and $allThrew -and $allZeroSend -and $allZeroPressed -and
    $missingFields.Count -eq 0 -and $hasKeyStage -and $hasTextStage -and $hasClickStage -and
    $focusOk -and $guardEvidenceOk -and $shotOk -and $attemptOk -and $partialOk -and $emptyReleaseOk -and $strictOk -and $shotSelectionOk -and $occlusionOk -and $blockedPreconditionOk -and $failureRecordOk -and $evidenceRetainedOk -and $selectionOk -and $readinessOk -and $restoreConfirmOk -and $functionResolutionOk -and $harnessLoadOk)
$out = [ordered]@{
    schemaVersion = 1
    at = [DateTime]::UtcNow.ToString('o')
    pass = $pass
    requiredFields = @($requiredFields)
    missingFields = @($missingFields)
    results = @($results.ToArray())
    evidence = $evidence
    guardFocusCases = @($focusResults)
    guardInvocation = $guardInvocation
    guardMissingInvocation = $missingInvocation
    screenshotRules = [ordered]@{
        zeroHandle = $shotZero; noIdentity = @($shotReasonsNoIdentity); mismatch = @($shotReasonsMismatch); match = @($shotReasonsMatch); afterCaptureChanged = @($shotReasonsAfter)
        noCopyFromScreen = (-not ($commonText -match 'CopyFromScreen')); printWindowFailurePath = ($commonText -match 'printwindow-failed'); afterCaptureRecheck = ($commonText -match 'identity-changed-after-capture')
    }
    attemptRecords = [ordered]@{ missing = $missingAttempt; known = $knownAttempt; partial = $partialAttempt; emptyRelease = $emptyReleaseAttempt; emptyReleaseRoundTrip = $emptyReleaseRoundTrip }
    strictFocus = [ordered]@{ foreign = @($strictForeignReasons); owner = @($strictOwnerReasons); identity = @($strictIdentityReasons); nullFocus = @($strictNullFocusReasons); zeroFocus = @($strictZeroFocusReasons); guardNullFocus = @($guardNullFocusReasons); guardZeroFocus = @($guardZeroFocusReasons) }
    screenshotSelection = [ordered]@{ match = @(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd 100 -ResolvedHwnd 100); mismatch = @(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd 100 -ResolvedHwnd 200); unregistered = @(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd 0 -ResolvedHwnd 100) }
    occlusion = [ordered]@{
        wrongHwnd = [ordered]@{ child = $childWrong; parent = $admissionWrong; guard = $occlusionWrongHwnd }
        zero = [ordered]@{ child = $childZero; parent = $admissionZero; guard = $occlusionZero }
        match = [ordered]@{ child = $childMatch; parent = $admissionMatch; guard = $occlusionMatch }
    }
    harnessLoad = [ordered]@{ functionResolution = $functionResolutionOk; dotSourceOrder = $harnessLoadOk }
    blockedPrecondition = [ordered]@{
        refused = $blockedRefused; activatedLater = $blockedActivated; identityMismatch = $blockedIdentityMismatch; evidenceMissing = $blockedEvidenceMissing
        missingTime = $blockedMissingTime; reversed = $blockedReversed; bareHwnd = $blockedBareHwnd; realSample = $blockedReal
        beforeEngine = $blockedBeforeEngine; sequenceReversed = $blockedSequenceReversed
        badBoolean = $blockedBadBoolean; badRefusal = $blockedBadRefusal; missingForeground = $blockedMissingForeground
        realSampleFromJson = $blockedRealFromJson; refusedSampleFromJson = $blockedRefusedFromJson
        actualActionFromJson = $blockedActualFromJson; sameSecondRefused = $blockedSameSecondRefused; sameSecondActivated = $blockedSameSecondActivated
        ready = $blockedReadyFixture; readyIdentity = $blockedIdentityReady; launchIdentity = $blockedIdentityReady; postIdentity = $blockedIdentityReady
        actionStartUtc = $blockedStart; actionEndUtc = $blockedEnd
        engineStartUtc = $blockedEngineStart; engineEndUtc = $blockedEngineEnd
        failureRecords = [ordered]@{ early = $failureEarly; partial = $failurePartial; post = $failurePost; earlyEntered = $failureRecordOk; evidenceRetained = $failureEvidence }
        guardSelection = [ordered]@{ thisRoundFailure = $selFailure; formalOnZero = $selFormal; missingThisRound = $selMissing }
        initialReadiness = [ordered]@{
            ready = @($readinessReady); external = @($readinessExternal); nullFocus = @($readinessNullFocus); identityChanged = @($readinessIdentity)
            roundTrip = [ordered]@{
                ready = @($identityRoundTripReasons); dateTime = $identityRoundTripDate; subsecond = $identityRoundTripSubsecond
                tickDiff = @($identityTickDiffReasons); bothMissing = @($identityBothMissingReasons); observedMissing = @($identityObservedMissingReasons)
                liveReady = @($identityLiveReasons); liveStartUtc = $identityLiveStart; liveObservedUtc = $identityLiveObservedStart
            }
        }
    }
    restoreConfirm = [ordered]@{ ok = $restoreConfirmOk; converge = $restoreConverge; timeout = $restoreTimeout; lateMatch = $restoreLate; beforeFocusAtDeadline = $restoreBeforeFocusAtDeadline; beforeFocusAfterDeadline = $restoreBeforeFocusAfterDeadline; lateParentPositiveCalls = $restoreLateParentPositiveCalls; beforeFocusParentPositiveCalls = $restoreBeforeFocusParentPositiveCalls }
    checks = [ordered]@{ focus = $focusOk; guardInvocation = $guardEvidenceOk; screenshot = $shotOk; attemptCounters = $attemptOk; partialResult = $partialOk; emptyRelease = $emptyReleaseOk; strictFocus = $strictOk; screenshotSelection = $shotSelectionOk; occlusion = $occlusionOk; blockedPrecondition = $blockedPreconditionOk; restoreConfirm = $restoreConfirmOk; harnessLoad = ($functionResolutionOk -and $harnessLoadOk) }
    sendAttemptCount = Get-Sec215ActionSendAttemptCount
    sendSuccessCount = Get-Sec215ActionSendSuccessCount
    pressedKeys = @(Get-Sec215ActionPressedKeys)
    unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
    pressedMouse = @(Get-Sec215ActionPressedMouse)
    unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
}
$outPath = Join-Path $EvidenceDir 'HEADLESS_NEGATIVES.json'
$out | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $outPath -Encoding UTF8
Write-Output ('SEC215_HEADLESS_NEGATIVES ' + $outPath)
if (-not $pass) { exit 1 }
exit 0
