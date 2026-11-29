param(
    [Parameter(Mandatory = $true)][string]$RoundPath,
    [Parameter(Mandatory = $true)][string]$IntentId,
    [string]$CatalogPath = (Join-Path $PSScriptRoot 'sec215-real-actions.config.json'),
    [int]$QtPid = 0,
    [string]$QtProcessName = 'QtFeatureManual.exe',
    [string]$QtWindowTitleContains = 'ZF-CT',
    [string]$ResultPath = '',
    [string]$ScreenshotDir = '',
    [int]$ActionTimeoutMs = 0,
    [switch]$DryRun,
    [switch]$RequireOwnedFocus,
    [int64]$ScreenshotHwnd = 0
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Sec215.Common.ps1')
. (Join-Path $PSScriptRoot 'Sec215.Actions.Common.ps1')
Initialize-Sec215ActionUia

if (-not (Test-Path -LiteralPath $CatalogPath -PathType Leaf)) { throw ('catalog missing: ' + $CatalogPath) }
$catalog = Read-Sec215Json -Path $CatalogPath
if ($null -eq $catalog) { throw 'catalog unreadable' }
$action = @($catalog.actions | Where-Object { [string]$_.intentId -eq $IntentId })[0]
if ($null -eq $action) { throw ('intent not in catalog: ' + $IntentId) }
$seq = [int]$action.seq
$timeoutMs = if ($ActionTimeoutMs -gt 0) { $ActionTimeoutMs } else { [int]$action.timeoutMs }
if ($timeoutMs -lt 1000) { $timeoutMs = 1000 }
if ([string]::IsNullOrWhiteSpace($ResultPath)) {
    $ResultPath = Join-Path $RoundPath ('action-results\' + $IntentId + '.json')
}

function Add-Sec215ActionConditionNodes {
    param($Condition, $List)
    if ($null -eq $Condition) { return }
    if ([string]$Condition.type -eq 'allOf') {
        foreach ($child in @($Condition.conditions)) { Add-Sec215ActionConditionNodes $child $List }
        return
    }
    $List.Add($Condition)
}

function Invoke-Sec215ActionFallback {
    param($Action, $Window, $Target, [string]$Fallback, [hashtable]$Trace)
    $owner = if ($null -ne $Target) { Get-Sec215ActionOwnerWindow $Target } else { $null }
    if ($null -eq $owner) { $owner = $Window }
    $processId = if ($null -ne $Window) { [int]$Window.Current.ProcessId } else { 0 }
    switch ($Fallback) {
        'click-center' {
            if (Click-Sec215ActionElement $Target 'left' -Window $owner -Stage 'fallback.click-center') { return 'click-center' }
        }
        'send-return' {
            if (Send-Sec215ActionKeySequence 'Return' -Window $owner -ExpectedProcessId $processId -Stage 'fallback.return') { return 'send-return' }
        }
        'send-escape' {
            if (Send-Sec215ActionKeySequence 'Escape' -Window $owner -ExpectedProcessId $processId -Stage 'fallback.escape') { return 'send-escape' }
        }
        'uia-focus' {
            $id = [string]$Action.success.automationId
            if ($id) {
                $element = Find-Sec215ActionElement $Window @{ kind = 'element'; scope = 'window'; automationId = $id } $Trace
                if ($null -ne $element) {
                    $elementOwner = Get-Sec215ActionOwnerWindow $element
                    if ($null -ne $elementOwner -and (Focus-Sec215ActionWindow $elementOwner)) {
                        $element.SetFocus()
                        $null = Assert-Sec215ActionInputGuard -Window $elementOwner -ExpectedFocusAutomationId $id -Stage 'fallback.uia-focus'
                        return 'uia-focus'
                    }
                }
            }
        }
        'click-title' {
            $title = Get-Sec215ActionElementByName $Window '体素数量'
            if ($null -ne $title) {
                $titleOwner = Get-Sec215ActionOwnerWindow $title
                if ($null -eq $titleOwner) { $titleOwner = $Window }
                if (Click-Sec215ActionElement $title 'left' -Window $titleOwner -Stage 'fallback.click-title') { return 'click-title' }
            }
        }
        'click-blank' {
            $handle = Get-Sec215ActionWindowHandle $Window
            $rect = New-Object Sec215ActionNative+RECT
            if ($handle -ne [IntPtr]::Zero -and [Sec215ActionNative]::GetWindowRect($handle, [ref]$rect)) {
                $x = $rect.Right - 30
                $y = $rect.Top + 120
                if (Click-Sec215ActionPoint -X $x -Y $y -Window $Window -Stage 'fallback.click-blank') { return 'click-blank' }
            }
        }
        'click-expander' {
            if ($null -ne $Target) {
                $r = $Target.Current.BoundingRectangle
                if ($r.Width -gt 0 -and $r.Height -gt 0) {
                    $x = [int]($r.X + 8)
                    $y = [int]($r.Y + ($r.Height / 2))
                    if (Click-Sec215ActionPoint -X $x -Y $y -Window $owner -Stage 'fallback.click-expander') { return 'click-expander' }
                }
            }
        }
    }
    return $null
}

$startedAt = Get-Sec215UtcNow
$stopwatch = [Diagnostics.Stopwatch]::StartNew()
$statusBefore = Read-Sec215ActionEventStatus -RoundPath $RoundPath
Reset-Sec215ActionInputState
$trace = @{}
$selectorUsed = $null
$fallbackUsed = $null
$inputSent = $false
$success = $false
$stopRequired = $false
$errorText = $null
$screenshotPath = $null
$screenshotStatus = $null
$strictObserve = [bool]$RequireOwnedFocus
$readback = [ordered]@{}
$context = @{ MenuOpened = $false; MenuItems = @(); MenuUnverified = $false }
$beforeValues = @{}
$window = $null

try {
    $window = Get-Sec215ActionTopWindow -ProcessId $QtPid -ProcessName $QtProcessName -TitleContains $QtWindowTitleContains
    if ($null -eq $window) { throw 'window not found' }
    if (-not (Set-Sec215ActionExpectedProcessIdentity -ProcessId ([int]$window.Current.ProcessId))) { throw 'process identity unavailable' }
    Set-Sec215ActionFocusOwnershipRequired ([bool]$RequireOwnedFocus)
    $readback.window = Get-Sec215ActionElementSnapshot $window

    $conditionNodes = New-Object System.Collections.Generic.List[object]
    Add-Sec215ActionConditionNodes $action.success $conditionNodes
    foreach ($node in $conditionNodes) {
        if ([string]$node.type -ne 'element-value-unchanged') { continue }
        $id = [string]$node.automationId
        if (-not $id) { continue }
        $element = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'window'; automationId = $id } $trace
        $snapshot = Get-Sec215ActionElementSnapshot $element
        if ($null -ne $snapshot) { $beforeValues[$id] = [string]$snapshot.value }
    }

    if ($DryRun) {
        $target = $null
        if ($null -ne $action.target) {
            $target = Find-Sec215ActionElement $window $action.target $trace
            if ($null -eq $target -and [string]$action.operation -ne 'activate') {
                throw ('dry-run target not found: ' + [string]$trace['selector'])
            }
            $readback.target = Get-Sec215ActionElementSnapshot $target
        }
        $selectorUsed = [string]$trace['selector']
        $success = $true
        $readback.dryRun = 'resolved'
    } else {
        # Strict synthetic path for ordinary actions observes only: no Focus/retry happens
        # before selector resolution. Each branch verifies the resolved owner is already the
        # registered foreground window via Focus-Sec215ActionWindow in observe-only mode.
        if (-not $strictObserve) {
            $windowFocus = Focus-Sec215ActionWindow $window
            $readback.windowFocus = [bool]$windowFocus
            if (-not $windowFocus) { throw 'focus failed before action' }
            $null = Assert-Sec215ActionInputGuard -Window $window -Stage 'action.initial'
        } else {
            $readback.windowFocus = 'strict-observe-only'
            # Dialog-scope actions defer the owner check until the dialog element is resolved;
            # every other ordinary action verifies the initially resolved owner right here.
            $strictScope = if ($null -ne $action.target) { [string]$action.target.scope } else { '' }
            if ($strictScope -ne 'dialog') {
                if (-not (Focus-Sec215ActionWindow $window)) { throw 'focus failed before action' }
            }
        }
        switch ([string]$action.operation) {
            'activate' {
                $ok = Focus-Sec215ActionWindow $window
                if (-not $ok) { throw 'activate failed' }
                $null = Assert-Sec215ActionInputGuard -Window $window -Stage 'activate'
                $inputSent = $true
                $selectorUsed = 'window-foreground'
            }
            'invoke' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $owner = Get-Sec215ActionOwnerWindow $target
                if ($null -eq $owner) { $owner = $window }
                if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before invoke' }
                $null = Assert-Sec215ActionInputGuard -Window $owner -Stage 'invoke'
                $mode = Invoke-Sec215ActionElement $target
                if ($mode -notin @('uia-invoke', 'msaa-default')) {
                    foreach ($fallback in @($action.fallback)) {
                        if ($fallback -in @('msaa-default')) { continue }
                        $mode = Invoke-Sec215ActionFallback $action $window $target $fallback $trace
                        if ($mode) { $fallbackUsed = $mode; break }
                    }
                }
                if ($mode -notin @('uia-invoke', 'msaa-default', 'click-center', 'send-return')) { throw ('invoke failed: ' + $mode) }
                $inputSent = $true
                $readback.target = Get-Sec215ActionElementSnapshot $target
                $readback.mode = $mode
            }
            'setFocus' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $owner = Get-Sec215ActionOwnerWindow $target
                if ($null -eq $owner) { $owner = $window }
                if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before setFocus' }
                $target.SetFocus()
                $targetId = [string]$target.Current.AutomationId
                $null = Assert-Sec215ActionInputGuard -Window $owner -ExpectedFocusAutomationId $targetId -Stage 'setFocus'
                $inputSent = $true
                $readback.mode = 'uia-setfocus'
                $readback.target = Get-Sec215ActionElementSnapshot $target
            }
            'setValue' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $owner = Get-Sec215ActionOwnerWindow $target
                if ($null -eq $owner) { $owner = $window }
                if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before setValue' }
                $null = Assert-Sec215ActionInputGuard -Window $owner -Stage 'setValue'
                $value = Resolve-Sec215ActionPlaceholder ([string]$action.value) $catalog
                $targetId = [string]$target.Current.AutomationId
                $mode = Set-Sec215ActionElementValue $target $value
                if ($mode -ne 'value-pattern') {
                    $target.SetFocus()
                    $null = Assert-Sec215ActionInputGuard -Window $owner -ExpectedFocusAutomationId $targetId -Stage 'setValue.focus'
                    if (-not (Send-Sec215ActionKeySequence 'Ctrl+A' -Window $owner -ExpectedFocusAutomationId $targetId -Stage 'setValue.ctrlA')) {
                        throw 'real-key select-all failed'
                    }
                    if (-not (Send-Sec215ActionText $value -Window $owner -ExpectedFocusAutomationId $targetId -Stage 'setValue.text')) {
                        throw 'real-key text send failed'
                    }
                    $mode = 'real-keys'
                    $fallbackUsed = 'real-keys'
                }
                $inputSent = $true
                if (-not [string]::IsNullOrWhiteSpace([string]$action.restoreFocusAutomationId)) {
                    $restore = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'page'; scopeAutomationId = [string]$action.target.scopeAutomationId; automationId = [string]$action.restoreFocusAutomationId } $trace
                    if ($null -eq $restore) {
                        $restore = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'window'; automationId = [string]$action.restoreFocusAutomationId } $trace
                    }
                    if ($null -eq $restore) { throw ('restore focus target missing: ' + [string]$action.restoreFocusAutomationId) }
                    $restore.SetFocus()
                    $null = Assert-Sec215ActionInputGuard -Window $owner -ExpectedFocusAutomationId ([string]$restore.Current.AutomationId) -Stage 'setValue.restore'
                }
                $readback.mode = $mode
                $readback.target = Get-Sec215ActionElementSnapshot $target
                $readback.focused = Get-Sec215ActionFocusedElement
            }
            'sendKeys' {
                $from = $null
                $owner = $window
                $expectedFocus = ''
                if (-not [string]::IsNullOrWhiteSpace([string]$action.fromAutomationId)) {
                    $from = Find-Sec215ActionElement $window @{ kind = 'element'; scope = 'window'; automationId = [string]$action.fromAutomationId } $trace
                    if ($null -eq $from) { throw ('focus source not found: ' + [string]$action.fromAutomationId) }
                    $owner = Get-Sec215ActionOwnerWindow $from
                    if ($null -eq $owner) { $owner = $window }
                    if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before sendKeys' }
                    $from.SetFocus()
                    $expectedFocus = [string]$action.fromAutomationId
                    $null = Assert-Sec215ActionInputGuard -Window $owner -ExpectedFocusAutomationId $expectedFocus -Stage 'sendKeys.pre'
                    $selectorUsed = 'automationId:' + [string]$action.fromAutomationId
                } else {
                    if (-not (Focus-Sec215ActionWindow $window)) { throw 'focus failed before sendKeys' }
                    $null = Assert-Sec215ActionInputGuard -Window $window -Stage 'sendKeys.pre'
                }
                $keys = [string]$action.keys
                if ($keys -eq 'Escape') {
                    $ok = Send-Sec215ActionKeySequence $keys -Window $owner -ExpectedProcessId ([int]$window.Current.ProcessId) -Stage 'sendKeys'
                } else {
                    $ok = Send-Sec215ActionKeySequence $keys -Window $owner -ExpectedFocusAutomationId $expectedFocus -Stage 'sendKeys'
                }
                $inputSent = $true
                if (-not $ok) {
                    foreach ($fallback in @($action.fallback)) {
                        $mode = Invoke-Sec215ActionFallback $action $window $from $fallback $trace
                        if ($mode) { $fallbackUsed = $mode; $ok = $true; break }
                    }
                }
                if (-not $ok) { throw ('key send failed: ' + [string]$action.keys) }
                $readback.mode = 'sendinput'
                $readback.keys = [string]$action.keys
                $readback.focused = Get-Sec215ActionFocusedElement
            }
            'toggle' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $owner = Get-Sec215ActionOwnerWindow $target
                if ($null -eq $owner) { $owner = $window }
                if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before toggle' }
                $null = Assert-Sec215ActionInputGuard -Window $owner -Stage 'toggle'
                $mode = Toggle-Sec215ActionElement $target ([bool]$action.ensureChecked)
                if ($mode -ne 'uia-toggle') {
                    if (Click-Sec215ActionElement $target 'left' -Window $owner -Stage 'toggle.click') { $mode = 'click-center'; $fallbackUsed = 'click-center' }
                }
                if ($mode -notin @('uia-toggle', 'click-center')) { throw ('toggle failed: ' + $mode) }
                $inputSent = $true
                $readback.mode = $mode
                $readback.target = Get-Sec215ActionElementSnapshot $target
            }
            'expand' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $owner = Get-Sec215ActionOwnerWindow $target
                if ($null -eq $owner) { $owner = $window }
                if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before expand' }
                $null = Assert-Sec215ActionInputGuard -Window $owner -Stage 'expand'
                $mode = Expand-Sec215ActionElement $target
                if ($mode -ne 'uia-expand') {
                    $mode = Invoke-Sec215ActionFallback $action $window $target 'click-expander' $trace
                    if ($mode) { $fallbackUsed = 'click-expander' }
                }
                if ($mode -notin @('uia-expand', 'click-expander')) { throw ('expand failed: ' + [string]$mode) }
                $inputSent = $true
                $readback.mode = $mode
                $readback.target = Get-Sec215ActionElementSnapshot $target
            }
            'rightClick' {
                $target = Find-Sec215ActionElement $window $action.target $trace
                if ($null -eq $target) { throw ('target not found: ' + [string]$trace['selector']) }
                $selectorUsed = [string]$trace['selector']
                $owner = Get-Sec215ActionOwnerWindow $target
                if ($null -eq $owner) { $owner = $window }
                if (-not (Focus-Sec215ActionWindow $owner)) { throw 'focus failed before rightClick' }
                if (-not (Click-Sec215ActionElement $target 'right' -Window $owner -Stage 'rightClick')) { throw 'right click failed' }
                $inputSent = $true
                $menuOpened = Wait-Sec215ActionCondition { Test-Sec215ActionMenuPresent $window } $timeoutMs 100
                $menuItems = @(Get-Sec215ActionMenuItems $window)
                $context['MenuOpened'] = [bool]$menuOpened
                $context['MenuItems'] = @($menuItems)
                $context['MenuUnverified'] = ([bool]$menuOpened -and $menuItems.Count -eq 0)
                $readback.mode = 'sendinput-right'
                $readback.menuItems = @($menuItems)
                $readback.menuUnverified = $context['MenuUnverified']
                if (-not $menuOpened) { throw 'context menu not opened' }
                if ($context['MenuUnverified']) { throw 'context menu opened but items unreadable (round-nc)' }
            }
            default { throw ('unsupported operation: ' + [string]$action.operation) }
        }

        $success = Wait-Sec215ActionCondition {
            Test-Sec215ActionSuccessCondition -Condition $action.success -Window $window -Catalog $catalog -BeforeValues $beforeValues -Context $context
        } $timeoutMs 200
        if (-not $success -and -not $errorText) { $errorText = 'success criteria not met' }
    }
} catch {
    $errorText = $_.Exception.Message
    $success = $false
}

