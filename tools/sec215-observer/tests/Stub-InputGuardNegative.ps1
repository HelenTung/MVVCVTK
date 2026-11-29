param(
    [Parameter(Mandatory = $true)][int]$WindowPid,
    [Parameter(Mandatory = $true)][string]$Title,
    [Parameter(Mandatory = $true)][string]$OutPath,
    [int]$DecoyPid = 0,
    [string]$DecoyTitle = '',
    [int64]$DecoyHwnd = 0,
    [int64]$WindowHwnd = 0,
    [string]$ExpectedIdentityPath = '',
    [string]$FailurePath = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'Sec215.Common.ps1')
. (Join-Path $root 'Sec215.Actions.Common.ps1')
Initialize-Sec215ActionUia
$script:Sec215StubStage = 'resolve-synthetic'
$script:Sec215TargetHwnd = 0
$script:Sec215TargetPid = 0
$script:Sec215TargetIdentity = $null
$script:Sec215DecoyIdentity = $null
$script:Sec215EnteredCases = 0
$script:Sec215CaseState = @{}
$script:Sec215CompletedResults = New-Object System.Collections.Generic.List[object]

function Write-StubFailure([string]$Stage, $ErrorRecord) {
    try {
        $evidence = @()
        try { $evidence = @(Get-Sec215ActionInputEvidence) } catch {}
        $failure = New-Sec215ActionGuardFailureRecord -FirstCause ([string]$ErrorRecord.Exception.Message) -Stage $Stage `
            -Target ([ordered]@{ hwnd = [int64]$script:Sec215TargetHwnd; pid = [int]$script:Sec215TargetPid; identity = $script:Sec215TargetIdentity }) `
            -Decoy ([ordered]@{ hwnd = [int64]$DecoyHwnd; pid = [int]$DecoyPid; identity = $script:Sec215DecoyIdentity }) `
            -CaseState $script:Sec215CaseState -EnteredCases $script:Sec215EnteredCases -Results $script:Sec215CompletedResults.ToArray() -Evidence $evidence -InitialReadiness $script:Sec215InitialReadiness
        $writePath = $FailurePath
        if ([string]::IsNullOrWhiteSpace($writePath)) { $writePath = $OutPath }
        if (Test-Path -LiteralPath $writePath -PathType Leaf) {
            # Never overwrite an existing formal output or an earlier artifact.
            $writePath = $writePath + '.failure-' + [guid]::NewGuid().ToString('N') + '.json'
        }
        Write-Sec215AtomicJson -Path $writePath -Value $failure
    } catch {}
}

try {
$script:Sec215StubStage = 'load-expected-identity'
if ([string]::IsNullOrWhiteSpace($ExpectedIdentityPath)) { throw 'expected identity path missing' }
$expectedRecord = Get-Content -LiteralPath $ExpectedIdentityPath -Raw -Encoding UTF8 | ConvertFrom-Json -ErrorAction Stop
$expectedPid = [int]$expectedRecord.pid
$expectedHwnd = [int64]$expectedRecord.hwnd
# Keep the parent's registered value as-is: ConvertFrom-Json returns a DateTime for the ISO
# creation UTC, and a [string] cast would drop sub-seconds before the exact tick comparison.
$expectedIdentity = [ordered]@{
    pid = $expectedPid
    processStartTimeUtc = $expectedRecord.processStartTimeUtc
    executablePath = if ($null -ne $expectedRecord.executablePath) { [string]$expectedRecord.executablePath } else { $null }
}
if ($expectedPid -le 0) { throw 'registered window pid missing' }
if ($expectedHwnd -le 0) { throw 'registered window hwnd missing' }
if ($WindowHwnd -gt 0 -and $expectedHwnd -ne [int64]$WindowHwnd) { throw 'registered window hwnd mismatch' }
$window = Get-Sec215ActionTopWindow -ProcessId $expectedPid -TitleContains $Title
if ($null -eq $window) { throw 'synthetic window not found' }
$script:Sec215TargetHwnd = [int64](Get-Sec215ActionWindowHandle $window)
$script:Sec215TargetPid = [int]$window.Current.ProcessId
$script:Sec215TargetIdentity = $expectedIdentity
$script:Sec215StubStage = 'verify-target'
if ($script:Sec215TargetHwnd -ne $expectedHwnd) { throw 'synthetic window hwnd mismatch' }
if ($script:Sec215TargetPid -ne $expectedPid) { throw 'synthetic window pid mismatch' }
$script:Sec215StubStage = 'initial-readiness'
$readinessForeground = Get-Sec215ActionForegroundInfo
$readinessFocused = Get-Sec215ActionFocusedElement
$observedStart = ''
$observedPath = ''
try {
    $observedProcess = Get-Process -Id $script:Sec215TargetPid -ErrorAction Stop
    $observedStart = $observedProcess.StartTime.ToUniversalTime().ToString('o')
    $observedPath = [string]$observedProcess.Path
} catch {}
$readinessReasons = @(Get-Sec215ActionInitialReadinessReasons -Foreground $readinessForeground -Focused $readinessFocused -ExpectedHwnd ([int64]$expectedHwnd) -ExpectedPid ([int]$expectedPid) -ExpectedIdentity $script:Sec215TargetIdentity -ObservedProcessId ([int]$script:Sec215TargetPid) -ObservedProcessStartTimeUtc $observedStart -ObservedExecutablePath $observedPath)
$script:Sec215InitialReadiness = [ordered]@{
    at = Get-Sec215UtcNow
    expectedHwnd = [int64]$expectedHwnd
    expectedPid = [int]$expectedPid
    foregroundHwnd = [int64]$readinessForeground.hwnd
    foregroundPid = [int]$readinessForeground.processId
    focusedPid = if ($null -ne $readinessFocused) { [int]$readinessFocused.processId } else { $null }
    focusedAutomationId = if ($null -ne $readinessFocused) { [string]$readinessFocused.automationId } else { $null }
    identityOk = (@($readinessReasons | Where-Object { $_ -like 'identity-*' -or $_ -eq 'window-process-unavailable' }).Count -eq 0)
    reasons = @($readinessReasons)
    ready = ($readinessReasons.Count -eq 0)
}
if ($readinessReasons.Count -gt 0) { throw ('initial window not ready: ' + ($readinessReasons -join '; ')) }
$script:Sec215StubStage = 'resolve-button'
$button = Get-Sec215ActionElementByAutomationId $window 'openVolume'
if ($null -eq $button) { throw 'synthetic openVolume button not found' }
$decoy = $null
$script:Sec215StubStage = 'resolve-decoy'
if ($DecoyPid -gt 0) {
    if ($DecoyHwnd -le 0) { throw 'decoy hwnd not registered' }
    $decoy = Get-Sec215ActionTopWindow -ProcessId $DecoyPid -ExactName $DecoyTitle
    if ($null -eq $decoy) { throw 'decoy window not found' }
    $decoyHandle = [int64](Get-Sec215ActionWindowHandle $decoy)
    if ($decoyHandle -ne $DecoyHwnd) { throw 'decoy window identity mismatch' }
    if ([int]$decoy.Current.ProcessId -ne $DecoyPid) { throw 'decoy pid identity mismatch' }
    try {
        $decoyProcess = Get-Process -Id $DecoyPid -ErrorAction Stop
        $script:Sec215DecoyIdentity = [ordered]@{
            pid = $DecoyPid
            processStartTimeUtc = $decoyProcess.StartTime.ToUniversalTime().ToString('o')
            executablePath = [string]$decoyProcess.Path
        }
    } catch { $script:Sec215DecoyIdentity = $null }
}
$script:Sec215StubStage = 'run-negatives'
$buttonRect = $button.Current.BoundingRectangle
$pointX = [int]($buttonRect.X + ($buttonRect.Width / 2))
$pointY = [int]($buttonRect.Y + ($buttonRect.Height / 2))
Reset-Sec215ActionInputEvidence
$results = $script:Sec215CompletedResults

function Get-GuardSummary([string]$StagePrefix) {
    $records = @($script:Sec215ActionInputEvidence | Where-Object { [string]$_.stage -like ($StagePrefix + '*') -and $_.ok -eq $false })
    if ($records.Count -eq 0) { return $null }
    $record = $records[$records.Count - 1]
    $hit = $record.hitTest
    return [ordered]@{
        stage = [string]$record.stage
        mode = [string]$record.mode
        foregroundHwnd = [int64]$record.foregroundHwnd
        foregroundPid = [int]$record.foregroundPid
        expectedWindowHwnd = [int64]$record.expectedWindowHwnd
        expectedWindowPid = [int]$record.expectedWindowPid
        expectedProcessId = [int]$record.expectedProcessId
        focusedAutomationId = [string]$record.focusedAutomationId
        hitRootHwnd = if ($null -ne $hit) { [int64]$hit.rootHwnd } else { $null }
        hitPid = if ($null -ne $hit) { [int]$hit.processId } else { $null }
        reasons = @($record.reasons)
    }
}

function Invoke-Negative([string]$Name, [string]$StagePrefix, [scriptblock]$Call, $PreemptorBefore = $null, [scriptblock]$PreemptorProvider = $null) {
    $script:Sec215EnteredCases++
    $caseEntry = [ordered]@{ name = $Name; entered = $true; threw = $null; sendAttemptDelta = $null; sendSuccessDelta = $null; unreleasedKeyCount = $null; unreleasedMouseCount = $null }
    $script:Sec215CaseState[$Name] = $caseEntry
    $attemptBefore = Get-Sec215ActionSendAttemptCount
    $successBefore = Get-Sec215ActionSendSuccessCount
    $threw = $false
    $message = $null
    try { & $Call } catch { $threw = $true; $message = $_.Exception.Message }
    # The post-switch reading is taken after the scriptblock confirmed the decoy foreground;
    # the call-time reading is kept separately as the pre-switch record.
    $preemptor = if ($null -ne $PreemptorProvider) { & $PreemptorProvider } else { $null }
    $entry = [ordered]@{
        name = $Name
        stagePrefix = $StagePrefix
        threw = $threw
        message = $message
        sendAttemptDelta = (Get-Sec215ActionSendAttemptCount - $attemptBefore)
        sendSuccessDelta = (Get-Sec215ActionSendSuccessCount - $successBefore)
        unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
        unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
        guard = Get-GuardSummary $StagePrefix
        preemptor = $preemptor
        preemptorBeforeSwitch = $PreemptorBefore
    }
    $results.Add($entry)
    $caseEntry.threw = $entry.threw
    $caseEntry.sendAttemptDelta = $entry.sendAttemptDelta
    $caseEntry.sendSuccessDelta = $entry.sendSuccessDelta
    $caseEntry.unreleasedKeyCount = $entry.unreleasedKeyCount
    $caseEntry.unreleasedMouseCount = $entry.unreleasedMouseCount
}

Invoke-Negative 'keys' 'negative.keys' { $null = Send-Sec215ActionKeySequence 'Tab' -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.keys' }
Invoke-Negative 'text' 'negative.text' { $null = Send-Sec215ActionText 'x' -Window $window -ExpectedFocusAutomationId '__not_the_focused_element__' -Stage 'negative.text' }
Invoke-Negative 'click' 'negative.click' { $null = Click-Sec215ActionElement $button 'left' -Window $window -ExpectedProcessId 999999 -Stage 'negative.click' }
Invoke-Negative 'click-point' 'negative.click-point' { $null = Click-Sec215ActionPoint -X $pointX -Y $pointY -Window $window -ExpectedProcessId 999999 -Stage 'negative.click-point' }
if ($null -ne $decoy) {
    Invoke-Negative 'keys-preempted' 'negative.keys-preempted' {
        if (-not (Focus-Sec215ActionWindow $decoy)) { throw 'decoy focus failed' }
        $script:Sec215ActionPreemptorAfter = Get-Sec215ActionForegroundInfo
        if ([int]$script:Sec215ActionPreemptorAfter.processId -ne $DecoyPid) { throw 'decoy foreground not confirmed' }
        $null = Send-Sec215ActionKeySequence 'Tab' -Window $window -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'negative.keys-preempted'
    } (Get-Sec215ActionForegroundInfo) { $script:Sec215ActionPreemptorAfter }
    Invoke-Negative 'text-preempted' 'negative.text-preempted' {
        if (-not (Focus-Sec215ActionWindow $decoy)) { throw 'decoy focus failed' }
        $script:Sec215ActionPreemptorAfter = Get-Sec215ActionForegroundInfo
        if ([int]$script:Sec215ActionPreemptorAfter.processId -ne $DecoyPid) { throw 'decoy foreground not confirmed' }
        $null = Send-Sec215ActionText 'x' -Window $window -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'negative.text-preempted'
    } (Get-Sec215ActionForegroundInfo) { $script:Sec215ActionPreemptorAfter }
    Invoke-Negative 'click-occluded' 'negative.click-occluded' {
        $null = Click-Sec215ActionElement $button 'left' -Window $window -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'negative.click-occluded'
    } (Get-Sec215ActionForegroundInfo) { Get-Sec215ActionForegroundInfo }
}

$evidence = @(Get-Sec215ActionInputEvidence)
$failedEvidence = @($evidence | Where-Object { $_.ok -eq $false })
$allThrew = (@($results | Where-Object { $_.threw -ne $true }).Count -eq 0)
$allZeroSend = (@($results | Where-Object { [int]$_.sendAttemptDelta -ne 0 -or [int]$_.sendSuccessDelta -ne 0 }).Count -eq 0)
$allReleased = (@($results | Where-Object { [int]$_.unreleasedKeyCount -ne 0 -or [int]$_.unreleasedMouseCount -ne 0 }).Count -eq 0)
$stageChecks = [ordered]@{}
foreach ($stage in @('negative.keys', 'negative.text', 'negative.click', 'negative.click-point', 'negative.keys-preempted', 'negative.text-preempted', 'negative.click-occluded')) {
    $stageChecks[$stage] = (@($failedEvidence | Where-Object { [string]$_.stage -like ($stage + '*') }).Count -gt 0)
}
$attribution = [ordered]@{}
$attribution['keys-preempted'] = $false
$attribution['text-preempted'] = $false
$attribution['click-occluded'] = $false
$preemptorChecks = [ordered]@{}
if ($null -ne $decoy) {
    foreach ($name in @('keys-preempted', 'text-preempted')) {
        $entry = @($results | Where-Object { $_.name -eq $name })[0]
        $afterPid = if ($null -ne $entry -and $null -ne $entry.preemptor) { [int]$entry.preemptor.processId } else { 0 }
        $preemptorChecks[$name] = ($afterPid -eq $DecoyPid)
        $attribution[$name] = ($null -ne $entry -and $null -ne $entry.guard -and $null -ne $entry.preemptor -and
            [int]$entry.preemptor.processId -eq $DecoyPid -and [int]$entry.guard.foregroundPid -eq $DecoyPid -and
            [int]$entry.guard.foregroundPid -ne [int]$entry.guard.expectedWindowPid)
    }
    $occluded = @($results | Where-Object { $_.name -eq 'click-occluded' })[0]
    $attribution['click-occluded'] = if ($null -ne $occluded -and $null -ne $occluded.guard) {
        Test-Sec215ActionOcclusionAttribution -Guard $occluded.guard -ExpectedDecoyHwnd $DecoyHwnd -ExpectedDecoyPid $DecoyPid -ExpectedWindowHwnd ([int64]$occluded.guard.expectedWindowHwnd)
    } else { $false }
}
$requiredStages = @('negative.keys', 'negative.text', 'negative.click', 'negative.click-point')
if ($null -ne $decoy) { $requiredStages += @('negative.keys-preempted', 'negative.text-preempted', 'negative.click-occluded') }
$allStages = $true
foreach ($stage in $requiredStages) { if (-not $stageChecks[$stage]) { $allStages = $false } }
$allAttribution = $true
if ($null -ne $decoy) { foreach ($name in @('keys-preempted', 'text-preempted', 'click-occluded')) { if (-not $attribution[$name]) { $allAttribution = $false } } }
$allPreemptors = (@($preemptorChecks.Values | Where-Object { $_ -ne $true }).Count -eq 0)
$expectedCases = 4 + $(if ($null -ne $decoy) { 3 } else { 0 })
$pass = ($results.Count -eq $expectedCases -and $allThrew -and $allZeroSend -and $allReleased -and $allStages -and $allAttribution -and $allPreemptors)
$result = [ordered]@{
    schemaVersion = 1
    at = Get-Sec215UtcNow
    pass = $pass
    expectedCases = $expectedCases
    results = @($results.ToArray())
    stageChecks = $stageChecks
    attributionChecks = $attribution
    preemptorChecks = $preemptorChecks
    decoyPid = $DecoyPid
    decoyHwnd = $DecoyHwnd
    initialReadiness = $script:Sec215InitialReadiness
    evidence = $evidence
}
Write-Sec215AtomicJson -Path $OutPath -Value $result
if (-not $pass) { exit 1 }
exit 0
} catch {
    Write-StubFailure -Stage $script:Sec215StubStage -ErrorRecord $_
    throw
}
