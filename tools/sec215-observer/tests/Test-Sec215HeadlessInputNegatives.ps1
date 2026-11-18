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
$blockedReadyFixture = [ordered]@{ pid = 300; hwnd = 3001; activationAttempted = $true; activationRefused = $true; foregroundAfterAttempt = 9999 }
$blockedIdentityReady = [ordered]@{ pid = 300; processStartTimeUtc = '2026-11-18T00:00:00.0000000Z'; executablePath = 'C:\fake\pwsh.exe' }
$blockedIdentityAction = [ordered]@{ pid = 300; processStartTimeUtc = '2026-11-18T00:00:00.0000000Z'; executablePath = 'C:\fake\pwsh.exe' }
$blockedIdentityChanged = [ordered]@{ pid = 301; processStartTimeUtc = '2026-11-18T00:00:01.0000000Z'; executablePath = 'C:\fake\pwsh.exe' }
$focusRefusedHeld = @([ordered]@{ hwnd = 3001; foreground = $false; setResult = $true }, [ordered]@{ hwnd = 3001; foreground = $false; setResult = $true })
$focusActivatedLater = @([ordered]@{ hwnd = 3001; foreground = $false; setResult = $true }, [ordered]@{ hwnd = 3001; foreground = $true; setResult = $true })
$blockedRefused = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -ActionIdentity $blockedIdentityAction -FocusEvidence $focusRefusedHeld
$blockedActivated = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -ActionIdentity $blockedIdentityAction -FocusEvidence $focusActivatedLater
$blockedIdentityMismatch = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -ActionIdentity $blockedIdentityChanged -FocusEvidence $focusRefusedHeld
$blockedEvidenceMissing = Test-Sec215ActionBlockedPrecondition -Ready $blockedReadyFixture -ReadyIdentity $blockedIdentityReady -ActionIdentity $blockedIdentityAction -FocusEvidence @()
$blockedPreconditionOk = ($blockedRefused.ok -eq $true -and $blockedRefused.classification -eq 'refused-and-held' -and $blockedActivated.ok -eq $false -and $blockedActivated.classification -eq 'initially-refused-then-activated' -and $blockedIdentityMismatch.ok -eq $false -and $blockedIdentityMismatch.classification -eq 'identity-mismatch' -and $blockedEvidenceMissing.ok -eq $false -and $blockedEvidenceMissing.classification -eq 'evidence-incomplete')

# The action harness must load the shared action functions itself and resolve the new record
# helpers before use; no window or input is involved.
$functionResolutionOk = ($null -ne (Get-Command New-Sec215ActionGuardInvocationRecord -ErrorAction SilentlyContinue) -and $null -ne (Get-Command New-Sec215ActionAttemptRecord -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionFocusGuardReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionScreenshotIdentityReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionStrictFocusReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionScreenshotSelectionReasons -ErrorAction SilentlyContinue) -and $null -ne (Get-Command Get-Sec215ActionProcessIdentityReasons -ErrorAction SilentlyContinue))
$harnessText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'Test-Sec215ActionEngine.ps1') -Raw -Encoding UTF8
$harnessLoadOk = ($harnessText.IndexOf("Sec215.Actions.Common.ps1") -ge 0 -and $harnessText.IndexOf("Sec215.Actions.Common.ps1") -lt $harnessText.IndexOf('New-Sec215ActionGuardInvocationRecord'))
$pass = ($results.Count -eq 4 -and $allThrew -and $allZeroSend -and $allZeroPressed -and
    $missingFields.Count -eq 0 -and $hasKeyStage -and $hasTextStage -and $hasClickStage -and
    $focusOk -and $guardEvidenceOk -and $shotOk -and $attemptOk -and $partialOk -and $emptyReleaseOk -and $strictOk -and $shotSelectionOk -and $occlusionOk -and $blockedPreconditionOk -and $functionResolutionOk -and $harnessLoadOk)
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
        ready = $blockedReadyFixture; readyIdentity = $blockedIdentityReady; actionIdentity = $blockedIdentityAction
    }
    checks = [ordered]@{ focus = $focusOk; guardInvocation = $guardEvidenceOk; screenshot = $shotOk; attemptCounters = $attemptOk; partialResult = $partialOk; emptyRelease = $emptyReleaseOk; strictFocus = $strictOk; screenshotSelection = $shotSelectionOk; occlusion = $occlusionOk; blockedPrecondition = $blockedPreconditionOk; harnessLoad = ($functionResolutionOk -and $harnessLoadOk) }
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