$completedAt = Get-Sec215UtcNow
$statusAfter = Read-Sec215ActionEventStatus -RoundPath $RoundPath
$stopReasons = New-Object System.Collections.Generic.List[string]
if ($errorText -match '^(focus failed|input guard failed|real-key|right click failed|element owner pid mismatch|cursor position not honored|process identity unavailable)') {
    $stopReasons.Add('input guard/focus failure')
}
$unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
if ($unreleasedKeyCount -gt 0) { $stopReasons.Add('unreleased keys') }
$unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
if ($unreleasedMouseCount -gt 0) { $stopReasons.Add('unreleased mouse buttons') }
$newEventDuringAction = ($statusBefore.available -and $statusAfter.available -and
    $null -ne $statusBefore.newEventsTotal -and $null -ne $statusAfter.newEventsTotal -and
    [int64]$statusAfter.newEventsTotal -gt [int64]$statusBefore.newEventsTotal)
if ($newEventDuringAction) { $stopReasons.Add('new event during action') }
if ($stopReasons.Count -gt 0) {
    $stopRequired = $true
    $success = $false
    if ([string]::IsNullOrWhiteSpace($errorText)) { $errorText = $stopReasons[0] }
    $stopPath = Join-Path $RoundPath 'STOP_NEW_BUSINESS.json'
    Write-Sec215AtomicJson -Path $stopPath -Value ([ordered]@{
        schemaVersion = 1
        at = Get-Sec215UtcNow
        reason = ($stopReasons -join '; ')
        intentId = $IntentId
        actionError = $errorText
        inputEvidence = @(Get-Sec215ActionInputEvidence)
        sendCount = Get-Sec215ActionSendCount
        sendAttemptCount = Get-Sec215ActionSendAttemptCount
        sendSuccessCount = Get-Sec215ActionSendSuccessCount
        pressedKeys = @(Get-Sec215ActionPressedKeys)
        unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
        pressedMouse = @(Get-Sec215ActionPressedMouse)
        unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
        focusEvidence = @(Get-Sec215ActionFocusEvidence)
        newEventsBefore = if ($statusBefore.available) { $statusBefore.newEventsTotal } else { $null }
        newEventsAfter = if ($statusAfter.available) { $statusAfter.newEventsTotal } else { $null }
    })
}

if (([bool]$action.capture -or -not $success) -and -not [string]::IsNullOrWhiteSpace($ScreenshotDir)) {
    try {
        $windowHandle = Get-Sec215ActionWindowHandle $window
        $screenshotPath = Join-Path $ScreenshotDir ($IntentId + '.png')
        $selectionReasons = @()
        if ($ScreenshotHwnd -gt 0) {
            $selectionReasons = @(Get-Sec215ActionScreenshotSelectionReasons -RegisteredHwnd $ScreenshotHwnd -ResolvedHwnd ([int64]$windowHandle))
        } elseif ($strictObserve) {
            # Strict synthetic captures require the test entry's registered HWND; never fall
            # back silently to an engine-resolved window.
            $selectionReasons = @('screenshot-hwnd-unregistered')
        }
        if ($selectionReasons.Count -gt 0) {
            $screenshotPath = $null
            $screenshotStatus = [ordered]@{
                schemaVersion = 1; ok = $false; reason = ($selectionReasons -join '; '); path = $null
                handle = [int64]$ScreenshotHwnd; processId = 0
                expectedProcessId = if ($null -ne $script:Sec215ActionExpectedIdentity) { [int]$script:Sec215ActionExpectedIdentity.pid } else { 0 }
                identityOk = $false; identityCheckedAfterCapture = $false; bytes = 0; width = 0; height = 0; capturedBy = ''
            }
        } else {
            $screenshotStatus = Save-Sec215ActionScreenshot -Handle $windowHandle -Path $screenshotPath -ExpectedIdentity $script:Sec215ActionExpectedIdentity
            if ($screenshotStatus.ok -eq $true) { $screenshotPath = [string]$screenshotStatus.path } else { $screenshotPath = $null }
        }
    } catch {
        # A screenshot failure must never truncate the official result; it is recorded as
        # explicitly not captured with a reason.
        $screenshotPath = $null
        $screenshotStatus = [ordered]@{
            schemaVersion = 1
            ok = $false
            reason = 'screenshot-error: ' + $_.Exception.Message
            path = $null
            handle = 0
            processId = 0
            expectedProcessId = if ($null -ne $script:Sec215ActionExpectedIdentity) { [int]$script:Sec215ActionExpectedIdentity.pid } else { 0 }
            identityOk = $false
            identityCheckedAfterCapture = $false
            bytes = 0
            width = 0
            height = 0
            capturedBy = ''
        }
    }
}

$result = [ordered]@{
    schemaVersion = 1
    intentId = $IntentId
    seq = $seq
    startedAt = $startedAt
    completedAt = $completedAt
    durationMs = [int]$stopwatch.Elapsed.TotalMilliseconds
    success = [bool]$success
    stopRequired = [bool]$stopRequired
    inputSent = [bool]$inputSent
    dryRun = [bool]$DryRun
    operation = [string]$action.operation
    selectorUsed = $selectorUsed
    selectorTrace = @($trace.Keys | ForEach-Object { [string]$_ + '=' + [string]$trace[$_] })
    fallbackUsed = $fallbackUsed
    inputEvidence = @(Get-Sec215ActionInputEvidence)
    sendCount = Get-Sec215ActionSendCount
    sendAttemptCount = Get-Sec215ActionSendAttemptCount
    sendSuccessCount = Get-Sec215ActionSendSuccessCount
    systemInputAttempted = ([int](Get-Sec215ActionSendAttemptCount) -gt 0)
    systemInputSent = ([int](Get-Sec215ActionSendSuccessCount) -gt 0)
    pressedKeys = @(Get-Sec215ActionPressedKeys)
    unreleasedKeyCount = Get-Sec215ActionUnreleasedKeyCount
    pressedMouse = @(Get-Sec215ActionPressedMouse)
    unreleasedMouseCount = Get-Sec215ActionUnreleasedMouseCount
    focusEvidence = @(Get-Sec215ActionFocusEvidence)
    foregroundAfter = Get-Sec215ActionForegroundInfo
    focusedAfter = Get-Sec215ActionFocusedElement
    readback = $readback
    eventStatusBefore = $statusBefore
    eventStatusAfter = $statusAfter
    screenshot = $screenshotPath
    screenshotStatus = $screenshotStatus
    error = $errorText
}
Write-Sec215AtomicJson -Path $ResultPath -Value $result
if ($stopRequired) { exit 2 }
if ($success) { exit 0 }
exit 3
